// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/result.h"
#include "sessioninfo.h"

#include <QHash>
#include <QString>
#include <QStringList>

#include <optional>

namespace owl::app {

// One SSH server on the way to the database (ssh-tunnels.md §3): a jump host or the SSH server
// itself, with what ~/.ssh/config said about it already applied.
struct SshHop
{
    QString alias; // as written: in the SSH tab, a ProxyJump entry, or a Host alias
    QString host; // to connect to (HostName)
    quint16 port = 22;
    QString user; // empty: the local user name
    QString keyFile; // a key to log in with ("~/" allowed), or empty
    bool operator==(const SshHop &) const = default;
};

// The part of OpenSSH's client configuration OwlSql reads (ssh-tunnels.md §3.1): Host blocks
// (patterns with * ? and !), "Match all" and "Match host", Include, and the keywords HostName,
// Port, User, IdentityFile, ProxyJump and ProxyCommand. The first value found wins, as in ssh.
class SshConfigFile
{
public:
    struct Entry
    {
        QString hostName;
        std::optional<quint16> port;
        QString user;
        QStringList identityFiles;
        QString proxyJump; // "none" counts as given
        QString proxyCommand;
    };

    SshConfigFile() = default;
    // `path` and what it includes; a missing file is an empty configuration. Relative Include
    // paths are taken from `sshDir` (~/.ssh by default).
    static SshConfigFile load(const QString &path, const QString &sshDir = {});
    // The same from text, for tests.
    static SshConfigFile fromText(const QString &text, const QString &sshDir = {});

    Entry lookup(const QString &alias) const;
    bool isEmpty() const { return m_files.isEmpty(); }

private:
    struct Line
    {
        QString keyword; // lower case
        QStringList args;
    };
    void evaluate(const QString &file, const QString &alias, bool outerActive, Entry &entry,
                  int depth) const;
    void addFile(const QString &path, int depth);
    void addIncludes(const QList<Line> &lines, int depth);
    // The files an Include pattern names (~/, relative to m_sshDir, globs), sorted.
    QStringList includeFiles(const QString &pattern) const;
    static QList<Line> parse(const QString &text);

    QString m_root;
    QString m_sshDir;
    QHash<QString, QList<Line>> m_files; // by path; m_root first
};

// Whether `host` matches an ssh_config pattern list ("*.prod !db.prod"), ignoring case.
bool sshPatternMatches(const QString &patterns, const QString &host);

// "user@host:port", "host", "[::1]:22", "ssh://user@host:port" → its parts (port 0 when not
// given); nullopt when it isn't one.
struct SshDestination
{
    QString user;
    QString host;
    quint16 port = 0;
};
std::optional<SshDestination> parseSshDestination(const QString &text);
// A comma-separated ProxyJump list; an error message for the first entry that isn't valid.
Result<QList<SshDestination>> parseProxyJump(const QString &text);

// The SSH servers to log in to, in order — jump hosts first, the SSH server last — for the
// session's options and, when ssh.useSshConfig, `config` (ssh-tunnels.md §3.1). The SSH tab's
// user, a port other than 22, the key file (key login) and the jump hosts win over the
// configuration.
Result<QList<SshHop>> resolveSshRoute(const SshOptions &ssh, const SshConfigFile &config);

} // namespace owl::app
