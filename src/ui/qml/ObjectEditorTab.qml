// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// An object of a database in its own workspace tab (specs/database-objects.md §2): the kind's
// form (Definition), what it returns (Columns), and the DDL tab with what Apply runs — editable:
// typed into, it takes over from the form until Back to the form. Edits are staged, previewed as
// SQL and applied together (decision 254). Views and materialized views, functions and
// procedures (decision 258).
Rectangle {
    id: root

    required property string sessionId
    required property var path

    readonly property alias editor: objectEditor
    readonly property int changeCount: objectEditor.changeCount
    readonly property bool isProd: Sessions.info(sessionId).level === "prod"
    readonly property string objectLabel: path.length > 0 ? path[path.length - 1].name : ""
    readonly property bool isMatview: objectEditor.kind === "matview"
    readonly property bool isRoutine: ["function", "procedure"].includes(objectEditor.kind)
    // A type's list in the Arguments tab's place: an enum's values, a domain's checks, a
    // composite type's attributes ("" for a range).
    readonly property bool isType: objectEditor.kind === "type"
    readonly property string memberList: !isType ? "" : ({
                                                             enum: "values",
                                                             domain: "checks",
                                                             composite: "attributes"
                                                         })[objectEditor.values.variety ?? ""] ?? ""
    // Views and materialized views have columns and data; other kinds don't.
    readonly property bool isView: ["view", "matview"].includes(objectEditor.kind)
    // An extension lists its objects (Members) where a view lists its columns.
    readonly property bool isExtension: objectEditor.kind === "extension"
    readonly property var members: isExtension ? objectEditor.values.members ?? [] : []
    // A role or user: the server's (no schema); its statements may hold a password, sent only by
    // Apply.
    readonly property bool isRole: objectEditor.kind === "role"
    // A role's or user's privileges are edited in its Privileges tab (decisions 268, 269).
    readonly property bool hasPrivileges: (isRole || objectEditor.kind === "user") && Object.keys(
                                              objectEditor.privilegeKinds).length > 0
    // The tabs (sections): Definition, Arguments, Columns, Indexes, Dependencies, Privileges, DDL.
    readonly property int ddlSection: 6
    // What the workspace tab is called: "name · View"; a PostgreSQL function with its argument
    // types, as overloads share a name.
    readonly property string tabTitle: {
        const values = objectEditor.loaded ? objectEditor.original : {};
        // A MySQL account by its path's name@host.
        let name = values.host ? root.objectLabel : values.name ?? root.objectLabel;
        if (root.isRoutine && (objectEditor.features.routineOverloads ?? false) && values.name)
            name += "(" + (values.arguments ?? []).filter(a => a.mode !== "OUT").map(a
                                                                                     => a.type).join(
                        ", ") + ")";
        return objectEditor.creating ? qsTr("New %1").arg(root.kindTitle(objectEditor.kind)) :
                                       "%1 · %2".arg(name).arg(root.kindTitle(objectEditor.kind));
    }
    readonly property bool indexesEditable: objectEditor.lockReason === "" &&
                                            !objectEditor.handEdited && !objectEditor.applying

    // The view's data tab; SQL in a new query tab; Rename… / Drop… (the window's dialogs).
    signal openData
    signal openInQuery(string sql)
    signal renameRequested
    signal dropRequested
    // Refresh… of a materialized view, Set Value… of a sequence (the window's dialog); a
    // dependency opened.
    signal refreshRequested
    signal setValueRequested
    signal openDependency(var path)
    // The workspace tab's title changed (a routine's argument types are known once it is read).
    signal retitled(string title)
    // Apply ran; `path` is the object's path now (a rename or a create changes it).
    signal applied(var path)

    // On production the SQL is confirmed first (a tick when a step is destructive); elsewhere
    // only destructive changes ask (decision 213).
    function confirmApply() {
        if (objectEditor.statements.length === 0 || objectEditor.applying)
            return;
        if (root.isProd || objectEditor.destructive.length > 0) {
            applyTick.checked = false;
            applyDialog.open();
        } else {
            objectEditor.apply();
        }
    }

    // Window commands (decision 220).
    function requestApply() {
        confirmApply();
    }

    function discardChanges() {
        if (!objectEditor.applying)
            objectEditor.discard();
    }

    function previewChanges() {
        previewPane.shown = true;
    }

    function previewSql(): string {
        return objectEditor.statements.length > 0 ? objectEditor.statements.join(";\n\n") + ";" :
                                                    "";

    }

    // Each kind's title and icon (the tree's).
    readonly property var kinds: ({
                                      view: {
                                          title: qsTr("View"),
                                          icon: "eye"
                                      },
                                      matview: {
                                          title: qsTr("Materialized View"),
                                          icon: "table-shortcut"
                                      },
                                      function: {
                                      title: qsTr("Function"),
                                      icon: "math-function"
                                  },
                                  procedure: {
                                      title: qsTr("Procedure"),
                                      icon: "terminal-2"
                                  },
                                  trigger: {
                                      title: qsTr("Trigger"),
                                      icon: "bolt"
                                  },
                                  event: {
                                      title: qsTr("Event"),
                                      icon: "calendar-event"
                                  },
                                  sequence: {
                                      title: qsTr("Sequence"),
                                      icon: "list-numbers"
                                  },
                                  type: {
                                      title: qsTr("Type"),
                                      icon: "box"
                                  },
                                  extension: {
                                      title: qsTr("Extension"),
                                      icon: "puzzle"
                                  },
                                  role: {
                                      title: qsTr("Role"),
                                      icon: "user"
                                  },
                                  user: {
                                      title: qsTr("User"),
                                      icon: "user"
                                  }
})

    // Each kind's Definition form (views and materialized views: the view form).
    readonly property var formComponents: ({
                                               function: routineFormComponent,
                                               procedure: routineFormComponent,
                                               trigger: triggerFormComponent,
                                               event: eventFormComponent,
                                               sequence: sequenceFormComponent,
                                               type: typeFormComponent,
                                               extension: extensionFormComponent,
                                               role: roleFormComponent,
                                               user: roleFormComponent
                                           })

                                               function kindTitle(kind: string): string {
                                                   return (root.kinds[kind]
                                                           ?? root.kinds.view).title;
                                               }

                                               function kindIcon(kind: string): string {
                                                   return (root.kinds[kind]
                                                           ?? root.kinds.view).icon;
                                               }

                                               onTabTitleChanged: if (objectEditor.loaded)
                                               root.retitled(tabTitle)

                                               color: Theme.color.bgCanvas

                                               ObjectEditor {
                                                   id: objectEditor

                                                   sessionId: root.sessionId
                                                   path: root.path
                                                   onApplied: path => root.applied(path)
                                                   onLoadedChanged: {
                                                       if (!loaded || !creating)
                                                       return;
                                                       (formLoader.item as ViewForm)?.focusName();
                                                       (formLoader.item as RoutineForm)?.focusName(
                                                           );
                                                       (formLoader.item as TriggerForm)?.focusName(
                                                           );
                                                       (formLoader.item as EventForm)?.focusName();
                                                       (formLoader.item as SequenceForm)?.focusName(
                                                           );
                                                       (formLoader.item as TypeForm)?.focusName();
                                                       (formLoader.item as ExtensionForm)?.focusName(
                                                           );
                                                       (formLoader.item as RoleForm)?.focusName();
                                                   }
                                               }

                                               ColumnLayout {
                                                   anchors.fill: parent
                                                   spacing: 0

                                                   // Name · kind, reload, the data tab and ⋯.
                                                   Rectangle {
                                                       Layout.fillWidth: true
                                                       implicitHeight: Theme.size.toolbar
                                                       color: Theme.color.bgSurface

                                                       RowLayout {
                                                           anchors.fill: parent
                                                           anchors.leftMargin: Theme.space.l
                                                           anchors.rightMargin: Theme.space.s
                                                           spacing: Theme.space.m

                                                           OwlIcon {
                                                               name: root.kindIcon(
                                                                         objectEditor.kind)
                                                               size: Theme.size.iconSmall
                                                               color: Theme.color[Theme.objectColorKey(
                                                                       name)] ?? Theme.color.textSecondary
                                                           }

                                                           Label {
                                                               objectName: "objectEditorTitle"
                                                               text: objectEditor.creating ? qsTr(
                                                                                                 "New %1").arg(
                                                                                                 root.kindTitle(
                                                                                                     objectEditor.kind)) :
                                                                                             (objectEditor.original.schema
                                                                                              && !root.isExtension
                                                                                              ? "%1.%2".arg(
                                                                                                    objectEditor.original.schema).arg(
                                                                                                    root.objectLabel) :
                                                                                                root.objectLabel)
                                                               font: Theme.font.title
                                                               elide: Text.ElideRight
                                                               Layout.maximumWidth: 480
                                                           }

                                                           Label {
                                                               visible: !objectEditor.creating
                                                               text: root.kindTitle(
                                                                         objectEditor.kind).toLowerCase(
                                                                         )
                                                               font: Theme.font.uiSmall
                                                               color: Theme.color.textMuted
                                                           }

                                                           Item {
                                                               Layout.fillWidth: true
                                                           }

                                                           BusyIndicator {
                                                               visible: objectEditor.loading
                                                               running: visible
                                                               Layout.preferredWidth:
                                                               Theme.size.iconSmall
                                                               Layout.preferredHeight:
                                                               Theme.size.iconSmall
                                                           }

                                                           ToolButton {
                                                               objectName: "objectEditorReload"
                                                               icon.name: "refresh"
                                                               visible: !objectEditor.creating
                                                               enabled: objectEditor.connected &&
                                                                        !objectEditor.loading &&
                                                                        !objectEditor.applying
                                                               ToolTip.text: qsTr(
                                                                                 "Reload the definition")
                                                               onClicked: root.changeCount > 0
                                                                          ? reloadDialog.open() :
                                                                            objectEditor.reload()
                                                           }

                                                           ToolButton {
                                                               objectName: "objectEditorRefresh"
                                                               visible: root.isMatview &&
                                                                        !objectEditor.creating
                                                               enabled: objectEditor.connected &&
                                                                        !objectEditor.applying
                                                               icon.name: "player-play"
                                                               ToolTip.text: qsTr(
                                                                                 "Refresh the rows (REFRESH MATERIALIZED VIEW)…")
                                                               onClicked: root.refreshRequested()
                                                           }

                                                           ToolButton {
                                                               objectName: "objectEditorSetValue"
                                                               visible: objectEditor.kind
                                                                        === "sequence" &&
                                                                        !objectEditor.creating
                                                               enabled: objectEditor.connected &&
                                                                        !objectEditor.applying
                                                                        && objectEditor.lockReason
                                                                        === ""
                                                               icon.name: "arrow-back-up"
                                                               ToolTip.text: qsTr(
                                                                                 "Set Value… (restart the sequence)")
                                                               onClicked: root.setValueRequested()
                                                           }

                                                           // Run…: a query tab with the call, one parameter per argument.
                                                           ToolButton {
                                                               objectName: "objectEditorRun"
                                                               visible: root.isRoutine &&
                                                                        !objectEditor.creating
                                                               enabled: objectEditor.callText !== ""
                                                               icon.name: "player-play"
                                                               ToolTip.text: qsTr(
                                                                                 "Run… (the call in a query tab)")
                                                               onClicked: root.openInQuery(
                                                                              objectEditor.callText)
                                                           }

                                                           ToolButton {
                                                               objectName: "objectEditorOpenData"
                                                               visible: !objectEditor.creating
                                                                        && root.isView
                                                               icon.name: "table"
                                                               ToolTip.text: qsTr("Open data")
                                                               onClicked: root.openData()
                                                           }

                                                           ToolButton {
                                                               id: moreButton

                                                               objectName: "objectEditorMore"
                                                               icon.name: "dots-vertical"
                                                               visible: !objectEditor.creating
                                                               ToolTip.text: qsTr("More")
                                                               onClicked: moreMenu.popup(moreButton,
                                                                                         0, moreButton.height)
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

                                                       objectName: "objectEditorSections"
                                                       Layout.fillWidth: true

                                                       TabButton {
                                                           width: implicitWidth
                                                           text: qsTr("Definition")
                                                       }
                                                       TabButton {
                                                           objectName:
                                                           "objectEditorArgumentsSection"
                                                           readonly property var list: root.isType
                                                                                       ? objectEditor.values[root.memberList]
                                                                                         ?? [] : objectEditor.values.arguments
                                                                                         ?? []
                                                           readonly property string title: ({
                                                                                                values: qsTr(
                                                                                                            "Values"),
                                                                                                checks: qsTr(
                                                                                                            "Checks"),
                                                                                                attributes:
                                                                                                qsTr("Attributes")
                                                                                            })[root.memberList]
                                                           ?? qsTr("Arguments")
                                                           width: visible ? implicitWidth : 0
                                                           visible: root.isRoutine
                                                                    || root.memberList !== ""
                                                           text: list.length > 0 ? "%1 %2".arg(
                                                                                       title).arg(
                                                                                       list.length) :
                                                                                   title
                                                       }
                                                       TabButton {
                                                           objectName: "objectEditorColumnsSection"
                                                           width: visible ? implicitWidth : 0
                                                           visible: !objectEditor.creating && (
                                                                        root.isView
                                                                        || root.isExtension)
                                                           text: root.isExtension ? (
                                                                                        root.members.length
                                                                                        > 0 ? qsTr(
                                                                                                  "Members %1").arg(
                                                                                                  root.members.length) :
                                                                                              qsTr("Members")) :
                                                                                    objectEditor.columns.length
                                                                                    > 0 ? qsTr(
                                                                                              "Columns %1").arg(
                                                                                              objectEditor.columns.length) :
                                                                                          qsTr("Columns")
                                                       }
                                                       TabButton {
                                                           objectName: "objectEditorIndexesSection"
                                                           width: visible ? implicitWidth : 0
                                                           visible: root.isMatview
                                                           text: objectEditor.indexes.length > 0
                                                                 ? qsTr("Indexes %1").arg(
                                                                       objectEditor.indexes.length) :
                                                                   qsTr("Indexes")
                                                       }
                                                       TabButton {
                                                           objectName:
                                                           "objectEditorDependenciesSection"
                                                           width: visible ? implicitWidth : 0
                                                           // An event has none; a role's privileges come with the Privileges tab
                                                           // (a MySQL user's lists what runs as it).
                                                           visible: !objectEditor.creating
                                                                    && objectEditor.kind
                                                                    !== "event" && !root.isRole
                                                           text: qsTr("Dependencies")
                                                       }
                                                       TabButton {
                                                           objectName:
                                                           "objectEditorPrivilegesSection"
                                                           width: visible ? implicitWidth : 0
                                                           visible: root.hasPrivileges
                                                           text: qsTr("Privileges")
                                                       }
                                                       TabButton {
                                                           objectName: "objectEditorDdlSection"
                                                           width: implicitWidth
                                                           text: objectEditor.handEdited ? qsTr(
                                                                                               "DDL (edited)") :
                                                                                           qsTr("DDL")
                                                       }
                                                   }

                                                   // Not connected / failed / locked: what was loaded stays, with the reason above it.
                                                   Rectangle {
                                                       Layout.fillWidth: true
                                                       implicitHeight: notice.implicitHeight + 2
                                                                       * Theme.space.s
                                                       visible: notice.text !== ""
                                                       color: objectEditor.error !== ""
                                                              ? Theme.color.dangerSubtle :
                                                                Theme.color.bgSunken

                                                       Label {
                                                           id: notice

                                                           objectName: "objectEditorNotice"
                                                           anchors.fill: parent
                                                           anchors.margins: Theme.space.s
                                                           anchors.leftMargin: Theme.space.l
                                                           wrapMode: Text.Wrap
                                                           color: objectEditor.error !== ""
                                                                  ? Theme.color.danger :
                                                                    Theme.color.textSecondary
                                                           text: objectEditor.error !== ""
                                                                 ? objectEditor.error :
                                                                   !objectEditor.connected ? qsTr(
                                                                                                 "Not connected — connect the session to read the definition.") :
                                                                                             objectEditor.loaded
                                                                                             && objectEditor.lockReason
                                                                                             !== "" ? qsTr(
                                                                                                          "Read-only: %1").arg(
                                                                                                          objectEditor.lockReason) :
                                                                                                      ""
                                                       }
                                                   }

                                                   // Hand-edited DDL takes over: the form is read-only and Apply runs the text.
                                                   Rectangle {
                                                       objectName: "objectEditorHandBanner"
                                                       Layout.fillWidth: true
                                                       implicitHeight: Theme.size.toolbar
                                                       visible: objectEditor.handEdited
                                                       color: Theme.color.warningSubtle

                                                       RowLayout {
                                                           anchors.fill: parent
                                                           anchors.leftMargin: Theme.space.l
                                                           anchors.rightMargin: Theme.space.s
                                                           spacing: Theme.space.s

                                                           OwlIcon {
                                                               name: "pencil"
                                                               size: Theme.size.iconSmall
                                                               color: Theme.color.warning
                                                           }

                                                           Label {
                                                               Layout.fillWidth: true
                                                               text: qsTr(
                                                                         "Apply runs the DDL as written; the form is not updated.")
                                                               elide: Text.ElideRight
                                                           }

                                                           Button {
                                                               objectName: "objectEditorBackToForm"
                                                               small: true
                                                               text: qsTr("Back to the Form")
                                                               enabled: !objectEditor.applying
                                                               onClicked: objectEditor.backToForm()
                                                           }
                                                       }
                                                   }

                                                   StackLayout {
                                                       Layout.fillWidth: true
                                                       Layout.fillHeight: true
                                                       currentIndex: sections.currentIndex

                                                       Loader {
                                                           id: formLoader

                                                           sourceComponent:
                                                           root.formComponents[objectEditor.kind]
                                                           ?? viewFormComponent
                                                       }

                                                       Item {
                                                           RoutineArguments {
                                                               objectName: "routineArgumentsPane"
                                                               anchors.fill: parent
                                                               visible: root.isRoutine
                                                               editor: objectEditor
                                                           }

                                                           TypeMembers {
                                                               objectName: "typeMembersPane"
                                                               anchors.fill: parent
                                                               visible: root.isType
                                                               editor: objectEditor
                                                               list: root.memberList
                                                           }
                                                       }

                                                       Item {
                                                           StructureList {
                                                               objectName: "objectEditorColumns"
                                                               anchors.fill: parent
                                                               visible: !root.isExtension
                                                               emptyText: objectEditor.loaded ? qsTr(
                                                                                                    "No columns") :
                                                                                                ""
                                                               numbered: true
                                                               columns: [
                                                                   {
                                                                       title: qsTr("Name"),
                                                                       width: 240
                                                                   },
                                                                   {
                                                                       title: qsTr("Type"),
                                                                       width: 240,
                                                                       mono: true
                                                                   },
                                                                   {
                                                                       title: qsTr("Null"),
                                                                       width: 0
                                                                   }
                                                               ]
                                                               rows: objectEditor.columns.map(c
                                                                                              => [c.name,
                                                                                              c.type, c.nullable
                                                                                              ? "✓" : ""])
                                                           }

                                                           // An extension's objects, read-only; a double-click opens one the tree lists.
                                                           ColumnLayout {
                                                               anchors.fill: parent
                                                               visible: root.isExtension
                                                               spacing: 0

                                                               Label {
                                                                   Layout.fillWidth: true
                                                                   Layout.margins: Theme.space.s
                                                                   Layout.leftMargin: Theme.space.l
                                                                   text: qsTr(
                                                                             "What the extension created; they open read-only. Double-click one to open it.")
                                                                   color: Theme.color.textMuted
                                                                   font: Theme.font.uiSmall
                                                                   wrapMode: Text.Wrap
                                                               }

                                                               StructureList {
                                                                   objectName: "objectEditorMembers"
                                                                   Layout.fillWidth: true
                                                                   Layout.fillHeight: true
                                                                   emptyText: objectEditor.loaded
                                                                              ? qsTr("No objects") :
                                                                                ""
                                                                   columns: [
                                                                       {
                                                                           title: qsTr("Kind"),
                                                                           width: 160,
                                                                           muted: true
                                                                       },
                                                                       {
                                                                           title: qsTr("Object"),
                                                                           width: 0,
                                                                           mono: true
                                                                       }
                                                                   ]
                                                                   rows: root.members.map(m
                                                                                          => [m.kind,
                                                                                          m.path.length
                                                                                          > 0 ? {
                                                                                                    parts: [
                                                                                                        {
                                                                                                            icon: m.icon,
                                                                                                            iconColor:
                                                                                                            Theme.color[Theme.objectColorKey(
                                                                                                                            m.icon)]
                                                                                                            ?? Theme.color.textSecondary,
                                                                                                            text: m.name
                                                                                                        }
                                                                                                    ]
                                                                                                } : m.name])
                                                                   onActivated: row => {
                                                                       const member
                                                                             = root.members[row];
                                                                       if (member
                                                                               && member.path.length
                                                                               > 0)
                                                                           root.openDependency(
                                                                                       member.path);
                                                                   }
                                                               }
                                                           }
                                                       }

                                                       // A materialized view's indexes (decision 256), edited as the structure editor's.
                                                       RowLayout {
                                                           spacing: 0

                                                           ColumnLayout {
                                                               Layout.fillWidth: true
                                                               Layout.fillHeight: true
                                                               spacing: 0

                                                               RowLayout {
                                                                   Layout.fillWidth: true
                                                                   Layout.margins: Theme.space.s
                                                                   spacing: Theme.space.s

                                                                   Button {
                                                                       objectName:
                                                                       "objectEditorAddIndex"
                                                                       small: true
                                                                       icon.name: "plus"
                                                                       text: qsTr("Index")
                                                                       enabled: root.indexesEditable
                                                                       onClicked:
                                                                       indexesList.currentRow
                                                                       = objectEditor.addIndex()
                                                                   }

                                                                   Button {
                                                                       objectName:
                                                                       "objectEditorRemoveIndex"
                                                                       small: true
                                                                       enabled: root.indexesEditable
                                                                                && indexesList.currentRow
                                                                                >= 0 && indexesList.currentRow
                                                                                < objectEditor.indexes.length
                                                                       text: objectEditor.indexes[indexesList.currentRow]
                                                                       ?.state === "removed" ? qsTr(
                                                                                                   "Restore") :
                                                                                               qsTr("Remove")
                                                                       onClicked: {
                                                                           const row
                                                                           = indexesList.currentRow;
                                                                           const isNew
                                                                           = objectEditor.indexes[row].state
                                                                           === "new";
                                                                           objectEditor.removeIndex(
                                                                               row);
                                                                           if (isNew)
                                                                           indexesList.currentRow
                                                                           = Math.min(row,
                                                                                      objectEditor.indexes.length
                                                                                      - 1);
                                                                       }
                                                                   }

                                                                   Item {
                                                                       Layout.fillWidth: true
                                                                   }
                                                               }

                                                               StructureList {
                                                                   id: indexesList

                                                                   objectName: "objectEditorIndexes"
                                                                   Layout.fillWidth: true
                                                                   Layout.fillHeight: true
                                                                   rowStates:
                                                                   objectEditor.indexes.map(i
                                                                                            => i.state)
                                                                   emptyText: objectEditor.loaded
                                                                              ? qsTr("No indexes") :
                                                                                ""
                                                                   language: "sql:"
                                                                             + objectEditor.driverId
                                                                   columns: [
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
                                                                           title: qsTr("Unique"),
                                                                           width: 60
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
                                                                   rows: objectEditor.indexes.map(i
                                                                                                  => [i.name,
                                                                                                  i.columns.join(
                                                                                                      ", "), i.unique
                                                                                                  ? "✓" : "",
                                                                                                  i.method,
                                                                                                  {
                                                                                                      text: i.predicate,
                                                                                                      sql: true
                                                                                                  }
                                                                                                  ])
                                                               }
                                                           }

                                                           Rectangle {
                                                               Layout.fillHeight: true
                                                               implicitWidth: 1
                                                               visible: indexPanel.visible
                                                               color: Theme.color.borderDefault
                                                           }

                                                           StructurePanel {
                                                               id: indexPanel

                                                               objectName: "objectEditorIndexPanel"
                                                               Layout.preferredWidth: Math.max(300,
                                                                                               Math.round(
                                                                                                   root.width
                                                                                                   / 2))
                                                               Layout.fillHeight: true
                                                               visible: root.indexesEditable
                                                                        && item !== null
                                                               row: indexesList.currentRow
                                                               item: objectEditor.indexes[indexesList.currentRow]
                                                               ?? null
                                                               language: "sql:"
                                                                         + objectEditor.driverId
                                                               title: item?.state === "new" ? qsTr(
                                                                                                  "New index") :
                                                                                              qsTr("Index")
                                                               note: qsTr(
                                                                         "Pick columns or type an expression; drag a column, or Ctrl+Left / Ctrl+Right, to change the order.")
                                                               fields: [
                                                                   {
                                                                       field: "name",
                                                                       label: qsTr("Name"),
                                                                       kind: "text"
                                                                   },
                                                                   {
                                                                       field: "columns",
                                                                       label: qsTr("Columns"),
                                                                       kind: "chips",
                                                                       choices: objectEditor.columns.map(
                                                                                    c => c.name),
                                                                       placeholder: qsTr(
                                                                                        "Add a column or expression…")
                                                                   },
                                                                   {
                                                                       field: "unique",
                                                                       label: qsTr("Unique"),
                                                                       kind: "check"
                                                                   },
                                                                   {
                                                                       field: "method",
                                                                       label: qsTr("Method"),
                                                                       kind: "choice",
                                                                       choices: objectEditor.indexMethods,
                                                                       placeholder: qsTr(
                                                                                        "The engine's default")
                                                                   },
                                                                   {
                                                                       field: "predicate",
                                                                       label: qsTr(
                                                                                  "Where (partial index)"),
                                                                       kind: "sql"
                                                                   }
                                                               ]
                                                               onEdited: (row, field, value)
                                                                         => objectEditor.setIndexValue(
                                                                                row, field, value)
                                                               onRevertRequested: row => {
                                                                   const isNew
                                                                         = objectEditor.indexes[row]
                                                                         ?.state === "new";
                                                                   objectEditor.revertIndex(row);
                                                                   if (isNew)
                                                                       indexesList.currentRow
                                                                               = Math.min(row,
                                                                                          objectEditor.indexes.length
                                                                                          - 1);
                                                               }
                                                           }
                                                       }

                                                       // What the object uses and what uses it; a row opens its object.
                                                       ColumnLayout {
                                                           spacing: 0

                                                           Label {
                                                               objectName:
                                                               "objectEditorDependenciesNote"
                                                               Layout.fillWidth: true
                                                               Layout.margins: Theme.space.s
                                                               Layout.leftMargin: Theme.space.l
                                                               text: objectEditor.dependenciesError
                                                                     !== "" ? objectEditor.dependenciesError :
                                                                              objectEditor.driverId
                                                                              === "sqlite" ? qsTr(
                                                                                                 "SQLite keeps no dependencies: these are the tables and views the SQL names. Double-click one to open it.") :
                                                                                             qsTr("Double-click one to open it.")
                                                               color: Theme.color.textMuted
                                                               font: Theme.font.uiSmall
                                                               wrapMode: Text.Wrap
                                                           }

                                                           StructureList {
                                                               objectName:
                                                               "objectEditorDependencies"
                                                               Layout.fillWidth: true
                                                               Layout.fillHeight: true
                                                               emptyText: objectEditor.loaded
                                                                          && objectEditor.dependenciesError
                                                                          === "" ? qsTr(
                                                                                       "Nothing uses it, and it uses no table or view") :
                                                                                   ""
                                                               columns: [
                                                                   {
                                                                       title: qsTr("Relation"),
                                                                       width: 110,
                                                                       muted: true
                                                                   },
                                                                   {
                                                                       title: qsTr("Object"),
                                                                       width: 0
                                                                   },
                                                                   {
                                                                       title: objectEditor.driverId
                                                                              === "postgres" ? qsTr(
                                                                                                   "Schema") :
                                                                                               qsTr("Database"),
                                                                       width: 160,
                                                                       muted: true
                                                                   }
                                                               ]
                                                               rows: objectEditor.dependencies.map(
                                                                         d => [d.usedBy ? qsTr(
                                                                                              "Used by") :
                                                                                          qsTr("Uses"),
                                                                         {
                                                                             parts: [
                                                                                 {
                                                                                     icon: d.icon,
                                                                                     iconColor:
                                                                                     Theme.color[Theme.objectColorKey(
                                                                                                     d.icon)]
                                                                                     ?? Theme.color.textSecondary,
                                                                                     text: d.name
                                                                                 }
                                                                             ]
                                                                         },
                                                                         d.schema])
                                                               onActivated: row
                                                                            => root.openDependency(
                                                                                   objectEditor.dependencies[row].path)
                                                           }
                                                       }

                                                       PrivilegeGrid {
                                                           objectName: "privilegeGrid"
                                                           editor: objectEditor
                                                       }

                                                       ColumnLayout {
                                                           spacing: 0

                                                           RowLayout {
                                                               Layout.fillWidth: true
                                                               Layout.margins: Theme.space.s
                                                               spacing: Theme.space.s

                                                               Label {
                                                                   Layout.fillWidth: true
                                                                   text: objectEditor.ddlError
                                                                         !== "" && root.changeCount
                                                                         === 0 ? objectEditor.ddlError :
                                                                                 objectEditor.handEdited
                                                                                 ? qsTr("Typed by hand: runs as written.") :
                                                                                   root.changeCount
                                                                                   > 0 ? qsTr(
                                                                                             "What Apply runs. Type here to edit it by hand.") :
                                                                                         qsTr("The object as the server has it now. Type here to edit it by hand.")
                                                                   color: objectEditor.ddlError
                                                                          !== "" && root.changeCount
                                                                          === 0 ? Theme.color.danger :
                                                                                  Theme.color.textMuted
                                                                   font: Theme.font.uiSmall
                                                                   elide: Text.ElideRight
                                                               }

                                                               Button {
                                                                   small: true
                                                                   text: qsTr("Copy")
                                                                   enabled: objectEditor.ddl !== ""
                                                                   onClicked: ObjectTree.copyText(
                                                                                  objectEditor.ddl)
                                                               }

                                                               Button {
                                                                   objectName:
                                                                   "objectEditorDdlOpenInQuery"
                                                                   small: true
                                                                   text: qsTr("Open in Query Tab")
                                                                   // A password is only sent by Apply.
                                                                   enabled: objectEditor.ddl !== ""
                                                                            && !objectEditor.secret
                                                                   onClicked: root.openInQuery(
                                                                                  objectEditor.ddl)
                                                               }
                                                           }

                                                           SqlEditor {
                                                               id: ddlEditor

                                                               property bool syncing: false

                                                               // Follows what Apply would run without echoing it back as a hand edit.
                                                               function sync() {
                                                                   if (text === objectEditor.ddl)
                                                                       return;
                                                                   syncing = true;
                                                                   text = objectEditor.ddl;
                                                                   syncing = false;
                                                               }

                                                               objectName: "objectEditorDdl"
                                                               Layout.fillWidth: true
                                                               Layout.fillHeight: true
                                                               readOnly: !objectEditor.loaded
                                                                         || objectEditor.lockReason
                                                                         !== "" || objectEditor.applying
                                                               driverId: objectEditor.driverId
                                                               sessionId: root.sessionId
                                                               database: (root.path.find(p
                                                                                         => p.kind
                                                                                            === "database")
                                                                          ?? {}).name ?? ""
                                                               onTextChanged: if (!syncing && text
                                                                                  !== objectEditor.ddl)
                                                               objectEditor.setDdl(text)
                                                               Component.onCompleted: sync()

                                                               Connections {
                                                                   target: objectEditor

                                                                   function onEditsChanged() {
                                                                       ddlEditor.sync();
                                                                   }

                                                                   function onDefinitionChanged() {
                                                                       ddlEditor.sync();
                                                                   }
                                                               }
                                                           }
                                                       }
                                                   }

                                                   // Staged changes: count or the failure, Show SQL, Discard, Open in Query Tab, Apply.
                                                   Rectangle {
                                                       objectName: "objectEditorStaged"
                                                       Layout.fillWidth: true
                                                       implicitHeight: stagedColumn.implicitHeight
                                                       visible: root.changeCount > 0
                                                                || objectEditor.applyError !== ""
                                                       color: Theme.color.bgSurface

                                                       Rectangle {
                                                           width: parent.width
                                                           height: 1
                                                           color: Theme.color.borderDefault
                                                       }

                                                       ColumnLayout {
                                                           id: stagedColumn

                                                           anchors.left: parent.left
                                                           anchors.right: parent.right
                                                           spacing: 0

                                                           Rectangle {
                                                               Layout.fillWidth: true
                                                               implicitHeight: Theme.size.toolbar
                                                               color: objectEditor.applyError
                                                                      !== "" ? Theme.color.dangerSubtle :
                                                                               Theme.color.warningSubtle

                                                               RowLayout {
                                                                   anchors.fill: parent
                                                                   anchors.leftMargin: Theme.space.s
                                                                   anchors.rightMargin:
                                                                   Theme.space.s
                                                                   spacing: Theme.space.s

                                                                   OwlIcon {
                                                                       name: objectEditor.applyError
                                                                             !== "" ? "alert-circle" :
                                                                                      "pencil"
                                                                       size: Theme.size.iconSmall
                                                                       color: objectEditor.applyError
                                                                              !== "" ? Theme.color.danger :
                                                                                       Theme.color.warning
                                                                   }

                                                                   Label {
                                                                       objectName:
                                                                       "objectEditorStagedText"
                                                                       Layout.fillWidth: true
                                                                       text: objectEditor.applyError
                                                                             !== "" ? qsTr(
                                                                                          "Apply failed: %1").arg(
                                                                                          objectEditor.applyError) :
                                                                                      objectEditor.handEdited
                                                                                      ? qsTr("DDL edited by hand") :
                                                                                        qsTr("%n change(s) staged",
                                                                                             "", root.changeCount)
                                                                       color: objectEditor.applyError
                                                                              !== "" ? Theme.color.danger :
                                                                                       Theme.color.textPrimary
                                                                       elide: Text.ElideRight
                                                                   }

                                                                   BusyIndicator {
                                                                       visible: objectEditor.applying
                                                                       running: visible
                                                                       Layout.preferredWidth:
                                                                       Theme.size.iconSmall
                                                                       Layout.preferredHeight:
                                                                       Theme.size.iconSmall
                                                                   }

                                                                   Button {
                                                                       objectName:
                                                                       "objectEditorPreviewToggle"
                                                                       small: true
                                                                       variant: "ghost"
                                                                       visible: root.changeCount > 0
                                                                       text: previewPane.shown
                                                                             ? qsTr("Hide SQL") :
                                                                               qsTr("Show SQL")
                                                                       onClicked: previewPane.shown
                                                                                  = !previewPane.shown
                                                                   }

                                                                   Button {
                                                                       objectName:
                                                                       "objectEditorDiscard"
                                                                       small: true
                                                                       text: qsTr("Discard")
                                                                       enabled: root.changeCount
                                                                                > 0 && !objectEditor.applying
                                                                       onClicked:
                                                                       objectEditor.discard()
                                                                   }

                                                                   Button {
                                                                       objectName:
                                                                       "objectEditorOpenInQuery"
                                                                       small: true
                                                                       text: qsTr(
                                                                                 "Open in Query Tab")
                                                                       enabled: objectEditor.statements.length
                                                                                > 0 && !objectEditor.secret
                                                                       ToolTip.text:
                                                                       objectEditor.secret ? qsTr(
                                                                                                 "The password is only sent by Apply") :
                                                                                             ""
                                                                       onClicked: root.openInQuery(
                                                                                      root.previewSql(
                                                                                          ))
                                                                   }

                                                                   Button {
                                                                       objectName:
                                                                       "objectEditorApply"
                                                                       small: true
                                                                       variant: "primary"
                                                                       text: qsTr("Apply")
                                                                       enabled: objectEditor.statements.length
                                                                                > 0 && !objectEditor.applying
                                                                       onClicked: root.confirmApply(
                                                                                      )
                                                                   }
                                                               }
                                                           }

                                                           // The statement that failed.
                                                           Label {
                                                               objectName:
                                                               "objectEditorFailedStatement"
                                                               Layout.fillWidth: true
                                                               Layout.margins: Theme.space.s
                                                               visible: objectEditor.applyError
                                                                        !== "" && objectEditor.failedStatement
                                                                        !== ""
                                                               text: objectEditor.failedStatement
                                                               font: Theme.font.code
                                                               color: Theme.color.danger
                                                               wrapMode: Text.Wrap
                                                               maximumLineCount: 4
                                                               elide: Text.ElideRight
                                                           }

                                                           ColumnLayout {
                                                               id: previewPane

                                                               property bool shown: true

                                                               Layout.fillWidth: true
                                                               Layout.margins: Theme.space.s
                                                               visible: shown && root.changeCount
                                                                        > 0
                                                               spacing: Theme.space.xs

                                                               Label {
                                                                   objectName:
                                                                   "objectEditorPreviewError"
                                                                   Layout.fillWidth: true
                                                                   visible: objectEditor.previewError
                                                                            !== ""
                                                                   text: objectEditor.previewError
                                                                   color: Theme.color.danger
                                                                   wrapMode: Text.Wrap
                                                               }

                                                               Repeater {
                                                                   model: objectEditor.destructive

                                                                   delegate: Label {
                                                                       required property string modelData

                                                                       Layout.fillWidth: true
                                                                       text: "⚠ " + modelData
                                                                       color: Theme.color.danger
                                                                       wrapMode: Text.Wrap
                                                                   }
                                                               }

                                                               Label {
                                                                   Layout.fillWidth: true
                                                                   visible: objectEditor.statements.length
                                                                            > 0
                                                                   text: objectEditor.transactional
                                                                         ? qsTr("Runs in one transaction: all of it or none.") :
                                                                           objectEditor.statements.length
                                                                           > 1 ? qsTr(
                                                                                     "Runs one statement after the other: if one fails, those before it stay applied.") :
                                                                                 qsTr("Runs as one statement: all of it or none.")
                                                                   font: Theme.font.uiSmall
                                                                   color: Theme.color.textMuted
                                                               }

                                                               // The DDL tab already shows the statements; here only while it isn't open.
                                                               ScrollView {
                                                                   Layout.fillWidth: true
                                                                   Layout.preferredHeight: 150
                                                                   visible: objectEditor.statements.length
                                                                            > 0 && sections.currentIndex
                                                                            !== root.ddlSection

                                                                   TextArea {
                                                                       id: previewText

                                                                       objectName:
                                                                       "objectEditorPreview"
                                                                       readOnly: true
                                                                       selectByMouse: true
                                                                       font: Theme.font.code
                                                                       text: root.previewSql()
                                                                   }
                                                               }

                                                               CodeHighlighter {
                                                                   textDocument:
                                                                   previewText.textDocument
                                                                   language: "sql:"
                                                                             + objectEditor.driverId
                                                                   dark: Theme.dark
                                                               }
                                                           }
                                                       }
                                                   }
                                               }

                                               Component {
                                                   id: viewFormComponent

                                                   ViewForm {
                                                       objectName: "viewForm"
                                                       editor: objectEditor
                                                   }
                                               }

                                               Component {
                                                   id: routineFormComponent

                                                   RoutineForm {
                                                       objectName: "routineForm"
                                                       editor: objectEditor
                                                   }
                                               }

                                               Component {
                                                   id: triggerFormComponent

                                                   TriggerForm {
                                                       objectName: "triggerForm"
                                                       editor: objectEditor
                                                       onOpenFunction: path => root.openDependency(
                                                                                   path)
                                                   }
                                               }

                                               Component {
                                                   id: typeFormComponent

                                                   TypeForm {
                                                       objectName: "typeForm"
                                                       editor: objectEditor
                                                   }
                                               }

                                               Component {
                                                   id: roleFormComponent

                                                   RoleForm {
                                                       objectName: "roleForm"
                                                       editor: objectEditor
                                                   }
                                               }

                                               Component {
                                                   id: extensionFormComponent

                                                   ExtensionForm {
                                                       objectName: "extensionForm"
                                                       editor: objectEditor
                                                   }
                                               }

                                               Component {
                                                   id: sequenceFormComponent

                                                   SequenceForm {
                                                       objectName: "sequenceForm"
                                                       editor: objectEditor
                                                   }
                                               }

                                               Component {
                                                   id: eventFormComponent

                                                   EventForm {
                                                       objectName: "eventForm"
                                                       editor: objectEditor
                                                   }
                                               }

                                               Menu {
                                                   id: moreMenu

                                                   MenuItem {
                                                       objectName: "objectEditorRename"
                                                       text: qsTr("Rename…")
                                                       // PostgreSQL can't rename an extension.
                                                       visible: !root.isExtension
                                                       height: visible ? implicitHeight : 0
                                                       enabled: objectEditor.lockReason === ""
                                                       onTriggered: root.renameRequested()
                                                   }
                                                   MenuItem {
                                                       objectName: "objectEditorDrop"
                                                       text: qsTr("Drop…")
                                                       enabled: objectEditor.connected
                                                       onTriggered: root.dropRequested()
                                                   }
                                                   MenuItem {
                                                       text: qsTr("Copy DDL")
                                                       enabled: objectEditor.ddl !== ""
                                                       onTriggered: ObjectTree.copyText(
                                                                        objectEditor.ddl)
                                                   }
                                               }

                                               ConfirmDialog {
                                                   id: reloadDialog

                                                   title: qsTr("Reload Definition")
                                                   text: qsTr(
                                                             "Reload the definition? The %n staged change(s) are discarded.",
                                                             "", root.changeCount)
                                                   confirmText: qsTr("Reload")
                                                   anchors.centerIn: parent
                                                   onConfirmed: objectEditor.reload()
                                               }

                                               // Production, or a step that loses something (decision 213): the SQL first; on production a
                                               // destructive one needs the tick.
                                               Dialog {
                                                   id: applyDialog

                                                   readonly property bool needsTick: root.isProd
                                                                                     && objectEditor.destructive.length
                                                                                     > 0

                                                   objectName: "objectEditorApplyDialog"
                                                   title: root.isProd ? qsTr(
                                                                            "Apply on production?") :
                                                                        qsTr("Apply Changes?")
                                                   modal: true
                                                   width: 560
                                                   anchors.centerIn: parent
                                                   onAccepted: objectEditor.apply()

                                                   ColumnLayout {
                                                       anchors.fill: parent
                                                       spacing: Theme.space.s

                                                       Label {
                                                           Layout.fillWidth: true
                                                           wrapMode: Text.Wrap
                                                           text: root.isProd ? qsTr(
                                                                                   "“%1” is a production session. These statements run:").arg(
                                                                                   Sessions.info(
                                                                                       root.sessionId).name
                                                                                   ?? "") : qsTr(
                                                                                   "These statements run:")
                                                       }

                                                       Repeater {
                                                           model: objectEditor.destructive

                                                           delegate: Label {
                                                               required property string modelData

                                                               Layout.fillWidth: true
                                                               text: "⚠ " + modelData
                                                               color: Theme.color.danger
                                                               wrapMode: Text.Wrap
                                                           }
                                                       }

                                                       ScrollView {
                                                           Layout.fillWidth: true
                                                           Layout.preferredHeight: 200

                                                           TextArea {
                                                               objectName: "objectEditorApplySql"
                                                               readOnly: true
                                                               selectByMouse: true
                                                               font: Theme.font.code
                                                               wrapMode: TextEdit.Wrap
                                                               text: root.previewSql()
                                                           }
                                                       }

                                                       CheckBox {
                                                           id: applyTick

                                                           objectName: "objectEditorApplyTick"
                                                           visible: applyDialog.needsTick
                                                           text: qsTr(
                                                                     "I understand what these statements drop")
                                                       }
                                                   }

                                                   footer: DialogButtonBox {
                                                       Button {
                                                           text: qsTr("Cancel")
                                                           DialogButtonBox.buttonRole:
                                                           DialogButtonBox.RejectRole
                                                       }

                                                       Button {
                                                           objectName: "objectEditorApplyConfirm"
                                                           text: qsTr("Apply")
                                                           variant: objectEditor.destructive.length
                                                                    > 0 ? "danger" : "primary"
                                                           enabled: !applyDialog.needsTick
                                                                    || applyTick.checked
                                                           DialogButtonBox.buttonRole:
                                                           DialogButtonBox.AcceptRole
                                                       }
                                                   }
                                               }
                                           }
