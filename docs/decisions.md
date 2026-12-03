# Decision log

Accepted during the planning session on 2026-11-25. New decisions get the next number;
superseded ones are marked, never deleted.

| # | Decision | Notes |
|---|---|---|
| 001 | Public open-source product, **GPL-3.0** | Same license family as HeidiSQL |
| 002 | Linux, Windows, macOS from day one; **WASM later** | Free Linux binaries; paid Win/macOS binaries |
| 003 | Paid builds sold via store/reseller | No in-app license checks |
| 004 | Tier-1 drivers: PostgreSQL, MySQL/MariaDB, SQLite | Tier 2 and ODBC after 1.0 |
| 005 | **Qt 6.12, C++20, CMake presets, Qt Creator** | |
| 006 | Dependencies via **vcpkg manifest** | |
| 007 | Testing: core unit + DB integration in Docker + some QML tests | |
| 008 | Native driver libraries, **not QtSql** | Async, cancellable, rich types |
| 009 | Transport abstraction; future **OwlSql Gateway** for WASM | Serializable requests/results |
| 010 | Modern IDE-like visual style, fixed panes, single connection tree | Docking: maybe later |
| 011 | UX: command palette, session restore, keyboard-first grid | |
| 012 | Connections: SSH, SSL/TLS, sockets/pipes, URL import | |
| 013 | Secrets in **OS keychain** (QtKeychain) | |
| 014 | Auto-commit default + manual toggle + open-TX indicator | |
| 015 | Per-session safety level (dev/staging/prod) | |
| 016 | Editor: **TextArea + KSyntaxHighlighting**, swappable | |
| 017 | Context-aware completion via tokenizer | Full parser later if needed |
| 018 | HeidiSQL-style run keys | Ctrl+Enter / F9 / Shift+F9 |
| 019 | Paged fetch, default limit 1000, load more / fetch all | |
| 020 | v1 must-haves: table structure editor, export/import | EXPLAIN, dashboard post-1.0 |
| 021 | v1 object editors: views/matviews, routines/triggers, users/roles/grants, sequences/types/extensions | |
| 022 | JSON editor with code / constructor switch | |
| 023 | Driver plugins internal now, public SDK after 1.0 | |
| 024 | AI features later, opt-in, BYO key | |
| 025 | Code lives in `~/_WORK/PROJECTS/owlsql`; old attempts are reference only | |
| 026 | GitHub + Actions | |
| 027 | English, i18n-ready | |
| 028 | Linux packaging: .deb, .rpm, Snap | |
| 029 | Tabler Icons; bundled Inter + JetBrains Mono | |
| 030 | Built-in themes (Light/Dark/System); stable tokens for theme files later | |
| 031 | Importers: HeidiSQL, pgAdmin 4, DBeaver, MySQL Workbench | |
| 032 | Planning docs in `docs/` (vision, architecture, decisions, roadmap) | |
| 033 | Workflow: small PR per feature, conventional commits, **no AI co-author trailers** | |
| 034 | Grid filter: WHERE box + per-column filters writing into it | |
| 035 | FK navigation: jump to referenced row + lookup picker | |
| 036 | Object tree: pgAdmin depth, filterable | |
| 037 | Persistent searchable history, 90-day default retention, prod opt-out | |
| 038 | Opt-in crash reports only, no usage telemetry | |
| 039 | Update check via GitHub Releases; auto-updater for Win/macOS builds | |
| 040 | Placeholder owl logo now | Superseded by 175 |
| 041 | No deadline — quality first | |
| 042 | Drivers are **blocking**, one worker thread per physical connection; cancel is the only cross-thread call | Supersedes the "libpq async API" idea in the first proposal |
| 043 | Connections: `meta` + one per query tab (lazy) + one per browsed PG database; "single connection" session option | |
| 044 | Async facade: `QueryJob` QObjects with signals | |
| 045 | Ad-hoc "load more" keeps the result stream open (paused) on the tab's connection | |
| 046 | Own `Value` type (lossless, keeps native type, CBOR-encodable) | |
| 047 | Large values truncated at 64 KB (configurable), full value fetched by PK on open | |
| 048 | Minimum servers: PostgreSQL 13, MySQL 5.7, MariaDB 10.6, SQLite 3.35 | |
| 049 | Drivers are shared plugins (QPluginLoader), internal ABI | |
| 050 | Catalog cache: lazy + targeted invalidation + manual F5, no polling | |
| 051 | Reconnect: silent when idle (retry reads once), never retry writes, report rolled-back transactions | |
| 052 | Placeholders → prompt dialog → real bound parameters | |
| 053 | Log panel shows all statements (user, internal, browse, notices), filterable | |
| 054 | Accent: owl amber (`#E8A33D` dark / `#C7801A` light line) | |
| 055 | Warm neutral greys | |
| 056 | Native title bar; macOS global menu bar | Custom unified title bar not planned |
| 057 | Subtle motion (100–150 ms), honour reduced motion | |
| 058 | Compact density: Inter 13 px, 24 px rows, 28 px controls | |
| 059 | Grid: dimmed italic NULL by default; per-type value colours as a toggle; zebra + vertical lines configurable | |
| 060 | Radius 4 px controls, 8 px popups | |
| 061 | Underline-style workspace tabs | |
| 062 | Own Owl Light/Dark editor highlighting themes; other KSyntaxHighlighting themes selectable | |
| 063 | Safety levels: session colour tag everywhere; prod adds red workspace frame + PROD badge | |
| 064 | Accessibility target: basic (keyboard reachable, focus visible) | |
| 065 | Session manager lives in a Welcome tab | |
| 066 | Object tab with inner tabs (Data, Structure, Indexes, FKs, DDL, Stats) | |
| 067 | Status bar: session + level, transaction state, query metrics, cursor/selection info | |
| 068 | Bottom panel collapsed by default, auto-opens on errors/notices, Ctrl+J | |
| 069 | Theme tokens in JSON files loaded by a C++ `ThemeManager` QML singleton; dev-only Component Gallery | |
| 070 | Crash reporting library: decide before 1.0; only the opt-in hook now | |
| 071 | Snap: strict confinement + network, ssh-keys, password-manager-service, personal-files, home; TCP fallback for local sockets | |
| 072 | Portable mode: later; keep data paths abstracted | |
| 073 | Minimum OS = Qt 6.12's supported platforms; Linux packages for Ubuntu 24.04+, Debian 12+, Fedora 41+, RHEL/Rocky 9+ | |
| 074 | Auto-updater: Sparkle (macOS) + WinSparkle (Windows) | |
| 075 | Linux .deb/.rpm bundle a private Qt under /opt/owlsql | |
| 076 | Code style: Qt-like clang-format, clang-tidy, qmllint/qmlformat — enforced in CI + pre-commit | |
| 077 | Windows installer: MSI via WiX | macOS: notarized DMG |
| 078 | `Result<T>` = `tl::expected` on C++20 | |
| 079 | CBOR encoding on value types from M1 (no transport yet) | |
| 080 | LISTEN/NOTIFY: post-1.0 entirely | |
| 081 | Shortcuts: platform-native (QKeySequence standard keys), all actions remappable via the command registry | Registry from M0, remap UI after M3 |
| 082 | Single main window; dialogs/editors as popups | |
| 083 | App data in `owlsql.db` (sessions, workspace, snippets) + separate `history.db` (FTS5) | |
| 084 | Preferences in human-editable `settings.json` (non-defaults only, schema-driven) + `keybindings.json` | |
| 085 | Team sharing via `*.owlsql-sessions.json` export/import, never secrets; importers reuse the same pipeline | |
| 086 | Single instance via QLocalServer; second launch forwards arguments | |
| 087 | Query tabs: autosaved scratch buffers in owlsql.db, optionally linked to .sql files | |
| 088 | Session options: startup script, default db/schema + visible databases, query defaults, notes | |
| 089 | Forward-only embedded migrations, `PRAGMA user_version`, automatic backup (keep 3) | |
| 090 | Restore tabs immediately, connect lazily; prod never auto-connects | |
| 091 | Own token-based SQL formatter (keyword case, clause newlines, indents) | |
| 092 | Current statement via dialect splitter, visibly tinted with a gutter ▶ marker | |
| 093 | Completion: auto after `.` and 2 chars in object/column contexts, Ctrl+Space anywhere | |
| 094 | Completion covers tables, columns, keywords, functions (with signatures), FK-based JOIN conditions | No snippets or `*` expansion in v1 |
| 095 | Editor target ~5 MB; bigger files via streaming "Run SQL file…" | |
| 096 | Diagnostics: server error positions only, no live lint in v1 | |
| 097 | Editor v1: folding, regex find/replace, bracket match + auto-close; no multi-cursor/minimap | |
| 098 | Editor modes: Sql, ReadOnlySql, Json, routine body; M1 starts with a TextArea feasibility spike | |
| 099 | Grid editing is spreadsheet-like (type to edit, Enter/Tab commit), changes staged until Apply; optional per-session "apply rows immediately" | |
| 100 | Query results editable only when columns map to a base table whose row key is in the result | |
| 101 | Row key = primary key, else unique non-null index, else read-only | No ctid/rowid/all-columns matching |
| 102 | Apply = one transaction with SQL preview; first error rolls back and keeps changes staged | |
| 103 | Columns: hide/reorder/resize (persisted), multi-column sort, record view; no frozen columns in v1 | |
| 104 | Cell editors: date/time pickers, enum/set/bool, BLOB hex/image/file, large text popup, JSON editor, FK lookup | |
| 105 | Grid ops: Copy as (TSV/CSV/JSON/Markdown/INSERT/IN), paste from spreadsheets, bulk set, insert/duplicate rows | |
| 106 | Table browsing uses pages of 1000 with a footer pager; query results stream with load more | |
| 107 | `OwlSql.Theme` module: C++ `Theme` singleton with typed token groups loaded from JSON; System mode follows `QStyleHints::colorScheme`, explicit modes are passed to the platform | |
| 108 | Reduced motion is an app setting (`Theme.reduceMotion`); Qt exposes no OS reduced-motion hint | |
| 109 | Icons via `image://owlicon/<name>?color=…` provider (Tabler SVG tinted at render time); bundled Tabler 3.50.0, Inter 4.1, JetBrains Mono 2.304 | |
| 110 | `OwlSql.Style`: app QML imports it directly (compile-time style selection) and it is also the runtime style, so attached ToolTips and Qt's QML dialogs match; Basic is the fallback | |
| 111 | Button API: `variant` (primary/secondary/ghost/danger), `small`, `icon.name` = Tabler icon; disabled controls fade via opacity | |
| 112 | Popup shadows are drawn behind the surface (MultiEffect), never as a layer effect, so surfaces survive the software renderer | |
| 113 | SpinBox shows plain integers (no locale digit grouping) — ports, limits, row counts | |
| 114 | `OwlSql.App` QML module = C++ app layer; executable entry point is `src/main.cpp` | Matches architecture.md layout |
| 115 | Command registry: stable ids `area.action`; menus and shortcuts use `CommandAction`; QML binds to `Commands.titles` / `shortcuts` / `shortcutTexts` maps so keybinding overrides apply live | |
| 116 | Close Tab = Ctrl+W (⌘W), not `QKeySequence::Close` (Ctrl+F4 on Linux) | |
| 117 | Style strips `&` mnemonic markers when drawing text (Alt-key underlines not shown yet) | |
| 118 | App store (`owlsql.db`, later `history.db`) uses QtSql's bundled SQLite driver — local app storage, not a user-database driver (decision 008 unaffected) | |
| 119 | `owlsql.db` v1 contains only `ui_state`; other tables arrive as migrations with their features. Migration files: one statement per `;` at line end | |
| 120 | `AppContext` owns settings, UI state, keybindings and the app database; QML singletons resolve through it; `--data-dir` isolates everything | |
| 121 | Theme choice is a setting (`theme.mode`); theme commands write settings, `AppContext` applies them to `Theme` | |
| 122 | Window size/maximized state, panel visibility, splitter sizes and open tabs are restored; window position is not (multi-monitor safety) | |
| 123 | i18n: `qt_add_translations` with English source; `i18n/owlsql_en.ts` (plurals only); `.qm` embedded under `:/i18n`, loaded for the system locale | |
| 124 | vcpkg only for C libraries (libpq, sqlite3, libmariadb, libssh2); Qt-based libraries (QtKeychain, KSyntaxHighlighting) built from pinned tags via CMake FetchContent against our Qt | Amends 006: vcpkg has no KSyntaxHighlighting port and `qtkeychain-qt6` pulls vcpkg's own qtbase |
| 125 | Server integration tests on the Linux CI job only (Docker service containers); SQLite + unit tests on all OSes | macOS runners have no Docker |
| 126 | Qt-based dependencies are downloaded with `FetchContent` and built + installed at configure time in a separate CMake process (`cmake/OwlExternal.cmake`), static, reused via a stamp file; CI caches the install prefix | Building KDE frameworks as subprojects would leak their global settings (compiler flags, git hooks, install rules) into ours |
| 127 | vcpkg pinned by `builtin-baseline` (13eb3d1, 2026-11-09); CI uses its own vcpkg checkout at that commit (overriding Visual Studio's `VCPKG_ROOT`); Windows triplet `x64-windows-static-md` | |
| 128 | Linux keychain: libsecret required in CI and release builds (`OWL_REQUIRE_LIBSECRET`, set by the `ci` preset); local builds without libsecret fall back to KWallet with a warning | |
| 129 | SQL editor v1 stays on QML `TextArea`; smooth editing target **2 MB** (was 5 MB); 2–5 MB opens with a "large script" banner; > 5 MB only via Run SQL file… | Supersedes 095. M1.2: typing 10 ms at 1 MB, 16 ms at 2 MB, ~40 ms at 5 MB inside `QQuickTextEdit` |
| 130 | Own `EditorHighlighter` on `KSyntaxHighlighting::AbstractHighlighter` with batched `QTextLayout::setFormats` and one dirty mark per pass — not `QSyntaxHighlighter` | M1.2: `QSyntaxHighlighter` full re-highlight of 1 MB took ~80 s; batched 0.52 s |
| 131 | Code folding via `QTextBlock::setVisible(false)` + one `markContentsDirty` — works in `QQuickTextEdit` | M1.2 |
| 132 | Editor experiments live on `spike/*` branches and are never merged; findings are recorded in the specs and this log | |
| 133 | `owl::Value` = `std::variant` with one alternative per kind (index identifies the kind); temporal/interval/array payloads shared and immutable; 40 bytes, enforced by a test | Grid memory budget (`specs/data-grid.md` §11) |
| 134 | CBOR wire format v1 for `Value`, `RowBatch`, `ColumnInfo`, `DbError`, `ServerMessage` as in `specs/driver-api.md` §2.1; enum numbers are wire codes (append only) | |
| 135 | Display formatting of values lives in the app layer (grid, M1.11), not in `owl::Value` | Keeps OwlCore free of UI/locale concerns |
| 136 | `CMAKE_CXX_SCAN_FOR_MODULES OFF`: no C++20 modules; avoids per-file scanning and module flags clang-tidy rejects (GCC 14+) | |
| 137 | `ConnectionWorker` and `QueryJob` live in OwlCore (QtCore only), not the app layer | Testable without UI; reusable by the Gateway |
| 138 | Driver plugins: `coreApi` read from metadata before loading, mismatches rejected; plugins link OwlCore statically → OwlCore keeps no global mutable state | |
| 139 | Worker → main thread updates go through queued calls on the `ConnectionWorker` and reach jobs via `QPointer`, so deleting a job or worker mid-run only drops updates | |
| 140 | Rows are delivered in batches of 256; `RowBatch::firstRow` restarts at 0 for each result set | |
| 141 | `coreApiVersion` 2: `IDriver::dialect()` (pure, thread-safe `IDialect`) | Plugins built for API 1 are rejected by the registry |
| 142 | Statement classification rules: UPDATE/DELETE without top-level WHERE and TRUNCATE → WriteUnbounded; data-modifying CTE → Write; plain EXPLAIN → Read; CALL/DO/VACUUM → Write | Safety guards (decision 015) |
| 143 | Drivers execute exactly one statement per `execute()`; scripts are split client-side by the dialect | |
| 144 | SQLite built with json1, FTS3/4/5, R-tree, geopoly, math, dbstat, percentile — any user database must open | Column origin metadata not available from vcpkg; follow-up in M2 |
| 145 | Driver plugins are built into `<build>/drivers`; a shared conformance suite (`tests/conformance`) must pass for every driver | |
| 146 | PostgreSQL results in **text format**; the driver sets `DateStyle = 'ISO, YMD'` and `IntervalStyle = 'postgres'` at connect and parses values from text, keeping the original text for temporals/intervals | Binary format is all-or-nothing per query and would need a decoder for every type, including extension types we can only show as text |
| 147 | PostgreSQL parameters are sent as text with **unspecified types** (the server infers them like literals); only bytea is typed | Typed numbers (e.g. int8) break calls to functions taking int4 |
| 148 | PostgreSQL streaming uses `PQsetChunkedRowsMode` with 256-row chunks over the extended protocol (exactly one statement per `execute()`); COPY FROM STDIN / TO STDOUT is refused as Unsupported until import/export | |
| 149 | Discarding a partly read result: a **read outside a transaction is cancelled** on the server; anything else (writes with RETURNING, any statement inside a transaction) is **read to the end**, so the write is not rolled back and the open transaction stays usable. `ICancelHandle::cancel()` sends the request from a pool thread (`PQcancelBlocking`), never blocking the UI | The server acts on a cancel at its next interrupt check (per page / per row); a bare `FROM generate_series()` has none, so its close drains |
| 150 | PostgreSQL types: `pg_type` (without table row types) loaded at connect; OIDs a result shows that we do not know are looked up before the next statement; domains take their base type's kind, enums/ranges/geometric/network types are `Unknown` with their name, arrays are parsed recursively | Result descriptions report domains as their base type anyway |
| 151 | CI runs the server-backed tests against **PostgreSQL 18 and 13** (newest and oldest supported); each such test is registered once per URL variable (`OWL_TEST_PG_URL`, `OWL_TEST_PG13_URL`); with `OWL_REQUIRE_INTEGRATION_TESTS` a missing URL fails instead of skipping | Amends 125 |
| 152 | PostgreSQL dialect: `?` and `:name` are not placeholders (jsonb operators, casts, slices); `SELECT … INTO` is DDL; `EXPLAIN (ANALYZE …)` option lists count as ANALYZE (the inner statement's class) — in the shared classifier, for every engine | Safety guards (decision 015) |
| 153 | PostgreSQL read-only guard: `SET default_transaction_read_only` between transactions only (a failed transaction must still accept ROLLBACK), re-asserted per statement because `RESET ALL` / user SETs can undo it; inside an open transaction its own mode applies and the app-layer classification guards | |
| 154 | MySQL / MariaDB driver moved from M2 into M1 (1.7), before the catalog, so `ICatalog` is designed against all three Tier-1 engines; one driver (`mysql`) on **MariaDB Connector/C 3.4** (vcpkg `libmariadb`) talks to MySQL and MariaDB | MySQL has no schemas (database = schema) and switches databases in-session; MariaDB's `ed25519` auth plugin is dynamic-only in the port and not available yet |
| 155 | MySQL execution: statements without parameters use the **text protocol** (`mysql_real_query` + `mysql_use_result`); statements with parameters are **server-side prepared statements**. Both read rows unbuffered (pausing stops reading); in the binary protocol integer and floating-point columns are bound natively, everything else as text through the same parsers. One statement per `execute()`; `CLIENT_MULTI_RESULTS` for `CALL`, whose result sets come through `nextResult()` and whose final status is not a result | A test compares the full type matrix through both protocols |
| 156 | MySQL cancel: `KILL QUERY <thread id>` over a short-lived side connection with the same credentials, from a pool thread; closing a partly read result follows decision 149 | |
| 157 | MySQL TLS modes: Disable = no TLS, Prefer = TLS when offered **without** certificate verification, Require = TLS or fail, VerifyCa / VerifyFull = Connector/C's verification (certificate and host name). LOCAL INFILE and auto-reconnect are off. Read-only guard: `SET SESSION TRANSACTION READ ONLY` between transactions, as decision 153 | Connector/C 3.4 verifies by default, but MySQL servers mostly have auto-generated self-signed certificates |
| 158 | MySQL types: `TIME` is a Time within a day and an Interval otherwise (it is also a duration, ±838 h); `DATETIME` and `TIMESTAMP` are Timestamp without offset (session time zone); zero dates keep only their text; `TINYINT(1)` stays Int; `BIT`, `GEOMETRY` and binary strings are Bytes; `ENUM` / `SET` are Text; MariaDB's extended metadata names JSON / UUID / INET6 columns. Column origins (schema, table, column, primary key, nullability) come from the result metadata | |
| 159 | MySQL warnings: after a successful statement with a warning count, `SHOW WARNINGS` becomes `ServerMessage`s ("text (code)") | |
| 160 | MySQL dialect: `"x"` strings with backslash escapes, `#` and `-- ` comments, `?` placeholders, backtick identifiers; scripts may use the client command `DELIMITER`; without it, stored-program bodies (`CREATE PROCEDURE / FUNCTION / TRIGGER / EVENT … BEGIN … END`, `BEGIN NOT ATOMIC`) keep their semicolons; `SELECT … INTO OUTFILE / DUMPFILE` is a write. Comment-only statements are not sent; executable comments (`/*! … */`) are | |
| 161 | CI also runs **MySQL 8.4 and 5.7, MariaDB 11.8 and 10.6** on the Linux job; server-backed tests take their URL from `OWL_TEST_<ENGINE>_URL`, extra runs name another variable in `OWL_TEST_URL_VAR` (replaces `OWL_TEST_PG_URL_VAR`) | Amends 151 |
| 162 | `CatalogCache` (OwlCore, main thread) loads lazily through `ConnectionWorker::runTask()` and drops answers for anything invalidated while it loaded; F5 invalidates a node and its subtree; **any DDL OwlSql runs clears the session's cache** — expanded nodes reload as they are shown | Amends 050: targeted invalidation (affected paths from `classify()`) waits until the object tree (1.10) shows it is needed |
| 163 | Catalog trees: PostgreSQL database → schemas (+ extensions) → tables / views / materialized views / sequences / functions / procedures / types; MySQL database → tables / views / functions / procedures / triggers / events; SQLite database (main, attached, temp when used) → tables / views / indexes / triggers; tables → columns / indexes / constraints / triggers. Folders are `group` nodes; PostgreSQL nodes carry their OID (function overloads) | One tree model for the UI (driver-api.md §4) |
| 164 | `ICatalog` v1 = `children()`, `table()` (shared `TableDef` incl. views), `ddl()`; view / routine definitions and search arrive with their consumers (M3 palette, M4 editors). A PostgreSQL catalog browses only its own database (others: Unsupported, they need a `meta:<db>` connection). PostgreSQL table DDL is assembled from the catalog (no `pg_get_tabledef`), identifiers quoted like `quote_ident`; MySQL uses `SHOW CREATE`, SQLite `sqlite_schema.sql` | |
| 165 | `coreApiVersion` 3: `IConnection::catalog()` | Plugins built for API 2 are rejected |
| 166 | Connection forms are data: `IDriver::connectionForm()` returns `FormField`s (type, group, default, choices, range, required, visible-when) whose keys map to `ConnectionParams` fields or `option.<name>` driver options; OwlCore converts values ⇄ params and validates. Labels are English until the UI translates them | Resolves the open `ConnectionFormSchema` question (driver-api.md §13); one generic dialog for every engine |
| 167 | `IDriver::parseUrl()`: PostgreSQL through libpq's `PQconninfoParse` (URIs and `key=value` strings, exactly as psql reads them), MySQL `mysql://` / `mariadb://`, SQLite `sqlite:` / `file:` / database-file paths; drivers only accept what is clearly theirs and `DriverRegistry::parseUrl()` asks each. `coreApiVersion` 4 | |
| 168 | Sessions in `owlsql.db` (migration 0002: `folder`, `session`) through `SessionStore`; secrets only through `SecretStore` (QtKeychain; in memory in tests). A password given with a session is never written to the database; duplicating a session does not copy its secrets; removing a folder moves its sessions to the top level | app-store.md §2–3 |
| 169 | A runtime `Session` opens the `meta` connection with its catalog and, when the driver supports several databases but cannot switch in a session (PostgreSQL), one connection + catalog per further database browsed. The startup script runs on every physical connection; a failing statement fails that connection. Passwords: keychain → ask when missing or no keychain; "remember" stores it | Decisions 043, 088 |
| 170 | Imports: `*.owlsql-sessions.json` v1 (secret modes become "ask"; missing certificate files are reported), connection URLs, `~/.pgpass` (wildcard hosts or users skipped), `~/.my.cnf` (`[client]` + `[mysql]`, and each `[client<suffix>]` group; `!include` reported, not followed). All merge by id with keep both / replace / skip | Decision 085 |
| 171 | The session manager edits **inline** on the Welcome tab (list left, editor right, as §8.2), not in a modal dialog; the connection fields are generated from the driver's form, in Connection / TLS / Advanced tabs. Paste URL fills the form; Test uses a throwaway connection; Open saves first. QML talks to one `Sessions` singleton (`SessionManager`) through draft maps | |
| 172 | Password handling in the UI: "Save the password in the system keychain" is on by default when a keychain exists; a blank password field keeps the stored one; unticking it switches the session to "ask" and deletes the stored secret; without a keychain the box explains that passwords are asked | Decisions 013, 168 |
| 173 | Safety-level visuals: tag dot everywhere a session appears (default tag per level: dev green, staging blue, prod red), STAGE / PROD badges in the list, a 2 px danger frame around the window and a PROD badge in the status bar while the active session is prod. The "active" session is the last one opened or chosen in the sidebar until query tabs exist | Decisions 015, 063 |
| 174 | Until the object tree (M1.10), the sidebar lists the open sessions (activate, disconnect); New Connection (Ctrl+Shift+N), Import and Disconnect are commands in the File menu | Sidebar part superseded by 176 |
| 175 | Logo "J · Folded Wings": an owl whose body is a database cylinder, eyes in the cylinder's light top, wings folded along its sides; owl amber, deep amber, ink and cream. `resources/logo/owlsql.svg` is the mark used in the app; `owlsql-small.svg` is hand-tuned on a 16 px grid (no wings, thicker eye rings) for 16–24 px; the app icon puts the mark on an ink tile (`owlsql-app*.svg`). `tools/make-app-icons.sh` (Inkscape + Pillow) generates the PNGs, `.ico` and `.icns` in `resources/appicon/` | Supersedes 040; chosen from three rounds of options |
| 176 | The sidebar is one **object tree**: session folders and saved sessions, and below each open session its catalog (databases → schemas → groups → objects → columns / indexes…). Expanding a session opens it; expanding any node loads its children from the session's `CatalogCache` (the database's own cache where the session has per-database connections); "Connecting…", "Loading…" and error rows stand in meanwhile. A session opened anywhere expands in the tree; disconnecting drops its rows. Expanded nodes are remembered in `ui_state` (`objectTree.expanded`: `s:<session>`, `o:<session>\|<path>`; folders start expanded, collapsed ones in `objectTree.collapsedFolders`) and re-expanded as their rows appear — after loading, refresh, DDL invalidation or a restart — without ever connecting by itself. Choosing a row of an open session makes it the active session | Supersedes the sidebar part of 174; decisions 010, 036, 162 |
| 177 | The tree filter matches names (case-insensitive substring) among **loaded** rows only; a match keeps its parents and its children. Expansion done for the filter is neither loaded nor remembered, and clearing the filter restores the user's expansion. System objects (`pg_catalog`, `information_schema`, `mysql`, `sqlite_*`…) and everything below them are hidden unless View → Show System Objects is on (remembered) | Decision 036 |
| 178 | Tree keys and menu: F5 refreshes the current node (drops its cached subtree, reloads what is expanded), Ctrl+Shift+E focuses the filter, Enter / double-click / ← → expand and collapse, the Menu key or right-click opens Connect / Disconnect, Refresh, Copy Name and Show System Objects. Opening an object in a tab arrives with the data grid (1.11) | Decisions 050, 162 |
| 179 | Tables, views and materialized views open in **object tabs** (double-click, Enter or Open in the tree; an open one is brought to the front). Workspace tabs are remembered in `ui_state` (`workspace.tabs`: "welcome" or {kind, title, icon, sessionId, path}; `workspace.currentTab`) and reopen without connecting; tabs of deleted sessions are dropped. A disconnected tab keeps its rows under a "Not connected" bar with Connect | Decision 059 |
| 180 | `TableBrowser` pages a table with the dialect's `browseQuery()` on the connection the session uses for that database: primary key ascending (views: no order), `LIMIT pageSize + 1` to learn whether a next page exists, `grid.pageSize` rows (default 1000). The total is the catalog's estimate (shown as "~"), exact once the last page is reached, or `count(*)` on "Count rows"; SQLite has no estimate. `IDialect::qualifiedName()` names the object as the connection reaches it (PostgreSQL without the database). `coreApiVersion` 5 | Decisions 045, 106 |
| 181 | Grid display is formatted in C++ (`owl::displayText` / `plainText`): NULL dimmed italic, booleans ✓ / ✗, numbers right-aligned in tabular figures, newlines as ↵, bytes as a 0x preview with their size, cut values end with "…"; values coloured by type unless `grid.colorByType` is off. Ctrl+C copies the selection's rectangle as TSV (NULL empty); the footer shows the selection count and, for numbers, Σ / avg / min / max | Decisions 059, 105 |
| 182 | The **WHERE box** takes raw SQL for the browse query and `count(*)`: Enter applies, Esc reverts the text, Up / Down and the history button walk the last 10 filters of that object; a bad filter shows the server error inline and keeps the previous rows. A filter makes the total unknown (no catalog estimate). Column filters (operators by type: comparisons, between, in list, LIKE contains / starts / ends, is [not] NULL, is true / false) and cell quick filters (= / ≠ / is [not] NULL from the cell's own value; none for a value cut short) build a condition in the session's dialect and append it with AND, bracketing a filter that has an OR. `%` and `_` in a LIKE value stay wildcards | Decisions 059, 180 |
| 183 | **Sorting is server-side** while browsing: a header click cycles ascending → descending → off for that column alone, Shift+click adds or cycles it as a further key; the header shows the direction and, with several keys, the position. The primary key is appended as a tie-breaker so rows never move between pages; no sort means primary-key order | Decision 180 |
| 184 | **Copy as…** works on the selection's rectangle: TSV with headers, CSV (RFC 4180, CRLF), JSON (an array of objects; integers, floats, booleans and valid JSON unquoted, decimals as strings to keep their digits), Markdown (numbers right-aligned), SQL INSERT (one per row, the object's qualified name) and an `IN (…)` list of the first column's distinct non-NULL values. NULL is empty in TSV / CSV, `null` in JSON, `NULL` in Markdown and SQL; SQL output starts with a `--` comment when a value was cut short for display | Decision 181 |
| 185 | **Column state is by name**: `ResultModel` keeps an order of all names and a hidden set, applied to every page or reload (new columns go to the end, at least one stays shown). The chooser searches, shows / hides and moves columns; a header drag moves the column in that order; widths set by resizing or auto-fit (double-click the header border) are kept by name. Per object, `ui_state` (`grid.object:<session>|<path>`) remembers the sort, column order / visibility, widths and filter history — not the active filter, so a tab never reopens silently filtered | Decisions 179, 180 |
| 186 | Editor colours come from **our own palette by KSyntaxHighlighting text style** (keyword, type, function, string, number, comment, operator, variable, error), one set for dark and one for light, following the app theme — not from a KSyntaxHighlighting theme. Definitions: `SQL (PostgreSQL)`, `SQL (MySQL)`, `SQL` (SQLite and others). The highlighter creates the document's layout when it attaches, because a `QTextDocument` without one emits no `contentsChange` | Decisions 062, 130 |
| 187 | **Query tabs** keep their text in an autosaved `buffer` row (migration 3; 1 s debounce, with the cursor position), titled "Query N". `workspace.tabs` remembers them by buffer id (the `workspace_tab` table comes later). Ctrl+T or the tree's "New Query" opens one on the active or clicked session. Closing a tab with text asks first, then deletes the buffer | Decisions 087, 179 |
| 188 | Each query tab runs on **its own connection** (`Session::workerForTab`): opened on the first run on the session's database, closed with the tab or on disconnect; the "single connection" option shares the session's. Running in a disconnected tab connects first, then runs | Decision 043 |
| 189 | **Statement index**: the dialect's `split()` on a thread-pool task 150 ms after edits (2 MB: ~0.3 s, too slow for the UI thread), synchronously when a document is attached and before a run. The current statement contains the cursor or ends just before it; in the gap between two statements it is the one not separated from the cursor by a blank line. It is tinted, with ▶ on its first line in the gutter, when the script has several. Ctrl+Enter runs it (the selection, when there is one); Ctrl+Shift+Enter / F9 run all; Shift+F9 runs the selection, split on its own; Esc cancels; Tab inserts four spaces | Decisions 092, 129 |
| 190 | A run executes its statements one after another and stops at the first failure (`editor.stopOnError`, default on), putting the cursor at the server's error position. The grid shows the last statement that returned rows; rows beyond the session's fetch size stay on the server until Fetch more, and the next run closes that cursor. Result tabs per statement, Messages, error marks, the placeholder prompt and the safety guards follow in 1.12b; until then a query tab runs anything without confirmation, even on prod | Decision 106; result tabs, Messages, error marks, placeholders and guards: decisions 191–195 |
| 191 | Every statement of a run that returns rows gets **its own result tab** (its own `ResultModel`, the first result set only), plus a **Messages** tab listing every statement with its state, rows / affected rows, time, error and server notices; clicking one puts the cursor on it. After a run the tab bar shows the last result, or Messages when a statement failed or none returned rows. Only the run's last statement keeps a server cursor for Fetch more | Decision 190; sql-editor.md §3 |
| 192 | **Error marks**: a failed statement's server position (mapped to the document) underlines the word there — one character when there is no word, the last one at end of input — with the message on hover and an alert icon in the gutter; without a position only the gutter is marked. The mark is anchored with `QTextCursor`s so it follows edits above it, and is cleared by an edit inside the statement or by the next run | Decision 096; sql-editor.md §6 |
| 193 | **Placeholders** (`dialect.placeholders()`): one value per distinct named or numbered placeholder across the run, each bare `?` its own, entered as text or NULL and bound in the engine's order (SQLite numbering: bare `?` = previous max + 1). Values go as text parameters and the server converts them like literals. Named and numbered values are remembered with the buffer (`buffer.param_values`, JSON), not per query-text hash; bare `?` values are not kept | Replaces the "per query text hash" in driver-api.md §6.4 |
| 194 | **Safety guards** run after binding and before connecting, for the whole run in one dialog: on a **prod** session every Write and DDL statement is listed for confirmation and a WriteUnbounded one (UPDATE / DELETE without WHERE, TRUNCATE) keeps Run disabled until the override box is ticked; on other levels only WriteUnbounded statements ask. The level is the saved session's, so it applies before the session is open | Decision 015; driver-api.md §9 |
| 195 | **Copy as…** on query results uses the same formats as object tabs (decision 184); INSERT names the result's table (schema-qualified, quoted) when every column comes from one table, otherwise `table_name` | Decision 184 |
| 196 | **clang-tidy in CI** runs on generated sources only (`autogen` target with `CMAKE_AUTOGEN_ORIGIN_DEPENDS=OFF`, no full build), in parallel, through `tools/clang-tidy-cached.py`: a file is skipped when the hash of its preprocessed source (comments kept, so NOLINT counts), compile command, `.clang-tidy` and clang-tidy version matches a passing run. The cache is saved after every run that isn't cancelled; PRs start from master's. Cold run ≈ 6 min on a 4-core runner, typical PR 1–3 min (was ~25 min serial after a 7 min build). clangd-tidy was faster per file but drops `bugprone-use-after-move`, `bugprone-unchecked-optional-access` and `modernize-macro-to-enum` and ran out of memory on the whole tree. qmllint moved to the Linux build job: its type registrations need most libraries compiled | Decision 076 |
| 197 | **Statement logging lives in `IConnection::execute()`** (non-virtual; drivers implement `doExecute()`): it reports start and end to the connection's observer, wrapping the cursor to count rows and the time spent in the driver (execute + fetches + close, not the time a paused cursor waits). Every caller — jobs, catalog queries inside tasks, startup scripts — is covered without the drivers knowing. `ConnectionWorker` turns this into `statementLogged(LogEvent)` on the main thread, once when the statement starts and once when it ends | driver-api.md §8 |
| 198 | **The Log panel** (bottom panel, Log tab) keeps the last 5 000 entries in memory only (`LogModel`, QML `Log`), newest last, following new entries while scrolled to the end. Kind filters User / Browse / Internal / Notices, plus "Errors only" (failed statements and warnings) and a text filter over SQL, error and session name. A statement shows as running until it ends; double-click or the menu opens it in a new query tab on its session; Copy puts the full SQL on the clipboard. Persistent, searchable history is 1.13b | Decisions 053, 068 |
| 199 | **Query history** lives in `history.db` (`HistoryStore`): migrations like `owlsql.db`, writes batched on a writer thread with its own connection, searches on the main thread through WAL. Only the user's statements are recorded, once they end, with outcome, time and rows; placeholder values are not stored (they may be sensitive). The same statement run again right after in the same session updates the previous entry (×N, last time and outcome). Retention `history.retentionDays` (default 90, 0 = forever) is applied at startup and daily; `history.skipProd` keeps none for prod sessions — a per-session option is left for later | app-store.md §4; decisions 037, 083 |
| 200 | **The History panel** (bottom panel, History tab; QML `History`) lists the newest 500 matches, newest first. Search matches SQL words by prefix (FTS5), with "This session" and "Errors only" filters. Double-click or the menu opens a statement in a new query tab on its session (the active one when it is gone); Copy, Delete from History, and Clear history (confirmed, only with no filter on) | Decision 068 |
| 201 | **Object icons and colours**: a session shows the Tabler `server` icon in its tag colour (session list, tree, query toolbar, status bar, session editor) instead of a dot. A tree group shows its children's plural Tabler icon when there is one (`box-multiple` for Types, `columns` for Columns; a column is now `table-column`), else `stacked-<icon>` — the child icon drawn twice, offset, by the icon provider (`iconFor(kind::Group, group)`). Object icons in the tree and the workspace tabs take `object.*` theme colours, looked up by icon name (`Theme.objectColorKey()`); system objects stay muted. Toolbar buttons may set `icon.color`: Run / Run All are `success`, Stop is `danger` | design-system.md §3.6, §6; decision 109 |
| 202 | **Zoom** is `Theme.zoom` (percent, 50–200, steps of 10): ThemeManager keeps the metrics.json values and scales every font pixel size, size, spacing and radius token from them (motion is not scaled), so everything built on tokens — text, rows, controls, icons, the editor and the grid — follows. View → Zoom In (`Ctrl+=`, also `Ctrl++`), Zoom Out (`Ctrl+-`), Default Zoom (`Ctrl+0`) write the `ui.zoom` setting, so it is kept across runs. Pane dividers stay a 1px line but are grabbed over 10px (`size.splitterHit`) and show as a 3px accent line while hovered or dragged | design-system.md §5; decision 107 |
| 203 | **Grid value colours by type family**: `ResultModel` gives every cell a family — integer, real, text, binary, datetime, spatial, boolean, json, uuid, network, other — from the column's kind, with the native type first for types that arrive as text, bytes or "unknown" (spatial, network, UUID); a column with no declared type (SQLite expressions) uses each value's kind. Each family has a `grid.*` theme token per theme (blue integers, navy reals, green text, purple binary, maroon dates, teal spatial — lightened for the dark theme). `grid.colors.dark` / `grid.colors.light` (objects of family → colour, all entries validated) override them live; the settings schema gained colour-map keys for this | design-system.md §3.5; decision 059 |
