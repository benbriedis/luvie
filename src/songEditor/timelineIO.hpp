// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "timeline.hpp"
#include "midiBackend.hpp"
#include <array>
#include <map>
#include <string>
#include <vector>

struct JackOutput {
    std::string portName; // name of our registered MIDI output port
    MidiBackend backend = MidiBackend::Jack;  // where the port sends (Jack/Native/Debug)
    bool        midi2   = false;  // MIDI 2.0 (UMP) rather than MIDI 1.0; Jack or Native
};

// One MIDI input port. Jack/Native/Plugin only — Debug is an output-only sink.
// The name is what the Jack and Native ports register under, and what instruments
// refer to it by; hosted, a Plugin input is shown as the LV2 input it maps to
// (see pluginPorts.hpp) and the name only decides the order.
struct MidiInputPort {
    std::string name;
    MidiBackend backend = MidiBackend::Jack;
};

// The input a project starts with, and what a project saved when Luvie had a
// single MIDI input migrates to.
inline constexpr const char* kDefaultMidiInputName = "midi_in";

// A hardware control, as MIDI learn identifies it. Learned from, and read from,
// any of the project's MIDI inputs, and the input and channel are not part of it:
// a bound control drives its lane from whichever device sends it. num is the CC
// number and is unused for the other kinds.
enum class MidiSrcKind { None, CC, PitchBend, Pressure };
struct MidiSrc {
    MidiSrcKind kind = MidiSrcKind::None;
    int         num  = 0;
    bool operator==(const MidiSrc& o) const {
        return kind == o.kind && (kind != MidiSrcKind::CC || num == o.num);
    }
    bool operator!=(const MidiSrc& o) const { return !(*this == o); }
};
// Param-lane type ("Modulation", "Pitch", ...) -> the control that drives it. One
// binding per type for the whole project: every pattern's lane of that type and the
// Song Editor's share it.
using MidiLearnBindings = std::map<std::string, MidiSrc>;
// What a new project starts with: the two controls nearly every keyboard has.
inline MidiLearnBindings defaultMidiLearnBindings() {
    return { {"Pitch",      {MidiSrcKind::PitchBend, 0}},
             {"Modulation", {MidiSrcKind::CC,        1}} };
}

// A button on a controller that switches the Loop Editor to a scene: a note, a CC
// or a program change. Unlike MidiSrc the input and channel are part of it. A
// trigger is often a note, and a pad bound on one device must not take that note
// away from a keyboard playing on another.
//
// A CC trigger also keeps the value it was learned with. Controllers often give a
// row of buttons one CC and tell them apart by value, and without it every button
// in the row would be the same trigger. See SceneTriggerMap::handle() for when the
// value is matched.
enum class MidiTriggerKind { None, Note, CC, Program };
struct MidiTrigger {
    MidiTriggerKind kind    = MidiTriggerKind::None;
    int             num     = 0;   // note, CC or program number
    int             channel = 0;   // 0-15
    std::string     input;         // MidiInputPort::name
    int             value   = -1;  // CC only: the value learned; -1 otherwise
    // The same key, pad or controller, whatever the value.
    bool sameControl(const MidiTrigger& o) const {
        return kind == o.kind && num == o.num && channel == o.channel && input == o.input;
    }
    bool operator==(const MidiTrigger& o) const { return sameControl(o) && value == o.value; }
    bool operator!=(const MidiTrigger& o) const { return !(*this == o); }
};

// Keyboard split: which part of the keyboard an instrument is played from. Each
// instrument takes one side; the other side is a second instrument, set up on the
// same input with the opposite split and the same split point (plus or minus one).
enum class KeySplit { None, Upper, Lower };

// Whether `note` is on an instrument's side of its split. Upper takes splitNote
// and everything above it; Lower splitNote and everything below.
inline bool keySplitAccepts(KeySplit split, int splitNote, int note)
{
    switch (split) {
        case KeySplit::Upper: return note >= splitNote;
        case KeySplit::Lower: return note <= splitNote;
        default:              return true;
    }
}

// The key an instrument plays for key `key` of its keyboard: moved by whole octaves and
// by notes, which are simply keys, whatever they are tuned to. -1 past either end of
// the MIDI range.
inline constexpr int kMaxTransposeOctaves = 5;
inline constexpr int kMaxTransposeNotes   = 11;
inline int transposedKey(int key, int octaves, int notes)
{
    const int k = key + 12 * octaves + notes;
    return k < 0 || k > 127 ? -1 : k;
}

struct JackInstrument {
    int         id                = 0;   // timeline Instrument ID (0 if unset)
    std::string name;
    std::string portName;
    int         midiChannel       = 1;
    std::map<int, std::string> drumMap;
    bool        isDrum            = false;
    int         programNumber     = -1;  // -1 = not set; 0-127 = MIDI program
    int         bankMsb           = -1;  // -1 = not set; 0-127 = CC#0 value
    int         bankLsb           = -1;  // -1 = not set; 0-127 = CC#32 value
    int         gm1Instrument     = -1;  // last GM1 instrument selected from the dropdown
    // Where the instrument is played from: MIDI arriving anywhere else is ignored
    // while one of its patterns is being edited (or its track is selected).
    std::string inputName;               // MidiInputPort::name
    int         inputChannel      = 0;   // 0 = Any; 1-16 = that channel alone
    KeySplit    split             = KeySplit::None;
    int         splitNote         = 60;  // lowest note (Upper) or highest (Lower)
    // Whether what is played on its input is sent straight on to its output, as
    // played — heard whether or not any of its patterns is being edited or recorded.
    bool        passThrough       = true;
    // Moves the keys played on its input, on this side of the split, before anything
    // else has them: what is heard, lit and recorded is the moved key.
    int         transposeOctaves  = 0;
    int         transposeNotes    = 0;
};

// App-level state that gets persisted to / loaded from disk.
struct AppState {
    Timeline timeline;
    int  transport = -1;  // clock source: 0=Host, 1=Internal, 2=Jack; -1=unset
    // Plugin mode: how the transport buttons reach the host (TransportOverlay::Control:
    // 0=Jack, 1=Ardour OSC, 2=None, 3=Carla OSC; -1=unset, i.e. the platform default)
    // and the OSC ports of Ardour's surface and of Carla.
    int  transportControl = -1;
    int  oscPort          = 3819;
    int  carlaOscPort     = 22752;
    MidiBackend defaultPortBackend = MidiBackend::Jack;  // type assigned to newly added ports
    std::vector<JackOutput> jackOutputs;
    std::vector<JackInstrument> jackInstruments;
    // Empty until loaded: appStateFromJsonString() fills in the default (and
    // migrates the old single "midiInput"), so a loaded state always has at least
    // one input.
    std::vector<MidiInputPort>  midiInputs;
    // Starts at the defaults so a project saved before MIDI learn existed, which
    // has no "midiLearn" key, loads with them rather than with nothing bound.
    MidiLearnBindings midiLearn = defaultMidiLearnBindings();

    // Song/Loop mode, and in Loop mode which patterns the Loop Editor has switched
    // on. The LoopManager is otherwise runtime-only state, but these two survive so
    // a project reopens in the mode it was left in with the same loops running.
    // Anchors are deliberately not saved: on load every loop starts at bar 0.
    // activeLoopPatterns is meaningless (and left empty) in Song mode, where the
    // active set is derived from the timeline by LoopManager::sync().
    bool             loopMode = false;
    std::vector<int> activeLoopPatterns;   // pattern IDs, ascending

    // The Loop Editor's scenes. Scene S is not here: it is the song-linked scene, and
    // the set it shows is already saved as activeLoopPatterns above. Scenes 1-8 are
    // the user's own — the song never writes them — so each is its own pattern-id
    // list, ascending. Like the fields above these are otherwise runtime-only state,
    // and anchors are not saved here either, for the same reason.
    // A project saved before scenes existed loads with empty scenes and Scene S
    // shown, which is exactly what those sessions were. One saved when there were
    // only four loads with Scenes 5-8 empty.
    static constexpr int kUserScenes = 8;
    std::array<std::vector<int>, kUserScenes> scenes;
    int currentScene = 0;   // 0 = Scene S, 1-8; the scene the Loop Editor shows
    // The MIDI triggers for the scenes: the one that switches to each scene, Scene S
    // first, then the Next, Previous and First scene triggers the scenes share, then
    // the transport's Play/Pause and Rewind (see SceneTriggerMap). Kind None where
    // there is none, which is every slot in a project saved before triggers existed.
    std::array<MidiTrigger, kUserScenes + 1 + 3 + 2> sceneTriggers;
    // The Loop Editor's pattern triggers, by pattern id: each toggles its pattern.
    // Empty in a project saved before they existed.
    std::map<int, MidiTrigger> patternTriggers;
    // The instrument whose notes set the Harmony Editor's base note, or -1 for
    // none — which is what a project saved before it existed loads as.
    int harmonyRootTrigger = -1;

    // Loop Mode's own time signature, set in the Loop Editor. It decides how long a
    // Loop-Mode bar is — and so where a scene switch lands — independently of the
    // song's markers. top < 0 means "follow the song", which is what a project saved
    // before it existed loads as, so its Loop mode behaves exactly as before.
    int loopSigTop    = -1;
    int loopSigBottom = 4;
    int loopSigBeat   = 0;   // timeSettings::BeatUnit index

    // Song-mode loop: the song editor's Start/End markers + the loop toggle. Like
    // the fields above these are otherwise runtime-only, but persisting them lets a
    // project reopen with the same loop region armed. Columns are 0-based; End is
    // the last looped column (inclusive), matching LoopRuler. songLoopEndCol < 0
    // means "not saved" — leave the ruler at its default.
    bool             songLoopEnabled  = false;
    int              songLoopStartCol = 0;
    int              songLoopEndCol   = -1;
};

// Serialize/deserialize AppState to/from a JSON string.
std::string appStateToJsonString(const AppState& state);
bool appStateFromJsonString(const std::string& jsonStr, AppState& state);

// Save/load the full AppState to/from a JSON file.
// Return true on success.
bool saveAppState(const AppState& state, const std::string& filePath);
bool loadAppState(const std::string& filePath, AppState& state);
