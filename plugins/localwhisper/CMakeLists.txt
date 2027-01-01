include(AnyKeepMacro)
find_package(Qt6 COMPONENTS Multimedia QUIET)

# Keep the vendored CPU backend private to the plugin. Never inherit the
# build machine's ISA or install whisper's tools, headers or libraries.
function(anykeep_bundle_whisper)
  include(FetchContent)
  set(CMAKE_AUTOMOC OFF)
  set(CMAKE_AUTORCC OFF)
  set(CMAKE_AUTOUIC OFF)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  set(BUILD_SHARED_LIBS OFF)
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  foreach(flag WHISPER_BUILD_TESTS WHISPER_BUILD_EXAMPLES WHISPER_BUILD_SERVER WHISPER_ALL_WARNINGS
               GGML_NATIVE GGML_SSE42 GGML_AVX GGML_AVX2 GGML_BMI2 GGML_FMA GGML_F16C
               GGML_METAL GGML_ACCELERATE GGML_OPENMP GGML_BLAS GGML_CCACHE)
    set(${flag} OFF)
  endforeach()
  FetchContent_Declare(anykeep_whisper
    URL "https://github.com/ggml-org/whisper.cpp/archive/${ANYKEEP_DEP_WHISPER_COMMIT}.tar.gz"
    TLS_VERIFY ON)
  FetchContent_MakeAvailable(anykeep_whisper)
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
