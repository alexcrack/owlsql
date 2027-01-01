<div align="center">

<img src="resources/logo/owlsql-app.svg" alt="OwlSql logo" width="112" height="112">

# OwlSql

**A fast, modern desktop client for PostgreSQL, MySQL / MariaDB and SQLite.**

HeidiSQL's speed and directness with pgAdmin's depth, built natively with Qt 6 and QML.

[![Release](https://img.shields.io/github/v/release/alexcrack/owlsql?include_prereleases&sort=semver)](https://github.com/alexcrack/owlsql/releases)
[![License: GPL-3.0-or-later](https://img.shields.io/badge/license-GPL--3.0--or--later-blue.svg)](LICENSE)
[![Qt 6.12](https://img.shields.io/badge/Qt-6.12-41CD52?logo=qt&logoColor=white)](https://www.qt.io/)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)](https://en.cppreference.com/w/cpp/20)
[![Platforms](https://img.shields.io/badge/platforms-Linux%20%7C%20Windows%20%7C%20macOS-lightgrey)](#building-from-source)
[![Status: pre-release](https://img.shields.io/badge/status-pre--release-orange)](docs/roadmap.md)

[Features](#features) ·
[Supported databases](#supported-databases) ·
[Building](#building-from-source) ·
[Testing](#testing) ·
[Contributing](#contributing) ·
[Roadmap](docs/roadmap.md)

</div>

---

<p align="center">
  <img src="docs/images/query-editor-dark.png" alt="OwlSql query editor with results, dark theme" width="49%">
  <img src="docs/images/structure-editor-light.png" alt="OwlSql table structure editor, light theme" width="49%">
</p>

> [!NOTE]
> OwlSql is **pre-release software**. Browsing, querying and data editing are complete
> (milestone M1 and most of M2); schema editing is finishing now. There are no packaged
> binaries yet, so [build from source](#building-from-source) to try it. See the
> [roadmap](docs/roadmap.md) for what's done and what's next.

## Features

### Connect
- **Session manager** with folders, search, import / export, and import from connection URLs,
  `.pgpass` and `.my.cnf`.
- Passwords in the system **keychain** (Secret Service / KWallet, Windows Credential Manager,
  macOS Keychain); SSL / TLS modes, Unix sockets, per-session startup scripts.
- **Safety levels** per session: a colored frame and a `PROD` badge. Production asks before any
  write or DDL; every session asks before an `UPDATE` / `DELETE` without `WHERE`.

### Explore
- **Object tree** with lazy loading, filtering and the full PostgreSQL depth: schemas, tables,
  views, materialized views, sequences, functions, types, extensions, indexes, constraints and
  triggers.
- **Data grid** that pages by primary key: a `WHERE` box, column filters, quick filters from a
  cell, multi-column sorting, type colors, and *Copy as* CSV, JSON, Markdown, `INSERT` or an
  `IN` list.
- **Foreign keys**: jump to the referenced row, or pick a value with a searchable lookup.

### Query
- **SQL editor** with syntax highlighting for each engine, run current statement / all /
  selection (`Ctrl+Enter`, `F9`, `Shift+F9`), cancel, error positions marked in the text,
  and prompts for placeholders.
- A **result tab per statement** plus a Messages tab with timings, row counts and server notices.
- **Transactions**: an auto-commit toggle, an open-transaction indicator, and Commit / Rollback
  from the status bar.
- **Log panel** showing every statement the client sends, and a searchable **query history**.

### Edit
- **Staged grid editing**: edit, set NULL, insert, duplicate and delete rows, with undo / redo
  and an SQL preview. Changes apply in one transaction.
- Cell editors for booleans, enums and sets, dates, large text, JSON (code or tree view),
  XML and binary data (hex, text or image).
- Editing **query results** when the columns map back to a table and its key (PostgreSQL,
  MySQL / MariaDB).
- **Table structure editor**: columns, keys, indexes, foreign keys and checks, with pickers
  from the catalog and a DDL preview before anything runs. Creates new tables too. SQLite
  changes that `ALTER TABLE` can't do rebuild the table safely.

### Look and feel
- Light, dark and system themes; zoom from 50 % to 200 %.
- Keyboard-first, with shortcuts you can change in `keybindings.json`.
- Settings in a plain `settings.json`, edits apply live. **No telemetry.**

## Supported databases

| Engine         | Versions tested in CI | Driver                     |
|----------------|-----------------------|----------------------------|
| PostgreSQL     | 13, 18                | libpq 18                   |
| MySQL          | 5.7, 8.4              | MariaDB Connector/C 3.4    |
| MariaDB        | 10.6, 11.8            | MariaDB Connector/C 3.4    |
| SQLite         | 3.54                  | sqlite3 (bundled)          |

Drivers are plugins behind a versioned API ([`docs/specs/driver-api.md`](docs/specs/driver-api.md)).
SQL Server, DuckDB and ClickHouse are planned after 1.0.

## Building from source

### Requirements

| Tool          | Version                                    |
|---------------|--------------------------------------------|
| Qt            | **6.12** (Quick, Quick Controls 2)         |
| CMake         | 3.30 or newer, with Ninja                  |
| C++ compiler  | GCC 13+, Clang 17+ or MSVC 2022 (C++20)    |
| vcpkg         | any checkout with the baseline in `vcpkg.json` |
| Other         | Git, Perl; on Linux `libsecret-1-dev`      |

Without `libsecret-1-dev`, Linux builds can only store passwords in KWallet.

### Dependencies

- **libpq, libmariadb, sqlite3, OpenSSL and tl-expected** come from the vcpkg manifest
  ([`vcpkg.json`](vcpkg.json), with a pinned `builtin-baseline`).
- **QtKeychain and KSyntaxHighlighting** (with KDE's ECM) are downloaded at pinned tags and built
  against your Qt during the **first configure**, which takes a few minutes. Later configures
  reuse them from `<build>/_owl_deps`, or from `$OWL_DEPS_DIR` if you set it.

### Build and run

```sh
# One-time: vcpkg
git clone https://github.com/microsoft/vcpkg ~/vcpkg
~/vcpkg/bootstrap-vcpkg.sh -disableMetrics
export VCPKG_ROOT=~/vcpkg

# Point CMake at Qt (or use CMakeUserPresets.json, below)
export QT_ROOT_DIR=~/Qt/6.12.0/gcc_64

cmake --preset debug
cmake --build --preset debug
ctest --preset debug
./build/debug/src/owlsql
```

To keep your local Qt path, use a `CMakeUserPresets.json` (it is git-ignored):

```json
{
  "version": 6,
  "configurePresets": [{
    "name": "dev", "inherits": "debug",
    "cacheVariables": { "CMAKE_PREFIX_PATH": "/home/you/Qt/6.12.0/gcc_64" }
  }],
  "buildPresets": [{ "name": "dev", "configurePreset": "dev" }],
  "testPresets": [{ "name": "dev", "configurePreset": "dev", "output": { "outputOnFailure": true } }]
}
```

In **Qt Creator**, open `CMakeLists.txt` and pick a preset or your Qt 6.12 kit.

## Testing

Unit, UI smoke and driver conformance tests run with `ctest`. The UI tests need a display, or
run them headless with `QT_QPA_PLATFORM=offscreen`.

### Integration tests

Tests against real servers skip themselves unless a server URL is set. CI runs them on Linux
against every version in the [table above](#supported-databases). To run them locally, start
the servers you need:

```sh
docker run -d --rm --name owl-pg18 -e POSTGRES_PASSWORD=owlsql -p 55432:5432 postgres:18
docker run -d --rm --name owl-pg13 -e POSTGRES_PASSWORD=owlsql -p 55433:5432 postgres:13
docker run -d --rm --name owl-mysql84 -e MYSQL_ROOT_PASSWORD=owlsql -e MYSQL_DATABASE=owl -p 53306:3306 mysql:8.4
docker run -d --rm --name owl-mysql57 -e MYSQL_ROOT_PASSWORD=owlsql -e MYSQL_DATABASE=owl -p 53307:3306 mysql:5.7
docker run -d --rm --name owl-mariadb118 -e MARIADB_ROOT_PASSWORD=owlsql -e MARIADB_DATABASE=owl -p 53308:3306 mariadb:11.8
docker run -d --rm --name owl-mariadb106 -e MARIADB_ROOT_PASSWORD=owlsql -e MARIADB_DATABASE=owl -p 53309:3306 mariadb:10.6
tools/ssh-test-server.sh 52222   # OpenSSH for the SSH tunnel tests

export OWL_TEST_PG_URL=postgresql://postgres:owlsql@localhost:55432/postgres
export OWL_TEST_PG13_URL=postgresql://postgres:owlsql@localhost:55433/postgres
export OWL_TEST_MYSQL_URL=mysql://root:owlsql@127.0.0.1:53306/owl
export OWL_TEST_MYSQL57_URL=mysql://root:owlsql@127.0.0.1:53307/owl
export OWL_TEST_MARIADB_URL=mariadb://root:owlsql@127.0.0.1:53308/owl
export OWL_TEST_MARIADB106_URL=mariadb://root:owlsql@127.0.0.1:53309/owl
export OWL_TEST_SSH_URL='ssh://owl:owlsql@127.0.0.1:52222?dbhost=host.docker.internal'

ctest --preset debug -L integration

docker stop owl-pg18 owl-pg13 owl-mysql84 owl-mysql57 owl-mariadb118 owl-mariadb106
docker rm -f owl-sshd
```

Each server-backed test runs once per URL variable (`tst_pg_driver`, `tst_pg_driver13`,
`tst_mysql_driver57`, …); the PostgreSQL and MySQL conformance suites run once more through the
SSH server (`tst_conformance_pg_ssh`, `tst_conformance_mysql_ssh`), whose `dbhost` is the
database host as the SSH container sees it. A missing URL skips the test, unless
`OWL_REQUIRE_INTEGRATION_TESTS` is set (as in CI), which makes it fail.

## Contributing

```sh
tools/setup-dev.sh   # enable the pre-commit format check
tools/format.sh      # format all C++ (clang-format) and QML (qmlformat) sources

./build/debug/src/owlsql --gallery                            # component gallery
./build/debug/src/owlsql --data-dir /tmp/owl --new-instance   # throwaway settings and data
./build/debug/src/owlsql --data-dir /tmp/owl --list-plugins  # the drivers and plugins that load
cmake --build --preset debug --target update_translations     # refresh i18n/*.ts (lupdate)
```

- Commits follow [Conventional Commits](https://www.conventionalcommits.org/); one pull request
  per feature, based on `develop`.
- CI must pass: builds and tests on Linux, Windows and macOS, formatting, qmllint and
  clang-tidy.
- Record design decisions in [`docs/decisions.md`](docs/decisions.md).

### Documentation

| Document | What it covers |
|----------|----------------|
| [`docs/vision.md`](docs/vision.md) | Goals, audience, feature pillars |
| [`docs/architecture.md`](docs/architecture.md) | Layers, storage, connections, repo layout |
| [`docs/roadmap.md`](docs/roadmap.md) | Milestones and progress |
| [`docs/decisions.md`](docs/decisions.md) | Every design decision, numbered |
| [`docs/specs/`](docs/specs/) | Driver API, data grid, SQL editor, design system, app store |

## License

OwlSql is free software: you can redistribute it and/or modify it under the terms of the
GNU General Public License as published by the Free Software Foundation, either version 3 of
the License, or (at your option) any later version. See [`LICENSE`](LICENSE).

As an additional permission under section 7 of the GPL, the **OwlSql Plugin Exception**
([`LICENSE-EXCEPTION`](LICENSE-EXCEPTION)) lets plugins that use only the plugin interface
([`PLUGIN-INTERFACE`](PLUGIN-INTERFACE)) be distributed under licenses of their authors' choice.
OwlSql itself, and every modified version of it, stays under the GPL.

Contributions need the [Contributor License Agreement](CLA.md); see
[`CONTRIBUTING.md`](CONTRIBUTING.md).
