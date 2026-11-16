cmake_minimum_required(VERSION 3.25)

project(retrofit_gateway
        VERSION 0.1.0
        DESCRIPTION "Retrofit gateway: Modbus TCP to OPC UA"
        LANGUAGES C CXX)

# C++23 ohne Compiler-Erweiterungen (festgelegt am 9. November 2026)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Ohne Angabe wird mit Debug-Informationen gebaut
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# open62541 bringt eine CMake-Konfiguration mit (Paket libopen62541-1.4-dev)
find_package(open62541 1.4 REQUIRED)

# libmodbus wird über pkg-config gefunden (Paket libmodbus-dev)
find_package(PkgConfig REQUIRED)
pkg_check_modules(MODBUS REQUIRED IMPORTED_TARGET libmodbus>=3.1)

add_executable(gateway src/main.cpp)

target_compile_options(gateway PRIVATE -Wall -Wextra -Wpedantic)

target_link_libraries(gateway PRIVATE
        open62541::open62541
        PkgConfig::MODBUS)