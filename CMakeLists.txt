cmake_minimum_required(VERSION 3.16)

project(whatsmyipaddress VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LISTEN_PORT "8080" CACHE STRING "TCP port compiled into the server binary")

if(NOT LISTEN_PORT MATCHES "^[0-9]+$")
    message(FATAL_ERROR "LISTEN_PORT must be a numeric value")
endif()

if(LISTEN_PORT LESS 1 OR LISTEN_PORT GREATER 65535)
    message(FATAL_ERROR "LISTEN_PORT must be between 1 and 65535")
endif()

add_executable(whatsmyip
    src/main.cpp
)

target_compile_definitions(whatsmyip PRIVATE LISTEN_PORT=${LISTEN_PORT})

if(MSVC)
    target_compile_options(whatsmyip PRIVATE /W4 /permissive-)
else()
    target_compile_options(whatsmyip PRIVATE -Wall -Wextra -Wpedantic)
endif()
