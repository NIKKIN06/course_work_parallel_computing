cmake_minimum_required(VERSION 3.16)

project(course_work_parallel_computing)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
add_library(search_core STATIC src/ThreadPool.cpp src/InvertedIndex.cpp src/SearchEngine.cpp)
target_include_directories(search_core PUBLIC src)
target_link_libraries(search_core PUBLIC Threads::Threads)
if(MSVC)
    target_compile_options(search_core PUBLIC /utf-8 /W4 /EHsc)
else()
    target_compile_options(search_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(core_tests tests/core_tests.cpp)
    target_link_libraries(core_tests PRIVATE search_core)
    add_test(NAME core_tests COMMAND core_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    set_tests_properties(core_tests PROPERTIES TIMEOUT 30)

    add_executable(unit_tests tests/unit_tests.cpp)
    target_link_libraries(unit_tests PRIVATE search_core)
    add_test(NAME unit_tests COMMAND unit_tests)
    set_tests_properties(unit_tests PROPERTIES TIMEOUT 120)
endif()

option(BUILD_NETWORK_APPS "Build HTTP server and CLI (requires dependencies)" ON)
if(NOT BUILD_NETWORK_APPS)
    return()
endif()

include(FetchContent)
option(BUILD_SHARED_LIBS "Build third-party libraries as shared libraries" OFF)

FetchContent_Declare(
    asio
    GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
    GIT_TAG asio-1-30-2
)

FetchContent_MakeAvailable(asio)

set(ASIO_INCLUDE_DIR "${asio_SOURCE_DIR}/asio/include" CACHE PATH "Path to ASIO" FORCE)

FetchContent_Declare(
    json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
)

FetchContent_MakeAvailable(json)

set(CPR_BUILD_TESTS OFF CACHE BOOL "Disable cpr tests" FORCE)
set(CPR_ENABLE_SSL OFF CACHE BOOL "Disable SSL" FORCE)

FetchContent_Declare(
    cpr
    GIT_REPOSITORY https://github.com/libcpr/cpr.git
    GIT_TAG 1.10.5
)

FetchContent_MakeAvailable(cpr)

set(CROW_BUILD_EXAMPLES OFF CACHE BOOL "Disable examples" FORCE)
set(CROW_BUILD_TESTS OFF CACHE BOOL "Disable tests" FORCE)

FetchContent_Declare(
    crow
    GIT_REPOSITORY https://github.com/CrowCpp/Crow.git
    GIT_TAG dd972521f312194584ea36d56c883be176a9154e
)
FetchContent_MakeAvailable(crow)

add_executable(search_server src/main.cpp src/OllamaClient.cpp)

target_link_libraries(search_server PRIVATE 
    search_core
    Crow::Crow 
    nlohmann_json::nlohmann_json 
    cpr::cpr
)

add_executable(search src/search.cpp)
target_link_libraries(search PRIVATE nlohmann_json::nlohmann_json cpr::cpr)
if(MSVC)
    target_compile_options(search PRIVATE /utf-8 /EHsc)
endif()

if(BUILD_TESTING)
    add_executable(ollama_client_tests tests/ollama_client_tests.cpp src/OllamaClient.cpp)
    target_link_libraries(ollama_client_tests PRIVATE
        search_core
        nlohmann_json::nlohmann_json
        cpr::cpr
    )
    add_test(NAME ollama_client_tests COMMAND ollama_client_tests)
    set_tests_properties(ollama_client_tests PROPERTIES TIMEOUT 120)
endif()
