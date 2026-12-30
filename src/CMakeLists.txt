# SPDX-License-Identifier: GPL-3.0-or-later
add_subdirectory(core)
add_subdirectory(plugin)
add_subdirectory(drivers)
add_subdirectory(theme)
add_subdirectory(style)
add_subdirectory(app)
add_subdirectory(ui)

# The OwlSql executable, with its app icon (decision 175; regenerate with tools/make-app-icons.sh).
set(owl_appicon_dir "${CMAKE_SOURCE_DIR}/resources/appicon")
qt_add_executable(owlsql main.cpp)
if(WIN32)
    target_sources(owlsql PRIVATE owlsql.rc)
elseif(APPLE)
    set(owl_icns "${owl_appicon_dir}/owlsql.icns")
    set_source_files_properties("${owl_icns}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(owlsql PRIVATE "${owl_icns}")
    set_target_properties(owlsql PROPERTIES MACOSX_BUNDLE_ICON_FILE owlsql.icns)
endif()

target_link_libraries(owlsql PRIVATE
    Owl::Core
    owlsql_theme
    owlsql_themeplugin
    owlsql_styleplugin
    owlsql_app
    owlsql_appplugin
    owlsql_uiplugin
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2)

owl_set_target_options(owlsql)
owl_copy_core_dll(owlsql)

set_target_properties(owlsql PROPERTIES
    OUTPUT_NAME owlsql
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_GUI_IDENTIFIER org.owlsql.OwlSql
    MACOSX_BUNDLE_BUNDLE_NAME OwlSql
    # The build number, and MAJOR.MINOR.PATCH (cmake/OwlVersion.cmake).
    MACOSX_BUNDLE_BUNDLE_VERSION ${OWL_BUILD_NUMBER_VALUE}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${OWL_VERSION_CORE})

include(GNUInstallDirs)
install(TARGETS owlsql
    BUNDLE DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# Qt's libraries, plugins and QML modules next to it, with qt.conf and an $ORIGIN rpath
# (specs/releases.md §4). Linux; the Windows and macOS builds come with their signed builds.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    qt_generate_deploy_qml_app_script(
        TARGET owlsql
        OUTPUT_SCRIPT owl_deploy_script
        NO_TRANSLATIONS
        # Plugins OwlSql never loads: sensors, positioning, multimedia, 3D, help, designer,
        # language servers, embedded platforms, vector images (Lottie).
        EXCLUDE_PLUGIN_TYPES qmllint qmlls qmltooling designer help sensors position geoservices
            multimedia texttospeech canbus scxmldatamodel assetimporters geometryloaders renderers
            renderplugins sceneparsers webview wayland-graphics-integration-server
            egldeviceintegrations generic vectorimageformats
        # Of the SQL drivers only SQLite (owlsql.db, history.db; the database drivers are
        # OwlSql's own); of the image formats the common ones (PDF's would bring Qt Pdf); of the
        # platforms X11 and Wayland; no virtual keyboard.
        EXCLUDE_PLUGINS qsqlibase qsqlmimer qsqlmysql qsqloci qsqlodbc qsqlpsql qpdf qpsd qheif
            qicns qtga qtiff qwbmp qeglfs qlinuxfb qminimal qminimalegl qoffscreen qvnc
            qvkkhrdisplay qtvirtualkeyboardplugin
        INCLUDE_PLUGINS qwayland)
    install(SCRIPT "${owl_deploy_script}")
    # The Qt Quick Controls styles OwlSql doesn't use (it has its own, on Templates; Basic
    # stays as Controls' fallback): qmlimportscanner lists them all with QtQuick.Controls.
    install(CODE [[
        set(root "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}")
        foreach(style FluentWinUI3 Fusion Imagine Material Universal)
            file(REMOVE_RECURSE "${root}/qml/QtQuick/Controls/${style}")
            file(GLOB libs "${root}/lib/libQt6QuickControls2${style}*")
            file(REMOVE ${libs})
        endforeach()
        message(STATUS "Removed the unused Qt Quick Controls styles")
    ]])
endif()

# Linux desktop integration: launcher entry, AppStream metadata and hicolor theme icons, under
# the prefix's share/. The .deb and .rpm move them to /usr/share (packaging/linux/cpack-linux.cmake).
if(UNIX AND NOT APPLE)
    install(FILES "${owl_appicon_dir}/org.owlsql.OwlSql.desktop"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES "${owl_appicon_dir}/org.owlsql.OwlSql.metainfo.xml"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
    foreach(size 16 24 32 48 64 128 256 512)
        install(FILES "${owl_appicon_dir}/png/owlsql-${size}.png"
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps
            RENAME org.owlsql.OwlSql.png)
    endforeach()
    install(FILES "${CMAKE_SOURCE_DIR}/resources/logo/owlsql-app.svg"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
        RENAME org.owlsql.OwlSql.svg)
endif()
