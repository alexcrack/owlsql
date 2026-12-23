// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/dialect.h"

#include <QObject>
#include <QQmlEngine>
#include <QVariantList>

#include <optional>

namespace owl::app {

class Session;
class SessionManager;

// Drop… and Rename… of one object from the tree or an editor's toolbar
// (specs/database-objects.md §1): the statement the dialect makes, shown before it runs, then
// run on the database's connection the way the editors apply (runDdlPlan()).
//   ObjectAction { id: action }
//   action.prepare(sessionId, path, "drop"); action.cascade = true; action.run()
// A rename reads the object first (a view is renamed through viewChanges(): SQLite drops and
// creates it under the new name).
class ObjectAction : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString sessionId READ sessionId NOTIFY targetChanged FINAL)
    Q_PROPERTY(QVariantList path READ path NOTIFY targetChanged FINAL)
    Q_PROPERTY(QString action READ action NOTIFY targetChanged FINAL) // "drop", "rename"
    Q_PROPERTY(QString kind READ kind NOTIFY targetChanged FINAL)
    Q_PROPERTY(QString name READ name NOTIFY targetChanged FINAL)
    // DROP … CASCADE is offered.
    Q_PROPERTY(bool canCascade READ canCascade NOTIFY targetChanged FINAL)
    Q_PROPERTY(bool cascade READ cascade WRITE setCascade NOTIFY planChanged FINAL)
    Q_PROPERTY(QString newName READ newName WRITE setNewName NOTIFY planChanged FINAL)
    Q_PROPERTY(bool loading READ isLoading NOTIFY stateChanged FINAL)
    // Why it can't be done ("" when it can): read-only session, system object, an engine or
    // kind without it, the object not read.
    Q_PROPERTY(QString lockReason READ lockReason NOTIFY stateChanged FINAL)
    Q_PROPERTY(QStringList statements READ statements NOTIFY planChanged FINAL)
    Q_PROPERTY(QString previewError READ previewError NOTIFY planChanged FINAL)
    Q_PROPERTY(QStringList destructive READ destructive NOTIFY planChanged FINAL)
    Q_PROPERTY(bool transactional READ isTransactional NOTIFY planChanged FINAL)
    Q_PROPERTY(bool running READ isRunning NOTIFY stateChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY stateChanged FINAL)
    Q_PROPERTY(QString failedStatement READ failedStatement NOTIFY stateChanged FINAL)

public:
    explicit ObjectAction(QObject *parent = nullptr);
    // For tests: a manager other than the application's.
    ObjectAction(SessionManager *sessions, QObject *parent = nullptr);

    QString sessionId() const { return m_sessionId; }
    QVariantList path() const { return m_path.toVariant(); }
    QString action() const { return m_action; }
    QString kind() const;
    QString name() const;
    bool canCascade() const;
    bool cascade() const { return m_cascade; }
    void setCascade(bool cascade);
    QString newName() const { return m_newName; }
    void setNewName(const QString &name);
    bool isLoading() const { return m_loading; }
    QString lockReason() const;
    QStringList statements() const;
    QString previewError() const;
    QStringList destructive() const;
    bool isTransactional() const;
    bool isRunning() const { return m_running; }
    QString error() const { return m_error; }
    QString failedStatement() const { return m_failedStatement; }

    // Starts over on `path` of session `sessionId`: "drop" or "rename" (which reads the
    // object, then plans once newName is set).
    Q_INVOKABLE void prepare(const QString &sessionId, const QVariantList &path,
                             const QString &action);
    // Runs the statements; done() or error after.
    Q_INVOKABLE void run();

signals:
    void targetChanged();
    void planChanged();
    void stateChanged();
    // It ran; `path` is the object's path now (renamed), or its old one (dropped).
    void done(const QVariantList &path);

private:
    Session *session() const;
    const IDialect *dialect() const;
    void replan();
    void loaded(quint64 token, const Result<ViewDef> &view);
    void finished(const QString &error, const QString &failedSql, const ObjectPath &newPath);

    SessionManager *m_sessions = nullptr;
    QString m_sessionId;
    ObjectPath m_path;
    QString m_action;
    bool m_cascade = false;
    QString m_newName;
    bool m_loading = false;
    quint64 m_token = 0;
    QString m_loadError;
    std::optional<ViewDef> m_view; // rename: the view as read
    std::optional<Result<DdlPlan>> m_plan;
    bool m_running = false;
    QString m_error;
    QString m_failedStatement;
};

} // namespace owl::app
