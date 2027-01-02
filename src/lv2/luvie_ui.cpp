// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "lv2_external_ui.h"
#include "luvie_dsp.h"
#include <lv2/core/lv2.h>
#include <lv2/urid/urid.h>
#include <lv2/atom/atom.h>
#include <lv2/atom/util.h>
#include <lv2/time/time.h>
#include <lv2/parameters/parameters.h>
#include <cstdio>
#include "stateFile.hpp"

#include <FL/Fl.H>
#include <string>
#include <cstring>
#include <vector>
#include <algorithm>
#include <functional>
#include <unordered_map>

#ifdef __linux__
/* Force FLTK to use X11 (not Wayland) when running as an LV2 plugin inside
   a Qt/Wayland host like Carla. FLTK looks up this symbol via dlsym() at
   display-init time and skips Wayland if it is true. Linux-only: the symbol
   exists only in FLTK's Wayland-capable build, and macOS (Cocoa) and Windows
   (GDI) have a single native backend with nothing to choose between. */
extern "C" FL_EXPORT bool fl_disable_wayland = true;
#endif

// luvie_core's include dirs (src/, src/modern, src/transports) propagate here.
#include "appWindow.hpp"
#include "transport.hpp"
#include "simpleTransport.hpp"
#include "jackTransport.hpp"
#include "jackObserver.hpp"
#include "oscTransport.hpp"
#include "carlaOscTransport.hpp"
#include "oscObserver.hpp"
#include "transportOverlay.hpp"
#include "observableSong.hpp"
#include "observablePattern.hpp"
#include "observableInstrument.hpp"
#include "outputsOverlay.hpp"
#include "pluginPorts.hpp"
#include "patternPanel.hpp"
#include "luvieApp.hpp"
#include "luvieDebug.hpp"
#include "timelineIO.hpp"
#include "uiFont.hpp"

#define LUVIE_STATE_URI "https://github.com/benbriedis/luvie#FullState"
#define LUVIE_MIDI_URI  "https://github.com/benbriedis/luvie#AuditionMidi"
#define LUVIE_MIDI_IN_URI "https://github.com/benbriedis/luvie#MidiIn"
#define LUVIE_MIDI_BYTES_URI "https://github.com/benbriedis/luvie#midiBytes"
#define LUVIE_MIDI_INPUT_URI "https://github.com/benbriedis/luvie#midiInput"
#define LUVIE_LOOP_URI  "https://github.com/benbriedis/luvie#LoopState"

/* File used to pass state between DSP restore and UI open, and between UI sessions */
static std::string g_stateFilePath;

/* Plugin-mode transport: the playhead position and play state are *displayed* from
   the DSP-fed SimpleTransport, while transport *commands* (play / pause / rewind /
   seek) are sent to the JACK control client. Giving every UI widget a single
   ITransport that splits these two roles is what lets a UI seek actually relocate
   JACK/Ardour — otherwise the seek lands only in the display transport and the next
   DSP time:Position snaps it straight back. command is null while JACK is unavailable
   (commands become no-ops; the buttons are disabled separately). */
class HostTransport : public ITransport {
public:
    explicit HostTransport(ITransport* display) : display(display) {}
    void setCommand(ITransport* c) { command = c; }
    /* Loop mode is Luvie's own concept, not JACK's, so forwarding it to the command
       transport is not enough in plugin mode — the engine that acts on it lives in
       the DSP process. onLoopMode ships it there. */
    void setOnLoopMode(std::function<void(bool)> f) { onLoopMode = std::move(f); }
    /* Loop -> Song hand-off. Deliberately does NOT seek: asking the host to relocate
       would dip its transport, silencing notes and resetting controllers — the very
       hiccup this path exists to avoid. The resume bar travels to the DSP in the loop
       atom instead, and the DSP moves its own musical position. */
    void setOnEndLoopMode(std::function<void(float)> f) { onEndLoopMode = std::move(f); }
    /* Song -> Loop hand-off, and a Loop-Mode scene change. Both travel the same way
       and for the same reason as the hand-off above: the bar goes to the DSP in the
       loop atom and its RT thread picks the frame, because the trip UI -> host ->
       worker takes tens of milliseconds and applying either on arrival would land it
       that far off the beat. Neither ever asks the host to seek. */
    void setOnBeginLoopMode(std::function<void(float)> f) { onBeginLoopMode = std::move(f); }
    void setOnArmScene(std::function<void(float)> f) { onArmScene = std::move(f); }

    void  play()           override { if (command) command->play(); }
    void  pause()          override { if (command) command->pause(); }
    void  rewind()         override { if (command) command->rewind(); }
    void  seek(float bars) override { if (command) command->seek(bars); }
    float position()  const override { return display ? display->position()  : 0.0f; }
    bool  isPlaying() const override { return display ? display->isPlaying() : false; }
    void  setLoopMode(bool m) override {
        if (command) command->setLoopMode(m);
        if (onLoopMode) onLoopMode(m);
    }
    void  beginLoopMode(float atBar) override {
        if (command) command->setLoopMode(true);    // mode only — never a host seek
        if (onBeginLoopMode) onBeginLoopMode(atBar);
        else if (onLoopMode) onLoopMode(true);
    }
    void  armScene(float atBar) override {
        if (onArmScene) onArmScene(atBar);
    }
    void  endLoopMode(float bars) override {
        if (command) command->setLoopMode(false);   // mode only — never a host seek
        if (onEndLoopMode) onEndLoopMode(bars);
        else if (onLoopMode) onLoopMode(false);
    }

private:
    ITransport* display = nullptr;
    ITransport* command = nullptr;
    std::function<void(bool)>  onLoopMode;
    std::function<void(float)> onEndLoopMode;
    std::function<void(float)> onBeginLoopMode;
    std::function<void(float)> onArmScene;
};

/* -----------------------------------------------------------------------
   Forward declarations
   ----------------------------------------------------------------------- */

struct LuvieUI;
static std::string serializeStateToString(LuvieUI* ui);
static void sendState(LuvieUI* ui);
static void sendLoopState(LuvieUI* ui);
static void deserializeFullState(LuvieUI* ui, const uint8_t* data, uint32_t size);
static void applyTransportControl(LuvieUI* ui);
static void refreshTransportControl(LuvieUI* ui);

/* -----------------------------------------------------------------------
   LuvieUI — the ExternalUI instance.
   ----------------------------------------------------------------------- */

struct LuvieUI {
    /* Must be first — the host casts our handle to this type. */
    LV2_External_UI_Widget widget;

    LV2UI_Controller        controller  = nullptr;
    LV2UI_Write_Function    writeFunc   = nullptr;
    LV2_External_UI_Host*   extHost     = nullptr;
    LV2_URID_Map*           map         = nullptr;
    LV2_URID                atom_eventTransfer  = 0;
    LV2_URID                luvie_state_urid    = 0;
    LV2_URID                luvie_midi_urid     = 0;
    LV2_URID                luvie_midi_in_urid  = 0;
    LV2_URID                luvie_midi_bytes_urid = 0;
    LV2_URID                luvie_midi_input_urid = 0;
    LV2_URID                atom_Int              = 0;
    LV2_URID                luvie_loop_urid     = 0;
    LV2_URID                atom_Object         = 0;
    LV2_URID                atom_Blank          = 0;
    LV2_URID                time_Position       = 0;
    LV2_URID                time_bar            = 0;
    LV2_URID                time_barBeat        = 0;
    LV2_URID                time_beatsPerBar    = 0;
    LV2_URID                time_beatsPerMinute = 0;
    LV2_URID                time_speed          = 0;
    LV2_URID                param_sampleRate    = 0;

    /* Owned heap objects */
    AppWindow*            window         = nullptr;
    ObservableSong*       song           = nullptr;
    ObservablePattern*    pattern        = nullptr;
    ObservableInstrument* instruments    = nullptr;
    SimpleTransport*      simpleTransport= nullptr;

    /* Single transport handed to all UI widgets: displays the DSP position, routes
       commands (incl. playhead seeks) to jackControl. See HostTransport above. */
    HostTransport*       hostTransport   = nullptr;

    /* Transport-only JACK client: drives the JACK transport (start/stop/locate) so a
       host following JACK transport rolls. Used ONLY to send commands — the playhead
       position still comes from the DSP via the output port. jackObserver polls for the
       JACK server appearing/disappearing and enables/disables the UI buttons. */
    JackTransport*       jackControl     = nullptr;
    JackObserver*        jackObserver    = nullptr;

    /* The alternatives to jackControl for hosts without JACK: Ardour's OSC surface
       and Carla's OSC. Which one is used (or none) is the Transport overlay's
       Control setting; see applyTransportControl(). */
    OscTransport*        oscControl      = nullptr;
    OscObserver*         oscObserver     = nullptr;
    CarlaOscTransport*   carlaControl    = nullptr;
    OscObserver*         carlaObserver   = nullptr;

    /* UI layout (owns FLTK widgets via window) */
    LuvieApp            app;

    /* Set during state restore to suppress re-sending while rebuilding */
    bool restoringState = false;

    /* Incremented per full sendState() so the DSP worker can tell consecutive
       (chunked) messages apart and detect a dropped chunk. Starts at 1: msgId 0 is
       the reserved marker for a loop-state message. */
    uint32_t stateMsgId = 0;

    /* Loop-mode flag as last set from the UI, and the observer that re-sends the
       loop state whenever the LoopManager changes. */
    bool loopMode = false;

    /* Song-loop region (the song editor's Start/End markers + toggle), as last set
       from the UI. Travels in the same luvie_loop atom; the DSP wraps song playback
       on it. */
    bool  songLoopEnabled  = false;
    float songLoopStartBar = 0.0f;
    float songLoopEndBar   = 0.0f;

    /* Loop -> Song hand-off, pending until the next loop atom carries it. One-shot:
       cleared once the message is actually written, so a later loop-state change
       does not re-arm the hand-off. */
    bool  songHandoff    = false;
    float songHandoffBar = 0.0f;
    /* The mirrors of the pair above, for the other two armed switches. All one-shot:
       cleared by the message that carries them, or a later unrelated loop message
       would re-arm one. */
    bool  loopHandoff    = false;
    float loopHandoffBar = 0.0f;
    bool  sceneArm       = false;
    float sceneArmBar    = 0.0f;
    struct LoopBridge : ILoopObserver {
        LuvieUI* ui = nullptr;
        void onLoopsChanged() override { sendLoopState(ui); }
    } loopBridge;

    /* Last loop atom actually written, so an unchanged one is not re-sent. */
    std::vector<uint8_t> lastLoopMsg;

    ~LuvieUI() {
        app.loopMgr.removeObserver(&loopBridge);
        /* Stop the JACK poll (cancels its FLTK timeout) before tearing down; the
           observer references jackControl, so destroy it first. */
        if (jackObserver) jackObserver->stop();
        delete jackObserver;
        delete jackControl;
        if (oscObserver) oscObserver->stop();   /* closes the socket's fd watch */
        delete oscObserver;
        delete oscControl;
        if (carlaObserver) carlaObserver->stop();   /* joins its I/O thread */
        delete carlaObserver;
        delete carlaControl;
        /* app destructor removes timeline observers */
        /* Widgets are owned by window (added via add()), deleted with window */
        delete window;
        delete hostTransport;
        delete simpleTransport;
        delete pattern;
        delete instruments;
        delete song;
    }
};

/* -----------------------------------------------------------------------
   Timeline serialization + send
   ----------------------------------------------------------------------- */


/* -----------------------------------------------------------------------
   Full JSON state serialization / deserialization
   ----------------------------------------------------------------------- */

/* Read the Outputs overlay (ports + backends + default type + instruments)
   into `state`. Shared by LV2 state save and the File/Export menu. */
static void collectOverlayOutputs(LuvieUI* ui, AppState& state)
{
    auto* overlay = ui->app.outputsOverlay;
    if (!overlay) return;
    state.defaultPortBackend = overlay->getDefaultBackend();
    state.jackOutputs        = overlay->getOutputsFull();  // names + backends
    state.midiInputs         = overlay->getMidiInputs();
    state.jackInstruments.clear();
    for (const auto& ci : overlay->getInstruments())
        state.jackInstruments.push_back({ci.id, ci.name, ci.portName, ci.midiChannel, ci.drumMap,
                                         ci.isDrum,
                                         ci.programNumber, ci.bankMsb, ci.bankLsb,
                                         ci.gm1Instrument, ci.inputName, ci.inputChannel,
                                         ci.split, ci.splitNote, ci.passThrough,
                                         ci.transposeOctaves, ci.transposeNotes});
}

/* Push a loaded `state` into the Outputs overlay and re-register JACK ports to
   match. Shared by LV2 state restore and the File/Import menu. */
static void applyOverlayOutputs(LuvieUI* ui, const AppState& state)
{
    auto* overlay = ui->app.outputsOverlay;
    if (!overlay) return;
    overlay->setDefaultBackend(state.defaultPortBackend);
    if (!state.jackOutputs.empty())
        overlay->setOutputs(state.jackOutputs);  // JackOutput overload keeps backends
    // Hosted, nothing is opened for the inputs — the host owns the connections and
    // port_event feeds the sink — but apply() still records them, which is what
    // lets injectFromHost() tell which input a relayed message belongs to. Set
    // before the instruments, which would otherwise be moved onto the first input.
    overlay->setMidiInputs(state.midiInputs);
    ui->app.midiIn.apply(overlay->getMidiInputs(), nullptr);
    std::vector<OutputsOverlay::InstrumentInfo> instrs;
    for (const auto& c : state.jackInstruments)
        instrs.push_back({c.id, c.name, c.portName, c.midiChannel, c.drumMap,
                          c.isDrum, c.programNumber, c.bankMsb, c.bankLsb,
                          c.gm1Instrument, c.inputName, c.inputChannel,
                          c.split, c.splitNote, c.passThrough,
                          c.transposeOctaves, c.transposeNotes});
    overlay->setInstruments(instrs);
    ui->app.pushInstruments();
}

static bool buildAppState(LuvieUI* ui, AppState& state)
{
    if (!ui->song || !ui->app.patternPanel)
        return false;
    state.timeline  = ui->song->get();
    collectOverlayOutputs(ui, state);
    /* Loop state travels in the project blob as well as in the luvie_loop atom.
       The atom is the live channel (it carries anchors and reaches the engine
       immediately); this copy is what dsp_save persists and what the next editor
       window reads back, so closing and reopening comes up in the same mode with
       the same patterns switched on. */
    state.loopMode           = ui->app.isLoopMode();
    state.activeLoopPatterns = ui->app.activeLoopPatterns();
    state.scenes             = ui->app.sceneSets();
    state.currentScene       = ui->app.shownScene();
    ui->app.loopTimeSig(state.loopSigTop, state.loopSigBottom, state.loopSigBeat);
    ui->app.songLoopState(state.songLoopEnabled, state.songLoopStartCol, state.songLoopEndCol);
    state.midiLearn = ui->app.midiLearn.bindings();
    state.sceneTriggers = ui->app.sceneTriggers.triggers();
    state.patternTriggers = ui->app.sceneTriggers.patternTriggers();
    state.harmonyRootTrigger = ui->app.harmonyRootTrigger();
    if (auto* ov = ui->app.transportOverlay) {
        state.transportControl = ov->control();
        state.oscPort          = ov->oscPort(TransportOverlay::ControlArdourOsc);
        state.carlaOscPort     = ov->oscPort(TransportOverlay::ControlCarlaOsc);
    }
    return true;
}

static std::string serializeStateToString(LuvieUI* ui)
{
    AppState state;
    if (!buildAppState(ui, state))
        return {};
    return appStateToJsonString(state);
}

/* Send the full project to the DSP as one or more luvie_state atoms on control_in.
   The JSON is split into fixed-size chunks (each a LuvieStateChunk header + payload
   slice) so a session larger than a host buffer still gets through; the DSP's run()
   forwards each chunk to the LV2 Worker, which reassembles, parses, and applies it
   to the real-time engine — this is how UI edits reach playback. (The per-process
   state file is only a load/restore handoff now; it is no longer written on every
   edit and the DSP no longer polls it.) */
static void sendState(LuvieUI* ui)
{
    if (!ui->writeFunc || !ui->luvie_state_urid || !ui->atom_eventTransfer)
        return;
    std::string json = serializeStateToString(ui);
    if (json.empty()) return;

    /* Conservative payload size: small enough to fit any reasonable host atom-port
       and worker buffer, so chunking — not buffer size — is what bounds a session. */
    constexpr uint32_t kChunkPayload = 8192;
    const uint32_t total = static_cast<uint32_t>(json.size());
    const uint32_t msgId = ++ui->stateMsgId;

    std::vector<uint8_t> buf;
    for (uint32_t offset = 0; offset < total; offset += kChunkPayload) {
        const uint32_t chunkSize = std::min(kChunkPayload, total - offset);

        /* eventTransfer payload is a complete atom: header + (LuvieStateChunk + slice). */
        buf.resize(sizeof(LV2_Atom) + sizeof(LuvieStateChunk) + chunkSize);
        auto* atom = reinterpret_cast<LV2_Atom*>(buf.data());
        atom->size = static_cast<uint32_t>(sizeof(LuvieStateChunk) + chunkSize);
        atom->type = ui->luvie_state_urid;

        LuvieStateChunk hdr{ msgId, total, offset, chunkSize };
        std::memcpy(buf.data() + sizeof(LV2_Atom), &hdr, sizeof(hdr));
        std::memcpy(buf.data() + sizeof(LV2_Atom) + sizeof(LuvieStateChunk),
                    json.data() + offset, chunkSize);

        ui->writeFunc(ui->controller, PORT_CONTROL_IN,
                      static_cast<uint32_t>(buf.size()),
                      ui->atom_eventTransfer, buf.data());
    }
}

/* Send loop mode + the active-loop set to the DSP as one `luvie_loop` atom on
   control_in. Loop state is runtime-only (never part of the saved project), and in
   plugin mode the engine that plays it lives in another process, so every change to
   the mode or to the LoopManager has to be shipped explicitly — without this the DSP
   keeps rendering the song while the UI shows Loop Mode.

   This is called from the LoopManager observer, which in Song Mode fires several
   times a bar as sync() tracks the playhead across pattern blocks. Two things keep
   that from turning into a steady trickle of atoms:

     - We send only what the DSP actually reads. In Song Mode the engine consults
       just isManual()/isManuallyDisabled() and the anchors of *manual* patterns —
       song-originated actives are never looked at there, because the timeline
       instances already describe them. Those are exactly what sync() churns, so
       Song Mode payloads only change when the user flips a Loop-Editor switch (or
       an instance boundary clears one). In Loop Mode sync() is gated off and the
       frozen active set IS the thing being played, so it all goes.
     - The payload is compared against the last one sent and dropped if identical,
       which mops up the remaining repeats. Entries are sorted by pattern id so the
       bytes are deterministic and the comparison is meaningful.

   Payload: a LuvieStateChunk header with msgId 0 (marks it as a loop message for the
   DSP worker), then LuvieLoopState, then one entry per pattern with any loop state. */
static void sendLoopState(LuvieUI* ui)
{
    if (!ui || !ui->writeFunc || !ui->luvie_loop_urid || !ui->atom_eventTransfer)
        return;
    /* Mid-restore the UI's LoopManager is still being rebuilt, and loadTimeline()
       fires a Song-mode sync() before the saved mode has been applied. Sending that
       would knock a restored DSP out of Loop Mode for a moment; the restore sends
       one authoritative message when it is finished instead. */
    if (ui->restoringState) return;

    const LoopManager& lm      = ui->app.loopMgr;
    const bool         loopMode = ui->loopMode;

    /* One entry per pattern mentioned by any of the sets; a pattern can be in more
       than one (e.g. active *and* manual), so merge by id first. */
    std::unordered_map<int, LuvieLoopEntry> merged;
    auto entryFor = [&](int patId) -> LuvieLoopEntry& {
        auto it = merged.find(patId);
        if (it == merged.end())
            it = merged.emplace(patId, LuvieLoopEntry{patId, 0.0f, 0u}).first;
        return it->second;
    };
    for (const auto& [patId, anchor] : lm.patterns()) {
        /* Song Mode: only manual loops are read by the engine (see above). */
        if (!loopMode && !lm.isManual(patId)) continue;
        LuvieLoopEntry& e = entryFor(patId);
        e.anchorBar = anchor;
        e.flags |= LUVIE_LOOP_ACTIVE;
    }
    for (int patId : lm.manualPatterns())   entryFor(patId).flags |= LUVIE_LOOP_MANUAL;
    for (int patId : lm.disabledPatterns()) entryFor(patId).flags |= LUVIE_LOOP_DISABLED;
    /* The scene an armed switch is heading for. The DSP builds the snapshot it parks
       from these, so they have to travel with the arm rather than after it. */
    if (lm.scenePending())
        for (const auto& [patId, anchor] : lm.pendingPatterns()) {
            LuvieLoopEntry& e = entryFor(patId);
            e.anchorBar = anchor;   // shared with ACTIVE when in both; see the flag
            e.flags |= LUVIE_LOOP_PENDING;
        }

    std::vector<LuvieLoopEntry> entries;
    entries.reserve(merged.size());
    for (const auto& [patId, e] : merged) entries.push_back(e);
    std::sort(entries.begin(), entries.end(),
              [](const LuvieLoopEntry& a, const LuvieLoopEntry& b) {
                  return a.patternId < b.patternId;
              });

    const size_t bodyLen = sizeof(LuvieStateChunk) + sizeof(LuvieLoopState)
                         + entries.size() * sizeof(LuvieLoopEntry);

    std::vector<uint8_t> buf(sizeof(LV2_Atom) + bodyLen);
    auto* atom = reinterpret_cast<LV2_Atom*>(buf.data());
    atom->size = static_cast<uint32_t>(bodyLen);
    atom->type = ui->luvie_loop_urid;

    uint8_t* p = buf.data() + sizeof(LV2_Atom);
    LuvieStateChunk chunkHdr{ 0u, static_cast<uint32_t>(bodyLen - sizeof(LuvieStateChunk)),
                              0u, 0u };
    std::memcpy(p, &chunkHdr, sizeof(chunkHdr));
    p += sizeof(chunkHdr);

    LuvieLoopState hdr{ loopMode ? 1u : 0u, static_cast<uint32_t>(entries.size()),
                        ui->songLoopEnabled ? 1u : 0u,
                        ui->songLoopStartBar, ui->songLoopEndBar,
                        ui->songHandoff ? 1u : 0u, ui->songHandoffBar,
                        /* The global tempo is runtime state, so it rides here rather
                           than in the saved state the worker parses. loopMode above
                           tells the DSP whether to hold it. */
                        ui->song->globalBpmSet() ? 1u : 0u,
                        ui->song->globalBpmValue(), ui->song->globalBpmFromBar(),
                        ui->song->tempoHoldBar(),
                        ui->loopHandoff ? 1u : 0u, ui->loopHandoffBar,
                        ui->sceneArm ? 1u : 0u, ui->sceneArmBar,
                        0u, 0, 4, 0 };
    {
        /* Loop Mode's own meter. Runtime state like the tempo beside it, so it rides
           this live atom rather than waiting for the saved state to be re-serialized. */
        int top, bottom; timeSettings::BeatUnit beat;
        ui->song->loopTimeSigValue(top, bottom, beat);
        hdr.loopSigOn     = (top > 0) ? 1u : 0u;
        hdr.loopSigTop    = top;
        hdr.loopSigBottom = bottom;
        hdr.loopSigBeat   = (int32_t)beat;
    }
    std::memcpy(p, &hdr, sizeof(hdr));
    p += sizeof(hdr);

    for (const LuvieLoopEntry& e : entries) {
        std::memcpy(p, &e, sizeof(e));
        p += sizeof(e);
    }

    if (buf == ui->lastLoopMsg) return;   // nothing the DSP would act on has changed
    ui->lastLoopMsg = buf;
    /* One-shot: consumed by this message. Left set, a later loop message sent for
       something unrelated (a tempo edit, the song-loop region) would re-arm them. */
    ui->songHandoff = false;
    ui->loopHandoff = false;
    ui->sceneArm    = false;

    ui->writeFunc(ui->controller, PORT_CONTROL_IN,
                  static_cast<uint32_t>(buf.size()),
                  ui->atom_eventTransfer, buf.data());
}

/* Send one raw MIDI message (1-3 bytes) to the DSP as a `luvie_midi` atom on
   control_in; the DSP re-emits it on the given MIDI output this cycle. Used to
   audition a note when a row label is clicked — the plugin equivalent of the
   standalone's direct port write (there is no local PortRegistry when hosted).

   Atom body: one output-index byte, then the MIDI bytes. The index is resolved
   here because the UI is the side that holds the port list; the DSP applies the
   same pluginPortIndex() rule to the notes it sequences itself. */
static void sendAuditionMidi(LuvieUI* ui, int portIdx, const uint8_t* bytes, int len)
{
    if (!ui->writeFunc || !ui->luvie_midi_urid || !ui->atom_eventTransfer) return;
    if (len < 1 || len > 3) return;

    uint8_t buf[sizeof(LV2_Atom) + 1 + 3];
    auto* atom = reinterpret_cast<LV2_Atom*>(buf);
    atom->size = static_cast<uint32_t>(len + 1);
    atom->type = ui->luvie_midi_urid;
    buf[sizeof(LV2_Atom)] = static_cast<uint8_t>(portIdx);
    std::memcpy(buf + sizeof(LV2_Atom) + 1, bytes, len);

    ui->writeFunc(ui->controller, PORT_CONTROL_IN,
                  static_cast<uint32_t>(sizeof(LV2_Atom) + 1 + len),
                  ui->atom_eventTransfer, buf);
}

/* -----------------------------------------------------------------------
   Transport control: Jack / Ardour OSC / None (see instantiate)
   ----------------------------------------------------------------------- */

/* Start the mechanism the Transport overlay selects and stop the other. */
static void applyTransportControl(LuvieUI* ui)
{
    auto* ov = ui->app.transportOverlay;
    if (!ov || !ui->jackObserver || !ui->oscObserver || !ui->carlaObserver) return;
    const int c = ov->control();
    if (c != TransportOverlay::ControlJack)      ui->jackObserver->release();
    if (c != TransportOverlay::ControlArdourOsc) ui->oscObserver->stop();
    if (c != TransportOverlay::ControlCarlaOsc)  ui->carlaObserver->stop();
    switch (c) {
    case TransportOverlay::ControlJack:      ui->jackObserver->start(); break;
    case TransportOverlay::ControlArdourOsc: ui->oscObserver->start(ov->oscPort(c)); break;
    case TransportOverlay::ControlCarlaOsc:  ui->carlaObserver->start(ov->oscPort(c)); break;
    default: break;   // None
    }
    refreshTransportControl(ui);
}

/* Route commands to the selected mechanism if it is live, and show its state: the
   buttons, the bottom-pane alert and the overlay's status line. Called on every
   observer change. */
static void refreshTransportControl(LuvieUI* ui)
{
    auto*      ov = ui->app.transportOverlay;
    Transport* bp = ui->app.bottomPane;
    if (!ov || !bp) return;

    ITransport* command = nullptr;
    std::string alert, status;
    std::vector<std::string> advice;   // extra popup lines under the alert
    switch (ov->control()) {
    case TransportOverlay::ControlJack:
        if (ui->jackObserver->state() == JackObserver::State::Up) {
            command = ui->jackControl;
        } else if (ui->jackObserver->serverUnresponsive()) {
            // There but hung (e.g. a wedged PipeWire): say so, and what to do.
            alert  = "JACK server not responding \xe2\x80\x94 transport control disabled";
            advice = JackObserver::unresponsiveAdvice();
            status = advice.front();
        } else {
            alert  = "JACK unavailable \xe2\x80\x94 transport control disabled";
            status = "Waiting for JACK server\xe2\x80\xa6";
        }
        break;
    case TransportOverlay::ControlArdourOsc:
        switch (ui->oscObserver->state()) {
        case OscObserver::State::Up:
            command = ui->oscControl;
            break;
        case OscObserver::State::Unavailable:
            alert  = "Ardour OSC unavailable \xe2\x80\x94 transport control disabled";
            status = OscTransport::available()
                   ? "Could not open a socket for Ardour's OSC replies."
                   : "This build of Luvie has no OSC support.";
            break;
        default:
            alert  = "Ardour OSC not responding \xe2\x80\x94 transport control disabled";
            status = "Waiting for Ardour on OSC port "
                   + std::to_string(ov->oscPort(TransportOverlay::ControlArdourOsc))
                   + "\xe2\x80\xa6 Enable it in Ardour: Preferences > Control"
                     " Surfaces > Novation > Open Sound Control.";
            /* We could not listen on Ardour's default reply port, so its replies
               only reach us if it answers the sender. */
            if (ui->oscControl->replyPort() != OscTransport::kDefaultReplyPort)
                status += " Set its Port Mode to Auto.";
            break;
        }
        break;
    case TransportOverlay::ControlCarlaOsc:
        switch (ui->carlaObserver->state()) {
        case OscObserver::State::Up:
            command = ui->carlaControl;
            break;
        case OscObserver::State::Unavailable:
            alert  = "Carla OSC unavailable \xe2\x80\x94 transport control disabled";
            status = OscTransport::available()
                   ? "Could not open sockets to talk to Carla."
                   : "This build of Luvie has no OSC support.";
            break;
        default:
            alert  = "Carla OSC not responding \xe2\x80\x94 transport control disabled";
            status = "Waiting for Carla on OSC port "
                   + std::to_string(ov->oscPort(TransportOverlay::ControlCarlaOsc))
                   + "\xe2\x80\xa6 Enable it in Carla: Settings > Configure Carla > OSC"
                     " > Enable OSC, then restart Carla.";
            break;
        }
        break;
    default:   // None: the host's transport drives Luvie; nothing to report
        break;
    }

    ui->hostTransport->setCommand(command);
    if (command) {
        bp->enableButtons();
        bp->setAlerts({});
        bp->syncPlayState();
    } else {
        bp->disableButtons();
        std::vector<std::string> lines;
        if (!alert.empty()) lines.push_back(alert);
        lines.insert(lines.end(), advice.begin(), advice.end());
        bp->setAlerts(lines);
    }
    ov->setStatus(status);
}

static void deserializeFullState(LuvieUI* ui, const uint8_t* data, uint32_t size)
{
    if (!ui->song || !ui->app.patternPanel || size == 0) return;
    AppState state;
    if (!appStateFromJsonString(std::string(reinterpret_cast<const char*>(data), size), state)) {
        fprintf(stderr, "[luvie_ui] deserializeFullState: JSON parse failed\n");
        return;
    }
    /* A valid Luvie session always has at least one track — the UI makes it
       impossible to delete the last one. An empty timeline therefore means there
       is nothing meaningful to restore (a stale or empty state file, e.g. one
       saved before the default tracks were seeded). Applying it would wipe the
       defaults that build() just seeded and leave the Song Editor with zero
       tracks, so skip it. */
    if (state.timeline.tracks.empty()) {
        fprintf(stderr, "[luvie_ui] deserializeFullState: ignoring empty timeline\n");
        return;
    }
    ui->restoringState = true;
    ui->song->resetGlobalTempo();   /* a jam tempo is the session's, not this song's */
    ui->song->loadTimeline(state.timeline);
    applyOverlayOutputs(ui, state);
    /* After the timeline: applyLoopState() gates sync() off for Loop Mode, and
       loadTimeline() above has just fired the sync that would otherwise refill the
       active set from the song. */
    ui->app.applyLoopState(state.loopMode, state.activeLoopPatterns);
    ui->app.applyLoopTimeSig(state.loopSigTop, state.loopSigBottom, state.loopSigBeat);
    ui->app.applyScenes(state.scenes, state.currentScene);
    ui->loopMode = state.loopMode;
    ui->app.midiLearn.setBindings(state.midiLearn);
    ui->app.applyTriggers(state);
    ui->app.setHarmonyRootTrigger(state.harmonyRootTrigger);
    /* Song-loop region: applySongLoop() sets the ruler + toggle and pushes through
       onSongLoopChanged, which updates ui->songLoop* below. Done while
       restoringState is still true so the push's sendLoopState() is deferred to the
       one authoritative send just after. */
    ui->app.applySongLoop(state.songLoopEnabled, state.songLoopStartCol,
                          state.songLoopEndCol);
    /* Only the overlay's selection here: instantiate starts the mechanism once the
       restore is done. Unset (-1) keeps the platform default already selected. */
    if (auto* ov = ui->app.transportOverlay) {
        if (state.transportControl >= 0) ov->setControl(state.transportControl);
        ov->setOscPort(TransportOverlay::ControlArdourOsc, state.oscPort);
        ov->setOscPort(TransportOverlay::ControlCarlaOsc,  state.carlaOscPort);
    }
    ui->restoringState = false;
    /* One loop-state message now that the mode and the active set agree. This the
       DSP does need even though dsp_restore applied the same values: the editor can
       be opened long after the restore, and this is also the path that re-syncs the
       engine when a window is closed and reopened mid-session. */
    sendLoopState(ui);
    /* No sendState() here: this is called from the restore path, where the DSP
       already applied exactly this content in dsp_restore. Re-sending it would only
       schedule a redundant worker parse. */
}

/* -----------------------------------------------------------------------
   ExternalUI function-pointer callbacks
   ----------------------------------------------------------------------- */

static void ui_run(LV2_External_UI_Widget* w)
{
    (void)w;
    Fl::check();
}

static void ui_show(LV2_External_UI_Widget* w)
{
    LuvieUI* ui = reinterpret_cast<LuvieUI*>(w);
    if (ui->window)
        ui->window->show();
}

static void ui_hide(LV2_External_UI_Widget* w)
{
    LuvieUI* ui = reinterpret_cast<LuvieUI*>(w);
    if (ui->window)
        ui->window->hide();
}

/* Called when the user closes the window via the WM button. */
static void window_close_cb(Fl_Widget* /*w*/, void* data)
{
    LuvieUI* ui = static_cast<LuvieUI*>(data);
    ui->window->hide();
    if (ui->extHost && ui->extHost->ui_closed)
        ui->extHost->ui_closed(ui->controller);
}

/* -----------------------------------------------------------------------
   LV2 UI callbacks
   ----------------------------------------------------------------------- */

static LV2UI_Handle instantiate(
    const LV2UI_Descriptor*   /*descriptor*/,
    const char*               /*plugin_uri*/,
    const char*               /*bundle_path*/,
    LV2UI_Write_Function      write_function,
    LV2UI_Controller          controller,
    LV2UI_Widget*             widget,
    const LV2_Feature* const* features)
{
    LuvieUI* ui = new LuvieUI;
    ui->widget.run  = ui_run;
    ui->widget.show = ui_show;
    ui->widget.hide = ui_hide;
    ui->controller  = controller;
    ui->writeFunc   = write_function;

    /* Scan features */
    for (int i = 0; features[i]; i++) {
        if (std::strcmp(features[i]->URI, LV2_EXTERNAL_UI_HOST_URI) == 0)
            ui->extHost = static_cast<LV2_External_UI_Host*>(features[i]->data);
        else if (std::strcmp(features[i]->URI, LV2_EXTERNAL_UI_DEPRECATED_URI) == 0
                 && !ui->extHost)
            ui->extHost = static_cast<LV2_External_UI_Host*>(features[i]->data);
        else if (std::strcmp(features[i]->URI, LV2_URID__map) == 0)
            ui->map = static_cast<LV2_URID_Map*>(features[i]->data);
    }

    /* Build the per-process state file path once (PID is stable for the session) */
    if (g_stateFilePath.empty())
        g_stateFilePath = luvie::stateFilePath();

    if (ui->map) {
        auto m = [&](const char* uri) { return ui->map->map(ui->map->handle, uri); };
        ui->atom_eventTransfer  = m(LV2_ATOM__eventTransfer);
        ui->luvie_state_urid    = m(LUVIE_STATE_URI);
        ui->luvie_midi_urid     = m(LUVIE_MIDI_URI);
        ui->luvie_midi_in_urid  = m(LUVIE_MIDI_IN_URI);
        ui->luvie_midi_bytes_urid = m(LUVIE_MIDI_BYTES_URI);
        ui->luvie_midi_input_urid = m(LUVIE_MIDI_INPUT_URI);
        ui->atom_Int              = m(LV2_ATOM__Int);
        ui->luvie_loop_urid     = m(LUVIE_LOOP_URI);
        ui->atom_Object         = m(LV2_ATOM__Object);
        ui->atom_Blank          = m(LV2_ATOM__Blank);
        ui->time_Position       = m(LV2_TIME__Position);
        ui->time_bar            = m(LV2_TIME__bar);
        ui->time_barBeat        = m(LV2_TIME__barBeat);
        ui->time_beatsPerBar    = m(LV2_TIME__beatsPerBar);
        ui->time_beatsPerMinute = m(LV2_TIME__beatsPerMinute);
        ui->time_speed          = m(LV2_TIME__speed);
        ui->param_sampleRate    = m(LV2_PARAMETERS__sampleRate);
    }

    uiFont::install();   // before anything is drawn

    /* ---- Window ---- */
    const char* title = (ui->extHost && ui->extHost->plugin_human_id)
                        ? ui->extHost->plugin_human_id : "Luvie";
    ui->window = new AppWindow(LuvieApp::winW, LuvieApp::defaultWinH());
    ui->window->label(title);
    ui->window->color(bgColor());
    ui->window->callback(window_close_cb, ui);
    ui->window->end();

    /* ---- Timeline + transport ---- */
    ui->song        = new ObservableSong(120.0f, 4, 4);
    ui->pattern     = new ObservablePattern(ui->song);
    ui->instruments = new ObservableInstrument(ui->song);
    /* build() seeds default instruments + their tracks for an empty session. */
    ui->simpleTransport = new SimpleTransport;
    ui->simpleTransport->setTimeline(ui->song);
    ui->hostTransport = new HostTransport(ui->simpleTransport);

    /* ---- LuvieApp callbacks ---- */
    ui->app.disableTransportButtons = true;
    ui->app.pluginMode              = true;

    /* Row-label auditioning: there is no local PortRegistry when hosted, so resolve
       the clicked instrument to its MIDI channel (the overlay exists after build();
       the lambda reads it lazily at click time) and forward the note to the DSP,
       which emits it on midi_out. */
    ui->app.instrRoute = [ui](int instrumentId) -> MidiInstrRoute {
        if (auto* ov = ui->app.outputsOverlay)
            for (const auto& ci : ov->getInstruments())
                if (ci.id == instrumentId) return { ci.portName, ci.midiChannel - 1 };
        return {};
    };

    ui->app.onExtraTimelineChange = [ui]() {
        if (!ui->restoringState) sendState(ui);
    };

    /* The global tempo register has its own channel precisely so it does NOT go
       through sendState(): it is runtime state, absent from the serialized Timeline,
       and re-sending the whole project for it would chunk the song across to the
       worker and rebuild the DSP snapshot dozens of times a second while a BPM
       spinner is dragged. The live loop atom carries it, and the DSP applies it as a
       tempo-table swap. */
    ui->app.onGlobalTempoChanged = [ui]() {
        if (!ui->restoringState) sendLoopState(ui);
    };

    /* Transport is host-driven in plugin mode (the engine follows JACK transport),
       so UI seeks are not propagated to the engine — the host's next time:Position
       resyncs the playhead display anyway. */

    ui->app.onExtraParamsChanged = [ui]() {
        if (!ui->restoringState) sendState(ui);
    };

    /* ---- Build all shared UI ---- */
    /* Suppress state-file writes while build() seeds its default tracks: the DSP
       may already have restored a project to the state file (dsp_restore), and a
       default-seeding write here would clobber it before the restore block below
       reads it back. */
    ui->restoringState = true;
    ui->app.build(ui->window, ui->song, ui->pattern, ui->instruments, ui->hostTransport);
    ui->app.disableSaveMenu(/*saveAs=*/true);

    /* ---- Mirror loop state to the DSP ----
       The standalone shares one LoopManager between the UI and the engine; here they
       are in different processes, so mode changes (LoopModeController -> transport)
       and active-set changes (Loop Editor switches, song sync) both have to be sent
       across. Send on either, so the DSP's mirror always matches what the UI shows. */
    ui->loopBridge.ui = ui;
    ui->app.loopMgr.addObserver(&ui->loopBridge);
    ui->hostTransport->setOnLoopMode([ui](bool m) {
        ui->loopMode = m;
        sendLoopState(ui);
    });
    /* The atom above is the live channel and is not persisted by the host. Mode and
       switch changes are part of the project now, so re-send the full state too —
       that is what dsp_save stores and what a reopened editor reads back. Narrow by
       design: this fires only when the saved values change, never on the several
       sync() churns a bar that Song Mode produces. */
    /* MIDI-learn bindings are part of the saved project, so a change goes to the
       DSP the same way, for dsp_save to persist. */
    ui->app.onMidiLearnChanged = [ui]() {
        if (!ui->restoringState) sendState(ui);
    };
    ui->app.onLoopStateChanged = [ui]() {
        if (!ui->restoringState) sendState(ui);
    };

    /* Loop -> Song: record the resume bar and flip the mode in one atom, so the DSP
       hands the position and the song content over on a single RT cycle. */
    ui->hostTransport->setOnEndLoopMode([ui](float bars) {
        ui->songHandoff    = true;
        ui->songHandoffBar = bars;
        ui->loopMode       = false;
        sendLoopState(ui);
    });

    /* Song -> Loop, and a scene change: the mirror of the hand-off above. The bar
       goes over and the DSP's RT thread lands it on that bar line. */
    ui->hostTransport->setOnBeginLoopMode([ui](float bars) {
        ui->loopHandoff    = true;
        ui->loopHandoffBar = bars;
        ui->loopMode       = true;
        sendLoopState(ui);
    });
    ui->hostTransport->setOnArmScene([ui](float bars) {
        ui->sceneArm    = true;
        ui->sceneArmBar = bars;
        sendLoopState(ui);
    });

    /* Song-loop (Start/End markers + toggle) lives only in the live luvie_loop atom
       (like loop mode). Ship it whenever it changes so the DSP wraps song playback
       at the seam itself — the host frame keeps rolling linearly past the End
       marker. */
    ui->app.onSongLoopChanged = [ui](bool en, float start, float end) {
        ui->songLoopEnabled  = en;
        ui->songLoopStartBar = start;
        ui->songLoopEndBar   = end;
        sendLoopState(ui);
    };

    /* Emit auditioned notes (and their note-offs) to the DSP as raw MIDI. */
    ui->app.auditioner.setMidiSink(
        [ui](const std::string& portName, const uint8_t* m, int len) {
            int portIdx = 0;
            if (auto* ov = ui->app.outputsOverlay)
                portIdx = pluginPortIndex(ov->getOutputsFull(), portName);
            sendAuditionMidi(ui, portIdx, m, len);
        });

    /* ---- Transport control (Issue #2) ----
       The transport buttons start disabled (disableTransportButtons above). The
       Transport overlay's Control setting picks how they reach the host:
         Jack       — a transport-only JACK client: pressing Play starts the JACK
                      transport, and a host set to follow it rolls.
         Ardour OSC — Ardour's OSC control surface, for Ardour without JACK
                      (typically Windows / macOS).
         Carla OSC  — Carla's OSC remote control, likewise for Carla.
         None       — the buttons stay disabled; the host's own transport drives us.
       Either way the DSP's time:Position, not the command path, moves the playhead.
       Only the selected mechanism runs: the other observer is stopped, so nothing
       polls for a JACK server while OSC is in use. Both observers run on FLTK timers
       and fd watches pumped by ui_run()'s Fl::check(). The selection is applied once
       the saved state has been restored, at the end of instantiate. */
    JackTransport::silenceLogging();
    ui->jackControl = new JackTransport;
    ui->jackControl->setTimeline(ui->song);                 // for seek() bar->frame
    ui->jackControl->awakeFn = [](void (*f)(void*), void* d) { Fl::awake(f, d); };
    ui->jackControl->onShutdown = [ui]() { ui->jackObserver->serverLost(); };
    ui->jackObserver = new JackObserver(ui->jackControl);
    ui->jackObserver->addListener([ui](JackObserver::State) { refreshTransportControl(ui); });

    ui->oscControl = new OscTransport;
    ui->oscControl->setTimeline(ui->song);                  // for seek() bar->sample
    ui->oscControl->isRolling = [ui]() { return ui->simpleTransport->isPlaying(); };
    ui->oscObserver = new OscObserver(ui->oscControl);
    ui->oscObserver->addListener([ui](OscObserver::State) { refreshTransportControl(ui); });

    ui->carlaControl = new CarlaOscTransport;
    ui->carlaControl->setTimeline(ui->song);                // for seek() bar->frame
    ui->carlaObserver = new OscObserver(ui->carlaControl);
    ui->carlaObserver->addListener([ui](OscObserver::State) { refreshTransportControl(ui); });

    if (auto* ov = ui->app.transportOverlay) {
        /* Unset in the project: JACK is the norm on Linux, and rare elsewhere. */
#if defined(_WIN32) || defined(__APPLE__)
        ov->setControl(TransportOverlay::ControlArdourOsc);
#else
        ov->setControl(TransportOverlay::ControlJack);
#endif
        ov->setOscPort(TransportOverlay::ControlArdourOsc, OscTransport::kDefaultArdourPort);
        ov->setOscPort(TransportOverlay::ControlCarlaOsc,  CarlaOscTransport::kDefaultCarlaPort);
        /* Part of the project, so a change marks the session dirty via sendState. */
        ov->onControlChanged = [ui](int) {
            applyTransportControl(ui);
            if (!ui->restoringState) sendState(ui);
        };
        ov->onOscPortChanged = [ui](int) {
            applyTransportControl(ui);
            if (!ui->restoringState) sendState(ui);
        };
    }

    /* ---- Wire port management ---- */
    if (auto* overlay = ui->app.outputsOverlay) {
        /* No new-project dialog in the plugin, so seed the default backend here:
           hosted, the only one that reaches an output is Plugin. The DSP reconciles
           its routing from the project state, so every change just re-sends the
           current state atom. */
        overlay->setDefaultBackend(MidiBackend::Plugin);
        /* The overlay already starts its inputs on Plugin in plugin mode. apply()
           opens nothing for Plugin, but it is what tells the manager which input
           each LV2 MIDI input belongs to, so injectFromHost() can route. */
        ui->app.midiIn.apply(overlay->getMidiInputs(), nullptr);
        overlay->onMidiInputsChanged = [ui]() {
            if (auto* ov = ui->app.outputsOverlay)
                ui->app.midiIn.apply(ov->getMidiInputs(), nullptr);
            if (!ui->restoringState) sendState(ui);
        };
        overlay->onMidiInputRenamed = [ui](const std::string& oldName, const std::string& newName) {
            ui->app.midiInputRenamed(oldName, newName);
            if (!ui->restoringState) sendState(ui);
        };
        overlay->onPortAdded   = [ui](const std::string&) { if (!ui->restoringState) sendState(ui); };
        overlay->onPortRemoved = [ui](const std::string&) { if (!ui->restoringState) sendState(ui); };
        overlay->onPortRenamed = [ui](const std::string&, const std::string&) { if (!ui->restoringState) sendState(ui); };
    }

    /* ---- Persist instrument-routing changes for the DSP engine ---- */
    ui->app.onInstrumentsChanged = [ui]() {
        if (!ui->restoringState) sendState(ui);
    };

    /* ---- Let File/Import and File/Export carry the outputs section ---- */
    ui->app.onCollectOutputs = [ui](AppState& state) { collectOverlayOutputs(ui, state); };
    ui->app.onApplyOutputs   = [ui](const AppState& state) {
        ui->restoringState = true;
        applyOverlayOutputs(ui, state);
        ui->restoringState = false;
        sendState(ui);
    };

    /* ---- Restore from file if available ---- */
    if (!g_stateFilePath.empty()) {
        FILE* f = fopen(g_stateFilePath.c_str(), "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (sz > 0) {
                std::vector<uint8_t> buf((size_t)sz);
                if (fread(buf.data(), 1, (size_t)sz, f) != (size_t)sz) buf.clear();
                deserializeFullState(ui, buf.data(), (uint32_t)sz);
            }
            fclose(f);
        }
    }

    /* Done restoring (deserializeFullState clears this too, but not when there was
       no file). Then send the current project once so the DSP engine picks it up —
       whether restored or freshly seeded defaults. */
    ui->restoringState = false;
    sendState(ui);
    ui->app.pushSongLoopState();   // seed the DSP with the current song-loop region
    applyTransportControl(ui);     // start the Control mechanism the project selects

    /* Return the widget pointer as the LV2UI handle */
    *widget = &ui->widget;
    return reinterpret_cast<LV2UI_Handle>(ui);
}

static void cleanup(LV2UI_Handle handle)
{
    LuvieUI* ui = reinterpret_cast<LuvieUI*>(handle);

    /* Save current state to file so the next instantiate can restore it.
       Never persist an empty (zero-track) session: a valid session always has at
       least one track, so an empty one would only be a transient/uninitialised
       state. Writing it would poison the file and make the next open show no
       tracks (see deserializeFullState). */
    if (!g_stateFilePath.empty() && ui->song && !ui->song->get().tracks.empty()) {
        std::string json = serializeStateToString(ui);
        if (!json.empty()) {
            FILE* f = fopen(g_stateFilePath.c_str(), "wb");
            if (f) {
                fwrite(json.c_str(), 1, json.size(), f);
                fclose(f);
            }
        }
    }

    delete ui;
}

static void port_event(LV2UI_Handle handle, uint32_t port_index,
                       uint32_t /*buffer_size*/, uint32_t /*format*/,
                       const void* buffer)
{
    LuvieUI* ui = reinterpret_cast<LuvieUI*>(handle);
    if (port_index != PORT_OUT)
        return;

    const LV2_Atom* atom = static_cast<const LV2_Atom*>(buffer);

    /* The single output port carries time:Position (for the playhead), the MIDI
       events going to the instrument, state:StateChanged (for the host), and our
       own relay of whatever MIDI the host sent the plugin. Only the last two
       concern the UI; MIDI and StateChanged atoms fall through and are ignored. */
    if (atom->type != ui->atom_Object && atom->type != ui->atom_Blank)
        return;

    const LV2_Atom_Object* obj = reinterpret_cast<const LV2_Atom_Object*>(atom);

    /* MIDI the DSP received from the host and passed on. This is the plugin-mode
       equivalent of MidiInputManager's Jack/Native callbacks, except that it is
       already on the UI thread, so it goes straight to the sink with no ring. */
    if (obj->body.otype == ui->luvie_midi_in_urid) {
        const LV2_Atom* bytes = nullptr;
        const LV2_Atom* input = nullptr;
        lv2_atom_object_get(obj, ui->luvie_midi_bytes_urid, &bytes,
                                 ui->luvie_midi_input_urid, &input, 0);
        /* Absent from a DSP that predates the extra inputs: that was input 1. */
        int lv2Input = 0;
        if (input && input->type == ui->atom_Int)
            lv2Input = reinterpret_cast<const LV2_Atom_Int*>(input)->body;
        if (!bytes || bytes->size < 1) return;
        const uint8_t* msg = static_cast<const uint8_t*>(LV2_ATOM_BODY_CONST(bytes));
        if (luvieDebug())
            fprintf(stderr, "[luvie] ui got midi_in relay: %02X %02X (size %u)\n",
                    msg[0], bytes->size > 1 ? msg[1] : 0, bytes->size);
        ui->app.midiIn.injectFromHost(lv2Input, msg, static_cast<int>(bytes->size));
        return;
    }

    if (!ui->simpleTransport || obj->body.otype != ui->time_Position)
        return;

    const LV2_Atom_Long*  aBar   = nullptr;
    const LV2_Atom_Float* aBeat  = nullptr;
    const LV2_Atom_Float* aBpb   = nullptr;
    const LV2_Atom_Float* aSpeed = nullptr;
    const LV2_Atom_Float* aRate  = nullptr;
    lv2_atom_object_get(obj,
        ui->time_bar,         &aBar,
        ui->time_barBeat,     &aBeat,
        ui->time_beatsPerBar, &aBpb,
        ui->time_speed,       &aSpeed,
        ui->param_sampleRate, &aRate,
        0);

    /* Added by our DSP so an OSC seek can be given in samples. */
    if (aRate && ui->oscControl)
        ui->oscControl->setSampleRate(aRate->body);
    if (aRate && ui->carlaControl)
        ui->carlaControl->setSampleRate(aRate->body);

    if (!aBar && !aBeat)
        return;

    float bar     = aBar  ? (float)aBar->body  : 0.0f;
    float barBeat = aBeat ? aBeat->body         : 0.0f;
    float bpb     = aBpb  ? aBpb->body          : 4.0f;
    bool  playing = aSpeed && aSpeed->body != 0.0f;

    /* Convert bar + barBeat to an absolute bar position (fractional bars) */
    float bars = bar + barBeat / bpb;
    ui->simpleTransport->syncFromHost(bars, playing);
    if (ui->app.bottomPane) ui->app.bottomPane->syncPlayState();
}

static const void* extension_data(const char* uri)
{
    (void)uri;
    return nullptr;
}

static const LV2UI_Descriptor descriptor = {
    "https://github.com/benbriedis/luvie/luvie_ui",
    instantiate,
    cleanup,
    port_event,
    extension_data
};

LV2_SYMBOL_EXPORT const LV2UI_Descriptor* lv2ui_descriptor(uint32_t index)
{
    return index == 0 ? &descriptor : nullptr;
}
