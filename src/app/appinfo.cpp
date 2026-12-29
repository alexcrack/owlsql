// SPDX-License-Identifier: GPL-3.0-or-later
#include "appinfo.h"

#include "owl/core/version.h"

namespace owl::app {

AppInfo::AppInfo(QObject *parent)
    : QObject(parent)
{ }

QString AppInfo::version()
{
    return core::versionString();
}

int AppInfo::build()
{
    return core::buildNumber();
}

QString AppInfo::commit()
{
    return core::commitHash();
}

QString AppInfo::date()
{
    return core::commitDate();
}

} // namespace owl::app
