cmake_minimum_required(VERSION 3.25) # 3.25 is the first CMake that knows CXX_STANDARD 26
project(Orderbook)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Latency numbers are meaningless in an unoptimised build, so default to Release.
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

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


# Terminal market view (simulator + live metrics). Run: ./OrderbookTUI  (or --snapshot 3)
# POSIX only (sockets, getrusage), so it is skipped on Windows.
if(NOT WIN32)
set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(ftxui
        URL https://github.com/ArthurSonzogni/FTXUI/archive/refs/tags/v5.0.0.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(ftxui)

add_executable(OrderbookTUI Tui/main.cpp Orderbook.cpp)
target_include_directories(OrderbookTUI PRIVATE ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/Tui)
target_link_libraries(OrderbookTUI PRIVATE ftxui::screen ftxui::dom ftxui::component)
endif()
