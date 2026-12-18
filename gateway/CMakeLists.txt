cmake_minimum_required(VERSION 3.25)

project(retrofit_gateway
        VERSION 0.1.0
        DESCRIPTION "Retrofit gateway: Modbus TCP to OPC UA"
        LANGUAGES C CXX)

# C++23 without compiler extensions (decided on 9 November 2026)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# If not specified, build with debug information
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# open62541 ships a CMake configuration (package libopen62541-1.4-dev)
find_package(open62541 1.4 REQUIRED)

# libmodbus and toml++ are found via pkg-config (packages libmodbus-dev, libtomlplusplus-dev)
find_package(PkgConfig REQUIRED)
pkg_check_modules(MODBUS REQUIRED IMPORTED_TARGET libmodbus>=3.1)
pkg_check_modules(TOMLPP REQUIRED IMPORTED_TARGET tomlplusplus>=3.4)

# Config file the gateway reads when started without an argument
set(GATEWAY_DEFAULT_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/config/gateway.toml")

# Core as a separate library so that the gateway and the tests share the same parts
add_library(gateway_core STATIC
        src/config.cpp
        src/decoder.cpp
        src/modbus_slave.cpp
        src/opcua_server.cpp)
target_include_directories(gateway_core PUBLIC src)
target_compile_options(gateway_core PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(gateway_core PUBLIC PkgConfig::MODBUS PkgConfig::TOMLPP open62541::open62541)

# Polling threads
find_package(Threads REQUIRED)
target_link_libraries(gateway_core PUBLIC Threads::Threads)

add_executable(gateway src/main.cpp)
target_compile_definitions(gateway PRIVATE GATEWAY_DEFAULT_CONFIG="${GATEWAY_DEFAULT_CONFIG}")

target_compile_options(gateway PRIVATE -Wall -Wextra -Wpedantic)

target_link_libraries(gateway PRIVATE
        gateway_core
        open62541::open62541
        PkgConfig::MODBUS)

# Tests: in CLion as a separate target decoder_test, or with ctest
enable_testing()
add_executable(decoder_test tests/decoder_test.cpp)
target_compile_options(decoder_test PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(decoder_test PRIVATE gateway_core)
add_test(NAME decoder_test COMMAND decoder_test)

add_executable(config_test tests/config_test.cpp)
target_compile_options(config_test PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(config_test PRIVATE GATEWAY_DEFAULT_CONFIG="${GATEWAY_DEFAULT_CONFIG}")
target_link_libraries(config_test PRIVATE gateway_core)
add_test(NAME config_test COMMAND config_test)
