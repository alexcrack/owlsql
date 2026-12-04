// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A table's or view's structure in its own workspace tab (decision 212): columns, indexes and
// keys, foreign keys, checks, triggers and the CREATE text, read from the catalog. Opened from
// the data tab's Structure button, the tree's context menu or F4.
Rectangle {
    id: root

    required property string sessionId
    required property var path

    readonly property bool isView: ["view", "matview"].includes(structure.table.kind ?? "")
    readonly property alias structure: structure

    // The data tab of the same object; the CREATE text in a new query tab.
    signal openData
    signal openInQuery(string sql)

    function sectionTitle(title: string, count: int): string {
        return count > 0 ? "%1 %2".arg(title).arg(count) : title;
    }

    function joined(list: var): string {
        return (list ?? []).join(", ");
    }

    // Key marks ("PK", "PK2" in a composite key, "FK"), name, type, null, default, comment.
    function columnRows(columns: var, indexes: var): var {
        const primary = indexes.find(i => i.kind === "primary");
        const composite = (primary?.columns?.length ?? 0) > 1;
        return columns.map(c => {
            const marks = [];
            if (c.primaryKey > 0)
                marks.push(composite ? "PK" + c.primaryKey : "PK");
            if (c.foreignKey)
                marks.push("FK");
            let value = c.defaultExpr;
            if (c.generatedExpr)
                value = qsTr("generated: %1").arg(c.generatedExpr);
            else if (!value && c.autoIncrement)
                value = qsTr("auto increment");
            const comment = c.comment || c.enumValues.join(", ");
            return [marks.join(" "), c.name, c.type, c.nullable ? "✓" : "", value, comment];
        });
    }

    color: Theme.color.bgCanvas

    TableStructure {
        id: structure

        sessionId: root.sessionId
        path: root.path
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Name · kind · comment, Refresh and the data tab.
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: Theme.size.toolbar
            color: Theme.color.bgSurface

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.space.l
                anchors.rightMargin: Theme.space.s
                spacing: Theme.space.m

                Label {
                    objectName: "structureTitle"
                    text: structure.loaded ? (structure.table.schema ? "%1.%2".arg(
                                                                           structure.table.schema).arg(
                                                                           structure.table.name) :
                                                                       structure.table.name) : (
                                                 root.path.length > 0 ? root.path[root.path.length
                                                                                  - 1].name : "")
                    font: Theme.font.title
                }

                Label {
                    visible: structure.loaded
                    text: root.isView ? (structure.table.kind === "matview" ? qsTr(
                                                                                  "materialized view") :
                                                                              qsTr("view")) : qsTr(
                                            "table")
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                }

                Label {
                    Layout.fillWidth: true
                    text: structure.table.comment ?? ""
                    color: Theme.color.textSecondary
                    elide: Text.ElideRight
                }

                BusyIndicator {
                    visible: structure.loading
                    running: visible
                    Layout.preferredWidth: Theme.size.iconSmall
                    Layout.preferredHeight: Theme.size.iconSmall
                }

                ToolButton {
                    icon.name: "refresh"
                    enabled: structure.connected && !structure.loading
                    ToolTip.text: qsTr("Reload the structure")
                    onClicked: structure.reload()
                }

                ToolButton {
                    objectName: "openDataButton"
                    icon.name: "table"
                    ToolTip.text: qsTr("Open data")
                    onClicked: root.openData()
                }
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.color.borderDefault
            }
        }

        TabBar {
            id: sections

            objectName: "structureSections"
            Layout.fillWidth: true

            TabButton {
                width: implicitWidth
                text: root.sectionTitle(qsTr("Columns"), structure.columns.length)
            }
            TabButton {
                width: visible ? implicitWidth : 0
                visible: !root.isView
                text: root.sectionTitle(qsTr("Indexes & keys"), structure.indexes.length)
            }
            TabButton {
                width: visible ? implicitWidth : 0
                visible: !root.isView
                text: root.sectionTitle(qsTr("Foreign keys"), structure.foreignKeys.length)
            }
            TabButton {
                width: visible ? implicitWidth : 0
                visible: !root.isView
                text: root.sectionTitle(qsTr("Checks"), structure.checks.length)
            }
            TabButton {
                width: visible ? implicitWidth : 0
                visible: !root.isView
                text: root.sectionTitle(qsTr("Triggers"), structure.triggers.length)
            }
            TabButton {
                objectName: "ddlSection"
                width: implicitWidth
                text: qsTr("DDL")
            }
        }

        // Not connected / failed: what was loaded stays, with the reason above it.
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: notice.implicitHeight + 2 * Theme.space.s
            visible: notice.text !== ""
            color: structure.error !== "" ? Theme.color.dangerSubtle : Theme.color.bgSunken

            Label {
                id: notice

                objectName: "structureNotice"
                anchors.fill: parent
                anchors.margins: Theme.space.s
                anchors.leftMargin: Theme.space.l
                wrapMode: Text.Wrap
                color: structure.error !== "" ? Theme.color.danger : Theme.color.textSecondary
                text: structure.error !== "" ? structure.error : !structure.connected ? qsTr(
                                                                                            "Not connected — connect the session to read the structure.") :
                                                                                        ""
            }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: sections.currentIndex

            StructureList {
                objectName: "columnsList"
                emptyText: structure.loaded ? qsTr("No columns") : ""
                columns: [
                    {
                        title: "",
                        width: 44,
                        accent: true
                    },
                    {
                        title: qsTr("Name"),
                        width: 200
                    },
                    {
                        title: qsTr("Type"),
                        width: 200,
                        mono: true
                    },
                    {
                        title: qsTr("Null"),
                        width: 40
                    },
                    {
                        title: qsTr("Default"),
                        width: 220,
                        mono: true,
                        muted: true
                    },
                    {
                        title: qsTr("Comment"),
                        width: 0,
                        muted: true
                    }
                ]
                rows: root.columnRows(structure.columns, structure.indexes)
            }

            StructureList {
                objectName: "indexesList"
                emptyText: qsTr("No indexes or keys")
                columns: [
                    {
                        title: qsTr("Kind"),
                        width: 90,
                        accent: true
                    },
                    {
                        title: qsTr("Name"),
                        width: 240
                    },
                    {
                        title: qsTr("Columns"),
                        width: 0,
                        mono: true
                    },
                    {
                        title: qsTr("Method"),
                        width: 90,
                        muted: true
                    },
                    {
                        title: qsTr("Where"),
                        width: 220,
                        mono: true,
                        muted: true
                    }
                ]
                rows: structure.indexes.map(i => [i.kind === "primary" ? qsTr("PRIMARY") : i.kind
                                                                         === "unique" ? qsTr(
                                                                                            "UNIQUE") :
                                                                                        qsTr("INDEX"),
                i.name, root.joined(i.columns), i.method ?? "", i.predicate ?? ""])
            }

            StructureList {
                objectName: "foreignKeysList"
                emptyText: qsTr("No foreign keys")
                columns: [
                    {
                        title: qsTr("Name"),
                        width: 220
                    },
                    {
                        title: qsTr("Columns"),
                        width: 180,
                        mono: true
                    },
                    {
                        title: qsTr("References"),
                        width: 0,
                        mono: true
                    },
                    {
                        title: qsTr("On update"),
                        width: 110,
                        muted: true
                    },
                    {
                        title: qsTr("On delete"),
                        width: 110,
                        muted: true
                    }
                ]
                rows: structure.foreignKeys.map(f => [f.name, root.joined(f.columns),
                "%1%2 (%3)".arg(f.refSchema ? f.refSchema + "." : "").arg(f.refTable).arg(root.joined(
                                                                                              f.refColumns)),
                f.onUpdate, f.onDelete])
            }

            StructureList {
                objectName: "checksList"
                emptyText: qsTr("No check constraints")
                columns: [
                    {
                        title: qsTr("Name"),
                        width: 240
                    },
                    {
                        title: qsTr("Expression"),
                        width: 0,
                        mono: true
                    }
                ]
                rows: structure.checks.map(c => [c.name, c.expression])
            }

            ColumnLayout {
                spacing: 0

                StructureList {
                    id: triggersList

                    objectName: "triggersList"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    emptyText: qsTr("No triggers")
                    columns: [
                        {
                            title: qsTr("Name"),
                            width: 240
                        },
                        {
                            title: qsTr("Timing"),
                            width: 100,
                            muted: true
                        },
                        {
                            title: qsTr("Events"),
                            width: 0,
                            muted: true
                        }
                    ]
                    rows: structure.triggers.map(t => [t.name, t.timing, root.joined(t.events)])
                }

                // The selected trigger's definition (triggers are read-only; decision 212).
                ScrollView {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 160
                    visible: triggersList.currentRow >= 0 && triggersList.currentRow
                             < structure.triggers.length

                    TextArea {
                        readOnly: true
                        selectByMouse: true
                        font: Theme.font.code
                        wrapMode: TextEdit.Wrap
                        text: structure.triggers[triggersList.currentRow]?.definition ?? ""
                    }
                }
            }

            ColumnLayout {
                spacing: 0

                RowLayout {
                    Layout.fillWidth: true
                    Layout.margins: Theme.space.s
                    spacing: Theme.space.s

                    Label {
                        Layout.fillWidth: true
                        text: structure.ddlError !== "" ? structure.ddlError : qsTr(
                                                              "The object as the server has it now.")
                        color: structure.ddlError !== "" ? Theme.color.danger :
                                                           Theme.color.textMuted
                        font: Theme.font.uiSmall
                        elide: Text.ElideRight
                    }

                    Button {
                        small: true
                        text: qsTr("Copy")
                        enabled: structure.ddl !== ""
                        onClicked: {
                            ddlText.selectAll();
                            ddlText.copy();
                            ddlText.deselect();
                        }
                    }

                    Button {
                        objectName: "ddlOpenInQuery"
                        small: true
                        text: qsTr("Open in Query Tab")
                        enabled: structure.ddl !== ""
                        onClicked: root.openInQuery(structure.ddl)
                    }
                }

                ScrollView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    TextArea {
                        id: ddlText

                        objectName: "ddlText"
                        readOnly: true
                        selectByMouse: true
                        font: Theme.font.code
                        text: structure.ddl
                    }
                }

                CodeHighlighter {
                    textDocument: ddlText.textDocument
                    language: "sql:" + structure.driverId
                    dark: Theme.dark
                }
            }
        }
    }
}
