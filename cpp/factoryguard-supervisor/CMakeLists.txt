cmake_minimum_required(VERSION 3.22)
project(factoryguard-supervisor LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Network Test)

add_library(factoryguard_supervisor_runtime STATIC
  src/supervisor_service.cpp
  src/peer_identity.cpp
)
target_include_directories(factoryguard_supervisor_runtime PUBLIC include PRIVATE src)
target_link_libraries(factoryguard_supervisor_runtime PUBLIC Qt6::Core Qt6::Network)

add_executable(factoryguard-supervisor src/main.cpp)
target_include_directories(factoryguard-supervisor PRIVATE include src)
target_link_libraries(factoryguard-supervisor PRIVATE factoryguard_supervisor_runtime)

include(CTest)
add_executable(factoryguard-supervisor-selftest tests/supervisor_selftest.cpp)
target_include_directories(factoryguard-supervisor-selftest PRIVATE include src)
target_link_libraries(factoryguard-supervisor-selftest PRIVATE factoryguard_supervisor_runtime Qt6::Test)
add_executable(factoryguard-supervisor-test-module tests/module_fixture.cpp)
target_link_libraries(factoryguard-supervisor-test-module PRIVATE Qt6::Core Qt6::Network)
add_dependencies(factoryguard-supervisor-selftest factoryguard-supervisor-test-module)
add_dependencies(factoryguard-supervisor-selftest factoryguard-supervisor)
add_test(NAME factoryguard-supervisor-selftest COMMAND factoryguard-supervisor-selftest)
