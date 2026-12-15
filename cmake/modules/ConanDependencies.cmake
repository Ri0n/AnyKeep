include_guard(GLOBAL)

# Resolve dependencies using explicit per-build profiles; never modify the user's default profile.
# Qt Creator retains ownership of the application toolchain.
set(_anykeep_use_conan_default OFF)
if(WIN32 OR ANDROID)
  set(_anykeep_use_conan_default ON)
endif()
option(ANYKEEP_USE_CONAN "Resolve conanfile.txt dependencies during CMake configure" ${_anykeep_use_conan_default})
unset(_anykeep_use_conan_default)
set(ANYKEEP_CONAN_BUILD_POLICY
    "missing"
    CACHE STRING "Value passed to Conan's --build option")

set(ANYKEEP_CONAN_BUILD_PROFILE "" CACHE FILEPATH "Optional Conan build-machine profile; empty detects a local profile")
set(ANYKEEP_CONAN_HOST_PROFILE "" CACHE FILEPATH "Optional Conan target profile; empty derives one from the active kit")

# Conan builds target libraries; Qt Creator remains the application toolchain owner.
function(_anykeep_android_conan_profile output)
  set(_abi "${CMAKE_ANDROID_ARCH_ABI}")
  if(NOT _abi)
    set(_abi "${ANDROID_ABI}")
  endif()
  if(_abi STREQUAL "arm64-v8a")
    set(_arch armv8)
  elseif(_abi STREQUAL "armeabi-v7a")
    set(_arch armv7)
  elseif(_abi STREQUAL "x86_64")
    set(_arch x86_64)
  elseif(_abi STREQUAL "x86")
    set(_arch x86)
  else()
    message(FATAL_ERROR "Unsupported Android ABI for Conan: ${_abi}")
  endif()

  set(_ndk "${CMAKE_ANDROID_NDK}")
  if(NOT _ndk)
    set(_ndk "${ANDROID_NDK}")
  endif()
  if(NOT EXISTS "${_ndk}/build/cmake/android.toolchain.cmake")
    message(FATAL_ERROR "Conan requires the Android kit's NDK path")
  endif()
  file(TO_CMAKE_PATH "${_ndk}" _ndk)
  set(_api "${CMAKE_SYSTEM_VERSION}")
  if(ANDROID_PLATFORM MATCHES "^android-([0-9]+)$")
    set(_api "${CMAKE_MATCH_1}")
  endif()
  string(REGEX MATCH "^[0-9]+" _clang "${CMAKE_CXX_COMPILER_VERSION}")
  if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT _clang OR NOT _api MATCHES "^[0-9]+$")
    message(FATAL_ERROR "Cannot derive Android Conan compiler/API settings from the active kit")
  endif()

  set(_stl "${ANDROID_STL}")
  if(NOT _stl)
    set(_stl "${CMAKE_ANDROID_STL_TYPE}")
  endif()
  if(NOT _stl)
    set(_stl "c++_shared")
  endif()
  if(NOT _stl MATCHES "^c[+][+]_(shared|static)$")
    message(FATAL_ERROR "Unsupported Android STL for Conan: ${_stl}")
  endif()

  set(_profile "[settings]\nos=Android\nos.api_level=${_api}\narch=${_arch}\ncompiler=clang\ncompiler.version=${_clang}\ncompiler.libcxx=${_stl}\ncompiler.cppstd=${CMAKE_CXX_STANDARD}\n[conf]\ntools.android:ndk_path=${_ndk}\ntools.cmake.cmaketoolchain:generator=Ninja\n")
  # Use the kit's actual tools, including when Qt Creator bundles its own Ninja.
  if(CMAKE_GENERATOR MATCHES "Ninja" AND IS_ABSOLUTE "${CMAKE_MAKE_PROGRAM}")
    file(TO_CMAKE_PATH "${CMAKE_MAKE_PROGRAM}" _ninja)
  else()
    find_program(_ninja NAMES ninja ninja-build NO_CMAKE_FIND_ROOT_PATH NO_CACHE REQUIRED)
    file(TO_CMAKE_PATH "${_ninja}" _ninja)
  endif()
  string(REPLACE "'" "\\'" _ninja "${_ninja}")
  string(APPEND _profile "tools.cmake.cmaketoolchain:extra_variables={'CMAKE_MAKE_PROGRAM': {'value': '${_ninja}', 'cache': True, 'type': 'FILEPATH', 'force': True}}\n")
  file(TO_CMAKE_PATH "${CMAKE_COMMAND}" _cmake)
  string(APPEND _profile "tools.cmake:cmake_program=${_cmake}\n")
  # Keep Conan's dependency build tool compatible with the NDK's legacy
  # try_compile toolchain. CMake 4.5.1 fails the compiler ABI check on r27c.
  # This does not change the application/Qt Creator CMake version.
  string(APPEND _profile "[replace_tool_requires]\ncmake/*: cmake/3.31.12\n")
  set(${output} "${_profile}" PARENT_SCOPE)
endfunction()

function(anykeep_setup_conan_dependencies)
  if(NOT ANYKEEP_USE_CONAN)
    return()
  endif()
  if(NOT EXISTS "${CMAKE_SOURCE_DIR}/conanfile.txt")
    message(FATAL_ERROR "ANYKEEP_USE_CONAN is ON, but conanfile.txt is missing")
  endif()

  find_program(ANYKEEP_CONAN_COMMAND NAMES conan NO_CMAKE_FIND_ROOT_PATH REQUIRED)
  execute_process(
    COMMAND "${ANYKEEP_CONAN_COMMAND}" --version
    RESULT_VARIABLE _conan_version_result
    OUTPUT_VARIABLE _conan_version
    ERROR_VARIABLE _conan_version_error
    OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT _conan_version_result EQUAL 0)
    message(FATAL_ERROR "Could not run Conan: ${_conan_version_error}")
  endif()

  if(NOT _conan_version MATCHES "^Conan version 2[.]")
    message(FATAL_ERROR "AnyKeep requires Conan 2, found: ${_conan_version}")
  endif()

  set(_conan_output_dir "${CMAKE_BINARY_DIR}/conan")
  file(MAKE_DIRECTORY "${_conan_output_dir}")
  if(ANYKEEP_CONAN_BUILD_PROFILE)
    get_filename_component(_build_profile "${ANYKEEP_CONAN_BUILD_PROFILE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
  else()
    set(_build_profile "${_conan_output_dir}/build.profile")
    # Conan accepts an absolute profile path. Clear cross-compiler environment
    # variables when detecting native build tools for an Android kit.
    set(_detect_command "${ANYKEEP_CONAN_COMMAND}")
    if(ANDROID)
      set(_detect_command "${CMAKE_COMMAND}" -E env --unset=CC --unset=CXX "${ANYKEEP_CONAN_COMMAND}")
    endif()
    execute_process(
      COMMAND ${_detect_command} profile detect --name "${_build_profile}" --force
      RESULT_VARIABLE _detect_result OUTPUT_QUIET ERROR_VARIABLE _detect_error)
    if(NOT _detect_result EQUAL 0)
      message(FATAL_ERROR "Could not detect AnyKeep's local Conan build profile: ${_detect_error}")
    endif()
  endif()
  if(NOT EXISTS "${_build_profile}")
    message(FATAL_ERROR "Conan build profile not found: ${_build_profile}")
  endif()

  if(ANYKEEP_CONAN_HOST_PROFILE)
    get_filename_component(_host_profile "${ANYKEEP_CONAN_HOST_PROFILE}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
  else()
    set(_host_profile "${_conan_output_dir}/host.profile")
    if(ANDROID)
      _anykeep_android_conan_profile(_host_profile_contents)
    else()
      # Native builds use the detected compiler as a base; MSVC target
      # settings are refined below from CMake's selected toolchain.
      file(READ "${_build_profile}" _host_profile_contents)
    endif()
    file(WRITE "${_host_profile}" "${_host_profile_contents}")
  endif()
  if(NOT EXISTS "${_host_profile}")
    message(FATAL_ERROR "Conan host profile not found: ${_host_profile}")
  endif()
  message(STATUS "Conan: build profile ${_build_profile}; host profile ${_host_profile}")

  file(READ "${CMAKE_SOURCE_DIR}/conanfile.txt" _conanfile_contents)
  if(ANDROID)
    # Spellchecker is currently excluded from mobile; don't resolve Hunspell
    # or another OpenSSL runtime. Conan owns libarchive's ZIP dependencies.
    string(REGEX REPLACE "(^|\n)hunspell/[^\n]+\n" "\\1" _conanfile_contents "${_conanfile_contents}")
    string(REPLACE "libarchive/*:with_acl=False" "libarchive/*:with_acl=False\nlibarchive/*:with_iconv=False"
                   _conanfile_contents "${_conanfile_contents}")
  endif()
  if(ANYKEEP_CONAN_EXTRA_REQUIRES)
    string(JOIN "\n" _conan_extra_requires ${ANYKEEP_CONAN_EXTRA_REQUIRES})
    string(REPLACE "# ANYKEEP_CMAKE_EXTRA_REQUIRES" "${_conan_extra_requires}\n# ANYKEEP_CMAKE_EXTRA_REQUIRES"
                   _conanfile_contents "${_conanfile_contents}")
  endif()
  file(WRITE "${_conan_output_dir}/conanfile.txt" "${_conanfile_contents}")
  set(_conan_common_args "--profile:host=${_host_profile}" "--profile:build=${_build_profile}"
                         "--build=${ANYKEEP_CONAN_BUILD_POLICY}" "-s:h" "compiler.cppstd=${CMAKE_CXX_STANDARD}")

  if(MSVC AND NOT ANYKEEP_CONAN_HOST_PROFILE)
    if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "ARM64")
      list(APPEND _conan_common_args "-s:h" "arch=armv8")
    elseif(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "X86")
      list(APPEND _conan_common_args "-s:h" "arch=x86")
    elseif(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
      list(APPEND _conan_common_args "-s:h" "arch=x86_64")
    endif()
    string(REGEX MATCH "^19\\.([0-9]+)" _msvc_version_match "${CMAKE_CXX_COMPILER_VERSION}")
    if(_msvc_version_match)
      set(_msvc_minor "${CMAKE_MATCH_1}")
      math(EXPR _conan_msvc_version "190 + ${_msvc_minor} / 10")
      list(
        APPEND
        _conan_common_args
        "-s:h"
        "compiler=msvc"
        "-s:h"
        "compiler.version=${_conan_msvc_version}"
        "-s:h"
        "compiler.runtime=dynamic")
    endif()
  endif()

  if(CMAKE_CONFIGURATION_TYPES)
    set(_conan_build_types ${CMAKE_CONFIGURATION_TYPES})
  elseif(CMAKE_BUILD_TYPE)
    set(_conan_build_types "${CMAKE_BUILD_TYPE}")
  else()
    message(FATAL_ERROR "ANYKEEP_USE_CONAN requires CMAKE_BUILD_TYPE for a single-config generator")
  endif()

  foreach(_build_type IN LISTS _conan_build_types)
    set(_conan_args ${_conan_common_args} "-s:h" "build_type=${_build_type}")
    if(MSVC AND NOT ANYKEEP_CONAN_HOST_PROFILE)
      if(_build_type STREQUAL "Debug")
        list(APPEND _conan_args "-s:h" "compiler.runtime_type=Debug")
      else()
        list(APPEND _conan_args "-s:h" "compiler.runtime_type=Release")
      endif()
    endif()

    # Hash the resolved profiles (including any included files and settings
    # overrides), rather than just their paths.
    set(_profile_args ${_conan_args})
    list(FILTER _profile_args EXCLUDE REGEX "^--build=")
    execute_process(
      COMMAND "${ANYKEEP_CONAN_COMMAND}" profile show ${_profile_args} --format=json
      RESULT_VARIABLE _profile_result OUTPUT_VARIABLE _resolved_profiles ERROR_VARIABLE _profile_error)
    if(NOT _profile_result EQUAL 0)
      message(FATAL_ERROR "Could not resolve AnyKeep Conan profiles: ${_profile_error}")
    endif()
    string(JOIN ";" _conan_signature_input "${_conan_version}" "${_conanfile_contents}" "${_conan_args}" "${_resolved_profiles}")
    string(SHA256 _conan_signature "${_conan_signature_input}")
    string(TOLOWER "${_build_type}" _build_type_lower)
    set(_conan_stamp "${_conan_output_dir}/.anykeep-${_build_type_lower}.stamp")
    if(EXISTS "${_conan_stamp}")
      file(READ "${_conan_stamp}" _installed_signature)
    else()
      set(_installed_signature "")
    endif()

    if(NOT _installed_signature STREQUAL _conan_signature OR
       (ANDROID AND NOT EXISTS "${_conan_output_dir}/LibArchiveConfig.cmake"))
      message(STATUS "Conan: installing AnyKeep dependencies for ${_build_type}")
      execute_process(
        COMMAND "${ANYKEEP_CONAN_COMMAND}" install "${_conan_output_dir}/conanfile.txt"
                "--output-folder=${_conan_output_dir}" ${_conan_args} RESULT_VARIABLE _conan_install_result
                                                                                      COMMAND_ECHO STDOUT)
      if(NOT _conan_install_result EQUAL 0)
        message(FATAL_ERROR "Conan install failed for ${_build_type} with exit code " "${_conan_install_result}")
      endif()
      file(WRITE "${_conan_stamp}" "${_conan_signature}")
    else()
      message(STATUS "Conan: dependencies for ${_build_type} are up to date")
    endif()
  endforeach()

  set_property(
    DIRECTORY
    APPEND
    PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/conanfile.txt")

  foreach(_profile IN ITEMS ANYKEEP_CONAN_BUILD_PROFILE ANYKEEP_CONAN_HOST_PROFILE)
    if(${_profile})
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${${_profile}}")
    endif()
  endforeach()

  if(ANDROID)
    # Resolve the generated target packages explicitly. Do not allow a host
    # package or the Android sysroot to replace Conan's transitive dependency.
    # These paths are generated for this target profile, not host packages.
    set(ZLIB_DIR "${_conan_output_dir}")
    set(LibArchive_DIR "${_conan_output_dir}")
    find_package(ZLIB CONFIG REQUIRED PATHS "${_conan_output_dir}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    find_package(LibArchive CONFIG REQUIRED PATHS "${_conan_output_dir}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    return()
  endif()

  list(PREPEND CMAKE_PREFIX_PATH "${_conan_output_dir}")
  list(PREPEND CMAKE_MODULE_PATH "${_conan_output_dir}")
  list(REMOVE_DUPLICATES CMAKE_PREFIX_PATH)
  list(REMOVE_DUPLICATES CMAKE_MODULE_PATH)
  set(CMAKE_PREFIX_PATH
      "${CMAKE_PREFIX_PATH}"
      PARENT_SCOPE)
  set(CMAKE_MODULE_PATH
      "${CMAKE_MODULE_PATH}"
      PARENT_SCOPE)
endfunction()
