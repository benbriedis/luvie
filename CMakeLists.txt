cmake_minimum_required(VERSION 3.28)
project(luvie LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON) 
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()

include(GNUInstallDirs)
include(FetchContent)

# Directories that install(FILES ...) creates on the way to a DESTINATION otherwise inherit
# the build user's umask, which on a typical developer account is 002 — so a package built
# there ships group-writable 0775 directories and lintian flags every one of them
# (non-standard-dir-perm). Pin them to the 0755 Debian Policy expects. This covers only
# implicitly-created directories; install(DIRECTORY ...) copies carry their own mode, and
# the LICENSES trees are already 0755.
set(CMAKE_INSTALL_DEFAULT_DIRECTORY_PERMISSIONS
    OWNER_READ OWNER_WRITE OWNER_EXECUTE
    GROUP_READ GROUP_EXECUTE
    WORLD_READ WORLD_EXECUTE)

# Sets LUVIE_VERSION / LUVIE_VERSION_NUMERIC / LUVIE_VERSION_COMMAS from `git describe`,
# for package file names and the Windows VERSIONINFO resource. (The version *compiled into*
# the binary comes from cmake/GitVersion.cmake, which re-runs every build.)
include(${CMAKE_SOURCE_DIR}/cmake/ProjectVersion.cmake)

# ---- Vendored dependencies: fetched + pinned for reproducibility ----
# EXCLUDE_FROM_ALL on the declarations below is what keeps `cmake --install` from
# emitting the dependencies' own install rules into our prefix. Without it, FLTK and
# RtMidi install their headers, static libs, pkg-config/CMake config files, man pages
# and even a stray fltk-options.desktop alongside Luvie. We consume them as static
# libraries, so nothing of theirs belongs in an install of Luvie. They are still built
# on demand, as our targets link them.
#
# FLTK 1.5 (dev) — built static as part of configure. Only the core lib is used,
# so skip fluid/tests/examples/GL/forms to keep the build lean.
set(FLTK_BUILD_SHARED_LIBS OFF)
set(FLTK_BUILD_FLUID    OFF)
set(FLTK_BUILD_TEST     OFF)
set(FLTK_BUILD_EXAMPLES OFF)
set(FLTK_BUILD_GL       OFF)
set(FLTK_BUILD_FORMS    OFF)

# Pango text on Linux. Without it FLTK draws through plain Xft, which renders every
# character with the one font "sans" resolves to and never falls back to another, so a
# track name in Korean, Japanese, Arabic... comes out as boxes unless the locale happens
# to steer fontconfig to a font covering it. Pango falls back per character to whatever
# installed font has the glyph, and shapes the scripts (Arabic, Devanagari, RTL) that Xft
# cannot. Luvie's own code never calls Pango, so the option only changes how FLTK draws.
#
# Pango is linked, not dlopen'd, so a Pango build will not start without libpangoxft --
# hence the option, for anyone building for a system without it. FLTK on its own would
# quietly drop back to plain Xft when the Pango development files are missing; checking
# here instead turns that into a configure error, so a build without Pango is always a
# deliberate -DLUVIE_PANGO=OFF. macOS and Windows have font fallback of their own and
# never use Pango.
if(UNIX AND NOT APPLE)
    option(LUVIE_PANGO "Draw text with Pango, for font fallback on non-Latin scripts (links pangoxft)" ON)
    if(LUVIE_PANGO)
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(LUVIE_PANGO_LIBS REQUIRED pangoxft pangocairo cairo)
    endif()
    set(FLTK_USE_PANGO ${LUVIE_PANGO})
endif()

# Compile Luvie's own UI font (src/fonts/, see src/CMakeLists.txt) into the binaries.
# Linux only for now; also decides whether its licence ships (cmake/GatherLicenses.cmake).
if(UNIX AND NOT APPLE)
    set(LUVIE_EMBED_UI_FONT ON)
else()
    set(LUVIE_EMBED_UI_FONT OFF)
endif()

FetchContent_Declare(fltk
    GIT_REPOSITORY https://github.com/fltk/fltk.git
    # FLTK 1.5 is unreleased (dev/master), so there is no version tag — pin the
    # exact commit. Bump this SHA to move FLTK forward.
    # 2026-12-23: the end of a quiet spell of fixes, before new Wayland features.
    GIT_TAG        930b0002dac965befed3709d8172f00e59f91dfd
    # Upstream fixes this pin predates; drop each once the SHA moves past it.
    PATCH_COMMAND  ${CMAKE_COMMAND}
                   -DPATCH=${CMAKE_CURRENT_SOURCE_DIR}/cmake/patches/fltk-mac-file-chooser-crash.patch
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ApplyPatch.cmake
    EXCLUDE_FROM_ALL
)

# LV2 — headers only (upstream is meson-based; nothing to compile/link).
FetchContent_Declare(lv2
    GIT_REPOSITORY https://github.com/lv2/lv2.git
    GIT_TAG        v1.18.10
    GIT_SHALLOW    TRUE
)

# JACK — headers only, same deal (upstream is a Waf project, so MakeAvailable adds no
# targets). Fetched rather than found via pkg-config so that all three platforms compile
# against the identical header set: macOS and Windows have no libjack-dev equivalent to
# depend on, and the library itself is never linked — it is dlopen'd at runtime by
# src/jackShim.cpp. jack2's headers are self-contained and already handle MinGW/Apple.
FetchContent_Declare(jack_hdrs
    GIT_REPOSITORY https://github.com/jackaudio/jack2.git
    GIT_TAG        v1.9.22
    GIT_SHALLOW    TRUE
)

# RtMidi — cross-platform "native" MIDI I/O (ALSA on Linux, CoreMIDI on macOS).
# Built static, ALSA-only: JACK is handled by our own engine, so disable RtMidi's
# JACK backend to avoid a second JACK client. (CMP0077 is NEW at our cmake_minimum,
# so these normal vars override RtMidi's option() defaults.)
set(RTMIDI_BUILD_SHARED_LIBS OFF)
set(RTMIDI_BUILD_TESTING     OFF)
set(RTMIDI_API_JACK          OFF)
# Rename RtMidi's "uninstall" target to avoid a clash with FLTK's same-named one.
set(RTMIDI_TARGETNAME_UNINSTALL "rtmidi_uninstall")
FetchContent_Declare(rtmidi
    GIT_REPOSITORY https://github.com/thestk/rtmidi.git
    GIT_TAG        6.0.0
    GIT_SHALLOW    TRUE
    EXCLUDE_FROM_ALL
)

# libremidi — the "Native MIDI 2" output ports (outputs/nativeUmpPort.cpp): virtual
# MIDI 2.0 (UMP) outputs on the platform's own MIDI layer, which RtMidi cannot make.
# On Linux through the ALSA sequencer's UMP support (kernel 6.5+, alsa-lib 1.2.10+),
# which libremidi loads at runtime rather than linking; on macOS through CoreMIDI's
# MIDI 2.0 sources (macOS 11+, which is already the deployment target), linking the
# CoreMIDI, CoreAudio and CoreFoundation frameworks; on Windows through Windows MIDI
# Services' virtual devices, which a Windows 11 system has only once the Windows MIDI
# Services runtime is installed. Only those backends are wanted: JACK MIDI is our own
# engine's, and libremidi's PipeWire, network, computer-keyboard, WinMM, UWP and
# KDMAPI backends would add clients or dependencies for nothing. MIT/BSD.
#
# The Windows backend is C++/WinRT. Under MinGW that needs MSYS2's cppwinrt package
# (mingw-w64-ucrt-x86_64-cppwinrt), and Microsoft's Windows MIDI Services SDK package
# (headers and metadata only; the runtime comes with the service). libremidi would
# download the SDK itself, but unverified, so it is downloaded here instead, pinned
# by hash, and handed over. Without cppwinrt the port type is simply unavailable
# (LUVIE_HAVE_NATIVE_UMP), so a Windows build without it still works. Both are MIT;
# cmake/GatherLicenses.cmake ships their texts, kept in cmake/licenses/ as neither
# package carries one we can copy (the SDK's has none; MSYS2's is not checked).
if(UNIX)
    set(LUVIE_NATIVE_UMP ON)
elseif(WIN32)
    find_path(LUVIE_CPPWINRT_INCLUDE "winrt/Windows.Devices.Midi.h")
    if(LUVIE_CPPWINRT_INCLUDE)
        set(LUVIE_NATIVE_UMP ON)
        set(_luvie_winmidi_sdk "${CMAKE_BINARY_DIR}/winmidi-sdk-1.0.15-rc.2.15.zip")
        # Skipped when the file is already there with this hash.
        file(DOWNLOAD
            "https://github.com/microsoft/MIDI/releases/download/rc-2/Microsoft.Windows.Devices.Midi2.1.0.15-rc.2.15.nupkg"
            "${_luvie_winmidi_sdk}"
            EXPECTED_HASH SHA256=fb0bb2896c749691ad7e11a6a05bf9f1d7d2c61318391cc6e491cd35ab041084
            STATUS _luvie_dl)
        list(GET _luvie_dl 0 _luvie_dl_code)
        if(NOT _luvie_dl_code EQUAL 0)
            list(GET _luvie_dl 1 _luvie_dl_msg)
            message(FATAL_ERROR "Could not download the Windows MIDI Services SDK: ${_luvie_dl_msg}")
        endif()
        set(LIBREMIDI_DOWNLOAD_CPPWINRT  OFF)
        set(LIBREMIDI_WINMIDI_HEADERS_ZIP "${_luvie_winmidi_sdk}")
    else()
        message(WARNING "C++/WinRT headers not found (on MSYS2 UCRT64, install "
                        "mingw-w64-ucrt-x86_64-cppwinrt): no Native MIDI 2 ports")
        set(LUVIE_NATIVE_UMP OFF)
    endif()
else()
    set(LUVIE_NATIVE_UMP OFF)
endif()
set(LIBREMIDI_NO_WINMM     ON)   # RtMidi covers MIDI 1.0 on Windows
set(LIBREMIDI_NO_WINUWP    ON)
set(LIBREMIDI_NO_KDMAPI    ON)
set(LIBREMIDI_NO_JACK      ON)
set(LIBREMIDI_NO_PIPEWIRE  ON)
set(LIBREMIDI_NO_NETWORK   ON)
set(LIBREMIDI_NO_KEYBOARD  ON)
set(LIBREMIDI_NO_UDEV      ON)   # hotplug notices; Luvie only makes virtual ports
set(LIBREMIDI_NO_BOOST     ON)
set(LIBREMIDI_NO_EXPORTS   ON)   # linked statically, and into the plugin's luvie_core
set(LIBREMIDI_EXAMPLES     OFF)
set(LIBREMIDI_TESTS        OFF)
FetchContent_Declare(libremidi
    GIT_REPOSITORY https://github.com/celtera/libremidi.git
    GIT_TAG        511120bf9cb7b5630012a6b606e260847ccc5283   # 5.4.2+, 2026-12-27
    EXCLUDE_FROM_ALL
)

# alsa-lib's headers, for libremidi alone. libremidi compiles its ALSA MIDI 2.0
# backend only when the alsa-lib headers it is built against are 1.2.10 or later, and
# Linux builds are made on Ubuntu 22.04 (alsa-lib 1.2.6) so that they run on older
# systems: against the system headers, a released Luvie had no ALSA MIDI 2.0 at all,
# wherever it ran. Since libremidi loads libasound.so.2 at runtime rather than linking
# it, newer headers are all it needs; on a system whose libasound is older, the backend
# simply reports itself unavailable. The release tarball's include/ is usable as it is
# (its configure-generated version.h and asoundlib.h are shipped, and alsa/ is a link
# to .). Only declarations and macros are used, which LGPL-2.1 section 5 leaves free,
# and no part of alsa-lib is shipped. Everything else (RtMidi) keeps the system's.
# SOURCE_SUBDIR names a directory with no CMakeLists.txt, so this only downloads.
if(LUVIE_NATIVE_UMP AND UNIX AND NOT APPLE)
    FetchContent_Declare(alsa_hdrs
        URL      https://www.alsa-project.org/files/pub/lib/alsa-lib-1.2.15.tar.bz2
        URL_HASH SHA256=83770841585e766a60c99fd23f8c574c22643ae0cb1f2d20b793c3d84eb95a8d
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR  include
        EXCLUDE_FROM_ALL
    )
endif()

# liblo — OSC, used by the NSM session-management client (src/nsm.cpp) and by the
# plugin's Ardour OSC transport control (src/transports/oscTransport.cpp).
# Fetched and linked statically rather than taken from the system, so NSM works on every
# platform without a distro package and the binaries carry no liblo.so dependency.
#
# liblo is LGPL-2.1-or-later, so static linking is a deliberate licensing choice, not an
# oversight: section 6 permits distributing the combined work "under terms of your
# choice" — Luvie's own source stays Apache-2.0 — in exchange for shipping the LGPL text,
# a prominent notice, and the means to relink against a modified liblo. Luvie's complete
# source is public, and this pin identifies the exact liblo it was built against, which
# is what satisfies section 6d. See NOTICE, and cmake/GatherLicenses.cmake, which copies
# liblo's COPYING into every distribution.
#
# Its CMakeLists lives in a cmake/ subdirectory, hence SOURCE_SUBDIR.
#
# CACHE ... FORCE rather than plain set(), unlike the other dependencies here: liblo
# declares cmake_minimum_required(VERSION 3.5), so CMP0077 is OLD *inside its scope* and
# its option() calls clear same-named normal variables instead of deferring to them.
# Setting these the ordinary way silently left WITH_STATIC=OFF — no liblo_static target,
# and the tools, tests and examples all building. The policy in effect is the subproject's
# own, not ours, so the cache is the only reliable channel.
set(WITH_STATIC    ON  CACHE BOOL "" FORCE)  # the whole point; target is liblo_static
set(WITH_TOOLS     OFF CACHE BOOL "" FORCE)  # oscdump/oscsend command-line tools
set(WITH_TESTS     OFF CACHE BOOL "" FORCE)
set(WITH_EXAMPLES  OFF CACHE BOOL "" FORCE)
set(WITH_CPP_TESTS OFF CACHE BOOL "" FORCE)
set(THREADING      ON  CACHE BOOL "" FORCE)
FetchContent_Declare(liblo
    GIT_REPOSITORY https://github.com/radarsat1/liblo.git
    GIT_TAG        0.32
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  cmake
    EXCLUDE_FROM_ALL
)

# nlohmann/json — header-only; used for project (JSON) load/save in
# songEditor/timelineIO.cpp. Fetched rather than found on the system so that the
# header we compile against is pinned (find_package(nlohmann_json 3) accepted any
# system 3.x) and so that its LICENSE.MIT is present in the build tree for
# cmake/GatherLicenses.cmake — the Debian package ships no licence file at all,
# only an SPDX line inside json.hpp, and json is compiled into our binaries, so
# its MIT notice has to travel with them.
set(JSON_BuildTests OFF)
set(JSON_Install    OFF)   # we install the licence, not json's headers
FetchContent_Declare(nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
    EXCLUDE_FROM_ALL
)

FetchContent_MakeAvailable(fltk lv2 rtmidi nlohmann_json jack_hdrs liblo)
if(LUVIE_NATIVE_UMP)
    # Static, like every other dependency here, so the binaries carry no libremidi.so.
    # libremidi builds whatever BUILD_SHARED_LIBS says, which a dependency's cache
    # option leaves ON, so it is overridden for libremidi alone.
    set(_luvie_saved_shared ${BUILD_SHARED_LIBS})
    set(BUILD_SHARED_LIBS OFF)
    FetchContent_MakeAvailable(libremidi)
    set(BUILD_SHARED_LIBS ${_luvie_saved_shared})
    if(UNIX AND NOT APPLE)
        FetchContent_MakeAvailable(alsa_hdrs)
        # BEFORE, so these come ahead of the system's own, which libremidi also adds.
        target_include_directories(libremidi SYSTEM BEFORE PUBLIC
            "$<BUILD_INTERFACE:${alsa_hdrs_SOURCE_DIR}/include>")
        # libremidi's own test (backends/linux/alsa.hpp). A build that fails it still
        # works, but its Native MIDI 2 ports never open, so say so loudly.
        include(CheckCXXSourceCompiles)
        set(CMAKE_REQUIRED_INCLUDES "${alsa_hdrs_SOURCE_DIR}/include")
        check_cxx_source_compiles([[
            #include <alsa/asoundlib.h>
            #if !__has_include(<alsa/ump.h>) || SND_LIB_VERSION < ((1 << 16) | (2 << 8) | 10)
            #error "no UMP"
            #endif
            int main() { return 0; }]] LUVIE_ALSA_HEADERS_HAVE_UMP)
        unset(CMAKE_REQUIRED_INCLUDES)
        if(NOT LUVIE_ALSA_HEADERS_HAVE_UMP)
            message(WARNING "libremidi's alsa-lib headers have no MIDI 2.0 (UMP) support: "
                            "this build's Native MIDI 2 ports will never open")
        endif()
    endif()
endif()

# RtMidi's CMakeLists does `target_compile_definitions(rtmidi PRIVATE RTMIDI_EXPORT)`
# unconditionally, without consulting RTMIDI_BUILD_SHARED_LIBS. On Windows that macro
# turns RTMIDI_DLL_PUBLIC into __declspec(dllexport), so every class in this *static*
# archive is marked for export — and those marks survive into anything that links it.
# The LV2 UI module then re-exported RtMidi's entire C++ API (87 symbols), which is
# exactly the interposition hazard src/lv2/CMakeLists.txt works to avoid; and no linker
# flag can undo it, because --exclude-all-symbols suppresses only *auto*-export, not an
# explicit dllexport. So drop the definition: a static build must not claim to export.
# (Harmless on ELF/Mach-O, where RtMidi's header ignores the macro and always asks for
# default visibility — that case is handled by --exclude-libs,ALL instead.)
get_target_property(luvie_rtmidi_defs rtmidi COMPILE_DEFINITIONS)
if(luvie_rtmidi_defs)
    list(REMOVE_ITEM luvie_rtmidi_defs RTMIDI_EXPORT)
    set_target_properties(rtmidi PROPERTIES COMPILE_DEFINITIONS "${luvie_rtmidi_defs}")
endif()

# Expose the fetched LV2 headers as an interface target for the plugin.
add_library(lv2_headers INTERFACE)
target_include_directories(lv2_headers INTERFACE ${lv2_SOURCE_DIR}/include)

# JACK is loaded at runtime via dlopen (see src/jackShim.cpp), NOT linked. Linking
# -ljack would bake a load-time NEEDED dependency into the binary, so it would
# refuse to start on machines without libjack installed. Instead we compile against
# the JACK *headers* only and resolve the library at runtime when present. This
# interface target carries the include dirs without the -ljack link flag.
add_library(jack_headers INTERFACE)
target_include_directories(jack_headers INTERFACE ${jack_hdrs_SOURCE_DIR}/common)
# ALSA is no longer a direct dependency: the "native" MIDI backend goes through
# RtMidi, which finds and links libasound itself.

# ---- NSM session management ----
# The NSM (New/Non Session Manager) client is built everywhere. Nothing about it is
# Linux-specific: the protocol is OSC over UDP, liblo is vendored above so it needs no
# distro package, and Fl::add_fd — which src/nsm.cpp watches the OSC socket with — is
# implemented by FLTK's Darwin and WinAPI drivers as well as the Unix one.
#
# In practice the servers that speak the protocol (nsmd, RaySession) are Linux projects,
# so on macOS and Windows nothing sets NSM_URL and NsmClient::init() returns false — the
# client sits inert, costing only a little binary size. That is a better trade than
# compiling it out, because it means Luvie simply works if a server ever does turn up.
#
# The option exists to build without it; src/nsmStub.cpp then stands in for src/nsm.cpp
# and no liblo is linked at all.
# Turning it off also removes the plugin's Ardour OSC transport control, which is the
# other liblo user.
option(LUVIE_NSM "Build the NSM session-management client and Ardour OSC control (links liblo)" ON)

# ---- Licences ----
# Assembles build/LICENSES/ from LICENSE, NOTICE and the fetched dependency sources.
# Defines LUVIE_LICENSE_DIR, which src/ and src/lv2/ install.
include(${CMAKE_SOURCE_DIR}/cmake/GatherLicenses.cmake)

enable_testing()

add_subdirectory(src)
add_subdirectory(src/lv2)

# ---- Binary packaging (CPack) ----
# Must come after the subdirectories, so every install(... COMPONENT ...) rule is
# already registered when CPack collects them.
include(${CMAKE_SOURCE_DIR}/cmake/Packaging.cmake)
