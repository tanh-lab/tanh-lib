add_library(gain_impl STATIC Gain.cpp)
set(formats CLAP)
if(TARGET tanh::AUv3)
    list(APPEND formats AUV3)
endif()
if(TANH_WITH_EXAMPLES AND NOT IOS)
    set(standalone STANDALONE_CONFIGURATIONS standalone TanhGain org.tanhlab.gain)
endif()
tanh_add_plugin(TARGET_NAME tanh_gain IMPL_TARGET gain_impl OUTPUT_NAME TanhGain
    BUNDLE_IDENTIFIER org.tanhlab.gain BUNDLE_VERSION 1.0.0 COPY_AFTER_BUILD FALSE
    AUV2_MANUFACTURER_NAME TanhLab AUV2_MANUFACTURER_CODE Tanh
    AUV2_SUBTYPE_CODE Tgn1 AUV2_INSTRUMENT_TYPE aufx
    ${standalone} PLUGIN_FORMATS ${formats})
if(NOT IOS)
    add_executable(tanh_plugin_smoke Smoke.cpp)
    target_link_libraries(tanh_plugin_smoke PRIVATE clap ${CMAKE_DL_LIBS})
    add_executable(tanh_plugin_transport_test TransportTest.cpp)
    target_link_libraries(tanh_plugin_transport_test PRIVATE tanh::CLAP clap)
    if(TANH_WITH_TESTS)
        add_test(NAME Plugin.Transport COMMAND tanh_plugin_transport_test)
        add_test(NAME Plugin.Gain COMMAND tanh_plugin_smoke $<TARGET_FILE:tanh_gain_clap>)
    endif()
    add_executable(tanh_plugin_lifecycle_test LifecycleTest.cpp)
    target_link_libraries(tanh_plugin_lifecycle_test PRIVATE tanh::CLAP clap)
    if(TANH_WITH_TESTS)
        add_test(NAME Plugin.Lifecycle COMMAND tanh_plugin_lifecycle_test)
    endif()

    if(TARGET tanh::AUv3)
        get_target_property(root tanh_auv3 TANH_WRAPPER_ROOT)
        set(adapter "${root}/src/detail/auv3")
        add_executable(tanh_auv3_render_test RenderTest.mm "${adapter}/process.mm")
        target_include_directories(tanh_auv3_render_test SYSTEM PRIVATE "${adapter}")
        target_compile_options(tanh_auv3_render_test PRIVATE -fobjc-arc)
        target_link_libraries(tanh_auv3_render_test PRIVATE clap "-framework AudioToolbox"
            "-framework AVFoundation" "-framework Foundation" "-framework CoreMIDI")
        # Use the same static entry as iOS, without installing an extension or
        # relying on the machine's Audio Component registry.
        add_executable(tanh_auv3_unit_test AudioUnitTest.mm ../../src/clap/Entry.cpp
            "${root}/src/detail/os/macos.mm" "${adapter}/auv3_audiounit.mm"
            "${adapter}/auv3_parameters.mm" "${adapter}/auv3_channellayout.mm" "${adapter}/process.mm")
        target_compile_definitions(tanh_auv3_unit_test PRIVATE STATICALLY_LINKED_CLAP_ENTRY=1)
        target_compile_options(tanh_auv3_unit_test PRIVATE -fno-char8_t -fobjc-arc)
        target_include_directories(tanh_auv3_unit_test SYSTEM PRIVATE "${adapter}")
        target_link_libraries(tanh_auv3_unit_test PRIVATE tanh::CLAP tanh_gain_auv3-clap-wrapper-auv3-lib
            "-framework AppKit" "-framework AudioToolbox" "-framework AVFoundation"
            "-framework CoreAudioKit" "-framework CoreMIDI" "-framework CoreAudio")
        if(TANH_WITH_TESTS)
            add_test(NAME Plugin.AUv3Unit COMMAND tanh_auv3_unit_test)
            add_test(NAME Plugin.AUv3Render COMMAND tanh_auv3_render_test)
        endif()
    endif()
endif()
