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

// Drop…, Rename…, Refresh… (materialized views) and Set value… (sequences) of one object from the
// tree or an editor's toolbar (specs/database-objects.md §1): the statement the dialect makes,
// shown before it runs, then run on the database's connection the way the editors apply
// (runDdlPlan()).
//   ObjectAction { id: action }
//   action.prepare(sessionId, path, "drop"); action.cascade = true; action.run()
// A rename reads the object first (a view is renamed through viewChanges(): SQLite drops and
// creates it under the new name); so does a refresh, to know whether CONCURRENTLY can be used,
// and any action on a function or procedure (decision 257): its arguments name the overload.
// "restart" sets a sequence's next value (`value`; empty: its start) with ALTER SEQUENCE …
// RESTART (decision 261). A role (decision 265) is read first too: its drop can give what it
// owns to another role (`reassignTo`, from `roles`) and drop the rest (`dropOwned`) before DROP
// ROLE. A MySQL / MariaDB user or role (decision 266) is read too, with the objects that run as
// it (`definedObjects`), which stop working once it is dropped.
class ObjectAction : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString sessionId READ sessionId NOTIFY targetChanged FINAL)
    Q_PROPERTY(QVariantList path READ path NOTIFY targetChanged FINAL)
    // "drop", "rename", "refresh", "restart"
    Q_PROPERTY(QString action READ action NOTIFY targetChanged FINAL)
    Q_PROPERTY(QString kind READ kind NOTIFY targetChanged FINAL)
    Q_PROPERTY(QString name READ name NOTIFY targetChanged FINAL)
    // DROP … CASCADE is offered.
    Q_PROPERTY(bool canCascade READ canCascade NOTIFY targetChanged FINAL)
    Q_PROPERTY(bool cascade READ cascade WRITE setCascade NOTIFY planChanged FINAL)
    Q_PROPERTY(QString newName READ newName WRITE setNewName NOTIFY planChanged FINAL)
    // Restart: the sequence's next value.
    Q_PROPERTY(QString value READ value WRITE setValue NOTIFY planChanged FINAL)
    // REFRESH … CONCURRENTLY is offered: the materialized view has rows and a unique index on
    // columns only.
    Q_PROPERTY(bool canConcurrently READ canConcurrently NOTIFY stateChanged FINAL)
    Q_PROPERTY(bool concurrently READ concurrently WRITE setConcurrently NOTIFY planChanged FINAL)
    // Dropping a role: the roles its objects can go to (not the predefined ones), REASSIGN
    // OWNED BY … TO `reassignTo` ("" for none) and DROP OWNED BY.
    Q_PROPERTY(QStringList roles READ roles NOTIFY stateChanged FINAL)
    // REASSIGN OWNED / DROP OWNED are offered (PostgreSQL's roles).
    Q_PROPERTY(bool canReassign READ canReassign NOTIFY targetChanged FINAL)
    // Dropping a MySQL account: the views, routines, triggers and events that run as it
    // ("db.name (view)").
    Q_PROPERTY(QStringList definedObjects READ definedObjects NOTIFY stateChanged FINAL)
    Q_PROPERTY(QString reassignTo READ reassignTo WRITE setReassignTo NOTIFY planChanged FINAL)
    Q_PROPERTY(bool dropOwned READ dropOwned WRITE setDropOwned NOTIFY planChanged FINAL)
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
    QString value() const { return m_value; }
    void setValue(const QString &value);
    bool canConcurrently() const;
    bool concurrently() const { return m_concurrently; }
    void setConcurrently(bool concurrently);
    QStringList roles() const { return m_roles; }
    bool canReassign() const;
    QStringList definedObjects() const { return m_definedObjects; }
    QString reassignTo() const { return m_reassignTo; }
    void setReassignTo(const QString &role);
    bool dropOwned() const { return m_dropOwned; }
    void setDropOwned(bool dropOwned);
    bool isLoading() const { return m_loading; }
    QString lockReason() const;
    QStringList statements() const;
    QString previewError() const;
    QStringList destructive() const;
    bool isTransactional() const;
    bool isRunning() const { return m_running; }
    QString error() const { return m_error; }
    QString failedStatement() const { return m_failedStatement; }

    // Starts over on `path` of session `sessionId`: "drop", "rename" (which reads the object,
    // then plans once newName is set), "refresh" or "restart".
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
    // What a rename or drop read of the object, by its kind.
    struct Read
    {
        Result<ViewDef> view;
        Result<RoutineDef> routine;
        Result<TriggerDef> trigger;
        Result<EventDef> event;
        Result<SequenceDef> sequence;
        Result<TypeDef> type;
        Result<RoleDef> role;
        QStringList roles;
        AccountFeatures accounts;
        QStringList definedObjects;
    };
    void loaded(quint64 token, const Read &read);
    bool isRoutine() const;
    bool isAccount() const; // a role or a user
    void finished(const QString &error, const QString &failedSql, const ObjectPath &newPath);

    SessionManager *m_sessions = nullptr;
    QString m_sessionId;
    ObjectPath m_path;
    QString m_action;
    bool m_cascade = false;
    bool m_concurrently = false;
    QString m_newName;
    bool m_loading = false;
    quint64 m_token = 0;
    QString m_loadError;
    std::optional<ViewDef> m_view; // rename, refresh: the view as read
    std::optional<RoutineDef> m_routine; // functions and procedures, as read
    std::optional<TriggerDef> m_trigger; // rename: triggers and events, as read
    std::optional<EventDef> m_event;
    std::optional<SequenceDef> m_sequence;
    std::optional<TypeDef> m_type;
    std::optional<RoleDef> m_role;
    QStringList m_roles;
    AccountFeatures m_accounts;
    QStringList m_definedObjects;
    QString m_reassignTo;
    bool m_dropOwned = false;
    QString m_value;
    std::optional<Result<DdlPlan>> m_plan;
    bool m_running = false;
    QString m_error;
    QString m_failedStatement;
};

} // namespace owl::app
