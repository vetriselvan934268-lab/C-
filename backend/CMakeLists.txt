cmake_minimum_required(VERSION 3.16)
project(smart_electricity_system LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_path(HTTPLIB_INCLUDE_DIR httplib.h)
find_library(HTTPLIB_LIBRARY NAMES cpp-httplib httplib)

if(NOT HTTPLIB_INCLUDE_DIR OR NOT HTTPLIB_LIBRARY)
    message(FATAL_ERROR "cpp-httplib headers and library are required")
endif()

add_executable(electricity_server main.cpp)
target_include_directories(electricity_server PRIVATE ${HTTPLIB_INCLUDE_DIR})
target_link_libraries(electricity_server PRIVATE SQLite::SQLite3 Threads::Threads nlohmann_json::nlohmann_json ${HTTPLIB_LIBRARY})
