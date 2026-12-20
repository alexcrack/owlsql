// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/connectionworker.h"
#include "sessionimport.h"
#include "sessioninfo.h"
#include "sshtunnel.h"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QUrl>

#include <memory>
#include <optional>

namespace owl {
class ConnectionWorker;
class DriverRegistry;
class IDriver;
class IDialect;
} // namespace owl

namespace owl::app {

class SecretStore;
class Session;
class SessionListModel;
class SessionStore;

// The session manager behind the Welcome tab (decisions 065, 166–170), as the QML singleton
// `Sessions`. Editing works on drafts — plain maps the form binds to:
//   { id, name, driverId, folderId, level, tag, notes, startupScript, readOnly, savePassword,
//     hasStoredPassword, values: { <form key>: value } }
// Open sessions are Session objects keyed by session id; the "active" one is shown in the
// status bar and decides the prod frame.
class SessionManager : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Sessions)
    QML_SINGLETON
    Q_PROPERTY(owl::app::SessionListModel *model READ model CONSTANT FINAL)
    Q_PROPERTY(bool available READ isAvailable CONSTANT FINAL)
    Q_PROPERTY(QVariantList drivers READ drivers CONSTANT FINAL)
    Q_PROPERTY(QVariantList folders READ folders NOTIFY foldersChanged FINAL)
    Q_PROPERTY(bool keychainAvailable READ keychainAvailable CONSTANT FINAL)
    Q_PROPERTY(QStringList openSessions READ openSessions NOTIFY openSessionsChanged FINAL)
    Q_PROPERTY(QString activeSession READ activeSession WRITE setActiveSession NOTIFY
                   activeSessionChanged FINAL)
    Q_PROPERTY(QVariantMap activeInfo READ activeInfo NOTIFY activeSessionChanged FINAL)
    Q_PROPERTY(bool testing READ isTesting NOTIFY testingChanged FINAL)

public:
    // `store` may be null (no owlsql.db): the manager is then empty and refuses edits.
    SessionManager(SessionStore *store, DriverRegistry *drivers, SecretStore *secrets,
                   QObject *parent = nullptr);
    ~SessionManager() override;

    static SessionManager *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    SessionListModel *model() const { return m_model.get(); }
    bool isAvailable() const { return m_store != nullptr; }
    QVariantList drivers() const;
    QVariantList folders() const; // [{ id, name, depth }] in tree order, for pickers
    bool keychainAvailable() const;
    QStringList openSessions() const { return m_openOrder; }
    QString activeSession() const { return m_active; }
    void setActiveSession(const QString &id);
    QVariantMap activeInfo() const { return info(m_active); }
    bool isTesting() const { return m_testWorker != nullptr; }
    // OwlSql's known_hosts file for SSH tunnels (ssh-tunnels.md §4), given to each session.
    void setSshKnownHostsFile(const QString &file) { m_knownHostsFile = file; }

    // --- Editing ---------------------------------------------------------------------------------
    // The driver's connection form: [{ key, type, label, group, default, choices:[{value, label}],
    // required, minimum, maximum, placeholder, help, visibleWhenKey, visibleWhenValue }].
    Q_INVOKABLE QVariantList form(const QString &driverId) const;
    Q_INVOKABLE QVariantMap newDraft(const QString &driverId, const QString &folderId = {}) const;
    Q_INVOKABLE QVariantMap draft(const QString &sessionId) const;
    // A draft from a connection URL; { error } when no driver understands it.
    Q_INVOKABLE QVariantMap draftFromUrl(const QString &url, const QString &folderId = {}) const;
    // Field key → message; empty when the draft can be saved. "name" for the session name.
    Q_INVOKABLE QVariantMap validate(const QVariantMap &draft) const;
    // { ok, id, error }. A typed password goes to the keychain (savePassword) or is asked for
    // on every connect.
    Q_INVOKABLE QVariantMap save(const QVariantMap &draft);
    Q_INVOKABLE bool remove(const QString &sessionId);
    Q_INVOKABLE QString duplicate(const QString &sessionId);
    Q_INVOKABLE QString addFolder(const QString &name, const QString &parentId = {});
    Q_INVOKABLE bool renameFolder(const QString &folderId, const QString &name);
    Q_INVOKABLE bool removeFolder(const QString &folderId);
    Q_INVOKABLE void setFolderExpanded(const QString &folderId, bool expanded);
    Q_INVOKABLE bool moveSession(const QString &sessionId, const QString &folderId, int position);
    // Connects with the draft's settings on a throwaway connection; ends with testFinished().
    Q_INVOKABLE void test(const QVariantMap &draft);
    Q_INVOKABLE void cancelTest();
    // A file dialog's URL as a native path (for path fields).
    Q_INVOKABLE static QString localPath(const QUrl &url);

    // --- Import / export -------------------------------------------------------------------------
    // Where connections can be imported from (the import dialog's first step, design-system.md
    // §8.7): every format, one row per file found on this computer, found ones first.
    // [{ id, name, hint, filters, path, count, error }]; path is "" for a format not found here,
    // count how many connections a found file holds (-1 if it can't be read: see error).
    Q_INVOKABLE QVariantList importSources() const;
    // Reads a connections file in any format a ConnectionImporter recognizes (decision 222) and
    // keeps it for applyImport(): { ok, error, source, sourceName, keychain, rows, skipped,
    // warnings }. rows: [{ index, name, driverId, driverName, endpoint, folder, hasPassword,
    // status ("new" | "exists"), existingName, policy (the default: "replace" | "skip"),
    // warnings }]; skipped: [{ name, reason }].
    Q_INVOKABLE QVariantMap inspectImport(const QUrl &file);
    // The same for a native path (a source from importSources()).
    Q_INVOKABLE QVariantMap inspectImportPath(const QString &path);
    // File dialog filters for every format that can be imported.
    Q_INVOKABLE QStringList importFilters() const;
    // Imports the rows (indexes) of the inspected file. policies: { index: "replace" | "keepBoth"
    // | "skip" } for rows that exist. Into folderId, or a top-level folder newFolderName (reused
    // if there is one), or the top level when both are "". { ok, error, imported, skipped, ids,
    // folderName }.
    Q_INVOKABLE QVariantMap applyImport(const QVariantList &rows, const QVariantMap &policies,
                                        const QString &folderId, const QString &newFolderName);
    // Writes the given sessions (all when empty) and their folders. { ok, error, exported }.
    Q_INVOKABLE QVariantMap exportTo(const QUrl &file, const QStringList &sessionIds = {});

    // --- Open sessions ---------------------------------------------------------------------------
    Q_INVOKABLE void open(const QString &sessionId);
    // Answers passwordRequested: the secret the session is asking for.
    Q_INVOKABLE void providePassword(const QString &sessionId, const QString &password,
                                     bool remember) const;
    // Answers hostKeyRequested: trusts the SSH server's key (OwlSql's known_hosts) and connects
    // again — the session, or the Test when `requestId` is "".
    Q_INVOKABLE void trustHostKey(const QString &requestId);
    Q_INVOKABLE void close(const QString &sessionId);
    // Disconnect from the UI: straight away, or closeConfirmationNeeded when transactions are
    // open (disconnecting rolls them back); the dialog then calls close().
    Q_INVOKABLE void requestClose(const QString &sessionId);
    // Open transactions in a session, or in all open sessions ("": quitting).
    Q_INVOKABLE int openTransactions(const QString &sessionId = {}) const;
    // "" (closed) | "connecting" | "needsPassword" | "needsHostKey" | "connected" | "failed"
    Q_INVOKABLE QString state(const QString &sessionId) const;
    // { id, name, level, tag, state, error, product, version, driverName, driverId, via,
    // multipleDatabases, schemas } — empty when unknown.
    Q_INVOKABLE QVariantMap info(const QString &sessionId) const;
    // The database the user last expanded in the object tree for an open session ("" until
    // then): new query tabs start on it and idle ones follow it.
    Q_INVOKABLE QString currentDatabase(const QString &sessionId) const;
    Q_INVOKABLE void setCurrentDatabase(const QString &sessionId, const QString &database);
    Session *session(const QString &sessionId) const;
    // The dialect of a saved session's engine, open or not; null when unknown.
    const IDialect *dialectOf(const QString &sessionId) const;
    SafetyLevel safetyLevelOf(const QString &sessionId) const;

signals:
    void foldersChanged();
    void openSessionsChanged();
    void activeSessionChanged();
    void currentDatabaseChanged(const QString &sessionId, const QString &database);
    void closeConfirmationNeeded(const QString &sessionId, int transactions);
    void sessionStateChanged(const QString &sessionId);
    // A secret is needed to connect: `title` says which ("Password for prod-pg", "SSH password
    // for deploy@bastion", "Passphrase for ~/.ssh/id_ed25519").
    void passwordRequested(const QString &sessionId, const QString &name, const QString &title);
    // The SSH server's host key is not known (ssh-tunnels.md §4): trustHostKey(requestId) or
    // let it be. `requestId` is the session, or "" for the Test.
    void hostKeyRequested(const QString &requestId, const QString &name, const QString &host,
                          const QString &keyType, const QString &fingerprint);
    void sessionFailed(const QString &sessionId, const QString &message);
    void testingChanged();
    void testFinished(bool ok, const QString &message);
    // Statements and notices of every open session's connections (the Log panel).
    void statementLogged(const QString &sessionId, const QString &connection,
                         const owl::LogEvent &event);
    void noticeLogged(const QString &sessionId, const QString &connection,
                      const owl::ServerMessage &message);

private:
    Result<SessionInfo> infoFromDraft(const QVariantMap &draft, QString *password) const;
    QVariantMap toDraft(const SessionInfo &info, const QString &password = {}) const;
    IDriver *driverFor(const QString &driverId) const;
    void finishTest(bool ok, const QString &message);
    // passwordRequested for what `session` asks.
    void requestSecret(const Session *session);
    void requestHostKey(const QString &requestId, const QString &name, const SshHostKey &key);

    SessionStore *m_store;
    DriverRegistry *m_drivers;
    QPointer<SecretStore> m_secrets;
    std::unique_ptr<SessionListModel> m_model;
    QHash<QString, Session *> m_open; // owned (children)
    QStringList m_openOrder;
    QString m_active;
    QHash<QString, QString> m_currentDatabases; // by open session
    std::unique_ptr<ConnectionWorker> m_testWorker;
    std::shared_ptr<SshTunnel> m_testTunnel; // the Test's, while it runs
    QVariantMap m_testDraft; // run again once its host key is trusted
    std::optional<SshHostKey> m_testHostKey;
    std::optional<ImportBundle> m_pendingImport;
    QString m_knownHostsFile;
};

} // namespace owl::app
