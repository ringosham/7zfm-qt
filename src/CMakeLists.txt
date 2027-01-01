find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets DBus Network Test)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
file(GLOB UI_SOURCES CONFIGURE_DEPENDS ui/*.cpp ui/*.h)
add_executable(7zfm-qt main.cpp ${UI_SOURCES} ${PROJECT_SOURCE_DIR}/data/7zfm-qt.qrc)
target_compile_options(7zfm-qt PRIVATE ${WIN32_COMPAT_INCLUDE})
target_compile_definitions(7zfm-qt PRIVATE Z7QT_VERSION="${PROJECT_VERSION}")
target_include_directories(7zfm-qt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ui)
# 7zcore listed directly: object files only reach targets that link them
# directly, and every format/codec object must be linked (static registration).
target_link_libraries(7zfm-qt PRIVATE w32ui fmlogic 7zcore Qt6::Widgets Qt6::DBus Qt6::Network Qt6::Test)
find_package(PkgConfig REQUIRED)
# files dragged out of an archive (ui/DragFolder.cpp)
pkg_check_modules(FUSE3 REQUIRED IMPORTED_TARGET fuse3>=3.12)
target_link_libraries(7zfm-qt PRIVATE PkgConfig::FUSE3)
# whether a display can be reached (main.cpp)
pkg_check_modules(XCB IMPORTED_TARGET xcb)
if(XCB_FOUND)
  target_link_libraries(7zfm-qt PRIVATE PkgConfig::XCB)
  target_compile_definitions(7zfm-qt PRIVATE Z7QT_HAVE_XCB)
endif()
include(GNUInstallDirs)
install(TARGETS 7zfm-qt RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES ${PROJECT_SOURCE_DIR}/data/7zfm-qt.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
# 7-Zip's language files (data/lang/README.md)
file(GLOB Z7QT_LANG_FILES ${PROJECT_SOURCE_DIR}/data/lang/*.txt)
install(FILES ${Z7QT_LANG_FILES} ${PROJECT_SOURCE_DIR}/data/lang/en.ttt
  DESTINATION ${CMAKE_INSTALL_DATADIR}/7zfm-qt/lang)
# and 7zfm-qt's own strings in each language (data/lang/7zfm-qt)
file(GLOB Z7QT_LANG_OWN_FILES ${PROJECT_SOURCE_DIR}/data/lang/7zfm-qt/*.txt)
install(FILES ${Z7QT_LANG_OWN_FILES} ${PROJECT_SOURCE_DIR}/data/lang/7zfm-qt/en.ttt
  DESTINATION ${CMAKE_INSTALL_DATADIR}/7zfm-qt/lang/7zfm-qt)
foreach(size 16 32 48 256)
  install(FILES ${PROJECT_SOURCE_DIR}/data/icons/${size}.png
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps RENAME 7zfm-qt.png)
endforeach()
install(FILES ${PROJECT_SOURCE_DIR}/data/icons/7zfm-qt.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)

# the .desktop file and the file managers' context-menu entries
# (tools/gen-menus.py), named in every language of data/lang; the entries
# run the command-line modes of ui/ShellCommand.cpp
set(MENUS_DIR ${CMAKE_CURRENT_BINARY_DIR}/menus)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${PROJECT_SOURCE_DIR}/tools/gen-menus.py ${PROJECT_SOURCE_DIR}/data/7zfm-qt.desktop
  ${Z7QT_LANG_FILES} ${PROJECT_SOURCE_DIR}/data/lang/en.ttt
  ${Z7QT_LANG_OWN_FILES} ${PROJECT_SOURCE_DIR}/data/lang/7zfm-qt/en.ttt)
file(REMOVE_RECURSE ${MENUS_DIR})
execute_process(COMMAND ${Python3_EXECUTABLE} -I ${PROJECT_SOURCE_DIR}/tools/gen-menus.py
  ${PROJECT_SOURCE_DIR}/data/7zfm-qt.desktop ${PROJECT_SOURCE_DIR}/data/lang ${MENUS_DIR}
  COMMAND_ERROR_IS_FATAL ANY)
install(FILES ${MENUS_DIR}/applications/7zfm-qt.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
option(INSTALL_FILE_MANAGER_MENUS "Install context-menu entries for Dolphin, Nemo, PCManFM-Qt, Caja and Thunar" ON)
if(INSTALL_FILE_MANAGER_MENUS)
  install(DIRECTORY ${MENUS_DIR}/kio/ DESTINATION ${CMAKE_INSTALL_DATADIR}/kio/servicemenus)
  install(DIRECTORY ${MENUS_DIR}/nemo/ DESTINATION ${CMAKE_INSTALL_DATADIR}/nemo/actions)
  install(DIRECTORY ${MENUS_DIR}/fma/ DESTINATION ${CMAKE_INSTALL_DATADIR}/file-manager/actions)
  # thunar-archive-plugin looks in its libexec directory (/usr/libexec on
  # Debian and Fedora; Arch's PKGBUILD passes /usr/lib/xfce4)
  set(THUNAR_ARCHIVE_PLUGIN_DIR ${CMAKE_INSTALL_FULL_LIBEXECDIR}/thunar-archive-plugin
    CACHE PATH "thunar-archive-plugin's directory for .tap scripts")
  install(PROGRAMS ${PROJECT_SOURCE_DIR}/data/menus/7zfm-qt.tap DESTINATION ${THUNAR_ARCHIVE_PLUGIN_DIR})
endif()
