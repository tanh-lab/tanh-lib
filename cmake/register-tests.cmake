# ==============================================================================
# tanh_register_gtests(<target> [PROPERTIES <ctest properties>...])
#
# Registers a GoogleTest executable with CTest:
#
# - by default one CTest test per GoogleTest test (gtest_discover_tests, or gtest_add_tests
#   when cross-compiling, where the executable cannot run at build time): every test is its
#   own process, selectable by name, and `ctest -j` spreads them over the cores;
# - with TANH_TESTS_PER_BINARY=ON one CTest test per executable, named after the target and
#   given TANH_TESTS_GTEST_FILTER as --gtest_filter. For where starting a process is the
#   expensive part: the x86_64 suite under Rosetta took 3.2 minutes as 2,000 processes
#   and 0.9 natively. A filter of a ctest preset by test name does not reach inside the
#   executable then; say it with TANH_TESTS_GTEST_FILTER.
#
# PROPERTIES are CTest test properties (LABELS, RESOURCE_LOCK, TIMEOUT, ...) and apply in
# either mode.
# ==============================================================================
option(TANH_TESTS_PER_BINARY "Register one CTest test per test executable instead of one per GoogleTest test" OFF)
set(TANH_TESTS_GTEST_FILTER "" CACHE STRING "--gtest_filter for the test executables (with TANH_TESTS_PER_BINARY)")

function(tanh_register_gtests target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "PROPERTIES")
    if(TANH_TESTS_PER_BINARY)
        set(_args --gtest_brief=1)
        if(TANH_TESTS_GTEST_FILTER)
            list(APPEND _args "--gtest_filter=${TANH_TESTS_GTEST_FILTER}")
        endif()
        add_test(NAME ${target} COMMAND ${target} ${_args})
        if(arg_PROPERTIES)
            set_tests_properties(${target} PROPERTIES ${arg_PROPERTIES})
        endif()
    elseif(CMAKE_CROSSCOMPILING)
        gtest_add_tests(TARGET ${target})
    elseif(arg_PROPERTIES)
        gtest_discover_tests(${target} PROPERTIES ${arg_PROPERTIES})
    else()
        gtest_discover_tests(${target})
    endif()
endfunction()
