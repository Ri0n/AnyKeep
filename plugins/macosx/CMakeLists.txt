include(AnyKeepMacro)

add_anykeep_plugin(
  macosx
  "Mac OS X integration"
  ON
  macosx
  METADATA
  plugin-metadata.json
  ICON
  logo.png
  SOURCES
  macosx.cpp
  macosx.h
  macosx.qrc
  macosxtray.cpp
  macosxtray.h)
target_link_libraries(macosx PRIVATE ${EXTRA_LINK_TARGET} Qt6::Core Qt6::Gui)
include("${CMAKE_CURRENT_SOURCE_DIR}/../commontray/native-tray.cmake")
anykeep_add_native_tray(macosx)

install_anykeep_plugin(macosx)
