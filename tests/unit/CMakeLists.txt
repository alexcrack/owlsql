# SPDX-License-Identifier: GPL-3.0-or-later
owl_add_unit_test(tst_version SOURCES tst_version.cpp LIBS Owl::Core)
owl_add_unit_test(tst_theme SOURCES tst_theme.cpp LIBS owlsql_theme)
owl_add_unit_test(tst_ui_smoke SOURCES tst_ui_smoke.cpp
    LIBS owlsql_theme owlsql_themeplugin owlsql_styleplugin owlsql_app owlsql_appplugin owlsql_uiplugin owl_test_server Qt6::Quick
    Qt6::QuickControls2)
target_compile_definitions(tst_ui_smoke PRIVATE "OWL_DRIVER_DIR=\"${OWL_DRIVER_OUTPUT_DIR}\""
    "OWL_SAMPLE_PLUGIN_DIR=\"${OWL_SAMPLE_PLUGIN_DIR}\"" "OWL_TEST_PLUGIN_DIR=\"${OWL_TEST_PLUGIN_DIR}\""
    OWL_IMPORTER_FIXTURES="${PROJECT_SOURCE_DIR}/tests/fixtures/importers")
add_dependencies(tst_ui_smoke owlsql_driver_postgres owlsql_driver_mysql owlsql_driver_sqlite
    owlsql_sample_plugin owl_fake_feature_ok owl_fake_feature_badapi owl_fake_feature_fail)
owl_add_unit_test(tst_commands SOURCES tst_commands.cpp LIBS owlsql_app)
owl_add_unit_test(tst_palette SOURCES tst_palette.cpp LIBS owlsql_app)
owl_add_unit_test(tst_snippets SOURCES tst_snippets.cpp LIBS owlsql_app)
owl_add_unit_test(tst_importers SOURCES tst_importers.cpp LIBS owlsql_app)
owl_add_unit_test(tst_ssh_config SOURCES tst_ssh_config.cpp LIBS owlsql_app)
target_compile_definitions(tst_importers PRIVATE
    OWL_IMPORTER_FIXTURES="${PROJECT_SOURCE_DIR}/tests/fixtures/importers")
owl_add_unit_test(tst_appdata SOURCES tst_appdata.cpp LIBS owlsql_app Qt6::Sql)
owl_add_unit_test(tst_settings SOURCES tst_settings.cpp LIBS owlsql_app)
owl_add_unit_test(tst_plugins SOURCES tst_plugins.cpp LIBS owlsql_app)
target_compile_definitions(tst_plugins PRIVATE "OWL_TEST_PLUGIN_DIR=\"${OWL_TEST_PLUGIN_DIR}\""
    "OWL_SAMPLE_PLUGIN_DIR=\"${OWL_SAMPLE_PLUGIN_DIR}\"")
add_dependencies(tst_plugins owl_fake_feature_ok owl_fake_feature_badapi owl_fake_feature_fail
    owlsql_sample_plugin)
owl_add_unit_test(tst_log SOURCES tst_log.cpp LIBS owlsql_app)
owl_add_unit_test(tst_history SOURCES tst_history.cpp LIBS owlsql_app Qt6::Sql)
owl_add_unit_test(tst_singleinstance SOURCES tst_singleinstance.cpp LIBS owlsql_app Qt6::Network)
owl_add_unit_test(tst_dependencies SOURCES tst_dependencies.cpp
    LIBS PostgreSQL::PostgreSQL unofficial::libmariadb SQLite::SQLite3 Qt6Keychain::Qt6Keychain KF6::SyntaxHighlighting)
owl_add_unit_test(tst_core_types SOURCES tst_core_types.cpp LIBS Owl::Core)
owl_add_unit_test(tst_execution SOURCES tst_execution.cpp LIBS owl_test_fakedriver)
owl_add_unit_test(tst_driver_registry SOURCES tst_driver_registry.cpp LIBS owl_test_fakedriver)
target_compile_definitions(tst_driver_registry PRIVATE "OWL_TEST_DRIVER_DIR=\"${OWL_TEST_DRIVER_DIR}\"")
add_dependencies(tst_driver_registry owl_fake_driver_plugin owl_fake_driver_plugin_badapi)
owl_add_unit_test(tst_sqlite_dialect SOURCES tst_sqlite_dialect.cpp LIBS owl_sqlite)
owl_add_unit_test(tst_pg_dialect SOURCES tst_pg_dialect.cpp LIBS owl_postgres)
owl_add_unit_test(tst_completion_engine SOURCES tst_completion_engine.cpp
    LIBS owl_postgres owl_mysql)
owl_add_unit_test(tst_pg_values SOURCES tst_pg_values.cpp LIBS owl_postgres)
owl_add_unit_test(tst_mysql_dialect SOURCES tst_mysql_dialect.cpp LIBS owl_mysql)
owl_add_unit_test(tst_mysql_values SOURCES tst_mysql_values.cpp LIBS owl_mysql)
owl_add_unit_test(tst_catalog_cache SOURCES tst_catalog_cache.cpp LIBS owl_test_fakedriver)
owl_add_unit_test(tst_sqlite_catalog SOURCES tst_sqlite_catalog.cpp LIBS owl_sqlite)
owl_add_unit_test(tst_connection_forms SOURCES tst_connection_forms.cpp LIBS owl_postgres owl_mysql owl_sqlite)
owl_add_unit_test(tst_sessions SOURCES tst_sessions.cpp LIBS owlsql_app owl_test_fakedriver)
owl_add_unit_test(tst_session_manager SOURCES tst_session_manager.cpp
    LIBS owlsql_app owl_sqlite owl_postgres owl_test_fakedriver)
owl_add_unit_test(tst_object_tree SOURCES tst_object_tree.cpp LIBS owlsql_app owl_sqlite Qt6::Sql)
owl_add_unit_test(tst_completion SOURCES tst_completion.cpp
    LIBS owlsql_app owl_sqlite Qt6::Sql Qt6::Quick KF6::SyntaxHighlighting)
owl_add_unit_test(tst_result_editing SOURCES tst_result_editing.cpp LIBS owlsql_app)
owl_add_unit_test(tst_table_browser SOURCES tst_table_browser.cpp LIBS owlsql_app owl_sqlite Qt6::Sql)
owl_add_unit_test(tst_database_search SOURCES tst_database_search.cpp
                  LIBS owlsql_app owl_sqlite Qt6::Sql)
owl_add_unit_test(tst_export_writers SOURCES tst_export_writers.cpp LIBS owlsql_app owl_sqlite)
owl_add_unit_test(tst_data_export SOURCES tst_data_export.cpp
                  LIBS owlsql_app owl_sqlite Qt6::Sql)
owl_add_unit_test(tst_csv_reader SOURCES tst_csv_reader.cpp LIBS owlsql_app)
owl_add_unit_test(tst_csv_import SOURCES tst_csv_import.cpp
                  LIBS owlsql_app owl_sqlite Qt6::Sql)
owl_add_unit_test(tst_json_tree SOURCES tst_json_tree.cpp LIBS owlsql_app)
owl_add_unit_test(tst_binary_value SOURCES tst_binary_value.cpp LIBS owlsql_app)
owl_add_unit_test(tst_query_editor SOURCES tst_query_editor.cpp
    LIBS owlsql_app owl_sqlite Qt6::Sql Qt6::Quick KF6::SyntaxHighlighting)
