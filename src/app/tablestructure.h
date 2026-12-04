// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/dialect.h"

#include <QObject>
#include <QQmlEngine>
#include <QQmlParserStatus>
#include <QVariantList>

#include <optional>

namespace owl::app {

class Session;
class SessionManager;

// The definition of one table or view for a structure tab (decision 212): its columns, keys,
// indexes, foreign keys, checks and triggers from the catalog (`TableDef`), and its CREATE text
// (`ICatalog::ddl()`), both through the session's catalog cache for that database.
// Editing (decision 212): columns and the table's name and comment are staged against a copy of
// the definition, each column keeping the name it had (so a rename is a RENAME); the dialect's
// tableChanges() turns that into the preview, and apply() runs it on the database's connection.
//   TableStructure { sessionId: tab.sessionId; path: tab.path }
class TableStructure
    : public QObject
    , public QQmlParserStatus
{
    Q_OBJECT
    Q_INTERFACES(QQmlParserStatus)
    QML_ELEMENT
    Q_PROPERTY(QString sessionId READ sessionId WRITE setSessionId NOTIFY targetChanged FINAL)
    Q_PROPERTY(QVariantList path READ path WRITE setPath NOTIFY targetChanged FINAL)
    Q_PROPERTY(bool loading READ isLoading NOTIFY stateChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY stateChanged FINAL)
    Q_PROPERTY(bool connected READ isConnected NOTIFY stateChanged FINAL)
    Q_PROPERTY(bool loaded READ isLoaded NOTIFY definitionChanged FINAL)
    // { schema, name, kind, comment, options }
    Q_PROPERTY(QVariantMap table READ table NOTIFY definitionChanged FINAL)
    // As edited: [{ name, type, nullable, defaultExpr, autoIncrement, generatedExpr, collation,
    //    comment, enumValues, primaryKey (position in the key, 0 = none), foreignKey (bool),
    //    origin (the name it had, "" = new), state ("" | "new" | "edited" | "removed"),
    //    changed (names of the edited fields) }]
    Q_PROPERTY(QVariantList columns READ columns NOTIFY editsChanged FINAL)
    // [{ name, kind: "primary" | "unique" | "index", columns, method, predicate, definition,
    //    constraint (a UNIQUE constraint, not only an index) }]
    Q_PROPERTY(QVariantList indexes READ indexes NOTIFY definitionChanged FINAL)
    // [{ name, columns, refSchema, refTable, refColumns, onUpdate, onDelete }]
    Q_PROPERTY(QVariantList foreignKeys READ foreignKeys NOTIFY definitionChanged FINAL)
    // [{ name, expression }]
    Q_PROPERTY(QVariantList checks READ checks NOTIFY definitionChanged FINAL)
    // [{ name, timing, events, definition }]
    Q_PROPERTY(QVariantList triggers READ triggers NOTIFY definitionChanged FINAL)
    Q_PROPERTY(QString ddl READ ddl NOTIFY ddlChanged FINAL)
    Q_PROPERTY(QString ddlError READ ddlError NOTIFY ddlChanged FINAL)
    Q_PROPERTY(QString driverId READ driverId NOTIFY targetChanged FINAL)
    // Editing: why the structure can't be edited ("" when it can).
    Q_PROPERTY(QString lockReason READ lockReason NOTIFY editsChanged FINAL)
    Q_PROPERTY(bool canReorder READ canReorder NOTIFY editsChanged FINAL) // existing columns
    Q_PROPERTY(QString tableName READ tableName WRITE setTableName NOTIFY editsChanged FINAL)
    Q_PROPERTY(
        QString tableComment READ tableComment WRITE setTableComment NOTIFY editsChanged FINAL)
    Q_PROPERTY(int changeCount READ changeCount NOTIFY editsChanged FINAL)
    // The statements Apply runs, or why there are none (an invalid edit).
    Q_PROPERTY(QStringList statements READ statements NOTIFY editsChanged FINAL)
    Q_PROPERTY(QString previewError READ previewError NOTIFY editsChanged FINAL)
    // What the destructive steps lose ("Deletes column …"); empty when none.
    Q_PROPERTY(QStringList destructive READ destructive NOTIFY editsChanged FINAL)
    Q_PROPERTY(bool transactional READ isTransactional NOTIFY editsChanged FINAL)
    Q_PROPERTY(bool applying READ isApplying NOTIFY applyStateChanged FINAL)
    Q_PROPERTY(QString applyError READ applyError NOTIFY applyStateChanged FINAL)

public:
    explicit TableStructure(QObject *parent = nullptr);
    // For tests: a manager other than the application's.
    TableStructure(SessionManager *sessions, QObject *parent = nullptr);
    ~TableStructure() override;

    QString sessionId() const { return m_sessionId; }
    void setSessionId(const QString &id);
    QVariantList path() const { return m_path.toVariant(); }
    void setPath(const QVariantList &path);
    bool isLoading() const { return m_loading; }
    QString error() const { return m_error; }
    bool isConnected() const;
    bool isLoaded() const { return m_def.has_value(); }
    QVariantMap table() const;
    QVariantList columns() const;
    QVariantList indexes() const;
    QVariantList foreignKeys() const;
    QVariantList checks() const;
    QVariantList triggers() const;
    QString ddl() const { return m_ddl; }
    QString ddlError() const { return m_ddlError; }
    QString driverId() const;
    const std::optional<TableDef> &definition() const { return m_def; }
    QString lockReason() const;
    bool canReorder() const;
    QString tableName() const { return m_name; }
    void setTableName(const QString &name);
    QString tableComment() const { return m_comment; }
    void setTableComment(const QString &comment);
    int changeCount() const;
    QStringList statements() const;
    QString previewError() const;
    QStringList destructive() const;
    bool isTransactional() const;
    bool isApplying() const { return m_applying; }
    QString applyError() const { return m_applyError; }
    // The staged edit as the dialect takes it.
    TableChange change() const;

    // Reads the definition again from the server (the catalog's copy is dropped first). Staged
    // edits are dropped too.
    Q_INVOKABLE void reload();

    // field: "name", "type", "nullable", "defaultExpr", "comment", "autoIncrement" (new
    // columns only). Returns false when the column can't take it (removed, generated…).
    Q_INVOKABLE bool setColumnValue(int row, const QString &field, const QVariant &value);
    // A new column after `row` (-1: at the end; engines that can't reorder: always at the end).
    // Returns its row.
    Q_INVOKABLE int addColumn(int afterRow = -1);
    // A new column is taken out; an existing one is marked removed, or back again.
    Q_INVOKABLE void removeColumn(int row);
    Q_INVOKABLE void revertColumn(int row);
    // One place up (-1) or down (1); false when it can't move there.
    Q_INVOKABLE bool moveColumn(int row, int delta);
    Q_INVOKABLE bool canMove(int row, int delta) const;
    Q_INVOKABLE void discard();
    // Runs the statements on the database's connection; applied() or applyError after.
    Q_INVOKABLE void apply();

    void classBegin() override { }
    void componentComplete() override;

signals:
    void targetChanged();
    void stateChanged();
    void definitionChanged();
    void ddlChanged();
    void editsChanged();
    void applyStateChanged();
    // Apply succeeded; `path` is the table's path now (it changes with a rename).
    void applied(const QVariantList &path);

private:
    Session *session() const;
    void start();
    void watch();
    void sessionStateChanged(const QString &sessionId);
    void setLoading(bool loading);
    void setError(const QString &message);
    void takeDefinition();
    void takeDdl();
    void resetEdits();
    void editsUpdated();
    const IDialect *dialect() const;
    void applyFinished(const QString &error, const ObjectPath &newPath);

    // A column as edited; `origin`: the name it had ("" = new).
    struct EditRow
    {
        ColumnDef column;
        QString origin;
        bool removed = false;
    };

    SessionManager *m_sessions = nullptr;
    QString m_sessionId;
    ObjectPath m_path;
    bool m_complete = false;
    bool m_loading = false;
    bool m_ddlPending = false;
    QString m_error;
    std::optional<TableDef> m_def;
    QString m_ddl;
    QString m_ddlError;
    QList<EditRow> m_rows;
    QString m_name;
    QString m_comment;
    std::optional<Result<DdlPlan>> m_plan; // the preview, rebuilt with every edit
    bool m_applying = false;
    QString m_applyError;
    int m_newColumns = 0; // for "column_N" names
    QMetaObject::Connection m_loaded;
    QMetaObject::Connection m_failed;
    QMetaObject::Connection m_invalidated;
};

} // namespace owl::app
