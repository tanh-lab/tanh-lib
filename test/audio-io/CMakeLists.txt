set(PROJECT_NAME test_audio_io)
project (${PROJECT_NAME} VERSION ${PROJECT_VERSION})

add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
	test_AlsaPlaybackLead.cpp
	test_AlsaXrunLog.cpp
	test_AudioIO.cpp
	test_Recorder.cpp
	test_XrunMonitor.cpp
)

# The xrun counts, the ALSA log hook and the playback lead are headers private to tanh::AudioIO
# (src/audio-io).
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src/audio-io)

# test_AlsaXrunLog.cpp drives a ma_log of its own. A static tanh_audio_io brings miniaudio's
# functions along; a shared one hides them, so the test compiles miniaudio's core itself.
get_target_property(_audio_io_type tanh::AudioIO TYPE)
if(_audio_io_type STREQUAL "SHARED_LIBRARY")
	target_sources(${PROJECT_NAME} PRIVATE miniaudio_core.cpp)
endif()

target_link_libraries(${PROJECT_NAME}
	PRIVATE
		tanh::AudioIO
		tanh::Core
		gtest_main
		gtest
)

# The recorder with the schedule that puts its takes on bar lines: needs the transport.
if(TARGET tanh::DSP)
	target_sources(${PROJECT_NAME} PRIVATE test_RecordedTake.cpp)
	target_link_libraries(${PROJECT_NAME} PRIVATE tanh::DSP)
endif()

tanh_copy_runtime_dlls(${PROJECT_NAME})

if(CMAKE_CROSSCOMPILING)
	gtest_add_tests(TARGET ${PROJECT_NAME})
else()
	gtest_discover_tests(${PROJECT_NAME})
endif()
