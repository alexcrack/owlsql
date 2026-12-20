# Export and import (decision 246)

Status: built (§9): a and b; XLSX export moved after 1.0 (decision 252).

Get a table's or a query's rows out to a file, and a CSV file's rows into a table. **Export**
writes every row the grid stands for — not only the loaded page — to CSV, TSV, JSON, JSON Lines
or SQL INSERT, from one dialog with a preview; XLSX comes after 1.0 (§8). **Import** reads a CSV
file into an existing table, mapping its columns, or into a new table created from it. Like
DataGrip's Export Data / Import, HeidiSQL's Export grid rows / Import CSV file, DBeaver's data
transfer; exporting many tables at once and other import formats are left out (§8).

## 1. Opening it

- **Export…** (command `grid.export`, no default shortcut; the palette and **File** menu) on the
  current tab's grid: also in the grid's cell context menu and as a button (object tab: in the
  footer next to the pager; query result: in the result's bar).
  - One export at a time: Export… while one runs, or while a failed or cancelled one hasn't been
    seen, shows that one.
  - **Object tab:** the table or view with the tab's WHERE filter and sort — every row, not the
    page. Columns hidden in the grid are left out (§2 Columns).
  - **Query result:** the result's statement (§3.2).
- **Import CSV…** (command `table.importCsv`, no default shortcut; the palette and **File** menu
  when the current tab is a table's):
  - into an existing table: the tree's context menu on a table (connected sessions), the object
    tab's toolbar (tables, not views);
  - into a new table (**Import CSV into New Table…**): the tree's context menu on a schema, a
    Tables group, or a database of an engine without schemas (MySQL, SQLite); connected sessions.
  - Production sessions: allowed, with the confirmation of §5.3.

## 2. The Export dialog

```
┌ Export customers ─────────────────────────────────────────────────────────────┐
│ Format      ◉ CSV   ○ TSV   ○ JSON   ○ JSON Lines   ○ SQL INSERT                 │
│ Options     Delimiter [Comma ▾]  Quote [" ▾]  ☑ Header row  NULL as [      ]     │
│             Line ending [CRLF ▾]  Encoding [UTF-8 ▾]  ☐ BOM                      │
│ Rows        customers WHERE country = 'DE' ORDER BY id — about 52 000           │
│ Columns     12 of 14                                            [Choose…]       │
│ File        [ ~/Exports/customers.csv                              ] [Browse…]  │
│ ─ Preview (first 20 rows) ─────────────────────────────────────────────────── │
│ id,name,email,country                                                          │
│ 1,Alice,alice@example.com,DE                                                   │
│ …                                                                              │
│                                                          [Cancel]  [Export]    │
└────────────────────────────────────────────────────────────────────────────────┘
```

- **Format** and its options (the last ones used are remembered per format in `UiState`,
  `export.<format>`, and the format in `export.format`; the SQL table name is not remembered):
  - **CSV**: delimiter (comma, semicolon, tab or pipe), quote (`"` or `'`), header row
    (on), NULL as (empty by default), line ending (CRLF, RFC 4180, or LF), encoding (UTF-8, or
    any encoding `QStringEncoder` knows: UTF-16 / 32, Latin-1, the system's), BOM (off). A field
    is quoted when it holds the delimiter, the quote or a line break; quotes in it are doubled.
  - **TSV**: a tab delimiter, LF, no quoting; tabs, line breaks and backslashes in values are
    written as `\t`, `\n`, `\r` and `\\` (Copy As's TSV writes them as spaces).
  - **JSON**: an array of objects, one per line (`[`, `  {"id": 1, …},`, `]`), or compact on
    one line. **JSON Lines**: one compact object per line.
  - **SQL INSERT**: the target table's name as written in the statements (default: the table's
    qualified name, or `"result"` for a query), rows per statement (1–1000, default 100; one row:
    `INSERT … VALUES (…);` on one line, as Copy As; more: `VALUES` then a row per line), and
    optionally the `CREATE TABLE` first (a table: `ICatalog::ddl()`, read on the export's
    connection), then a blank line.
- **Values** follow Copy As (decision 184): NULL as above, `null` in JSON, `NULL` in SQL;
  integers, floats and booleans unquoted in JSON, decimals as strings; dates and times in ISO
  8601; binary as `0x` + hex in text formats, the dialect's literal in SQL; JSON / JSONB values
  as JSON in JSON, as text elsewhere. Values are never cut short (§3.1).
- **Rows**: what will be read, as one line — the statement read (the browse query for an object
  tab) — and the row count when the tab knows it (`about` when estimated). For a query result
  that isn't run again (§3.2): `The 2 rows in the grid` (`…, and the rest of the result, read
  first` while the grid's last result has more; `Only the 1 000 rows loaded in the grid` for an
  earlier result of the run, which can't fetch more), and a warning line saying why and that
  values cut short for display stay cut.
- **Columns**: every column of the grid in its order, those hidden in the grid unticked;
  **Choose…** opens a checklist with up / down buttons to leave some out or reorder them.
- **File**: a path, with a default name from the table (`customers.csv`) or `result.csv` — the
  extension follows the format — in the last folder used (`export.folder`), else Documents;
  **Browse…** opens a save dialog. An existing file asks to replace it.
- **Preview**: the first 20 rows written as the chosen format, refreshed as options change
  (from the grid's loaded rows; nothing is read for it).
- **Export** starts it (§3) and turns the dialog into progress: rows written, bytes, elapsed;
  **Cancel Export**; **Close** keeps it running with an item in the status bar (`Exporting
  customers.csv · 15 000 rows`; click: back to the dialog). Done: `Exported 52 013 rows to
  customers.csv in 3.1 s` with **Show in Folder** and **Open**; closed before it finished, the
  status bar keeps the outcome until the dialog is opened again. Failed or cancelled: the
  message, and no file left behind.

## 3. How export runs

### 3.1 Reading

- On its **own connection** (`Session::workerForTab("export:<n>")`, on the grid's database),
  released when the export ends: the tab, the tree and other exports aren't blocked, and Cancel
  is that connection's cancel.
- With `ExecOptions{readOnly}` and a preview limit out of reach (1 GB, against the grid's
  64 KB): no value is cut short. MySQL's prepared statements (a query with parameters) bind at
  most 64 KB per text column and read a longer value whole with `mysql_stmt_fetch_column()`, up
  to the limit, rather than binding buffers of the limit's size.
- Streamed: batches of 1000 rows from the `QueryJob` are formatted and written as they arrive,
  and the paused job is asked for the next; memory stays at one batch whatever the row count.
  Only the statement's first result is written.
- Written through `QSaveFile`: the file appears only when complete; Cancel or an error discards
  it.

### 3.2 What is read

- **Object tab:** the browse query (`IDialect::browseQuery()`, `SELECT * FROM <table> WHERE
  <filter> ORDER BY <sort>`) without `LIMIT` / `OFFSET`; the chosen columns are picked from its
  rows by name, in the chosen order.
- **Query result:** its statement is run again on the export connection with the same bound
  parameters, when it only reads (`IDialect::classify()` is `Read`) and the query tab is not
  inside a transaction. Otherwise — a write, a procedure call, or uncommitted changes only the
  tab's connection sees — running it again would repeat it or read something else, so the
  rows the grid has are written instead: fetched to the end on the tab's connection first
  (*Fetch all*; only the last result of a run can, an earlier one writes the rows it loaded),
  values cut short for display stay cut, and the dialog says so before Export.
  They are written 2 000 rows per event-loop turn, so the window stays responsive.
- Production sessions: reading needs no confirmation.

## 4. The Import dialog

```
┌ Import into customers ───────────────────────────────────────────────────────┐
│ File        [ ~/Downloads/customers.csv                            ] [Browse…]  │
│ Read as     Delimiter [Semicolon ▾]  Quote [" ▾]  Encoding [UTF-8 ▾]  ☑ Header row │
│             NULL as [    ]  ☑ Empty is NULL  Skip lines [0]                      │
│ ─ Columns ──────────────────────────────────────────────────────────────────── │
│ Table column      Type          From CSV                Sample                  │
│ id                integer       [ id            ▾]      1                       │
│ name              text          [ full_name     ▾]      Alice                   │
│ email             text          [ email         ▾]      alice@example.com       │
│ created_at        timestamptz   [ (default)     ▾]      —                       │
│ ─ Preview (first 100 rows) ───────────────────────────────────────────────── │
│ id │ full_name │ email              │ signup                                    │
│ …                                                                              │
│ 1 value(s) in the preview won't convert to their column's type; the server decides. │
│ ☐ Delete the table's rows first                        [Cancel]  [Import]       │
└────────────────────────────────────────────────────────────────────────────────┘
```

- **File** and **parsing**, detected from the file's first 64 KB: delimiter (`,` `;` tab `|`: the
  one splitting the first 20 records into the same number of fields, the most of them), quote
  (`"`), encoding (a BOM, else UTF-8 when the bytes are valid UTF-8, else Windows-1252 — Latin-1
  where the converter lacks it; changeable), header row (a first record of distinct, non-empty,
  non-numeric names); then NULL as, empty text as NULL (on), lines to skip. RFC 4180: quoted
  fields with doubled quotes and line breaks; a stray quote inside an unquoted field is kept as
  text; empty lines are skipped.
- **Columns**: one row per table column, with **From CSV** a CSV column (matched by header name,
  case and `_` / space ignored; by position when the file has no header), `(default)` (left out
  of the INSERT: the column's default or NULL; also for generated columns) or `(NULL)`. A
  required column (not nullable, without a default, not generated or auto-incremented) left out
  is an error before Import. Sample: the first row's value.
- **File**: typed, or **Browse…**; choosing one detects how it is read (the options are set from
  it, then changeable) and matches the columns again, as does changing the header option.
- **Preview**: the first 100 parsed rows as a grid, line breaks in a field shown as spaces;
  cells of a mapped column that won't convert to its type (numbers, booleans, binary — §5.1;
  other types are the server's to convert) are marked, with how many under it, as a warning: the
  server decides. A reading error (an unclosed quote, an unknown encoding) replaces the
  preview's title and stops Import. The file isn't counted before Import (that would read it
  twice); the progress gives the rows.
- **Delete the table's rows first** (off): `DELETE FROM` in the same transaction.
- **Import** (needs a file, the table's columns, and no problem: a required column left to
  `(default)`, or no column imported, listed in red) turns the dialog into progress: rows
  written, the line read, the time; **Cancel Import** rolls back. The dialog can't be closed
  while it runs. After a failure or Cancel, **Back** returns to the form. Done: `Imported 1 240 rows into customers in 0.8 s`, and the table's object tab,
  if open, reloads. Failed: the line number and the server's message (which names the column
  when the engine does); nothing is kept. A line with fewer fields than a mapped column needs
  fails with its line, as does an unclosed quote.

### 4.1 Into a new table (decision 251)

```
┌ Import into a new table ─────────────────────────────────────────────────────┐
│ File        [ ~/Downloads/Orders 2026.csv                          ] [Browse…]  │
│ Table       [ orders_2026                                                    ]  │
│ Read as     …                                                                  │
│ Column            Type              Key   From CSV                             │
│ [ id         ]    [ integer     ▾]  ☑     Order Id · 1                        │
│ [ customer   ]    [ text        ▾]  ☐     Customer · Alice                     │
│ SQL   CREATE TABLE "public"."orders_2026" (                                     │
│           "id" integer NOT NULL, …                                             │
│ ─ Preview (first 100 rows) ───────────────────────────────────────────────── │
│                                                        [Cancel]  [Import]       │
└────────────────────────────────────────────────────────────────────────────────┘
```

- **Table**: the file's name made an identifier (`Orders 2026.csv` → `orders_2026`), replaced
  when another file is chosen unless edited.
- **Columns**, one per CSV column: a **name** (its header lowered, characters other than letters
  and digits as `_`, made unique: `full_name_2`; `column_3` without a header), a **type**
  (inferred; typed or picked from the structure editor's list for the schema or database,
  decision 217) and **Key** (none by default; one column, which is then NOT NULL). Changing how
  the file is read (delimiter, header, NULL text…) infers them again.
- **Inferred types**, from the preview's rows (NULLs left out) — every value must read as the
  type, else the next one; none: text:

  | Values | PostgreSQL | MySQL | SQLite |
  |---|---|---|---|
  | whole numbers in 32 bits | `integer` | `int` | `INTEGER` |
  | whole numbers in 64 bits | `bigint` | `bigint` | `INTEGER` |
  | numbers with `.` decimals (or larger) | `numeric` | `decimal(p,s)` sized to them | `NUMERIC` |
  | `true` `false` `t` `f` `yes` `no` | `boolean` | `boolean` | `BOOLEAN` |
  | ISO dates | `date` | `date` | `DATE` |
  | ISO date and time (dates too), no offset | `timestamp` | `datetime` (`datetime(6)` with fractions) | `DATETIME` |
  | anything else | `text` | `varchar(255)`, longer: `text` | `TEXT` |

  Numbers with leading zeros (`007`), exponents, `.5` or `1.` stay text; `0` and `1` alone are
  integers.
- **SQL**: the CREATE TABLE as it will run, updated as the columns change (or `—` while it can't
  be made). What stops Import: no table name, no column, or the DDL refused (an empty or
  duplicate column name, a column without a type), listed in red.
- The table is created with the structure editor's DDL (`IDialect::tableChanges()`, decisions
  212, 216) as the first steps of the import, inside its transaction where the engine allows it
  (PostgreSQL, SQLite: a failed import leaves no table); MySQL commits DDL, so there it runs
  before the transaction and a failed import drops the table again. A table of that name
  already there fails with the server's message.
- Done: `Created orders and imported 1 240 rows in 0.8 s`, the tree lists the table, and
  **Open Table** opens it. Production sessions confirm first with the CREATE TABLE and the
  INSERT (§5.3). Delete first doesn't apply.

## 5. How import runs

### 5.1 Values

- Text from the file is converted with the grid's paste rules (`ResultModel`'s text → `Value`
  by column kind, decision 105): numbers with `.` decimals, booleans `true/false/t/f/1/0/yes/no`,
  dates and times ISO 8601, binary as `0x` + hex. Anything else stays text and the server
  converts or refuses it. MySQL's `BOOLEAN` is `tinyint(1)`, an integer to the catalog: its
  boolean words are written as 1 / 0.

### 5.2 Statements

- On its own connection (`workerForTab("import:<n>")`), in **one transaction**: all rows or none.
- Multi-row `INSERT INTO t (cols) VALUES (…), (…)` with bound parameters (`$n` on PostgreSQL,
  `?` elsewhere), 500 rows per statement (fewer when the engine's parameter limit needs it:
  SQLite 32 766, MySQL 65 535, PostgreSQL 65 535 per statement). The statements are logged as
  internal, so the Log panel isn't flooded; `DELETE FROM` is logged as the user's.
- Each batch runs in a savepoint. When one fails, it is rolled back to the savepoint and its rows
  are inserted one by one until one fails, which gives the line and the server's message (on
  PostgreSQL the failed statement aborts the transaction, so this needs the savepoint); then
  everything is rolled back.
- The whole import is one task on the import connection's thread: the file is read in a stream
  there, so memory stays at one batch; progress (rows, line) is reported after each batch;
  Cancel takes effect after the batch being written.
- Faster paths (`COPY FROM STDIN`, `LOAD DATA LOCAL INFILE`) are left for later (§8).

### 5.3 Production sessions

Before Import: a confirmation with the file, the table and the session's name, whether every
row is deleted first, and the statement as it runs for one row (`INSERT INTO … (…) VALUES (?,
?), …`; `CsvImport::statementPreview()`), as for other writes (decision 102). Into a new table:
the table's name, its CREATE TABLE (`createPlan()`) and the INSERT.

## 6. API

- App (`src/app/export/`, `src/app/import/`, QML elements):
  - `ExportWriter` (`export/exportwriter.h`, abstract): `begin(columns)`, `row(values)`,
    `end()`, each returning the text to append; `truncatedValues()`. `CsvWriter` (CSV and TSV,
    `CsvOptions`), `JsonWriter` (`Pretty`, `Compact`, `Lines`), `SqlInsertWriter` (a dialect,
    `SqlInsertOptions`); `makeExportWriter(format, options, dialect)` from the dialog's options
    (`csv`, `tsv`, `json`, `jsonl`, `sql`). Copy As's TSV, CSV, JSON and INSERT go through them
    (without the last line break); Markdown and the IN list stay in `ResultModel`.
  - `DataExport` (`export/dataexport.h`, a QML element per Export dialog): `sessionId`,
    `database`, the source (`table` path + `where` + `orderBy` [{column, descending}], or
    `statement` + `params` [{value, isNull}] as `QueryRunner` binds them, or a `model`),
    `columns` (names; empty: all), `format`, `options` (the writer's, plus `encoding`, `bom`,
    `createTable`), `file`; `preview(model, rows)` → text; `start()`, `cancel()`; `state`
    (`Idle`, `Running`, `Finished`, `Cancelled`, `Failed`), `running`, `rows`, `bytes`,
    `elapsedMs`, `error`; `finished()`.
  - For the dialog: `DataExport::sourceText()` (the statement read, one line), `encodings()`,
    file helpers; `QueryRunner::exportSource(index)` (`{sql, params, database, rerun, reason,
    complete}`) and `fetchAll()`; `TableBrowser::exportOrder()` (the sort, then the key, as
    browsing reads it). The dialog is `ui/qml/ExportDialog.qml`, one in `Main.qml`; the tabs
    build its request (`exportData()`).
  - `CsvReader` (`import/csvreader.h`): RFC 4180 over a `QIODevice` with a `CsvFormat`
    (delimiter, quote, encoding, header, skipLines), decoded in a stream; `next(fields)`,
    `line()` (where the record started), `error()`; `static detect(sample)` (delimiter,
    encoding, header from the first 64 KB), `encodings()`.
  - `CsvImport` (`import/csvimport.h`, a QML element per Import dialog): `sessionId`,
    `database`, target `table` path, `file`, `options` (the `CsvFormat`'s, plus `nullText`,
    `emptyIsNull`), `mapping` ({table column: a CSV column's index, `Default` or `Null`}),
    `deleteFirst`; `columns` (the table's, from `loadTable()`: name, type, nullable, hasDefault,
    required), `csvColumns`; `detect()`, `preview(rows)` ({columns, rows, lines, error}),
    `autoMapping()`, `problems()`; `start()`, `cancel()`; `state`, `running`, `rows`, `line`,
    `elapsedMs`, `error`, `errorLine`; `finished()`; `static rowsPerStatement(driver,
    columns)`. Into a new table (§4.1): `createTable`, `table` the new table's path,
    `newColumns` ([{name, type, source}]), `primaryKey`, `typeChoices` (after `loadTypes()`);
    `inferColumns(rows)`, `tableNameFromFile()`, `createPlan()` ({sql, error}); `static
    inferType(driver, values)`, `static identifier(text, fallback)`.
- Core: none so far (a1 changed only the MySQL driver's prepared fetch). The limit of bound
  parameters per statement is kept in `CsvImport` by driver id; if more needs it, it goes on
  `IDialect` with coreApi bumped.

## 7. Testing

- `tst_export_writers`: each format — quoting, delimiters, line endings, NULL, numbers,
  decimals, dates, binary, JSON values, non-ASCII, empty results, rows per INSERT, the options
  as the dialog keeps them; Copy As's own tests (`tst_table_browser`, `tst_query_editor`) still
  pass through the writers.
- `tst_data_export` (SQLite session): a table with a filter, sort and picked columns, every row
  (more than one batch), a value longer than the preview limit whole; a query run again with
  its parameters; SQL INSERT with the CREATE TABLE first and batches; JSON Lines with a BOM; a
  model's rows in its shown order, more than one step; Cancel leaves no file; failures (a bad
  statement, no rows, no file, an unknown format or encoding, not connected); the connection
  released.
- Conformance (every engine): a larger preview limit reads a 200 000-character value whole.
  `tst_mysql_driver`: prepared statements with long text and binary values at the grid's limit,
  the export's (whole, without buffers of the limit's size) and one between.
- `tst_csv_reader`: RFC 4180 cases (quotes, doubled quotes, line breaks in fields and their
  line numbers, CRLF / LF / CR, empty fields and lines, a stray quote, no last line break),
  options (delimiter, quote, skipped lines), an unclosed quote, encodings (BOM, UTF-16,
  Latin-1, unknown), a stream of several chunks, detection (each delimiter, quoted delimiters,
  header or not, BOM, UTF-16, an 8-bit file).
- `tst_csv_import` (SQLite): detection and preview, mapping by name and by position, required
  columns, `Default` and `Null`, empty and NULL text, values stored with the column's types,
  more than two batches, a bad row in the third batch rolling everything back (the DELETE too)
  with its line number, Delete first, Cancel, failures (a short line, an unclosed quote, a
  required column, no file, an unknown encoding, not connected), the connection released, rows
  per statement; the inferred types per engine, identifiers; into a new table — its columns,
  CREATE TABLE, key, the rows in, a failure leaving no table, an existing name refused.
- `tst_session_servers` (PostgreSQL, MySQL): an export as JSON with the engines' types (JSON,
  numeric, timestamps, bytea / VARBINARY, a 100 000-character text whole), and as SQL INSERT run
  back into a copy of the table, identical; an import with the engines' types (decimal,
  timestamp, date, boolean, binary, a default), a duplicate key on line 902 named and nothing
  kept, and a 200-column table at 327 rows (65 400 parameters) per INSERT; into a new table
  with the inferred types as the engine stores them, and a failing one leaving no table
  (MySQL: dropped again).
- `tst_ui_smoke` (`exportDialog`): from an object tab with a filter and a hidden column, the
  Rows line, the columns, the CSV and SQL previews, every filtered row written, the remembered
  options, the replace question; a query result run again (JSON Lines) and one that writes
  exported from the grid with its warning; an endless query closed into the status bar item,
  back to the dialog and cancelled with no file left; light and dark screenshots.
  `csvImportDialog`: from an object tab, a file's delimiter detected, its columns matched by
  name, a value that won't convert marked, a required column left out stopping Import, an
  import reloading the tab; on a production session the confirmation with the statement and
  Delete first, nothing run; light and dark screenshots. `csvImportNewTable`: the name and
  columns from a file, a type changed marking a cell, a key that follows a rename, the CREATE
  TABLE shown, no name stopping Import, the table created and opened, the production question
  with the CREATE; light and dark screenshots.

## 8. Not in v1

XLSX export (after 1.0, decision 252); exporting several tables at once or a whole database (dump /
backup is post-1.0); export straight from the editor without the grid; HTML, XML, Markdown files
(Markdown stays in Copy As); import from JSON, XLSX or SQL files; `COPY` / `LOAD DATA` fast paths;
upsert / skip-duplicates on import; saved export / import profiles; compression.

## 9. Slices

- **a.** Export (decision 246):
  - **a1.** App: the writers (Copy As moved onto them), `DataExport` reading a table or a
    query on its own connection into a file, Cancel, no file left behind. No UI. Built.
  - **a2.** UI: the Export dialog, `grid.export` from object tabs and query results, preview,
    progress in the dialog and the status bar, Show in Folder. Built.
- **b.** Import CSV:
  - **b1.** App: `CsvReader` with detection, `CsvImport` into an existing table — mapping,
    conversion, batched INSERTs in one transaction, errors by line. No UI. Built.
  - **b2.** UI: the Import dialog for an existing table, from the tree and the object tab; the
    prod confirmation. Built.
  - **b3.** Into a new table: inferred types, the table created from the structure editor's DDL
    (decision 251). Built.
- **c.** XLSX export — moved after 1.0 (decision 252); its library is chosen then.
