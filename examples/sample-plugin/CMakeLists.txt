# SPDX-License-Identifier: GPL-3.0-or-later
# The sample feature plugin (docs/specs/plugins.md): uses only the Plugin Interface (Owl::Plugin),
# as a closed plugin must. Built into <build>/examples/plugins; tst_plugins loads it, and
# OWL_PLUGIN_DIR=<build>/examples/plugins makes the app load it.
qt_add_plugin(owlsql_sample_plugin CLASS_NAME SamplePlugin sampleplugin.cpp)
target_link_libraries(owlsql_sample_plugin PRIVATE Owl::Plugin Qt6::Core Qt6::Qml Qt6::Quick)
owl_set_target_options(owlsql_sample_plugin)
set(OWL_SAMPLE_PLUGIN_DIR "${CMAKE_BINARY_DIR}/examples/plugins" CACHE INTERNAL "")
set_target_properties(owlsql_sample_plugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${OWL_SAMPLE_PLUGIN_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${OWL_SAMPLE_PLUGIN_DIR}")

# Its QML, in the plugin's own resources (qrc:/qt/qml/OwlSql/Examples/Sample/). OwlSql.Theme and
# OwlSql.Style are the app's, imported by name at runtime (specs/plugins.md §2).
qt_add_qml_module(owlsql_sample_plugin
    URI OwlSql.Examples.Sample
    VERSION 1.0
    NO_PLUGIN
    QML_FILES DescribeView.qml TablesView.qml)
