# SPDX-License-Identifier: GPL-3.0-or-later
# QML module OwlSql.Ui — application screens and components.

qt_add_library(owlsql_ui STATIC)

qt_add_qml_module(owlsql_ui
    URI OwlSql.Ui
    VERSION 1.0
    IMPORTS OwlSql.Theme OwlSql.Style OwlSql.App
    QML_FILES
        qml/Main.qml
        qml/Gallery.qml
        qml/AboutDialog.qml
        qml/BottomPanel.qml
        qml/EmptyState.qml
        qml/FindTab.qml
        qml/HistoryView.qml
        qml/KeyChip.qml
        qml/LogView.qml
        qml/Sidebar.qml
        qml/StatusBar.qml
        qml/ChoiceField.qml
        qml/ColumnChips.qml
        qml/StructureList.qml
        qml/StructurePanel.qml
        qml/StructureTab.qml
        qml/TransactionDialog.qml
        qml/WelcomePage.qml
        qml/WorkspaceTabBar.qml
        qml/ConfirmDialog.qml
        qml/CsvImportDialog.qml
        qml/ConnectionField.qml
        qml/DataGrid.qml
        qml/JsonConstructor.qml
        qml/BinaryViewer.qml
        qml/ChangesPreview.qml
        qml/CommandPalette.qml
        qml/ExportDialog.qml
        qml/ImportDialog.qml
        qml/NameDialog.qml
        qml/ObjectActionDialog.qml
        qml/ObjectEditorTab.qml
        qml/ObjectTab.qml
        qml/ViewForm.qml
        qml/RoutineForm.qml
        qml/RoutineArguments.qml
        qml/TriggerForm.qml
        qml/EventForm.qml
        qml/SequenceForm.qml
        qml/TypeForm.qml
        qml/ExtensionForm.qml
        qml/RoleForm.qml
        qml/PrivilegeGrid.qml
        qml/TypeMembers.qml
        qml/ParamsDialog.qml
        qml/PluginTab.qml
        qml/PluginsDialog.qml
        qml/QueryTab.qml
        qml/RunGuardDialog.qml
        qml/SqlEditor.qml
        qml/CompletionPopup.qml
        qml/StagedBar.qml
        qml/ObjectTreeRow.qml
        qml/PasswordDialog.qml
        qml/HostKeyDialog.qml
        qml/SafetyBadge.qml
        qml/SessionEditor.qml
        qml/SessionList.qml
        qml/SessionRow.qml
        qml/SettingsDialog.qml
        qml/SnippetsDialog.qml
        qml/ServerIcon.qml
        qml/TagDot.qml
        qml/TagSwatch.qml
        qml/TypeColors.qml
)

target_link_libraries(owlsql_ui PRIVATE Qt6::Quick Qt6::QuickControls2 Qt6::QuickDialogs2 owlsql_theme owlsql_style owlsql_app)
owl_set_target_options(owlsql_ui)
