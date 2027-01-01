# SPDX-License-Identifier: GPL-3.0-or-later
# The sample feature plugin (docs/specs/plugins.md): uses only the Plugin Interface (Owl::Plugin),
# as a closed plugin must. Two ways to build it:
# - with OwlSql's tests, into <build>/examples/plugins; tst_plugins loads it, and
#   OWL_PLUGIN_DIR=<build>/examples/plugins makes the app load it;
# - on its own against the plugin SDK, as a closed plugin is built (specs/plugins.md §5):
#   cmake -S examples/sample-plugin -B <dir> -DCMAKE_PREFIX_PATH="<sdk>;<Qt>". The sdk_sample
#   test does that, so a header the SDK lacks fails the build.
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR) # on its own
    cmake_minimum_required(VERSION 3.30)
    project(OwlSqlSamplePlugin LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
    set(OpenGL_GL_PREFERENCE LEGACY) # libGL.so.1, as OwlSql links it (the SDK's README)
    find_package(Qt6 6.12 REQUIRED COMPONENTS Core Qml Quick)
    qt_standard_project_setup(REQUIRES 6.12)
    find_package(OwlSqlPlugin REQUIRED)
    set(OWL_SAMPLE_PLUGIN_DIR "${CMAKE_BINARY_DIR}/plugins")
    set(owl_sample_qml_imports IMPORT_PATH "${OWL_SDK_QML_DIR}"
        OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml/OwlSql/Examples/Sample")
    owl_add_feature_plugin(owlsql_sample_plugin CLASS_NAME SamplePlugin
        OUTPUT_DIRECTORY "${OWL_SAMPLE_PLUGIN_DIR}" SOURCES sampleplugin.cpp)
    target_compile_options(owlsql_sample_plugin PRIVATE -Wall -Wextra -Werror)
else()
    set(OWL_SAMPLE_PLUGIN_DIR "${CMAKE_BINARY_DIR}/examples/plugins" CACHE INTERNAL "")
    set(owl_sample_qml_imports)
    qt_add_plugin(owlsql_sample_plugin CLASS_NAME SamplePlugin sampleplugin.cpp)
    target_link_libraries(owlsql_sample_plugin PRIVATE Owl::Plugin)
    owl_set_target_options(owlsql_sample_plugin)
    set_target_properties(owlsql_sample_plugin PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${OWL_SAMPLE_PLUGIN_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${OWL_SAMPLE_PLUGIN_DIR}")
endif()
target_link_libraries(owlsql_sample_plugin PRIVATE Qt6::Core Qt6::Qml Qt6::Quick)

# Its QML, in the plugin's own resources (qrc:/qt/qml/OwlSql/Examples/Sample/). OwlSql.Theme and
# OwlSql.Style are the app's, imported by name at runtime (specs/plugins.md §2); against the SDK,
# qmllint finds their descriptions in its qml/ directory.
qt_add_qml_module(owlsql_sample_plugin
    URI OwlSql.Examples.Sample
    VERSION 1.0
    NO_PLUGIN
    ${owl_sample_qml_imports}
    QML_FILES DescribeView.qml TablesView.qml)
