// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"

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
// (`ICatalog::ddl()`), both through the session's catalog cache for that database. Read-only for
// now; editing builds on the same definition.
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
    // [{ name, type, nullable, defaultExpr, autoIncrement, generatedExpr, collation, comment,
    //    enumValues, primaryKey (position in the key, 0 = none), foreignKey (bool) }]
    Q_PROPERTY(QVariantList columns READ columns NOTIFY definitionChanged FINAL)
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

    // Reads the definition again from the server (the catalog's copy is dropped first).
    Q_INVOKABLE void reload();

    void classBegin() override { }
    void componentComplete() override;

signals:
    void targetChanged();
    void stateChanged();
    void definitionChanged();
    void ddlChanged();

private:
    Session *session() const;
    void start();
    void watch();
    void sessionStateChanged(const QString &sessionId);
    void setLoading(bool loading);
    void setError(const QString &message);
    void takeDefinition();
    void takeDdl();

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
    QMetaObject::Connection m_loaded;
    QMetaObject::Connection m_failed;
    QMetaObject::Connection m_invalidated;
};

} // namespace owl::app
