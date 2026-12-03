cmake_minimum_required(VERSION 3.22)
project(fg-data LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Qt6 REQUIRED COMPONENTS Core Network)
add_library(sqlite3 STATIC third_party/sqlite/sqlite3.c)
target_include_directories(sqlite3 PUBLIC third_party/sqlite)
target_compile_definitions(sqlite3 PRIVATE SQLITE_THREADSAFE=1 SQLITE_DEFAULT_FOREIGN_KEYS=1 SQLITE_ENABLE_FTS5=1 SQLITE_ENABLE_JSON1=1)
add_executable(fg-data
  src/main.cpp src/crypto.cpp src/peer_identity.cpp src/store.cpp src/store_dispatch.cpp src/commands_auth.cpp src/commands_business.cpp src/commands_agent_ops.cpp src/commands_notification.cpp)
target_include_directories(fg-data PRIVATE include src)
target_link_libraries(fg-data PRIVATE Qt6::Core Qt6::Network sqlite3)
include(CTest)
add_test(NAME fg-data-selftest COMMAND fg-data --selftest --data-dir "${CMAKE_BINARY_DIR}/selftest-data")
set_tests_properties(fg-data-selftest PROPERTIES ENVIRONMENT "FG_BOOTSTRAP_KEY_HASH=3eb1bd439947eb762998e566ccc2e099c791118b2f40579cc4f7da2b5061b7f9")

add_executable(fg-data-peer-identity-selftest tests/peer_identity_selftest.cpp src/peer_identity.cpp)
target_include_directories(fg-data-peer-identity-selftest PRIVATE src)
target_link_libraries(fg-data-peer-identity-selftest PRIVATE Qt6::Core)
add_test(NAME fg-data-peer-identity-selftest COMMAND fg-data-peer-identity-selftest)



find_package(OpenSSL REQUIRED)
target_link_libraries(fg-data PRIVATE OpenSSL::Crypto)

add_executable(fg-data-crypto-selftest tests/crypto_selftest.cpp src/crypto.cpp)
target_include_directories(fg-data-crypto-selftest PRIVATE src)
target_link_libraries(fg-data-crypto-selftest PRIVATE Qt6::Core OpenSSL::Crypto)
add_test(NAME fg-data-crypto-selftest COMMAND fg-data-crypto-selftest)
