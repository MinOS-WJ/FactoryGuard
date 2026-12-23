cmake_minimum_required(VERSION 3.22)
project(fg-agent LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Network Test)

add_library(fg_agent_runtime STATIC
  src/agent_service.cpp
  src/agent_incident_assist.cpp
  src/agent_provider.cpp
  src/agent_event_service.cpp
  src/agent_run_service.cpp
  src/agent_snapshot.cpp
  src/agent_report.cpp
  src/agent_dialogue.cpp
  src/ipc_client.cpp
  src/peer_identity.cpp
)
target_include_directories(fg_agent_runtime PUBLIC include PRIVATE src)
target_link_libraries(fg_agent_runtime PUBLIC Qt6::Core Qt6::Network)

add_executable(fg-agent src/main.cpp)
target_include_directories(fg-agent PRIVATE include src)
target_link_libraries(fg-agent PRIVATE fg_agent_runtime)

include(CTest)
add_executable(fg-agent-selftest tests/agent_selftest.cpp)
target_include_directories(fg-agent-selftest PRIVATE include src)
target_link_libraries(fg-agent-selftest PRIVATE fg_agent_runtime Qt6::Test)
add_test(NAME fg-agent-selftest COMMAND fg-agent-selftest)

add_executable(fg-agent-dialogue-selftest tests/agent_dialogue_selftest.cpp)
target_include_directories(fg-agent-dialogue-selftest PRIVATE include src)
target_link_libraries(fg-agent-dialogue-selftest PRIVATE fg_agent_runtime Qt6::Test)
add_test(NAME fg-agent-dialogue-selftest COMMAND fg-agent-dialogue-selftest)
