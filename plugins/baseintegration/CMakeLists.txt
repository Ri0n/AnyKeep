include(AnyKeepMacro)

set(QXT_SRC 3rdparty/qxt/qxtglobalshortcut.h 3rdparty/qxt/qxtglobalshortcut.cpp 3rdparty/qxt/qxtglobal.h
            3rdparty/qxt/qxtglobalshortcut_p.h)
if(APPLE)
  list(APPEND QXT_SRC 3rdparty/qxt/qxtglobalshortcut_mac.cpp)
endif()
if(UNIX
   AND NOT APPLE
   AND ANYKEEP_ENABLE_X11)
  list(APPEND QXT_SRC 3rdparty/qxt/qxtglobalshortcut_x11.cpp)
endif()
if(WIN32)
  list(APPEND QXT_SRC 3rdparty/qxt/qxtglobalshortcut_win.cpp)
endif()

set(_baseintegration_buildable ON)
if(UNIX AND NOT APPLE)
  if(NOT ANYKEEP_ENABLE_X11)
    set(_baseintegration_buildable OFF)
  else()
    find_package(X11 QUIET)
    if(NOT X11_FOUND)
      set(_baseintegration_buildable OFF)
    endif()
  endif()
endif()

add_anykeep_plugin(
  baseintegration
  "Base (fallback) desktop integration plugin"
  ${_baseintegration_buildable}
  unix
  macosx
  windows
  METADATA
  plugin-metadata.json
  ICON
  anykeep16.png
  SOURCES
  ${QXT_SRC}
  baseintegration.h
  baseintegration.cpp
  baseintegrationtray.h
  baseintegrationtray.cpp
  baseintegration.qrc)

target_include_directories(baseintegration PRIVATE 3rdparty/qxt)
target_link_libraries(baseintegration PRIVATE ${EXTRA_LINK_TARGET} Qt6::Core Qt6::Gui)
include("${CMAKE_CURRENT_SOURCE_DIR}/../commontray/native-tray.cmake")
anykeep_add_native_tray(baseintegration)
qt_add_resources(baseintegration "baseintegration_tray_popup"
                 PREFIX "/qml"
                 BASE "${CMAKE_CURRENT_SOURCE_DIR}/tray"
                 FILES "${CMAKE_CURRENT_SOURCE_DIR}/tray/DesktopTrayPopup.qml")
if(UNIX)
  if(APPLE)
    target_link_libraries(baseintegration PRIVATE "-framework Carbon")
  elseif(ANYKEEP_ENABLE_X11)
    target_compile_definitions(baseintegration PRIVATE ANYKEEP_ENABLE_X11)
    target_link_libraries(baseintegration PRIVATE X11::X11)
  endif()
endif()

install_anykeep_plugin(baseintegration)
