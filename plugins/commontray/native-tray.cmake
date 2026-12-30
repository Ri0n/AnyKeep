include_guard(GLOBAL)

# Compile the shared private tray wrapper and the platform's native adapter
# directly into the consuming integration plugin. No native-tray code or OS
# tray library is linked into libanykeep, and the plugins need not link to each
# other or install another runtime library.
function(anykeep_add_native_tray target)
  set(common "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
  target_include_directories(${target} PRIVATE "${common}")
  target_sources(${target} PRIVATE
    "${common}/desktoptrayicon.cpp"
    "${common}/desktoptrayicon.h"
    "${common}/traybackend.h"
    "${common}/trayiconsetup.cpp"
    "${common}/trayiconsetup.h")
  if(APPLE)
    set(mac_source "${common}/../macosx/tray/traybackend_mac.mm")
    set_source_files_properties("${mac_source}" PROPERTIES LANGUAGE CXX COMPILE_OPTIONS "-x;objective-c++")
    target_sources(${target} PRIVATE "${mac_source}")
    # Objective-C class names are process-global even when the C++ helper has
    # hidden visibility. Use a distinct name in each consuming dylib.
    string(MAKE_C_IDENTIFIER "AnyKeep_${target}_StatusItemTarget" objc_class)
    target_compile_definitions(${target} PRIVATE "ANYKEEP_TRAY_OBJC_CLASS=${objc_class}")
    target_link_libraries(${target} PRIVATE "-framework AppKit" "-framework UserNotifications")
  elseif(WIN32)
    target_sources(${target} PRIVATE "${common}/../baseintegration/tray/traybackend_win.cpp")
    target_compile_definitions(${target} PRIVATE NOMINMAX)
    target_link_libraries(${target} PRIVATE gdi32 shell32)
  else()
    target_sources(${target} PRIVATE "${common}/../baseintegration/tray/traybackend_unix.cpp")
    if(ANYKEEP_ENABLE_X11)
      find_package(PkgConfig QUIET)
      if(PkgConfig_FOUND)
        pkg_check_modules(ANYKEEP_TRAY_XCB QUIET IMPORTED_TARGET xcb)
      endif()
      if(TARGET PkgConfig::ANYKEEP_TRAY_XCB)
        target_link_libraries(${target} PRIVATE PkgConfig::ANYKEEP_TRAY_XCB)
        target_compile_definitions(${target} PRIVATE ANYKEEP_TRAY_XCB)
      else()
        message(STATUS "PLUGIN ${target}: XEmbed tray unavailable (libxcb development files not found)")
      endif()
    endif()
  endif()
endfunction()
