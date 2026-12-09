// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "importers/connectionimporter.h"

namespace owl::app {

// HeidiSQL's settings export (File → Export settings) or portable_settings.txt: lines of
// "Servers\\<folder>\\<session>\\<key><|||><type><|||><value>". Folders are nodes with Folder=1.
// Passwords are decoded (HeidiSQL only obfuscates them). MySQL / MariaDB, PostgreSQL and SQLite
// sessions; SSH-tunnelled ones are imported with a warning (no SSH tunnels yet), others skipped.
class HeidiSqlImporter final : public ConnectionImporter
{
public:
    QString id() const override;
    QString name() const override;
    QStringList filePatterns() const override;
    QString fileHint() const override;
    bool recognizes(const QString &path, const QByteArray &bytes) const override;
    Result<ImportBundle> read(const QString &path, const QByteArray &bytes) const override;
};

// "7A7B7C3" → the password (for tests).
QString decodeHeidiPassword(const QString &encoded);

} // namespace owl::app
