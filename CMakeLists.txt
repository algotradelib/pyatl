cmake_minimum_required(VERSION 3.18)
project(pyatl LANGUAGES CXX)

option(PYATL_FETCH_DEPS "Fetch algotradelib and its dependencies with FetchContent instead of finding an installed one (CI)" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# The extension is a shared library; anything compiled into it (a fetched Boost.JSON) must be position independent.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(Python 3.12 REQUIRED COMPONENTS Interpreter Development.Module ${SKBUILD_SABI_COMPONENT})
find_package(nanobind CONFIG REQUIRED)

# Python on Windows does not search PATH for a module's DLLs, so OpenSSL is compiled in.
if(WIN32)
    set(OPENSSL_USE_STATIC_LIBS ON)
endif()

if(PYATL_FETCH_DEPS)
    include(cmake/deps.cmake)
else()
    # An installed algotradelib: CMAKE_PREFIX_PATH or algotradelib_DIR points at it.
    find_package(algotradelib CONFIG REQUIRED)
endif()

# STABLE_ABI: one wheel for every Python from 3.12. LTO: what made the binding comparison fair in the lab
# (pybind11 turns it on by itself; nanobind does not).
nanobind_add_module(_core STABLE_ABI NB_STATIC LTO
    src/bindings/module.cpp
    src/bindings/types.cpp
    src/bindings/series.cpp
    src/bindings/backtest.cpp
)
# A module of its own: the live run has Boost.JSON compiled in, which a backtest does not need.
nanobind_add_module(_live STABLE_ABI NB_STATIC LTO src/bindings/live.cpp)
nanobind_add_module(_brokers STABLE_ABI NB_STATIC LTO src/bindings/brokers.cpp)
set(modules _core _live _brokers)
# The library's target brings OpenSSL, Boost.JSON and (with some toolchains) OpenMP onto the link line for its broker
# sessions; a backtest uses none of them. Linking only what is used leaves _core depending on system libraries alone,
# so a wheel needs nothing bundled for it. MSVC already records a DLL only when its symbols are used.
foreach(module ${modules})
    # The extension's own headers: compiled into it, never installed.
    target_include_directories(${module} PRIVATE include)
    target_link_libraries(${module} PRIVATE algotradelib::algotradelib)
    # The modules hold their own Boost.JSON (src.hpp), also where the installed one is a shared library.
    target_compile_definitions(${module} PRIVATE BOOST_JSON_STATIC_LINK=1)
    target_link_options(${module} PRIVATE
        $<$<PLATFORM_ID:Darwin>:LINKER:-dead_strip_dylibs>
        $<$<PLATFORM_ID:Linux>:LINKER:--as-needed>
    )
endforeach()
install(TARGETS ${modules} LIBRARY DESTINATION pyatl)

# Type stubs for _core, so editors know Bar and Context.
nanobind_add_stub(_core_stub
    MODULE _core
    OUTPUT _core.pyi
    PYTHON_PATH $<TARGET_FILE_DIR:_core>
    DEPENDS _core
)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/_core.pyi DESTINATION pyatl)
