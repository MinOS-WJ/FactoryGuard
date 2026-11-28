cmake_minimum_required(VERSION 3.22)
project(fg-media LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Qt6 REQUIRED COMPONENTS Core Network)

add_executable(fg-media src/main.cpp src/media_service.cpp)
target_include_directories(fg-media PRIVATE include src)
target_link_libraries(fg-media PRIVATE Qt6::Core Qt6::Network)

if(WIN32)
  if(NOT FFMPEG_ROOT)
    set(FFMPEG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/ffmpeg")
  endif()
  set(FFMPEG_INCLUDE_DIR "${FFMPEG_ROOT}/include")
  foreach(lib avformat avcodec avutil swscale swresample)
    add_library(${lib} SHARED IMPORTED)
    set_target_properties(${lib} PROPERTIES
      IMPORTED_IMPLIB "${FFMPEG_ROOT}/lib/lib${lib}.dll.a"
      IMPORTED_LOCATION "${FFMPEG_ROOT}/bin/${lib}.dll")
    target_include_directories(${lib} INTERFACE "${FFMPEG_INCLUDE_DIR}")
  endforeach()
  target_link_libraries(fg-media PRIVATE avformat avcodec avutil swscale swresample crypt32)
  add_custom_command(TARGET fg-media POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:Qt6::Core>" "$<TARGET_FILE_DIR:fg-media>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:Qt6::Network>" "$<TARGET_FILE_DIR:fg-media>"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${FFMPEG_ROOT}/bin" "$<TARGET_FILE_DIR:fg-media>")
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswscale libswresample)
  find_package(OpenSSL REQUIRED)
  target_link_libraries(fg-media PRIVATE PkgConfig::FFMPEG OpenSSL::Crypto)
endif()

enable_testing()
add_test(NAME fg-media-selftest COMMAND fg-media --selftest)
