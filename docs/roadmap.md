# Roadmap

No dates — a milestone ships when its exit criteria are met.

**Keeping it current:** the PR that finishes an item ticks its box (`- [x]`) and adds the PR number.
Items that move to another milestone stay unticked with a note pointing to where they went.

## M0 — Foundation ✅ (2026-11-26)
- [x] Repo, CMake + presets, vcpkg manifest (empty until M1) — #1
- [x] GitHub Actions matrix: build + tests on Linux / Windows / macOS, format + lint — #2
- [x] Theme tokens singleton, Light / Dark / System, Inter + JetBrains Mono, Tabler icons — #3
- [x] `OwlSql.Style` controls (buttons, inputs, tabs, menus, scrollbars, splitters…) + Component Gallery — #4
- [ ] Styled tree rows → moved to M1.10 (object tree)
- [x] App shell: fixed panes (sidebar / tabs / bottom panel), menu bar, status bar, command registry — #5
- [ ] Settings dialog skeleton → moved to M3 (settings are edited in `settings.json` until then)
- [x] Local SQLite app store, `settings.json`, `keybindings.json`, single instance — #6
- [x] i18n plumbing; placeholder logo — #6, #5
- [x] **Exit:** themed empty shell runs on all 3 OSes with CI green

## M1 — Read-only client ✅ (2026-12-03)
Goal: daily-usable for browsing and querying PostgreSQL, MySQL / MariaDB and SQLite. PRs in order;
"needs" lists the PRs that must land first.

- [x] **1.1 Dependencies + CI** — vcpkg (pinned baseline, binary cache) for libpq 18.4 and sqlite3
  3.54; QtKeychain 0.18 + KSyntaxHighlighting 6.32 built against our Qt (decisions 124, 126–128);
  PostgreSQL 18 in Docker on the Linux CI job (decision 125); our own vcpkg checkout in CI
  (Visual Studio's `VCPKG_ROOT` is overridden). — #9
- [x] **1.2 Editor spike** — TextArea + KSyntaxHighlighting on Qt 6.12 measured
  (`specs/sql-editor.md` §10): v1 stays on TextArea with a 2 MB smooth-editing target, own batch
  highlighter instead of QSyntaxHighlighter, folding works (decisions 129–132). — #10
- [x] **1.3 OwlCore values** — `Value` (18 kinds, 40 bytes), `ColumnInfo`, `RowBatch`, `DbError`,
  `ServerMessage`, `Result<T>` (tl::expected), CBOR wire format v1 with round-trip tests
  (decisions 133–136). — #11
- [x] **1.4 Driver API + execution** — `IDriver` / `IConnection` / `IResultCursor` /
  `ICancelHandle`, `DriverRegistry` (plugins, core API check), `ConnectionWorker` threads,
  `QueryJob` (pause / fetchMore / fetchAll / cancel), scriptable fake driver incl. real plugin
  files (decisions 137–140). — #12
- [x] **1.5 SQLite driver** — sqlite3 plugin (types, bound parameters, truncation, error positions,
  cancel, read-only guard), dialect layer (tokenizer, split, classify, placeholders, quoting),
  driver conformance suite (decisions 141–145). — #13
- [x] **1.6 PostgreSQL driver** — libpq plugin: chunked rows, cancel, notices, type mapping, SSL,
  sockets; dialect (dollar quotes, nested comments, `$n`, SELECT INTO, EXPLAIN (ANALYZE)); conformance
  + integration tests vs PG 13 and 18 (decisions 146–153). — #14
- [x] **1.7 MySQL / MariaDB driver** — MariaDB Connector/C 3.4 plugin for MySQL 5.7+ and MariaDB
  10.6+: text protocol + prepared statements, unbuffered streaming, multiple result sets, KILL QUERY
  cancel, warnings, column origins, TLS modes; dialect (DELIMITER, stored-program bodies, MySQL
  lexing); conformance + integration tests vs MySQL 8.4 / 5.7 and MariaDB 11.8 / 10.6
  (decisions 154–161; moved up from M2). — #15
- [x] **1.8 Catalog** — `ICatalog` for PG / MySQL / SQLite (tree nodes, TableDef, DDL text),
  `CatalogCache` with invalidation, `ConnectionWorker::runTask()`, catalog walk in the conformance
  suite, fixture-schema tests on all six servers (decisions 162–165). — #16
- [x] **1.9a Sessions (core)** — migration 0002 (`folder`, `session`), `SessionStore`, keychain
  secrets, `ConnectionFormSchema` + `IDriver::parseUrl()` (coreApi 4), JSON / URL / `.pgpass` /
  `.my.cnf` import, runtime `Session` (meta + per-database connections, startup script)
  (decisions 166–170). — #17
- [x] **1.9b Session manager (UI)** — Welcome-tab manager (folders, search, add / edit / duplicate /
  delete, import / export), generated connection form with Test and Paste URL, password prompt,
  safety-level colors, prod frame and PROD badge, open sessions in the sidebar and status bar
  (decisions 171–174). — #18
- [x] **1.10 Object tree** — sidebar tree over the catalog: styled tree rows, lazy loading, filter,
  full PG depth, icons, refresh, remembered expansion, hidden system objects (decisions 176–178).
  — #20
- [x] **1.11a Data grid: browsing** — `ResultModel`, object tabs (double-click / Enter / Open in the
  tree, remembered), `TableBrowser` pages in primary-key order with a pager and row count, NULL /
  type / truncation display, keyboard navigation and selection, selection stats, Ctrl+C copy
  (decisions 179–181). — #21
- [x] **1.11b Data grid: filtering and sorting** — WHERE box + column filters, cell quick filters,
  header sorting (multi-column), Copy as… (CSV, JSON, Markdown, INSERT, IN list), column chooser,
  reorder / auto-fit, column state per object (decisions 182–185). — #22
- [x] **1.12a SQL editor: editing and running** — query tabs over autosaved buffers, each on its
  own connection; TextArea editor with `EditorHighlighter` (decisions 129–131), line numbers,
  statement index and tint, run keys (current / all / selection, cancel), the last result in the
  grid with Fetch more (decisions 186–190). — #23
- [x] **1.12b SQL editor: results and guards** — result tabs (one per statement), Messages, error
  positions marked in the editor, placeholder prompt, safety guards, Copy as… for query results
  (decisions 191–195). — #24
- [x] **1.13a Log panel** — every statement of every connection (jobs, catalog queries, startup
  scripts) and server notices, kind / errors / text filters, open in a query tab (decisions
  197–198). — #27
- [x] **1.13b History** — `history.db` with a batching writer, FTS5 search, retention and the prod
  opt-out; History panel, open from history in a query tab (decisions 199–200). — #28
- [x] **1.14 M1 polish** — fixes and changes from using M1:
  - [x] **1.14a Icons and colors** — sessions show a server icon in their tag color; tree groups
    show their children's plural icon or a stacked copy of it; object and tab icons take theme
    colors (`object.*` tokens); green Run, red Stop (decision 201). — #29
  - [x] **1.14b Zoom and pane dividers** — View → Zoom In / Out / Default Zoom (`ui.zoom`, kept
    across runs) scales all theme metrics; dividers grabbed over 10px with a 3px accent line on
    hover / drag (decision 202). — #30
  - [x] **1.14c Grid type colors** — type families integer, real, text, binary, date/time,
    spatial, boolean, JSON, UUID, network with per-theme tokens, overridable in `settings.json`
    (`grid.colors.dark` / `.light`) (decision 203). — #31
- [x] **Exit:** browse and query real PostgreSQL, MySQL / MariaDB and SQLite databases on all 3 OSes;
  CI runs the server integration tests; no known crash or data-loss bug. Manually tested on all
  3 OSes (2026-12-03); bugs found later go to GitHub issues.

### Decisions made for M1 (2026-11-26)
- **D1 → decision 124:** vcpkg only for C libraries (libpq, sqlite3, later libmariadb, libssh2).
  QtKeychain and KSyntaxHighlighting are built from pinned source tags with CMake `FetchContent`
  against our Qt (KSyntaxHighlighting needs extra-cmake-modules and Perl at build time).
- **D2 → decision 125:** server integration tests (PostgreSQL, MySQL / MariaDB) run on the
  Linux CI job in Docker service containers; SQLite and unit tests run on every OS.

## Carried over from M0
- [ ] Windows CI pins aqtinstall to an unreleased commit (Qt 6.12 layout) — switch back to a
  release (> 3.3.0) when available (`.github/workflows/check-pr.yml` TODO).
- [x] Merged feature branches remain on GitHub — "Automatically delete head branches" is on; older
  merged branches are deleted after 1.0.
- [ ] Crash reporting library — decide before 1.0 (decision 070).

## M2 — Editing
- [x] 2.1a Grid editing in object tabs: staged edits / NULL / insert / duplicate / delete, undo,
  preview SQL, apply in one transaction (#34).
- [x] 2.1b-1 Cell editors: booleans, enum / set pickers, dates with a calendar, input checks,
  paste (#35).
- [x] 2.1b-2 Value editor popup (Ctrl+Enter): large text, JSON / XML colored, JSON format /
  compact; values cut short for the grid fetched whole by key and editable (#36).
- [x] 2.1b-3 JSON tree-style constructor mode (decisions 022, 207) (#37).
- [x] 2.1b-4 Binary editor (hex, image preview, text view, load / save file; decision 208) (#38).
- [x] 2.1c Editing query results (columns mapped to a base table with its row key; decision 210) (#40).
- [x] FK jump + lookup picker (decision 209) (#39).
- [x] Transactions: auto-commit toggle, open-TX indicator; prod safety guards (decision 211) (#41).
- [x] Table structure editor with DDL preview (decision 212), in slices:
  - [x] a. Read-only Structure tab: columns, indexes & keys, foreign keys, checks, triggers, DDL;
    opened from the data tab, the tree's menu and F4 (#42).
  - [x] b. `tableChanges()` diff and editing columns and the table (PostgreSQL, MySQL;
    decision 213) (#43).
  - [x] c. Indexes, keys, foreign keys and checks (decision 214) (#44).
  - [x] d. SQLite: native ALTERs or the table-rebuild recipe (decision 215) (#45).
  - [x] e. New Table (decision 216) (#46).
  - [x] f. Edit panels: half the tab, OK, highlighted SQL fields, types and index methods from
    the catalog, columns as chips, the referenced table and its columns to pick (decision 217)
    (#48).
  - [x] g. The section lists: numbered columns, types and plain defaults in their type's color,
    SQL defaults, WHERE and check expressions highlighted, key / index / FK / check icons
    (decision 218) (#49).

- [ ] MySQL / MariaDB driver → moved to M1.7 (decision 154).
- [x] SQLite column origin metadata so SQLite query results can be edited (from M1.5); vcpkg's
  sqlite3 already builds with `SQLITE_ENABLE_COLUMN_METADATA`, no overlay port needed
  (decision 219) (#53).
- [ ] **Exit:** can safely modify data and schema on all Tier-1 engines — manual test per
  [`testing/m2-exit-checklist.md`](testing/m2-exit-checklist.md).

## M3 — Productivity
- [x] Context-aware completion (specs/sql-editor.md §4, decision 235):
  - [x] a. Engine and popup: contexts, aliases, keywords by clause, schemas / tables / views /
    columns, INSERT column lists and UPDATE SET; triggers, keys, Ctrl+Space; quoting and
    `editor.keywordCase`; PostgreSQL `search_path` (`ICatalog::defaultSchemas()`; decision 236) — #72.
  - [x] b. Functions with signatures and the detail strip; JOIN conditions from foreign keys;
    recent picks first (decision 237) — #73.
  - [x] c. CTE / subquery columns; other schemas' tables (decision 238) — #74.
- [x] Command palette (decisions 220, 221):
  - [x] a. Actions: Ctrl+K / Ctrl+Shift+P, fuzzy matching, only commands that can run now,
    recent picks; new commands for changes, grid edits and transactions; F4 bound (#55).
  - [x] b. Objects (`@`, `ICatalog::search()`) and history (`#`) (#56).
- [x] Session / workspace restore — query tabs since decision 187; unsaved text flushed on quit,
  per-tab view state, reconnect on show — decision 228 (#63).
- [x] Restore the object tree's expanded nodes — decision 234 (#70).
- [x] Settings dialog (moved from M0) — decision 223 (#58).
- [x] SSH tunnels (specs/ssh-tunnels.md, decision 229):
  - [x] a. libssh; tunnel per session with agent / key-file login; PostgreSQL and MySQL through
    it; the SSH tab; an OpenSSH test container in CI — decision 230 (#66).
  - [x] b. Password and key passphrase (keychain / ask); host key dialog and known_hosts —
    decision 231 (#67).
  - [x] c. Importers map the tools' tunnel settings — decision 232 (#68).
  - [x] d. `~/.ssh/config` host aliases and jump hosts (ProxyJump) — decision 233 (#69).
- [x] Export and import (specs/export-import.md, decision 246):
  - [x] a. Export from the grid — every row of an object tab or query result, CSV / TSV / JSON /
    JSON Lines / SQL INSERT, one dialog with a preview:
    - [x] a1. App: the writers (Copy As moved onto them), `DataExport` on its own connection
      (decision 247) — #83.
    - [x] a2. UI: the Export dialog, `grid.export`, progress, Show in Folder (decision 248) — #84.
  - [x] b. Import CSV:
    - [x] b1. App: `CsvReader` with detection, `CsvImport` into an existing table (decision 249)
      — #85.
    - [x] b2. UI: the Import dialog for an existing table; the prod confirmation. (decision 250) — #86
    - [x] b3. Into a new table with inferred types (decision 251) — #87.
- [x] Snippets — decision 224 (#59).
- [x] Find in database (specs/find-in-database.md, decision 239):
  - [x] a. The Find tab over the current database (decision 240):
    - [x] a1. Core: `ICatalog::searchableColumns()` per engine, `IDialect::findTextCondition()`
      (coreApi 19) — #76.
    - [x] a2. App: `DatabaseSearch`, one statement per table on the tab's own connection; rows
      per table, progress, Stop, errors per table; the filter for opening a result (decision
      241) — #77.
    - [x] a3. UI: the Find tab and command; results, prod confirmation, open a result filtered
      (decision 242) — #78.
  - [x] b. Scope, restore, Copy SQL (decision 243):
    - [x] b1. The scope picker: schemas (PostgreSQL) or attached databases (SQLite) to search — #79.
    - [x] b2. From the tree's context menu: Find in Database… / Find in Table… with that scope (decision 244) — #80.
    - [x] b3. Find tabs restored with the workspace ("Run the search again"); Copy SQL (decision 245) — #81.
- [x] Connection importers (HeidiSQL, pgAdmin 4, DBeaver, MySQL Workbench) — decision 222 (#57).
- [x] Import dialog redesign — design-system.md §8.7, decision 226 (#61).
- [x] Database objects (specs/database-objects.md, decision 253):
  - [x] a. The object editor and views:
    - [x] a1. Core + app: `ViewDef`, `ICatalog::view()`, `IDialect::viewChanges()` and
      `dropObject()`, `ObjectEditor` (decision 254) — #90.
    - [x] a2. UI: the object editor tab (form, DDL tab editable by hand, staged bar), the view
      form; Edit View… / New View… / Drop… / Rename… in the tree (decision 255) — #91.
    - [x] a3. Materialized views (indexes, Refresh); the Dependencies tab (decision 256) — #92.
  - [x] b. Functions and procedures:
    - [x] b1. Core + app: `RoutineDef`, reading and planning them on PostgreSQL and MySQL /
      MariaDB, `ObjectEditor` and `ObjectAction` for them (decision 257) — #94.
    - [x] b2. UI: the routine form (arguments, returns, options), the body editor, Run…; New
      Function… / New Procedure… / Edit… in the tree (decision 258) — #95.
  - [x] c. Triggers and MySQL events:
    - [x] c1. Core + app: `TriggerDef` extended, `EventDef`, reading and planning them on the
      three engines, `ObjectEditor` and `ObjectAction` for them (decision 259) — #96.
    - [x] c2. UI: the trigger and event forms; New Trigger… / New Event… / Edit… in the tree
      (decision 260) — #97.
  - [x] d. Sequences (PostgreSQL, MariaDB), types and extensions (PostgreSQL):
    - [x] d1. Sequences: core, app and UI; Set Value…; MariaDB's Sequences group (decision 261) —
      #98.
    - [x] d2. Types (enum, domain, composite, range): core, app and UI (decision 262) — #99.
    - [x] d3. Extensions: New Extension… from the available ones, version updates, members (decision
      263) — #100.
  - [x] e. Users and roles:
    - [x] e1. Roles / Users in the tree; their forms, membership, passwords:
      - [x] e1a. PostgreSQL roles: the Roles group, the role form with memberships, SCRAM-hashed
        passwords masked everywhere, Drop… with REASSIGN / DROP OWNED (decision 265) — #101.
      - [x] e1b. MySQL / MariaDB users (and roles on MySQL 8 / MariaDB): the Users and Roles
        groups, the user form (host, plugin, lock, expiry, limits, default roles), passwords sent
        as typed and masked, Drop… naming what runs as it (decision 266) — #102.
    - [x] e2. The Privileges grid (GRANT / REVOKE); default privileges:
      - [x] e2a. PostgreSQL: the role's Privileges tab, a grid per kind of object (databases,
        schemas, tables and views, sequences, routines) with the grant option, default
        privileges, column privileges shown (decision 268) — #104.
      - [x] e2b. MySQL / MariaDB privileges on the same grid: server, databases, tables and
        views, routines; GRANT OPTION per object (decision 269) — #105.
- [x] Licensing: the OwlSql Plugin Exception, `PLUGIN-INTERFACE`, the CLA and
  `CONTRIBUTING.md` (decision 267) — #103.
- [x] Feature plugins (specs/plugins.md, decisions 267, 276–283): a narrow plugin interface
  (commands, tabs and panels, actions on results, QML modules loaded from plugins) with its own
  API number, added to `PLUGIN-INTERFACE`; the app layer stays static.
  - [x] a. OwlCore as a shared library; the drivers, tests and Linux packages use it — #112.
  - [x] b. The plugin interface and loader, commands and settings; a fake plugin in the tests;
    the sample plugin — #113.
  - [x] c. Query tabs: running SQL on a tab's connection, result tabs (enough for the EXPLAIN
    visualizer) — #114.
  - [x] d1. Sessions list, own connections, the catalog with a bulk table read (the dashboard's and
    the ERD's data) — #115.
  - [x] d2. Workspace tabs with saved state, sidebar entries (the dashboard's and the ERD's UI) — #116.
  - [x] d3. Plugin API 5: statements in the query history, query tabs, one tab per key, sidebar
    entries per driver (the dashboard's last slice) — #118.
  - [x] e1. The plugin SDK: headers, `libowlcore`, a CMake package and the Theme / Style QML
    descriptions, released next to the packages — #117.
  - [x] e2. The first closed plugin (the activity dashboard), built against the SDK in the private
    repository (decision 283) — #119.
- [ ] Packaging (decisions 267, 284): `owlsql` and `owlsql-extras` .deb / .rpm from OwlSql's own
  repositories, Snap; Windows and macOS builds with the closed plugins, built and signed in the
  private repository (Developer ID and notarization, Authenticode); update check + auto-updater
  (Sparkle, WinSparkle) with updates for license keys; opt-in crash reports.
  - [ ] Linux releases (specs/releases.md, decision 270):
    - [x] a. Versioning: the version from git tags and `VERSION`, the build number in About;
      `develop` the default branch, CI on `develop`, `master` and `release/**` — #106.
    - [x] b. The `/opt/owlsql` install with Qt and the drivers deployed; AppImage, .deb and .rpm
      from an Ubuntu 22.04 job, smoke-tested on clean systems (decision 271) — #107.
    - [x] c. Release workflows: Prepare release, Release, git-cliff notes, `CHANGELOG.md`
      (decision 272) — #108.
    - [x] e. `owlsql --list-plugins` for the packages' smoke tests, and Help → Plugins (decisions
      284, 285) — #120.
    - [x] f. `owlsql-extras` .deb and .rpm (the closed plugins), built in the private repository
      — owlsql-extras#6.
    - [ ] g. An "OwlSql with extras" AppImage.
    - [ ] h. The private repository's releases: its packages on OwlSql's GitHub release.
    - [ ] i. OwlSql's apt and dnf repositories, signed.
    - [ ] j. The Snap.
    - [ ] k. An update check (a newer GitHub release).
    - [ ] l. Opt-in crash reports.
    - Postponed (decision 284): Windows and macOS builds, Sparkle / WinSparkle, the update feed
      for license keys.
- [ ] Docs site, polish, accessibility pass.
- [ ] **Exit:** OwlSql 1.0.

## Post-1.0
Plugins (ideas in [`plugin-ideas.md`](plugin-ideas.md), decision 274):
- [ ] EXPLAIN visualizer (closed plugin, decision 267)
- [ ] Activity dashboard
- [ ] ERD
- [ ] Schema diff (closed plugin, decision 267)
- [ ] Backup / restore
- [ ] Change sets: staged changes as migrations, replayed on another session, undo scripts
- [ ] Health check and index advisor
- [ ] Data compare and sync; subset and mask copies; copy across engines
- [ ] SQL notebooks and runbooks
- [ ] Test data generator
- [ ] Schema documentation

Other:
- [ ] Snap (strict confinement): postponed after the first beta, the AppImage, .deb and .rpm are
  enough for now (decision 274; specs/releases.md §6 d)
- [ ] XLSX export (specs/export-import.md §8, decision 252)
- [ ] SQL Server, DuckDB, ClickHouse, ODBC drivers
- [ ] Public plugin SDK
- [ ] User theme files
- [ ] Docking panels
- [ ] OwlSql Gateway + WASM build
- [ ] Optional AI features
- [ ] PL/pgSQL debugger
- [ ] Vim mode
