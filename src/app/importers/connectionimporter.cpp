// SPDX-License-Identifier: GPL-3.0-or-later
#include "importers/connectionimporter.h"

#include "importers/builtinimporters.h"
#include "importers/dbeaverimporter.h"
#include "importers/heidisqlimporter.h"
#include "importers/pgadminimporter.h"
#include "importers/workbenchimporter.h"

#include <QDir>
#include <QFileInfo>

using namespace Qt::StringLiterals;

namespace owl::app {

const QList<const ConnectionImporter *> &connectionImporters()
{
    // Specific formats first: .pgpass is recognized by its line shape, which others may have.
    static const WorkbenchImporter workbench;
    static const HeidiSqlImporter heidisql;
    static const DBeaverImporter dbeaver;
    static const PgAdminImporter pgadmin;
    static const OwlSqlImporter owlsql;
    static const MyCnfImporter mycnf;
    static const PgpassImporter pgpass;
    static const QList<const ConnectionImporter *> all{&owlsql,  &workbench, &heidisql, &dbeaver,
                                                       &pgadmin, &mycnf,     &pgpass};
    return all;
}

const ConnectionImporter *importerById(const QString &id)
{
    for (const ConnectionImporter *importer : connectionImporters()) {
        if (importer->id() == id)
            return importer;
    }
    return nullptr;
}

const ConnectionImporter *importerFor(const QString &path, const QByteArray &bytes)
{
    for (const ConnectionImporter *importer : connectionImporters()) {
        if (importer->recognizes(path, bytes))
            return importer;
    }
    return nullptr;
}

QList<ImportCandidate> importCandidates()
{
    QList<ImportCandidate> out;
    for (const ConnectionImporter *importer : connectionImporters()) {
        for (const QString &file : importer->defaultFiles()) {
            if (QFileInfo(file).isFile())
                out.append({.importer = importer, .path = QDir::toNativeSeparators(file)});
        }
    }
    return out;
}

namespace importing {

QString folderFor(ImportBundle &bundle, const QString &prefix, const QStringList &path)
{
    QString parent;
    QString id;
    for (qsizetype i = 0; i < path.size(); ++i) {
        const QString name = path.at(i).trimmed();
        if (name.isEmpty())
            continue;
        id = prefix + path.first(i + 1).join(u'/');
        const bool known = std::ranges::any_of(bundle.folders,
                                               [&id](const FolderInfo &f) { return f.id == id; });
        if (!known) {
            bundle.folders.append({.id = id,
                                   .parentId = parent,
                                   .name = name,
                                   .position = static_cast<int>(bundle.folders.size()),
                                   .expanded = true});
        }
        parent = id;
    }
    return id;
}

ImportedSession session(ConnectionParams params, const QString &name, const QString &source)
{
    ImportedSession s;
    s.password = params.password;
    params.password.clear();
    s.info.driverId = params.driverId;
    s.info.name = name;
    s.info.params = std::move(params);
    s.info.importedFrom = source;
    s.info.secretModes.insert(secret::Password,
                              s.password.isEmpty() ? SecretMode::Ask : SecretMode::Keychain);
    return s;
}

void setTunnel(ImportedSession &s, SshOptions ssh, const QString &secret)
{
    ssh.host = ssh.host.trimmed();
    if (ssh.host.isEmpty()) {
        s.warnings << QObject::tr("Uses an SSH tunnel, but its server isn't in the file: set it "
                                  "up on the SSH tab");
        return;
    }
    if (ssh.port == 0)
        ssh.port = 22;
    if (ssh.auth == SshOptions::Auth::Key) {
        if (ssh.keyFile.endsWith(u".ppk"_s, Qt::CaseInsensitive))
            s.warnings << QObject::tr("The SSH key %1 is in PuTTY's format: convert it with "
                                      "PuTTYgen (Export OpenSSH key)")
                              .arg(ssh.keyFile);
        else if (const QString key = expandHome(ssh.keyFile);
                 !key.isEmpty() && !QFileInfo::exists(key))
            s.warnings << QObject::tr("SSH key file not found: %1").arg(ssh.keyFile);
    }
    s.info.ssh = std::move(ssh);
    s.sshSecret = secret;
}

QString sibling(const QString &path, const QString &fileName)
{
    if (path.isEmpty())
        return {};
    const QString file = QFileInfo(path).dir().filePath(fileName);
    return QFileInfo(file).isFile() ? file : QString();
}

} // namespace importing

} // namespace owl::app
