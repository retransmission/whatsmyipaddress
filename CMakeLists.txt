cmake_minimum_required(VERSION 3.16)

project(whatsmyipaddress VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CXXOPTS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CXXOPTS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CXXOPTS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)

add_subdirectory(external/cxxopts)

add_executable(whatsmyip
    src/main.cpp
)

target_link_libraries(whatsmyip PRIVATE cxxopts::cxxopts)

if(MSVC)
    target_compile_options(whatsmyip PRIVATE /W4 /permissive-)
else()
    target_compile_options(whatsmyip PRIVATE -Wall -Wextra -Wpedantic)
endif()
