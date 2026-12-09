// SPDX-License-Identifier: GPL-3.0-or-later
#include "importers/builtinimporters.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

QString fileName(const QString &path)
{
    return QFileInfo(path).fileName().toLower();
}

#ifdef Q_OS_WIN
QString appData()
{
    return qEnvironmentVariable("APPDATA");
}
#endif

} // namespace

QString OwlSqlImporter::id() const
{
    return u"json"_s;
}

QString OwlSqlImporter::name() const
{
    return QObject::tr("OwlSql");
}

QStringList OwlSqlImporter::filePatterns() const
{
    return {u"*.json"_s};
}

QString OwlSqlImporter::fileHint() const
{
    return QObject::tr("A sessions file from Export Sessions (*.owlsql-sessions.json)");
}

bool OwlSqlImporter::recognizes(const QString &path, const QByteArray &bytes) const
{
    return fileName(path).endsWith(u".owlsql-sessions.json")
        || (bytes.trimmed().startsWith('{') && bytes.contains("\"owlsql-sessions\""));
}

Result<ImportBundle> OwlSqlImporter::read(const QString &path, const QByteArray &bytes) const
{
    Q_UNUSED(path)
    return importSessionsJson(bytes);
}

QString PgpassImporter::id() const
{
    return u"pgpass"_s;
}

QString PgpassImporter::name() const
{
    return QObject::tr(".pgpass");
}

QStringList PgpassImporter::filePatterns() const
{
    return {u"*.pgpass"_s, u".pgpass"_s, u"pgpass.conf"_s};
}

QString PgpassImporter::fileHint() const
{
    return QObject::tr("libpq's password file (~/.pgpass)");
}

bool PgpassImporter::recognizes(const QString &path, const QByteArray &bytes) const
{
    static const QRegularExpression line(u"^[^#\\n]*(?::[^:\\n]*){4}$"_s,
                                         QRegularExpression::MultilineOption);
    const QString text = QString::fromUtf8(bytes);
    return fileName(path).contains(u"pgpass")
        || (!text.contains(u'[') && !text.trimmed().startsWith(u'{')
            && !text.trimmed().startsWith(u'<') && line.match(text).hasMatch());
}

Result<ImportBundle> PgpassImporter::read(const QString &path, const QByteArray &bytes) const
{
    Q_UNUSED(path)
    return importPgpass(QString::fromUtf8(bytes));
}

QStringList PgpassImporter::defaultFiles() const
{
#ifdef Q_OS_WIN
    return {QDir(appData()).filePath(u"postgresql/pgpass.conf"_s)};
#else
    return {QDir::home().filePath(u".pgpass"_s)};
#endif
}

QString MyCnfImporter::id() const
{
    return u"mycnf"_s;
}

QString MyCnfImporter::name() const
{
    return QObject::tr(".my.cnf");
}

QStringList MyCnfImporter::filePatterns() const
{
    return {u"*.cnf"_s, u"*.ini"_s};
}

QString MyCnfImporter::fileHint() const
{
    return QObject::tr("MySQL option file (~/.my.cnf)");
}

bool MyCnfImporter::recognizes(const QString &path, const QByteArray &bytes) const
{
    const QString name = fileName(path);
    return name.endsWith(u".cnf") || name.endsWith(u".ini") || bytes.contains("[client")
        || bytes.contains("[mysql]");
}

Result<ImportBundle> MyCnfImporter::read(const QString &path, const QByteArray &bytes) const
{
    Q_UNUSED(path)
    return importMyCnf(QString::fromUtf8(bytes));
}

QStringList MyCnfImporter::defaultFiles() const
{
#ifdef Q_OS_WIN
    return {}; // the server's my.ini, not a client's
#else
    return {QDir::home().filePath(u".my.cnf"_s)};
#endif
}

} // namespace owl::app
