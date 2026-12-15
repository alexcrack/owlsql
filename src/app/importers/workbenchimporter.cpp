// SPDX-License-Identifier: GPL-3.0-or-later
#include "importers/workbenchimporter.h"

#include <QDir>
#include <QXmlStreamReader>

#include <memory>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

// An element of Workbench's GRT XML: <value type=… key=… struct-name=…> or <link …>.
struct Node
{
    QString tag;
    QXmlStreamAttributes attributes;
    QString text;
    QList<std::shared_ptr<Node>> children;

    QString attribute(QStringView name) const { return attributes.value(name).toString(); }
    // The child with key="…".
    const Node *child(QStringView key) const
    {
        for (const auto &c : children) {
            if (c->attributes.value(u"key") == key)
                return c.get();
        }
        return nullptr;
    }
    QString value(QStringView key) const
    {
        const Node *c = child(key);
        return c ? c->text.trimmed() : QString();
    }
};

std::shared_ptr<Node> readElement(QXmlStreamReader &xml)
{
    auto node = std::make_shared<Node>();
    node->tag = xml.name().toString();
    node->attributes = xml.attributes();
    while (!xml.atEnd()) {
        const QXmlStreamReader::TokenType token = xml.readNext();
        if (token == QXmlStreamReader::StartElement)
            node->children.append(readElement(xml));
        else if (token == QXmlStreamReader::Characters)
            node->text += xml.text();
        else if (token == QXmlStreamReader::EndElement)
            break;
    }
    return node;
}

void collectConnections(const Node &node, QList<const Node *> &out)
{
    for (const auto &c : node.children) {
        if (c->attribute(u"struct-name") == u"db.mgmt.Connection"
            && c->attribute(u"type") == u"object")
            out.append(c.get());
        else
            collectConnections(*c, out);
    }
}

// useSSL: 0 no, 1 if available, 2 required, 3 verify CA, 4 verify identity.
SslOptions::Mode sslMode(int useSsl)
{
    switch (useSsl) {
    case 0:
        return SslOptions::Mode::Disable;
    case 2:
        return SslOptions::Mode::Require;
    case 3:
        return SslOptions::Mode::VerifyCa;
    case 4:
        return SslOptions::Mode::VerifyFull;
    default:
        return SslOptions::Mode::Prefer;
    }
}

} // namespace

QString WorkbenchImporter::id() const
{
    return u"workbench"_s;
}

QString WorkbenchImporter::name() const
{
    return QObject::tr("MySQL Workbench");
}

QStringList WorkbenchImporter::filePatterns() const
{
    return {u"connections.xml"_s, u"*.xml"_s};
}

QString WorkbenchImporter::fileHint() const
{
    return QObject::tr("connections.xml in MySQL Workbench's settings folder");
}

bool WorkbenchImporter::recognizes(const QString &path, const QByteArray &bytes) const
{
    Q_UNUSED(path)
    return bytes.trimmed().startsWith('<') && bytes.contains("db.mgmt.Connection");
}

QStringList WorkbenchImporter::defaultFiles() const
{
#if defined(Q_OS_WIN)
    return {QDir(qEnvironmentVariable("APPDATA")).filePath(u"MySQL/Workbench/connections.xml"_s)};
#elif defined(Q_OS_MACOS)
    return {
        QDir::home().filePath(u"Library/Application Support/MySQL/Workbench/connections.xml"_s)};
#else
    return {QDir::home().filePath(u".mysql/workbench/connections.xml"_s)};
#endif
}

Result<ImportBundle> WorkbenchImporter::read(const QString &path, const QByteArray &bytes) const
{
    Q_UNUSED(path)
    QXmlStreamReader xml(bytes);
    std::shared_ptr<Node> root;
    while (!xml.atEnd()) {
        if (xml.readNext() == QXmlStreamReader::StartElement) {
            root = readElement(xml);
            break;
        }
    }
    if (xml.hasError() || !root)
        return fail(DbError::Category::Other,
                    QObject::tr("Not an XML document: %1").arg(xml.errorString()));
    QList<const Node *> connections;
    collectConnections(*root, connections);
    if (connections.isEmpty())
        return fail(DbError::Category::Other,
                    QObject::tr("No MySQL Workbench connections in this file"));

    ImportBundle bundle;
    for (const Node *c : std::as_const(connections)) {
        QStringList names = c->value(u"name").split(u'/');
        const QString name = names.takeLast();
        const QString driver = c->value(u"driver");
        const Node *values = c->child(u"parameterValues");
        if (!values) {
            bundle.skipped.append(
                {.name = name, .reason = QObject::tr("No connection parameters")});
            continue;
        }
        ConnectionParams p;
        p.driverId = u"mysql"_s;
        p.user = values->value(u"userName");
        p.database = values->value(u"schema");
        p.password = values->value(u"password"); // usually in the system keychain instead
        if (driver.endsWith(u"native_socket")) {
            p.transport = ConnectionParams::Transport::Socket;
            p.socketPath = values->value(u"socket");
        } else {
            p.host = values->value(u"hostName");
            p.port = static_cast<quint16>(values->value(u"port").toUInt());
        }
        if (const QString useSsl = values->value(u"useSSL"); !useSsl.isEmpty())
            p.ssl.mode = sslMode(useSsl.toInt());
        p.ssl.caFile = values->value(u"sslCA");
        p.ssl.certFile = values->value(u"sslCert");
        p.ssl.keyFile = values->value(u"sslKey");
        ImportedSession s = importing::session(std::move(p), name, id());
        if (driver.endsWith(u"native_sshtun")) {
            // sshHost is "host:port"; a key file, else the password (in Workbench's keychain:
            // asked here).
            SshOptions ssh;
            const QString hostPort = values->value(u"sshHost");
            const qsizetype colon = hostPort.lastIndexOf(u':');
            ssh.host = colon < 0 ? hostPort : hostPort.left(colon);
            ssh.port = colon < 0 ? 22 : static_cast<quint16>(hostPort.mid(colon + 1).toUInt());
            ssh.user = values->value(u"sshUserName");
            ssh.keyFile = values->value(u"sshKeyFile");
            ssh.auth = ssh.keyFile.isEmpty() ? SshOptions::Auth::Password : SshOptions::Auth::Key;
            importing::setTunnel(s, std::move(ssh), values->value(u"sshPassword"));
        }
        s.info.folderId = importing::folderFor(bundle, u"workbench:"_s, names);
        bundle.sessions.append(std::move(s));
    }
    return bundle;
}

} // namespace owl::app
