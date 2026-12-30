# Spec: Feature plugins

Status: in progress (§6): slice a (OwlCore as a shared library) built. Decisions 267 (license and
distribution) and 276 (this spec).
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

New headers in `src/plugin/include/owl/plugin/`: abstract classes (pure virtual) and plain
structs, implemented by the app. First version:

- **`IFeaturePlugin`**: id, name, version; `initialize(IPluginHost *)`, `shutdown()`. Loaded with
  QPluginLoader from `lib/owlsql/plugins/` (the app's `plugins/` directory on Windows and macOS),
  with its own IID and the plugin API number in its metadata, checked before it's loaded, as the
  drivers are (`coreApiVersion`).
- **`IPluginHost`**: commands (id, title, category, default shortcut; a handler), settings under
  the plugin's own prefix, logging, navigation (open an object's, structure or query tab), theme
  tokens and icons.
- **Sessions**: the open sessions; running SQL on a tab's connection through the safety guard;
  a plugin-owned connection on a session; the catalog, with a bulk read.
- **UI contributions**: result tabs in the query tab (a QML component and its data), workspace
  tabs with saved state, sidebar menu entries, drag and drop of objects.
- **QML**: an `OwlSql.Plugin` module with the host objects a plugin's QML uses.
- Later versions: two sessions at once, staged DDL into the preview and run flow, files, external
  tools, editor integration (`docs/plugin-ideas.md` §4).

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
- Slice b adds a fake plugin in `tests/support` (loading, API number, refusals) and the sample
  plugin, built and loaded in CI.
- The packages: `packaging/linux/check-deploy.py` requires `lib/libowlcore.so`; the smoke tests
  load the three drivers through it.

## 6. Slices

- **a.** OwlCore as a shared library; the drivers and tests link it; the Linux packages and the
  AppImage carry it. Built.
- **b.** The plugin interface's first headers and the loader; commands and settings; a fake
  plugin in the tests; the sample plugin (`examples/sample-plugin`: a command and a small result
  tab, built and loaded in CI, not shipped in the packages).
- **c.** Sessions, running SQL, result tabs: enough for the EXPLAIN visualizer, the first real
  plugin.
- **d.** Workspace tabs, a plugin's own connections, sidebar entries, the bulk catalog read:
  enough for the activity dashboard and the ERD.
- **e.** The private repository builds the first closed plugin against a release tag;
  `owlsql-extras` packages later.
