cmake_minimum_required(VERSION 3.30)
project(fg-data LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Qt6 REQUIRED COMPONENTS Core)
add_library(sqlite3 STATIC third_party/sqlite/sqlite3.c)
target_include_directories(sqlite3 PUBLIC third_party/sqlite)
target_compile_definitions(sqlite3 PRIVATE SQLITE_THREADSAFE=1 SQLITE_DEFAULT_FOREIGN_KEYS=1 SQLITE_ENABLE_FTS5=1 SQLITE_ENABLE_JSON1=1)
add_executable(fg-data
  src/main.cpp src/crypto.cpp src/store.cpp src/store_dispatch.cpp src/commands_auth.cpp src/commands_business.cpp src/commands_agent_ops.cpp)
target_include_directories(fg-data PRIVATE include src)
target_link_libraries(fg-data PRIVATE Qt6::Core sqlite3 crypt32 bcrypt ws2_32)
add_custom_command(TARGET fg-data POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:Qt6::Core>" "$<TARGET_FILE_DIR:fg-data>")
enable_testing()
add_test(NAME fg-data-selftest COMMAND fg-data --selftest --data-dir "${CMAKE_BINARY_DIR}/selftest-data")


