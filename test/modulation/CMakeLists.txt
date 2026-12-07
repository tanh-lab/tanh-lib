set(PROJECT_NAME test_modulation)
project(${PROJECT_NAME} VERSION ${PROJECT_VERSION})

add_executable(${PROJECT_NAME})

# Tests that need no thl::State (Modulation can be built without it).
target_sources(${PROJECT_NAME} PRIVATE
	test_LFOSource.cpp
	test_BaseProcessor.cpp
	test_InputEventQueue.cpp
	test_ParameterBackend.cpp
	test_ResolvedTarget.cpp
	test_RoutingEnabled.cpp
	test_HostShare.cpp
	test_MotionLane.cpp
	test_MotionRecorder.cpp
	test_MotionRecorderClock.cpp
	test_MotionRecorderThreads.cpp
	test_MotionRecorderTakes.cpp
	test_MotionRecorderOverwrite.cpp
	test_MotionRecorderHistory.cpp
	test_MotionTakeRecorder.cpp
	test_MotionLaneStore.cpp
	test_MotionLanePlayer.cpp
	test_MotionCompositor.cpp
	test_MotionRecorderFreeTakes.cpp
	test_MotionRecorderSmoothing.cpp
	test_MotionLaneProcessing.cpp
	test_MotionClock.cpp
)

# The motion helpers private to tanh::Modulation (src/modulation) are header-only;
# the tests include them directly.
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src/modulation)

target_link_libraries(${PROJECT_NAME}
	PRIVATE
		tanh::Modulation
		tanh::Core
		gtest_main
		gtest
)

# MIDI as modulation sources: part of Modulation when the Midi component is built.
if(TARGET tanh::Midi)
	target_sources(${PROJECT_NAME} PRIVATE test_MidiSources.cpp)
	target_link_libraries(${PROJECT_NAME} PRIVATE tanh::Midi)
endif()

if(TARGET tanh::State)
	target_sources(${PROJECT_NAME} PRIVATE
		test_ModulationMatrixCore.cpp
		test_CyclicModulation.cpp
		test_SmartHandle.cpp
		test_StateParameterBackend.cpp
		test_Integration.cpp
		test_PolyphonicModulation.cpp
		test_ConcurrentRebuild.cpp
		test_ModulationScope.cpp
		test_DspFixture_Wavefolder.cpp
		test_DspFixture_Limiter.cpp
		test_DspFixture_Reverb.cpp
	)
	target_link_libraries(${PROJECT_NAME} PRIVATE tanh::DSP tanh::State)
	# The DSP fixtures also run their processors inside graphs (DspFixture.h).
	if(TARGET tanh::Graph)
		target_link_libraries(${PROJECT_NAME} PRIVATE tanh::Graph)
	endif()
endif()

include(GoogleTest)
tanh_copy_runtime_dlls(${PROJECT_NAME})

if(CMAKE_CROSSCOMPILING)
	gtest_add_tests(TARGET ${PROJECT_NAME})
else()
	gtest_discover_tests(${PROJECT_NAME})
endif()

# Benchmark target
if(TARGET tanh::State)
	add_executable(benchmark_modulation
		benchmark_ModulationMatrix.cpp
	)

	target_link_libraries(benchmark_modulation
		PRIVATE
			tanh::Modulation
			tanh::DSP
			tanh::State
			tanh::Core
			benchmark::benchmark
			gtest
	)
endif()
