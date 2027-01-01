include(AnyKeepMacro)
find_package(Qt6 COMPONENTS Multimedia QUIET)

# Keep distributed builds portable. Only opt in for a local build.
option(ANYKEEP_WHISPER_NATIVE "Tune bundled Whisper for the build CPU (non-portable)" OFF)

function(anykeep_bundle_whisper)
  include(FetchContent)
  set(CMAKE_AUTOMOC OFF)
  set(CMAKE_AUTORCC OFF)
  set(CMAKE_AUTOUIC OFF)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  set(BUILD_SHARED_LIBS OFF)
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  set(GGML_NATIVE OFF)
  if(ANYKEEP_WHISPER_NATIVE AND NOT CMAKE_CROSSCOMPILING)
    set(GGML_NATIVE ON)
  endif()
  foreach(flag WHISPER_BUILD_TESTS WHISPER_BUILD_EXAMPLES WHISPER_BUILD_SERVER WHISPER_ALL_WARNINGS
               GGML_SSE42 GGML_AVX GGML_AVX2 GGML_BMI2 GGML_FMA GGML_F16C
               GGML_METAL GGML_ACCELERATE GGML_OPENMP GGML_BLAS GGML_CCACHE)
    set(${flag} OFF)
  endforeach()
  # Keep the main CPU backend portable. Only the optional matrix kernel
  # gets an elevated ISA, and only on single-architecture x86-64 builds.
  set(runtime_avx2 OFF)
  if(NOT GGML_NATIVE AND NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$"
     AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64|x64)$"
     AND (NOT APPLE OR NOT CMAKE_OSX_ARCHITECTURES OR CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64"))
    set(runtime_avx2 ON)
    set(GGML_LLAMAFILE ON)
  endif()
  FetchContent_Declare(anykeep_whisper
    URL "https://github.com/ggml-org/whisper.cpp/archive/${ANYKEEP_DEP_WHISPER_COMMIT}.tar.gz"
    TLS_VERIFY ON
    PATCH_COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/WhisperPolicy.cmake")
  FetchContent_MakeAvailable(anykeep_whisper)
  if(runtime_avx2 AND TARGET ggml-cpu)
    set(kernel_source "${anykeep_whisper_SOURCE_DIR}/ggml/src/ggml-cpu/llamafile/sgemm.cpp")
    set_property(SOURCE "${kernel_source}" TARGET_DIRECTORY ggml-cpu APPEND PROPERTY
                 COMPILE_OPTIONS -mavx2 -mfma -mf16c -fno-lto)
    set_property(SOURCE "${kernel_source}" TARGET_DIRECTORY ggml-cpu APPEND PROPERTY
                 COMPILE_DEFINITIONS llamafile_sgemm=anykeep_sgemm_avx2)
    target_sources(ggml-cpu PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/sgemmdispatch.cpp")
  endif()
  # Unoptimized FP16 kernels can take minutes even for a short recording.
  # Keep debug symbols, assertions and the plugin's own debug flags intact.
  if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    foreach(kernel IN ITEMS ggml-base ggml-cpu ggml whisper)
      if(TARGET ${kernel})
        get_target_property(imported ${kernel} IMPORTED)
        if(NOT imported)
          target_compile_options(${kernel} PRIVATE "$<$<CONFIG:Debug>:-O3>")
        endif()
      endif()
    endforeach()
  endif()
  set_property(DIRECTORY "${anykeep_whisper_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
endfunction()

if(TARGET Qt6::Multimedia)
  find_package(whisper CONFIG QUIET)
  if(NOT TARGET whisper AND ANYKEEP_ALLOW_SOURCE_DEPENDENCY_FALLBACKS)
    anykeep_bundle_whisper()
  endif()
endif()
set(available OFF)
if(TARGET whisper AND TARGET Qt6::Multimedia)
  set(available ON)
endif()

set(sources localwhisperplugin.cpp localwhisperplugin.h speechpcm.h models.h)
if(ANYKEEP_BUILD_MOBILE)
  if(NOT available)
    anykeep_plugin_mode(localwhisper mode)
    if(mode STREQUAL "ON")
      message(FATAL_ERROR "Local Whisper requires whisper.cpp and Qt Multimedia")
    endif()
    return()
  endif()
  add_anykeep_bundled_plugin(localwhisper SOURCES ${sources})
  target_link_libraries(anykeep_bundled_localwhisper PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Multimedia PRIVATE whisper)
  return()
endif()

add_anykeep_plugin(localwhisper "Offline speech recognition using whisper.cpp" ${available}
  unix macosx windows METADATA plugin-metadata.json ICON localwhisper.svg SOURCES ${sources})
target_link_libraries(localwhisper ${EXTRA_LINK_TARGET} Qt6::Core Qt6::Gui Qt6::Network Qt6::Multimedia whisper)
install_anykeep_plugin(localwhisper)
