# ==============================================================================
# Install the library
# ==============================================================================
#
# Installs the built components, their public headers and a CMake package
# (tanhConfig.cmake + tanhTargets.cmake) so consumers can do
#
#     find_package(tanh REQUIRED COMPONENTS Core)
#     target_link_libraries(app PRIVATE tanh::Core)
#
# Works both for top-level builds and when tanh-lib is embedded via
# FetchContent/add_subdirectory: in the latter case the components join the
# parent's install prefix, and the parent's own exported targets may reference
# tanh::<Component> (its Config must then find_dependency(tanh)).

# for CMAKE_INSTALL_INCLUDEDIR and others definition
include(GNUInstallDirs)

if(NOT TANH_BUILT_COMPONENTS)
    return()
endif()

# --- Third-party notices -------------------------------------------------------

# What the components embed and the notices a product that ships them must carry.
install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
    COMPONENT runtime
)

# --- Public headers ------------------------------------------------------------

# Shared by every component (Logger.h pulls in the sanitizer macros).
install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/include/tanh/tanh.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/tanh
    COMPONENT dev
)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/tanh/utils
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/tanh
    COMPONENT dev
)

# Component -> (header directory, umbrella header) under include/tanh/. The
# resonator headers live inside dsp/ and are installed by the DSP entry (the
# Resonator component is only ever built together with DSP).
set(_tanh_header_dirs
    "tanh_platform=platform"
    "tanh_gui=gui"
    "tanh_webview=webview"
    "tanh_plugin=plugin"
    "tanh_clap=clap"

    "${PROJECT_NAME}_core=core"
    "${PROJECT_NAME}_parameters=parameters"
    "${PROJECT_NAME}_state=state"
    "${PROJECT_NAME}_dsp=dsp"
    "${PROJECT_NAME}_modulation=modulation"
    "${PROJECT_NAME}_audio_io=audio-io"
    "${PROJECT_NAME}_link=link"
    "${PROJECT_NAME}_graph=graph"
    "${PROJECT_NAME}_peripherals=peripherals"
    "${PROJECT_NAME}_midi=midi"
    "${PROJECT_NAME}_net=net")
set(_tanh_umbrella_headers
    "${PROJECT_NAME}_core=core.h"
    "${PROJECT_NAME}_parameters=parameters.h"
    "${PROJECT_NAME}_state=state.h"
    "${PROJECT_NAME}_dsp=dsp.h"
    "${PROJECT_NAME}_audio_io=audio_io.h"
    "${PROJECT_NAME}_link=link.h"
    "${PROJECT_NAME}_peripherals=peripherals.h"
    "${PROJECT_NAME}_midi=midi.h"
    "${PROJECT_NAME}_net=net.h")

foreach(target IN LISTS TANH_BUILT_COMPONENTS)
    foreach(_entry IN LISTS _tanh_header_dirs)
        string(REPLACE "=" ";" _entry "${_entry}")
        list(GET _entry 0 _entry_target)
        list(GET _entry 1 _entry_dir)
        if(_entry_target STREQUAL target)
            install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/tanh/${_entry_dir}
                DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/tanh
                COMPONENT dev
            )
        endif()
    endforeach()
    # The core's generated tanh/core/AbiNamespace.h (cmake/core-library.cmake): an installed
    # consumer compiles against the ABI namespace the library was built with.
    if(target STREQUAL "${PROJECT_NAME}_core")
        get_target_property(_abi_namespace_header ${target} TANH_ABI_NAMESPACE_HEADER)
        install(FILES ${_abi_namespace_header}
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/tanh/core
            COMPONENT dev
        )
    endif()
    foreach(_entry IN LISTS _tanh_umbrella_headers)
        string(REPLACE "=" ";" _entry "${_entry}")
        list(GET _entry 0 _entry_target)
        list(GET _entry 1 _entry_file)
        if(_entry_target STREQUAL target)
            install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/include/tanh/${_entry_file}
                DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/tanh
                COMPONENT dev
            )
        endif()
    endforeach()
endforeach()

# The Java half of the Android MIDI and UI backends and their R8 keep rules: an app that builds
# against an installed tanh-lib compiles them in from here (docs/sphinx/midi.md).
if((TARGET ${PROJECT_NAME}_midi OR TARGET tanh_platform) AND TANH_OPERATING_SYSTEM STREQUAL "Android")
    install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/android/
        DESTINATION ${CMAKE_INSTALL_DATADIR}/tanh/android
        COMPONENT dev
    )
endif()

# --- Targets -------------------------------------------------------------------

set(TARGETS_TO_EXPORT ${TANH_BUILT_COMPONENTS})
if(TARGET tanh_auv3)
    list(APPEND TARGETS_TO_EXPORT tanh_auv3)
endif()

# nlohmann_json is a PUBLIC dependency of State and Modulation; export it with
# the set so the installed targets resolve (its own config is also installed
# when JSON_Install is ON, which Config.cmake.in re-finds via find_dependency).
if((TARGET ${PROJECT_NAME}_state OR TARGET ${PROJECT_NAME}_modulation) AND TARGET nlohmann_json)
    list(APPEND TARGETS_TO_EXPORT nlohmann_json)
endif()

install(TARGETS ${TARGETS_TO_EXPORT}
    EXPORT "tanhTargets"
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT runtime
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT runtime NAMELINK_COMPONENT dev
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT dev
)

# Only a top-level build may pick the install prefix; as a sub-project the
# components install wherever the parent does.
if(PROJECT_IS_TOP_LEVEL AND DEFINED CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    message(STATUS "CMAKE_INSTALL_PREFIX will be set to ${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}-${PROJECT_VERSION}")
    set(CMAKE_INSTALL_PREFIX "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}-${PROJECT_VERSION}" CACHE PATH "Where the library will be installed to" FORCE)
endif()

# At install the rpath is cleared by default, so the installed shared
# libraries need it re-set to find their sibling components. $ORIGIN (Linux)
# and @loader_path (macOS) resolve to the directory of the loading library.
include(${CMAKE_CURRENT_LIST_DIR}/tanh/install-helpers.cmake)
tanh_set_install_rpath(${TANH_BUILT_COMPONENTS})

# ==============================================================================
# Generate cmake config files
# ==============================================================================

include(CMakePackageConfigHelpers)

# Public component names (the EXPORT_NAME of each built target) for the Config.
set(TANH_EXPORTED_COMPONENTS "")
if(TARGET tanh_auv3)
    list(APPEND TANH_EXPORTED_COMPONENTS AUv3)
endif()
foreach(target IN LISTS TANH_BUILT_COMPONENTS)
    get_target_property(_export_name ${target} EXPORT_NAME)
    list(APPEND TANH_EXPORTED_COMPONENTS ${_export_name})
endforeach()

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/Config.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/tanhConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/${PROJECT_NAME}
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/tanhConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY AnyNewerVersion
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/tanhConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/tanhConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/${PROJECT_NAME}
    COMPONENT dev
)

install(EXPORT "tanhTargets"
    FILE tanhTargets.cmake
    NAMESPACE ${PROJECT_NAME}::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/${PROJECT_NAME}
    COMPONENT dev
)
