cmake_minimum_required(VERSION 3.22)
project(fg-core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Network HttpServer WebSockets Test)

add_library(fg_core_runtime STATIC
  src/agent_dialogue.cpp
  src/agent_report.cpp
  src/agent_snapshot.cpp
  src/core_server.cpp
  src/http_headers_compat.cpp
  src/ipc_client.cpp
  src/lifecycle_server.cpp
  src/notification_email.cpp
  src/outbox_worker.cpp
  src/peer_identity.cpp
)
target_include_directories(fg_core_runtime PUBLIC include PRIVATE src)
target_link_libraries(fg_core_runtime PUBLIC Qt6::Core Qt6::Network Qt6::HttpServer Qt6::WebSockets)

add_executable(fg-core src/main.cpp)
target_include_directories(fg-core PRIVATE include src)
target_link_libraries(fg-core PRIVATE fg_core_runtime)

include(CTest)
add_executable(fg-core-selftest tests/core_selftest.cpp)
target_include_directories(fg-core-selftest PRIVATE include src)
target_link_libraries(fg-core-selftest PRIVATE fg_core_runtime Qt6::Test)
add_test(NAME fg-core-selftest COMMAND fg-core-selftest)

add_executable(fg-core-ipc-client-selftest tests/ipc_client_selftest.cpp)
target_include_directories(fg-core-ipc-client-selftest PRIVATE include src)
target_link_libraries(fg-core-ipc-client-selftest PRIVATE fg_core_runtime Qt6::Test)
add_test(NAME fg-core-ipc-client-selftest COMMAND fg-core-ipc-client-selftest)

add_executable(fg-core-lifecycle-selftest tests/lifecycle_selftest.cpp)
target_include_directories(fg-core-lifecycle-selftest PRIVATE include src)
target_link_libraries(fg-core-lifecycle-selftest PRIVATE fg_core_runtime Qt6::Test)
add_test(NAME fg-core-lifecycle-selftest COMMAND fg-core-lifecycle-selftest)

add_executable(fg-core-agent-selftest tests/agent_selftest.cpp)
target_include_directories(fg-core-agent-selftest PRIVATE include src)
target_link_libraries(fg-core-agent-selftest PRIVATE fg_core_runtime Qt6::Test)
add_test(NAME fg-core-agent-selftest COMMAND fg-core-agent-selftest)

add_executable(fg-core-agent-dialogue-selftest tests/agent_dialogue_selftest.cpp)
target_include_directories(fg-core-agent-dialogue-selftest PRIVATE include src)
target_link_libraries(fg-core-agent-dialogue-selftest PRIVATE fg_core_runtime Qt6::Test)
add_test(NAME fg-core-agent-dialogue-selftest COMMAND fg-core-agent-dialogue-selftest)

add_executable(fg-core-notification-selftest tests/notification_email_selftest.cpp)
target_include_directories(fg-core-notification-selftest PRIVATE include src)
target_link_libraries(fg-core-notification-selftest PRIVATE fg_core_runtime Qt6::Test)
add_test(NAME fg-core-notification-selftest COMMAND fg-core-notification-selftest)
