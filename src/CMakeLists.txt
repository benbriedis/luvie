# Core: every SRC from the old Makefile except main.cpp
add_library(luvie_core STATIC
    appWindow.cpp editor.cpp controlBar.cpp songEditor/songEditor.cpp songEditor/songPanel.cpp
    patternEditors/basePatternEditor.cpp
    patternEditors/harmonyEditor.cpp grid.cpp songEditor/songGrid.cpp
    patternEditors/harmonyGrid.cpp songEditor/trackLabels.cpp
    patternEditors/noteContextPopup.cpp songEditor/patternInstanceContextPopup.cpp
    selectionContextPopup.cpp pasteContextPopup.cpp
    modern/modernTabs.cpp modern/cursors.cpp transports/transport.cpp
    transports/simpleTransport.cpp transports/sequencer.cpp transports/cycleDriver.cpp
    transports/jackTransport.cpp
    transports/jackObserver.cpp transports/oscTransport.cpp transports/oscObserver.cpp
    transports/carlaOscTransport.cpp
    transports/internalTransport.cpp transports/rtThread.cpp outputs/midiScheduler.cpp
    transports/playhead.cpp songEditor/markerPopup.cpp
    songEditor/markerRuler.cpp songEditor/loopRuler.cpp songEditor/loopRulerContextPopup.cpp
    songEditor/observableSong.cpp songEditor/observablePattern.cpp
    songEditor/patternNames.cpp
    outputs/observableInstrument.cpp loopManager.cpp loopModeController.cpp sceneBank.cpp
    patternEditors/patternPanel.cpp patternEditors/patternTimeSigPopup.cpp
    patternEditors/tuningMenu.cpp patternEditors/pianorollSettingsPopup.cpp
    modern/inlineEditDispatch.cpp patternEditors/harmonyLabels.cpp songEditor/trackContextPopup.cpp
    patternEditors/drumGrid.cpp patternEditors/drumPatternEditor.cpp
    patternEditors/pianorollGrid.cpp patternEditors/pianorollEditor.cpp
    patternEditors/sliceController.cpp
    loopEditor.cpp loopContextPopup.cpp
    luvieApp.cpp songEditor/timelineIO.cpp modern/overlayWindow.cpp modern/collapsiblePane.cpp modern/modernDialog.cpp
    theme.cpp customTuningsOverlay.cpp
    outputs/outputsOverlay.cpp paramDotPopup.cpp paramDefPopup.cpp patternEditors/patternParamGrid.cpp
    outputs/jackPort.cpp
    outputs/rtMidiPort.cpp outputs/debugPort.cpp outputs/portRegistry.cpp jackShim.cpp
    outputs/midiInPort.cpp
    patternEditors/noteAuditioner.cpp patternEditors/patternRecorder.cpp
    midiLearn.cpp sceneTriggers.cpp
    session/standaloneSession.cpp session/nsmSession.cpp
    uiFont.cpp
)

# NsmClient has two implementations of one interface: the real liblo-backed one, and an
# inert stub that reports "no session manager" — the state the app already handles, since
# it is what happens on Linux whenever NSM_URL is unset. Swapping the .cpp rather than
# #ifdef-ing the call sites keeps main.cpp and NsmSession identical everywhere.
# LUVIE_NSM is on by default on every platform; see the top-level CMakeLists.txt.
if(LUVIE_NSM)
    target_sources(luvie_core PRIVATE nsm.cpp)
    # liblo_static, not the system liblo: vendored and statically linked so the binaries
    # carry no liblo.so dependency (see NOTICE on the LGPL-2.1 section 6 obligations
    # that come with that).
    target_link_libraries(luvie_core PUBLIC liblo_static)
    # liblo also carries the plugin's Ardour and Carla OSC transport control
    # (transports/oscTransport.cpp, carlaOscTransport.cpp), which compile to no-ops
    # without it.
    target_compile_definitions(luvie_core PUBLIC LUVIE_HAVE_NSM LUVIE_HAVE_OSC)
else()
    target_sources(luvie_core PRIVATE nsmStub.cpp)
endif()

target_include_directories(luvie_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/modern
    ${CMAKE_CURRENT_SOURCE_DIR}/transports
    ${CMAKE_CURRENT_SOURCE_DIR}/patternEditors
    ${CMAKE_CURRENT_SOURCE_DIR}/outputs
    ${CMAKE_CURRENT_SOURCE_DIR}/songEditor
)

# The Internal transport's engine thread and the MIDI scheduler's sender thread.
find_package(Threads REQUIRED)

# PUBLIC so the plugin (which links luvie_core) inherits these too
target_link_libraries(luvie_core PUBLIC
    Threads::Threads
    fltk::fltk
    fltk::images          # Fl_SVG_Image (dotted-note glyphs in the time-sig control)
    jack_headers          # JACK headers only; the library is dlopen'd at runtime (jackShim.cpp)
    ${CMAKE_DL_LIBS}      # dlopen/dlsym for the JACK shim
    rtmidi
    nlohmann_json::nlohmann_json   # header-only; songEditor/timelineIO.cpp
)

# The "Native MIDI 2" output ports, where libremidi was fetched (the top-level
# CMakeLists.txt). Without it the port type stays greyed out.
if(LUVIE_NATIVE_UMP)
    target_sources(luvie_core PRIVATE outputs/nativeUmpPort.cpp)
    target_link_libraries(luvie_core PUBLIC libremidi)
    target_compile_definitions(luvie_core PUBLIC LUVIE_HAVE_NATIVE_UMP)
    if(WIN32)
        target_link_libraries(luvie_core PUBLIC ole32)   # CoInitializeEx
    endif()
endif()

# ---- Embedded UI font (Linux) ----
# Luvie Sans -- Noto Sans cut down to Latin; see
# tools/make-ui-font.py, which builds the committed .ttf files in src/fonts/. Compiled
# in rather than installed, so text looks the same on every distribution and from a
# build tree, and src/uiFont.cpp hands the bytes to fontconfig at startup. In
# luvie_core because the plugin UI draws with it too.
#
# Linux only for now: macOS and Windows keep their system UI fonts, which uiFont.cpp
# leaves alone there.
if(LUVIE_EMBED_UI_FONT)
    include(${CMAKE_SOURCE_DIR}/cmake/EmbedBytes.cmake)
    luvie_bytes_to_c("${CMAKE_CURRENT_SOURCE_DIR}/fonts/LuvieSans-Regular.ttf" LUVIE_FONT_REGULAR)
    luvie_bytes_to_c("${CMAKE_CURRENT_SOURCE_DIR}/fonts/LuvieSans-Bold.ttf"    LUVIE_FONT_BOLD)
    configure_file(fonts/uiFontData.cpp.in ${CMAKE_CURRENT_BINARY_DIR}/uiFontData.cpp @ONLY)
    target_sources(luvie_core PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/uiFontData.cpp)
    target_compile_definitions(luvie_core PRIVATE LUVIE_EMBED_UI_FONT)
    find_package(Fontconfig REQUIRED)
    target_link_libraries(luvie_core PRIVATE Fontconfig::Fontconfig)
endif()
# Tells uiFont.cpp which font-name syntax FLTK's text driver expects.
if(LUVIE_PANGO)
    target_compile_definitions(luvie_core PRIVATE LUVIE_HAVE_PANGO)
endif()

# ---- Version header generated from git at build time ----
# A custom target re-runs the script every build so the embedded version stays
# current as commits/tags change; the script itself only rewrites the header
# when the version string differs, so main.cpp isn't needlessly recompiled.
set(LUVIE_VERSION_HEADER ${CMAKE_CURRENT_BINARY_DIR}/luvieVersion.hpp)
add_custom_target(luvie_version ALL
    BYPRODUCTS ${LUVIE_VERSION_HEADER}
    COMMAND ${CMAKE_COMMAND}
            -DSRC_DIR=${CMAKE_SOURCE_DIR}
            -DOUT_FILE=${LUVIE_VERSION_HEADER}
            -P ${CMAKE_SOURCE_DIR}/cmake/GitVersion.cmake
    COMMENT "Generating luvieVersion.hpp from git"
    VERBATIM
)

add_executable(luvie main.cpp appIcon.cpp)
add_dependencies(luvie luvie_version)
target_include_directories(luvie PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(luvie PRIVATE luvie_core)

# ---- Embedded window icon ----
# Every window has to carry its own icon, on top of the desktop-entry and .app/.rc
# metadata below: those only apply once the desktop has matched a window back to an
# installed entry, and nothing is installed when the app runs from a build tree or an
# unpacked tarball. See src/appIcon.hpp for why an unset icon is worse than no icon.
#
# The PNGs are embedded rather than read from the install prefix at runtime, so the
# icon does not depend on having been installed, or on finding its own datadir.
# Attached to the executable only: the LV2 UI is a child widget inside the host's
# window and never owns a toplevel, so luvie_core has no use for the bytes.
include(${CMAKE_SOURCE_DIR}/cmake/EmbedBytes.cmake)
set(LUVIE_ICON_SIZES 16 32 48 64 128 256)
set(LUVIE_ICON_DECLS "")
set(LUVIE_ICON_TABLE "")
foreach(sz ${LUVIE_ICON_SIZES})
    set(png "${CMAKE_SOURCE_DIR}/logo/png/luvie-${sz}.png")
    luvie_bytes_to_c("${png}" bytes)
    string(APPEND LUVIE_ICON_DECLS
           "static const unsigned char luvieIcon${sz}[] = {\n${bytes}};\n\n")
    string(APPEND LUVIE_ICON_TABLE
           "\t{ ${sz}, luvieIcon${sz}, (int)sizeof(luvieIcon${sz}) },\n")
endforeach()
configure_file(appIconData.h.in ${CMAKE_CURRENT_BINARY_DIR}/appIconData.h @ONLY)

# ---- Platform application metadata ----
# Linux gets its identity from luvie.desktop + the hicolor icon theme (installed below).
# macOS and Windows carry it inside the executable instead, so it has to be built in.
if(WIN32)
    # A Windows executable's icon and version metadata come from a compiled resource
    # script. MinGW's windres handles this with no extra plumbing once RC is enabled.
    enable_language(RC)
    # An absolute path with forward slashes: the .rc lands in the build tree, so a
    # relative reference to logo/ would not resolve, and windres accepts '/' happily.
    set(LUVIE_ICO "${CMAKE_SOURCE_DIR}/logo/luvie.ico")
    configure_file(luvie.rc.in ${CMAKE_CURRENT_BINARY_DIR}/luvie.rc @ONLY)
    target_sources(luvie PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/luvie.rc)
elseif(APPLE)
    # Build Luvie.app rather than a bare CLI binary, so it is double-clickable, shows the
    # icon in the Dock and Finder, and is signable/notarizable as a unit.
    set_target_properties(luvie PROPERTIES
        MACOSX_BUNDLE           TRUE
        OUTPUT_NAME             "Luvie"
        MACOSX_BUNDLE_INFO_PLIST         "${CMAKE_SOURCE_DIR}/cmake/Info.plist.in"
        MACOSX_BUNDLE_BUNDLE_NAME        "Luvie"
        MACOSX_BUNDLE_GUI_IDENTIFIER     "com.benbriedis.luvie"
        # Finder and Gatekeeper want a plain X.Y.Z here, not the full git description.
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${LUVIE_VERSION_NUMERIC}"
        MACOSX_BUNDLE_BUNDLE_VERSION       "${LUVIE_VERSION_NUMERIC}"
        MACOSX_BUNDLE_ICON_FILE            "luvie")
    # Listing the .icns as a source with MACOSX_PACKAGE_LOCATION is what copies it into
    # Contents/Resources; CFBundleIconFile in the plist then names it.
    set(LUVIE_ICNS ${CMAKE_SOURCE_DIR}/logo/luvie.icns)
    set_source_files_properties(${LUVIE_ICNS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(luvie PRIVATE ${LUVIE_ICNS})
endif()

# ---- Install (component: Standalone) -----------------------------------------
# Was the src/Makefile `install` target. Use a user-local prefix with:
#   cmake --install build --prefix ~/.local
# Everything here is tagged COMPONENT Standalone. The release packages hold the app and
# the plugin together (see cmake/Packaging.cmake), so no CPack generator selects on the
# tag any more — but tools/make-macos-dmg.sh does, to stage one half of the tree at a
# time. A plain `cmake --install` installs all of it.
#
# BUNDLE DESTINATION only applies on macOS, where the target is a Luvie.app directory
# rather than a file; RUNTIME covers Linux and Windows.
install(TARGETS luvie
        BUNDLE  DESTINATION .                          COMPONENT Standalone
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}    COMPONENT Standalone)

# Apache-2.0 section 4a/4d: a redistributed copy must carry the licence and the
# NOTICE file. LUVIE_LICENSE_DIR (see cmake/GatherLicenses.cmake) holds both, plus
# the licences of the libraries compiled into the binary.
install(DIRECTORY ${LUVIE_LICENSE_DIR} DESTINATION ${CMAKE_INSTALL_DOCDIR}
        COMPONENT Standalone)

if(WIN32)
    # A plain-text README installed beside luvie.exe, saying where the plug-in went and
    # why SmartScreen complained on the way in — the two things the installer does that a
    # user may want to undo or repeat by hand. (The .dmg carries its own, written by
    # tools/make-macos-dmg.sh; the Linux packages need none, as their desktop integration
    # answers the same questions.) Staged at the prefix root, and picked up from there by
    # packaging/windows/luvie.iss.
    configure_file(${CMAKE_SOURCE_DIR}/packaging/windows/README.txt.in
                   ${CMAKE_CURRENT_BINARY_DIR}/README.txt @ONLY)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/README.txt
            DESTINATION . COMPONENT Standalone)
endif()

# Desktop integration below is XDG — Linux-only by construction. macOS carries the
# same information in Luvie.app's Info.plist and .icns, Windows in the executable's
# resource block; both are attached to the target above.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    install(FILES ${CMAKE_SOURCE_DIR}/luvie.desktop
            DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
            COMPONENT Standalone)
    install(FILES ${CMAKE_SOURCE_DIR}/logo/logo.svg
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
            RENAME luvie.svg
            COMPONENT Standalone)
    # Raster icons at standard sizes. App lists / launchers request a fixed small
    # size and don't always fall back to the scalable SVG, so ship size-specific
    # PNGs too (this is what makes the icon show in RaySession's application list).
    foreach(sz 16 24 32 48 64 128 256)
        install(FILES ${CMAKE_SOURCE_DIR}/logo/png/luvie-${sz}.png
                DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${sz}x${sz}/apps
                RENAME luvie.png
                COMPONENT Standalone)
    endforeach()
    # Also install to the legacy pixmaps dir. Some apps (e.g. RaySession) look up
    # app icons here directly, bypassing the icon theme — which matters because Qt
    # apps under non-Qt desktops often have no icon theme set, so QIcon.fromTheme
    # returns nothing.
    install(FILES ${CMAKE_SOURCE_DIR}/logo/png/luvie-256.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/pixmaps
            RENAME luvie.png
            COMPONENT Standalone)
    install(FILES ${CMAKE_SOURCE_DIR}/logo/logo.svg
            DESTINATION ${CMAKE_INSTALL_DATADIR}/pixmaps
            RENAME luvie.svg
            COMPONENT Standalone)
    # AppStream metadata: what software centres read for the description, the
    # licence and the category listing. Without it an installed Luvie appears
    # with a blank description and "Unknown license".
    install(FILES ${CMAKE_SOURCE_DIR}/packaging/com.benbriedis.luvie.metainfo.xml
            DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo
            COMPONENT Standalone)
    # Debian Policy 12.5: every package must ship this exact path. Harmless anywhere
    # else — a plain `cmake --install` leaves it beside the LICENSES/ tree it
    # summarises, and packaging/aur/PKGBUILD deletes it, Arch having its own
    # convention for the same thing.
    install(FILES ${CMAKE_SOURCE_DIR}/packaging/copyright
            DESTINATION ${CMAKE_INSTALL_DOCDIR}
            COMPONENT Standalone)
endif()

# ---- Smoke test ---------------------------------------------------------------
# The only automated check there is: build the whole app, show its window, then quit
# through the normal teardown path. That exercises startup wiring and the destruction
# order main.cpp warns about above, and is what CI runs on all three platforms
# (under xvfb-run on Linux). --test keeps it off JACK and routes MIDI to the console.
add_test(NAME smoke COMMAND luvie --test --exit-after 5)

# ---- Internal transport timing test -------------------------------------------
# Plays a small song through InternalTransport + MidiScheduler into a capturing sink
# and checks the notes, the song-loop wrap, seek and stop, and delivery timing. No
# window, no MIDI devices. Takes about five seconds.
add_executable(internal_transport_test tests/internalTransportTest.cpp)
target_link_libraries(internal_transport_test PRIVATE luvie_core)
add_test(NAME internal_transport COMMAND internal_transport_test)
set_tests_properties(internal_transport PROPERTIES TIMEOUT 60)

# ---- Song model test ----------------------------------------------------------
# Headless checks of ObservableSong edits the Song Editor drives (e.g. a cloned
# pattern dragged to another instrument keeps the pattern editor on the clone).
add_executable(song_model_test tests/songModelTest.cpp)
target_link_libraries(song_model_test PRIVATE luvie_core)
add_test(NAME song_model COMMAND song_model_test)
set_tests_properties(song_model PROPERTIES TIMEOUT 30)

# ---- RT engine conformance test -----------------------------------------------
# Renders a song-loop fixture through the shared Sequencer/CycleDriver under a fake
# clock, in many buffer sizes, with a wandering host clock, rebuilds racing the RT
# thread, a relocate and the Loop <-> Song hand-offs, and checks the MIDI against a
# reference render and MidiInvariantChecker. No devices, no window; a few seconds.
add_executable(sequencer_conformance_test tests/sequencerConformanceTest.cpp)
target_link_libraries(sequencer_conformance_test PRIVATE luvie_core)
target_include_directories(sequencer_conformance_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/lv2)
add_test(NAME sequencer_conformance
         COMMAND sequencer_conformance_test
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/songLoopTriplets.json)
set_tests_properties(sequencer_conformance PROPERTIES TIMEOUT 120)

# ---- Microtonal / MIDI 2.0 test -----------------------------------------------
# Headless checks of tunings, the .scl parser, the UMP encoder, saving a tuning,
# and the engine's exact-pitch output to a MIDI 2.0 port. Runs instantly.
add_executable(microtonal_test tests/microtonalTest.cpp)
target_link_libraries(microtonal_test PRIVATE luvie_core)
add_test(NAME microtonal
         COMMAND microtonal_test
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/songLoopTriplets.json)
set_tests_properties(microtonal PROPERTIES TIMEOUT 30)
set_tests_properties(smoke PROPERTIES TIMEOUT 120)
