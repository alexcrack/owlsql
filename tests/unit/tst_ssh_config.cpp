// SPDX-License-Identifier: GPL-3.0-or-later
// ~/.ssh/config and jump hosts (ssh-tunnels.md §3.1, §3.2): the subset of ssh_config OwlSql
// reads, ProxyJump lists, and the hops a session's options resolve to.
#include "sshconfig.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

namespace {

SshOptions options(const QString &host, bool useConfig = true)
{
    SshOptions o;
    o.host = host;
    o.useSshConfig = useConfig;
    return o;
}

bool write(const QString &path, const QByteArray &text)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
}

} // namespace

class TestSshConfig : public QObject
{
    Q_OBJECT

private slots:
    void patterns()
    {
        QVERIFY(sshPatternMatches(u"prod"_s, u"prod"_s));
        QVERIFY(sshPatternMatches(u"PROD"_s, u"prod"_s)); // case doesn't matter
        QVERIFY(sshPatternMatches(u"*.prod"_s, u"db.prod"_s));
        QVERIFY(!sshPatternMatches(u"*.prod"_s, u"prod"_s));
        QVERIFY(sshPatternMatches(u"db?"_s, u"db1"_s));
        QVERIFY(!sshPatternMatches(u"db?"_s, u"db12"_s));
        QVERIFY(sshPatternMatches(u"*.prod !db.prod"_s, u"web.prod"_s));
        QVERIFY(!sshPatternMatches(u"*.prod !db.prod"_s, u"db.prod"_s));
        QVERIFY(!sshPatternMatches(u"!db.prod"_s, u"web.prod"_s)); // only negated: no match
        QVERIFY(sshPatternMatches(u"a,b"_s, u"b"_s));
        QVERIFY(sshPatternMatches(u"*"_s, u"anything"_s));
    }

    void lookup()
    {
        const SshConfigFile config = SshConfigFile::fromText(uR"(
# comment
User everyone-default-is-not-first

Host bastion
    HostName 203.0.113.7
    Port 2222
    User deploy
    IdentityFile ~/.ssh/bastion_key

Host db-* !db-old
    HostName %h.internal.example
    User = app
    ProxyJump bastion

Host *
    User fallback
    Port 22
    IdentityFile "~/.ssh/id with space"
)"_s);
        const SshConfigFile::Entry b = config.lookup(u"bastion"_s);
        QCOMPARE(b.hostName, u"203.0.113.7"_s);
        QCOMPARE(b.port, std::optional<quint16>(2222));
        // Lines before the first Host apply to every host, and the first value wins.
        QCOMPARE(b.user, u"everyone-default-is-not-first"_s);
        QCOMPARE(b.identityFiles,
                 (QStringList{u"~/.ssh/bastion_key"_s, u"~/.ssh/id with space"_s}));

        const SshConfigFile::Entry db = config.lookup(u"db-main"_s);
        QCOMPARE(db.hostName, u"db-main.internal.example"_s); // %h
        QCOMPARE(db.proxyJump, u"bastion"_s);
        QCOMPARE(db.port, std::optional<quint16>(22)); // from Host *

        const SshConfigFile::Entry old = config.lookup(u"db-old"_s);
        QVERIFY(old.hostName.isEmpty());
        QVERIFY(old.proxyJump.isEmpty());
    }

    void matchAndInclude()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkpath(u"config.d"_s));
        QVERIFY(write(dir.filePath(u"config.d/10-work"_s),
                      "Host work-*\n  User worker\n  ProxyJump gw.example:2200\n"));
        QVERIFY(write(dir.filePath(u"config.d/20-other"_s), "Host other\n  User other\n"));
        QVERIFY(write(dir.filePath(u"config"_s),
                      "Include config.d/*\n"
                      "Match host lab-*\n  User lab\n"
                      "Match exec \"true\"\n  User never\n"
                      "Host *\n  ProxyCommand ssh -W %h:%p gw\n"));
        const SshConfigFile config = SshConfigFile::load(dir.filePath(u"config"_s), dir.path());
        QCOMPARE(config.lookup(u"work-db"_s).user, u"worker"_s);
        QCOMPARE(config.lookup(u"work-db"_s).proxyJump, u"gw.example:2200"_s);
        QCOMPARE(config.lookup(u"other"_s).user, u"other"_s);
        QCOMPARE(config.lookup(u"lab-1"_s).user, u"lab"_s);
        QVERIFY(config.lookup(u"elsewhere"_s).user.isEmpty()); // Match exec isn't run
        QCOMPARE(config.lookup(u"elsewhere"_s).proxyCommand, u"ssh -W %h:%p gw"_s);

        // A missing file is an empty configuration.
        const SshConfigFile none = SshConfigFile::load(dir.filePath(u"nope"_s));
        QVERIFY(none.isEmpty());
        QVERIFY(none.lookup(u"x"_s).hostName.isEmpty());
    }

    void destinations()
    {
        const SshDestination full
            = parseSshDestination(u"deploy@bastion.example.com:2222"_s).value_or(SshDestination{});
        QCOMPARE(full.user, u"deploy"_s);
        QCOMPARE(full.host, u"bastion.example.com"_s);
        QCOMPARE(full.port, 2222);
        auto d = parseSshDestination(u"bastion"_s);
        QVERIFY(d && d->user.isEmpty() && d->port == 0);
        d = parseSshDestination(u"ssh://me@[2001:db8::1]:22"_s);
        QVERIFY(d && d->host == u"2001:db8::1"_s && d->port == 22 && d->user == u"me"_s);
        d = parseSshDestination(u"2001:db8::1"_s); // a bare IPv6 address
        QVERIFY(d && d->host == u"2001:db8::1"_s && d->port == 0);
        QVERIFY(!parseSshDestination(u""_s));
        QVERIFY(!parseSshDestination(u"host:99999"_s));
        QVERIFY(!parseSshDestination(u"host:"_s));
        QVERIFY(!parseSshDestination(u"two words"_s));

        const Result<QList<SshDestination>> list = parseProxyJump(u"a@one:2201, two ,three:2203"_s);
        QVERIFY(list && list->size() == 3);
        QCOMPARE(list->at(1).host, u"two"_s);
        QVERIFY(parseProxyJump(u"none"_s) && parseProxyJump(u"none"_s)->isEmpty());
        QVERIFY(parseProxyJump(u""_s) && parseProxyJump(u""_s)->isEmpty());
        const Result<QList<SshDestination>> bad = parseProxyJump(u"ok, bad host"_s);
        QVERIFY(!bad);
        QVERIFY(bad.error().message.contains(u"\"bad host\""_s));
    }

    // Without the configuration: the SSH tab's values, and its jump hosts in order.
    void routeWithoutConfig()
    {
        SshOptions o = options(u"db-gw"_s, /*useConfig=*/false);
        o.port = 2022;
        o.user = u"me"_s;
        o.auth = SshOptions::Auth::Key;
        o.keyFile = u"~/.ssh/work"_s;
        o.proxyJump = u"jump1, ops@jump2:2200"_s;
        const SshConfigFile config = SshConfigFile::fromText(u"Host db-gw\n HostName x\n"_s);
        const Result<QList<SshHop>> hops = resolveSshRoute(o, config);
        QVERIFY(hops && hops->size() == 3);
        QCOMPARE(hops->at(0),
                 (SshHop{.alias = u"jump1"_s,
                         .host = u"jump1"_s,
                         .port = 22,
                         .user = {},
                         .keyFile = u"~/.ssh/work"_s})); // the session's key
        QCOMPARE(hops->at(1).user, u"ops"_s);
        QCOMPARE(hops->at(1).port, 2200);
        QCOMPARE(hops->at(2),
                 (SshHop{.alias = u"db-gw"_s,
                         .host = u"db-gw"_s, // not read: useSshConfig is off
                         .port = 2022,
                         .user = u"me"_s,
                         .keyFile = u"~/.ssh/work"_s}));

        o.proxyJump.clear();
        QCOMPARE(resolveSshRoute(o, config)->size(), 1);
    }

    // With it: the alias resolved, its ProxyJump chain (with the jump host's own ProxyJump),
    // the SSH tab's values winning.
    void routeWithConfig()
    {
        const SshConfigFile config = SshConfigFile::fromText(uR"(
Host outer
    HostName outer.example
    User gate
Host bastion
    HostName 203.0.113.7
    Port 2222
    User deploy
    IdentityFile ~/.ssh/bastion_key
    ProxyJump outer
Host db
    HostName 10.0.0.4
    User app
    Port 2200
    IdentityFile ~/.ssh/db_key
    ProxyJump bastion
Host loop1
    ProxyJump loop2
Host loop2
    ProxyJump loop1
Host legacy
    ProxyCommand nc -X 5 -x proxy:1080 %h %p
)"_s);
        SshOptions o = options(u"db"_s);
        Result<QList<SshHop>> hops = resolveSshRoute(o, config);
        QVERIFY2(hops, qPrintable(hops ? QString() : hops.error().message));
        QCOMPARE(hops->size(), 3);
        QCOMPARE(hops->at(0).host, u"outer.example"_s);
        QCOMPARE(hops->at(0).user, u"gate"_s);
        QCOMPARE(hops->at(1),
                 (SshHop{.alias = u"bastion"_s,
                         .host = u"203.0.113.7"_s,
                         .port = 2222,
                         .user = u"deploy"_s,
                         .keyFile = u"~/.ssh/bastion_key"_s}));
        QCOMPARE(hops->at(2),
                 (SshHop{.alias = u"db"_s,
                         .host = u"10.0.0.4"_s,
                         .port = 2200, // the tab's 22 doesn't override it
                         .user = u"app"_s,
                         .keyFile = u"~/.ssh/db_key"_s}));

        // The tab wins: user, a port other than 22, the key file of a key login, jump hosts.
        o.user = u"other"_s;
        o.port = 2300;
        o.auth = SshOptions::Auth::Key;
        o.keyFile = u"~/.ssh/mine"_s;
        o.proxyJump = u"none"_s;
        hops = resolveSshRoute(o, config);
        QVERIFY(hops && hops->size() == 1);
        QCOMPARE(hops->at(0),
                 (SshHop{.alias = u"db"_s,
                         .host = u"10.0.0.4"_s,
                         .port = 2300,
                         .user = u"other"_s,
                         .keyFile = u"~/.ssh/mine"_s}));

        const Result<QList<SshHop>> loop = resolveSshRoute(options(u"loop1"_s), config);
        QVERIFY(!loop);
        QVERIFY(loop.error().message.contains(u"loop"_s));

        const Result<QList<SshHop>> legacy = resolveSshRoute(options(u"legacy"_s), config);
        QVERIFY(!legacy);
        QVERIFY(legacy.error().message.contains(u"ProxyCommand"_s));
        // A jump host given in the tab replaces the ProxyCommand.
        SshOptions viaJump = options(u"legacy"_s);
        viaJump.proxyJump = u"bastion"_s;
        QVERIFY(resolveSshRoute(viaJump, config));
    }
};

QTEST_GUILESS_MAIN(TestSshConfig)
#include "tst_ssh_config.moc"
