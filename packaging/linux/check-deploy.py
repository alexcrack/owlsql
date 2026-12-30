#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks an installed OwlSql tree (specs/releases.md §4) before it's packaged.

    packaging/linux/check-deploy.py <prefix>

- Every ELF file's needed libraries are either in <prefix>/lib or the system's (ldconfig -p):
  a Qt library the deploy step left out, or one taken from the build machine by mistake, fails.
- The Qt libraries that must ship are there; the ones removed on purpose aren't.
- The platform plugins (X11, Wayland), the SQLite SQL driver and the three database drivers are.
- Nothing needs a glibc newer than OWL_MAX_GLIBC (default 2.35, Ubuntu 22.04).
- Nothing needs a library that many systems lack although the build machine has it (GLVND's
  libOpenGL.so.0 and libGLX.so.0: Qt uses libGL.so.1).
"""
import os
import re
import subprocess
import sys

MAX_GLIBC = tuple(int(p) for p in os.environ.get("OWL_MAX_GLIBC", "2.35").split("."))

REQUIRED = [
    "bin/owlsql",
    "bin/qt.conf",
    "lib/libowlcore.so",
    "lib/libQt6Core.so.6",
    "lib/libQt6Quick.so.6",
    "lib/libQt6QuickControls2Basic.so.6",
    "lib/libQt6Sql.so.6",
    "lib/libQt6WaylandClient.so.6",
    "lib/libQt6XcbQpa.so.6",
    "plugins/platforms/libqxcb.so",
    "plugins/platforms/libqwayland.so",
    "plugins/sqldrivers/libqsqlite.so",
    "plugins/imageformats/libqsvg.so",
    "plugins/tls/libqopensslbackend.so",
    "lib/owlsql/drivers/libowlsql_driver_postgres.so",
    "lib/owlsql/drivers/libowlsql_driver_mysql.so",
    "lib/owlsql/drivers/libowlsql_driver_sqlite.so",
    "qml/QtQuick/Controls/qmldir",
    "qml/QtQuick/Controls/Basic/qmldir",
]

ABSENT = [
    "qml/QtQuick/Controls/Material",
    "qml/QtQuick/Controls/Fusion",
    "lib/libQt6QuickControls2Material.so.6",
    "lib/libQt6Pdf.so.6",
    "lib/libQt6VirtualKeyboard.so.6",
    "plugins/sqldrivers/libqsqlpsql.so",
    "plugins/sqldrivers/libqsqlmysql.so",
]


# On the build machine (with GLVND's development files), missing from many systems.
UNPORTABLE = {"libOpenGL.so.0", "libGLX.so.0"}


def is_elf(path):
    try:
        with open(path, "rb") as f:
            return f.read(4) == b"\x7fELF"
    except OSError:
        return False


def readelf(args, path):
    return subprocess.run(["readelf", *args, path], capture_output=True, text=True,
                          check=True).stdout


def system_libraries():
    out = subprocess.run(["ldconfig", "-p"], capture_output=True, text=True, check=True).stdout
    return {line.split()[0] for line in out.splitlines()[1:] if line.strip()}


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    prefix = sys.argv[1]
    problems = []

    for rel in REQUIRED:
        if not os.path.exists(os.path.join(prefix, rel)):
            problems.append(f"missing: {rel}")
    for rel in ABSENT:
        if os.path.exists(os.path.join(prefix, rel)):
            problems.append(f"should have been left out: {rel}")

    bundled = set(os.listdir(os.path.join(prefix, "lib")))
    system = system_libraries()
    newest = (0, 0)
    for root, _, files in os.walk(prefix):
        for name in files:
            path = os.path.join(root, name)
            if os.path.islink(path) or not is_elf(path):
                continue
            rel = os.path.relpath(path, prefix)
            for lib in re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]",
                                  readelf(["-d"], path)):
                if lib in bundled:
                    continue
                if lib in UNPORTABLE:
                    problems.append(f"{rel}: needs {lib}, which many systems lack")
                    continue
                if lib.startswith(("libQt6", "libicu")):
                    problems.append(f"{rel}: needs {lib}, not bundled")
                elif lib not in system:
                    problems.append(f"{rel}: needs {lib}, neither bundled nor on this system")
            for version in re.findall(r"GLIBC_(\d+)\.(\d+)", readelf(["-V"], path)):
                newest = max(newest, (int(version[0]), int(version[1])))
                if (int(version[0]), int(version[1])) > MAX_GLIBC:
                    problems.append(f"{rel}: needs GLIBC_{version[0]}.{version[1]}")

    for problem in sorted(set(problems)):
        print(problem)
    print(f"newest glibc symbol: {newest[0]}.{newest[1]}")
    if problems:
        sys.exit(f"{len(set(problems))} problem(s) in {prefix}")
    print(f"{prefix}: OK")


if __name__ == "__main__":
    main()
