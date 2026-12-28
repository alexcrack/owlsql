// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QString>
#include <QtQmlIntegration/qqmlintegration.h>

namespace owl::app {

// The build's version for QML (About, the status bar): owl/core/version.h's values (decision 270).
class AppInfo : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(AppInfo)
    QML_SINGLETON

    // "0.9.0", or "0.9.0-dev.12" between tags.
    Q_PROPERTY(QString version READ version CONSTANT FINAL)
    // The commit count.
    Q_PROPERTY(int build READ build CONSTANT FINAL)
    // The short commit hash.
    Q_PROPERTY(QString commit READ commit CONSTANT FINAL)
    // "2026-12-28", the commit's date.
    Q_PROPERTY(QString date READ date CONSTANT FINAL)

public:
    explicit AppInfo(QObject *parent = nullptr);

    [[nodiscard]] static QString version();
    [[nodiscard]] static int build();
    [[nodiscard]] static QString commit();
    [[nodiscard]] static QString date();
};

} // namespace owl::app
