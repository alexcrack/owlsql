# Spec: Feature plugins

Status: in progress (§6): slices a (OwlCore as a shared library) and b (the interface's first
version, the loader, the sample plugin) built. Decisions 267 (license and distribution), 276 (this
spec) and 277 (the first interface).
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
  letters, digits and dashes), `name`, `version`, `pluginApi`. The loader reads it before loading
  the library: another IID isn't a feature plugin and is skipped quietly; another `pluginApi`, a
  bad id or an id that's already loaded is refused, with the reason in the log.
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

### 3.2 Next versions

- **Sessions**: the open sessions; running SQL on a tab's connection through the safety guard;
  a plugin-owned connection on a session; the catalog, with a bulk read.
- **UI contributions**: result tabs in the query tab (a QML component and its data), workspace
  tabs with saved state, sidebar menu entries, drag and drop of objects; navigation (open an
  object's, structure or query tab); theme tokens and icons for C++.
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

## 5. Testing

- The tests and the app link the shared OwlCore; the conformance tests load the driver plugins
  from the build tree, as before.
- `tst_plugins` loads three fake plugins from `tests/support/fakefeature.cpp` (one good, one
  built for another API, one whose `initialize()` fails) and checks the refusals, commands,
  settings and messages; then it loads the sample plugin.
- **The sample plugin** (`examples/sample-plugin`, open, GPL): a setting and a command that shows
  it, built with the tests against `Owl::Plugin` alone, never installed. To try it in the app:
  `OWL_PLUGIN_DIR=build/debug/examples/plugins ./build/debug/src/owlsql`.
- The packages: `packaging/linux/check-deploy.py` requires `lib/libowlcore.so`; the smoke tests
  load the three drivers through it.

## 6. Slices

- **a.** OwlCore as a shared library; the drivers and tests link it; the Linux packages and the
  AppImage carry it. Built.
- **b.** The plugin interface's first version and the loader; commands, settings, messages; fake
  plugins in the tests; the sample plugin (`examples/sample-plugin`, built and loaded in CI, not
  shipped in the packages). Built. The sample gets a result tab with slice c.
- **c.** Sessions, running SQL, result tabs: enough for the EXPLAIN visualizer, the first real
  plugin.
- **d.** Workspace tabs, a plugin's own connections, sidebar entries, the bulk catalog read:
  enough for the activity dashboard and the ERD.
- **e.** The private repository builds the first closed plugin against a release tag;
  `owlsql-extras` packages later.
