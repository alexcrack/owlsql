// SPDX-License-Identifier: GPL-3.0-or-later
#include "sshconfig.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr int maxIncludeDepth = 16;
constexpr int maxJumpDepth = 8;

DbError configError(const QString &message)
{
    DbError e;
    e.category = DbError::Category::Connection;
    e.message = message;
    return e;
}

// One glob (* and ?), whole string, ignoring case.
bool globMatches(QStringView pattern, QStringView text)
{
    qsizetype p = 0;
    qsizetype t = 0;
    qsizetype star = -1;
    qsizetype mark = 0;
    while (t < text.size()) {
        if (p < pattern.size()
            && (pattern[p] == u'?' || pattern[p].toLower() == text[t].toLower())) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == u'*') {
            star = p++;
            mark = t;
        } else if (star >= 0) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == u'*')
        ++p;
    return p == pattern.size();
}

// Splits the arguments of a line: words, "quoted words".
QStringList splitArgs(QStringView text)
{
    QStringList out;
    QString word;
    bool quoted = false;
    bool inWord = false;
    for (const QChar c : text) {
        if (c == u'"') {
            quoted = !quoted;
            inWord = true;
        } else if (!quoted && c.isSpace()) {
            if (inWord)
                out << word;
            word.clear();
            inWord = false;
        } else {
            word += c;
            inWord = true;
        }
    }
    if (inWord)
        out << word;
    return out;
}

// %h, %r, %u, %d, %% and a leading ~ in HostName and IdentityFile values.
QString expandTokens(const QString &value, const QString &host, const QString &remoteUser)
{
    QString out;
    for (qsizetype i = 0; i < value.size(); ++i) {
        const QChar c = value.at(i);
        if (c != u'%' || i + 1 >= value.size()) {
            out += c;
            continue;
        }
        switch (value.at(++i).unicode()) {
        case 'h':
            out += host;
            break;
        case 'r':
            out += remoteUser;
            break;
        case 'u':
            out += qEnvironmentVariable("USER", qEnvironmentVariable("USERNAME"));
            break;
        case 'd':
            out += QDir::homePath();
            break;
        case '%':
            out += u'%';
            break;
        default:
            out += u'%';
            out += value.at(i);
        }
    }
    return out;
}

} // namespace

bool sshPatternMatches(const QString &patterns, const QString &host)
{
    bool matched = false;
    for (QString p : patterns.split(QRegularExpression(u"[\\s,]+"_s), Qt::SkipEmptyParts)) {
        const bool negated = p.startsWith(u'!');
        if (negated)
            p.remove(0, 1);
        if (!globMatches(p, host))
            continue;
        if (negated)
            return false; // a negated match excludes the host, whatever else matches
        matched = true;
    }
    return matched;
}

// --- SshConfigFile -----------------------------------------------------------------------------

QList<SshConfigFile::Line> SshConfigFile::parse(const QString &text)
{
    QList<Line> lines;
    for (QString raw : text.split(u'\n')) {
        raw = raw.trimmed();
        if (raw.isEmpty() || raw.startsWith(u'#'))
            continue;
        // "Keyword value", "Keyword=value", "Keyword = value".
        qsizetype end = 0;
        while (end < raw.size() && !raw.at(end).isSpace() && raw.at(end) != u'=')
            ++end;
        Line line;
        line.keyword = raw.left(end).toLower();
        QStringView rest = QStringView(raw).mid(end).trimmed();
        if (rest.startsWith(u'='))
            rest = rest.mid(1).trimmed();
        line.args = splitArgs(rest);
        lines << line;
    }
    return lines;
}

void SshConfigFile::addFile(const QString &path, int depth)
{
    if (depth > maxIncludeDepth || m_files.contains(path))
        return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QList<Line> lines = parse(QString::fromUtf8(f.readAll()));
    m_files.insert(path, lines);
    addIncludes(lines, depth);
}

void SshConfigFile::addIncludes(const QList<Line> &lines, int depth)
{
    // Loaded now, so lookups only read memory.
    for (const Line &l : lines) {
        if (l.keyword != u"include")
            continue;
        for (const QString &pattern : l.args) {
            for (const QString &file : includeFiles(pattern))
                addFile(file, depth + 1);
        }
    }
}

QStringList SshConfigFile::includeFiles(const QString &pattern) const
{
    QString full = expandTokens(pattern, {}, {});
    if (full.startsWith(u"~/"))
        full = QDir::home().filePath(full.mid(2));
    else if (QFileInfo(full).isRelative())
        full = QDir(m_sshDir).filePath(full);
    const QFileInfo info(full);
    const QDir dir(info.path());
    QStringList out;
    for (const QString &name : dir.entryList({info.fileName()}, QDir::Files, QDir::Name))
        out << dir.filePath(name);
    return out;
}

SshConfigFile SshConfigFile::load(const QString &path, const QString &sshDir)
{
    SshConfigFile c;
    c.m_root = path;
    c.m_sshDir = sshDir.isEmpty() ? QDir::home().filePath(u".ssh"_s) : sshDir;
    c.addFile(path, 0);
    return c;
}

SshConfigFile SshConfigFile::fromText(const QString &text, const QString &sshDir)
{
    SshConfigFile c;
    c.m_root = u"<text>"_s;
    c.m_sshDir = sshDir.isEmpty() ? QDir::home().filePath(u".ssh"_s) : sshDir;
    const QList<Line> lines = parse(text);
    c.m_files.insert(c.m_root, lines);
    c.addIncludes(lines, 0);
    return c;
}

void SshConfigFile::evaluate(const QString &file, const QString &alias, bool outerActive,
                             Entry &entry, int depth) const
{
    if (depth > maxIncludeDepth)
        return;
    bool active = outerActive; // lines before the first Host apply to every host
    for (const Line &l : m_files.value(file)) {
        if (l.keyword == u"host") {
            active = outerActive && sshPatternMatches(l.args.join(u' '), alias);
            continue;
        }
        if (l.keyword == u"match") {
            // "Match all" and "Match host <patterns>"; other criteria never match here.
            bool matches = !l.args.isEmpty();
            for (qsizetype i = 0; i < l.args.size() && matches; ++i) {
                const QString criterion = l.args.at(i).toLower();
                if (criterion == u"all")
                    continue;
                if ((criterion == u"host" || criterion == u"originalhost")
                    && i + 1 < l.args.size()) {
                    matches = sshPatternMatches(l.args.at(++i), alias);
                    continue;
                }
                matches = false;
            }
            active = outerActive && matches;
            continue;
        }
        if (!active)
            continue;
        if (l.keyword == u"include") {
            for (const QString &pattern : l.args) {
                for (const QString &included : includeFiles(pattern))
                    evaluate(included, alias, true, entry, depth + 1);
            }
            continue;
        }
        const QString value = l.args.join(u' ');
        if (value.isEmpty())
            continue;
        if (l.keyword == u"hostname" && entry.hostName.isEmpty())
            entry.hostName = value;
        else if (l.keyword == u"port" && !entry.port)
            entry.port = static_cast<quint16>(value.toUInt());
        else if (l.keyword == u"user" && entry.user.isEmpty())
            entry.user = value;
        else if (l.keyword == u"identityfile")
            entry.identityFiles << value; // all of them, in order
        else if (l.keyword == u"proxyjump" && entry.proxyJump.isEmpty())
            entry.proxyJump = value;
        else if (l.keyword == u"proxycommand" && entry.proxyCommand.isEmpty())
            entry.proxyCommand = value;
    }
}

SshConfigFile::Entry SshConfigFile::lookup(const QString &alias) const
{
    Entry entry;
    evaluate(m_root, alias, true, entry, 0);
    if (!entry.hostName.isEmpty())
        entry.hostName = expandTokens(entry.hostName, alias, entry.user);
    for (QString &file : entry.identityFiles)
        file = expandTokens(file, entry.hostName.isEmpty() ? alias : entry.hostName, entry.user);
    return entry;
}

// --- Destinations and the route ----------------------------------------------------------------

std::optional<SshDestination> parseSshDestination(const QString &text)
{
    QString rest = text.trimmed();
    if (rest.startsWith(u"ssh://"))
        rest = rest.mid(6);
    if (rest.endsWith(u'/'))
        rest.chop(1);
    SshDestination d;
    if (const qsizetype at = rest.lastIndexOf(u'@'); at >= 0) {
        d.user = rest.left(at);
        rest = rest.mid(at + 1);
    }
    QString port;
    if (rest.startsWith(u'[')) { // [IPv6]:port
        const qsizetype close = rest.indexOf(u']');
        if (close < 0)
            return std::nullopt;
        d.host = rest.mid(1, close - 1);
        const QString after = rest.mid(close + 1);
        if (!after.isEmpty() && !after.startsWith(u':'))
            return std::nullopt;
        port = after.mid(1);
    } else if (rest.count(u':') == 1) {
        const qsizetype colon = rest.indexOf(u':');
        d.host = rest.left(colon);
        port = rest.mid(colon + 1);
    } else {
        d.host = rest; // a host name, or a bare IPv6 address
    }
    if (d.host.isEmpty() || d.host.contains(u' ') || d.host.contains(u','))
        return std::nullopt;
    if (!port.isEmpty() || rest.endsWith(u':')) {
        bool ok = false;
        const uint p = port.toUInt(&ok);
        if (!ok || p == 0 || p > 65535)
            return std::nullopt;
        d.port = static_cast<quint16>(p);
    }
    return d;
}

Result<QList<SshDestination>> parseProxyJump(const QString &text)
{
    QList<SshDestination> out;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || trimmed.compare(u"none", Qt::CaseInsensitive) == 0)
        return out;
    for (const QString &item : trimmed.split(u',')) {
        const std::optional<SshDestination> d = parseSshDestination(item);
        if (!d)
            return fail(configError(
                QObject::tr("Not a jump host: \"%1\" (use user@host:port)").arg(item.trimmed())));
        out << *d;
    }
    return out;
}

namespace {

struct RouteBuilder
{
    const SshOptions &ssh;
    const SshConfigFile &config;
    bool useConfig;

    SshConfigFile::Entry entryFor(const QString &alias) const
    {
        return useConfig ? config.lookup(alias) : SshConfigFile::Entry{};
    }

    // A hop to `alias`: explicit user and port first, then the configuration.
    SshHop hopFor(const QString &alias, const QString &user, quint16 port,
                  const SshConfigFile::Entry &e) const
    {
        SshHop hop;
        hop.alias = alias;
        hop.host = e.hostName.isEmpty() ? alias : e.hostName;
        hop.port = port != 0 ? port : e.port.value_or(22);
        hop.user = user.isEmpty() ? e.user : user;
        hop.keyFile = e.identityFiles.value(0);
        return hop;
    }

    // The hops of a ProxyJump value: its first entry's own jump hosts come before it.
    Result<QList<SshHop>> jumps(const QString &spec, int depth) const
    {
        if (depth > maxJumpDepth)
            return fail(configError(QObject::tr("SSH: more than %1 jump hosts — a ProxyJump "
                                                "loop in ~/.ssh/config?")
                                        .arg(maxJumpDepth)));
        Result<QList<SshDestination>> list = parseProxyJump(spec);
        if (!list)
            return fail(list.error());
        QList<SshHop> out;
        for (qsizetype i = 0; i < list->size(); ++i) {
            const SshDestination &d = list->at(i);
            const SshConfigFile::Entry e = entryFor(d.host);
            if (i == 0) {
                if (!e.proxyCommand.isEmpty() && e.proxyJump.isEmpty())
                    return fail(proxyCommandError(d.host));
                Result<QList<SshHop>> before = jumps(e.proxyJump, depth + 1);
                if (!before)
                    return fail(before.error());
                out << *before;
            }
            SshHop hop = hopFor(d.host, d.user, d.port, e);
            if (hop.keyFile.isEmpty() && ssh.auth == SshOptions::Auth::Key)
                hop.keyFile = ssh.keyFile; // the session's key, as for the SSH server
            out << hop;
        }
        return out;
    }

    static DbError proxyCommandError(const QString &alias)
    {
        return configError(QObject::tr("SSH: %1 uses ProxyCommand in ~/.ssh/config, which "
                                       "OwlSql doesn't run: use ProxyJump instead")
                               .arg(alias));
    }
};

} // namespace

Result<QList<SshHop>> resolveSshRoute(const SshOptions &ssh, const SshConfigFile &config)
{
    const RouteBuilder b{.ssh = ssh, .config = config, .useConfig = ssh.useSshConfig};
    const QString alias = ssh.host.trimmed();
    const SshConfigFile::Entry e = b.entryFor(alias);
    // Port 22 is the field's default: with the configuration, it doesn't override a Port there.
    const quint16 port = b.useConfig && ssh.port == 22 ? 0 : ssh.port;
    SshHop target = b.hopFor(alias, ssh.user, port, e);
    if (ssh.auth == SshOptions::Auth::Key)
        target.keyFile = ssh.keyFile;

    const QString spec = ssh.proxyJump.trimmed().isEmpty() ? e.proxyJump : ssh.proxyJump;
    if (spec.trimmed().isEmpty() && !e.proxyCommand.isEmpty())
        return fail(RouteBuilder::proxyCommandError(alias));
    Result<QList<SshHop>> hops = b.jumps(spec, 0);
    if (!hops)
        return fail(hops.error());
    hops->append(target);
    return hops;
}

} // namespace owl::app
