// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/result.h"
#include "sessioninfo.h"

#include <QByteArray>
#include <QHash>
#include <QJsonDocument>

namespace owl {
class DriverRegistry;
}

namespace owl::app {

class SecretStore;
class SessionStore;

enum class ConflictPolicy : quint8 { KeepBoth, Replace, Skip };

// Sessions coming from outside: a team export, a connection URL, ~/.pgpass, ~/.my.cnf
// (app-store.md §6, decision 085). Every source produces an ImportBundle; applyImport() merges it.
struct ImportedSession
{
    SessionInfo info;
    QString password; // from the source (URL, .pgpass, .my.cnf); never from JSON exports
    // The SSH password or key passphrase, when the source has it (DBeaver, HeidiSQL).
    QString sshSecret;
    QStringList warnings; // about this session: an SSH tunnel left out, a missing file…
};

// An entry of the source that isn't imported: an engine OwlSql doesn't have, no host…
struct SkippedEntry
{
    QString name;
    QString reason;
};

struct ImportBundle
{
    QList<FolderInfo> folders;
    QList<ImportedSession> sessions;
    QList<SkippedEntry> skipped;
    QStringList warnings; // about the whole source: unreadable credentials, bad lines…
};

// *.owlsql-sessions.json, format "owlsql-sessions" version 1. Secrets are never written.
QJsonDocument exportSessions(const QList<FolderInfo> &folders, const QList<SessionInfo> &sessions);
// Keychain secret modes become "ask": the secrets stayed on the other machine.
Result<ImportBundle> importSessionsJson(const QByteArray &json);

// One session from a URL any registered driver understands ("postgresql://…", "mysql://…", a
// .db path). Named after its user, host and database.
Result<ImportBundle> importFromUrl(const DriverRegistry &drivers, const QString &url);

// libpq's password file: hostname:port:database:username:password, "\" escapes ":" and "\".
// Lines with a wildcard host or user are skipped (they are not a connection).
ImportBundle importPgpass(const QString &text);

// MySQL option file: [client] / [mysql] give one session, every [client<suffix>] group another
// (with [client]'s values as defaults). !include directives are reported, not followed.
ImportBundle importMyCnf(const QString &text);

// The stored session `imported` would duplicate: the same id, or (imports without ids: other
// tools' files) the same name, driver and connection — what importing the same file again
// finds. "" if none.
QString existingSessionFor(const SessionStore &store, const SessionInfo &imported);

// Writes the bundle's folders and sessions and stores provided passwords in `secrets` (password
// mode "keychain"; "ask" when there is no keychain). Sessions that exist (existingSessionFor())
// follow `policy`; folders are merged by id, then by name under the same parent. Returns the
// sessions written.
Result<QList<SessionInfo>> applyImport(SessionStore &store, SecretStore *secrets,
                                       const ImportBundle &bundle,
                                       ConflictPolicy policy = ConflictPolicy::KeepBoth);

// Which of a bundle's sessions to import, and how (the import dialog, design-system.md §8.7).
struct ImportSelection
{
    QList<qsizetype> sessions; // indexes into ImportBundle::sessions
    QHash<qsizetype, ConflictPolicy> policies; // per session that exists; `policy` otherwise
    ConflictPolicy policy = ConflictPolicy::KeepBoth;
    QString parentFolderId; // the bundle's top-level folders and sessions go there ("": root)
};

// The selected sessions only, and only the folders that hold them.
Result<QList<SessionInfo>> applyImport(SessionStore &store, SecretStore *secrets,
                                       const ImportBundle &bundle,
                                       const ImportSelection &selection);

} // namespace owl::app
