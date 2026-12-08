set(PROJECT_NAME test_graph)
project (${PROJECT_NAME} VERSION ${PROJECT_VERSION})

add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
	test_Graph.cpp
)

target_link_libraries(${PROJECT_NAME}
	PRIVATE
		tanh::Graph
		gtest_main
		gtest
)

tanh_copy_runtime_dlls(${PROJECT_NAME})

tanh_register_gtests(${PROJECT_NAME})

add_executable(benchmark_graph benchmark_Graph.cpp)
target_link_libraries(benchmark_graph
	PRIVATE
		tanh::Graph
		benchmark::benchmark
)
tanh_copy_runtime_dlls(benchmark_graph)
