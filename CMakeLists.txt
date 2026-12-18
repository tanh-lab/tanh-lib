cmake_minimum_required(VERSION 3.25)

# ==============================================================================
# Define the options for the tanh library
# ==============================================================================

# Shall the library be built as a shared library?
option(BUILD_SHARED_LIBS "Build the library as a shared library" ON)
option(TANH_WITH_INSTALL "Add install targets" ON)
option(TANH_WITH_PACKAGING "Add CPack packaging targets (top-level builds only)" OFF)
option(TANH_WITH_TESTS "Add Build Tests" ON)
option(TANH_WITH_EXAMPLES "Add Build Examples" ON)
option(TANH_WITH_DOCS "Add the sphinx-docs target (needs Doxygen, Python 3)" OFF)
option(TANH_LINK_COMPILE_COMMANDS "Link build/compile_commands.json, which clangd reads, to this tree's (top-level builds only)" OFF)

option(TANH_WITH_RTSAN "Enable RealtimeSanitizer (rtan) checks (requires clang 20)" OFF)
option(TANH_WITH_ASAN "Enable AddressSanitizer (asan) checks" OFF)
option(TANH_WITH_USAN "Enable UndefinedBehaviorSanitizer (usan) checks" OFF)
option(TANH_WITH_TSAN "Enable ThreadSanitizer (tsan) checks" OFF)
option(TANH_WITH_MSAN "Enable MemorySanitizer (msan) checks" OFF)
option(TANH_WITH_LSAN "Enable LeakSanitizer (lsan) checks" OFF)

# Platform log sinks. The core component links nothing platform-specific by
# default so that permissively licensed consumers (e.g. anira) can embed
# tanh::Core without pulling in system libraries. On Linux, the journald sink
# is opt-in: it links libsystemd (found via pkg-config) and routes the platform
# sink through sd_journal_send(); without it, Linux logs go to stdout/stderr.
option(TANH_WITH_JOURNALD "Linux: send platform logs to systemd-journald (links libsystemd)" OFF)
# The most verbose log level compiled into the logger's call sites (THL_LOG_COMPILED_MAX_LEVEL):
# 1 Error, 2 Warning, 3 Info, 4 Debug. "AUTO" keeps the historical rule: Error only in Release
# builds, every level otherwise. An embedder that wants its runtime level to be the only filter
# in a shipped build sets 4.
set(TANH_LOG_COMPILED_MAX_LEVEL "AUTO" CACHE STRING
    "Most verbose log level compiled in (1 Error .. 4 Debug), or AUTO (1 in Release, 4 otherwise)")
set_property(CACHE TANH_LOG_COMPILED_MAX_LEVEL PROPERTY STRINGS AUTO 1 2 3 4)
# The inline namespace every declaration lives in, thl::<ns> (THL_ABI_NAMESPACE in the
# generated tanh/core/AbiNamespace.h). "AUTO" is v<major>_<minor> of the version below, so two
# releases with different ABIs mangle differently and can live in one process; an embedder
# that builds a private core of its own gives it its own namespace (cmake/core-library.cmake).
set(TANH_ABI_NAMESPACE "AUTO" CACHE STRING
    "Inline namespace of every declaration (thl::<ns>), or AUTO (v<major>_<minor> of the version)")

# Define available components
set(TANH_COMPONENTS Core State DSP AudioIO)

# Option to control which components to build
foreach(component Platform GUI WebView Plugin CLAP AUv3)
    string(TOUPPER "${component}" flag)
    option(TANH_BUILD_${flag} "Build tanh::${component}" OFF)
endforeach()
option(TANH_BUILD_CORE "Build Core component" ON)
option(TANH_BUILD_STATE "Build State component" ON)
option(TANH_BUILD_DSP "Build DSP component" ON)
option(TANH_BUILD_MODULATION "Build Modulation component" ON)
option(TANH_BUILD_AUDIO_IO "Build AudioIO component" ON)
option(TANH_BUILD_GRAPH "Build Graph component" OFF)
# Physical controls on Linux (GPIO and I2C character devices: switches, the AS5600 angle
# sensor) and a crank's angle tracking. Off by default: only installations need it. The
# classes build everywhere; off Linux the hardware ones throw when constructed. The loop that
# reads them, ControlLoop, is Core's.
option(TANH_BUILD_PERIPHERALS "Build Peripherals component (GPIO, I2C, AS5600, angle tracking)" OFF)
option(TANH_BUILD_MIDI "Build Midi component (MIDI 1.0 / MIDI 2.0 input as Universal MIDI Packets)" ON)
# Off by default: this is the only component that links a network stack, and
# consumers embedding tanh::Core (anira) must not inherit it implicitly.
option(TANH_BUILD_NET "Build Net component (UDP, OSC 1.0, HTTPS asset delivery)" OFF)
# The parts of Net; both on, so a build with Net has all of it. The UDP transport and Sha256
# need neither and are always built (UDP not for Emscripten). TANH_NET_HTTP alone finds
# libcurl (Linux) or links the platform HTTP library.
option(TANH_NET_HTTP "Net: HTTPS asset delivery (http::Client, http::AssetStore)" ON)
option(TANH_NET_OSC "Net: OSC 1.0 codec, Router and StateOscBridge (with State)" ON)
# Ableton Link (tanh::Link): the C++ Link SDK on macOS/Linux/Windows, LinkKit on
# iOS, both fetched at configure time. Off by default because of the licence:
# Link is GPLv2+ or proprietary (LinkKit proprietary only), so a product built
# with it must be GPL-compatible or hold Ableton's proprietary Link licence.
# Without this option no Link code is fetched or linked.
option(TANH_BUILD_LINK
    "Build tanh::Link (Ableton Link). Link is GPLv2+/proprietary: products need the proprietary Link licence unless GPL"
    OFF)
# Use the libcurl backend even on Apple. The only way to exercise the
# non-Apple transport from a Mac, which is otherwise reachable only by
# pushing to CI.
option(TANH_NET_FORCE_CURL "Net: use the libcurl backend even on Apple" OFF)

# ==============================================================================
# Get project version
# ==============================================================================

# Version from git (cmake/tanh/git-version.cmake): numeric part of the nearest tag
# for CMake, the full `git describe` for humans; "0.0.0+g<hash>" without a tag.
include(cmake/tanh/git-version.cmake)
tanh_git_version(${CMAKE_CURRENT_SOURCE_DIR})
set(PROJECT_VERSION_SHORT "${TANH_VERSION_SHORT}")
set(PROJECT_VERSION_FULL "${TANH_VERSION_FULL}")

# ==============================================================================
# Setup the project
# ==============================================================================

set (PROJECT_NAME tanh)

project(${PROJECT_NAME} VERSION ${PROJECT_VERSION_SHORT})

# The shared CMake modules (cmake/tanh/, installed verbatim from a pinned tanh-tooling
# release — never edit them here). TANH_CMAKE_DIR is kept for downstream projects
# that include our helpers by path (cosmos-backend: gtest-deps.cmake forwarder).
set(TANH_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}/cmake" CACHE INTERNAL
    "Path to tanh-lib's CMake helpers")

# Platform axes: TANH_OPERATING_SYSTEM, TANH_BINARY_FORMAT, TANH_IOS_PLATFORM and the
# THL_PLATFORM_* definitions tanh::Core exposes. The iOS toolchain sets
# TANH_IOS_PLATFORM; the former spelling THL_IOS_PLATFORM is still honoured.
if(DEFINED THL_IOS_PLATFORM AND NOT DEFINED TANH_IOS_PLATFORM)
    set(TANH_IOS_PLATFORM "${THL_IOS_PLATFORM}")
endif()
include(cmake/tanh/platform.cmake)

message(STATUS "Project version: ${PROJECT_VERSION_SHORT} (${PROJECT_VERSION_FULL})")

# CMAKE_INSTALL_INCLUDEDIR & co. are referenced in the targets' install
# interfaces below, so they must be defined before the first add_library().
include(GNUInstallDirs)

# macOS 12.0 / iOS 14.0 minimum (C++20 needs macOS >= 11; SwiftUI @main needs iOS >= 14).
# Only a default when nobody set one — never FORCE'd, so that as a sub-project the
# embedding project's own minimum is left alone.
include(cmake/tanh/apple.cmake)
tanh_apple_deployment_target(MACOS 12.0 IOS 14.0)

# The iOS toolchain turns ARC on through an Xcode attribute (CLANG_ENABLE_OBJC_ARC), which
# only the Xcode generator reads and which puts -fobjc-arc on every compile. Do the same
# for a Ninja build of the iOS presets. Not by language: the .mm sources are compiled by
# the C++ compiler, which goes by the extension.
if(TANH_OPERATING_SYSTEM STREQUAL "iOS" AND NOT CMAKE_GENERATOR STREQUAL "Xcode")
    add_compile_options(-fobjc-arc)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED True)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# clangd reads build/compile_commands.json (.clangd). The development presets turn
# TANH_LINK_COMPILE_COMMANDS on, so each configure of one of their trees links its
# database there and clangd follows the tree configured last.
if(TANH_LINK_COMPILE_COMMANDS)
    include(cmake/tanh/compile-commands.cmake)
    tanh_link_compile_commands()
endif()

# Non-Apple clang on macOS gets no sysroot from CMake; without it the compile
# database lacks -isysroot and clang-tidy cannot find system headers.
tanh_apple_sysroot_from_xcrun()

## ==============================================================================
# Fetch dependencies
# ==============================================================================

include(FetchContent)


# ==============================================================================
# Build the library with components
# ==============================================================================

# Track which components are being built
set(TANH_BUILT_COMPONENTS "")

# Core component (always needed by others), defined by cmake/core-library.cmake: the one
# definition of the core, which an embedder also uses for a private copy of its own.
if(TANH_BUILD_CORE)
    if(TANH_ABI_NAMESPACE STREQUAL "AUTO")
        set(_tanh_abi_namespace "v${PROJECT_VERSION_MAJOR}_${PROJECT_VERSION_MINOR}")
    else()
        set(_tanh_abi_namespace "${TANH_ABI_NAMESPACE}")
    endif()
    set(_tanh_with_journald "")
    if(TANH_WITH_JOURNALD)
        set(_tanh_with_journald WITH_JOURNALD)
    endif()

    include(cmake/core-library.cmake)
    tanh_add_core_library(${PROJECT_NAME}_core
        SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
        ABI_NAMESPACE ${_tanh_abi_namespace}
        LOG_COMPILED_MAX_LEVEL ${TANH_LOG_COMPILED_MAX_LEVEL}
        ${_tanh_with_journald}
        # add an alias so that the project can be used with add_subdirectory
        ALIAS ${PROJECT_NAME}::Core)

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_core)
endif()

# nlohmann_json is a PUBLIC dependency of State and Modulation: when tanh
# installs, install its headers + CMake package too so tanhConfig.cmake's
# find_dependency(nlohmann_json) resolves for consumers. AudioIO uses it in one
# source file only (the take manifest), so it needs the headers at build time
# and nothing at install time.
if(TANH_BUILD_STATE OR TANH_BUILD_MODULATION OR TANH_BUILD_AUDIO_IO)
    if(TANH_WITH_INSTALL AND (TANH_BUILD_STATE OR TANH_BUILD_MODULATION))
        set(JSON_Install ON CACHE BOOL "Install nlohmann_json headers" FORCE)
    endif()

    # Fetch the release tarball instead of cloning the repo — the full git
    # history is ~150MB while the release archive is a few MB, and the tarball
    # is content-addressable so CMake will reuse a cached copy across build
    # folders.
    FetchContent_Declare(
        nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
        URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
        SYSTEM
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()

# Parameters component (depends on Core): what a parameter is (definition, range,
# modulation scope) and the lookup errors, shared by State and Modulation. Built
# whenever one of them is; it carries no option of its own.
if(TANH_BUILD_STATE OR TANH_BUILD_MODULATION)
    if(NOT TARGET ${PROJECT_NAME}_core)
        message(FATAL_ERROR "Parameters component requires Core component")
    endif()

    add_library(${PROJECT_NAME}_parameters
        src/parameters/ParameterExceptions.cpp
    )

    set_target_properties(${PROJECT_NAME}_parameters PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR})

    add_library(${PROJECT_NAME}::Parameters ALIAS ${PROJECT_NAME}_parameters)

    target_include_directories(${PROJECT_NAME}_parameters
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )

    target_link_libraries(${PROJECT_NAME}_parameters PUBLIC ${PROJECT_NAME}_core)

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_parameters)
endif()

# State component (depends on Core and Parameters)
if(TANH_BUILD_STATE)
    if(NOT TARGET ${PROJECT_NAME}_core)
        message(FATAL_ERROR "State component requires Core component")
    endif()

    add_library(${PROJECT_NAME}_state
        src/state/Parameter.cpp
        src/state/StateGroup.cpp
        src/state/State.cpp
        src/state/StateHistory.cpp
    )
    
    set_target_properties(${PROJECT_NAME}_state PROPERTIES 
        VERSION ${PROJECT_VERSION} 
        SOVERSION ${PROJECT_VERSION_MAJOR})
    
    add_library(${PROJECT_NAME}::State ALIAS ${PROJECT_NAME}_state)
    
    target_include_directories(${PROJECT_NAME}_state
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )
    
    target_link_libraries(${PROJECT_NAME}_state 
        PUBLIC 
            ${PROJECT_NAME}_core 
            ${PROJECT_NAME}_parameters
            nlohmann_json::nlohmann_json
    )

    target_compile_definitions(${PROJECT_NAME}_state
        PUBLIC
        # Set TANH_STATE_ENABLED to enable state features
        -DTANH_STATE_ENABLED
    )

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_state)
endif()

# DSP component (depends on Core)
if(TANH_BUILD_DSP)
    if(NOT TARGET ${PROJECT_NAME}_core)
        message(FATAL_ERROR "DSP component requires Core component")
    endif()

    add_library(${PROJECT_NAME}_dsp
        src/dsp/BaseProcessor.cpp
        src/dsp/analysis/AdaptivePeakPicker.cpp
        src/dsp/utils/ADSR.cpp
        src/dsp/utils/HannWindow.cpp
        src/dsp/utils/Resampler.cpp
        src/dsp/utils/MorphWindow.cpp
        src/dsp/utils/Scales.cpp
        src/dsp/utils/SmoothedValue.cpp
        src/dsp/utils/Limiter.cpp
        src/dsp/utils/Random.cpp
        src/dsp/utils/DynamicDelayLine.cpp
        src/dsp/utils/DelayProcessor.cpp
        src/dsp/utils/DynamicAllpass.cpp
        src/dsp/utils/SineOscillator.cpp
        src/dsp/utils/BrownianNoise.cpp
        src/dsp/utils/FrequencyShifter.cpp
        src/dsp/utils/PitchShifter.cpp
        src/dsp/utils/BandSplitter.cpp
        src/dsp/utils/MultibandLimiter.cpp
        src/dsp/utils/Mixer.cpp
        src/dsp/utils/Oversampler.cpp

        src/dsp/filter/EqDesign.cpp
        src/dsp/filter/ParametricEq.cpp


        src/dsp/synth/SineProcessor.cpp

        src/dsp/sampler/SamplePlayer.cpp
        src/dsp/sampler/VarispeedHead.cpp
        src/dsp/sampler/ScrubHead.cpp
        src/dsp/sampler/ScrubRenderer.cpp
        src/dsp/sampler/VarispeedWriter.cpp

        src/dsp/slicing/TransientSlicer.cpp

        src/dsp/pitch/PitchBank.cpp

        src/dsp/granular/GrainProcessor.cpp
        src/dsp/granular/GrainEngine.cpp

        src/dsp/fx/IntellijelWavefolder.cpp
        src/dsp/fx/ConstellationReverb.cpp
        src/dsp/fx/StereoFDN.cpp
        src/dsp/fx/StereoWidener.cpp
        src/dsp/fx/Saturator.cpp

        src/dsp/fft/RealFft.cpp
        src/dsp/fft/StftAnalyser.cpp
        src/dsp/analysis/SpectrumAnalyser.cpp

        src/dsp/dynamics/Compressor.cpp
        src/dsp/dynamics/LookaheadLimiter.cpp
        src/dsp/dynamics/MultibandDynamics.cpp

        src/dsp/probe/Probe.cpp
        src/dsp/probe/LevelProbe.cpp
        src/dsp/probe/SampleProbe.cpp

        src/dsp/transport/ContinuityTracker.cpp
        src/dsp/transport/HostTimeFilter.cpp
        src/dsp/transport/InternalTransportClock.cpp
        src/dsp/transport/HostTransportClock.cpp
        src/dsp/transport/LinkTransportClock.cpp
        src/dsp/transport/LinkAudio.cpp

        src/dsp/metronome/MetronomePlayer.cpp
    )

    set_target_properties(${PROJECT_NAME}_dsp PROPERTIES 
        VERSION ${PROJECT_VERSION} 
        SOVERSION ${PROJECT_VERSION_MAJOR})

    add_library(${PROJECT_NAME}::DSP ALIAS ${PROJECT_NAME}_dsp)

    target_include_directories(${PROJECT_NAME}_dsp
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )

    target_link_libraries(${PROJECT_NAME}_dsp PUBLIC ${PROJECT_NAME}_core)

    # Signalsmith Stretch (MIT, header-only) shifts the copies of
    # pitch::PitchBank. Private: its headers and templates stay inside
    # PitchBank.cpp and nothing of it is exported or installed. A parent
    # project that already provides the targets is reused.
    if(NOT TARGET signalsmith-stretch)
        FetchContent_Declare(
            signalsmith-stretch
            GIT_REPOSITORY https://github.com/Signalsmith-Audio/signalsmith-stretch.git
            GIT_TAG 57b93f4e9206a089a45387eaa39bdc9f310d3308
            SYSTEM
        )
        FetchContent_MakeAvailable(signalsmith-stretch)
    endif()
    target_include_directories(${PROJECT_NAME}_dsp SYSTEM PRIVATE
        $<TARGET_PROPERTY:signalsmith-stretch,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:signalsmith-linear,INTERFACE_INCLUDE_DIRECTORIES>
    )
    target_compile_definitions(${PROJECT_NAME}_dsp PRIVATE
        $<TARGET_PROPERTY:signalsmith-linear,INTERFACE_COMPILE_DEFINITIONS>
    )
    if(APPLE)
        target_link_libraries(${PROJECT_NAME}_dsp PRIVATE "-framework Accelerate")
    endif()
    # Shifting a bank is seconds of FFT work at load time: optimise it even in
    # Debug builds. Not with MSVC in Debug: /O2 is rejected next to its /RTC1.
    set_source_files_properties(src/dsp/pitch/PitchBank.cpp
        PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,$<$<NOT:$<CONFIG:Debug>>:/O2>,-O3>"
    )

    target_compile_definitions(${PROJECT_NAME}_dsp
        PUBLIC
        # Set TANH_DSP_ENABLED to enable DSP features
        -DTANH_DSP_ENABLED
    )

    # The FFT behind thl::dsp::fft::RealFft (TANH_FFT_BACKEND: pffft or accelerate).
    include(cmake/fft-backend.cmake)
    tanh_add_fft_backend(${PROJECT_NAME}_dsp)

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_dsp)
endif()

# Resonator is part of DSP.
if(TANH_BUILD_DSP)
    add_library(${PROJECT_NAME}_resonator
        src/dsp/rings-resonator/RingsModalResonator.cpp
        src/dsp/rings-resonator/RingsString.cpp
        src/dsp/rings-resonator/RingsVoiceManager.cpp
        src/dsp/rings-resonator/RingsFmVoice.cpp
        src/dsp/rings-resonator/RingsStringSynthPart.cpp
        src/dsp/synth/RingsResonatorSynthProcessor.cpp
    )

    set_target_properties(${PROJECT_NAME}_resonator PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR})

    add_library(${PROJECT_NAME}::Resonator ALIAS ${PROJECT_NAME}_resonator)
    # Compatibility alias: ResonatorCore now maps to the unified Resonator target.
    add_library(${PROJECT_NAME}::ResonatorCore ALIAS ${PROJECT_NAME}_resonator)

    target_include_directories(${PROJECT_NAME}_resonator
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )

    target_link_libraries(${PROJECT_NAME}_resonator
        PUBLIC
        ${PROJECT_NAME}_dsp
    )

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(${PROJECT_NAME}_resonator PRIVATE
            -Wno-unused-local-typedefs
            -Wno-unused-parameter
            -Wno-sign-compare
            -Wno-unused-variable
            -Wno-c++11-narrowing
        )
    endif()

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_resonator)
endif()

# Modulation component (depends on DSP and Parameters; State is optional).
# Parameters are read through a ParameterBackend. With State,
# StateParameterBackend and ModulationMatrix(thl::State&) are compiled in.
if(TANH_BUILD_MODULATION)
    if(NOT TARGET ${PROJECT_NAME}_dsp)
        message(FATAL_ERROR "Modulation component requires DSP component")
    endif()

    # moodycamel/readerwriterqueue — header-only lock-free SPSC queue used by
    # InputEventQueue to transport UI-thread events to the audio thread.
    FetchContent_Declare(
        readerwriterqueue
        GIT_REPOSITORY https://github.com/cameron314/readerwriterqueue.git
        GIT_TAG v1.0.6
        GIT_SHALLOW TRUE
        SYSTEM
    )
    FetchContent_MakeAvailable(readerwriterqueue)

    add_library(${PROJECT_NAME}_modulation
        src/modulation/ModulationMatrix.cpp
        src/modulation/LFOSource.cpp
        src/modulation/InputEventQueue.cpp
        src/modulation/MotionLane.cpp
        src/modulation/MotionLaneProcessing.cpp
        src/modulation/MotionRecorder.cpp
        src/modulation/MotionTransform.cpp
        src/modulation/MotionTakeRecorder.cpp
        src/modulation/MotionLaneStore.cpp
        src/modulation/MotionLanePlayer.cpp
        src/modulation/MotionCompositor.cpp
    )

    set_target_properties(${PROJECT_NAME}_modulation PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR})

    add_library(${PROJECT_NAME}::Modulation ALIAS ${PROJECT_NAME}_modulation)

    # readerwriterqueue is used in a public header (InputEventQueue.h). Its
    # INTERFACE target carries a bare source-tree include path that cannot be
    # exported, so add the directory ourselves: the build tree reads it from
    # the FetchContent checkout, an installed package from the headers that
    # readerwriterqueue's own install rule places under include/readerwriterqueue.
    target_include_directories(${PROJECT_NAME}_modulation
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${readerwriterqueue_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/readerwriterqueue>
    )

    target_link_libraries(${PROJECT_NAME}_modulation
        PUBLIC
        ${PROJECT_NAME}_dsp
        ${PROJECT_NAME}_parameters
        nlohmann_json::nlohmann_json
    )

    if(TARGET ${PROJECT_NAME}_state)
        target_sources(${PROJECT_NAME}_modulation PRIVATE src/modulation/StateParameterBackend.cpp)
        target_link_libraries(${PROJECT_NAME}_modulation PUBLIC ${PROJECT_NAME}_state)
    endif()

    target_compile_definitions(${PROJECT_NAME}_modulation
        PUBLIC
        -DTANH_MODULATION_ENABLED
    )

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_modulation)
endif()

# AudioIO component (depends on Core)
if(TANH_BUILD_AUDIO_IO)
    if(NOT TARGET ${PROJECT_NAME}_core)
        message(FATAL_ERROR "AudioIO component requires Core component")
    endif()

    FetchContent_Declare(
        miniaudio
        GIT_REPOSITORY https://github.com/mackron/miniaudio.git
        GIT_TAG 0.11.24
        GIT_SHALLOW TRUE
        SYSTEM
    )
    set(MINIAUDIO_NO_EXTRA_NODES ON CACHE BOOL "" FORCE)
    set(MINIAUDIO_NO_LIBVORBIS ON CACHE BOOL "" FORCE)
    set(MINIAUDIO_NO_LIBOPUS ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(miniaudio)

    # Suppress warnings from miniaudio source compilation
    target_compile_options(miniaudio PRIVATE -w)

    # On iOS, miniaudio.c includes AVFoundation which contains Objective-C
    # syntax. The FetchContent target compiles it as plain C, so we must
    # force Objective-C compilation and disable code signing.
    if(TANH_OPERATING_SYSTEM STREQUAL "iOS")
        # Force miniaudio.c to compile as Objective-C
        set_source_files_properties(
            ${miniaudio_SOURCE_DIR}/miniaudio.c
            TARGET_DIRECTORY miniaudio
            PROPERTIES COMPILE_FLAGS "-x objective-c"
        )

        get_property(miniaudio_targets DIRECTORY ${miniaudio_SOURCE_DIR} PROPERTY BUILDSYSTEM_TARGETS)
        tanh_ios_disable_code_signing(${miniaudio_targets})
    endif()


    add_library(${PROJECT_NAME}_audio_io
        src/audio-io/AudioBackend.cpp
        src/audio-io/AudioDeviceManager.cpp
        src/audio-io/AudioFileLoader.cpp
        src/audio-io/AudioFileSink.cpp
        src/audio-io/AudioFileWriter.cpp
        src/audio-io/AudioPlayerSource.cpp
        src/audio-io/DataSource.cpp
        src/audio-io/MultitrackRecorder.cpp
        src/audio-io/Take.cpp
        src/audio-io/TakeExport.cpp
        src/audio-io/WavStreamWriter.cpp
        src/audio-io/miniaudio_impl.cpp
    )

    if(TANH_OPERATING_SYSTEM STREQUAL "Android")
        target_sources(${PROJECT_NAME}_audio_io PRIVATE src/audio-io/AndroidAudioDevices.cpp)
    endif()

    if(TANH_OPERATING_SYSTEM STREQUAL "iOS")
        target_sources(${PROJECT_NAME}_audio_io PRIVATE src/audio-io/iOSAudioDevices.mm)
    endif()

    # On Apple platforms, miniaudio implementation includes Objective-C code
    # for CoreAudio/AVFoundation, so it must be compiled as Objective-C++
    if(APPLE)
        set_source_files_properties(
            src/audio-io/miniaudio_impl.cpp
            PROPERTIES COMPILE_FLAGS "-x objective-c++"
        )
    endif()

    set_target_properties(${PROJECT_NAME}_audio_io PROPERTIES 
        VERSION ${PROJECT_VERSION} 
        SOVERSION ${PROJECT_VERSION_MAJOR})

    add_library(${PROJECT_NAME}::AudioIO ALIAS ${PROJECT_NAME}_audio_io)

    # miniaudio is an implementation detail (no public header includes it);
    # expose it in the build tree only so the exported target stays relocatable.
    target_include_directories(${PROJECT_NAME}_audio_io
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${miniaudio_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )

    target_link_libraries(${PROJECT_NAME}_audio_io PUBLIC ${PROJECT_NAME}_core)

    # nlohmann_json is header-only and used in src/audio-io/Take.cpp alone: build-tree
    # only, so the exported target does not carry it.
    target_link_libraries(${PROJECT_NAME}_audio_io PRIVATE
        $<BUILD_INTERFACE:nlohmann_json::nlohmann_json>)

    # Link platform-specific frameworks required by miniaudio
    if(TANH_OPERATING_SYSTEM STREQUAL "iOS")
        target_link_libraries(${PROJECT_NAME}_audio_io PUBLIC
            "-framework AVFoundation"
            "-framework AudioToolbox"
            "-framework CoreAudio"
            "-framework CoreMIDI"
            "-framework Accelerate"
            "-framework Foundation"
            "-lobjc"
        )
    elseif(TANH_OPERATING_SYSTEM STREQUAL "macOS")
        target_link_libraries(${PROJECT_NAME}_audio_io PUBLIC
            "-framework CoreAudio"
            "-framework AudioToolbox"
            "-framework CoreFoundation"
        )
    endif()

    target_compile_definitions(${PROJECT_NAME}_audio_io
        PUBLIC
        # Set TANH_AUDIO_IO_ENABLED to enable AudioIO features
        -DTANH_AUDIO_IO_ENABLED
    )

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_audio_io)
endif()

if(TANH_BUILD_GRAPH)
    if(NOT TARGET ${PROJECT_NAME}_core)
        message(FATAL_ERROR "Graph component requires Core Component")
    endif()
    if(NOT TARGET ${PROJECT_NAME}_dsp)
        message(FATAL_ERROR "Graph component requires DSP component")
    endif()

    add_library(${PROJECT_NAME}_graph
        src/graph/Graph.cpp
    )

    set_target_properties(${PROJECT_NAME}_graph PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR})
    
    add_library(${PROJECT_NAME}::Graph ALIAS ${PROJECT_NAME}_graph)

    target_include_directories(${PROJECT_NAME}_graph
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )

    target_link_libraries(${PROJECT_NAME}_graph PUBLIC ${PROJECT_NAME}_core ${PROJECT_NAME}_dsp)
    target_compile_definitions(${PROJECT_NAME}_graph PUBLIC -DTANH_GRAPH_ENABLED)

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_graph)

endif()

if(TANH_BUILD_PERIPHERALS)
    if(NOT TARGET ${PROJECT_NAME}_core)
        message(FATAL_ERROR "Peripherals component requires Core component")
    endif()

    # One source set for every platform: the GPIO and I2C classes use the Linux character
    # devices under THL_PLATFORM_LINUX and throw elsewhere, so nothing links a system library.
    add_library(${PROJECT_NAME}_peripherals
        src/peripherals/AngleTracker.cpp
        src/peripherals/As5600.cpp
        src/peripherals/FileDescriptor.cpp
        src/peripherals/GpioInput.cpp
        src/peripherals/I2cDevice.cpp
        src/peripherals/ToggleSwitch.cpp
    )

    set_target_properties(${PROJECT_NAME}_peripherals PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR})

    add_library(${PROJECT_NAME}::Peripherals ALIAS ${PROJECT_NAME}_peripherals)

    target_include_directories(${PROJECT_NAME}_peripherals
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )

    target_link_libraries(${PROJECT_NAME}_peripherals PUBLIC ${PROJECT_NAME}_core)
    target_compile_definitions(${PROJECT_NAME}_peripherals PUBLIC -DTANH_PERIPHERALS_ENABLED)

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_peripherals)
endif()

if(TANH_BUILD_NET)
    if(NOT TARGET ${PROJECT_NAME}_core)
        message(FATAL_ERROR "Net component requires Core component")
    endif()

    # Sha256 depends on nothing but Core: always part of Net.
    add_library(${PROJECT_NAME}_net
        src/net/Sha256.cpp
    )

    # The UDP transport: POSIX sockets, Winsock on Windows. Not for Emscripten, where a
    # page has no sockets (the OSC codec and Router still build there).
    if(NOT TANH_OPERATING_SYSTEM STREQUAL "Emscripten")
        target_sources(${PROJECT_NAME}_net PRIVATE src/net/Udp.cpp)
        if(TANH_OPERATING_SYSTEM STREQUAL "Windows")
            target_link_libraries(${PROJECT_NAME}_net PRIVATE ws2_32)
        endif()
    endif()

    if(TANH_NET_HTTP)
        target_sources(${PROJECT_NAME}_net PRIVATE
            src/net/http/AssetStore.cpp
            src/net/http/Client.cpp
        )

        # HTTPS comes from the platform, never from a vendored TLS stack: validation
        # uses the OS trust store, so there is no CA bundle to ship or rotate inside
        # a released plugin. Each platform is named explicitly — a catch-all would
        # quietly link whatever libcurl happened to be installed on a platform that
        # has its own API, which is the opposite of the intent.
        if(NOT TANH_NET_FORCE_CURL AND (TANH_OPERATING_SYSTEM STREQUAL "macOS"
                                        OR TANH_OPERATING_SYSTEM STREQUAL "iOS"))
            target_sources(${PROJECT_NAME}_net PRIVATE src/net/http/Client_apple.mm)
            # ARC for this file only. Without it the backend is manual reference
            # counting and leaks the delegate, the operation queue and the semaphore
            # on every request — seven of each for one pack install. The rest of the
            # library has no Objective-C that allocates, so this stays local.
            set_source_files_properties(src/net/http/Client_apple.mm
                PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
            target_link_libraries(${PROJECT_NAME}_net PRIVATE "-framework Foundation" "-lobjc")

        elseif(TANH_OPERATING_SYSTEM STREQUAL "Linux" OR TANH_NET_FORCE_CURL)
            # libcurl is the system HTTP library on Linux and validates against the
            # system trust store, so it is the platform-native answer there in the
            # same sense NSURLSession is on Apple — Linux has no other OS-level HTTP
            # API. This is also what gives CI teeth: the sanitizer and Linux test
            # legs run here, and without a real backend every transport and store
            # test skips, so ASan/TSan/LSan/RTSan never see this component.
            find_package(CURL REQUIRED)
            target_sources(${PROJECT_NAME}_net PRIVATE src/net/http/Client_curl.cpp)
            target_link_libraries(${PROJECT_NAME}_net PRIVATE CURL::libcurl)

        elseif(TANH_OPERATING_SYSTEM STREQUAL "Windows")
            # WinHTTP is the OS API: system proxy configuration and the system
            # certificate store, no vendored TLS. Deliberately not libcurl — on
            # Windows curl is not a system library, so it would arrive with its own
            # TLS stack and a CA bundle to maintain.
            target_sources(${PROJECT_NAME}_net PRIVATE src/net/http/Client_windows.cpp)
            target_link_libraries(${PROJECT_NAME}_net PRIVATE winhttp)

        elseif(TANH_OPERATING_SYSTEM STREQUAL "Android")
            # The NDK ships no HTTP client and no libcurl, so the backend goes
            # through java.net.HttpURLConnection over JNI. That needs the process's
            # JavaVM: thl::net::http::set_android_java_vm() must be called during startup,
            # and until it is, supported() is false and requests report Unsupported.
            target_sources(${PROJECT_NAME}_net PRIVATE src/net/http/Client_android.cpp)

        else()
            # Anything else (wasm, unknown): the component still builds and every
            # request reports http::Status::Unsupported, which http::Client::supported()
            # lets a caller check once rather than discover per transfer.
            target_sources(${PROJECT_NAME}_net PRIVATE src/net/http/Client_unsupported.cpp)
        endif()

        target_compile_definitions(${PROJECT_NAME}_net PUBLIC -DTANH_NET_HTTP_ENABLED)
    endif()

    # OSC 1.0, implemented here rather than through liblo: parsing allocates nothing, no
    # thread runs but the receiver's, no library is linked. With State (and the transport),
    # StateOscBridge is compiled in and Net links State, as Modulation does.
    if(TANH_NET_OSC)
        target_sources(${PROJECT_NAME}_net PRIVATE
            src/net/osc/Message.cpp
            src/net/osc/Pattern.cpp
            src/net/osc/Router.cpp
        )
        if(TARGET ${PROJECT_NAME}_state AND NOT TANH_OPERATING_SYSTEM STREQUAL "Emscripten")
            target_sources(${PROJECT_NAME}_net PRIVATE src/net/osc/StateOscBridge.cpp)
            target_link_libraries(${PROJECT_NAME}_net PUBLIC ${PROJECT_NAME}_state)
        endif()
        target_compile_definitions(${PROJECT_NAME}_net PUBLIC -DTANH_NET_OSC_ENABLED)
    endif()

    set_target_properties(${PROJECT_NAME}_net PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR})

    add_library(${PROJECT_NAME}::Net ALIAS ${PROJECT_NAME}_net)

    target_include_directories(${PROJECT_NAME}_net
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )

    target_link_libraries(${PROJECT_NAME}_net PUBLIC ${PROJECT_NAME}_core)

    target_compile_definitions(${PROJECT_NAME}_net PUBLIC -DTANH_NET_ENABLED)

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_net)
endif()

# Link component (depends on DSP). LinkTransportClock and the LinkBackend seam
# live in DSP and need no Link SDK; this target adds LinkSession over the
# platform SDK. Link headers stay private (pimpl), so nothing Link-specific
# reaches consumers' include paths.
if(TANH_BUILD_LINK)
    if(NOT TARGET ${PROJECT_NAME}_dsp)
        message(FATAL_ERROR "Link component requires DSP component")
    endif()

    # One platform source (below); the wire-format and sharing helpers both SDK
    # backends use are header-only and private (src/link).
    add_library(${PROJECT_NAME}_link)

    if(TANH_OPERATING_SYSTEM STREQUAL "iOS")
        # The C++ SDK is not for iOS ("iOS developers should not use this repo");
        # LinkKit ships as a binary release. Custom LinkKit builds are GPL and not
        # App Store compatible, so only the official release zip is used.
        if(CMAKE_VERSION VERSION_LESS 3.28)
            # target_link_libraries() links an .xcframework from CMake 3.28 on.
            message(FATAL_ERROR "TANH_BUILD_LINK on iOS needs CMake 3.28 or newer "
                "(LinkKit is an .xcframework); this is ${CMAKE_VERSION}")
        endif()
        FetchContent_Declare(
            linkkit
            URL https://github.com/Ableton/LinkKit/releases/download/LinkKit-4.1.2/LinkKit.zip
            URL_HASH SHA256=874665a33178403cb5051148467db73cab46397e73d2a0790b5725754df11e66
        )
        FetchContent_MakeAvailable(linkkit)
        set(TANH_LINKKIT_DIR "${linkkit_SOURCE_DIR}" CACHE INTERNAL
            "LinkKit release (LinkKit.xcframework, LinkKitResources.bundle)")
        # Apps must copy this bundle into their resources (settings view strings).
        set(TANH_LINKKIT_RESOURCES_BUNDLE "${linkkit_SOURCE_DIR}/LinkKitResources.bundle"
            CACHE INTERNAL "LinkKitResources.bundle to bundle with the app")

        target_sources(${PROJECT_NAME}_link PRIVATE src/link/LinkSession_linkkit.mm)
        set_source_files_properties(src/link/LinkSession_linkkit.mm
            PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        # The headers are identical in every slice; CMake picks the library slice.
        target_include_directories(${PROJECT_NAME}_link SYSTEM PRIVATE
            "${linkkit_SOURCE_DIR}/LinkKit.xcframework/ios-arm64/Headers")
        # LinkKit is not installed: an installed static tanh_link needs the
        # consumer to link LinkKit.xcframework itself.
        if(TANH_WITH_INSTALL AND NOT BUILD_SHARED_LIBS)
            message(NOTICE "tanh: an installed static tanh::Link does not carry LinkKit; "
                "link ${linkkit_SOURCE_DIR}/LinkKit.xcframework in the consuming app")
        endif()
        target_link_libraries(${PROJECT_NAME}_link PRIVATE
            "$<BUILD_INTERFACE:${linkkit_SOURCE_DIR}/LinkKit.xcframework>"
            "-framework AudioToolbox"
            "-framework Foundation"
            "-framework UIKit"
            "-framework CoreGraphics"
            "-lobjc"
        )
    elseif(TANH_OPERATING_SYSTEM STREQUAL "macOS" OR TANH_OPERATING_SYSTEM STREQUAL "Linux"
           OR TANH_OPERATING_SYSTEM STREQUAL "Windows" OR TANH_OPERATING_SYSTEM STREQUAL "Android")
        # Header-only C++ SDK pinned to the commit of tag Link-4.1; asio-standalone is
        # a submodule. SOURCE_SUBDIR points nowhere so Link's own examples and
        # tests are not added. Unlike the other pins: no GIT_SHALLOW (a shallow
        # clone cannot check out a commit hash) and no SYSTEM (that marks only
        # add_subdirectory()'d targets; the SDK's config makes Ableton::Link an
        # imported target, whose headers are system headers already).
        FetchContent_Declare(
            abletonlink
            GIT_REPOSITORY https://github.com/Ableton/link.git
            GIT_TAG 9c9091275e707ab09d09a5a608fcdb84bf0dec85  # Link-4.1
            GIT_SUBMODULES_RECURSE TRUE
            SOURCE_SUBDIR tanh-no-add-subdirectory
        )
        FetchContent_MakeAvailable(abletonlink)
        # AbletonLinkConfig.cmake sets CMAKE_CXX_STANDARD 17; a function scope keeps
        # that from leaking into tanh while the imported target stays visible.
        function(tanh_include_ableton_link link_dir)
            include("${link_dir}/AbletonLinkConfig.cmake")
        endfunction()
        tanh_include_ableton_link("${abletonlink_SOURCE_DIR}")

        # Android: the SDK's Linux platform (its CMake lists Android there); the app
        # declares CHANGE_WIFI_MULTICAST_STATE and the session holds a multicast lock.
        target_sources(${PROJECT_NAME}_link PRIVATE
            src/link/LinkSession_ableton.cpp
            src/link/AndroidMulticastLock.cpp)
        target_link_libraries(${PROJECT_NAME}_link PRIVATE $<BUILD_INTERFACE:Ableton::Link>)
        # The system libraries Ableton::Link adds, named again so that an installed
        # static tanh_link still carries them (BUILD_INTERFACE drops them from the
        # export). Windows gets its libraries through #pragma comment(lib).
        if(TANH_OPERATING_SYSTEM STREQUAL "Linux")
            target_link_libraries(${PROJECT_NAME}_link PRIVATE atomic pthread)
        endif()
        if(TANH_OPERATING_SYSTEM STREQUAL "Windows")
            link_pin_win32_winnt(${PROJECT_NAME}_link)  # uniform _WIN32_WINNT (Link README)
        endif()
    else()
        message(FATAL_ERROR
            "TANH_BUILD_LINK is not supported on ${TANH_OPERATING_SYSTEM} (Link runs on "
            "macOS, Linux, Windows, Android and iOS)")
    endif()

    set_target_properties(${PROJECT_NAME}_link PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR})

    add_library(${PROJECT_NAME}::Link ALIAS ${PROJECT_NAME}_link)

    target_include_directories(${PROJECT_NAME}_link
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )

    target_link_libraries(${PROJECT_NAME}_link PUBLIC ${PROJECT_NAME}_dsp)
    target_compile_definitions(${PROJECT_NAME}_link PUBLIC -DTANH_LINK_ENABLED)

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_link)
endif()

if(TANH_BUILD_MIDI)
    if(NOT TARGET ${PROJECT_NAME}_core)
        message(FATAL_ERROR "Midi component requires Core component")
    endif()

    # The internal MIDI format: Universal MIDI Packets, the MIDI 1.0 byte-stream
    # parser in front of them and the MIDI 1.0 view behind them. Plain C++ on every
    # platform; the device backends (CoreMIDI, Android) attach here.
    add_library(${PROJECT_NAME}_midi
        src/midi/Midi1StreamParser.cpp
        src/midi/Midi1Converter.cpp
        src/midi/DeviceManager.cpp
        src/midi/BlockEventCollector.cpp
        src/midi/EventDecoder.cpp
        src/midi/VoiceAllocator.cpp
        src/midi/EventStream.cpp
        src/midi/Monitor.cpp
    )

    # The device backend behind DeviceManager. Each platform is named explicitly, as
    # for Net; anything without one gets the stub, so the component builds everywhere
    # and DeviceManager::supported() tells a caller once.
    if(TANH_OPERATING_SYSTEM STREQUAL "macOS" OR TANH_OPERATING_SYSTEM STREQUAL "iOS")
        target_sources(${PROJECT_NAME}_midi PRIVATE src/midi/DeviceBackend_apple.mm)
        # ARC for this file only: it owns a dispatch queue and hands blocks that capture
        # C++ objects to CoreMIDI and libdispatch.
        set_source_files_properties(src/midi/DeviceBackend_apple.mm
            PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        target_link_libraries(${PROJECT_NAME}_midi PRIVATE
            "-framework CoreMIDI" "-framework CoreFoundation" "-framework Foundation" "-lobjc")
    elseif(TANH_OPERATING_SYSTEM STREQUAL "Android")
        # android.media.midi over JNI. Receiving needs a Java class, which CMake cannot
        # deliver: the app compiles android/java/ in (and keeps it from R8 with
        # android/consumer-rules.pro) and calls thl::midi::set_android_java_vm() in
        # JNI_OnLoad. Until then running() is false and no input is listed.
        target_sources(${PROJECT_NAME}_midi PRIVATE src/midi/DeviceBackend_android.cpp)
    else()
        target_sources(${PROJECT_NAME}_midi PRIVATE src/midi/DeviceBackend_unsupported.cpp)
    endif()

    set_target_properties(${PROJECT_NAME}_midi PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR})

    add_library(${PROJECT_NAME}::Midi ALIAS ${PROJECT_NAME}_midi)

    target_include_directories(${PROJECT_NAME}_midi
        PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )

    target_link_libraries(${PROJECT_NAME}_midi PUBLIC ${PROJECT_NAME}_core)

    target_compile_definitions(${PROJECT_NAME}_midi PUBLIC -DTANH_MIDI_ENABLED)

    # MIDI as modulation sources (tanh/modulation/MidiSources.h) belongs to Modulation and
    # is compiled in when both components are built, as StateParameterBackend is with State.
    if(TARGET ${PROJECT_NAME}_modulation)
        target_sources(${PROJECT_NAME}_modulation PRIVATE src/modulation/MidiSources.cpp)
        target_link_libraries(${PROJECT_NAME}_modulation PUBLIC ${PROJECT_NAME}_midi)
    endif()

    list(APPEND TANH_BUILT_COMPONENTS ${PROJECT_NAME}_midi)
endif()

# ==============================================================================
# Symbol policy and common settings of every component (cmake/tanh/symbol-policy.cmake)
# ==============================================================================
#
# Hidden visibility on every platform; TANH_API (include/tanh/core/Exports.h) is the
# allowlist — TANH_BUILDING (PRIVATE) selects dllexport while a component is compiled,
# TANH_STATIC (PUBLIC, so it reaches consumers through the CMake package) makes
# TANH_API empty for static components, whose objects become part of the consumer and
# must neither be exported from it nor be dllimport'ed. Shared components additionally
# pin their export table to namespace thl at link time (generated version script /
# -exported_symbols_list): -fvisibility=hidden cannot hide what a header stamps
# default-visibility itself (libstdc++ wraps namespace std in visibility("default")),
# and miniaudio, nlohmann::json and moodycamel must never leave the component that
# embeds them. test/exports verifies the result in CTest. Static components in a
# plugin are hidden by construction; the plugin's own export list does the rest.
# Enable discovery before entering the plugin test subdirectory.
if(TANH_WITH_TESTS)
    set_property(GLOBAL PROPERTY CTEST_TARGETS_ADDED 1)
    include(CTest)
endif()
include(cmake/plugin-components.cmake)
include(cmake/tanh/symbol-policy.cmake)
include(cmake/tanh/sanitizers.cmake)

# The TANH_WITH_* sanitizers of one library: every component, and the second core library
# of test/abi-namespace.
function(_tanh_apply_sanitizers target)
    if(TANH_WITH_RTSAN)
        tanh_add_sanitizer(${target} rtsan DEFINE TANH_WITH_RTSAN)
    endif()
    if(TANH_WITH_ASAN)
        tanh_add_sanitizer(${target} asan DEFINE TANH_WITH_ASAN
            IGNORELIST "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/sanitizers/asan_ignorelist.txt")
    endif()
    if(TANH_WITH_USAN)
        tanh_add_sanitizer(${target} ubsan DEFINE TANH_WITH_USAN)
    endif()
    if(TANH_WITH_TSAN)
        tanh_add_sanitizer(${target} tsan DEFINE TANH_WITH_TSAN)
    endif()
    if(TANH_WITH_MSAN)
        tanh_add_sanitizer(${target} msan DEFINE TANH_WITH_MSAN)
    endif()
    if(TANH_WITH_LSAN)
        tanh_add_sanitizer(${target} lsan DEFINE TANH_WITH_LSAN)
    endif()
endfunction()

foreach(target ${TANH_BUILT_COMPONENTS})
    # tanh_add_core_library() applies the policy to the core itself.
    if(NOT target STREQUAL "${PROJECT_NAME}_core")
        tanh_apply_symbol_policy(${target} EXPORT_PREFIX TANH)
        tanh_set_export_allowlist(${target} NAMESPACE thl)

        # Only apps need a signature on iOS.
        tanh_ios_disable_code_signing(${target})
    endif()

    _tanh_apply_sanitizers(${target})
endforeach()

# ==============================================================================
# Add install targets for the library
# ==============================================================================

# Exported (installed) target names: tanh::Core, tanh::State, ... — the same
# names the build-tree ALIAS targets use, so `find_package(tanh COMPONENTS Core)`
# and `add_subdirectory(tanh-lib)` consumers link identically.
foreach(_pair
        "${PROJECT_NAME}_core=Core"
        "${PROJECT_NAME}_parameters=Parameters"
        "${PROJECT_NAME}_state=State"
        "${PROJECT_NAME}_dsp=DSP"
        "${PROJECT_NAME}_resonator=Resonator"
        "${PROJECT_NAME}_modulation=Modulation"
        "${PROJECT_NAME}_audio_io=AudioIO"
        "${PROJECT_NAME}_graph=Graph"
        "${PROJECT_NAME}_peripherals=Peripherals"
        "${PROJECT_NAME}_net=Net"
        "${PROJECT_NAME}_link=Link"
        "${PROJECT_NAME}_midi=Midi")
    string(REPLACE "=" ";" _pair "${_pair}")
    list(GET _pair 0 _target)
    list(GET _pair 1 _export_name)
    if(TARGET ${_target})
        set_target_properties(${_target} PROPERTIES EXPORT_NAME ${_export_name})
    endif()
endforeach()

if(TANH_WITH_INSTALL)
    include(cmake/install.cmake)
endif()
if(TANH_WITH_PACKAGING)
    if(NOT PROJECT_IS_TOP_LEVEL)
        message(FATAL_ERROR "TANH_WITH_PACKAGING is only supported when tanh-lib is the top-level project")
    endif()
    include(cmake/tanh/package.cmake)
    tanh_cpack_debian(
        VENDOR "tanh-lab"
        CONTACT "fares.schulz@tu-berlin.de"
        RUNTIME_DESCRIPTION "modular real-time-safe C++ audio library"
        DEV_DESCRIPTION "headers and CMake package for libtanh${PROJECT_VERSION_MAJOR}")
endif()

# ==============================================================================
# Add tests, examples, and documentation
# ==============================================================================

if (TANH_WITH_TESTS)
    include(cmake/tanh/test-deps.cmake)
    tanh_fetch_googletest(VERSION v1.14.0)
    # test-deps.cmake includes GoogleTest inside a function, which breaks test discovery on
    # older CMake (e.g. 3.28). Remove once tanh-tooling includes it at file scope.
    include(GoogleTest)
    include(cmake/register-tests.cmake)
    tanh_fetch_googlebenchmark(VERSION v1.9.1)
    if (TANH_BUILD_CORE)
        add_subdirectory(test/core)
    endif()
    if (TANH_BUILD_STATE)
        add_subdirectory(test/state)
    endif()
    if (TANH_BUILD_DSP)
        add_subdirectory(test/dsp)
    endif()
    if (TANH_BUILD_MODULATION)
        add_subdirectory(test/modulation)
    endif()
    if (TANH_BUILD_AUDIO_IO)
        add_subdirectory(test/audio-io)
    endif()
    if (TANH_BUILD_NET)
        add_subdirectory(test/net)
    endif()
    if (TANH_BUILD_LINK)
        add_subdirectory(test/link)
    endif()
    if (TANH_BUILD_GRAPH)
        add_subdirectory(test/graph)
    endif()
    if (TANH_BUILD_PERIPHERALS)
        add_subdirectory(test/peripherals)
    endif()
    if (TANH_BUILD_MIDI)
        add_subdirectory(test/midi)
    endif()

    # clang-tidy checks every source under test/, also the install consumer, which is its
    # own project: a target against the in-tree component gives it a compile-database
    # entry (never built; test/install-modulation builds it against the installed package).
    if(TARGET ${PROJECT_NAME}_modulation)
        add_executable(install_modulation_consumer EXCLUDE_FROM_ALL test/install-modulation/main.cpp)
        target_link_libraries(install_modulation_consumer PRIVATE ${PROJECT_NAME}::Modulation)
    endif()

    # The export-table invariant and the ABI namespace, on the desktop formats where the
    # binaries can be inspected.
    if(NOT CMAKE_CROSSCOMPILING AND TANH_BINARY_FORMAT MATCHES "^(ELF|Mach-O|PE)$")
        add_subdirectory(test/exports)
        if(TANH_BUILD_CORE)
            add_subdirectory(test/abi-namespace)
        endif()
    endif()

    # On iOS, test executables become .app bundles and need a bundle identifier
    # for simctl install/launch to work (no-op elsewhere).
    set(_ios_team "")
    if(DEVELOPMENT_TEAM)
        set(_ios_team DEVELOPMENT_TEAM "${DEVELOPMENT_TEAM}")
    endif()
    foreach(_test test_core test_core_allocation test_state test_dsp test_modulation test_audio_io test_net test_link test_graph test_peripherals test_midi test_net_osc_allocation test_dsp_allocation benchmark_state benchmark_graph benchmark_modulation benchmark_dsp)
        if(TARGET ${_test})
            tanh_ios_test_bundle(${_test} BUNDLE_ID_PREFIX com.tanh ${_ios_team})
        endif()
    endforeach()
endif()

if(TANH_WITH_EXAMPLES AND TARGET tanh_audio_io AND TANH_OPERATING_SYSTEM STREQUAL "iOS")
    add_subdirectory(examples/ios/audio-io)
endif()

# Documentation: Doxygen -> Breathe -> Sphinx, target `sphinx-docs` (never in ALL).
if(TANH_WITH_DOCS)
    add_subdirectory(docs)
endif()
