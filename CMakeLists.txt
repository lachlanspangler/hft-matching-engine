cmake_minimum_required(VERSION 3.16)
project(hft_matching_engine CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Aggressive optimization for the benchmark build; -march=native lets the
# compiler use the host's full instruction set (this is a benchmark, not a
# redistributable binary).
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG -march=native")

add_compile_options(-Wall -Wextra)

# Header-only core: everything the engine needs lives in include/.
add_library(lob INTERFACE)
target_include_directories(lob INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

find_package(Threads REQUIRED)

add_executable(bench bench/bench_main.cpp)
target_link_libraries(bench PRIVATE lob Threads::Threads)
target_include_directories(bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bench)

add_executable(twap_demo bench/twap_demo.cpp)
target_link_libraries(twap_demo PRIVATE lob)
target_include_directories(twap_demo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/bench)

enable_testing()
add_executable(test_book tests/test_book.cpp)
target_link_libraries(test_book PRIVATE lob)
add_test(NAME test_book COMMAND test_book)

add_executable(test_ring tests/test_ring.cpp)
target_link_libraries(test_ring PRIVATE lob Threads::Threads)
add_test(NAME test_ring COMMAND test_ring)
