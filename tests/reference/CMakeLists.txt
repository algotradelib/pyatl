cmake_minimum_required(VERSION 3.18)
project(reference LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(algotradelib CONFIG REQUIRED)
add_executable(reference reference.cpp)
target_link_libraries(reference PRIVATE algotradelib::algotradelib)
