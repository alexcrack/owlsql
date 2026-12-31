# SPDX-License-Identifier: GPL-3.0-or-later
# The plugin SDK (specs/plugins.md §5, decision 281): what a closed feature plugin builds against,
# without OwlSql's sources. The install component `sdk`, left out of the app's install and
# packages (EXCLUDE_FROM_ALL), and the target `sdk`, which installs it into <build>/sdk and packs
# OwlSql-SDK-<version>-<build>-linux-x86_64.tar.gz (released next to the packages).
#
#   include/owl/plugin/   the feature plugin interface
#   include/owl/core/     the OwlCore headers it uses (PLUGIN-INTERFACE)
#   include/tl/           tl-expected (one header, CC0), so the SDK needs nothing from vcpkg
#   lib/                  libowlcore, to link against (the app brings its own copy at run time)
#   lib/cmake/OwlSqlPlugin/  find_package(OwlSqlPlugin): Owl::Plugin, Owl::Core,
#                         owl_add_feature_plugin()
#   qml/OwlSql/{Theme,Style}/  qmldir, .qmltypes and QML, for a plugin's qmllint
#   licenses/             OwlSql's license and Plugin Exception, tl-expected's

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(owl_sdk_cmake_dir "${CMAKE_INSTALL_LIBDIR}/cmake/OwlSqlPlugin")

# The interface headers, as PLUGIN-INTERFACE lists them (none includes another OwlCore header).
set(owl_sdk_core_headers catalog.h completion.h connectionform.h dberror.h dialect.h driver.h
    result.h resultset.h sqltokenizer.h value.h)
list(TRANSFORM owl_sdk_core_headers PREPEND "${PROJECT_SOURCE_DIR}/src/core/include/owl/core/")
install(FILES ${owl_sdk_core_headers}
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/owl/core" COMPONENT sdk EXCLUDE_FROM_ALL)

get_target_property(owl_sdk_tl_include tl::expected INTERFACE_INCLUDE_DIRECTORIES)
find_file(owl_sdk_tl_header tl/expected.hpp PATHS ${owl_sdk_tl_include} NO_DEFAULT_PATH REQUIRED)
install(FILES "${owl_sdk_tl_header}"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/tl" COMPONENT sdk EXCLUDE_FROM_ALL)
find_file(owl_sdk_tl_license copyright
    PATHS ${owl_sdk_tl_include} PATH_SUFFIXES ../share/tl-expected NO_DEFAULT_PATH)
if(owl_sdk_tl_license)
    install(FILES "${owl_sdk_tl_license}" RENAME tl-expected.txt
        DESTINATION licenses COMPONENT sdk EXCLUDE_FROM_ALL)
endif()
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" "${PROJECT_SOURCE_DIR}/LICENSE-EXCEPTION"
    "${PROJECT_SOURCE_DIR}/PLUGIN-INTERFACE"
    DESTINATION licenses COMPONENT sdk EXCLUDE_FROM_ALL)

# Owl::Core (libowlcore) and Owl::Plugin, exported for find_package().
set_target_properties(owlcore PROPERTIES EXPORT_NAME Core)
set_target_properties(owlplugin PROPERTIES EXPORT_NAME Plugin)
install(TARGETS owlcore EXPORT OwlSqlPluginTargets
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT sdk EXCLUDE_FROM_ALL
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT sdk EXCLUDE_FROM_ALL
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT sdk EXCLUDE_FROM_ALL)
install(TARGETS owlplugin EXPORT OwlSqlPluginTargets
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}" COMPONENT sdk EXCLUDE_FROM_ALL)
install(EXPORT OwlSqlPluginTargets NAMESPACE Owl::
    DESTINATION "${owl_sdk_cmake_dir}" COMPONENT sdk EXCLUDE_FROM_ALL)

# The API numbers, read from the headers, for the config's variables.
file(STRINGS "${PROJECT_SOURCE_DIR}/src/plugin/include/owl/plugin/featureplugin.h" owl_sdk_line
    REGEX "constexpr int pluginApiVersion = [0-9]+;")
string(REGEX MATCH "[0-9]+" OWL_SDK_PLUGIN_API "${owl_sdk_line}")
file(STRINGS "${PROJECT_SOURCE_DIR}/src/core/include/owl/core/driver.h" owl_sdk_line
    REGEX "constexpr int coreApiVersion = [0-9]+;")
string(REGEX MATCH "[0-9]+" OWL_SDK_CORE_API "${owl_sdk_line}")
if(NOT OWL_SDK_PLUGIN_API OR NOT OWL_SDK_CORE_API)
    message(FATAL_ERROR "OwlSdk.cmake: couldn't read pluginApiVersion / coreApiVersion")
endif()

configure_package_config_file("${CMAKE_CURRENT_LIST_DIR}/sdk/OwlSqlPluginConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/sdk-config/OwlSqlPluginConfig.cmake"
    INSTALL_DESTINATION "${owl_sdk_cmake_dir}")
# A plugin is built for one OwlSql release line: its interface numbers can change in any minor.
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/sdk-config/OwlSqlPluginConfigVersion.cmake"
    VERSION "${OWL_VERSION_CORE}" COMPATIBILITY SameMinorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/sdk-config/OwlSqlPluginConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/sdk-config/OwlSqlPluginConfigVersion.cmake"
    DESTINATION "${owl_sdk_cmake_dir}" COMPONENT sdk EXCLUDE_FROM_ALL)
install(FILES "${CMAKE_CURRENT_LIST_DIR}/sdk/README.md"
    DESTINATION . COMPONENT sdk EXCLUDE_FROM_ALL)

# The Theme and Style QML modules' descriptions, for qmllint (the modules themselves are in the
# app, imported by name at run time: specs/plugins.md §2).
foreach(module IN ITEMS Theme Style)
    install(DIRECTORY "${QT_QML_OUTPUT_DIRECTORY}/OwlSql/${module}"
        DESTINATION qml/OwlSql COMPONENT sdk EXCLUDE_FROM_ALL
        PATTERN "*.a" EXCLUDE PATTERN "*.lib" EXCLUDE PATTERN "*.qrc" EXCLUDE)
endforeach()

# cmake --build <build> --target sdk: <build>/sdk/OwlSql-SDK-<version>/ and its archive.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(owl_sdk_platform linux-x86_64)
elseif(APPLE)
    set(owl_sdk_platform macos)
else()
    set(owl_sdk_platform windows-x64)
endif()
set(owl_sdk_name "OwlSql-SDK-${OWL_PACKAGE_FILE_VERSION}-${owl_sdk_platform}")
add_custom_target(sdk
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${CMAKE_BINARY_DIR}/sdk/${owl_sdk_name}"
    COMMAND "${CMAKE_COMMAND}" --install "${CMAKE_BINARY_DIR}" --component sdk
            --prefix "${CMAKE_BINARY_DIR}/sdk/${owl_sdk_name}"
    COMMAND "${CMAKE_COMMAND}" -E tar czf "${CMAKE_BINARY_DIR}/${owl_sdk_name}.tar.gz"
            "${owl_sdk_name}"
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/sdk"
    COMMENT "The plugin SDK: ${owl_sdk_name}.tar.gz"
    VERBATIM)
add_dependencies(sdk owlcore owlsql_themeplugin owlsql_styleplugin)
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/sdk")
