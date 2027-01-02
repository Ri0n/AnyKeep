cmake_minimum_required(VERSION 3.25.0)

project(
  anykeep_mobile
  VERSION ${ANYKEEP_VERSION}
  LANGUAGES CXX)

option(ANYKEEP_ANDROID_FORCE_XMPP_XML_LOG
       "Enable sanitized XMPP XML logging inside the Android debug process"
       OFF)

find_package(Qt6 ${ANYKEEP_DEP_QT_MINIMUM_MOBILE} REQUIRED COMPONENTS Network Multimedia)
if(ANDROID)
  find_package(Qt6 ${ANYKEEP_DEP_QT_MINIMUM_MOBILE} REQUIRED COMPONENTS CorePrivate)
endif()

if(COMMAND qt_policy)
  qt_policy(SET QTP0001 NEW)
endif()

set(anykeep_mobile_xmpp_available OFF)
if(TARGET anykeep_bundled_xmpppubsub)
  message(STATUS "Including the bundled XMPP Private Notes plugin in anykeep_mobile")
  set(anykeep_mobile_xmpp_available ON)
endif()

if(NOT TARGET anykeep_bundled_nextcloud
   OR NOT TARGET anykeep_bundled_gemini
   OR NOT TARGET anykeep_bundled_openaiwhisper
   OR NOT TARGET anykeep_bundled_yandex)
  message(FATAL_ERROR "Required bundled mobile plugin targets were not created")
endif()

set(anykeep_mobile_shared_qml
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/EditorToolbar.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/EditorActionController.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/DialogHost.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/BackupDialog.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/MediaStorageSettings.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/ActivityLogView.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/NoteBlockEditor.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/NoteEditorPane.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/FolderPickerMenu.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/AdaptiveMenu.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/StorageInstanceDialog.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/FoldersPage.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/NotesManagerPage.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/ThemedIcon.qml")
set(anykeep_mobile_shared_impl_qml "${CMAKE_SOURCE_DIR}/libanykeep/qml/shared/ThemedIconImpl.qml"
                                   "${CMAKE_SOURCE_DIR}/libanykeep/qml/shared/FolderPickerMenuImpl.qml"
                                   "${CMAKE_SOURCE_DIR}/libanykeep/qml/shared/AdaptiveMenuImpl.qml"
                                   "${CMAKE_SOURCE_DIR}/libanykeep/qml/shared/KeyboardInsetsImpl.qml")
set(anykeep_mobile_notesmanager_qml
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/notesmanager/NotesManagerActionController.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/notesmanager/NotesManagerDragController.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/notesmanager/NotesManagerPageImpl.qml")
set(anykeep_mobile_notelist_qml
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/notelist/NoteCollectionView.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/notelist/NoteListRow.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/notelist/NoteSelectionController.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/notelist/TreeNoteListRow.qml")
set(anykeep_mobile_editor_qml
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/EditorContextMenu.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/EditorReorderController.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/EditorToolbarImpl.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/MediaSyncIndicator.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/EditorActionControllerImpl.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/NoteBlockEditorImpl.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/NoteEditorPaneImpl.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/NoteFindBar.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/CustomDictionaryDialog.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/EditorBlockDelegate.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/EditorBlockFactories.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/InterBlockHitLayer.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/LinkEditorPopup.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/TrailingDocumentArea.qml")
set(anykeep_mobile_editor_component_qml
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/components/CompactPopupSelector.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/components/HoverActionStrip.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/components/DateChip.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/components/DatePickerPopup.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/components/InlineElementLayer.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/components/ListBlockEditor.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/components/NoteBlockTextArea.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/components/TagLineEditor.qml")
set(anykeep_mobile_editor_controller_qml
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/controllers/EditorFocusController.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/controllers/EditorMediaNavigationController.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/controllers/EditorSelectionController.qml")
set(anykeep_mobile_editor_support_qml
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/support/ListBlockBehavior.js"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/support/TableBlockBehavior.js"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/support/EditorMarkdownRendering.js")
set(anykeep_mobile_editor_block_qml
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/AttachmentBlock.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/BlockQuoteBlock.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/CodeBlock.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/HeadingBlock.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/ImageAlignmentGlyph.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/MediaBlock.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/MediaVideoSurface.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/VideoTapHandler.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/MediaVideoCard.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/MediaPlayerWindow.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/MediaCornerMask.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/MediaTitleField.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/MediaTransportControls.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/ImageResizeHandle.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/ListBlock.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/TableBlock.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/TagLineBlock.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/editor/blocks/TextBlock.qml")
set(anykeep_mobile_reorder_qml
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/reorder/BlockReorderHandle.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/reorder/DragPreviewLayer.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/reorder/FlatListReorderController.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/reorder/GenericReorderController.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/reorder/HierarchyDropPolicy.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/reorder/HierarchyRange.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/reorder/LinearReorderLayout.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/reorder/ReorderDisplacement.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/reorder/ReorderDragHandle.qml"
    "${CMAKE_SOURCE_DIR}/libanykeep/qml/reorder/ReorderGeometry.qml")
foreach(anykeep_mobile_qml_file IN LISTS anykeep_mobile_shared_qml)
  get_filename_component(anykeep_mobile_qml_alias "${anykeep_mobile_qml_file}" NAME)
  set_source_files_properties("${anykeep_mobile_qml_file}" PROPERTIES QT_RESOURCE_ALIAS "${anykeep_mobile_qml_alias}")
endforeach()
foreach(anykeep_mobile_qml_file IN LISTS anykeep_mobile_shared_impl_qml)
  get_filename_component(anykeep_mobile_qml_alias "${anykeep_mobile_qml_file}" NAME)
  set_source_files_properties("${anykeep_mobile_qml_file}" PROPERTIES QT_RESOURCE_ALIAS
                                                                      "shared/${anykeep_mobile_qml_alias}")
endforeach()
foreach(anykeep_mobile_qml_file IN LISTS anykeep_mobile_notesmanager_qml)
  get_filename_component(anykeep_mobile_qml_alias "${anykeep_mobile_qml_file}" NAME)
  set_source_files_properties("${anykeep_mobile_qml_file}" PROPERTIES QT_RESOURCE_ALIAS
                                                                      "notesmanager/${anykeep_mobile_qml_alias}")
endforeach()
foreach(anykeep_mobile_qml_file IN LISTS anykeep_mobile_notelist_qml)
  get_filename_component(anykeep_mobile_qml_alias "${anykeep_mobile_qml_file}" NAME)
  set_source_files_properties("${anykeep_mobile_qml_file}" PROPERTIES QT_RESOURCE_ALIAS
                                                                      "notelist/${anykeep_mobile_qml_alias}")
endforeach()
foreach(anykeep_mobile_qml_file IN LISTS anykeep_mobile_editor_qml)
  get_filename_component(anykeep_mobile_qml_alias "${anykeep_mobile_qml_file}" NAME)
  set_source_files_properties("${anykeep_mobile_qml_file}" PROPERTIES QT_RESOURCE_ALIAS
                                                                      "editor/${anykeep_mobile_qml_alias}")
endforeach()
foreach(anykeep_mobile_qml_file IN LISTS anykeep_mobile_editor_component_qml)
  get_filename_component(anykeep_mobile_qml_alias "${anykeep_mobile_qml_file}" NAME)
  set_source_files_properties("${anykeep_mobile_qml_file}" PROPERTIES QT_RESOURCE_ALIAS
                                                                      "editor/components/${anykeep_mobile_qml_alias}")
endforeach()
foreach(anykeep_mobile_qml_file IN LISTS anykeep_mobile_editor_controller_qml)
  get_filename_component(anykeep_mobile_qml_alias "${anykeep_mobile_qml_file}" NAME)
  set_source_files_properties("${anykeep_mobile_qml_file}" PROPERTIES QT_RESOURCE_ALIAS
                                                                      "editor/controllers/${anykeep_mobile_qml_alias}")
endforeach()
foreach(anykeep_mobile_qml_file IN LISTS anykeep_mobile_editor_support_qml)
  get_filename_component(anykeep_mobile_qml_alias "${anykeep_mobile_qml_file}" NAME)
  set_source_files_properties("${anykeep_mobile_qml_file}" PROPERTIES QT_RESOURCE_ALIAS
                                                                      "editor/support/${anykeep_mobile_qml_alias}")
endforeach()
foreach(anykeep_mobile_qml_file IN LISTS anykeep_mobile_editor_block_qml)
  get_filename_component(anykeep_mobile_qml_alias "${anykeep_mobile_qml_file}" NAME)
  set_source_files_properties("${anykeep_mobile_qml_file}" PROPERTIES QT_RESOURCE_ALIAS
                                                                      "editor/blocks/${anykeep_mobile_qml_alias}")
endforeach()
foreach(anykeep_mobile_qml_file IN LISTS anykeep_mobile_reorder_qml)
  get_filename_component(anykeep_mobile_qml_alias "${anykeep_mobile_qml_file}" NAME)
  set_source_files_properties("${anykeep_mobile_qml_file}" PROPERTIES QT_RESOURCE_ALIAS
                                                                      "reorder/${anykeep_mobile_qml_alias}")
endforeach()

qt_add_executable(anykeep_mobile main.cpp)

# The mobile target does not link libanykeep's desktop main.qrc.  Keep every
# fallback used by its image provider in this target as well, under the same
# stable resource paths as the desktop application.
qt_add_resources(anykeep_mobile anykeep_mobile_icon_fallbacks
  PREFIX "/svg"
  BASE "${CMAKE_SOURCE_DIR}/libanykeep/images"
  FILES
    "${CMAKE_SOURCE_DIR}/libanykeep/images/anykeep-symbolic.svg"
    "${CMAKE_SOURCE_DIR}/libanykeep/images/pin.svg")

qt_add_qml_module(
  anykeep_mobile
  URI
  AnyKeep.Mobile
  VERSION
  1.0
  QML_FILES
  AppSettingsPage.qml
  DraftsPage.qml
  Main.qml
  MobileNoteActionBar.qml
  MobileNoteTopBar.qml
  NoteEditorPage.qml
  NotesPage.qml
  PluginSettingsPage.qml
  PluginsPage.qml
  RootPage.qml
  SettingsHubPage.qml
  StorageSettingsPage.qml
  StoragesPage.qml
  ${anykeep_mobile_shared_qml}
  ${anykeep_mobile_shared_impl_qml}
  ${anykeep_mobile_notesmanager_qml}
  ${anykeep_mobile_notelist_qml}
  ${anykeep_mobile_editor_qml}
  ${anykeep_mobile_editor_component_qml}
  ${anykeep_mobile_editor_controller_qml}
  ${anykeep_mobile_editor_support_qml}
  ${anykeep_mobile_editor_block_qml}
  ${anykeep_mobile_reorder_qml}
  SOURCES
  androidkeyboardinsets.cpp
  androidkeyboardinsets.h
  androidplatformservices.cpp
  androidplatformservices.h
  mobileapplication.cpp
  mobileapplication.h
  mobilemediaimporter.cpp
  mobilemediaimporter.h
  mobileeditorplatformbackend.cpp
  mobileeditorplatformbackend.h
  mobilebundledplugins.cpp
  mobilebundledplugins.h)

# Android does not enter the desktop translations/ directory. Embed all existing
# language catalogs directly into the APK, including the mobile-specific strings.
# The translation resource is part of anykeep_mobile, not a separate file that
# Android's package deployment would have to discover and copy.
find_package(Qt6 REQUIRED COMPONENTS LinguistTools)
file(GLOB anykeep_mobile_translation_sources
     "${CMAKE_SOURCE_DIR}/translations/anykeep_*.ts")
if(Qt6LinguistTools_VERSION VERSION_LESS 6.7.0)
  qt_add_translation(anykeep_mobile_qm ${anykeep_mobile_translation_sources})
  qt_add_resources(anykeep_mobile anykeep_mobile_translations
                   PREFIX "/i18n"
                   BASE "${CMAKE_CURRENT_BINARY_DIR}"
                   FILES ${anykeep_mobile_qm})
else()
  qt_add_translations(
    TARGETS anykeep_mobile
    SOURCE_TARGETS anykeep_mobile anykeep_core
    TS_FILES ${anykeep_mobile_translation_sources}
    RESOURCE_PREFIX "/i18n"
    NO_GENERATE_PLURALS_TS_FILE)
endif()

# mobilebundledplugins.cpp includes the concrete plugin entry point headers. Suppress dynamic plugin metadata in this
# target as well as in the bundled static libraries, so AUTOMOC never produces duplicate plugin entry symbols.
target_compile_definitions(anykeep_mobile PRIVATE ANYKEEP_BUNDLED_PLUGIN_BUILD)

if(TARGET anykeep_bundled_punctuation)
  target_compile_definitions(anykeep_mobile PRIVATE ANYKEEP_MOBILE_PUNCTUATION)
  target_link_libraries(anykeep_mobile PRIVATE anykeep_bundled_punctuation)
  if(ANDROID AND ANYKEEP_ORT_LIBRARY MATCHES "\\.so$")
    set_property(TARGET anykeep_mobile APPEND PROPERTY QT_ANDROID_EXTRA_LIBS "${ANYKEEP_ORT_LIBRARY}")
  endif()
endif()
if(TARGET anykeep_bundled_localwhisper)
  target_compile_definitions(anykeep_mobile PRIVATE ANYKEEP_MOBILE_LOCALWHISPER)
  target_link_libraries(anykeep_mobile PRIVATE anykeep_bundled_localwhisper)
endif()

target_include_directories(
  anykeep_mobile
  PRIVATE "${CMAKE_SOURCE_DIR}/plugins"
          "${CMAKE_SOURCE_DIR}/plugins/nextcloud"
          "${CMAKE_SOURCE_DIR}/plugins/gemini"
          "${CMAKE_SOURCE_DIR}/plugins/openaiwhisper"
          "${CMAKE_SOURCE_DIR}/plugins/yandex"
          "${CMAKE_SOURCE_DIR}/plugins/xmpppubsub"
          "${CMAKE_BINARY_DIR}")

target_link_libraries(
  anykeep_mobile
  PRIVATE anykeep_core
          anykeep_bundled_nextcloud
          anykeep_bundled_gemini
          anykeep_bundled_openaiwhisper
          anykeep_bundled_yandex
          Qt6::Core
          Qt6::Gui
          Qt6::Qml
          Qt6::Quick
          Qt6::QuickControls2
          Qt6::Network
          Qt6::Multimedia)

if(anykeep_mobile_xmpp_available)
  target_compile_definitions(anykeep_mobile PRIVATE ANYKEEP_MOBILE_XMPP_AVAILABLE)
  target_link_libraries(anykeep_mobile PRIVATE anykeep_bundled_xmpppubsub)
endif()

if(ANDROID)
  # Qt's Android deployer otherwise ships the QML debugger/inspector/profiler
  # plugins in a Release APK despite the app not exposing QML debugging.
  # Keep runtime platform, TLS, image, SVG and multimedia plugins untouched.
  # Unlike QT_ANDROID_DEPLOYMENT_DEPENDENCIES, this leaves Qt's automatic
  # transitive dependency resolution in place.
  if(CMAKE_BUILD_TYPE STREQUAL "Release")
    qt_import_plugins(anykeep_mobile EXCLUDE_BY_TYPE qmltooling)
  endif()

  # Strip DWARF during the Release link itself. Running llvm-strip on an existing
  # Ninja output makes the linker run again when Qt's APK target is built.
  # Linker-side stripping keeps the dependency graph and APK input consistent.
  target_link_options(anykeep_mobile PRIVATE "$<$<CONFIG:Release>:LINKER:--strip-debug>")

  if(ANYKEEP_ANDROID_FORCE_XMPP_XML_LOG)
    target_compile_definitions(anykeep_mobile PRIVATE ANYKEEP_ANDROID_FORCE_XMPP_XML_LOG)
  endif()
  if(ANYKEEP_STATIC_ANDROID)
    if(NOT TARGET anykeep_bundled_xmpppubsub)
      message(FATAL_ERROR "The static Android build requires Private Notes")
    endif()
    if(NOT ANYKEEP_QCA_IS_BUNDLED)
      target_link_libraries(anykeep_mobile PRIVATE Qca3::Ossl Qca3::CyrusSasl)
    endif()
    # The static packager takes permissions from the deployment settings.
    qt_add_android_permission(anykeep_mobile NAME android.permission.INTERNET)
    qt_add_android_permission(anykeep_mobile NAME android.permission.ACCESS_NETWORK_STATE)
    # Match androiddeployqt's implicit versionCode for the static packager.
    set_property(TARGET anykeep_mobile PROPERTY QT_ANDROID_VERSION_CODE 1)
    target_sources(anykeep_mobile PRIVATE "${QT6_INSTALL_PREFIX}/AndroidJni.cpp")
    qt_import_plugins(anykeep_mobile
      INCLUDE_BY_TYPE platforms Qt6::QAndroidIntegrationPlugin
      INCLUDE_BY_TYPE tls Qt6::QTlsBackendOpenSSLPlugin
      INCLUDE_BY_TYPE multimedia Qt6::QAndroidMediaPlugin Qt6::QFFmpegMediaPlugin)
    target_link_options(anykeep_mobile PRIVATE
      "-Wl,--gc-sections,--icf=safe,--version-script=${QT6_INSTALL_PREFIX}/android.map"
      "-Wl,-Map=${CMAKE_BINARY_DIR}/app.map")
  else()
    include(AndroidOpenSSL)
    anykeep_deploy_android_openssl(anykeep_mobile)
  endif()
  if(COMMAND anykeep_configure_bundled_qca_android_plugins)
    anykeep_configure_bundled_qca_android_plugins(anykeep_mobile)
  endif()
  if(ANYKEEP_INSTALL_PREBUILT_SDK_RUNTIME)
    include(PrebuiltSdkRuntime)
    anykeep_configure_prebuilt_sdk_runtime_target(anykeep_mobile)
  endif()
  target_link_libraries(anykeep_mobile PRIVATE Qt6::CorePrivate)
  qt_add_android_permission(anykeep_mobile NAME android.permission.RECORD_AUDIO)
  set_target_properties(anykeep_mobile PROPERTIES QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android"
                                                  QT_ANDROID_APP_ICON "@mipmap/anykeep")
endif()

set_target_properties(
  anykeep_mobile
  PROPERTIES OUTPUT_NAME anykeep QT_ANDROID_APP_NAME AnyKeep QT_ANDROID_PACKAGE_NAME com.github.ri0n.anykeep
             QT_ANDROID_VERSION_NAME ${ANYKEEP_DISPLAY_VERSION} QT_ANDROID_MIN_SDK_VERSION 28)
