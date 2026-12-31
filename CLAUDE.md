# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

OwlSql is a desktop database client (PostgreSQL, MySQL / MariaDB, SQLite) in C++20 and Qt 6.12 / QML.
Design lives in `docs/`: `architecture.md`, `roadmap.md` (milestones and checkboxes),
`decisions.md` (every design decision, numbered), and `specs/` (driver API, data grid, SQL editor,
design system, app store, SSH tunnels, find in database, export and import, database objects,
releases, plugins), and `plugin-ideas.md` (post-1.0 plugins, not specs yet).
Read the relevant spec before changing a feature.

## Build, lint, test

Presets in `CMakePresets.json` (`debug`, `release`, `ci`); `CMakeUserPresets.json` (git-ignored)
adds a local `dev` preset with the Qt path. Build directories are `build/<preset>`. Needs
`VCPKG_ROOT` and Qt 6.12 (`QT_ROOT_DIR` or `CMAKE_PREFIX_PATH`). The first configure builds
QtKeychain and KSyntaxHighlighting from pinned tags (minutes); later ones reuse `<build>/_owl_deps`.

```sh
cmake --preset debug && cmake --build --preset debug     # warnings are errors (-Werror)
cmake --build build/debug --target all_qmllint           # qmllint, run in CI
QMLFORMAT=$QT_ROOT_DIR/bin/qmlformat tools/format.sh      # clang-format + qmlformat, in place
QMLFORMAT=$QT_ROOT_DIR/bin/qmlformat tools/check-format.sh
ctest --test-dir build/debug -j4                          # all tests
ctest --test-dir build/debug -R tst_sessions              # one test executable
build/debug/tests/unit/tst_ui_smoke sessionManager:light  # one Qt Test function / data row
./build/debug/src/owlsql --data-dir /tmp/owl --new-instance   # throwaway settings and data
./build/debug/src/owlsql --gallery                        # component gallery
cmake --preset package && cmake --build build/package --target package
                                          # Linux .deb, .rpm, AppImage (CPack; needs rpm, patchelf)
cmake --build build/debug --target sdk    # the plugin SDK archive (specs/plugins.md §5)
```

- **UI tests** need `QT_QPA_PLATFORM=offscreen` (a locked or missing display breaks them).
  `tst_ui_smoke` fails on any QML warning; with `OWL_SCREENSHOT_DIR=<dir>` it saves screenshots
  of each screen in light and dark, the way to check UI changes.
- **Integration and conformance tests** skip unless their server URL is set
  (`OWL_TEST_PG_URL`, `OWL_TEST_PG13_URL`, `OWL_TEST_MYSQL_URL`, `OWL_TEST_MYSQL57_URL`,
  `OWL_TEST_MARIADB_URL`, `OWL_TEST_MARIADB106_URL`); the README has the `docker run` lines.
  `ctest -L integration` runs only them. `owl_add_server_runs()` in `tests/CMakeLists.txt`
  registers one run per server URL.
- **clang-tidy** runs only in CI (`tools/clang-tidy-cached.py`, checks in `.clang-tidy`, warnings
  are errors). Common failures: optional access not checked on the same line
  (`QVERIFY(opt)` doesn't count as a check), aggregate init that isn't designated, copies where
  `const &` or a move would do, range-for over a converted type (use `const auto &`), enums
  without a small base type (`: quint8` / `quint16`).
- GCC `-Wmissing-field-initializers` is an error: designated initializers can only leave out
  trailing fields.
- **qmlformat 6.12 crashes on QML regex literals**: use string methods instead. The formatter
  rewrites long expressions, so re-read a QML file after formatting before editing it again.
- Sorting must not depend on the system locale: CI runs under the C locale.

## Architecture

Layers, each a CMake target (`src/`):

- **`core/` (OwlCore, QtCore only, a shared library: specs/plugins.md).** Driver API (`driver.h`),
  `ConnectionWorker` (one blocking connection per worker thread; the UI never blocks), `QueryJob` /
  `ResultSet` streaming, `Catalog` (introspection behind `ObjectPath`, a list of `{kind, name}`),
  `Dialect` (quoting, types, DDL), `SqlTokenizer`. Errors travel as `Result<T>` (tl-expected) with
  `DbError`.
- **`drivers/` (postgres, mysql, sqlite).** Plugins loaded with QPluginLoader from the
  `drivers/` output dir via `DriverRegistry`; each has a driver, catalog, dialect and value
  conversion, depends only on Core. Native client libraries (libpq, MariaDB Connector/C,
  sqlite3), never QtSql. SSH tunnels and other connection plumbing stay out of drivers.
- **`plugin/` (`Owl::Plugin`, headers only).** The feature plugin interface (`IFeaturePlugin`,
  `IPluginHost`; specs/plugins.md), implemented in the app by `PluginManager`; listed in
  `PLUGIN-INTERFACE`, any change bumps `pluginApiVersion`. `examples/sample-plugin` uses it;
  closed plugins build against the plugin SDK (`cmake/OwlSdk.cmake`), which `tst_sdk_sample`
  checks by building the sample against it alone.
- **`app/` (QML module `OwlSql.App`).** C++ exposed to QML. `AppContext` owns the long-lived
  services (`owlsql.db` via `AppDatabase` with SQL migrations in `app/migrations/owlsql/`, the
  stores, `SecretStore` on QtKeychain, `SessionManager`, `HistoryStore`, `Settings`,
  `Keybindings`, `UiState`); the QML singletons (`Sessions`, `Settings`, `Buffers`, `Snippets`,
  `UiState`, …) resolve to those instances through `create()`. View models: `TableBrowser`
  (object tab grid with staged edits), `QueryRunner`, `ResultModel`, `ObjectTree`,
  `TableStructure` (structure editor → DDL), `ObjectEditor` (views and other objects → DDL),
  `PaletteModel`. Importers of other tools' connection files are in `app/importers/` (one
  `ConnectionImporter` each).
- **`theme/` (`OwlSql.Theme`).** `Theme` singleton with tokens from
  `resources/themes/owl-{light,dark}.json`, the icon provider (Tabler icons), `OwlIcon`.
- **`style/` (`OwlSql.Style`).** A custom Qt Quick Controls style built on QtQuick.Templates
  (set in `main.cpp`); every Button, Dialog, ComboBox… in the UI is this style's.
- **`ui/` (`OwlSql.Ui`).** The QML shell. `Main.qml` owns the workspace: the tab model
  (welcome, object, structure, query tabs), saving and restoring tabs through `UiState`, and
  `handleCommand()` for every command.

OwlCore is the only shared library (on Windows `owl_copy_core_dll()` puts it next to each
executable). All QML modules are static libraries whose plugins are imported in `main.cpp`
(`Q_IMPORT_QML_PLUGIN`); tests import the same plugins.

Cross-cutting patterns:

- **Commands.** Actions are registered in `app/commandregistry.cpp` (id, title, category, default
  shortcut); `keybindings.json` overrides shortcuts; menus, the command palette and shortcuts all
  go through `Commands`, and `Main.qml`'s `handleCommand()` dispatches them.
- **Edits are staged, then rendered as SQL and previewed** before they run (grid edits via
  `TableBrowser`, structure via `TableStructure`); production sessions always show the SQL first.
- **Storage.** `owlsql.db` (sessions, folders, buffers, snippets, UI state), `history.db`
  (query history, FTS5), `settings.json` and `keybindings.json` (user-editable, watched), secrets
  only in the OS keychain. See `docs/specs/app-store.md`.
- **Theme surfaces.** Window chrome (bars, sidebar, dialogs, popups) uses `bgSurface`; content
  (editor, grids, lists, content panes inside dialogs) uses `bgCanvas`; inputs `bgRaised`.

## Tests

- `tests/unit/` (Qt Test, one executable per `tst_*.cpp`, registered in
  `tests/unit/CMakeLists.txt` with `owl_add_unit_test`), `tests/conformance/` (the same suite per
  driver), `tests/integration/` (real servers), `tests/support/` (fake driver, fake feature
  plugins, test server helpers), `tests/fixtures/` (sample files, e.g. other tools' connection
  exports).
- In `tst_ui_smoke`, items created by Loaders or in the visual tree aren't reachable with
  `QObject::findChildren`; use the `findItem` / `findItems` helpers, which walk `childItems()`.
  Qt Quick's own FileDialog opens in a separate `QQuickPopupWindow`, not in the main window.

## Conventions

- Conventional Commits; one pull request per feature, based on `develop` (`master` is the latest
  stable release; releases: `docs/specs/releases.md`).
- Record design decisions as a new numbered row in `docs/decisions.md`, and tick the item in
  `docs/roadmap.md` (with the PR number) in the PR that finishes it. Specs describe behavior as
  built; update them with the code.
- American spelling in code, UI text and docs.
