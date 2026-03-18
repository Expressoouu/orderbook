cmake_minimum_required(VERSION 3.20)
project(Orderbook)

set(CMAKE_CXX_STANDARD 20)

# Main executable
add_executable(Orderbook
        main.cpp
        Orderbook.cpp
)

target_include_directories(Orderbook PRIVATE ${CMAKE_SOURCE_DIR})