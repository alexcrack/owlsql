// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "importers/connectionimporter.h"

namespace owl::app {

// OwlSql's own sessions file (*.owlsql-sessions.json, importSessionsJson()).
class OwlSqlImporter final : public ConnectionImporter
{
public:
    QString id() const override;
    QString name() const override;
    QStringList filePatterns() const override;
    QString fileHint() const override;
    bool recognizes(const QString &path, const QByteArray &bytes) const override;
    Result<ImportBundle> read(const QString &path, const QByteArray &bytes) const override;
};

// libpq's password file (importPgpass()).
class PgpassImporter final : public ConnectionImporter
{
public:
    QString id() const override;
    QString name() const override;
    QStringList filePatterns() const override;
    QString fileHint() const override;
    bool recognizes(const QString &path, const QByteArray &bytes) const override;
    Result<ImportBundle> read(const QString &path, const QByteArray &bytes) const override;
    QStringList defaultFiles() const override;
};

// A MySQL option file (importMyCnf()).
class MyCnfImporter final : public ConnectionImporter
{
public:
    QString id() const override;
    QString name() const override;
    QStringList filePatterns() const override;
    QString fileHint() const override;
    bool recognizes(const QString &path, const QByteArray &bytes) const override;
    Result<ImportBundle> read(const QString &path, const QByteArray &bytes) const override;
    QStringList defaultFiles() const override;
};

} // namespace owl::app
