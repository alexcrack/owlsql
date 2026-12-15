// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sessionimport.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace owl::app {

// Reads connections from another tool's file into an ImportBundle (app-store.md §6, decisions
// 085, 222); applyImport() then merges it. One subclass per format; connectionImporters() lists
// them, and importerFor() picks the one that recognizes a file, so the user just chooses a file.
class ConnectionImporter
{
public:
    virtual ~ConnectionImporter() = default;

    // Stored in SessionInfo::importedFrom: "json", "pgpass", "mycnf", "heidisql", "pgadmin",
    // "dbeaver", "workbench".
    virtual QString id() const = 0;
    // For people: "DBeaver".
    virtual QString name() const = 0;
    // File dialog patterns ("*.xml"), and which file to choose, for people.
    virtual QStringList filePatterns() const = 0;
    virtual QString fileHint() const = 0;
    // Whether `bytes` (read from `path`) is this format. Cheap: looks at the name and the start.
    virtual bool recognizes(const QString &path, const QByteArray &bytes) const = 0;
    // The connections in `bytes`. `path` locates files next to it (DBeaver's credentials,
    // pgAdmin's password file). Entries that can't be imported become warnings.
    virtual Result<ImportBundle> read(const QString &path, const QByteArray &bytes) const = 0;
    // Where the tool keeps its connections on this computer, whether or not they exist.
    virtual QStringList defaultFiles() const { return {}; }

protected:
    ConnectionImporter() = default;
    ConnectionImporter(const ConnectionImporter &) = default;
    ConnectionImporter &operator=(const ConnectionImporter &) = default;
    ConnectionImporter(ConnectionImporter &&) = default;
    ConnectionImporter &operator=(ConnectionImporter &&) = default;
};

// Every importer, the most specific formats first (as importerFor() tries them).
const QList<const ConnectionImporter *> &connectionImporters();
const ConnectionImporter *importerById(const QString &id);
// The importer that recognizes the file; nullptr if none does.
const ConnectionImporter *importerFor(const QString &path, const QByteArray &bytes);

// A connection file found on this computer.
struct ImportCandidate
{
    const ConnectionImporter *importer = nullptr;
    QString path;
};
// The importers' default files that exist here.
QList<ImportCandidate> importCandidates();

// Helpers for importers.
namespace importing {
// A folder path ("Prod/EU") as bundle folders, created once each; returns the last one's id
// ("" for an empty path). Ids are `prefix` + the path: they only link sessions to folders.
QString folderFor(ImportBundle &bundle, const QString &prefix, const QStringList &path);
// A session named `name` for `params` (the password moves out of params).
ImportedSession session(ConnectionParams params, const QString &name, const QString &source);
// `path`'s sibling `fileName` ("" when there is none).
QString sibling(const QString &path, const QString &fileName);
// The source's SSH tunnel for `s` (ssh-tunnels.md §6), with the SSH password or the key's
// passphrase when the source has it. Warns about a key file that isn't on this computer or is
// PuTTY's format; without a host, the tunnel is left out with a warning.
void setTunnel(ImportedSession &s, SshOptions ssh, const QString &secret = {});
} // namespace importing

} // namespace owl::app
