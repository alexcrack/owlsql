// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "importers/connectionimporter.h"

namespace owl::app {

// pgAdmin 4's servers.json (Tools → Import/Export Servers): {"Servers": {"1": {...}}}. Server
// groups become folders; SSL settings come from the top level (pgAdmin 6) or
// ConnectionParameters (pgAdmin 7+). pgAdmin doesn't export passwords: a PassFile next to it or
// at its path is read like .pgpass.
class PgAdminImporter final : public ConnectionImporter
{
public:
    QString id() const override;
    QString name() const override;
    QStringList filePatterns() const override;
    QString fileHint() const override;
    bool recognizes(const QString &path, const QByteArray &bytes) const override;
    Result<ImportBundle> read(const QString &path, const QByteArray &bytes) const override;
};

} // namespace owl::app
