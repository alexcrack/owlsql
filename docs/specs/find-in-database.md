# Find in database (decision 239)

Status: in progress (§9): a1 built.

Find where a value is stored without knowing the schema: search every table's columns of one
database for a piece of text, see which tables and columns hold it, and open a table filtered to
the matching rows. Read-only. Like DBeaver's DB Full-Text search, HeidiSQL's Find text on server
and Navicat's Find in Database (data); replacing text and searching several sessions at once are
left out (§8).

## 1. Opening it

- Command `database.findText`, **Find in Database…** (Ctrl+Alt+F; Ctrl+Shift+F is the SQL
  formatter's, sql-editor.md §3), in the Query menu and the command palette. It searches the
  session and database of the current tab, else of the tree's current row; with neither, it is
  disabled.
- Slice b: the tree's context menu on a database, schema, the tables group or selected tables
  opens it with that scope.
- It opens a **Find tab** (a workspace tab kind, `"find"`) titled `Find: <text>` with the
  `search` icon; several can be open, each with its own search.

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
- **In**: the session and database (fixed for the tab), the schemas — all non-system ones by
  default, or picked from a list (PostgreSQL; MySQL and SQLite search the one database).
- **Rows per table**: how many matching rows are counted per table (default 100; a table with
  more shows `100+`). It bounds each table's work, not the result.
- **Also numbers, dates and other types**: adds those columns, compared as text (§4).
- **Include views**: views are searched too (off: they can be expensive); materialized views
  always are.
- **Find** (Enter in the text field) starts; **Stop** cancels the running statement and the rest.
  A new Find replaces the results.
- Results: only tables with matches or errors, in the order they finish; columns that matched;
  the row count. Progress above them: tables done of total, how many with matches; when done,
  `Searched 120 tables in 4.2 s · 5 with matches`. Tables without searchable columns are skipped
  and counted in the summary.
- **Open** (double-click, Enter, or the row's menu): the table's object tab with its WHERE box
  set to the matching columns' conditions (§5); an object tab already open for that table gets
  the filter. **Copy SQL** copies the SELECT that finds the rows.
- The form's values are kept per tab and restored with the workspace; results are not — a
  restored tab shows the form and "Run the search again" (slice b).

## 3. How it runs

- **Its own connection.** The tab gets a connection of its own (`Session::workerForTab()` with
  the tab's id, released when the tab closes), so a long search blocks neither the tree, the
  completion lookups nor query tabs, and Stop is the connection's cancel. With
  `singleConnection` sessions it shares the session's one connection, like query tabs.
- **Which tables.** On that connection: the tables (and materialized views, and views if asked)
  with their searchable columns, from one catalog query for the whole database —
  `ICatalog::searchableColumns(container)` (§6) — not a `TableDef` per table.
- **One statement per table**, read-only (`ExecOptions::readOnly`), tables one after another:

  ```sql
  SELECT <c1 cond> AS m1, <c2 cond> AS m2, …
    FROM <table>
   WHERE <c1 cond> OR <c2 cond> OR …
   LIMIT <rows per table + 1>
  ```

  The client counts the rows (`+` past the limit) and which `m<i>` were true in any of them —
  the matching columns — in one round trip. Literals, not parameters: the same conditions go into
  the object tab's WHERE box (§5), and are quoted by `IDialect::quoteLiteral()`.
- **Errors** (permission denied, a statement timeout) mark that table's row and the search goes
  on. A lost connection stops it with the error above the results.
- **Prod sessions** (safety level, decisions 015, 063) ask first: "Search 120 tables of
  owl_playground on *prod-db*? Each table is read in full." with Search / Cancel.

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
- `IDialect::findTextCondition(column, kind, text, TextMatch, matchCase)` (§5); `SqlDialect`'s
  standard default is `LOWER(c) LIKE LOWER('%x%') ESCAPE '!'`.
- coreApi 19.
- App: `DatabaseSearch` (QObject, the tab's model): form properties, `start()`, `stop()`,
  progress and a results list model; `TableSearchJob`-like work runs as one task on the tab's
  worker, posting each table's result back.

## 7. Testing

- `tst_pg_dialect`, `tst_mysql_dialect`, `tst_sqlite_dialect`: `findTextCondition` — modes,
  case, escaping `%` `_` `!`, quotes and backslashes, the casts per kind; `tst_core_types`:
  `escapeLike()`.
- `tst_sqlite_catalog`: `searchableColumns()` per database and for the root, BLOBs left out,
  untyped columns searched; the conditions run against rows (wildcards, case, non-ASCII,
  untyped numbers). `tst_catalog_cache`: the default walk over the fake catalog.
- `tst_database_search` (app, SQLite session): tables found with their matching columns and
  counts, the row limit, kinds left out, Stop, an error on one table not stopping the rest, the
  filter that opens a result.
- `tst_pg_catalog`, `tst_mysql_catalog` (PostgreSQL 13 / 18, MySQL / MariaDB): `searchableColumns()`
  for a schema / database and the whole server, and the conditions run against a fixture table:
  text, JSON, UUID, enum, char, a latin1 column, integers, case on and off.
- `tst_ui_smoke`: the Find tab running, with results, in light and dark; opening a result shows
  the object tab with its WHERE filled in; the prod confirmation.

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
- **b.** Scope from the tree (context menu on database, schema, tables group, selected tables),
  schema picker, restoring the tab's form with the workspace, Copy SQL.
