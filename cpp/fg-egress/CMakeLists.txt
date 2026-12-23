cmake_minimum_required(VERSION 3.22)
project(fg-egress LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Network Test)

add_library(fg_egress_runtime STATIC
  src/egress_service.cpp
  src/egress_dispatch.cpp
  src/llm_response.cpp
  src/peer_identity.cpp
)
target_include_directories(fg_egress_runtime PUBLIC include PRIVATE src)
target_link_libraries(fg_egress_runtime PUBLIC Qt6::Core Qt6::Network)

add_executable(fg-egress src/main.cpp)
target_include_directories(fg-egress PRIVATE include src)
target_link_libraries(fg-egress PRIVATE fg_egress_runtime)

include(CTest)
add_executable(fg-egress-selftest tests/egress_selftest.cpp)
target_include_directories(fg-egress-selftest PRIVATE include src)
target_link_libraries(fg-egress-selftest PRIVATE fg_egress_runtime Qt6::Test)
add_test(NAME fg-egress-selftest COMMAND fg-egress-selftest)
