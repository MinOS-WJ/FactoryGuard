cmake_minimum_required(VERSION 3.22)
project(fg-media LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Qt6 REQUIRED COMPONENTS Core Network)

add_executable(fg-media src/main.cpp src/media_service.cpp)
target_include_directories(fg-media PRIVATE include src)
target_link_libraries(fg-media PRIVATE Qt6::Core Qt6::Network)

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswscale libswresample)
find_package(OpenSSL REQUIRED)
target_link_libraries(fg-media PRIVATE PkgConfig::FFMPEG OpenSSL::Crypto)

enable_testing()
add_test(NAME fg-media-selftest COMMAND fg-media --selftest)
