if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
  message(FATAL_ERROR "Desktop Linux requires installed QCA and Cyrus SASL; bundled QCA is disabled to avoid runtime conflicts")
endif()
if(DEFINED ANYKEEP_ALLOW_SOURCE_DEPENDENCY_FALLBACKS AND NOT ANYKEEP_ALLOW_SOURCE_DEPENDENCY_FALLBACKS)
  message(FATAL_ERROR "BundledQca.cmake was included while ANYKEEP_ALLOW_SOURCE_DEPENDENCY_FALLBACKS=OFF")
endif()

include(ExternalProject)
include(GNUInstallDirs)
include(ProcessorCount)
include(DependencyVersions)

set(ANYKEEP_BUNDLED_QCA_GIT_REPOSITORY
    "https://github.com/psi-im/qca.git"
    CACHE STRING "Bundled QCA git repository")
set(ANYKEEP_BUNDLED_QCA_GIT_TAG
    ""
    CACHE STRING "Override the bundled QCA git tag, branch, or commit")
if(ANYKEEP_BUNDLED_QCA_GIT_TAG)
  set(_qca_git_tag "${ANYKEEP_BUNDLED_QCA_GIT_TAG}")
else()
  set(_qca_git_tag "${ANYKEEP_DEP_QCA_COMMIT}")
endif()
set(ANYKEEP_QCA_SOURCE_DIR
    ""
    CACHE PATH "Local QCA source directory (avoids cloning the repository)")

processorcount(_qca_detected_jobs)
if(NOT _qca_detected_jobs)
  set(_qca_detected_jobs 2)
endif()
set(ANYKEEP_BUNDLED_QCA_JOBS
    "${_qca_detected_jobs}"
    CACHE STRING "Parallel jobs used to build bundled QCA")

# QCA is built exactly once by AnyKeep. The QXmpp backend may use a static
# QCA3, while the Iris backend requires one shared QCA3 instance so libanykeep
# and Iris never carry independent QCA runtimes.
set(_qca_build_shared OFF)
if(ANYKEEP_XMPP_BACKEND STREQUAL "IRIS" AND NOT ANYKEEP_STATIC_ANDROID)
  set(_qca_build_shared ON)
endif()
set(ANYKEEP_BUNDLED_QCA_SHARED ${_qca_build_shared})

if(Qt6Core_DIR AND NOT Qt6Test_DIR)
  get_filename_component(_anykeep_qt6_cmake_root "${Qt6Core_DIR}/.." ABSOLUTE)
  if(EXISTS "${_anykeep_qt6_cmake_root}/Qt6Test/Qt6TestConfig.cmake")
    set(Qt6Test_DIR
        "${_anykeep_qt6_cmake_root}/Qt6Test"
        CACHE PATH "Qt6Test package directory" FORCE)
  endif()
endif()

set(_qca_providers ossl cyrus-sasl)
set(_qca_dependencies)
if(WIN32)
  set(_qca_providers wincrypto wingss cyrus-sasl)
elseif(ANDROID AND NOT ANYKEEP_STATIC_ANDROID)
  include(AndroidOpenSSL)
else()
  if(NOT TARGET OpenSSL::Crypto OR NOT TARGET OpenSSL::SSL)
    find_package(OpenSSL QUIET CONFIG)
  endif()
  if(NOT TARGET OpenSSL::Crypto OR NOT TARGET OpenSSL::SSL)
    find_package(OpenSSL REQUIRED)
  endif()
endif()
if(WIN32 OR ANDROID OR APPLE)
  include(BundledCyrusSasl)
  if(TARGET anykeep_bundled_cyrus_sasl)
    list(APPEND _qca_dependencies anykeep_bundled_cyrus_sasl)
  endif()
endif()

set(_qca_prefix "${CMAKE_BINARY_DIR}/_deps/qca")
set(_qca_install_dir "${_qca_prefix}/install")
set(ANYKEEP_QCA_INSTALL_DIR "${_qca_install_dir}")
set(ANYKEEP_QCA_IS_BUNDLED TRUE)
set(_qca_include_dir "${_qca_install_dir}/${CMAKE_INSTALL_INCLUDEDIR}/Qca3-qt6/QtCrypto")
set(_qca_library_dir "${_qca_install_dir}/${CMAKE_INSTALL_LIBDIR}")
set(_qca_runtime_dir "${_qca_install_dir}/${CMAKE_INSTALL_BINDIR}")
set(_qca_debug_postfix "")
if(WIN32 AND CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(_qca_debug_postfix "d")
endif()

if(_qca_build_shared)
  if(WIN32)
    set(_qca_runtime
        "${_qca_runtime_dir}/qca3-qt6${_qca_debug_postfix}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    set(_qca_library
        "${_qca_library_dir}/${CMAKE_IMPORT_LIBRARY_PREFIX}qca3-qt6${_qca_debug_postfix}${CMAKE_IMPORT_LIBRARY_SUFFIX}")
  else()
    set(_qca_library
        "${_qca_library_dir}/${CMAKE_SHARED_LIBRARY_PREFIX}qca3-qt6${CMAKE_SHARED_LIBRARY_SUFFIX}")
  endif()
else()
  set(_qca_library
      "${_qca_library_dir}/${CMAKE_STATIC_LIBRARY_PREFIX}qca3-qt6${_qca_debug_postfix}${CMAKE_STATIC_LIBRARY_SUFFIX}")
endif()

set(_qca_plugin_prefix "${CMAKE_STATIC_LIBRARY_PREFIX}")
set(_qca_plugin_suffix "${CMAKE_STATIC_LIBRARY_SUFFIX}")
if(_qca_build_shared)
  set(_qca_plugin_prefix "${CMAKE_SHARED_MODULE_PREFIX}")
  set(_qca_plugin_suffix "${CMAKE_SHARED_MODULE_SUFFIX}")
  if(APPLE)
    set(_qca_plugin_suffix ".dylib")
  endif()
endif()
set(_qca_plugins)
foreach(_qca_provider IN LISTS _qca_providers)
  list(APPEND _qca_plugins "${_qca_library_dir}/qca3-qt6/crypto/${_qca_plugin_prefix}qca-${_qca_provider}${_qca_debug_postfix}${_qca_plugin_suffix}")
endforeach()
set(ANYKEEP_QCA_BUNDLED_PLUGINS "${_qca_plugins}")

if(ANYKEEP_QCA_SOURCE_DIR)
  if(NOT EXISTS "${ANYKEEP_QCA_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "ANYKEEP_QCA_SOURCE_DIR does not contain a QCA source tree: ${ANYKEEP_QCA_SOURCE_DIR}")
  endif()
  set(_qca_source_args SOURCE_DIR "${ANYKEEP_QCA_SOURCE_DIR}" DOWNLOAD_COMMAND "" UPDATE_COMMAND "")
else()
  set(_qca_source_args GIT_REPOSITORY "${ANYKEEP_BUNDLED_QCA_GIT_REPOSITORY}" GIT_TAG "${_qca_git_tag}"
                       UPDATE_COMMAND "")
endif()

string(REPLACE ";" "|" _qca_prefix_path_arg "${CMAKE_PREFIX_PATH}")
string(JOIN "|" _qca_provider_arg ${_qca_providers})
set(_qca_cmake_args
    "-DBUILD_SHARED_LIBS=${_qca_build_shared}"
    "-DCMAKE_POSITION_INDEPENDENT_CODE=ON"
    "-DBUILD_PLUGINS=${_qca_provider_arg}"
    "-DWITH_cyrus-sasl_PLUGIN=yes"
    "-DLOAD_SHARED_PLUGINS=${_qca_build_shared}"
    "-DBUILD_TESTS=OFF"
    "-DBUILD_TOOLS=OFF"
    "-DBUILD_WITH_QT6=ON"
    "-DQCA_SUFFIX=qt6"
    "-DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>"
    "-DCMAKE_INSTALL_LIBDIR=${CMAKE_INSTALL_LIBDIR}"
    "-DCMAKE_INSTALL_INCLUDEDIR=${CMAKE_INSTALL_INCLUDEDIR}"
    "-DLIB_INSTALL_DIR=<INSTALL_DIR>/${CMAKE_INSTALL_LIBDIR}"
    "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
    "-DCMAKE_PREFIX_PATH=${_qca_prefix_path_arg}"
    "-DQt6_DIR=${Qt6_DIR}"
    "-DQt6Core_DIR=${Qt6Core_DIR}"
    "-DQt6Test_DIR=${Qt6Test_DIR}"
    "-DQT_HOST_PATH=${QT_HOST_PATH}"
    "-DQT_HOST_PATH_CMAKE_DIR=${QT_HOST_PATH_CMAKE_DIR}"
    "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}"
    "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
    "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
    "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
    "-DANDROID_ABI=${ANDROID_ABI}"
    "-DCMAKE_ANDROID_ARCH_ABI=${ANDROID_ABI}"
    "-DANDROID_PLATFORM=${ANDROID_PLATFORM}"
    "-DANDROID_NDK=${ANDROID_NDK}"
    "-DOSX_FRAMEWORK=OFF")

if(ANYKEEP_STATIC_ANDROID)
  list(APPEND _qca_cmake_args "-DANDROID_STL=c++_static" "-DQCA_ANDROID_OPENSSL_FETCH=OFF"
       "-DQCA_VERSION=${ANYKEEP_DEP_QCA_TAG}" "-DWITH_ossl_PLUGIN=yes"
       "-DCMAKE_CXX_COMPILER_LAUNCHER=${CMAKE_CXX_COMPILER_LAUNCHER}"
       "-DCMAKE_C_COMPILER_LAUNCHER=${CMAKE_C_COMPILER_LAUNCHER}")
endif()

set(_qca_patch_args)
if(UNIX AND NOT APPLE AND _qca_build_shared AND NOT ANYKEEP_QCA_SOURCE_DIR)
  # QCA otherwise bakes its temporary ExternalProject prefix into the shared
  # library and scans it after the packaged provider.  Patch only a cloned
  # dependency; a caller-owned local source tree must never be modified.
  list(
    APPEND
    _qca_patch_args
    PATCH_COMMAND
      "${CMAKE_COMMAND}"
      "-DQCA_CMAKE_FILE=<SOURCE_DIR>/src/CMakeLists.txt"
      "-DQCA_RUNTIME_PLUGIN_PATH=${CMAKE_INSTALL_FULL_LIBDIR}/${APP_NAME}/qca3-qt6"
      -P
      "${CMAKE_CURRENT_LIST_DIR}/PatchQcaPluginPath.cmake")
endif()

if(ANYKEEP_CYRUS_SASL_ROOT)
  list(APPEND _qca_cmake_args "-DSasl2_ROOT=${ANYKEEP_CYRUS_SASL_ROOT}" "-DSASL2_USE_STATIC_LIBS=ON"
       "-DSASL2_LIBRARIES=${ANYKEEP_CYRUS_SASL_LIBRARY}")
endif()
if(WIN32)
  list(APPEND _qca_cmake_args "-DCMAKE_DISABLE_FIND_PACKAGE_OpenSSL=TRUE")
else()
  foreach(_openssl_var IN ITEMS OPENSSL_ROOT_DIR OPENSSL_INCLUDE_DIR OPENSSL_SSL_LIBRARY OPENSSL_CRYPTO_LIBRARY
                                OPENSSL_USE_STATIC_LIBS)
    if(DEFINED ${_openssl_var}
       AND NOT "${${_openssl_var}}" STREQUAL ""
       AND NOT TARGET "${${_openssl_var}}")
      list(APPEND _qca_cmake_args "-D${_openssl_var}=${${_openssl_var}}")
    endif()
  endforeach()
endif()

anykeep_external_project_config_args(_qca_build_config_args)

ExternalProject_Add(
  anykeep_bundled_qca
  ${_qca_source_args}
  PREFIX "${_qca_prefix}"
  INSTALL_DIR "${_qca_install_dir}"
  LIST_SEPARATOR "|"
  ${_qca_patch_args}
  CMAKE_ARGS ${_qca_cmake_args}
  BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> ${_qca_build_config_args} --parallel
                "${ANYKEEP_BUNDLED_QCA_JOBS}"
  # The external prefix is a build-time cache. Do not let a parent package
  # install's DESTDIR redirect QCA there as debian/tmp/<absolute-build-path>.
  INSTALL_COMMAND "${CMAKE_COMMAND}" -E env "DESTDIR=" "${CMAKE_COMMAND}" --install <BINARY_DIR>
                  ${_qca_build_config_args}
  DEPENDS ${_qca_dependencies}
  BUILD_BYPRODUCTS "${_qca_library}" ${_qca_plugins} ${_qca_runtime})

file(MAKE_DIRECTORY "${_qca_include_dir}")

if(_qca_build_shared)
  add_library(Qca3::Qca SHARED IMPORTED GLOBAL)
  if(WIN32)
    set_target_properties(Qca3::Qca PROPERTIES IMPORTED_LOCATION "${_qca_runtime}" IMPORTED_IMPLIB "${_qca_library}")
  else()
    set_target_properties(Qca3::Qca PROPERTIES IMPORTED_LOCATION "${_qca_library}")
  endif()
  set_target_properties(
    Qca3::Qca
    PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_qca_include_dir}" INTERFACE_LINK_LIBRARIES "Qt6::Core")

  # Providers remain dynamically loaded under qca3-qt6/crypto in the private
  # prefix. Windows packaging stages the three native/SASL providers in the
  # application's crypto/ directory, which QCA also scans at runtime.
  if(WIN32)
    install(FILES "${_qca_runtime}" DESTINATION "." COMPONENT Libraries)
    install(FILES ${_qca_plugins} DESTINATION "crypto" COMPONENT Libraries)
  elseif(UNIX)
    # The imported target has no install rule of its own. Keep the bundled
    # runtime private: installing its system-wide SONAME beside libanykeep
    # would conflict with a distribution-provided QCA package.
    install(DIRECTORY "${_qca_library_dir}/" DESTINATION "${CMAKE_INSTALL_LIBDIR}/${APP_NAME}" COMPONENT Libraries
            FILES_MATCHING
            PATTERN "pkgconfig" EXCLUDE
            PATTERN "cmake" EXCLUDE
            PATTERN "qca3-qt6" EXCLUDE
            PATTERN "libqca3-qt6${CMAKE_SHARED_LIBRARY_SUFFIX}*")
    install(FILES ${_qca_plugins} DESTINATION "${CMAKE_INSTALL_LIBDIR}/${APP_NAME}/qca3-qt6/crypto"
            COMPONENT Libraries)
  endif()
else()
  if(WIN32)
    set(_qca_static_deps "${ANYKEEP_CYRUS_SASL_LIBRARY}" bcrypt crypt32 secur32 ncrypt ws2_32 advapi32)
  else()
    find_package(Threads REQUIRED)
    set(_qca_static_deps "${ANYKEEP_CYRUS_SASL_LIBRARY}" OpenSSL::SSL OpenSSL::Crypto Threads::Threads ${CMAKE_DL_LIBS})
  endif()
  add_library(Qca3::Qca STATIC IMPORTED GLOBAL)
  set_target_properties(
    Qca3::Qca
    PROPERTIES IMPORTED_LOCATION "${_qca_library}" INTERFACE_INCLUDE_DIRECTORIES "${_qca_include_dir}"
               INTERFACE_LINK_LIBRARIES "${_qca_plugins};${_qca_static_deps};Qt6::Core"
               INTERFACE_COMPILE_DEFINITIONS QCA_STATIC)
  if(APPLE)
    # QCA's static macOS system-store implementation calls Security.framework. Keep this on the imported QCA target so
    # every consumer gets it transitively.
    target_link_libraries(Qca3::Qca INTERFACE "-framework Security")
  endif()
endif()
add_dependencies(Qca3::Qca anykeep_bundled_qca)

function(anykeep_configure_bundled_qca_android_plugins target)
  if(NOT ANDROID OR NOT ANYKEEP_BUNDLED_QCA_SHARED)
    return()
  endif()
  if(NOT TARGET ${target})
    message(FATAL_ERROR "Cannot attach bundled QCA Android plugins to missing target: ${target}")
  endif()
  if(NOT CMAKE_ANDROID_ARCH_ABI)
    message(FATAL_ERROR "CMAKE_ANDROID_ARCH_ABI is required to package bundled QCA Android plugins")
  endif()

  # Android's native library directory cannot retain QCA's qca3-qt6/crypto
  # layout. Stage the provider with Qt's Android plugin filename convention;
  # androiddeployqt then copies it to the ABI directory, where QCA's Android
  # plugin scan can identify the "crypto" prefix.
  set(_qca_android_plugin_root "${CMAKE_BINARY_DIR}/_deps/qca-android-plugins/plugins/qca")
  file(MAKE_DIRECTORY "${_qca_android_plugin_root}")
  set(_qca_android_plugins)
  foreach(_qca_source_plugin IN LISTS ANYKEEP_QCA_BUNDLED_PLUGINS)
    get_filename_component(_qca_plugin_name "${_qca_source_plugin}" NAME_WE)
    string(REGEX REPLACE "^lib" "" _qca_plugin_name "${_qca_plugin_name}")
    string(REPLACE "-" "_" _qca_plugin_name "${_qca_plugin_name}")
    set(_qca_android_plugin "${_qca_android_plugin_root}/libplugins_crypto_${_qca_plugin_name}_${CMAKE_ANDROID_ARCH_ABI}.so")
    add_custom_command(
      OUTPUT "${_qca_android_plugin}"
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_qca_source_plugin}" "${_qca_android_plugin}"
      DEPENDS anykeep_bundled_qca "${_qca_source_plugin}"
      VERBATIM)
    list(APPEND _qca_android_plugins "${_qca_android_plugin}")
  endforeach()
  add_custom_target(${target}_bundled_qca_android_plugins DEPENDS ${_qca_android_plugins})
  add_dependencies(${target} ${target}_bundled_qca_android_plugins)

  get_target_property(_qca_android_extra_plugins ${target} QT_ANDROID_EXTRA_PLUGINS)
  if(NOT _qca_android_extra_plugins OR _qca_android_extra_plugins MATCHES "-NOTFOUND$")
    set(_qca_android_extra_plugins)
  endif()
  list(APPEND _qca_android_extra_plugins "${_qca_android_plugin_root}")
  list(REMOVE_DUPLICATES _qca_android_extra_plugins)
  set_property(TARGET ${target} PROPERTY QT_ANDROID_EXTRA_PLUGINS "${_qca_android_extra_plugins}")
endfunction()
