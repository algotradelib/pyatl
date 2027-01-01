cmake_minimum_required(VERSION 3.18)
project(rehearsal LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# As in pyatl's own build: Python on Windows does not search PATH for a module's DLLs.
if(WIN32)
    set(OPENSSL_USE_STATIC_LIBS ON)
endif()
# First: without an installed library this stops here, and test_brokers.py skips on these words.
find_package(algotradelib CONFIG QUIET)
if(NOT algotradelib_FOUND)
    message(FATAL_ERROR "no installed algotradelib")
endif()
find_package(Python 3.12 REQUIRED COMPONENTS Interpreter Development.Module OPTIONAL_COMPONENTS Development.SABIModule)
find_package(nanobind CONFIG REQUIRED)
# As pyatl's own modules are built: nanobind shares _core's types only between modules of one ABI.
nanobind_add_module(rehearsal STABLE_ABI NB_STATIC rehearsal.cpp)
target_include_directories(rehearsal PRIVATE ../../include ../../src/bindings)
target_link_libraries(rehearsal PRIVATE algotradelib::algotradelib)
