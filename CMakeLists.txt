cmake_minimum_required(VERSION 3.16)

project(whatsmyipaddress VERSION 0.1.0 LANGUAGES CXX)

# An unoptimized build also disables the C library's buffer checks (_FORTIFY_SOURCE).
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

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
    # Bounds checks in libstdc++'s containers and string views.
    target_compile_definitions(whatsmyip PRIVATE _GLIBCXX_ASSERTIONS)
endif()
