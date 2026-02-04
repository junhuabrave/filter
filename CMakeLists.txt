cmake_minimum_required(VERSION 3.16)
project(market_data_handler VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Compiler flags
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra -Wpedantic")
set(CMAKE_CXX_FLAGS_DEBUG "-g -O0 -fsanitize=address,undefined")
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -flto -DNDEBUG")

# Include directories
include_directories(${CMAKE_SOURCE_DIR}/include)

# Core library
add_library(mdh_core INTERFACE)
target_include_directories(mdh_core INTERFACE ${CMAKE_SOURCE_DIR}/include)

# Exchange plugins (compiled as object library for static linking)
add_library(mdh_exchanges STATIC
    src/exchange/nyse_plugin.cpp
    # Add more exchange plugins here:
    # src/exchange/nasdaq_plugin.cpp
    # src/exchange/cme_plugin.cpp
)
target_link_libraries(mdh_exchanges PUBLIC mdh_core)

# Main executable
add_executable(mdh
    src/main.cpp
)
target_link_libraries(mdh PRIVATE
    mdh_exchanges
    pthread
)

# Optional: DPDK support
option(WITH_DPDK "Build with DPDK support" OFF)
if(WITH_DPDK)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(DPDK REQUIRED libdpdk)
    
    target_compile_definitions(mdh PRIVATE WITH_DPDK)
    target_include_directories(mdh PRIVATE ${DPDK_INCLUDE_DIRS})
    target_link_libraries(mdh PRIVATE ${DPDK_LIBRARIES})
endif()

# Tests
option(BUILD_TESTS "Build tests" ON)
if(BUILD_TESTS)
    enable_testing()
    
    # Download and configure Google Test
    include(FetchContent)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG release-1.12.1
    )
    FetchContent_MakeAvailable(googletest)
    
    # Test executable
    add_executable(mdh_tests
        tests/test_spsc_queue.cpp
        tests/test_ring_buffer.cpp
        tests/test_normalized_message.cpp
    )
    target_link_libraries(mdh_tests PRIVATE
        mdh_core
        mdh_exchanges
        GTest::gtest_main
        pthread
    )
    
    include(GoogleTest)
    gtest_discover_tests(mdh_tests)
endif()

# Benchmark
option(BUILD_BENCHMARKS "Build benchmarks" OFF)
if(BUILD_BENCHMARKS)
    add_executable(mdh_bench
        tests/benchmark.cpp
    )
    target_link_libraries(mdh_bench PRIVATE
        mdh_core
        mdh_exchanges
        pthread
    )
endif()

# Install
install(TARGETS mdh DESTINATION bin)
install(DIRECTORY include/ DESTINATION include)
