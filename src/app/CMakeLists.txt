# SPDX-License-Identifier: GPL-3.0-or-later
# QML module OwlSql.App — C++ application layer exposed to QML (commands, later sessions,
# workspace, settings...). See docs/architecture.md.

qt_add_library(owlsql_app STATIC)

qt_add_qml_module(owlsql_app
    URI OwlSql.App
    VERSION 1.0
    SOURCES
        appcontext.h appcontext.cpp
        appinfo.h appinfo.cpp
        appdatabase.h appdatabase.cpp
        bufferstore.h bufferstore.cpp
        codehighlighter.h codehighlighter.cpp
        jsontreemodel.h jsontreemodel.cpp
        binaryvalue.h binaryvalue.cpp
        apppaths.h apppaths.cpp
        commandregistry.h commandregistry.cpp
        pluginmanager.h pluginmanager.cpp
        importers/connectionimporter.h importers/connectionimporter.cpp
        importers/builtinimporters.h importers/builtinimporters.cpp
        importers/dbeaverimporter.h importers/dbeaverimporter.cpp
        importers/heidisqlimporter.h importers/heidisqlimporter.cpp
        importers/pgadminimporter.h importers/pgadminimporter.cpp
        importers/workbenchimporter.h importers/workbenchimporter.cpp
        objectaction.h objectaction.cpp
        objecteditor.h objecteditor.cpp
        objectsearch.h objectsearch.cpp
        palettemodel.h palettemodel.cpp
        editorcontroller.h editorcontroller.cpp
        sqlcompleter.h sqlcompleter.cpp
        completionsource.h completionsource.cpp
        databasesearch.h databasesearch.cpp
        ddlrun.h ddlrun.cpp
        export/exportwriter.h export/exportwriter.cpp
        export/dataexport.h export/dataexport.cpp
        import/csvreader.h import/csvreader.cpp
        import/csvimport.h import/csvimport.cpp
        editorhighlighter.h editorhighlighter.cpp
        historymodel.h historymodel.cpp
        historystore.h historystore.cpp
        keybindings.h keybindings.cpp
        logmodel.h logmodel.cpp
        objecttree.h objecttree.cpp
        objecttreemodel.h objecttreemodel.cpp
        queryrunner.h queryrunner.cpp
        resultediting.h resultediting.cpp
        resultmodel.h resultmodel.cpp
        secretstore.h secretstore.cpp
        session.h session.cpp
        sessionimport.h sessionimport.cpp
        sessioninfo.h sessioninfo.cpp
        sessionlistmodel.h sessionlistmodel.cpp
        sessionmanager.h sessionmanager.cpp
        sessionstore.h sessionstore.cpp
        settings.h settings.cpp
        snippetstore.h snippetstore.cpp
        sshconfig.h sshconfig.cpp
        sshtunnel.h sshtunnel.cpp
        singleinstance.h singleinstance.cpp
        tablebrowser.h tablebrowser.cpp
        tablestructure.h tablestructure.cpp
        uistate.h uistate.cpp
        watchedfile.h watchedfile.cpp
    QML_FILES
        qml/CommandAction.qml
)

file(GLOB owl_migrations CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/migrations/owlsql/*.sql"
    "${CMAKE_CURRENT_SOURCE_DIR}/migrations/history/*.sql")
qt_add_resources(owlsql_app "owlsql_app_migrations"
    PREFIX "/owlsql"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}"
    FILES ${owl_migrations})

target_include_directories(owlsql_app PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# QML elements in subdirectories: the generated type registrations include them by file name.
target_include_directories(owlsql_app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/export"
                                              "${CMAKE_CURRENT_SOURCE_DIR}/import")
target_link_libraries(owlsql_app
    PUBLIC Qt6::Gui Qt6::Qml Qt6::Sql Owl::Core Owl::Plugin
    PRIVATE Qt6::Network Qt6::Quick Qt6::QuickControls2 owlsql_theme Qt6Keychain::Qt6Keychain
        KF6::SyntaxHighlighting OpenSSL::Crypto ssh)
owl_set_target_options(owlsql_app)
