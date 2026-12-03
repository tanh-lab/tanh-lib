set(PROJECT_NAME test_peripherals)
project (${PROJECT_NAME} VERSION ${PROJECT_VERSION})

add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
	test_AngleTracker.cpp
	test_As5600.cpp
	test_Hardware.cpp
	test_ToggleSwitch.cpp
)

# The descriptor ownership of GpioInput and I2cDevice, on /dev/null descriptors (POSIX).
if(NOT TANH_OPERATING_SYSTEM STREQUAL "Windows")
	target_sources(${PROJECT_NAME} PRIVATE test_FileDescriptor.cpp)
endif()

# The hardware paths on real devices; every test skips unless environment variables name a
# device (docs/sphinx/peripherals.md, "Testing on the hardware"). The two line configurations
# GpioInput requests are a header private to tanh::Peripherals (src/peripherals), pure, and
# need <linux/gpio.h> only.
if(TANH_OPERATING_SYSTEM STREQUAL "Linux")
	target_sources(${PROJECT_NAME} PRIVATE test_Devices.cpp test_GpioLineConfig.cpp)
	target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src/peripherals)
endif()

target_link_libraries(${PROJECT_NAME}
	PRIVATE
		tanh::Peripherals
		gtest_main
		gtest
)

tanh_copy_runtime_dlls(${PROJECT_NAME})

if(CMAKE_CROSSCOMPILING)
	gtest_add_tests(TARGET ${PROJECT_NAME})
else()
	gtest_discover_tests(${PROJECT_NAME})
endif()
