# whisper.cpp 1.8.7 requests policy compatibility back to CMake 3.5.
# Update only the fetched copy, leaving system and user-provided sources alone.
file(READ "CMakeLists.txt" upstream)
string(REPLACE "cmake_minimum_required(VERSION 3.5)" "cmake_minimum_required(VERSION 3.5...3.10)"
       patched "${upstream}")
if(NOT patched STREQUAL upstream)
  file(WRITE "CMakeLists.txt" "${patched}")
endif()
