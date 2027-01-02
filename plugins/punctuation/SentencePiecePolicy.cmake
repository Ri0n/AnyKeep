# Limit the compatibility update to the fetched 0.2.1 archive.
file(READ "CMakeLists.txt" upstream)
string(REPLACE "cmake_minimum_required(VERSION 3.5 FATAL_ERROR)" "cmake_minimum_required(VERSION 3.5...3.10 FATAL_ERROR)"
       patched "${upstream}")
if(NOT patched STREQUAL upstream)
  file(WRITE "CMakeLists.txt" "${patched}")
endif()
