# Find in database (decision 239)

Status: built (§9): slices a (a1–a3) and b (b1–b3).

Find where a value is stored without knowing the schema: search every table's columns of one
database for a piece of text, see which tables and columns hold it, and open a table filtered to
the matching rows. Read-only. Like DBeaver's DB Full-Text search, HeidiSQL's Find text on server
and Navicat's Find in Database (data); replacing text and searching several sessions at once are
left out (§8).

## 1. Opening it

- Command `database.findText`, **Find in Database…** (Ctrl+Alt+F; Ctrl+Shift+F is the SQL
  formatter's, sql-editor.md §3), in the Query menu and the command palette. It searches the
  session and database of the current tab (a query tab's database, the database in an object or
  structure tab's path, a Find tab's own), else of the tree's current row; without a database
  there, the one last expanded in the tree (`Sessions.currentDatabase()`), else the session's. With
  neither a tab nor a tree row on a session, it is disabled. A database only counts for engines
  with several per session (`Capability::MultipleDatabases`): SQLite's `main` is not a file.
- The tree's context menu: **Find in Database…** on a session, a database, a schema or the
  Tables / Views / Materialized Views group, **Find in Table…** on a table, view or materialized
  view. It opens a Find tab with that scope: the session's database from a session; the
  database from a database node (PostgreSQL, MySQL) or that attached database picked (SQLite);
  the schema picked from a schema or a group under it; views included from the Views group; that
  one table from a table. The tree selects one row at a time, so "selected tables" is the one
  under the menu.
- It opens a **Find tab** (a workspace tab kind, `"find"`, `FindTab.qml`) titled `Find`, then
  `Find: <text>` once a search starts, with the `search` icon and the focus in the text field;
  several can be open, each with its own search and connection.

## 2. The Find tab

```
┌ Find: alice@example.com ─────────────────────────────────────────────────────┐
│ Find  [ alice@example.com                    ]  [Contains ▾]  ☐ Match case     │
│ In    local database › owl_playground › [All schemas ▾]   Rows per table [100]  │
│       ☐ Also numbers, dates and other types   ☐ Include views    [Find] [Stop]  │
├──────────────────────────────────────────────────────────────────────────────┤
│ ▓▓▓▓▓▓▓▓▓▓▓░░░░░░░  34 of 120 tables · 5 with matches                          │
│ Table                    Columns                    Rows                       │
│ ▸ shop.customers          email, notes               3                         │
│ ▸ shop.event_log          message, payload           100+                      │
│ ▸ shop.orders             —                          ⚠ permission denied        │
└──────────────────────────────────────────────────────────────────────────────┘
```

- **Find**: the text (required). **Match**: Contains (default), Exact, Starts with. **Match
  case** off by default.
- **In**: the session and database (fixed for the tab; "not connected" while it isn't), then a
  picker of the **schemas** (PostgreSQL) or **attached databases** (SQLite) searched: a button
  showing `All schemas` / `All databases` or the picked names, opening a checklist with an
  "All …" box (checked, or partly when some are picked; clicking it picks all) and one box per
  scope. At least one stays checked; picking every one is the same as all. System schemas aren't
  listed (and never searched unless asked for by name, §6). The list is read on the tab's
  connection when the session connects and again each time the checklist opens. Shown only with
  more than one to choose from; MySQL has none: it searches the tab's database (all non-system
  ones when the session has none). With several SQLite databases searched, results name theirs
  (`archive.old_customers`). Opened with **Find in Table…**, the row shows the table
  (`schema.table`) instead of the picker, with an × to search the whole database; views are then
  searched whatever **Include views** says (disabled).
- **Rows per table**: how many matching rows are counted per table (default 100; a table with
  more shows `100+`). It bounds each table's work, not the result.
- **Also numbers, dates and other types**: adds those columns, compared as text (§4).
- **Include views**: views are searched too (off: they can be expensive); materialized views
  always are.
- **Find** (Enter in the text field) starts — connecting the session first if needed; **Stop**
  cancels the running statement and the rest. A new Find replaces the results.
- Results: only tables with matches or errors, in the order they finish; columns that matched;
  the row count, or the table's error in red (its tooltip has all of it). Progress above them: a
  bar and tables done of total, how many with matches; when done,
  `Searched 120 tables in 4.2 s · 5 with matches · 2 with nothing to search` (milliseconds under a
  second). Tables without searchable columns are skipped and counted in the summary. With no
  results: "Find text in every table" before a search, "Nothing found" after one.
- **Open** (double-click, Enter, or the row's menu, Open Matching Rows): the table's object tab
  with its WHERE box set to the matching columns' conditions (§5); an object tab already open for
  that table gets the filter. **Copy SQL** (the row's menu) copies the SELECT that finds the
  rows: `SELECT * FROM <table> WHERE <those conditions>`, no limit; for a table whose search
  failed, the search's own statement.
- Closing the tab stops its search and closes its connection. Find tabs are reopened with the
  workspace, disconnected like the others, with their title, database and form — text, match,
  case, types, views, rows per table, the picked scopes, the one table — and a new connection
  id; results are not kept: the tab shows "Run the search again" (Results aren't kept when
  OwlSql closes) with **Find Again** until a search starts.

## 3. How it runs

- **Its own connection.** The tab gets a connection of its own (`Session::workerForTab()` with
  the tab's id, released when the tab closes), so a long search blocks neither the tree, the
  completion lookups nor query tabs, and Stop is the connection's cancel. With
  `singleConnection` sessions it shares the session's one connection, like query tabs.
- **Which tables.** On that connection, one catalog task lists the tables (and materialized
  views, and views if asked) with their searchable columns — `ICatalog::searchableColumns()`
  (§6), not a `TableDef` per table — for the whole database: the container is the tab's database
  for engines that switch databases within a connection (`Capability::DatabaseSwitchInSession`:
  MySQL), else the root (PostgreSQL: every schema of the connection's database; SQLite: every
  attached database). Tables left with no column to search are skipped and counted.
- **One statement per table**, tables one after another in name order, each a `QueryJob` on
  the tab's connection (so Stop cancels it like a query): read-only (`ExecOptions::readOnly`,
  the session's timeout), logged as browsing (`StatementOrigin::Browse`, not in the query
  history), all its rows fetched in one batch:

  ```sql
  SELECT CASE WHEN <c1 cond> THEN 1 ELSE 0 END, CASE WHEN <c2 cond> THEN 1 ELSE 0 END, …
    FROM <table>
   WHERE (<c1 cond>) OR (<c2 cond>) OR …
   LIMIT <rows per table + 1>
  ```

  The client counts the rows (`+` past the limit) and which flags were 1 in any of them — the
  matching columns — in one round trip. `CASE … THEN 1` reads the same on every engine (a
  PostgreSQL boolean would not). Literals, not parameters: the same conditions go into the
  object tab's WHERE box (§5), and are quoted by `IDialect::quoteLiteral()`.
- **Errors** (permission denied, a statement timeout, a view that fails) mark that table's row
  and the search goes on. A lost connection (`DbError::Category::Lost` / `Connection`) or the
  connection closing (session disconnected) stops it with the error above the results.
- **Prod sessions** (safety level, decisions 015, 063) ask after the listing, when the number
  of tables is known: "Search 120 tables of owl_playground on “prod-db”? Each table is read in
  full." (without a database name: "Search 120 tables on “prod-db”? …") with Search / Cancel.
  Nothing is read before Search; Cancel stops the search.
- The form's values are read when a search starts: editing them while it runs changes neither
  that search nor how its results open.

## 4. Columns searched

The catalog lists each column with its kind and `textLike`, whether it is searched by default;
binary columns are not listed at all. The other columns are searched with "Also numbers, dates
and other types", compared as text.

| | Searched by default (`textLike`) | Never (not listed) |
|---|---|---|
| PostgreSQL | string and enum categories (`typcategory` `S`, `E`: text, varchar, char, citext, domains over them, enums), `json`, `jsonb`, `uuid` | `bytea` (and domains over it) |
| MySQL / MariaDB | char, varchar, the text family, ENUM, SET, JSON (kind `Text` or `Json`) | binary, varbinary, the blob family, BIT, spatial types |
| SQLite | declared types with text affinity (CHAR, CLOB, TEXT), JSON, and **no declared type** (such columns usually hold text) | BLOB |

Generated columns are searched like others.

## 5. Conditions per engine

`IDialect::findTextCondition(column, kind, text, mode, matchCase)` renders one column's
condition (coreApi 19). `text`'s `%`, `_` and the escape character are escaped for LIKE with
`ESCAPE '!'`.

| | Contains / Starts with | Exact |
|---|---|---|
| PostgreSQL | `"c"::text ILIKE '%x%' ESCAPE '!'` (match case: `LIKE`) | `lower("c"::text) = lower('x')` (match case: `"c"::text = 'x'`) |
| MySQL / MariaDB | `CONVERT(\`c\` USING utf8mb4) COLLATE utf8mb4_general_ci LIKE '%x%' ESCAPE '!'` (match case: `utf8mb4_bin`) | the same collations with `=` |
| SQLite | `"c" LIKE '%x%' ESCAPE '!'` (ASCII letters only ignore case); match case: `instr("c", 'x') > 0`, `substr("c", 1, n) = 'x'` (`n` in code points) | `lower("c") = lower('x')` (match case: `"c" = 'x'`; other kinds than text `CAST("c" AS TEXT) = 'x'`, as 42 = '42' is false without a type affinity) |

The `::text` cast is left out for `Text` columns on PostgreSQL (it would hide an index); other
kinds are always cast. MySQL converts every column, so a latin1 column, a number or JSON compares
the same way. `owl::escapeLike()` escapes the text for LIKE. The object tab's filter for a
result is the matching columns' conditions joined with `OR`.

## 6. API

- `ICatalog::searchableColumns(const ObjectPath &container)` → `QList<SearchTable>`
  (`path` as the tree's, `kind`, `columns`: `SearchColumn{name, type, kind, textLike}`), ordered
  by database, schema and name (`catalog::sortSearchTables()`), outside system schemas /
  databases unless one is asked for by name. The container:
  - PostgreSQL: a schema, or the connection's database for every schema — one query over
    `pg_class` / `pg_attribute` / `pg_type`; partitions are left out (their parent covers them).
  - MySQL: a database, or the root for every database — `information_schema.TABLES` joined with
    `COLUMNS`.
  - SQLite: a database, or the root for every attached one — `sqlite_schema` joined with
    `pragma_table_info()`, one query per database.
  - Default (other drivers, the fake one): `children()` walked through databases, schemas and
    the table / view / matview groups, `table()` for each.

  An object whose columns can't be read is listed without columns (skipped by the search), not
  an error for the whole listing: MySQL lists an invalid view that way with a warning; SQLite's
  joined query fails on a view over a dropped table, so it then reads each object's
  `pragma_table_info()` on its own.
- `IDialect::findTextCondition(column, kind, text, TextMatch, matchCase)` (§5); `SqlDialect`'s
  standard default is `LOWER(c) LIKE LOWER('%x%') ESCAPE '!'`.
- coreApi 19.
- App: `DatabaseSearch` (`src/app/databasesearch.h`, a `QAbstractListModel`, QML element):
  - binding: `sessionId`, `tabId`, `database` (empty: the session's);
  - form: `text`, `matchMode` (`Contains`, `Exact`, `StartsWith`), `matchCase`, `allTypes`,
    `includeViews`, `rowsPerTable` (default 100), `selectedScopes` (empty: all), `tables`
    (ObjectPaths as lists; empty: all) — set, only those are searched, compared by scope and
    name (the tree's path has a group the catalog's may not), and `selectedScopes` and
    `includeViews` don't apply;
  - scopes: `loadScopes()` lists `scopes` on the tab's connection — PostgreSQL: the schemas of
    its database (`children()` of the database node), `scopeKind` `"schema"`; others without
    `DatabaseSwitchInSession` (SQLite): the root's databases, `"database"`; MySQL: none. System
    ones are left out. A table's scope is its path's schema, else its database; the listing
    drops tables outside `selectedScopes` (not counted as skipped). Changing the session or
    database clears both, and `tables`;
  - progress: `state` (`Idle`, `Listing`, `Confirming`, `Searching`, `Finished`, `Stopped`,
    `Failed`), `running`, `tablesTotal` / `tablesDone` / `tablesMatched` / `tablesSkipped`,
    `elapsedMs`, `error`;
  - rows: one per table with matches or an error — `table` (`schema.table`, `database.table`
    when several SQLite databases were searched, or `table`), `path`,
    `kind`, `icon`, `columns` (those that matched), `rows`, `more`, `error`;
  - `start()`, `confirm()` (after `confirmationNeeded(tables)` on a prod session), `stop()`,
    `release()` (closes the tab's connection), `openResult(row)` → `{path, title, icon, filter}`,
    `resultSql(row)` / `copySql(row)` (Copy SQL); `tableSql()` gives a table's statement.
- UI: `FindTab.viewState()` gives the form saved with the workspace (`workspace.tabs`, kind
  `"find"`, `path` the database); `initialView` restores it.

## 7. Testing

- `tst_pg_dialect`, `tst_mysql_dialect`, `tst_sqlite_dialect`: `findTextCondition` — modes,
  case, escaping `%` `_` `!`, quotes and backslashes, the casts per kind; `tst_core_types`:
  `escapeLike()`.
- `tst_sqlite_catalog`: `searchableColumns()` per database and for the root, BLOBs left out,
  untyped columns searched, a view over a dropped table; the conditions run against rows
  (wildcards, case, non-ASCII, untyped numbers). `tst_catalog_cache`: the default walk over the
  fake catalog.
- `tst_database_search` (app, SQLite session): tables found with their matching columns and
  counts, tables skipped, the row limit, match modes and case, columns by kind, views, a failing
  view not stopping the rest, the filter that opens a result (it finds the same rows), the form
  read at start, Stop, not starting without text or a connection, the session closing under a
  search, the prod confirmation, the tab's own connection released; scopes — `main` alone, an
  attached database listed, none while disconnected — and a search narrowed to one, results
  named by database when several were searched; `tables` — one table, a view with views off,
  the selected scopes ignored, a same-named table in another database not matched.
- `tst_session_servers` (PostgreSQL, MySQL): a search through a saved session — text, JSON,
  integers with `allTypes`, binary left out, the filter run on the server; PostgreSQL's schemas
  as scopes (system ones left out) and a search narrowed to one, none on MySQL.
- `tst_pg_catalog`, `tst_mysql_catalog` (PostgreSQL 13 / 18, MySQL / MariaDB): `searchableColumns()`
  for a schema / database and the whole server, and the conditions run against a fixture table:
  text, JSON, UUID, enum, char, a latin1 column, integers, case on and off.
- `tst_ui_smoke` (`findInDatabase`, light and dark): the command from a query tab opens a Find
  tab on its session; a search with views lists the tables with matches, `100+` and a failing
  view's error, and titles the tab; opening a result shows the object tab with its WHERE filled
  in and the matching rows; closing the tab closes its connection; a prod session connects, then
  asks before searching; with an attached SQLite database, the picker lists both, keeps the last
  one checked, and a search covers only the picked one; from the tree, the scope of a database,
  the Views group and a session row, nothing on Indexes, Find in Database… on an attached
  database picking it, and Find in Table… searching only that table until widened.
  `tst_database_search`: a single-database engine ignores the tab's database; `resultSql()`
  runs and finds the same rows, a failed table's is the search's statement.
  `workspaceIsRestoredAfterRestart`: a searched Find tab comes back with its title and form
  (scope, table, rows per table) and no results, "Run the search again"; Find Again searches;
  Copy SQL puts the rows' SELECT on the clipboard.

## 8. Not in v1

Replace; regular expressions; searching several sessions or databases at once; searching
object names and definitions (the palette's `@` does names); binary columns; full-text indexes.

## 9. Slices

- **a.** The Find tab over the current database, in three PRs (decision 240):
  - **a1.** Core: `ICatalog::searchableColumns()` for the three engines and the default,
    `IDialect::findTextCondition()`, `escapeLike()`, coreApi 19. No UI.
  - **a2.** App: `DatabaseSearch` — one statement per table on the tab's own connection, columns
    by kind, rows per table, progress, Stop, errors per table, the filter for opening a result.
    No UI.
  - **a3.** UI: the Find tab and the `database.findText` command; form, results, progress,
    Stop, the prod confirmation, opening a result filtered.
- **b.** Scope, restore, Copy SQL, in three PRs (decision 243):
  - **b1.** The scope picker: `DatabaseSearch` scopes (`loadScopes()`, `selectedScopes`), the
    In row's checklist of schemas (PostgreSQL) or attached databases (SQLite). Built.
  - **b2.** From the tree's context menu: Find in Database… on a session, database, schema or
    the Tables / Views group, Find in Table… on a table, view or materialized view, opening a
    Find tab with that scope (a table list in `DatabaseSearch`). Built.
  - **b3.** Find tabs restored with the workspace — the form and scope kept, results not: the
    tab shows "Run the search again" with Find Again; Copy SQL in a result's menu. Built.
