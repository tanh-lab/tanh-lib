set(PROJECT_NAME test_dsp)
project (${PROJECT_NAME} VERSION ${PROJECT_VERSION})

add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
	test_AdaptivePeakPicker.cpp
	test_Limiter.cpp
	test_Resampler.cpp
	test_LinearSmootherBank.cpp
	test_MorphFilter.cpp
	test_EqDesign.cpp
	test_ParametricEq.cpp
	test_StereoFDN.cpp
	test_ConstellationReverb.cpp
	test_DelayProcessor.cpp
	test_InternalTransportClock.cpp
	test_TransportInfo.cpp
	test_TransportClock.cpp
	test_ContinuityTracker.cpp
	test_InternalTransportClockInfo.cpp
	test_HostTransportClock.cpp
	test_RecordSchedule.cpp
	test_LinkTransportClock.cpp
	test_HostTimeFilter.cpp
	test_LinkAudioReceiver.cpp
	test_MetronomePlayer.cpp
	test_SamplePlayer.cpp
	test_VarispeedHead.cpp
	test_VarispeedWriter.cpp
	test_Slicing.cpp
	test_PitchBank.cpp
	test_GrainEngine.cpp
	test_GrainProcessor.cpp
	test_MorphWindow.cpp
	test_IntellijelWavefolder.cpp
	test_Butterworth.cpp
	test_LinkwitzRiley.cpp
	test_BandSplitter.cpp
	test_MultibandLimiter.cpp
	test_Mixer.cpp
	test_StereoWidener.cpp
	test_Probes.cpp
	test_RealFft.cpp
	test_StftAnalyser.cpp
	test_SpectrumAnalyser.cpp
	test_GainComputer.cpp
	test_LevelDetector.cpp
	test_GainSmoother.cpp
	test_DspHelpers.cpp
	test_Compressor.cpp
	test_LookaheadLimiter.cpp
	test_Crossfade.cpp
	test_Oversampler.cpp
	test_Saturator.cpp
)

if(TARGET tanh_resonator)
	target_sources(${PROJECT_NAME} PRIVATE
		test_RingsResonatorCore.cpp
		test_RingsDspFunctions.cpp
		test_RingsResonatorSynthProcessor.cpp
	)

	# Generator tool for producing reference fixture data (host-only, not for iOS)
	if(NOT (TANH_OPERATING_SYSTEM STREQUAL "iOS" OR TANH_OPERATING_SYSTEM STREQUAL "Android"))
		add_executable(generate_rings_reference generate_rings_reference.cpp)
		target_link_libraries(generate_rings_reference
			PRIVATE
				tanh::Resonator
				tanh::DSP
				tanh::Core
		)
		target_compile_definitions(generate_rings_reference
			PRIVATE
				FIXTURE_OUTPUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
		)
	endif()

	# Embed reference fixtures (only if they exist)
	include(${CMAKE_SOURCE_DIR}/cmake/tanh/binary-data.cmake)
	set(_fixtures_dir "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
	if(EXISTS "${_fixtures_dir}/modal.bin")
		tanh_add_binary_data(rings_test_fixtures
			NAMESPACE RingsTestFixtures
			HEADER_NAME RingsTestFixtures.h
			SOURCES
				${_fixtures_dir}/modal.bin
				${_fixtures_dir}/sympathetic_string.bin
				${_fixtures_dir}/modulated_string.bin
				${_fixtures_dir}/fm_voice.bin
				${_fixtures_dir}/sympathetic_string_quantized.bin
				${_fixtures_dir}/string_and_reverb.bin
				${_fixtures_dir}/wrapper_modal.bin
				${_fixtures_dir}/wrapper_sympathetic_string.bin
				${_fixtures_dir}/wrapper_modulated_string.bin
				${_fixtures_dir}/wrapper_fm_voice.bin
				${_fixtures_dir}/wrapper_sympathetic_string_quantized.bin
				${_fixtures_dir}/wrapper_string_and_reverb.bin
		)
		target_link_libraries(${PROJECT_NAME} PRIVATE rings_test_fixtures)
		target_compile_definitions(${PROJECT_NAME} PRIVATE RINGS_HAS_REFERENCE_FIXTURES)
	endif()
endif()

target_link_libraries(${PROJECT_NAME}
	PRIVATE
			tanh::DSP
			tanh::Core
			gtest_main
			gtest
	)

# Benchmark target
add_executable(benchmark_dsp
	benchmark_Granular.cpp
	benchmark_Saturator.cpp
)
target_link_libraries(benchmark_dsp
	PRIVATE
		tanh::DSP
		tanh::Core
		benchmark::benchmark
)
tanh_copy_runtime_dlls(benchmark_dsp)

if(TARGET tanh_resonator)
	target_link_libraries(${PROJECT_NAME}
		PRIVATE
			tanh::Resonator
	)
endif()

tanh_copy_runtime_dlls(${PROJECT_NAME})

if(CMAKE_CROSSCOMPILING)
	gtest_add_tests(TARGET ${PROJECT_NAME})
else()
	gtest_discover_tests(${PROJECT_NAME})
endif()

# An executable of its own, as test_core_allocation: it replaces the global operator new to
# count what the saturator and its oversampler allocate once prepared. Not with ThreadSanitizer,
# LeakSanitizer or MemorySanitizer, whose runtimes define these operators themselves.
if(NOT (TANH_WITH_TSAN OR TANH_WITH_LSAN OR TANH_WITH_MSAN))
	add_executable(test_dsp_allocation)

	target_sources(test_dsp_allocation PRIVATE
		test_DspAllocation.cpp
	)

	target_link_libraries(test_dsp_allocation
		PRIVATE
			tanh::DSP
			gtest_main
			gtest
	)

	tanh_copy_runtime_dlls(test_dsp_allocation)

	if(CMAKE_CROSSCOMPILING)
		gtest_add_tests(TARGET test_dsp_allocation)
	else()
		gtest_discover_tests(test_dsp_allocation)
	endif()
endif()
