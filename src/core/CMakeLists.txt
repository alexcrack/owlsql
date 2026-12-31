# SPDX-License-Identifier: GPL-3.0-or-later
# OwlCore: GUI-free core library (driver API, catalog, dialects...). QtCore only. A shared library
# (specs/plugins.md §2): the app, the drivers and feature plugins use one copy, and a closed plugin
# may link it but not contain it (decision 267).

include(GNUInstallDirs)

# The version from git (cmake/OwlVersion.cmake): a generated source, so a new commit rebuilds only it.
configure_file(src/version.cpp.in "${CMAKE_CURRENT_BINARY_DIR}/src/version.cpp" @ONLY)

qt_add_library(owlcore SHARED
    include/owl/core/version.h
    include/owl/core/value.h
    include/owl/core/resultset.h
    include/owl/core/dberror.h
    include/owl/core/result.h
    include/owl/core/driver.h
    include/owl/core/catalog.h
    include/owl/core/connectionform.h
    include/owl/core/formbuilder.h
    include/owl/core/catalogsupport.h
    include/owl/core/catalogcache.h
    include/owl/core/dialect.h
    include/owl/core/sqltokenizer.h
    include/owl/core/fuzzymatch.h
    include/owl/core/completion.h
    include/owl/core/driverregistry.h
    include/owl/core/queryjob.h
    include/owl/core/connectionworker.h
    src/cborutil.h
    src/version.cpp.in
    "${CMAKE_CURRENT_BINARY_DIR}/src/version.cpp"
    src/value.cpp
    src/resultset.cpp
    src/dberror.cpp
    src/driver.cpp
    src/driverregistry.cpp
    src/catalog.cpp
    src/connectionform.cpp
    src/formbuilder.cpp
    src/catalogsupport.cpp
    src/catalogcache.cpp
    src/dialect.cpp
    src/sqltokenizer.cpp
    src/fuzzymatch.cpp
    src/completion.cpp
    src/queryjob.cpp
    src/connectionworker.cpp
)
add_library(Owl::Core ALIAS owlcore)

# Installed with the plugin SDK (cmake/OwlSdk.cmake), which carries tl-expected's header itself.
target_include_directories(owlcore PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")

target_link_libraries(owlcore PUBLIC Qt6::Core "$<BUILD_INTERFACE:tl::expected>")
owl_set_target_options(owlcore)

# Windows: every function is exported (on Linux and macOS they are by default); classes with
# static data that other modules use (Q_OBJECT's staticMetaObject) are marked OWL_CORE_EXPORT,
# from the generated owl/core/owlcore_export.h, since data can't be imported without it.
include(GenerateExportHeader)
generate_export_header(owlcore
    BASE_NAME owl_core
    EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/include/owl/core/owlcore_export.h")
set_target_properties(owlcore PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)

# Linux: next to Qt's libraries in <prefix>/lib, where bin/owlsql's $ORIGIN/../lib run path and the
# drivers' (src/drivers/CMakeLists.txt) find it.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    install(TARGETS owlcore LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()

# owl_copy_core_dll(<executable>): Windows finds DLLs next to the executable, so owlcore.dll is
# copied there after each build (the app, the tests).
function(owl_copy_core_dll target)
    if(WIN32)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_FILE:owlcore> $<TARGET_FILE_DIR:${target}>
            VERBATIM)
    endif()
endfunction()
