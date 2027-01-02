// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include <FL/Fl.H>
#include <FL/Fl_Native_File_Chooser.H>
#include "modern/modernDialog.hpp"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include "appIcon.hpp"
#include "appWindow.hpp"
#include "internalTransport.hpp"
#include "midiScheduler.hpp"
#include "rtThread.hpp"
#include "jackTransport.hpp"
#include "transportRouter.hpp"
#include "jackObserver.hpp"
#include "observableSong.hpp"
#include "observablePattern.hpp"
#include "observableInstrument.hpp"
#include "patternPanel.hpp"
#include "transport.hpp"
#include "harmonyLabels.hpp"
#include "luvieApp.hpp"
#include "outputsOverlay.hpp"
#include "portRegistry.hpp"
#include "port.hpp"
#include "playhead.hpp"
#include "chords.hpp"
#include "transportOverlay.hpp"
#include "startupOverlay.hpp"
#include "drumPatternEditor.hpp"
#include "songEditor.hpp"
#include "itimelineobserver.hpp"
#include "nsm.hpp"
#include "timelineIO.hpp"
#include "session/sessionManager.hpp"
#include "session/standaloneSession.hpp"
#include "session/nsmSession.hpp"
#include "session/dirtyTracker.hpp"
#include "luvieVersion.hpp"
#include <memory>
#include "uiFont.hpp"

static void printUsage(FILE* out) {
    fprintf(out,
            "Usage: luvie [options] [project-file]\n\n"
            "Options:\n"
            "  --verbose        Print notes and parameter changes during playback\n"
            "  --test           Use internal transport and debug MIDI output;\n"
            "                   skip JACK (implies --verbose; no project file allowed)\n"
            "  --exit-after N   Close the window and quit after N seconds (testing)\n"
            "  -h, --help       Show this help message\n"
            "  --version        Show version information\n\n"
            "Arguments:\n"
            "  project-file     Path to a .luvie project file to open on startup\n"
#ifdef LUVIE_HAVE_NSM
            "\nEnvironment:\n"
            "  NSM_URL          Connect to a Non Session Manager at this OSC address\n"
#endif
            );
}

static int luvieMain(int argc, char **argv);

int main(int argc, char **argv) {
    const int rc = luvieMain(argc, argv);
    // Every local of luvieMain() is gone by now, JackObserver included. If a JACK
    // connect is still stuck in a wedged server (see JackObserver), skip the
    // libraries' exit-time finalizers: PipeWire's would wait on that thread forever.
    if (JackObserver::strandedConnects() > 0) {
        fflush(nullptr);
        std::_Exit(rc);
    }
    return rc;
}

static int luvieMain(int argc, char **argv) {
#ifdef __linux__
    /* Force FLTK to use X11 (not native Wayland). FLTK 1.5's Wayland backend
       does not cleanly destroy a toplevel on hide(), so under a session manager
       the GUI window can't be hidden/re-shown via NSM's optional-gui "eye" (the
       dock icon lingers and the window won't remap). X11 (via XWayland on
       Wayland sessions) destroys/recreates windows properly. The `fl_disable_wayland`
       symbol only works for shared objects (the LV2 plugin uses it); for an
       executable FLTK honours FLTK_BACKEND. Set it before any FLTK display init,
       leaving an explicit user override in place.
       Linux-only: FLTK has a single native backend on macOS (Cocoa) and Windows
       (GDI), so there is nothing to choose between — and setenv is POSIX. */
    setenv("FLTK_BACKEND", "x11", 0);
#endif

    bool  verbose = false;
    bool  testMode = false;
    /* Quit automatically after this many seconds, if positive. Exists for the CI
       smoke test (see the `smoke` test in src/CMakeLists.txt): it exercises full
       startup and — because it closes the window rather than calling exit() — the
       whole teardown path, which is where the destruction-order hazard noted below
       would show up. Negative means "run until the user closes the window". */
    float exitAfter = -1.0f;
    std::string projectPath;   // optional CLI project file (standalone only)

    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            printUsage(stdout);
            return 0;
        } else if (arg == "--version") {
            printf("luvie %s\n", LUVIE_VERSION);
            return 0;
        } else if (arg == "--verbose")
            verbose = true;
        else if (arg == "--test")
            testMode = verbose = true;
        else if (arg == "--exit-after") {
            if (i + 1 >= argc) {
                fprintf(stderr, "Error: --exit-after needs a number of seconds.\n");
                return 1;
            }
            exitAfter = strtof(argv[++i], nullptr);
            if (!(exitAfter > 0.0f)) {
                fprintf(stderr, "Error: --exit-after needs a positive number of "
                                "seconds (got \"%s\").\n", argv[i]);
                return 1;
            }
        }
        else if (!arg.empty() && arg[0] != '-') {
            if (!projectPath.empty()) {
                fprintf(stderr, "luvie: unexpected extra argument \"%s\"\n\n", argv[i]);
                printUsage(stderr);
                return 1;
            }
            projectPath = arg;   // first non-flag arg treated as project file
        }
        else {
            fprintf(stderr, "luvie: unrecognised option \"%s\"\n\n", argv[i]);
            printUsage(stderr);
            return 1;
        }
    }

    // --test runs a self-contained internal session; pairing it with a named
    // project file on the command line is contradictory, so reject it.
    if (testMode && !projectPath.empty()) {
        fprintf(stderr,
                "Error: --test cannot be used together with a project file "
                "(\"%s\").\n", projectPath.c_str());
        return 1;
    }

    // Before anything is drawn, but after the arguments: setting a font opens the
    // display, and --version and --help must work without one (the package test
    // runs `luvie --version` with no display).
    uiFont::install();

    // Match the WM_CLASS to luvie.desktop so the desktop/dock shows the Luvie
    // icon for our windows (and drops it when the window is hidden under NSM).
    Fl_Window::default_xclass("luvie");
    // ...and give the windows the icon directly too, for the desktops and the
    // run-from-anywhere cases where that match never happens. Must precede the
    // first show(); FLTK only writes the icon property when a window is mapped.
    setAppIcon();

    ObservableSong songTimeline(120.0f, 4, 4);
    ObservablePattern patternObs(&songTimeline);
    ObservableInstrument instrObs(&songTimeline);

    // The UI holds a single stable transport pointer (the router); we swap the
    // backing clock source (Internal vs JACK) behind it at runtime.
    // Quiet JACK's connection-failure logging during the availability poll,
    // unless the user asked for verbose output.
    if (!verbose) JackTransport::silenceLogging();

    JackTransport   jackTransport;
    TransportRouter router;
    JackObserver    jackObserver(&jackTransport);
    PortRegistry    portReg(&jackTransport);   // owns the live Port objects (Jack/Native/Debug)
    // Delivers the engines' timestamped MIDI to every port without a JACK buffer of
    // its own (Native/Debug always; Jack ports too under the Internal clock). After
    // portReg, which its sender thread sends through, so it is destroyed first.
    MidiScheduler   midiSched([&portReg](const char* port, const uint8_t* data, int len,
                                         int32_t pitch79) {
        portReg.sendRaw(port, data, len, pitch79);
    });
    // The Internal clock: the same Sequencer engine as JACK's, on its own RT thread.
    // It observes the timeline as jackTransport does, so an edit rebuilds a snapshot
    // for each engine — cheap next to the edit, and it keeps both ready to take over.
    InternalTransport internalTransport;
    bool            jackUp = false;   // set once JACK has been opened + wired up
    bool            newProject = true;   // cleared once an existing project loads

    jackTransport.setScheduler(&midiSched);
    internalTransport.setTimeline(&songTimeline);
    internalTransport.start(&midiSched);
    router.setActive(&internalTransport);
    ITransport* transport = &router;
    // Keep the playhead musically anchored across tempo edits (see
    // ObservableSong::reanchoringTempo). The stable router pointer is used so
    // re-anchoring survives clock-source swaps (Internal vs JACK).
    songTimeline.setTransport(&router);

    LuvieApp app;

    // Shuts both engines down while everything they touch still exists. Declared
    // after app (and before the window, which must stay last), so it is destroyed
    // before app and before the transports and scheduler declared above:
    //   - their threads stop first: jackTransport.close() ends JACK's process
    //     callbacks, which with the Internal engine are the scheduler's only producers;
    //   - they let go of app.loopMgr, whose observer list a Sequencer's destructor
    //     would otherwise reach into after app has gone.
    struct EngineStopper {
        InternalTransport& internal;
        JackTransport&     jack;
        ~EngineStopper() {
            internal.stop();
            jack.close();
            internal.setLoopManager(nullptr);
            jack.setLoopManager(nullptr);
        }
    } engineStopper{internalTransport, jackTransport};

    // Declared after everything the widget tree points at — the observables, the
    // transports, the port registry, and app itself (whose LoopManager member the
    // editors observe). Locals are destroyed in reverse, so the window, and with
    // it every widget, is torn down first. Widget destructors call removeObserver()
    // on those objects, which is a use-after-free once they have gone. Keep this
    // declaration last of the group.
    AppWindow window(LuvieApp::winW, LuvieApp::defaultWinH());
    window.color(bgColor());
    window.end();

    app.verbose = verbose;

    if (verbose) {
        app.getPitchName = [&](int pitch) {
            return noteName(pitch, app.patternPanel->rootPitch(),
                                   chordIndexForHash(app.patternPanel->chordHash()),
                                   app.patternPanel->isSharp());
        };
    }

    // Output routing for one-off sends (auditioning, MIDI pass-through). Lambdas read
    // live state at send time, so they're safe to set before build() populates widgets.
    app.portRegistry = &portReg;
    app.instrRoute = [&app](int instrumentId) -> MidiInstrRoute {
        if (!app.outputsOverlay) return {};
        for (const auto& ci : app.outputsOverlay->getInstruments())
            if (ci.id == instrumentId) return { ci.portName, ci.midiChannel - 1 };
        return {};
    };

    app.build(&window, &songTimeline, &patternObs, &instrObs, transport);
    internalTransport.setLoopManager(&app.loopMgr);


    // --- JACK port management ---------------------------------------------
    OutputsOverlay* connOverlay = app.outputsOverlay;

    // Debug ports print note names; map a MIDI pitch → e.g. "C4".
    portReg.debugPitchName = [](int midi) -> std::string {
        static const char* names[12] = {"C","C#","D","D#","E","F",
                                         "F#","G","G#","A","A#","B"};
        if (midi < 0) midi = 0;
        return std::string(names[midi % 12]) + std::to_string(midi / 12 - 1);
    };

    // Helper: send program change (+ bank select) for all instruments that have one
    // set, through whichever backend their port uses.
    auto sendAllProgramChanges = [&]() {
        if (!connOverlay) return;
        for (const auto& ci : connOverlay->getInstruments()) {
            if (ci.programNumber < 0 && ci.bankMsb < 0 && ci.bankLsb < 0) continue;
            if (Port* p = portReg.find(ci.portName))
                p->programChange(ci.midiChannel - 1, ci.bankMsb, ci.bankLsb, ci.programNumber);
        }
    };

    auto midiInIsJack = [&]() {
        if (!connOverlay) return false;
        for (const auto& in : connOverlay->getMidiInputs())
            if (in.backend == MidiBackend::Jack) return true;
        return false;
    };

    // JACK is "wanted" (observer running) if the clock is Jack, any port outputs to
    // Jack, or the MIDI input is Jack. --test skips JACK entirely (per --help).
    auto updateJackWanted = [&]() {
        if (testMode) { jackObserver.stop(); return; }
        bool wantJack = portReg.anyJack() || midiInIsJack();
        if (app.transportOverlay && app.transportOverlay->selection() == 2) wantJack = true;
        if (wantJack) jackObserver.start();
        else          jackObserver.stop();
    };

    // Whether the engine or sender thread was refused real-time priority (known once
    // both have started). Said once on stderr, as Ardour's backends do; the alert
    // below appears only while timing actually depends on those threads.
    const bool rtRefused = !internalTransport.realtime() || !midiSched.realtime();
    std::string rtAlert = "No real-time priority: MIDI timing may suffer under load.";
    if (*rtPromotionAdvice()) rtAlert += std::string(" ") + rtPromotionAdvice();
    if (rtRefused) fprintf(stderr, "[luvie] %s\n", rtAlert.c_str());

    // Refresh the transport-bar alert indicator. Three JACK-related alerts can be
    // active; each clears once JACK connects or its own trigger goes away: the clock
    // source moves off Jack, the last Jack MIDI output goes away, or the MIDI input
    // moves off Jack / Record is disarmed. A fourth reports missing real-time
    // priority while Luvie's own threads time the output: under the Internal clock
    // (every port), or under JACK for any Native/Debug port. JACK ports under the
    // JACK clock are written by JACK's own thread, whose priority JACK sees to.
    auto updateAlerts = [&]() {
        if (!app.bottomPane) return;
        bool jackDown    = jackObserver.state() != JackObserver::State::Up;
        bool clockIsJack = app.transportOverlay && app.transportOverlay->selection() == 2;
        // A wedged server (e.g. a hung PipeWire) is there but never answers, which
        // the user fixes differently from one that isn't running at all.
        const bool unresponsive = jackObserver.serverUnresponsive();
        const std::string why = unresponsive
            ? " but the JACK server is not responding" : " but JACK is not running";
        std::vector<std::string> alerts;
        if (clockIsJack && jackDown)
            alerts.push_back("Jack transport selected" + why);
        if (portReg.anyJack() && jackDown)
            alerts.push_back("Jack MIDI output in use" + why);
        if (midiInIsJack() && app.anyRecordArmed() && jackDown)
            alerts.push_back("Recording from Jack MIDI input" + why);
        // A missing server is self-explanatory (start one); a hung one is not, so
        // say what to do. Only when something above actually wants JACK.
        if (unresponsive && !alerts.empty())
            for (auto& line : JackObserver::unresponsiveAdvice())
                alerts.push_back(std::move(line));
        if (rtRefused && (router.active() != &jackTransport || portReg.anyNonJack()))
            alerts.push_back(rtAlert);
        // A MIDI 2.0 port its backend would not make: a JACK without UMP ports
        // (only PipeWire's JACK has them), or a system MIDI layer without MIDI 2.0.
        for (const auto& f : portReg.failedPorts(!jackDown))
            alerts.push_back("MIDI 2.0 port \"" + f.name + "\" could not be created: " + f.why);
        app.bottomPane->setAlerts(alerts);
    };

    // Red "JACK server not running" (or "not responding") line shows while a Jack
    // port exists but JACK is down.
    auto updateJackWarning = [&]() {
        if (connOverlay)
            connOverlay->setJackWarning(portReg.anyJack() &&
                                        jackObserver.state() != JackObserver::State::Up,
                                        jackObserver.serverUnresponsive());
        updateAlerts();
    };

    // Open (or reopen) the MIDI inputs to match the overlay. Separate from
    // syncPorts() because the inputs are not part of the Port set: they have their
    // own resources and backends, and a change to one does not affect the other.
    auto syncMidiInput = [&]() {
        if (!connOverlay) return;
        app.midiIn.apply(connOverlay->getMidiInputs(), &jackTransport);
        updateJackWanted();
        updateAlerts();
    };
    // Whichever backend is open, its events are queued lock-free on a thread we do
    // not own and drained here, on the FLTK main thread. Set once, unconditionally:
    // the RtMidi backend has a thread of its own and needs this whether or not a
    // JACK server ever appears, so it cannot live in activateJack() below.
    app.midiIn.awakeFn = [](void (*f)(void*), void* d) { Fl::awake(f, d); };
    app.onRecordArmChanged = [&]() { updateAlerts(); };

    // Reconcile the Port set with the overlay, then refresh JACK want/warning state.
    // Messages still queued for a port that goes away are dropped by sendRaw().
    auto syncPorts = [&]() {
        if (!connOverlay) return;
        portReg.reconcile(connOverlay->getOutputsFull());
        updateJackWanted();
        updateJackWarning();
    };


    // Instrument routing for both engines. The Internal one always; JACK's once its
    // client is up (activateJack re-runs this then).
    app.onInstrumentsChanged = [&]() {
        if (!connOverlay) return;
        std::vector<Sequencer::InstrumentRouting> routings;
        const auto outputs = connOverlay->getOutputsFull();
        for (const auto& ci : connOverlay->getInstruments()) {
            bool midi2 = false;
            for (const auto& o : outputs)
                if (o.portName == ci.portName) { midi2 = backendSupportsMidi2(o.backend) && o.midi2; break; }
            routings.push_back({ci.id, ci.portName, ci.midiChannel,
                                ci.programNumber, ci.bankMsb, ci.bankLsb, midi2});
        }
        internalTransport.setInstruments(routings);
        if (jackUp) jackTransport.setInstruments(routings);
    };

    if (connOverlay) {
        connOverlay->onPortAdded         = [&](const std::string&) { syncPorts(); };
        connOverlay->onPortRemoved       = [&](const std::string&) { syncPorts(); };
        connOverlay->onPortBackendChanged = [&]() {
            syncPorts();
            // A port's protocol decides how its instruments' notes are sent.
            if (app.onInstrumentsChanged) app.onInstrumentsChanged();
        };
        connOverlay->onMidiInputsChanged  = [&]() { syncMidiInput(); };
        connOverlay->onMidiInputRenamed   = [&](const std::string& oldName,
                                                const std::string& newName) {
            app.midiInputRenamed(oldName, newName);
        };
        connOverlay->onPortRenamed = [&](const std::string& oldName, const std::string& newName) {
            portReg.rename(oldName, newName);
            if (app.onInstrumentsChanged) app.onInstrumentsChanged();
            updateJackWarning();
        };
        connOverlay->onProgramChanged = [&](const std::string&) {
            if (app.onInstrumentsChanged) app.onInstrumentsChanged();
            sendAllProgramChanges();
        };
    }

    // Helper: load ports + instruments from a saved state into the overlay and
    // reconcile the live Port set to match.
    auto applyLoadedOutputs = [&](const AppState& state) {
        if (!connOverlay) return;
        connOverlay->setDefaultBackend(state.defaultPortBackend);
        connOverlay->setOutputs(state.jackOutputs);
        // Inputs before instruments: an instrument naming an input that is not
        // there yet would be moved onto the first one.
        connOverlay->setMidiInputs(state.midiInputs);
        std::vector<OutputsOverlay::InstrumentInfo> instrs;
        for (const auto& c : state.jackInstruments)
            instrs.push_back({c.id, c.name, c.portName, c.midiChannel, c.drumMap,
                              c.isDrum, c.programNumber, c.bankMsb, c.bankLsb,
                              c.gm1Instrument, c.inputName, c.inputChannel,
                              c.split, c.splitNote, c.passThrough,
                              c.transposeOctaves, c.transposeNotes});
        connOverlay->setInstruments(instrs);
        app.pushInstruments();
        syncPorts();
        syncMidiInput();
        if (app.onInstrumentsChanged) app.onInstrumentsChanged();
        sendAllProgramChanges();
    };

    // Helper: fill jackOutputs and jackInstruments in an AppState from the overlay.
    auto collectOutputs = [&](AppState& state) {
        if (!connOverlay) return;
        state.defaultPortBackend = connOverlay->getDefaultBackend();
        state.jackOutputs = connOverlay->getOutputsFull();
        state.midiInputs  = connOverlay->getMidiInputs();
        state.jackInstruments.clear();
        for (const auto& ci : connOverlay->getInstruments())
            state.jackInstruments.push_back({ci.id, ci.name, ci.portName, ci.midiChannel, ci.drumMap,
                                             ci.isDrum,
                                             ci.programNumber, ci.bankMsb, ci.bankLsb,
                                             ci.gm1Instrument, ci.inputName, ci.inputChannel,
                                             ci.split, ci.splitNote, ci.passThrough,
                                             ci.transposeOctaves, ci.transposeNotes});
    };

    // Let the menu's Import/Export include the outputs section.
    app.onApplyOutputs   = [&](const AppState& state) { applyLoadedOutputs(state); };
    app.onCollectOutputs = [&](AppState& state)       { collectOutputs(state); };

    // The single AppState collector, shared by every save path (standalone +
    // NSM). Handed to the SessionManager so that layer needs no app internals.
    auto collectState = [&]() -> AppState {
        AppState state;
        state.timeline = songTimeline.get();
        if (app.transportOverlay) state.transport = app.transportOverlay->selection();
        collectOutputs(state);
        state.loopMode           = app.isLoopMode();
        state.activeLoopPatterns = app.activeLoopPatterns();
        state.scenes             = app.sceneSets();
        state.currentScene       = app.shownScene();
        app.loopTimeSig(state.loopSigTop, state.loopSigBottom, state.loopSigBeat);
        app.songLoopState(state.songLoopEnabled, state.songLoopStartCol, state.songLoopEndCol);
        state.midiLearn = app.midiLearn.bindings();
        state.sceneTriggers = app.sceneTriggers.triggers();
        state.patternTriggers = app.sceneTriggers.patternTriggers();
        state.harmonyRootTrigger = app.harmonyRootTrigger();
        return state;
    };

    // Apply a loaded AppState into the live app. Shared by the CLI-path load and
    // the NSM open handler. Callers suppress dirty tracking around this, since
    // loadTimeline() fires onTimelineChanged().
    auto applyLoadedState = [&](const AppState& state) {
        songTimeline.resetGlobalTempo();   // a jam tempo is the session's, not this song's
        songTimeline.loadTimeline(state.timeline);
        applyLoadedOutputs(state);
        if (state.transport >= 0 && !app.pluginMode && app.transportOverlay)
            app.transportOverlay->setSelection(state.transport);
        // After the timeline: restoring the mode gates sync() off, and loadTimeline
        // above fires the sync that would otherwise repopulate the active set.
        app.applyLoopState(state.loopMode, state.activeLoopPatterns);
        // Before the scenes: the meter decides how long a Loop-Mode bar is, and a
        // scene applied on entry anchors against it.
        app.applyLoopTimeSig(state.loopSigTop, state.loopSigBottom, state.loopSigBeat);
        // After the mode has settled: a scene only sounds once Loop mode is in force.
        app.applyScenes(state.scenes, state.currentScene);
        app.applySongLoop(state.songLoopEnabled, state.songLoopStartCol, state.songLoopEndCol);
        app.midiLearn.setBindings(state.midiLearn);
        app.applyTriggers(state);
        app.setHarmonyRootTrigger(state.harmonyRootTrigger);
    };

    // --- Transport selection ----------------------------------------------
    // One-time JACK wiring, run when the server first becomes available.
    auto activateJack = [&]() {
        if (jackUp) return;
        jackUp = true;
        jackTransport.setTimeline(&songTimeline);
        jackTransport.setLoopManager(&app.loopMgr);
        app.pushSongLoopState();   // re-send the loop region now the client is up
        jackTransport.onTransportEvent = [&]() {
            Fl::awake([](void* data) {
                static_cast<Transport*>(data)->syncPlayState();
            }, app.bottomPane);
        };
        // Server vanished: clear jackUp so a reconnect re-runs this wiring (ports,
        // instruments, program changes) on the fresh client, and hand off to the
        // observer to drop back to polling. onShutdown fires from a JACK-internal
        // thread, so marshal it to the FLTK main thread via Fl::awake.
        jackTransport.awakeFn = [](void (*f)(void*), void* d) { Fl::awake(f, d); };
        // app.midiIn.awakeFn is deliberately not set here — see syncMidiInput above.
        jackTransport.onShutdown = [&]() {
            jackUp = false;
            jackObserver.serverLost();
        };
        portReg.reregisterJack();   // (re)register Jack ports on the fresh client
        app.midiIn.reregisterJack(); // and the input ports, which are registered the same way
        if (app.onInstrumentsChanged) app.onInstrumentsChanged();
        sendAllProgramChanges();
    };

    // React to JACK availability changes from the observer. The clock/transport-UI
    // effects only apply when the *clock source* is Jack; a Jack output port alone
    // keeps the observer running (to register ports + warn) without hijacking the clock.
    jackObserver.addListener([&](JackObserver::State s) {
        bool clockIsJack = app.transportOverlay && app.transportOverlay->selection() == 2;
        switch (s) {
        case JackObserver::State::Up:
            activateJack();
            if (clockIsJack) {
                router.setActive(&jackTransport);
                if (app.transportOverlay) app.transportOverlay->setJackWaiting(false);
                if (app.bottomPane) {
                    app.bottomPane->enableButtons();
                    app.bottomPane->syncPlayState();
                }
            }
            break;
        case JackObserver::State::Polling:
            // Waiting for the JACK server: disable the transport controls until
            // it comes up (only relevant when the clock is Jack).
            if (clockIsJack) {
                router.setActive(&internalTransport);
                if (app.transportOverlay) app.transportOverlay->setJackWaiting(true);
                if (app.bottomPane) {
                    app.bottomPane->disableButtons();
                }
            }
            break;
        case JackObserver::State::Down:
            if (clockIsJack) {
                if (app.transportOverlay) app.transportOverlay->setJackWaiting(false);
                if (app.bottomPane) {
                    app.bottomPane->enableButtons();
                }
            }
            break;
        }
        updateJackWarning();
    });

    if (app.transportOverlay) {
        app.transportOverlay->onTransportChanged = [&](int index) {
            // Changing the clock source: stop playback if it's running.
            if (router.isPlaying()) {
                router.pause();
                if (app.bottomPane) app.bottomPane->syncPlayState();
            }
            // 0 = Host (informational), 1 = Internal, 2 = Jack
            if (index == 2) {
                updateJackWanted();   // ensure JACK is up; Up-listener wires the clock
            } else {
                router.setActive(&internalTransport);
                updateJackWanted();   // keep JACK only if an output port still needs it
                if (app.transportOverlay) app.transportOverlay->setJackWaiting(false);
                if (app.bottomPane) {
                    app.bottomPane->enableButtons();   // were disabled while polling JACK
                }
            }
            updateJackWarning();
        };
        // --test forces the internal clock; otherwise default to JACK.
        app.transportOverlay->setSelection(testMode ? 1 : 2);
    }

    // --test also routes MIDI to the debug console by default: make Debug the
    // default backend for new ports and retype any ports already present.
    if (testMode && connOverlay) {
        connOverlay->setDefaultBackend(MidiBackend::Debug);
        auto outs = connOverlay->getOutputsFull();
        for (auto& o : outs) o.backend = MidiBackend::Debug;
        connOverlay->setOutputs(outs);
    }

    // Initial reconcile of the default port set (and JACK want/warning state).
    syncPorts();
    // ...and route the default instruments, which until now only JACK's activation
    // pushed — the Internal engine needs them from the start.
    if (app.onInstrumentsChanged) app.onInstrumentsChanged();
    // The smoke test runs headless with no JACK server and no one to play into
    // it, so it opens no input — Plugin is the one backend that opens nothing.
    if (testMode) {
        if (connOverlay) connOverlay->setAllInputBackends(MidiBackend::Plugin);
    } else {
        syncMidiInput();
    }

    // --- New-project startup dialog ---------------------------------------
    // Applies its choices live to the existing overlays. The MIDI-output
    // choice sets the default for new ports and also retypes the ports already
    // present so the pick takes effect on this fresh project.
    if (app.startupOverlay) {
        app.startupOverlay->onTransportChanged = [&](int index) {
            if (app.transportOverlay) app.transportOverlay->setSelection(index);
        };
        app.startupOverlay->onDefaultBackendChanged = [&](MidiBackend backend) {
            if (!connOverlay) return;
            connOverlay->setDefaultBackend(backend);
            auto outs = connOverlay->getOutputsFull();
            for (auto& o : outs) o.backend = backend;
            connOverlay->setOutputs(outs);
            syncPorts();
        };
        app.startupOverlay->onMidiInputBackendChanged = [&](MidiBackend backend) {
            if (!connOverlay) return;
            connOverlay->setAllInputBackends(backend);
            syncMidiInput();
        };
    }

    // Pop the new-project dialog, seeded with the current defaults. Shown for a
    // fresh standalone project (below) and for a fresh NSM session (from onOpen).
    auto showStartupDialog = [&]() {
        if (app.pluginMode || !app.startupOverlay) return;
        app.startupOverlay->setSelections(
            app.transportOverlay ? app.transportOverlay->selection() : 2,
            connOverlay ? connOverlay->getDefaultBackend() : MidiBackend::Jack,
            connOverlay && !connOverlay->getMidiInputs().empty()
                ? connOverlay->getMidiInputs()[0].backend : MidiBackend::Jack);
        app.startupOverlay->show();
    };

    // --- Session management ------------------------------------------------
    // One SessionManager backs every save path; the mode (standalone .luvie vs.
    // NSM-managed) is chosen once, below, and the rest of the code is mode-blind.
    static NsmClient nsm;
    std::unique_ptr<SessionManager> session;
    NsmSession* nsmSession = nullptr;   // non-null only under NSM (to set the path)

    // Optional-GUI "eye" toggle: show/hide the window on the session manager's
    // request and report the resulting visibility back.
    nsm.onShowGui = [&]() { window.show(); nsm.setGuiVisible(true); };
    nsm.onHideGui = [&]() { window.hide(); nsm.setGuiVisible(false); };

    std::string exeName = argv[0];
    auto slash = exeName.rfind('/');
    if (slash != std::string::npos) exeName = exeName.substr(slash + 1);

    nsm.init("Luvie", exeName.c_str());
    fprintf(stderr, "[luvie] nsm.isActive() = %d\n", (int)nsm.isActive());

    // Pick the backend now that we know whether a session manager is present.
    if (nsm.isActive()) {
        auto s = std::make_unique<NsmSession>(collectState, &nsm);
        nsmSession = s.get();
        session = std::move(s);
        // NSM manages the session file; Save As makes no sense here.
        app.disableSaveMenu(/*saveAs=*/true);
    }

    StandaloneSession* standaloneSession = nullptr;   // non-null only standalone
    if (!nsm.isActive()) {
        auto s = std::make_unique<StandaloneSession>(collectState, projectPath);
        standaloneSession = s.get();
        session = std::move(s);
    }

    // Forward every edit to the session (NSM emits is_dirty; standalone notes
    // it). Loads also fire onTimelineChanged(), so they suppress the tracker.
    DirtyTracker dirtyTracker(session.get());
    songTimeline.addObserver(&dirtyTracker);

    // The Song/Loop mode and the Loop Editor's switches live outside the timeline,
    // so the tracker above never sees them — but they are saved now, so a change to
    // either has to dirty the project the same way an edit does.
    app.onLoopStateChanged = [&]() { session->markDirty(); };
    // MIDI-learn bindings are saved but live outside the timeline too.
    app.onMidiLearnChanged = [&]() { session->markDirty(); };

    // Song-loop (Start/End markers + toggle) → the clock, which owns the wrap: the
    // JACK backend's RT sequencer splits the cycle at the loop seam sample-accurately,
    // the internal one folds its own position. Routed so whichever is active gets it
    // (and so does the other one, when the clock source changes later). Just stores,
    // so it is safe to call before JACK is up.
    app.onSongLoopChanged = [&](bool en, float start, float end) {
        router.setSongLoop(en, start, end);
    };
    app.pushSongLoopState();

    // NSM open: load the session file (if any) and remember the session path.
    nsm.onOpen = [&](const std::string& path, const std::string& /*displayName*/) -> bool {
        AppState state;
        if (loadAppState(path + ".luvie", state)) {
            newProject = false;
            dirtyTracker.setSuppressed(true);
            applyLoadedState(state);
            dirtyTracker.setSuppressed(false);
        } else {
            // Fresh NSM session — no saved file yet; let the user pick defaults.
            showStartupDialog();
        }
        if (nsmSession) nsmSession->setSessionPath(path);
        return true;
    };
    nsm.onSave = [&]() -> bool { return session->save(); };

    // Standalone: load the CLI project file if given. If it doesn't exist yet,
    // create an empty project at that path so the user can start a new one there.
    if (!nsm.isActive() && !projectPath.empty()) {
        AppState state;
        if (loadAppState(projectPath, state)) {
            newProject = false;
            dirtyTracker.setSuppressed(true);
            applyLoadedState(state);
            dirtyTracker.setSuppressed(false);
        } else if (!std::filesystem::exists(projectPath)) {
            session->save();   // new project: write out the empty default
        } else {
            fprintf(stderr, "[luvie] invalid project file: %s\n", projectPath.c_str());
            modernDialog::alert("Invalid project file",
                                "Couldn't read " + projectPath + " as a Luvie project.");
            return 1;
        }
    }

    // Standalone window title: "Luvie" plus the project file name once known.
    // (NSM/plugin modes manage their own titling, so this is standalone-only.)
    auto updateTitle = [&]() {
        if (!standaloneSession) return;
        std::string title = "Luvie";
        const std::string& p = standaloneSession->path();
        if (!p.empty()) {
            std::filesystem::path fsp(p);
            std::string tail = fsp.filename().string();
            // Prefix the bottom-most directory name, if there is one.
            std::string dir = fsp.parent_path().filename().string();
            if (!dir.empty()) tail = dir + "/" + tail;
            title += " - " + tail;
        }
        window.copy_label(title.c_str());
    };
    updateTitle();   // reflect the CLI project path (if any) at startup

    // Save As routes through the session. Under NSM it's a no-op and the menu
    // item is disabled above; standalone uses it to (re)name the project file,
    // after which auto-save and exit-save follow the new path.
    app.onSaveAs = [&]() { if (session->saveAs()) updateTitle(); };
    // Ctrl-S. Under NSM this writes the session file the manager gave us and
    // reports is_clean, just as a save the manager asked for would.
    window.onSave = [&]() { if (session->save()) updateTitle(); };

    // On window close, prompt whether to save before quitting. The window
    // callback must be a plain function pointer, so the bits it needs are bundled
    // in a context passed via the data pointer (valid for all of Fl::run()).
    struct CloseCtx {
        NsmClient*            nsm;
        std::function<bool()> hasPath;   // standalone project file already chosen?
        std::function<void()> save;      // performs a save in the current mode
    };
    CloseCtx closeCtx;
    closeCtx.nsm     = &nsm;
    closeCtx.hasPath = [&]() { return standaloneSession && !standaloneSession->path().empty(); };
    closeCtx.save    = [&]() { session->save(); };

    window.callback([](Fl_Widget* w, void* data) {
        auto* ctx = static_cast<CloseCtx*>(data);

        // Under NSM the session manager owns the app's lifecycle. Closing the
        // window just hides the optional GUI (it can be re-shown via the "eye");
        // the process keeps running. Saving is server-driven, so don't save here.
        if (ctx->nsm->isActive()) {
            w->hide();
            ctx->nsm->setGuiVisible(false);
            return;
        }

        // Standalone with a known project file: save silently on exit, no dialog.
        if (ctx->hasPath()) {
            ctx->save();
            w->hide();
            return;
        }

        // No project file yet: ask the user what to do with the session.
        // Escape and closing the dialog both mean Cancel; Enter means Save.
        int choice = modernDialog::choice(
            "Save this session before closing?",
            "It hasn't been saved yet, so closing without saving loses it.",
            {{"Don't Save", modernDialog::Button::Separate},
             {"Cancel"},
             {"Save", modernDialog::Button::Primary}},
            1);
        if (choice == 1) return;           // Cancel — keep the window open
        if (choice == 2) ctx->save();      // Save (prompts for a path), then close
        w->hide();                         // Save or Don't Save both close
    }, &closeCtx);

    // Arm FLTK's cross-thread wakeup so Fl::awake() callbacks posted from JACK's
    // threads (transport events, server-shutdown notification) are delivered to
    // the main thread.
    Fl::lock();

    /* Only argv[0] (used for the window class) is handed to FLTK: Luvie's options
       are all parsed above, and FLTK's own switches are deliberately not exposed
       on the command line. Passing more would let FLTK parse — and complain about
       — arguments we have already dealt with. */
    window.show(1, argv);

    // The window starts visible; tell NSM so the "eye" toggle starts in sync.
    if (nsm.isActive()) nsm.setGuiVisible(true);

    // For a fresh standalone project, prompt for the transport + default MIDI
    // output before the user starts. (Fresh NSM sessions get the same dialog from
    // the NSM open handler, once the session path is known.) --test picks its
    // own defaults (internal transport + debug output), so skip the dialog.
    if (newProject && !nsm.isActive() && !testMode)
        showStartupDialog();

    // --exit-after: close up shop on a timer. Hiding the windows (rather than calling
    // exit()) drops Fl::run() out of its loop and lets main return normally, so the
    // locals below Fl::run() are destroyed in the order the comment at the top of this
    // function describes — which is the part worth testing. Going through hide()
    // directly, not the window callback, also skips the save prompt, keeping the run
    // non-interactive. Not wired into the NSM loop below: that one is driven by the
    // session manager's lifecycle, and this flag is for unmanaged test runs.
    if (exitAfter > 0.0f) {
        Fl::add_timeout(exitAfter, [](void*) {
            while (Fl_Window* w = Fl::first_window()) w->hide();
        });
    }

    // Everything above built the song through the ordinary mutators — the
    // default tracks, a loaded project, the instrument reconciliation. None of
    // it is an edit the user made, so it must not be sitting on the undo stack
    // when they press ctrl-Z for the first time.
    songTimeline.clearHistory();

    // Under NSM the GUI is optional: hiding it must not end the program (the
    // session manager keeps us running and terminates us with SIGTERM).
    //
    // FLTK's event loop goes idle once the last window is destroyed (hidden) — it
    // then services neither timers nor our Fl::add_fd NSM-socket watch, so we'd
    // never see show_optional_gui. So: when a window is shown, drive FLTK normally
    // (it services the NSM fd); when none is shown, block on the NSM socket
    // directly and pump any pending FLTK work without blocking.
    if (nsm.isActive()) {
        while (nsm.isActive()) {
            if (Fl::first_window()) {
                Fl::wait();
            } else {
                nsm.poll(100);   // block up to 100ms for an NSM message
                Fl::wait(0.0);   // run due timers / deferred work, don't block
            }
        }
        return 0;
    }

    return Fl::run();
}
