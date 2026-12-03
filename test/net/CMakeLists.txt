set(PROJECT_NAME test_net)
project (${PROJECT_NAME} VERSION ${PROJECT_VERSION})

add_executable(${PROJECT_NAME})

# Sha256 is platform-independent and worth covering on every compiler — MSVC
# included, since it exercises the big-endian packing and the stream reads.
target_sources(${PROJECT_NAME} PRIVATE
	test_Sha256.cpp
)

# The UDP transport, over the loopback interface (not built under Emscripten).
if(NOT TANH_OPERATING_SYSTEM STREQUAL "Emscripten")
	target_sources(${PROJECT_NAME} PRIVATE test_Udp.cpp)
endif()

if(TANH_NET_HTTP)
	# The transfer tests drive TestHttpServer, which is POSIX sockets; Windows would
	# need a Winsock port of the fixture server. The WinHTTP backend itself is built
	# and shipped there — what is missing is a server to point it at, so these two
	# files are the only part of the suite Windows does not get.
	if(NOT WIN32)
		target_sources(${PROJECT_NAME} PRIVATE
			http/test_Client.cpp
			http/test_AssetStore.cpp
		)
	endif()
endif()

if(TANH_NET_OSC)
	target_sources(${PROJECT_NAME} PRIVATE
		osc/test_Message.cpp
		osc/test_Pattern.cpp
		osc/test_Router.cpp
	)
	# The bridge, where it is built: with State, and with the transport.
	if(TARGET tanh::State AND NOT TANH_OPERATING_SYSTEM STREQUAL "Emscripten")
		target_sources(${PROJECT_NAME} PRIVATE osc/test_StateOscBridge.cpp)
	endif()
endif()

# Inbox.h, shared by the UDP and the bridge tests.
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(${PROJECT_NAME}
	PRIVATE
		tanh::Net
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
# count what OSC parsing and building allocate. Not with ThreadSanitizer, LeakSanitizer or
# MemorySanitizer, whose runtimes define these operators themselves.
if(TANH_NET_OSC AND NOT (TANH_WITH_TSAN OR TANH_WITH_LSAN OR TANH_WITH_MSAN))
	add_executable(test_net_osc_allocation)

	target_sources(test_net_osc_allocation PRIVATE
		osc/test_MessageAllocation.cpp
	)

	target_link_libraries(test_net_osc_allocation
		PRIVATE
			tanh::Net
			gtest_main
			gtest
	)

	tanh_copy_runtime_dlls(test_net_osc_allocation)

	if(CMAKE_CROSSCOMPILING)
		gtest_add_tests(TARGET test_net_osc_allocation)
	else()
		gtest_discover_tests(test_net_osc_allocation)
	endif()
endif()
