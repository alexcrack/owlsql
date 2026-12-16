# Spec: SQL editor (draft v0.1)

Status: **draft**, decisions 091–098 (see `../decisions.md`).

> **Implemented (M1.12a, decisions 186–190):** `SqlEditor.qml` (TextArea, line-number gutter,
> statement tint and ▶ marker, run keys), `EditorController` (statement index, current statement,
> what a run sends), `EditorHighlighter` (§2, incremental with per-block state), `QueryRunner`
> (sequential runs on the tab's connection) and `QueryTab.qml`. Not yet: folding, bracket matching,
> auto-close, find / replace, completion (planned: §4, decision 235), formatting, diagnostics squiggles (§4–§7), the large-script
> banner and Run SQL file (§3.1).
> **M1.12b (decisions 191–195):** a result tab per statement with rows plus Messages, server error
> marks (§6), the placeholder prompt and safety guards before a run, Copy as… on query results.
Covers: editor component architecture, highlighting, statement detection, execution keys,
completion engine, formatter, diagnostics, modes, performance targets and technical risks.

---

## 1. Architecture

```
SqlEditor.qml  (public QML API — the only thing the rest of the UI uses)
 ├─ Gutter            line numbers · fold markers · ▶ current statement · error icons
 ├─ TextArea          QQuickTextEdit-based text surface (v1 implementation)
 ├─ Decorations       C++ QQuickItem overlay: statement tint, bracket match, find hits,
 │                    error squiggles — painted for the visible range only
 ├─ CompletionPopup   list + detail pane (signature, column type, FK hint)
 └─ FindBar           find / replace, regex, case, whole word
          │
EditorController (C++, QML_ELEMENT) — owns all logic, works on the QTextDocument
 ├─ EditorHighlighter   own highlighter: KSyntaxHighlighting::AbstractHighlighter tokenizes,
 │                      formats applied in batches (decision 130) — not QSyntaxHighlighter
 ├─ StatementIndex      dialect.split() results, refreshed off-thread (debounced 150 ms)
 ├─ FoldingModel        foldable ranges: statements, BEGIN…END, $$ bodies, comment blocks
 ├─ BracketMatcher, AutoCloser
 ├─ CompletionEngine    (OwlCore, pure C++)
 ├─ Formatter           (OwlCore, pure C++)
 └─ DiagnosticsModel    server errors mapped to document ranges
```

**Swappability (decision 016):** all behavior lives in `EditorController` and OwlCore. The
`TextArea` is only a rendering/input surface. A future scene-graph editor replaces the
TextArea + Decorations pair and binds to the same controller — `SqlEditor.qml`'s API doesn't change.

### 1.1 Public QML API (sketch)

```qml
SqlEditor {
    mode: SqlEditor.Sql            // Sql | Json | ReadOnlySql (DDL views, log details)
    dialect: session.dialect       // drives highlighting definition, splitting, completion
    catalog: session.catalogIndex  // null → no schema-aware completion
    readOnly: false
    text: buffer.content

    signal runRequested(var statements, int scope)   // Current | All | Selection
    function currentStatement()       // { text, start, end }
    function markError(position, message)
    function goTo(line, column)
    function formatSelectionOrStatement()
}
```

---

## 2. Highlighting

- KSyntaxHighlighting definitions: `SQL (PostgreSQL)`, `SQL (MySQL)`, `SQL` (SQLite) and `JSON`.
- Themes: own `Owl Dark` / `Owl Light` (decision 062); any bundled KSH theme selectable.
- **Own highlighter, not `QSyntaxHighlighter`** (decision 130). Measured in M1.2: on a laid-out
  `QQuickTextEdit`, `QSyntaxHighlighter` marks every re-highlighted block dirty separately and each
  mark relayouts everything below it — a full re-highlight of 1 MB took ~80 s. `EditorHighlighter`
  tokenizes with `KSyntaxHighlighting::AbstractHighlighter::highlightLine`, keeps the end-of-line
  `State` per block (`QTextBlockUserData`), sets formats with `QTextLayout::setFormats`, and marks
  the touched range dirty **once** per pass: ~0.5 s per MB for a full pass, linear.
- Edits: re-tokenize from the changed block forward until the stored state matches again, then one
  dirty mark for the touched range. Full passes (theme or dialect change) run as one batch with a
  busy indicator. Loading a file attaches the highlighter **before** setting the text, so the first
  pass happens before layout (~0.7 s per MB including load).
- The highlighter must leave the input-method preedit area alone (`QTextLayout::preeditAreaText`).
- Optional (post-v1): semantic tint for known table/column names from the catalog.

---

## 3. Statements and execution

- Statement boundaries come from `dialect.split()` (quotes, comments, PG dollar quotes, MySQL
  `DELIMITER`), recomputed on a document snapshot in a worker thread after edits.
- The statement under the cursor gets a subtle background tint and a ▶ gutter marker, so
  **Ctrl+Enter's target is always visible** (decision 092).

| Key | Action |
|---|---|
| Ctrl+Enter | Run current statement |
| F9 / Ctrl+Shift+Enter | Run all statements (sequentially, one result tab each) |
| Shift+F9 | Run selection (split into statements) |
| Esc (while running) / toolbar ■ | Cancel |
| Ctrl+Shift+F | Format selection or current statement |
| Ctrl+Space | Completion |
| Ctrl+F / Ctrl+H | Find / Replace |
| Ctrl+/ | Toggle line comment |
| Ctrl+[ / Ctrl+] | Fold / unfold at cursor |

(Cmd instead of Ctrl on macOS; all remappable, decision 081.)

Run-all: setting `editor.stopOnError` (default true). Before queuing, the run asks for placeholder
values, then passes the safety guard (classification, prod confirmation) — Driver API §6.4, §9,
decisions 193–194. Each statement with rows gets a result tab; Messages lists them all
(decision 191).

### 3.1 Large scripts

- Target: smooth editing (< 16 ms per keystroke) up to **2 MB** (decision 129, replaces 095).
  Measured in M1.2: typing cost grows with document size inside `QQuickTextEdit` itself —
  10 ms at 1 MB, 16 ms at 2 MB, ~40 ms at 5 MB, independent of highlighting and renderer.
- **2–5 MB** opens in the editor with a banner: *"Large script — editing may be slow. Run it
  without opening?"* offering Run SQL file…
- **Over 5 MB** is not opened in the editor: **Tools → Run SQL file…** streams the file through an
  incremental splitter on a dedicated connection, with progress, stop-on-error / continue, and
  errors listed with line numbers.
- Memory is ~60 MB per MB of text in the editor; another reason to stream large dumps.

---

## 4. Completion

Status: **built** in three slices (§4.8; decisions 236, 237, 238; plan: decision 235, after
decisions 017, 093, 094).

### 4.1 Triggers (decision 093)
- Automatically after `.` and after 2 identifier characters in a context that expects an object
  or column (FROM, JOIN, INTO, UPDATE, SELECT list, WHERE, ON, ORDER/GROUP BY, SET).
  `editor.autoComplete` (default `true`) turns the automatic popup off. An automatic popup closes
  when only keywords would be left (after `o.total `); keyword lists open with Ctrl+Space.
- `editor.complete` (Ctrl+Space, a command like any other, so `keybindings.json` can rebind it)
  anywhere, keyword contexts included.
- Never inside strings, comments or quoted identifiers that are already closed.
- Enter / Tab accept, Esc closes, ↑ ↓ PgUp PgDn move. Typing keeps filtering; moving the cursor
  out of the word, or the editor losing focus, closes the popup.

### 4.2 Engine (OwlCore `owl::complete()`, `completion.h`; pure C++, unit-tested)

```
input:  the cursor's statement (EditorController's statement index) + the cursor offset in it,
        the dialect (lexer options, keywords, functions), a CompletionSource
  1. tokenize the statement (dialect tokenizer); the word under the cursor is the replaced range
  2. context: walk back from the cursor at the same parenthesis depth to the clause it is in
  3. scope: table references of that query level, from the whole statement (the SELECT list comes
     before FROM): FROM / JOIN / UPDATE / INSERT INTO / DELETE FROM items with their aliases,
     CTE names, subquery aliases (best effort)
  4. items for the context, from the source; rank them
output: { replaceStart, replaceEnd, items: [{ label, insertText, kind, detail, score }],
          missing: [what the source didn't have cached] }
```

The engine only reads what the source has cached and lists the rest in `missing`; the app loads
it and runs the engine again, so the popup fills in as columns arrive (no blocking, no threads in
the engine). It tokenizes only the cursor's statement.

As built: the statement is scanned once, keeping one frame per parenthesis (its clause, table
references and CTE names). A clause written after the cursor still counts (the SELECT list sees
the FROM after it), but only from frames visible at the cursor: a sibling subquery's tables
don't. A frame without a clause of its own (a function call's parentheses) takes its parent's.
Columns of outer queries are offered in a subquery, ranked lower (correlated subqueries).
`INSERT INTO t (|` offers `t`'s columns, `UPDATE t SET |` too.

CTEs and subqueries in FROM bring their own columns (slice c): a CTE's explicit column list
(`WITH t(a, b) AS …`), else the names its first SELECT list gives — an alias, a column's name;
`*` and `t.*` expand to the columns of the tables it selects from (CTEs selecting from CTEs too).
An expression without an alias has no usable name and is left out. These columns have no type
unless they come from `*`.

| Context | Where | Offered |
|---|---|---|
| ObjectName | after FROM, JOIN, UPDATE, INTO, DELETE FROM, TABLE | schemas, tables, views, matviews |
| QualifiedMember | after `x.` | columns of alias / table `x`, or objects of schema `x` |
| ColumnName | SELECT list, WHERE, ON, GROUP / ORDER BY, HAVING, SET, RETURNING | in-scope columns (with the alias when several tables are in scope), functions, keywords |
| JoinCondition | right after `JOIN t [a] ON` | conditions from foreign keys first, then as ColumnName (slice b) |
| Keyword | statement start, after a complete clause | the clauses that can follow (`FROM`, `WHERE`, `LEFT JOIN`, `GROUP BY`…) |

**Keywords by clause**: a generic table in OwlCore of what may follow each clause (statement
start → SELECT, INSERT INTO, UPDATE, DELETE FROM, WITH, CREATE, ALTER, DROP…; after FROM items →
WHERE, JOIN forms, GROUP BY, ORDER BY…) plus each dialect's own (`RETURNING`, `ILIKE`, `LIMIT`,
`ON CONFLICT`, `ON DUPLICATE KEY UPDATE`…). Not a grammar: a wrong guess offers a keyword too
many, never blocks typing.

### 4.3 Ranking
- Prefix match (case ignored) > match at a word start (`_`, case change) > fuzzy match
  (`fuzzyMatch()`, decision 220, moved from the app layer to OwlCore).
- By context: in ColumnName, columns of in-scope tables > functions > keywords; in ObjectName,
  tables of the default schemas > schemas.
- Items accepted recently (per session, in memory) rank higher. As built: the last 50 picks,
  shared by the session's editors, kept by kind and name (case ignored); the latest +250, each
  older one 10 less, at least +50 — never above a better match of what is typed.
- As built: a prefix match adds 1000 to the fuzzy score; by kind, JOIN conditions right after `ON`
  +800, columns of the query level +500 (−50 per level out), CTEs +400, tables and views of the
  default schemas +300, functions +200, other schemas' tables +150, schemas +100, keywords +0.
- Ties sort by name, locale-independent.

### 4.4 What gets inserted
- Identifiers are quoted with `dialect.quoteIdentifier()` only when they need it (not a plain
  identifier, a reserved word, upper case on PostgreSQL); a quote the user already typed is kept.
- Keywords in the case of `editor.keywordCase`: `asTyped` (default: `sel` → `select`, `SEL` /
  `Sel` → `SELECT`, upper case when nothing is typed), `upper`, `lower`. The formatter (§5) uses
  the same setting.
- A column found in more than one in-scope table is inserted with its alias (`o.id`); its detail
  then names the alias (`INTEGER · o`).
- Functions insert `name()` with the cursor between the parentheses (after them when the function
  takes no arguments; just the name when a `(` follows already; `CURRENT_DATE`-like ones without
  parentheses). Built-in function names follow `editor.keywordCase` like keywords; user functions
  are quoted like other names.
- Functions are offered where an expression goes (SELECT list, WHERE, ON, HAVING, GROUP / ORDER
  BY, RETURNING, the value of `SET a =`), not for the column `SET` assigns, an INSERT column list
  or `USING (…)`; after `schema.`, that schema's own.
- A JOIN condition inserts the whole condition: `o.user_id = u.id`; multi-column foreign keys
  join their pairs with `AND`. As built: right after `JOIN t [a] ON`, from t's foreign keys to the
  tables before it in that FROM, and theirs to t; each table written by its alias, else its name.

### 4.5 Where names come from (app layer)
- `CatalogCompletionSource` in the app layer reads the tab database's `CatalogCache`
  (`Session::catalogFor(database)`) — the session's metadata connection, so completion never
  waits behind the tab's own query. It walks the catalog tree generically (database → schemas or
  groups → tables, views, matviews; decision 163's shapes), never branching on the engine.
- Table and view names: the children lists the tree also uses. Columns and foreign keys:
  `TableDef`, loaded the first time a table appears in scope (`missing` → `loadTable()`).
- Unqualified names resolve in the **default schemas**: PostgreSQL's `search_path`
  (`ICatalog::defaultSchemas()`, new in coreApi 17: `current_schemas(false)` on the metadata
  connection of that database); MySQL and SQLite return none, which means the database node
  itself (the current database; `main`, attached databases by typing `name.`). Other schemas are
  reached by typing `schema.`, and once two characters of a table's name are typed, through
  `ICatalog::search()` (decision 221's palette search: PostgreSQL the database's schemas, MySQL
  every database, SQLite attached databases): those outside the default schemas are offered by
  name, inserted qualified (`sales.orders`), ranked below the default schemas'. `CatalogCache`
  keeps searches by text (`What::Search`, at most 200 results); a longer text is filtered from a
  shorter one's results unless those were cut short at the limit. A load that failed isn't
  asked for again until the cache is cleared.
- Built-in functions (name, arguments, return type, one line of description) ship as
  `functions.json` in each driver, a Qt resource of the driver library, read through
  `IDialect::completionFunctions()` (coreApi 18, `owl::loadCompletionFunctions()`); a curated set
  of the functions people use (about 135 for PostgreSQL, 120 for MySQL, 90 for SQLite), not the
  whole manual. Keywords stay in code (`IDialect::completionKeywords()`). User functions come from
  the catalog's functions group of each default schema (`What::Functions`): PostgreSQL's nodes
  carry their argument list and, as a `returns` badge, the return type; MySQL's carry the name
  only, so they show `name(…)`; SQLite has none.
- DDL clears the catalog cache (decision 162), so new objects show up without extra work.

### 4.6 Popup
`CompletionPopup` in `SqlEditor.qml`, under the word being completed (above it when there is no
room below): rows with a kind icon (table, view, column, function, keyword, schema, join), the
label with the matched characters in bold and the type / return type on the right; under the
list, a detail strip for the selected item (function signature and description, a column's
table, type and comment, an object's schema, the foreign key a join comes from), shown when any
row has details, at a fixed height so the popup doesn't jump as the selection moves. `bgSurface` like other popups; at
most 10 rows visible. The popup never takes the focus: the editor's keys move its selection. Its
model is `SqlCompleter`, a C++ list model owned by `EditorController` (`controller.completer`),
which also decides when it opens and closes; `SqlEditor`'s `sessionId` and `database` say whose
names it offers (a query tab passes its own; without a session, keywords only).

Target: popup in < 50 ms with columns cached (§9).

### 4.7 Not in v1
Snippet items in completion, `*` expansion, completion of a statement's parameters
(`:name`), cross-database names on PostgreSQL.

### 4.8 Slices
- **a.** Engine and popup: contexts, scope with aliases, keywords by clause, schemas, tables,
  views and columns; triggers, keys and `editor.complete`; quoting and `editor.keywordCase`;
  `ICatalog::defaultSchemas()`. (Built.)
- **b.** Built-in and user functions with signatures, the detail strip; JOIN conditions from
  foreign keys; recent picks rank higher. (Built.)
- **c.** Wider scope: CTE and subquery columns (INSERT column lists and `UPDATE … SET` came in
  slice a); tables of other schemas (MySQL: other databases) through `ICatalog::search()`, inserted
  qualified (`sales.orders`) and ranked below the default schemas. (Built.)

### 4.9 Tests
- `tst_completion_engine` (OwlCore): table-driven over a fake source — every context, aliases and
  CTEs, unfinished statements, quoting, keyword case, ranking, FK conditions, `missing`.
- `tst_completion` (app): over a SQLite session — loading on demand, the popup model updating
  when a table's columns arrive, opening while typing, DDL showing new tables, a foreign key's
  JOIN condition, built-in functions, recent picks, a CTE's columns.
- Integration: PostgreSQL `search_path` (`defaultSchemas()`) and function return types
  (`tst_pg_catalog`); another schema's (MySQL: database's) table found and inserted qualified
  over a connected session, PostgreSQL and MySQL (`tst_session_servers`).
- `tst_catalog_cache`: searches cached by text.
- `tst_ui_smoke`: the popup in light and dark (screenshots), accept with Enter / Tab, Esc,
  Ctrl+Space, a function's detail strip; no QML warnings.

---

## 5. Formatter

OwlCore `Formatter`, token-based (no full parser), deterministic, idempotent (decision 091).

Options (`settings.json`): `editor.keywordCase` (asTyped | upper | lower, shared with completion §4.4; asTyped keeps the case as written), `format.indent` (2 | 4),
`format.commaStyle` (trailing | leading), `format.clauseNewline` (true),
`format.maxColumnsPerLine` (1 = one column per line).

Rules: one major clause per line (SELECT, FROM, JOIN, WHERE, GROUP BY, HAVING, ORDER BY, LIMIT…),
indented column lists, `AND`/`OR` on new lines inside WHERE/ON, subqueries indented, comments and
string/dollar-quoted bodies untouched. Golden-file tests per dialect.

---

## 6. Diagnostics

- v1 = **server errors only** (decision 096): `DbError.position` (offset within the executed
  statement) is mapped back to the document → red underline + gutter icon + tooltip with message,
  detail and hint. Cleared when that statement is edited (decision 192).
- Errors without a position mark the whole statement's gutter.
- No live linting in v1.

---

## 7. Editing features (v1)

- Code folding (statements, `BEGIN…END`, `$$` bodies, multi-line comments) — decision 097.
- Find / replace bar: regex, case-sensitive, whole word, replace all in selection.
- Bracket matching highlight; auto-close of `( [ { ' " \``; typing the closer skips over it;
  auto-close is one undo step.
- Line comment toggle, indent/outdent selection, duplicate line, move line up/down.
- Not in v1: multi-cursor / column selection, minimap, Vim mode.

---

## 8. Modes (decision 098)

| Mode | Used for |
|---|---|
| `Sql` | Query tabs, file-backed buffers |
| `ReadOnlySql` | DDL tabs, view definitions, Log/History statement details (copy, find, fold; no edits) |
| `Json` | JSON cell editor "Code" mode: JSON highlighting, Format / Minify, live validation |
| Routine body | `Sql` mode embedded in the routine editor; the editor shows only the body while the header (name, arguments, return type, language, volatility…) is a form; DDL is assembled by the dialect |

---

## 9. Performance targets

| Scenario | Target |
|---|---|
| Typing in a 2 MB script | < 16 ms key → frame (measured: 16 ms; 1 MB: 10 ms) |
| Statement index refresh, 2 MB | < 100 ms, off main thread |
| Completion popup | < 50 ms with columns cached |
| Open + highlight 1 MB file | < 700 ms (measured: ~0.6 s) |
| Full re-highlight (theme / dialect change), 1 MB | < 600 ms (measured: 0.52 s) |

---

## 10. M1.2 feasibility spike — results (2026-11-26)

Harness and raw numbers: branch `spike/m1.2-editor`, `spikes/editor/RESULTS.md`
(Linux, Qt 6.12.0, RelWithDebInfo; GPU and software renderer gave the same typing numbers).

| Risk | Result |
|---|---|
| 1. KSyntaxHighlighting on `QQuickTextDocument` | ✅ works; **`QSyntaxHighlighter` is unusable for full re-highlights** (1 MB: ~80 s, worse than quadratic). Own batch highlighter: 0.52 s per MB, linear → decision 130 |
| 2. Folding via hidden `QTextBlock`s | ✅ `QQuickTextEdit` collapses hidden blocks (`setVisible(false)` + one `markContentsDirty`) → decision 131 |
| 3. Overlay geometry | ✅ `positionToRectangle` 4–9 µs per call at 5 MB |
| 4. Typing latency / memory | ⚠️ 10 ms at 1 MB, 16 ms at 2 MB, ~40 ms at 5 MB (cost inside `QQuickTextEdit`); ~60 MB RAM per MB of text → decision 129 |
| 5. IME and undo grouping | ✅ auto-closed `()` as one `QTextCursor` edit block undoes in one step via `TextArea.undo()`; preedit / commit / undo work (synthetic events — confirm with a real input method when building the editor) |

**Decision (129): v1 editor stays on `TextArea`**, with the 2 MB smooth-editing target above. The
editor surface stays behind `EditorController` (§1), so a custom scene-graph editor can replace it
after 1.0 if large-script editing becomes a real need.
