# Plugin ideas

Status: ideas, not specs (decision 274). Post-1.0 features built on the feature plugin interface
(roadmap: Feature plugins, decision 267). Each becomes a spec, with its decisions, before it's
built; whether each is open or closed is decided then.

Where OwlSql can win isn't catching up with pgAdmin, DBeaver or DataGrip, but what it already
does differently: safety (session levels, staged edits, SQL shown before anything runs), speed and
keyboard use, and knowing the full object model of each database.

---

## 1. Planned (vision.md)

### 1.1 EXPLAIN visualizer

- **Explain** and **Explain Analyze** commands on the statement at the cursor; their result is a
  **Plan** tab among the query tab's result tabs. An `EXPLAIN (FORMAT JSON) …` typed by hand gets
  an "Open as plan" action.
- Views: **diagram** (a card per node: operation, table or index, self time with a heat bar,
  actual against estimated rows; edges as thick as their rows), **table** (the tree as indented
  rows: self and total time, rows, misestimate ×N, loops; for big plans), **text** (the raw plan).
  A details panel for the selected node; a summary with planning and execution time, warnings and
  the top hotspots.
- Warnings by fixed rules: misestimates of ×10 or more, filters removing most of the rows read,
  sorts and hashes spilling to disk, nested loops over scans, hash batches, sequential scans of
  large tables inside loops.
- One plan tree for every engine: PostgreSQL `EXPLAIN (FORMAT JSON, ANALYZE, BUFFERS)`, MySQL
  `FORMAT=JSON` and `EXPLAIN ANALYZE`, MariaDB `ANALYZE FORMAT=JSON`, SQLite `EXPLAIN QUERY
  PLAN`; engines without timings show cost or structure only.
- Explain Analyze runs the statement: a write is wrapped in a transaction and rolled back, after
  asking; production sessions always ask.
- Parsers tested on plans captured from the test servers. Later: comparing two plans, a plan
  history per query.

### 1.2 Activity dashboard

Built as the first closed plugin (decision 283); its spec is in `owlsql-extras`
(`docs/specs/activity-dashboard.md`). The notes below are the idea it started from.

- A workspace tab per connected server, polling every 1–10 s (paused while hidden) on **its own
  connection**.
- Tiles with 15-minute sparklines: connections against the limit, active sessions, lock waits,
  transactions and queries per second, cache hit ratio, replication lag.
- **Sessions** (user, app, state, wait event, duration, query; blocked sessions under the one
  blocking them), **Locks**, **Top statements** (`pg_stat_statements`, MySQL statement digests),
  **Database** (sizes, biggest tables, dead rows, buffer pool), **Replication**.
- Actions: copy, open in a query tab, Explain, **Cancel query** and **Kill session** (confirmed,
  production confirmation, logged).
- PostgreSQL, MySQL and MariaDB; not SQLite. Missing privileges (`pg_monitor`, `PROCESS`) are
  named. Charts drawn with Qt Quick Shapes (Qt Graphs is GPL-only).

### 1.3 ERD

- A diagram of a schema, or of chosen tables (sidebar menu, drag and drop): table boxes with key
  icons, types and nullability (all columns, keys only or names only), crow's-foot relationships
  between the real columns, views and their dependencies optional.
- Layered or grid layout, right-angle routing, then dragged by hand; selecting a table dims all but
  its neighbors; level of detail when zoomed out, minimap, search, colors per schema.
- Saved per session and restored with the tabs; "Save as" a `.owlerd` file. Refreshing marks what
  changed in the live schema.
- Export: SVG, PNG, PDF; Mermaid, DBML, PlantUML. Optional inferred relationships from naming
  (`customer_id` → `customers.id`), dashed, for schemas without foreign keys.
- Later, **design mode**: add tables, columns and relationships on the canvas, as staged DDL
  through the structure editor's preview and run.
- Needs a bulk catalog read (every table of a schema in a few queries).

### 1.4 Also planned

Schema diff (two schemas, migration SQL through the preview), backup and restore (pg_dump,
mysqldump with progress), PL/pgSQL debugger.

---

## 2. New candidates

### 2.1 Change sets (the strongest candidate)

Every change staged and run in a session (grid edits, the structure editor, object editors) is
collected into a reviewable **change set**, which can be:
- exported as a migration: plain up/down SQL, or Flyway, Liquibase, Alembic, Rails, Prisma;
- replayed on another session (staging → production) with the production confirmation, after
  checking the target is in the expected state;
- undone, with a generated undo script where the change can be undone.

It turns what OwlSql already does (stage, preview, run) into the migration files a team commits,
which no mainstream GUI tool connects.

### 2.2 Health check and index advisor

A report of what's wrong, each finding explained with the SQL to fix it (through the preview):
missing indexes on foreign keys, unused and duplicate indexes, bloat, sequences close to running
out, transaction ID wraparound, autovacuum falling behind, tables without a primary key, risky
settings. The **index advisor** proposes indexes from the slowest statements and their plans; on
PostgreSQL with HypoPG it shows the plan with an index that isn't created. Reuses the EXPLAIN
parser and the dashboard's data.

### 2.3 Data compare and safe copies

- **Data compare** of a table across two sessions, differences in the grid, a sync script
  through the preview.
- **Subset and mask**: a consistent subset of production (from chosen rows, following foreign
  keys) copied to a dev database, with personal data masked by rules per column, the same value
  masked the same way in every table.
- **Copy across engines** (MySQL → PostgreSQL, anything → SQLite) with type mapping.

### 2.4 SQL notebooks and runbooks

Markdown, SQL cells, parameters and results (grids, simple charts) in one file to commit or share.
**Runbooks**: steps with checks between them, under the session's safety level. Results can be
kept in the file, as a report.

### 2.5 Smaller

- **Test data generator**: realistic data that respects types, foreign keys, unique and check
  constraints (shares the masking code).
- **Assistant** (opt-in, own key or a local model): SQL from a description with the real schema,
  explaining a query, fixing an error.
- **Schema documentation**: an HTML or Markdown site from the catalog, comments and the ERD.
- **Quick charts** from results: better as an open feature of the app.

---

## 3. Packs

- **DBA pack**: EXPLAIN visualizer, activity dashboard, health check and index advisor.
- **Team pack**: schema diff, data compare and sync, change sets, subset and mask, test data.
- **Open in the app**: what makes OwlSql worth trying, e.g. a read-only ERD, quick charts, the
  dashboard's sessions.

Closed plugins are free on Linux and come with the paid Windows and macOS builds (decision 267).

## 4. What the plugin interface needs

Designed for the first three plugins (EXPLAIN, the dashboard, schema diff); editor integration
(debugger, assistant) later.

| Need | Used by |
|---|---|
| Commands with default shortcuts (menus, palette, `keybindings.json`) | all |
| Running SQL on a tab's connection, through the safety guard | EXPLAIN, health check |
| A result tab in the query tab; actions on results | EXPLAIN |
| A workspace tab with saved state, restored at startup | dashboard, ERD, notebooks |
| Its own connection on a session (tunnel, keychain password reused) | dashboard, debugger |
| Sidebar menu entries; drag and drop of objects | ERD, schema diff, dashboard |
| Opening an object's, structure or query tab | all |
| The catalog, with a bulk read | ERD, schema diff, health check |
| Two sessions at once | schema diff, data compare, change sets |
| Staged DDL into the preview and run flow | ERD design mode, schema diff, change sets |
| Files: open and save dialogs, own file types | ERD, notebooks, backup |
| Running external tools with the session's connection details | backup and restore |
| QML modules from plugins on `OwlSql.Theme` and `OwlSql.Style` | all |
| Settings under the plugin's own prefix | all |
