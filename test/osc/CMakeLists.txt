set(PROJECT_NAME test_osc)
project (${PROJECT_NAME} VERSION ${PROJECT_VERSION})

add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
	test_Message.cpp
	test_Pattern.cpp
	test_Dispatcher.cpp
)

# The transport and the State bridge, where they are built (not under Emscripten).
if(NOT TANH_OPERATING_SYSTEM STREQUAL "Emscripten")
	target_sources(${PROJECT_NAME} PRIVATE test_Udp.cpp)
	if(TARGET tanh::State)
		target_sources(${PROJECT_NAME} PRIVATE test_StateOscBridge.cpp)
	endif()
endif()

target_link_libraries(${PROJECT_NAME}
	PRIVATE
		tanh::Osc
		gtest_main
		gtest
)

tanh_copy_runtime_dlls(${PROJECT_NAME})

if(CMAKE_CROSSCOMPILING)
	gtest_add_tests(TARGET ${PROJECT_NAME})
else()
	gtest_discover_tests(${PROJECT_NAME})
endif()

# An executable of its own, as test_core_allocation: it replaces the global operator new to
# count what parsing and building allocate. Not with ThreadSanitizer, LeakSanitizer or
# MemorySanitizer, whose runtimes define these operators themselves.
if(NOT (TANH_WITH_TSAN OR TANH_WITH_LSAN OR TANH_WITH_MSAN))
	add_executable(test_osc_allocation)

	target_sources(test_osc_allocation PRIVATE
		test_MessageAllocation.cpp
	)

	target_link_libraries(test_osc_allocation
		PRIVATE
			tanh::Osc
			gtest_main
			gtest
	)

	tanh_copy_runtime_dlls(test_osc_allocation)

	if(CMAKE_CROSSCOMPILING)
		gtest_add_tests(TARGET test_osc_allocation)
	else()
		gtest_discover_tests(test_osc_allocation)
	endif()
endif()
