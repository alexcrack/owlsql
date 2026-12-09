// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "importers/connectionimporter.h"

#include <optional>

namespace owl::app {

// DBeaver's data-sources.json (workspace6/General/.dbeaver). Folders, connection types
// (dev / test / prod → safety level), read-only, init queries and default catalog / schema come
// along. User names and passwords are in credentials-config.json next to it, encrypted with
// DBeaver's built-in AES key: read when it is there. PostgreSQL, MySQL / MariaDB and SQLite
// connections; others are skipped.
class DBeaverImporter final : public ConnectionImporter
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

// credentials-config.json's JSON, decrypted; std::nullopt if it isn't DBeaver's encryption.
std::optional<QByteArray> decryptDBeaverCredentials(const QByteArray &encrypted);

} // namespace owl::app
