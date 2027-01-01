# Spec: Feature plugins

Status: built (§7): slices a (OwlCore as a shared library), b (the interface's first version,
the loader, the sample plugin), c (query tabs: statements and result tabs), d1 (sessions, own
connections, the catalog), d2 (workspace tabs, sidebar entries), d3 (history, query tabs, tab
keys, entries per driver), e1 (the plugin SDK) and e2 (the first closed plugin). Decisions 267
(license and distribution), 276 (this spec), 277 (the first interface), 278 (query tabs), 279
(sessions and connections), 280 (workspace tabs, sidebar entries), 281 (building a closed
plugin), 282 (plugin API 5) and 283 (the first closed plugin).
Covers: how features beyond the drivers (the EXPLAIN visualizer, the activity dashboard, schema
diff… see `docs/plugin-ideas.md`) are built as plugins, open or closed, and the interface they
use.

---

## 1. Goals

- A feature plugin is a shared library OwlSql loads at startup. It may be open or closed: a
  closed plugin talks to OwlSql only through the **Plugin Interface** (`PLUGIN-INTERFACE`) and
  contains no OwlSql code but that interface's declarations and inline code (decision 267).
- The interface is **narrow**: what plugins need, not the app's classes. The app's internals stay
  free to change.
- The first real plugin, the EXPLAIN visualizer, proves the interface; one open **sample
  plugin** in this repository shows plugin authors how and checks that the published files are
  enough.

## 2. Libraries

- **OwlCore** (`src/core`, QtCore only) is a **shared library** (`libowlcore.so`, `owlcore.dll`,
  `libowlcore.dylib`): the app, the drivers and feature plugins use one copy. Its public headers
  are the driver API plus what plugins need.
  - Exports: on Linux and macOS every symbol is visible; on Windows every function is exported
    (`WINDOWS_EXPORT_ALL_SYMBOLS`), and classes with static data other modules use (a
    `Q_OBJECT`'s `staticMetaObject`) are marked `OWL_CORE_EXPORT`, from the generated
    `owl/core/owlcore_export.h`.
  - Linux install: `<prefix>/lib/libowlcore.so`, found through `bin/owlsql`'s `$ORIGIN/../lib`
    run path and the drivers' `$ORIGIN/../..`; the .rpm doesn't require it from the system.
  - Windows: copied next to every executable after it's built (`owl_copy_core_dll()`), the app
    and the tests.
- **The app layer, Ui, Theme and Style stay static** (decision 276). Plugins reach the app only
  through the plugin interface (§3), implemented inside the app.
- **QML**: a plugin's QML imports `OwlSql.Theme` and `OwlSql.Style` **by name**, at runtime, from
  the host's engine, where they're registered; their QML API (properties, tokens, controls)
  becomes part of the Plugin Interface and stays compatible. OwlSql publishes their `.qmltypes`
  so a plugin's tools (qmllint) know them. A plugin's C++ gets theme tokens and icons through the
  host interface. Plugin QML may have to stay bytecode rather than be compiled to C++ for those
  types.

## 3. The interface

Headers in `src/plugin/include/owl/plugin/` (CMake target `Owl::Plugin`, headers only; it brings
the shared OwlCore): abstract classes (pure virtual) and plain structs, implemented by the app.

### 3.1 Version 1 (built)

`featureplugin.h`, plugin API 1:

- **`IFeaturePlugin`**: `initialize(IPluginHost *, QString *error)` (false unloads the plugin;
  the error goes to the log) and `shutdown()`, called once before the app quits.
- **Metadata** (`Q_PLUGIN_METADATA(IID OWL_FEATURE_PLUGIN_IID FILE "x.json")`): `id` (lowercase
  letters, digits and dashes), `name`, `version`, `pluginApi`, and optionally `description` (a
  sentence on what the plugin does, for Help → Plugins; decision 285). The loader reads it before
  loading the library: another IID isn't a feature plugin and is skipped quietly; another
  `pluginApi`, a bad id or an id that's already loaded is refused, with the reason in the log.
- **`IPluginHost`**, one per plugin, valid from `initialize()` to `shutdown()`:
  - `pluginId()`, `appVersion()`;
  - `addCommand({id, title, category, defaultShortcut, run})`: ids start with the plugin's id and
    a dot; the command joins the command palette, keybindings.json can change its shortcut, and
    `run` is called on the GUI thread. Commands added during a failed `initialize()` are dropped;
  - `addSetting({key, defaultValue, label, description})`: `<id>.<key>` in settings.json, a bool,
    int or string; the Settings dialog shows it on a **Plugins** page, which appears when a
    plugin has settings. `setting(key)`, `setSetting(key, value)`;
  - `showMessage(title, text)`: a dialog over the window.
- Plugins log with their own `QLoggingCategory` (`owlsql.plugin.<id>`).

In the app, `PluginManager` (the `Plugins` QML singleton, owned by `AppContext`) loads the plugins
after the drivers, then keybindings.json is read again for their commands. Main.qml makes a
window action for each plugin command (its shortcut) and shows the messages. The plugins
directory: `OWL_PLUGIN_DIR` (a list, separated like PATH) if set; otherwise `plugins/` next to the
binary (Windows, macOS), `<build>/plugins` in the build tree, and `<prefix>/lib/owlsql/plugins`
on Linux. A setting of a plugin that isn't loaded stays in settings.json, reported as unknown.

**Help → Plugins…** (command `help.plugins`, decision 285) lists every feature plugin found at
startup, in load order: its name, version, description ("No description." without one) and
file, **Loaded** or **Not loaded** with the reason (another plugin API, a failed
`initialize()`…), and under the list the directories they were loaded from
(`PluginManager::installed`, `directories`). `owlsql --list-plugins` prints the same from the
command line (specs/releases.md §5).

### 3.2 Version 2: query tabs (built)

Plugin API 2 adds what the EXPLAIN visualizer needs (decision 278):

- **`currentQueryTab()`**: the window's current tab, if it's a query tab: its id, session (id,
  name, driver), database, the statement under the cursor (the selection's, if any) and the
  selected text. The tab answers through its QML `pluginContext()`; Main.qml gives `Plugins` the
  current tab.
- **`runQuery({tabId, sql, maxRows, done})`** runs one statement:
  - on the **query tab's own connection**: it sees the tab's transaction, temporary tables,
    session settings and database; it waits for what the tab is running, and a result the tab
    holds open for Fetch more is closed by it (the rows read so far stay);
  - through the tab's **safety guard** (`QueryRunner::review()`, sql-editor.md §9): on a
    production session an unbounded write is refused (a Permission error) and a write or DDL
    asks in the tab's guard dialog first; declining is a Cancelled error. EXPLAIN ANALYZE counts
    as the statement it runs. A read-only session's connection refuses writes itself;
  - with the session's options, but whole values (no preview limit) and at most `maxRows` rows
    of the first result (`truncated` says there were more; the cursor is closed);
  - as an internal statement: in the Log panel, not in the query history;
  - `done` gets columns, rows (`owl::Value`), affected rows, server messages or an error, once,
    from the event loop; `cancelQuery(id)` stops it. Errors from the host: no such tab, not
    connected (the tab's session must be connected), refused, declined, cancelled. After
    `shutdown()` no callbacks come.
- **`addResultTab(tabId, {title, icon, qml, model})`**: a tab in the query tab's result bar,
  after the results and before Messages, shown at once. `qml` is a component in the plugin's own
  QML module (compiled into its library, `qrc:/qt/qml/...`), loaded with `model` set; the host
  owns `model` and deletes it when the tab goes: when the query tab runs again or closes, or the
  app quits.

### 3.3 Version 3: sessions, own connections, the catalog (built)

Plugin API 3 adds what the activity dashboard and the ERD read (decision 279):

- **`sessions()`**: the saved sessions in the sidebar's order (id, name, driver, safety level,
  database, connected, read-only); **`onSessionsChanged()`** registers a callback for sessions
  added, removed or edited, connecting or disconnecting.
- **`openConnection({sessionId, database, opened, closed})`**: a connection of the plugin's own,
  for polling without touching a query tab. The session is opened first if it isn't (asking for
  its password, or its SSH host key, as usual); then the connection, on `database` (empty: the
  session's), named `plugin:<id>:<n>` in the Log. `opened` gets its id or why there is none;
  `closed` is called when it goes because the session disconnected. With the session's "single
  connection" option it's the session's shared connection. `closeConnection()` closes it; all
  are closed when the app quits.
- **`runQuery()`** takes `connection` instead of `tabId`: the same rules (§3.2), with the
  session's safety guard asking in a dialog over the window.
- **The catalog** on one of the plugin's connections (on PostgreSQL, its database's):
  `readChildren(connection, path, done)` (the sidebar's nodes) and **`readTables(connection,
  container, done)`**: every table and view of a schema or database with columns, keys,
  indexes, checks and triggers, read together (`ICatalog::tables()`, driver-api.md). Results come
  once, from the event loop.

### 3.4 Version 4: workspace tabs and sidebar entries (built)

Plugin API 4 adds the plugin's own place in the window (decision 280):

- **`addTabKind({id, create, save})`**: a kind of workspace tab, next to query and object tabs,
  its id in the plugin's prefix. **`openTab(kind, state)`** opens one and shows it: `create(state)`
  gives its title, icon, QML and model (the model is the host's from then on, deleted when the
  tab closes). The workspace saves each tab's state, from `save(model)`, any text the plugin
  chooses (JSON, say), and after a restart `create` makes the tab again from it. A restored tab
  shouldn't connect by itself: it waits until asked (the sample's Read Tables), as the app's own
  tabs reopen disconnected.
- **A missing plugin's tab** (uninstalled, failed to load, or built for another API) comes back
  as a placeholder naming the plugin, which keeps the tab's title and state until the plugin is
  back; closing it drops them.
- **`addObjectAction({id, title, kinds, run})`**: an entry in the sidebar's context menu on the
  rows of the given kinds (`"session"`, or node kinds: `database`, `schema`, `table`, `view`…),
  after the app's own entries. `run` gets the row's session and catalog path (empty for a
  session).
- Tab icons are the Tabler icons the app bundles (`resources/icons/tabler`); another name shows
  the puzzle piece.

### 3.5 Version 5: history, query tabs, tab keys, entries per driver (built)

Plugin API 5 adds what the activity dashboard's last slice needs (decision 282):

- **`QueryRequest::history`**: the statement goes to the query history (history.db) once it ends,
  as one the user ran in a query tab of that session (status, time, rows; not on production
  sessions with `history.skipProd`), with **the plugin's name as its source** (the `source`
  column, app-store.md §4), shown next to the statement in the History panel. For what the user
  asked the plugin to run (a cancel, a kill), not its polling; off by default. A statement the
  guard refused or the user declined isn't recorded: it never reached the server. The same
  statement again right after counts as a repeat only from the same source.
- **`openQueryTab(sessionId, database, sql)`**: a new query tab on the session holding `sql`, not
  run, in `database` (empty: the session's), shown at once (the app's own "new query with this
  text"); false for an unknown session.
- **`openTab(kind, state, key)`**: with a key, a tab of that kind already open with the same key
  is shown instead of a new one (its state unused): one dashboard per session, one table list per
  schema in the sample. The key is saved with the tab's state and comes back with it, a
  placeholder's too; it frees when the tab closes. Empty: always a new tab.
- **`ObjectAction::drivers`**: the session drivers a sidebar entry is offered for (`"postgres"`,
  `"mysql"`, `"sqlite"`); empty: all.

### 3.6 Next versions

- **UI contributions**: drag and drop of objects; navigation (open an object's, structure or
  query tab); theme tokens and icons for C++.
- **QML**: an `OwlSql.Plugin` module with the host objects a plugin's QML uses.
- Later: two sessions at once, staged DDL into the preview and run flow, files, external tools,
  editor integration (`docs/plugin-ideas.md` §4).

## 4. Versioning

- The **plugin API number** is one integer, like `coreApiVersion` (decision 276): any change to
  the interface bumps it, and a plugin built for another number isn't loaded; the log says why.
- So the closed plugins are rebuilt and released with each OwlSql release that changes the
  interface; its release notes say so.
- `PLUGIN-INTERFACE` lists the plugin headers, the QML modules' APIs and the published
  `.qmltypes`, with the driver API.

## 5. Building a closed plugin

A closed plugin builds against **the plugin SDK** (decision 281), not OwlSql's sources: each
release has `OwlSql-SDK-<version>-<build>-linux-x86_64.tar.gz` next to its packages, built in the
same job from the same `libowlcore` (specs/releases.md §4). Windows and macOS SDKs come with
those releases.

- **Contents** (`cmake/OwlSdk.cmake`, the install component `sdk`, left out of the app's install
  and packages):
  - `include/owl/plugin/featureplugin.h` and the OwlCore headers `PLUGIN-INTERFACE` lists (none
    includes another OwlCore header), and tl-expected's single header, so the SDK needs nothing
    from vcpkg;
  - `lib/libowlcore`, for linking; at run time the plugin uses the copy OwlSql ships;
  - `lib/cmake/OwlSqlPlugin`: `find_package(OwlSqlPlugin)` gives `Owl::Plugin` (which brings
    `Owl::Core` and QtCore), `OWL_PLUGIN_API_VERSION`, `OWL_CORE_API_VERSION`,
    `OWL_SDK_QML_DIR`, `owl_add_feature_plugin(<target> CLASS_NAME … SOURCES …)`, and the OwlSql
    build it comes from: `OWL_VERSION` ("0.9.0-dev.12"), `OWL_BUILD_NUMBER` and
    `OWL_PACKAGE_VERSION` (its .deb and .rpm version, "0.9.0~dev.12+1530"; a plugin package
    depends on exactly that one, decision 286); its version file accepts the same minor release
    only. A plugin sets `OpenGL_GL_PREFERENCE LEGACY` before `find_package(Qt6 …)`, as OwlSql
    does: otherwise it can link GLVND's `libOpenGL.so.0`, which OwlSql's packages don't bring,
    and doesn't load (found by the extras' package smoke test; the README says so);
  - `qml/OwlSql/{Theme,Style}`: their `qmldir`, `.qmltypes` and QML, so a plugin's qmllint knows
    the app's modules (`IMPORT_PATH "${OWL_SDK_QML_DIR}"`; §2);
  - `licenses/`: OwlSql's license, the Plugin Exception, `PLUGIN-INTERFACE`, tl-expected's.
- **Building it**: `cmake --build <build> --target sdk` installs it into `<build>/sdk/` and packs
  the archive; `cmake --install <build> --component sdk --prefix <dir>` installs it anywhere. A
  development build's SDK comes from a local build, or from the Linux packages workflow run by
  hand on a branch (its artifact).
- **Checked**: `tst_sdk_sample` installs it into a throwaway directory and builds the sample
  plugin against it alone, with `-Werror`, and lints its QML against the SDK's descriptions; the
  sample's `CMakeLists.txt` builds either way.

## 6. Testing

- The tests and the app link the shared OwlCore; the conformance tests load the driver plugins
  from the build tree, as before.
- `tst_plugins` loads three fake plugins from `tests/support/fakefeature.cpp` (one good, one
  built for another API, one whose `initialize()` fails) and checks the refusals, commands,
  settings and messages, tab keys (shown again, kept by a restored tab, freed on close) and entries
  per driver; then it loads the sample plugin. Without sessions: none listed, no
  connection.
- **The sample plugin** (`examples/sample-plugin`, open, GPL), built with the tests against
  `Owl::Plugin` alone, never installed: a setting and a command that shows it; **Sample: List
  Tables** in the sidebar's menu on a schema or database, a workspace tab that reads its tables
  on a connection of its own (`readTables()`) and comes back after a restart; and **Sample:
  Describe Statement**, which runs the statement under the cursor as
  `SELECT * FROM (…) WHERE 1 = 0` and shows the columns it returns in a result tab of its own
  QML module (`OwlSql.Examples.Sample`, importing `OwlSql.Theme` and `OwlSql.Style`). To try it
  in the app: `OWL_PLUGIN_DIR=build/debug/examples/plugins ./build/debug/src/owlsql`.
- `tst_ui_smoke` loads the sample and the fake plugins: Describe Statement's tab and its model
  going away on the next run; row limits and errors; on a production session the refusal and
  the guard dialog, declined and accepted (the fake plugin's `fake.run`). Own connections on a
  SQLite file (`pluginConnection`): the session opened for the plugin, statements, the bulk table
  read, a statement recorded in the history with its source and one that isn't, a query tab the
  plugin opens, the window's guard on production, and `closed` when the session disconnects. The
  sidebar's plugin entries per row kind, and List Tables from the menu (`objectTree`); a
  restored List Tables tab waiting to be asked, a missing plugin's placeholder, and both states
  saved again (`pluginWorkspaceTabs`).
- The conformance suite checks `ICatalog::tables()` against `table()` on every server.
- The packages: `packaging/linux/check-deploy.py` requires `lib/libowlcore.so`; the smoke tests
  load the three drivers through it.

## 7. Slices

- **a.** OwlCore as a shared library; the drivers and tests link it; the Linux packages and the
  AppImage carry it. Built.
- **b.** The plugin interface's first version and the loader; commands, settings, messages; fake
  plugins in the tests; the sample plugin (`examples/sample-plugin`, built and loaded in CI, not
  shipped in the packages). Built. The sample gets a result tab with slice c.
- **c.** Query tabs: running SQL on a tab's connection through its guard, result tabs: enough
  for the EXPLAIN visualizer, the first real plugin. Built. The list of sessions moved to d.
- **d1.** The list of sessions, a plugin's own connections, the catalog with the bulk table read.
  Built.
- **d2.** Workspace tabs with saved state (a placeholder when the plugin is missing), sidebar
  entries: with d1, enough for the activity dashboard and the ERD. Built.
- **d3.** Plugin API 5 (§3.5): history, query tabs, tab keys, sidebar entries per driver: the
  activity dashboard's slice f. Built.
- **e1.** The plugin SDK (§5), released next to the packages. Built.
- **e2.** The private repository (`owlsql-extras`) builds the first closed plugin, the activity
  dashboard, against the SDK that its `OWLSQL_SDK` pins: a Linux packages run of `develop` until
  a release has plugin API 5, then that release's. Specified there
  (`docs/specs/activity-dashboard.md`, decision 283). Built. Its packages come with the packaging
  work.
