// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>

// The version CMake worked out from git when it configured (cmake/OwlVersion.cmake, decision 270);
// the values are in a generated version.cpp, so a new commit rebuilds only that file.
namespace owl::core {

// "0.9.0" for a release (beta, RC and stable alike), "0.9.0-dev.12" between tags.
QString versionString();
// "0.9.0": MAJOR.MINOR.PATCH only.
QString versionCore();
// The commit count, e.g. 1530.
int buildNumber();
// The short commit hash, e.g. "1a2b3c4".
QString commitHash();
// The commit's date, "2026-12-28".
QString commitDate();

} // namespace owl::core
