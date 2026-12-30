cmake_minimum_required(VERSION 3.22.0)
include(AnyKeepMacro)
project(
  libanykeep
  VERSION ${ANYKEEP_VERSION}
  LANGUAGES CXX)

if(NOT DEFINED ANYKEEP_ABI_VERSION)
  set(ANYKEEP_ABI_VERSION 5)
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

file(GLOB libanykeep_SRCS CONFIGURE_DEPENDS "./*.cpp")
file(GLOB libanykeep_HDRS CONFIGURE_DEPENDS "./*.h")
file(GLOB libanykeep_UIS CONFIGURE_DEPENDS "./*.ui")
set(libanykeep_PRIVATE_HDRS
    "${CMAKE_CURRENT_SOURCE_DIR}/notedocumenthistory.h" "${CMAKE_CURRENT_SOURCE_DIR}/ptffolderindex.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/localkeyrecoverypolicy.h" "${CMAKE_CURRENT_SOURCE_DIR}/keychainservice.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/storeupdatebackend_win.h" "${CMAKE_CURRENT_SOURCE_DIR}/updatecontroller.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/updatesessionmanager.h")
list(APPEND libanykeep_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/iconutils.cpp")
list(APPEND libanykeep_HDRS "${CMAKE_CURRENT_SOURCE_DIR}/iconutils.h")
list(REMOVE_DUPLICATES libanykeep_SRCS)
list(REMOVE_DUPLICATES libanykeep_HDRS)
list(FILTER libanykeep_HDRS EXCLUDE REGEX "/notedocumenthistory\\.h$")
list(FILTER libanykeep_HDRS EXCLUDE REGEX "/notespellcheckpreferences\\.h$")
list(FILTER libanykeep_HDRS EXCLUDE REGEX "/localkeyrecoverypolicy\\.h$")
list(FILTER libanykeep_HDRS EXCLUDE REGEX "/keychainservice\\.h$")
list(FILTER libanykeep_HDRS EXCLUDE REGEX "/ptffolderindex\\.h$")
list(FILTER libanykeep_HDRS EXCLUDE REGEX "/storeupdatebackend_win\\.h$")
list(FILTER libanykeep_HDRS EXCLUDE REGEX "/updatecontroller\\.h$")
list(FILTER libanykeep_HDRS EXCLUDE REGEX "/updatesessionmanager\\.h$")
list(REMOVE_ITEM libanykeep_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/freedesktopnotifier.cpp")
list(REMOVE_ITEM libanykeep_HDRS "${CMAKE_CURRENT_SOURCE_DIR}/freedesktopnotifier.h")
list(REMOVE_ITEM libanykeep_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/anykeepdbus.cpp")
list(REMOVE_ITEM libanykeep_HDRS "${CMAKE_CURRENT_SOURCE_DIR}/anykeepdbus.h")

# Self-updating is a Windows versioned-installation feature. Linux builds are updated by the distribution package
# manager and must not link its client.
if(NOT WIN32)
  list(REMOVE_ITEM libanykeep_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/storeupdatebackend_win.cpp"
       "${CMAKE_CURRENT_SOURCE_DIR}/./storeupdatebackend_win.cpp" "./storeupdatebackend_win.cpp"
       "storeupdatebackend_win.cpp")
  list(REMOVE_ITEM libanykeep_PRIVATE_HDRS "${CMAKE_CURRENT_SOURCE_DIR}/storeupdatebackend_win.h")
  list(REMOVE_ITEM libanykeep_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/updatecontroller.cpp"
       "${CMAKE_CURRENT_SOURCE_DIR}/./updatecontroller.cpp" "./updatecontroller.cpp" "updatecontroller.cpp")
  list(REMOVE_ITEM libanykeep_PRIVATE_HDRS "${CMAKE_CURRENT_SOURCE_DIR}/updatecontroller.h")
  list(REMOVE_ITEM libanykeep_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/updatesessionmanager.cpp"
       "${CMAKE_CURRENT_SOURCE_DIR}/./updatesessionmanager.cpp" "./updatesessionmanager.cpp"
       "updatesessionmanager.cpp")
  list(REMOVE_ITEM libanykeep_PRIVATE_HDRS "${CMAKE_CURRENT_SOURCE_DIR}/updatesessionmanager.h")
endif()

if(UNIXLIKE)
  list(APPEND libanykeep_SRCS freedesktopnotifier.cpp)
  list(APPEND libanykeep_HDRS freedesktopnotifier.h)
endif()

find_package(
  Qt6
  COMPONENTS DBus
  QUIET)
if(TARGET Qt6::DBus)
  list(APPEND libanykeep_SRCS anykeepdbus.cpp)
  list(APPEND libanykeep_HDRS anykeepdbus.h)
endif()
find_package(
  Qt6
  COMPONENTS Multimedia
  QUIET)
if(NOT ANYKEEP_QCA_TARGET)
  message(FATAL_ERROR "libanykeep requires QCA to be selected by the top-level AnyKeep CMakeLists.txt")
endif()
if(NOT TARGET ${ANYKEEP_QCA_TARGET})
  message(FATAL_ERROR "libanykeep cannot see the selected QCA target: ${ANYKEEP_QCA_TARGET}")
endif()
if(NOT TARGET Qt6Keychain::Qt6Keychain)
  find_package(Qt6Keychain REQUIRED)
endif()

# Linux uses the system package, Windows and Android use Conan; macOS CI supplies a static SDK.
if(NOT TARGET LibArchive::LibArchive)
  find_package(LibArchive REQUIRED)
endif()
if((ANDROID AND NOT ANYKEEP_USE_CONAN) OR (APPLE AND LibArchive_LIBRARY MATCHES "[.]a$"))
  # FindLibArchive's imported target does not carry dependencies of a static SDK.
  find_package(ZLIB REQUIRED)
  if(APPLE)
    find_package(Iconv REQUIRED)
  endif()
endif()

set(anykeep_CORE_SRCS
    audioattachmentrecorder.cpp
    medialistmodel.cpp
    mediaviewer.cpp
    mediaplaybackcontroller.cpp
    mediaplaybacksession.cpp
    videothumbnailgenerator.cpp
    mediarangeservice.cpp
    mediasyncservice.cpp
    mediasynccontroller.cpp
    mediasource.cpp
    mediastream.cpp
    mediapartialchunkcache.cpp
    mediagarbagecollector.cpp
    mediachunkscheduler.cpp
    mediachunkwire.cpp
    mediachunkwirestream.cpp
    bundledpluginregistry.cpp
    conflictresolver.cpp
    corestorageregistry.cpp
    dialogservice.cpp
    editorcursorcontroller.cpp
    editorplatformbackend.cpp
    drafts/core.cpp
    drafts/publication.cpp
    drafts/sessions.cpp
    drafts/transfer.cpp
    filedraftstore.cpp
    filefoldercatalogstore.cpp
    filenoterulestore.cpp
    fileremotecachestore.cpp
    filestorage.cpp
    folders/assignments.cpp
    folders/core.cpp
    folders/reconciliation.cpp
    folders/tree.cpp
    foldercatalogmanager.cpp
    foldernotesmodel.cpp
    folderoperationscontroller.cpp
    iconutils.cpp
    localdatakeystore.cpp
    keychainservice.cpp
    localmediaimageprovider.cpp
    localmediastore.cpp
    mediareference.cpp
    note.cpp
    noteblockmodel/core.cpp
    noteblockmodel/fragments.cpp
    noteblockmodel/lists.cpp
    noteblockmodel/markdown.cpp
    noteblockmodel/private.h
    noteblockmodel/search.cpp
    noteblockmodel/structure.cpp
    noteblockmodel/tables_media.cpp
    notedata.cpp
    notedocumenthistory.cpp
    notehighlighter.cpp
    noteeditor.cpp
    notetitleresolver.cpp
    editor/clipboard.cpp
    editor/fragment_transfer.cpp
    editor/inline_formatting.cpp
    notefragment.cpp
    notefragmentmediatransfer.cpp
    notemanager.cpp
    noterule.cpp
    noteruleapplicationcontroller.cpp
    noterulemanager.cpp
    notesindex.cpp
    notesmodel.cpp
    notessearchmodel.cpp
    operations/core.cpp
    operations/metadata.cpp
    operations/transfer.cpp
    workspace/core.cpp
    workspace/folders.cpp
    workspace/metadata.cpp
    workspace/notes.cpp
    workspace/transfer.cpp
    pluginhost.cpp
    pluginiconimageprovider.cpp
    pluginlistmodel.cpp
    recentnotesmodel.cpp
    rulescontroller.cpp
    notestorage.cpp
    notetagline.cpp
    notetransfercontroller.cpp
    portablebackup.cpp
    portablebackupinspection.cpp
    protectedbackup.cpp
    portablebackuparchive.cpp
    portablebackuprestore.cpp
    backupsnapshotjob.cpp
    backupexportjob.cpp
    backupcontroller.cpp
    backupstaging.cpp
    backupdocument.cpp
    backuprestorepreviewjob.cpp
    backuprestorejob.cpp
    ptfstorage.cpp
    ptffolderindex.cpp
    qcainitializer.cpp
    secureenvelope.cpp
    securekeystore.cpp
    speechaudiorecorder.cpp
    speechrecognitioncontroller.cpp
    spellcheckprovider.cpp
    settingscontroller.cpp
    storageiconimageprovider.cpp
    themediconimageprovider.cpp
    storagejob.cpp
    storageprioritymodel.cpp
    utils.cpp
    notewindowgeometrystore.cpp
    windowgeometryutils.cpp)
set(anykeep_CORE_HDRS
    operations/controller.h
    activitylog.h
    audioattachmentrecorder.h
    medialistmodel.h
    mediaviewer.h
    mediaplaybackcontroller.h
    mediaplaybacksession.h
    videothumbnailgenerator.h
    mediarangeservice.h
    mediasyncservice.h
    mediasynccontroller.h
    mediasource.h
    mediastream.h
    mediapartialchunkcache.h
    mediagarbagecollector.h
    mediachunkscheduler.h
    mediachunkwire.h
    mediachunkwirestream.h
    bundledplugininterface.h
    bundledpluginregistry.h
    conflictresolver.h
    corestorageregistry.h
    dialogservice.h
    editorcursorcontroller.h
    editorplatformbackend.h
    draftmanager.h
    draftstore.h
    filedraftstore.h
    filefoldercatalogstore.h
    filenoterulestore.h
    fileremotecachestore.h
    filestorage.h
    foldercatalog.h
    foldercatalogmanager.h
    foldernotesmodel.h
    folderoperationscontroller.h
    localdatakeystore.h
    localmediaimageprovider.h
    localmediastore.h
    highlighterext.h
    mediareference.h
    note.h
    noteblockmodel.h
    notedata.h
    noteeditor.h
    notespellcheckpreferences.h
    notetitleresolver.h
    notepresentationorder.h
    notehighlighter.h
    noterule.h
    noteruleapplicationcontroller.h
    noterulemanager.h
    notefragment.h
    notefragmentmediatransfer.h
    notemanager.h
    notesindex.h
    notesmodel.h
    notessearchmodel.h
    notesworkspacecontroller.h
    pluginhost.h
    pluginhostinterface.h
    pluginiconimageprovider.h
    pluginlistmodel.h
    pluginlistsource.h
    recentnotesmodel.h
    rulescontroller.h
    notestorage.h
    notetagline.h
    notetransfercontroller.h
    portablebackup.h
    protectedbackup.h
    portablebackuparchive.h
    portablebackuprestore.h
    backupsnapshotjob.h
    backupexportjob.h
    backupcontroller.h
    backupstaging.h
    backupdocument.h
    backuprestorepreviewjob.h
    backuprestorejob.h
    ptfstorage.h
    ptffolderindex.h
    qcainitializer.h
    remotecachestore.h
    secureenvelope.h
    securekeystore.h
    settingscontroller.h
    settingsproviderinterface.h
    speechaudiorecorder.h
    speechrecognitioncontroller.h
    speechrecognitionprovider.h
    spellcheckprovider.h
    storageiconimageprovider.h
    themediconimageprovider.h
    storagejob.h
    storageprioritymodel.h
    utils.h
    notewindowgeometrystore.h
    windowgeometryutils.h)
set(anykeep_CORE_UIS)

set(anykeep_PUBLIC_HDRS ${libanykeep_HDRS})
foreach(core_source IN LISTS anykeep_CORE_SRCS anykeep_CORE_UIS)
  list(REMOVE_ITEM libanykeep_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/${core_source}" "${core_source}")
  list(REMOVE_ITEM libanykeep_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/./${core_source}" "./${core_source}")
  list(REMOVE_ITEM libanykeep_UIS "${CMAKE_CURRENT_SOURCE_DIR}/${core_source}" "${core_source}")
  list(REMOVE_ITEM libanykeep_UIS "${CMAKE_CURRENT_SOURCE_DIR}/./${core_source}" "./${core_source}")
endforeach()
foreach(core_header IN LISTS anykeep_CORE_HDRS)
  list(REMOVE_ITEM libanykeep_HDRS "${CMAKE_CURRENT_SOURCE_DIR}/${core_header}" "${core_header}")
  list(REMOVE_ITEM libanykeep_HDRS "${CMAKE_CURRENT_SOURCE_DIR}/./${core_header}" "./${core_header}")
endforeach()

include(GenerateExportHeader)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN 1)
add_library(anykeep_core OBJECT core.qrc ${anykeep_CORE_HDRS} ${anykeep_CORE_SRCS} ${anykeep_CORE_UIS})
target_include_directories(anykeep_core PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../plugins" "${CMAKE_BINARY_DIR}")
target_include_directories(
  anykeep_core PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}> $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}>
                      $<INSTALL_INTERFACE:include/anykeep> # <prefix>/include/qnote
)
set_target_properties(anykeep_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(anykeep_core PUBLIC Qt6::Core Qt6::Gui Qt6::Quick Qt6::Qml Qt6::Svg)
target_link_libraries(anykeep_core PRIVATE ${ANYKEEP_QCA_TARGET} QSourceHighlite::QSourceHighlite)
target_link_libraries(anykeep_core PRIVATE Qt6Keychain::Qt6Keychain Qt6::Network LibArchive::LibArchive)
if((ANDROID AND NOT ANYKEEP_USE_CONAN) OR (APPLE AND LibArchive_LIBRARY MATCHES "[.]a$"))
  target_link_libraries(anykeep_core PRIVATE ZLIB::ZLIB)
  if(APPLE)
    target_link_libraries(anykeep_core PRIVATE Iconv::Iconv)
  endif()
endif()
if(WIN32)
  target_compile_definitions(anykeep_core PRIVATE NOMINMAX)
endif()
if(TARGET Qt6::Multimedia)
  target_link_libraries(anykeep_core PUBLIC Qt6::Multimedia)
  target_compile_definitions(anykeep_core PUBLIC ANYKEEP_MULTIMEDIA_AVAILABLE)
endif()
foreach(anykeep_core_dependency anykeep_bundled_qca anykeep_bundled_qtkeychain anykeep_bundled_qsourcehighlite)
  if(TARGET ${anykeep_core_dependency})
    add_dependencies(anykeep_core ${anykeep_core_dependency})
  endif()
endforeach()

if(ANYKEEP_CORE_ONLY)
  generate_export_header(anykeep_core BASE_NAME anykeep)
  set(anykeep_lib
      anykeep_core
      PARENT_SCOPE)
  return()
endif()

# Sources compiled in the OBJECT library become part of the anykeep shared library, so they must see the same export
# define as sources compiled directly by that final target.
target_compile_definitions(anykeep_core PRIVATE anykeep_EXPORTS)

add_library(anykeep SHARED ${libanykeep_HDRS} ${libanykeep_PRIVATE_HDRS} ${libanykeep_SRCS} ${libanykeep_UIS}
                           $<TARGET_OBJECTS:anykeep_core> main.qrc)
generate_export_header(anykeep)
target_sources(anykeep PRIVATE desktop/printservice.cpp desktop/printservice.h desktop/traybackend.h)
if(APPLE)
  # Use the osxcross/native C++ driver for Objective-C++ sources as well.
  set_source_files_properties(desktop/printservice_mac.mm desktop/traybackend_mac.mm PROPERTIES LANGUAGE CXX COMPILE_OPTIONS "-x;objective-c++")
  target_sources(anykeep PRIVATE desktop/printservice_mac.mm desktop/traybackend_mac.mm)
  target_link_libraries(anykeep PRIVATE "-framework AppKit" "-framework PDFKit" "-framework UserNotifications")
elseif(WIN32)
  target_sources(anykeep PRIVATE desktop/printservice_win.cpp desktop/traybackend_win.cpp)
  target_link_libraries(anykeep PRIVATE comdlg32 gdi32 shell32)
else()
  target_sources(anykeep PRIVATE desktop/traybackend_unix.cpp)
  if(ANYKEEP_ENABLE_X11)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(ANYKEEP_XCB REQUIRED IMPORTED_TARGET xcb)
    target_link_libraries(anykeep PRIVATE PkgConfig::ANYKEEP_XCB)
    target_compile_definitions(anykeep PRIVATE ANYKEEP_TRAY_XCB)
  endif()
endif()

set(anykeep_lib
    anykeep
    PARENT_SCOPE)

target_include_directories(anykeep PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../plugins" "${CMAKE_BINARY_DIR}")
target_include_directories(
  anykeep PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}> $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}>
                 $<INSTALL_INTERFACE:include/anykeep> # <prefix>/include/qnote
)

set_target_properties(anykeep PROPERTIES VERSION ${ANYKEEP_VERSION} SOVERSION ${ANYKEEP_ABI_VERSION})
if(UNIX AND NOT APPLE AND ANYKEEP_QCA_IS_BUNDLED AND ANYKEEP_BUNDLED_QCA_SHARED)
  # The bundled QCA has the same SONAME as the system library, so it lives in
  # a private directory. Resolve it only for libanykeep and its dependants.
  set_property(TARGET anykeep APPEND PROPERTY INSTALL_RPATH "$ORIGIN/${APP_NAME}")
  target_compile_definitions(
    anykeep_core
    PRIVATE ANYKEEP_QCA_PLUGIN_PATH="${CMAKE_INSTALL_FULL_LIBDIR}/${APP_NAME}/qca3-qt6")
endif()
if(APPLE)
  # Mach-O encodes the minor and patch components of LC_ID_DYLIB versions in 8 bits each. ANYKEEP_VERSION uses an
  # ever-increasing build number as its patch component, so values such as 3.2.346 are truncated by ld. Keep the
  # package/file version unchanged and use a representable dylib implementation version; ABI compatibility is still
  # governed by SOVERSION.
  set_target_properties(anykeep PROPERTIES MACHO_COMPATIBILITY_VERSION "${ANYKEEP_ABI_VERSION}.0.0"
                                           MACHO_CURRENT_VERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.0")
endif()
if(WIN32)
  set_target_properties(anykeep PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${EXECUTABLE_OUTPUT_PATH}")
else()
  set_target_properties(anykeep PROPERTIES PUBLIC_HEADER
                                           "${anykeep_PUBLIC_HDRS};${PROJECT_BINARY_DIR}/anykeep_export.h")
endif()
target_link_libraries(anykeep PUBLIC anykeep_core Qt6::Core Qt6::Gui)
target_link_libraries(anykeep PRIVATE Qt6::Network Qt6::Quick Qt6::Qml Qt6::QuickControls2)
target_link_libraries(anykeep PRIVATE ${ANYKEEP_QCA_TARGET})
if(TARGET Qt6::DBus)
  target_link_libraries(anykeep PUBLIC Qt6::DBus)
  target_compile_definitions(anykeep PUBLIC ANYKEEP_DBUS_AVAILABLE)
endif()
if(TARGET Qt6::Multimedia)
  target_link_libraries(anykeep PUBLIC Qt6::Multimedia)
  target_compile_definitions(anykeep PUBLIC ANYKEEP_MULTIMEDIA_AVAILABLE)
endif()
if(APPLE)
  target_link_libraries(anykeep PUBLIC "-framework CoreFoundation" "-framework Carbon")
endif()

if(WIN32)
  target_compile_definitions(anykeep PRIVATE NOMINMAX)

  # Windows.Services.Store is projected through C++/WinRT and implemented by the Windows Runtime umbrella import
  # library.
  target_link_libraries(anykeep PRIVATE windowsapp)

  # Install only the DLL for Windows
  install(TARGETS anykeep RUNTIME DESTINATION "." COMPONENT Libraries)
  windeployqt(anykeep)
else()
  install(
    TARGETS anykeep
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            COMPONENT Libraries
            NAMELINK_COMPONENT Development
    PUBLIC_HEADER DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/anykeep" COMPONENT Development)
endif()
