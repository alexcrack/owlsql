// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "importers/connectionimporter.h"

namespace owl::app {

// MySQL Workbench's connections.xml (GRT XML): TCP, socket and SSH-tunnel connections (the
// last with a warning). "Group/Name" names become a folder and a name. Passwords stay in the
// system keychain Workbench uses: OwlSql asks for them.
class WorkbenchImporter final : public ConnectionImporter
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
