cmake_minimum_required(VERSION 3.20)
project(Orderbook)

set(CMAKE_CXX_STANDARD 20)

# Main executable
add_executable(Orderbook
        main.cpp
        Orderbook.cpp
)

target_include_directories(Orderbook PRIVATE ${CMAKE_SOURCE_DIR})

# Tests (gtest fetched on configure; run with: ctest, from the build dir)
include(FetchContent)
FetchContent_Declare(googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(googletest)

enable_testing()
add_executable(OrderbookTest OrderbookTest/test.cpp OrderbookTest/pch.cpp)
target_include_directories(OrderbookTest PRIVATE ${CMAKE_SOURCE_DIR}/OrderbookTest)
target_link_libraries(OrderbookTest PRIVATE gtest_main)
# Tests read TestFiles/ relative to the working directory.
add_test(NAME OrderbookTest COMMAND OrderbookTest
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OrderbookTest)
