# Database objects (decision 253)

Status: built (§10): slices a to e — views, routines, triggers and events, sequences, types,
extensions, users and roles with their privileges.

Open, create, change and drop the objects of a database beyond tables: views and materialized views,
functions and procedures, triggers and MySQL events, sequences, types and extensions, and the
server's users and roles with their privileges (decision 021). Each opens in an **object editor**: a
form for its parts, an editor for its body where it has one, and a **DDL** tab with the whole
statement in the SQL editor, editable. Changes are staged and previewed as SQL before they run, as
in the structure editor (decision 212). Like DataGrip's Modify object dialogs and source editing,
DBeaver's object editors and pgAdmin's Properties dialogs; debugging routines, editing several
objects at once and comparing schemas are left out (§9).

## 1. Opening objects

- **From the tree.** Every node of a kind in §3 opens its editor on double-click or Enter, and from
  **Open** in its context menu. Tables, views and materialized views keep opening their data (the
  object tab); their context menu's **Edit Structure…** (tables) becomes **Edit View…** / **Edit
  Materialized View…** for views, and F4, the data tab's Structure button and Shift+Enter in the
  palette do the same (decision 255). Functions and procedures have no data: double-click and Enter
  open their editor, as **Edit Function…** / **Edit Procedure…** and F4 do (decision 258); so do
  triggers and events, with **Edit Trigger…** / **Edit Event…** (decision 260), sequences, with
  **Edit Sequence…** (decision 261), types, with **Edit Type…** (decision 262), and extensions,
  with **Edit Extension…** (decision 263). An editor already open for the object is brought to the
  front.
- **New.** The context menu of a group (Views, Functions, Procedures, Triggers, Sequences, Types,
  Extensions, Events, Roles / Users), and of an object in one, has **New View…**, **New Function…**
  and so on: an editor on an object that doesn't exist yet, in that schema or database (a trigger:
  on the table it was opened from, or picked in the form). **New Trigger…** is on a table, a table's
  Triggers group (and MySQL's and SQLite's database-level one) and a trigger; **New Event…** on
  MySQL's Events group and an event; **New Sequence…** on a Sequences group (PostgreSQL's schemas,
  MariaDB's databases) and a sequence; **New Type…** on PostgreSQL's Types group and a type (the
  form picks the kind); **New Extension…** on the database's Extensions group and an extension.
  `table.new`'s pattern (decision 216): the tab's path ends in the new object's kind with an empty
  name.
- **Drop… and Rename…** in the context menu of every object of these kinds (and in the editor's
  toolbar's ⋯): one dialog (`ObjectActionDialog`) with the statement (`DROP FUNCTION f(integer)`,
  with **Cascade** where the engine has it), run from the dialog, which stays open with the error
  when it fails; on a production session a drop needs an "I understand" tick (decision 194). Rename
  asks for the new name and shows what it runs: the kind's `*Changes()` with the name changed
  (`ALTER [MATERIALIZED] VIEW … RENAME TO`, MySQL `RENAME TABLE`, SQLite's drop and create); offered
  for views, materialized views, functions and procedures (`ALTER FUNCTION f(integer) RENAME TO`;
  MySQL drops and creates), triggers (`ALTER TRIGGER … RENAME TO` on PostgreSQL, drop and create
  elsewhere), events (`ALTER EVENT … RENAME TO`), sequences (`ALTER SEQUENCE … RENAME TO`, MariaDB
  `RENAME TABLE`) and types (`ALTER TYPE … RENAME TO`; dropped with `DROP TYPE`, domains too).
  Extensions are only dropped (`DROP EXTENSION`, which takes their objects): PostgreSQL can't
  rename one. After
  a drop the object's tabs close; after a rename they follow the new name. Materialized views also
  have **Refresh…** (§3.1) and **New Materialized View…** on their group; sequences **Set Value…**
  (§3.4), which the dialog asks the next value for.
- **Users and roles** appear in the tree: a **Roles** group after the databases at the top of a
  PostgreSQL session (decision 265), **Users** (and **Roles** on MySQL 8 / MariaDB) after the
  databases of a MySQL one (decision 266); SQLite has none. They are read on demand like the other
  groups, on the session's own connection; without the privilege to read them (MySQL: SELECT on
  the `mysql` schema) the group shows the error as its one row. PostgreSQL's predefined roles
  (`pg_monitor`…) aren't listed (they can't be changed), but memberships can name them; login
  roles and group roles have their own icons. A MySQL account is listed as `name@host` (MariaDB's
  roles by name), with a "locked" badge; MySQL 8 has no role flag, so an account is a role when it
  is locked with an expired, empty password (as `CREATE ROLE` makes it) or granted to another; the
  server's own accounts (`mysql.sys`, `mariadb.sys`…) are system ones. A role or user opens its
  editor on double-click, Enter and **Edit Role…** / **Edit User…**; the groups and their entries
  have **New Role…** / **New User…**; a role or user has **Rename…** (`ALTER ROLE … RENAME TO`,
  `RENAME USER`, which can change the host too; MySQL and MariaDB don't rename roles) and
  **Drop…** (§3.6).
- The command palette finds these objects by name like tables (`ICatalog::search()` extended to
  them) and opens their editors.

## 2. The object editor

A workspace tab kind, `"object-editor"` (`ObjectEditorTab.qml`), titled `<name> · <Kind>`
(`active_users · View`, `New Function`), with the kind's icon. One tab per object; restored with the
workspace like structure tabs (reloaded, staged edits dropped).

```
┌ recent_orders · View ─────────────────────────────────────────────────────────┐
│ [Definition] [Columns] [DDL]                          ⟳  ▤ Open data  ⋯ Drop… │
├───────────────────────────────────────────────────────────────────────────────┤
│ Name     [recent_orders        ]   Schema [shop ▾]                             │
│ Options  ☐ Security barrier  ☐ Security invoker   Check option [None ▾]        │
│ Comment  [Orders of the last 30 days                                    ]      │
│ ┌ Query ─────────────────────────────────────────────────────────────────────┐ │
│ │ SELECT o.id, o.customer_id, o.total                                        │ │
│ │   FROM shop.orders o                                                       │ │
│ │  WHERE o.created_at > now() - interval '30 days'                           │ │
│ └────────────────────────────────────────────────────────────────────────────┘ │
├───────────────────────────────────────────────────────────────────────────────┤
│ 2 changes                              [Discard] [Open in Query Tab] [Apply]   │
└───────────────────────────────────────────────────────────────────────────────┘
```

- **Definition**: the kind's form (§3; `ViewForm`, `RoutineForm`, `TriggerForm`, `EventForm`,
  `SequenceForm`, `TypeForm`, `ExtensionForm`, `RoleForm`) — typed fields, checkboxes and choices
  from the engine (`EditChoices`), lists edited like the structure editor's (`StructureList` /
  `StructurePanel`, decision 217) — and, for kinds with a body, the **body editor**: the SQL editor
  (highlighting, completion against the session's catalog, formatting) filling the rest of the tab.
  A body in a language other than SQL or PL/pgSQL (plpython, plv8…) is edited as plain text.
- Kind-specific tabs where they help: **Arguments** (functions and procedures, §3.2), **Values**,
  **Checks** or **Attributes** in its place for an enum, a domain or a composite type (§3.5),
  **Columns** (views, read-only: name, type, nullable, as the structure editor lists them),
  **Members** in its place for an extension (§3.5), **Indexes** (materialized views, §3.1),
  **Privileges** (roles, §3.6), **Dependencies** (what uses the object and what it uses: "Uses" /
  "Used by" rows of tables, views and materialized views; read-only, a double-click opens a view's
  editor or a table's data; decision 256) for views, routines, triggers, sequences, types and
  extensions (not events: they have none; not PostgreSQL's roles: the Privileges tab says what they
  can do), and MySQL users and roles: the views, routines, triggers and events whose DEFINER they
  are, which stop working without them.
  PostgreSQL reads them from `pg_depend` (the views' rewrite rules; a sequence is used by the tables
  whose defaults call it and by its owner table; a type by the tables, views, composite types,
  domains, ranges and functions using it, and uses the database's own types and functions it is
  built on; an extension uses the extensions it requires and is used by those requiring it), MySQL
  8.0.13+ from `information_schema.VIEW_TABLE_USAGE` (older MySQL and MariaDB: the tab says it can't
  list them); SQLite keeps none, so the tab lists the tables and views a view's SQL names and the
  views whose SQL names the object, and says so.
- **DDL**: the SQL editor with **what Apply will run** — the statements of the staged change when
  there is one, else the object's `CREATE` text (`ICatalog::ddl()`). It is **editable**. While it
  shows the generated text, it follows the form. Once typed in, it is **edited by hand**: a banner
  says "Apply runs the DDL as written; the form is not updated" with **Back to the form** (dropping
  the hand edits), the form is read-only, and Apply runs the text as a script (`split()`, one
  statement at a time, in a transaction where the engine has transactional DDL). The form is never
  parsed back from SQL.
- The **staged bar** (as the structure tab's): the number of changes, **Discard**, **Open in Query
  Tab** (the statements in a new query tab, nothing run) and **Apply**. Apply previews the
  statements when the session is production or a step is destructive (a dropped and recreated
  routine, a dropped attribute…), as the structure editor does (decision 213: on production an "I
  understand" tick, elsewhere marked red and Apply asks once); then runs them on the session's
  connection for that database, reloads the editor, refreshes its tree group, and on failure keeps
  the edits and shows the error under the bar with the failing statement.
- The toolbar: reload (asks first when edits are staged), the kind's actions (**Open data** for
  views, **Refresh** for materialized views, **Run…** for functions and procedures, **Set Value…**
  for sequences), and **⋯** with Rename…, Drop…, Copy DDL.
- Objects the session can't change (system schemas, a read-only session) open with the form and
  DDL read-only and a note saying why; so do an extension's members (PostgreSQL: a function, type,
  table… `pg_depend` ties to an extension), naming the extension, as its next update would
  overwrite a change (decision 263).

## 3. Kinds

Fields are listed per kind; each engine shows the fields it has (§4). Every kind with a comment in
its engine has **Comment**.

### 3.1 Views and materialized views

- Name, schema, the **query** (body editor). PostgreSQL: **Security barrier**, **Security invoker**
  (15+), **Check option** (None / Local / Cascaded). MySQL: **Algorithm** (Undefined / Merge /
  Temptable), **Definer**, **SQL security** (Definer / Invoker), **Check option**. SQLite: only the
  query (no `OR REPLACE`: drop and create, in one transaction).
- Materialized views (PostgreSQL, decision 256): name, column names, **With data**, **Tablespace**,
  **Access method**, comment and the query; the **Indexes** tab lists and edits its indexes as the
  structure editor does (name, columns or expressions, unique, method, WHERE). A changed query,
  column list or access method recreates the view (`DROP` + `CREATE` with its indexes and comment,
  a destructive step; views using it block it). In place: `ALTER … SET TABLESPACE`, indexes
  dropped and created by name, `COMMENT ON MATERIALIZED VIEW`, With data turned on or off as
  `REFRESH MATERIALIZED VIEW [… WITH NO DATA]`, a rename `ALTER MATERIALIZED VIEW … RENAME TO`.
  **Refresh…** (toolbar, tree) runs `REFRESH MATERIALIZED VIEW` from the shared dialog;
  **Concurrently** is offered when the view has rows and a unique index on columns only.
- A changed query, column list or option is `CREATE OR REPLACE VIEW` on PostgreSQL and MySQL;
  MySQL restates the algorithm, definer and SQL security as read, so they stay. PostgreSQL refuses a
  query whose existing columns change (a column taken out, renamed or retyped): **Recreate** in the
  form drops the view and creates it again instead, a destructive step (what was granted on it goes;
  views using it block it). A rename is `ALTER VIEW … RENAME TO` (PostgreSQL) or `RENAME TABLE`
  (MySQL). SQLite has neither: every change drops the view and creates it again in one transaction,
  then its INSTEAD OF triggers (dropped with it); a rename loses them, as they name the old view (a
  destructive step). MySQL and SQLite views have no comments. **Security invoker** needs PostgreSQL
  15; older servers refuse it when applied.

### 3.2 Functions and procedures

Built in the core and app (b1, decision 257) and the UI (b2, decision 258).

```
┌ order_total(numeric, integer) · Function ───────────────────────────────────── ⟳  ▷  ⋯ ┐
│ [Definition] [Arguments 2] [Dependencies] [DDL]                                       │
├───────────────────────────────────────────────────────────────────────────────────────┤
│ Name      [order_total     ]   Schema public                                          │
│ Returns   [Type ▾] [numeric ▾]                                                        │
│ Language  [plpgsql ▾]                                                                 │
│ Behavior  Volatility [Immutable ▾]  Parallel [Unsafe ▾]  ☐ Strict ☐ Leakproof ☐ Sec…  │
│ Cost      [100]          Settings [search_path=public; work_mem=64MB              ]   │
│ Comment   [Price times quantity                                                   ]   │
│ Body (what goes between the dollar quotes)                                            │
│ BEGIN                                                                                 │
│   RETURN price * qty;                                                                 │
│ END;                                                                                  │
└───────────────────────────────────────────────────────────────────────────────────────┘
```

- Name, schema; **Arguments** (their own tab, `RoutineArguments`: the list with Add, Remove and
  move up / down, and a panel for the selected one): mode (In / Out / InOut / Variadic on
  PostgreSQL; MySQL functions take In only, procedures In / Out / InOut), name, type (the types
  picker), default (PostgreSQL); **Returns** (functions): a type, `SETOF` a type (**Type** / **Set
  of** / **Table** on PostgreSQL), or a table whose columns are rows of mode **Table** in the
  Arguments tab, after the arguments (how PostgreSQL keeps them); `trigger` / `event_trigger` are
  typed as the type; **Language** (from `pg_language` without C and internal; MySQL: SQL, not
  shown). PostgreSQL: **Volatility** (Volatile / Stable /
  Immutable), **Strict**, **Security definer**, **Leakproof**, **Parallel** (Unsafe / Restricted /
  Safe), **Cost**, **Rows** (set-returning functions), the `SET` configuration list (procedures:
  security definer and `SET` only). MySQL: **Deterministic**, **Data access** (Contains SQL / No
  SQL / Reads SQL data / Modifies SQL data), **SQL security**, **Definer** (restated as read). Only
  the engine's fields show (`routineOptions`, `routineCharacteristics`).
- The **body** in the body editor under the form: PostgreSQL's dollar-quoted content (`$$`, or
  `$body$`… when the body contains `$$`; written on lines of its own, and read back without those
  two line breaks, so it round-trips as typed) or, with **SQL-standard body** ticked for `sql`
  functions, a SQL-standard body (`BEGIN ATOMIC … END`, `RETURN …`; PostgreSQL 14+), written as it
  is; MySQL's routine body. A new function starts as PL/pgSQL returning `void` with `BEGIN … END;`
  (MySQL: returning `INT` with `RETURN 0;`).
- Applying: PostgreSQL renames with `ALTER … RENAME TO` (the OID stays), replaces the body,
  language and options with `CREATE OR REPLACE` and comments with `COMMENT ON`, in one
  transaction. A changed argument list (types, modes, names or defaults: `OR REPLACE` refuses
  those) or return type is `DROP` + `CREATE`, destructive (dependents and grants are lost: the
  preview says so; a view calling it makes PostgreSQL refuse). C and internal functions are only
  renamed and commented; aggregates and window functions open read-only. MySQL and MariaDB alter
  the comment, data access and SQL security in place (`ALTER FUNCTION … COMMENT …`); anything
  else is `DROP` + `CREATE`, not transactional — the old routine is gone if the new one fails,
  said in the preview. (MariaDB's `CREATE OR REPLACE` is not used: one dialect serves both.)
- Overloads (PostgreSQL) are separate objects, named by their OID in the tree; their editors are
  titled with the argument types (`order_total(numeric, integer) · Function`; MySQL by name).
  Drop… names one by its arguments; after a create or a new
  signature the editor finds the new OID by the input argument types before the tab moves.
- **Run…** (the toolbar's ▷): a query tab with `SELECT schema.f(:a, …)` (`SELECT * FROM` for a set or a table)
  / `CALL schema.p(:a, …)` (`NULL` for OUT arguments), one named parameter per argument passed
  (`:argN` when unnamed) — sql-editor.md's parameters dialog asks for them when it runs.
- **Dependencies**: PostgreSQL lists the views calling the function, the tables whose triggers run
  it and the relations a SQL-standard body reads; MySQL 8.0.13+ the views calling a function.

### 3.3 Triggers and events

- Triggers: name, **table** (or view), **Timing** (Before / After / Instead of), **Events** (Insert,
  Update with optional columns, Delete, Truncate), **For each** (Row / Statement), **When**
  condition. PostgreSQL: the **function** to execute (a picker of trigger functions, with **Edit
  function** opening its editor) and its arguments, **Enabled** (Origin / Always / Replica /
  Disabled), transition tables (`REFERENCING`). MySQL: **Order** (Follows / Precedes another
  trigger), **Definer**, the body. SQLite: the body (`BEGIN … END`).
- Where they open: a PostgreSQL trigger only under its table (`… / Tables / t / Triggers /
  trigger`, with its OID); MySQL and SQLite triggers under their table or the database's Triggers
  group. A new trigger under a table starts on that table; from the database's group the table is
  picked (`EditChoices::tables`: tables and views on PostgreSQL and SQLite, base tables on MySQL).
- Applying, **PostgreSQL**: a rename is `ALTER TRIGGER … RENAME TO` (the OID stays), the state
  `ALTER TABLE … ENABLE [ALWAYS | REPLICA] / DISABLE TRIGGER`, the comment `COMMENT ON TRIGGER`;
  any other change drops and creates the trigger in one transaction (not destructive: nothing is
  lost if it fails), its state and comment restated. `CREATE OR REPLACE TRIGGER` isn't used, so
  PostgreSQL 13 works the same. Constraint triggers are only renamed; internal ones (foreign keys')
  aren't opened.
- Applying, **MySQL and MariaDB**: every change drops and creates the trigger, destructive and not
  one transaction (the preview says the old one is gone if the new one fails); MariaDB's `CREATE
  OR REPLACE` isn't used, as for routines. The order is read as **Follows** the trigger before it
  (`ACTION_ORDER`), so a recreated trigger keeps its place. One event per trigger, row level only,
  no WHEN, no comments.
- Applying, **SQLite**: every change drops and creates the trigger in one transaction. Row level
  only, one event, `UPDATE OF` columns and WHEN; no comments. The text is read back from
  `sqlite_schema` by `parseCreateTrigger()`.
- Events (MySQL): name, **Schedule** (At a time / Every n units with Starts and Ends), **On
  completion preserve**, **Status** (Enabled / Disabled / Disabled on replica, written `DISABLE ON
  SLAVE`), **Comment**, **Definer**, the body. A new event starts every 1 day with `BEGIN … END`.
  Every change, the name's too (`RENAME TO`), is one `ALTER EVENT` with only the clauses that
  changed; dropped with `DROP EVENT`. An event lists no dependencies. Times are read with
  `DATE_FORMAT` and quoted when written; MySQL 5.7 and MariaDB keep them as `TIMESTAMP`s (up to
  2038).
- Dependencies: a trigger uses its table (and, on PostgreSQL, its function; on SQLite, what its
  body and WHEN name); nothing uses a trigger.

- The form (`TriggerForm`): Name, **Table** (a choice of `EditChoices::tables`), **Runs**
  (timing; INSTEAD OF where the engine has it, `ObjectEditFeatures::triggerInsteadOf`; the events
  as checkboxes on PostgreSQL, one choice elsewhere; Each row / Each statement on PostgreSQL),
  **Update of** (shown with the update event), **When**; PostgreSQL's **Function** (a choice of
  trigger functions) with **Edit Function** (the function's editor, from the Dependencies rows),
  **Arguments** written as SQL literals (`'audit', 'it''s'`, bare words taken as they are),
  **State**, **Transition tables** (AFTER), **Comment**; MySQL's **Order** with the other trigger,
  **Definer**; the body editor below on MySQL and SQLite. A constraint trigger says only its name
  is changed.
- The event form (`EventForm`): Name, **Schedule** (Every n units, or Once at a time or
  expression; switching clears the other's fields and starts from every 1 day or
  `CURRENT_TIMESTAMP + INTERVAL 1 HOUR`), **Starts** / **Ends**, **Status**, **Keep after its last
  run**, Definer, Comment and the body.

Built in the core and app (c1, decision 259) and the UI (c2, decision 260).

### 3.4 Sequences

- PostgreSQL, and MariaDB (a **Sequences** group in each database; MySQL has none): name, **Data
  type** (PostgreSQL: smallint, integer, bigint), **Start**, **Increment**, **Minimum**, **Maximum**
  (empty: the type's bound), **Cache**, **Cycle**, **Owned by** (PostgreSQL: a table of the schema
  and its column; an identity column's sequence keeps its column), **Comment**, and read-only the
  value reached: PostgreSQL's last value written (`pg_sequences.last_value`: with a cache, the end
  of what was handed out; "Not used yet" before the first `nextval()`), MariaDB's next value not
  cached. Numbers are kept as text, checked as whole numbers (an increment other than 0, a cache of
  1 or more, the start between the bounds).
- Applying: one `ALTER SEQUENCE` with only the options that changed (PostgreSQL: `AS` first, so a
  bound left at the old type's moves to the new one's; `OWNED BY … | NONE`), then the rename (`ALTER
  SEQUENCE … RENAME TO`; MariaDB `RENAME TABLE`) and the comment (`COMMENT ON SEQUENCE`; MariaDB
  `ALTER TABLE … COMMENT`) — one transaction on PostgreSQL, each statement committing on MariaDB
  (which writes `NOCYCLE`). A new one is `CREATE SEQUENCE` with what isn't the default. MariaDB's
  data type (`AS`, 11.5+) isn't edited.
- **Set Value…** (toolbar and tree): `ALTER SEQUENCE … RESTART WITH n` (empty: its start), in the
  action dialog; destructive, as values already handed out may come again, so production asks for
  the tick (decision 261).

### 3.5 Types and extensions (PostgreSQL)

- Types of the **Types** group: name, **Kind** (picked while creating: Enum, Domain, Composite,
  Range; fixed after), **Comment**, and the kind's fields; an enum's values, a domain's checks and
  a composite type's attributes are a list in the Arguments tab's place (`TypeMembers`: rows and a
  side panel, as the routine arguments'). Each entry keeps the name it was read with, so a renamed
  one is told from a new one. All of a type's statements run in one transaction, then `RENAME TO`
  and `COMMENT ON TYPE` (`DOMAIN`) (decision 262).
- **Enum**: the values list in order; new values added anywhere (`ADD VALUE … BEFORE / AFTER`,
  placed by their neighbors), renamed (`RENAME VALUE`); removing or reordering one isn't possible
  in PostgreSQL: Remove is off for a value read from the server, and the preview says why.
- **Domain**: **Base type** and **Collation** (set when creating; PostgreSQL can't change them),
  **Default**, **Not null**, the **Checks** list (name, empty for the server's; the expression on
  `VALUE`): `ALTER DOMAIN … SET / DROP DEFAULT`, `SET / DROP NOT NULL`, `RENAME CONSTRAINT`; a
  check with another expression is dropped and added again (`DROP` / `ADD CONSTRAINT`), so the
  values in use are checked again.
- **Composite**: the attributes list (name, type, collation): `ALTER TYPE … DROP ATTRIBUTE`
  (destructive: the values of the columns of this type lose it), `RENAME ATTRIBUTE`, `ALTER
  ATTRIBUTE … SET DATA TYPE` and `ADD ATTRIBUTE`; new attributes go after the existing ones, which
  keep their order. PostgreSQL refuses a new type for an attribute while a column uses the type,
  and Apply shows its error.
- **Range**: **Subtype**, **Operator class**, **Collation**, **Canonical** and **Difference**
  functions (each empty for the default); a change to any of them drops the type and creates it
  again (destructive: what was granted on it goes; a column of the type makes the drop fail).
- **Extensions** of the database's **Extensions** group (decision 263): **Extension** (picked while
  creating from `pg_available_extensions`, the installed ones left out, its description beside it;
  fixed after), **Schema** (empty while creating: the first of the search path; a schema the
  extension's control file names is filled in and fixed; once created, changed only for a
  relocatable extension: `ALTER EXTENSION … SET SCHEMA`), **Version** (while creating its default
  or another it has; once created, the versions `pg_extension_update_paths()` reaches from the
  installed one: `ALTER EXTENSION … UPDATE TO`), **Cascade** (while creating: the extensions it
  requires are created too) and **Comment**. `CREATE EXTENSION … [SCHEMA] [VERSION] [CASCADE]`;
  an update, a move and the comment run in that order in one transaction. The **Members** tab
  lists what the extension created (kind and identity as `pg_identify_object()` gives them); the
  tables, views, sequences, functions, procedures and the Types group's types among them open on
  a double-click, read-only.

### 3.6 Users, roles and privileges

- **PostgreSQL roles** (decision 265): name, **Can log in** (ticked for a new role), **Password**
  (a new one, never shown: the field is empty for "unchanged" and empties again once applied or
  discarded), **Valid until** (empty: always; as the server prints it), **Connection limit**
  (empty: none), the attributes (**Superuser**, **Create databases**, **Create roles**, **Inherit
  privileges**, **Replication**, **Bypass RLS**), **Comment**, and the **Member of** and
  **Members** lists below them, each role with **Admin option** and Remove, and a field adding one
  (from every role, the predefined ones too). Apply runs `ALTER ROLE … RENAME TO`, one `ALTER
  ROLE … WITH` the attributes that changed (`CREATE ROLE` with those that aren't the default),
  `COMMENT ON ROLE`, then the memberships revoked (`REVOKE`, `REVOKE ADMIN OPTION FOR`) and
  granted (`GRANT … [WITH ADMIN OPTION]`), in one transaction. The password goes as its
  SCRAM-SHA-256 verifier, computed on the client as psql's `\password` does (the server stores
  it as is, and it logs in under `md5` authentication too).
- **MySQL and MariaDB users** (decision 266): name and **host** (`%` for a new one: any),
  **Password** (sent as typed, as the server takes it; the note warns when the connection is
  neither encrypted, nor through an SSH tunnel, nor to this computer), **Authentication** (the
  server's default, or one of its active plugins), **Locked**, **Password expired** (to be changed
  at the next login; ended only by a new password), **Password lifetime** (the server's default,
  never, or after n days; MariaDB 10.4.3+), the hourly **Limits** on queries, updates and
  connections and the **Simultaneous connections** (empty: none / the server's), **Comment**
  (MySQL 8.0.21+), and the **Roles** granted (MySQL 8, MariaDB), each with **Default** (active
  when it logs in; one on MariaDB) and **Admin option**. A role there has a name (and a host on
  MySQL), its roles and **Members** (users and roles). Apply runs `RENAME USER`, then `CREATE
  USER` / `CREATE ROLE` or one `ALTER USER` with what changed (`IDENTIFIED [WITH plugin] BY` or
  MariaDB's `IDENTIFIED VIA plugin USING PASSWORD()`, `WITH` limits, `ACCOUNT LOCK` / `UNLOCK`,
  `PASSWORD EXPIRE` with the lifetime, `COMMENT`), `PASSWORD EXPIRE`, the roles revoked and
  granted, and `SET DEFAULT ROLE … TO` (MariaDB: `… FOR`); each statement commits on its own.
  MySQL can't take the admin option away: the role is revoked and granted again, and the default
  roles set again. A plugin changed without a password is refused (it would leave the password
  empty), but for socket plugins. MySQL 5.7 has users only.
- The **Privileges** tab (PostgreSQL, decision 268; MySQL and MariaDB below): one grid
  per kind of object — **Databases**, **Schemas**, **Tables and views** (materialized views and
  foreign tables too), **Sequences**, **Functions and procedures** — with a row per object the
  role holds a privilege on and a column per privilege that kind takes (a database: CREATE,
  CONNECT, TEMPORARY; a schema: USAGE, CREATE; a table or view: SELECT, INSERT, UPDATE, DELETE,
  TRUNCATE, REFERENCES, TRIGGER, and MAINTAIN from PostgreSQL 17; a sequence: USAGE, SELECT,
  UPDATE; a routine: EXECUTE). Each cell is a check box and, once checked, a **G** mark for the
  grant option; **×** revokes the row. Databases are every database of the server; the other
  rows are the schemas and objects of the database the session connects to (not the system
  schemas, not partitions). **Add an object…** picks one from that list (filtered as typed: "table
  public.items"); its row stays until removed, granted or not. Privileges held as the object's
  owner aren't listed, and one granted by several roles is one cell (revoking removes only what
  the session's role granted; a superuser revokes as the owner). Column privileges are listed
  below, read-only. **Default privileges** (`ALTER DEFAULT PRIVILEGES`) follow: a row per kind of
  object (tables, sequences, functions, types, schemas), creating role and schema (or every
  schema; schemas: every schema only), with the privileges of that kind, added from the row of
  pickers below; not the role's own (it owns what it creates). Every change is staged with the
  rest of the role: revokes, then grants, after its memberships, in the same transaction.
- MySQL and MariaDB's **Privileges** tab (decision 269), for users and roles: **Server** (`*.*`),
  **Databases** (`db.*`), **Tables and views**, **Functions and procedures**. The privileges are
  the server's (`SHOW PRIVILEGES`: MySQL 8's dynamic ones, MariaDB's own), each level's among them
  — the server and a database take more than fit in columns, so their rows list them as labeled
  check boxes. The grant option is **GRANT OPTION**, a privilege of its own per object (no "G");
  a database's `ALL PRIVILEGES` reads as each of them. Objects to add: the server, every database
  but information_schema and performance_schema, and the tables, views and routines outside the
  system databases. Read from `SHOW GRANTS`; column privileges listed read-only; no default
  privileges. Applying: `REVOKE … ON … FROM`, then `GRANT … ON … TO`, after the account's other
  statements, each committing on its own.
- Applying: `CREATE ROLE` / `ALTER ROLE` / `CREATE USER` / `ALTER USER`, `GRANT` / `REVOKE`. A
  password is never shown: the statements, the DDL tab, the preview, the Log and history have
  `PASSWORD '•••'` (a step's `display` text), the real text goes only to the server, and it isn't
  stored. **Open in Query Tab** is off while a password is staged, and Apply refuses a DDL typed
  into by hand that still holds the mask.
- Drop (MySQL, MariaDB): `DROP USER` / `DROP ROLE`; the dialog names the views, routines,
  triggers and events that run as the account (its DEFINER), which fail once it is gone.
- Drop (PostgreSQL): the server refuses while the role owns objects or holds privileges; the
  dialog offers
  **Give what it owns to** a role (`REASSIGN OWNED BY … TO …`) and **Drop what it still owns and
  revoke its privileges** (`DROP OWNED BY …`), destructive steps before `DROP ROLE`, in one
  transaction. Both act on the database the session connects to and on shared objects; the dialog
  says other databases need the same.

## 4. Engines

| | PostgreSQL 13+ | MySQL 5.7+ / MariaDB 10.6+ | SQLite |
|---|---|---|---|
| Views | ✓ (`OR REPLACE`; security invoker 15+) | ✓ (`OR REPLACE` / `ALTER VIEW`) | ✓ (drop + create) |
| Materialized views | ✓ | — | — |
| Functions, procedures | ✓ | ✓ (drop + create) | — |
| Triggers | ✓ (in place, or drop + create in a transaction) | ✓ (drop + create) | ✓ (drop + create) |
| Events | — | ✓ | — |
| Sequences | ✓ | MariaDB 10.3+ | — |
| Types, extensions | ✓ | — | — |
| Users / roles, privileges | ✓ roles | ✓ users; roles on MySQL 8 / MariaDB | — |
| DDL in a transaction | ✓ | — (each statement commits) | ✓ |

Non-transactional plans (MySQL) run step by step; the preview says that a failure part-way leaves
the earlier steps done, and the error names the step that failed.

## 5. How changes run

- Each editor keeps the object as read (**before**) and as edited (**after**); the dialect turns the
  pair into a `DdlPlan` (decision 213: steps with `sql`, `destructive` and `note`, and whether it is
  transactional) with one method per kind, the way `tableChanges()` serves tables —
  `IDialect::viewChanges(ViewChange{before, after, recreate})` for views. A `before` without a name
  creates; the plan's checks (a name and a query, a known check option, the same schema, column
  names once…) come back as the preview's error.
- Reading is a task on the database's connection (`ICatalog::view()` and `ddl()`), not cached: an
  editor reads its object when it opens, on Reload, after Apply, and when the catalog cache drops
  the object's path (F5, DDL run elsewhere on the session) while no edit is staged. Apply runs the
  plan on that connection the way the structure editor does (`runDdlPlan()`, shared with it): its
  settings, one transaction when it is transactional, stopping at the first failure, which is
  reported with its statement; refused while a transaction is open on that connection (the data
  tab's). Then the object's tree group is invalidated, so the tree lists it under its new name and
  the editor reads it again.
- A plan that drops and recreates an object others depend on (a view used by views, a function used
  by a trigger) is refused by the server unless **Cascade** is ticked in the preview; the preview
  lists the dependents (§2 Dependencies) so it's clear what Cascade drops.
- Hand-edited DDL (§2) skips the plan: the script is split into statements (`IDialect::split()`)
  that run as written, in one transaction on engines with transactional DDL. The tab keeps its path:
  names in a typed script aren't read back.

## 6. API

- **Core** (`coreApiVersion` bumps per slice; 20 for a1, 21 for a3, 22 for b1, 23 for c1, 24 for
  c2, 25 for d1, 26 for d2, 27 for d3, 28 for e1a, 29 for e1b):
  - `ICatalog::view(path)` → `ViewDef{schema, name, kind, query, columnNames, comment, checkOption,
    securityBarrier, securityInvoker, algorithm, definer, sqlSecurity, columns, triggers, withData,
    tablespace, accessMethod, indexes}` (unsupported by default). `ICatalog::dependencies(path)` →
    `DependencyDef{usedBy, object}` (a `FoundObject`: path as the tree has it, icon; unsupported by
    default). `ICatalog::routine(path)` → `RoutineDef{schema, name, kind, arguments (mode, name,
    type, defaultValue), returnType, returnsTable, language, body, standardBody, comment,
    volatility, strict, securityDefiner, leakproof, parallel, cost, rows, config, deterministic,
    dataAccess, definer, sqlSecurity, oid}`; `EditChoices::languages`. `ICatalog::trigger(path)` →
    `TriggerDef` (the table structure's, extended: `schema, table, updateColumns, forEachRow,
    when, body, function, functionArguments, enabled` (ORIGIN / ALWAYS / REPLICA / DISABLED),
    `oldTable, newTable, constraint, comment, order` (FOLLOWS / PRECEDES), `orderTrigger,
    definer, oid`); `ICatalog::event(path)` → `EventDef{schema, name, at, interval, unit, starts,
    ends, preserve, status, comment, definer, body}`; `EditChoices::tables` and
    `triggerFunctions`. `ICatalog::sequence(path)` → `SequenceDef{schema, name, dataType, start,
    increment, minimum, maximum, cache, cycle, ownedByTable, ownedByColumn, comment}` and,
    read-only, `lastValue`, `identity`, `nextNotCached`; `children()` lists MariaDB's Sequences.
    `ICatalog::type(path)` → `TypeDef{schema, name, variety, comment, values, baseType,
    defaultValue, notNull, collation, checks, attributes, subtype, subtypeOpClass, canonical,
    subtypeDiff, oid}` with `TypeMember{name, type, collation, expression, origin}` entries.
    `ICatalog::extension(path)` → `ExtensionDef{name, schema, version, comment, cascade,
    relocatable, updates, members, oid}` with `ExtensionMember{kind, name, object}` entries;
    `ICatalog::extensionOf(path)` → the extension an object belongs to ("" by default);
    `EditChoices::extensions` (`AvailableExtension{name, defaultVersion, installedVersion,
    comment, versions, schema}`) and `schemas`, for a path in the Extensions group.
    `ICatalog::role(path)` → `RoleDef{name, canLogin, password (write-only), validUntil,
    connectionLimit, superuser, createDb, createRole, inherit, replication, bypassRls, comment,
    memberOf, members, oid}` with `RoleMembership{role, admin}` entries; `children()` lists the
    Roles group at the root and its roles; `EditChoices::roles`, for a path in the Roles group.
    `DdlStep::display` (and `shown()`) is a step's text with a password masked
    (`maskedPassword`), `Statement::display` what the Log gets instead of `sql`. Later slices:
    PostgreSQL's privileges (decision 268): `RoleDef::privileges`
    (`PrivilegeGrant{object, privilege, grantOption}` with `PrivilegeObject{kind, schema, name,
    arguments}`), `defaultPrivileges` (`DefaultPrivilege{owner, schema, objects, privilege,
    grantOption}`) and read-only `columnPrivileges`; `EditChoices::privileges` (kind → its
    privileges), `privilegeObjects` and `defaultPrivileges` (objects → privileges), and `schemas`,
    for a path in the Roles group; MySQL and MariaDB's (decision 269) for the Users or Roles
    group, with `kind::Global` (`*.*`) and `AccountFeatures::grantOptionPrivilege`. MySQL and
    MariaDB
    (decision 266): `kind::User` in the Users group (and `kind::Role`), named `name@host`
    (`accountName()`, `splitAccountName()`); `RoleDef` adds `host`, `authPlugin`, `locked`,
    `passwordLifetime`, `passwordExpired`, `maxQueries`, `maxUpdates`, `maxConnections`,
    `maxUserConnections` and `defaultRoles`; `EditChoices::users`, `authPlugins` and `accounts`
    (`AccountFeatures{hosts, roles, roleHosts, defaultRoles, singleDefaultRole, comments,
    pluginVia, revokeAdmin, passwordLifetime}`); `dependencies()` of an account lists what it is
    the DEFINER of; `ServerInfo::encrypted` says whether the connection uses TLS.
  - `IDialect::viewChanges(ViewChange)`, `routineChanges(RoutineChange)`,
    `triggerChanges(TriggerChange)`, `eventChanges(EventChange)`, `sequenceChanges(SequenceChange)`,
    `typeChanges(TypeChange)`, `extensionChanges(ExtensionChange)` and `roleChanges(RoleChange)` →
    `Result<DdlPlan>` (and per kind later); `checkViewChange()`, `checkRoutineChange()`,
    `checkTriggerChange(change, features)`, `checkEventChange()`, `checkSequenceChange()`,
    `checkTypeChange()`, `checkExtensionChange()` and `checkRoleChange()` (with a `RoleChange`'s
    `user` and `features` for MySQL's accounts) hold the checks every engine shares,
    `sequenceOptions()` the options PostgreSQL and MariaDB write alike, `restartSequence(path,
    value)` is Set Value…'s statement, `routineArguments()` writes an argument list.
    `dropRoutine(def, cascade)` drops a function or procedure (PostgreSQL by its arguments);
    `routineCall(def)` is Run…'s text; `dropRole(role, user, features, reassignTo, dropOwned)` drops
    a role or user, after `REASSIGN OWNED` and `DROP OWNED` when asked (PostgreSQL).
    `IDialect::objectEditFeatures()` → `ObjectEditFeatures` says which kinds and fields the engine
    edits (views, comments, check option, security barrier / invoker, algorithm, definer, whether
    views are replaced in place, `DROP … CASCADE`, materialized views; routines, PostgreSQL's
    options or MySQL's characteristics, replace in place, rename, overloads; triggers, a function or
    a body, several events, TRUNCATE, statement level, WHEN, `UPDATE OF`, enabling, transition
    tables, comments, order, definer, rename, INSTEAD OF; events; sequences, their data type and
    owner; types; extensions; roles; users). `IDialect::dropObject(path, cascade)` → a plan of one
    destructive `DROP` (views, materialized views, tables, sequences, types, extensions, triggers —
    `ON` the table on PostgreSQL — and events; more kinds with their slices);
    `refreshMaterializedView(path, concurrently)` → one `REFRESH MATERIALIZED VIEW`. A rename is an
    edit of the name through the kind's `*Changes()`.
- **App**: `ObjectAction` (Drop… / Rename… / Refresh… / Set Value…: `prepare(sessionId, path, "drop"
  | "rename" | "refresh" | "restart")` — it reads a function or procedure first, for its arguments,
  and a trigger, event, sequence or type to rename it, and a role to rename or drop it; an extension
  is only dropped — `newName`, `value` (restart), `canCascade` / `cascade`, `canConcurrently` /
  `concurrently`, a role's `roles`, `canReassign`, `reassignTo` and `dropOwned`, an account's
  `definedObjects` (MySQL), `lockReason`,
  `statements`, `destructive`, `previewError`, `run()` with `running`, `error`, `failedStatement`
  and `done(path)`). `ObjectEditor` (QML element, one per tab): `sessionId`, `path`, `kind`,
  `creating`, `original` / `values` as maps (a view's, a routine's, a trigger's, an event's, a
  sequence's, a type's, an extension's or a role's fields; a routine's `arguments`, `returnsTable`
  and `config`, a trigger's `events`, `updateColumns` and `functionArguments`, a type's `values`,
  `checks` and `attributes`, a role's `memberOf` and `members` set whole; a role's `password` only
  says "•••" once one is typed), `changed`, `recreate`, `columns`, `indexes` with
  `addIndex()`, `setIndexValue()`, `removeIndex()`, `revertIndex()` and `indexMethods`, `types`
  (routines and types) and `languages` (routines), `tables` (triggers, a sequence's owner) and
  `triggerFunctions` (triggers), `extensions` and `schemas` (extensions), `roles`, `users`,
  `authPlugins` and `accounts` (roles and users; `accounts.plainPassword`: the password would go
  unencrypted),
  `secret` (a password is staged: only Apply sends it), `callText` (Run…),
  `dependencies` / `dependenciesError`, `features`, `lockReason`, `set(field, value)`, `statements`,
  `previewError`, `destructive`, `transactional`, `ddl`, `setDdl()` / `handEdited` / `backToForm()`,
  `discard()`, `reload()`, `apply()` with `applying`, `applyError`, `failedStatement` and
  `applied(path)`; loading and errors as `TableStructure`'s. A new routine starts from a body
  (`BEGIN … END`); after it is created, or given a new signature, on PostgreSQL the editor reads its
  new OID by the input argument types before `applied(path)`; a PostgreSQL trigger's by its name on
  its table. `runDdlPlan()` and `scriptPlan()` (`ddlrun.h`) run plans for both and the structure
  editor.
- **UI**: `ObjectEditorTab.qml` with one form component per kind (`ViewForm.qml`, `RoutineForm.qml`,
  `TriggerForm.qml`, `EventForm.qml`, `SequenceForm.qml`, `TypeForm.qml` with `TypeMembers.qml`,
  `ExtensionForm.qml`, `RoleForm.qml`), `PrivilegeGrid.qml` (a role's Privileges tab),
  `ObjectActionDialog.qml`.
  `Main.qml` opens editors (`openObjectEditor()`, `newObject()`; `openStructure()` sends views
  there) and moves or closes tabs after Apply, a rename or a drop (`objectMoved()`,
  `objectDropped()`).

## 7. Safety

- Production sessions always preview (decision 194); destructive steps are confirmed as in the
  structure editor (decision 213); a read-only session opens every editor read-only.
- Passwords: typed into a password field, kept only in the staged change until Apply (then
  cleared: later changes don't send it again), sent hashed (PostgreSQL: SCRAM-SHA-256), masked in
  the statements, the DDL tab, previews, the Log and history (decision 265).
- Drop dialogs say what goes with the object (Cascade's dependents, a role's owned objects).

## 8. Testing

- Unit: each engine's dialect test (`tst_pg_dialect`, `tst_mysql_dialect`, `tst_sqlite_dialect`)
  plans every kind — create, each field changed, rename, the drop-and-create fallbacks with their
  destructive flags, the checks' errors — compared with expected SQL, and `dropObject()`.
  `tst_sqlite_catalog` reads SQLite views (column list, query, triggers; `parseCreateView()` on
  temp, quoted and commented texts) and runs their plans: a changed query keeps the triggers, a
  rename loses them; and SQLite's dependencies by name. `tst_table_browser` drives `ObjectEditor` on
  a SQLite session: the CREATE text, an edit's statements in the DDL tab, hand edits taking over
  (the form refusing edits) and Back to the form, apply and the reload, a failing script naming its
  statement and rolled back, a new view created, a table refused; and `ObjectAction`: a view renamed
  (drop and create) and dropped, a failing drop keeping its error, a table's rename refused. The
  dialect tests plan functions and procedures too (create with every option, in place, a new
  signature, MySQL's ALTER and drop and create, Run…'s call, the shared checks); SQLite refuses
  them.
- Integration (`tst_pg_catalog`, `tst_mysql_catalog`, per server URL): each kind read, then created,
  changed and dropped with the dialect's plans on PostgreSQL 13 and 18 and MySQL 8.4 (MariaDB where
  set), read back equal to what was applied; materialized views created with an index, filled,
  indexed, renamed, refreshed (concurrently too) and recreated for a new query; dependencies of a
  view and a table. `tst_session_servers::editsMaterializedViewPostgres` drives `ObjectEditor` and
  `ObjectAction` on a PostgreSQL session: a new materialized view with a unique index, WITH NO DATA
  and a second index applied, an index removed and restored, a new query destructive, Refresh
  (Concurrently only once it has rows), Rename and Drop. `tst_pg_catalog::routines` and
  `tst_mysql_catalog::routines` read overloads, defaults, OUT / INOUT / VARIADIC arguments,
  `RETURNS TABLE`, options, `SET` and SQL-standard bodies, recreate each from what was read and
  read it back equal, then change, rename and drop them. `tst_session_servers::editsRoutines*`
  drive `ObjectEditor` and `ObjectAction` on both engines: a function created (the tab on its
  OID), a view calling it in its dependencies, a body and comment applied, a new argument
  (refused while the view uses it, then the tab on the new OID), Rename, Drop, a procedure
  created. Triggers and events (decision 259): the dialect tests plan them on the three engines
  (create with every clause, in place, drop and create, the checks; MySQL's events created at a
  time or recurring and altered clause by clause) and `parseCreateTrigger()` reads SQLite's texts
  (TEMP, IF NOT EXISTS, no timing, comments and strings naming BEGIN / END, CASE … END);
  `tst_sqlite_catalog::triggers`, `tst_pg_catalog::triggers` (PostgreSQL 13 and 18: row and
  statement level, `UPDATE OF`, WHEN, arguments, transition tables, disabled, commented, copied and
  read back equal, renamed in place keeping the OID, redefined, dependencies) and
  `tst_mysql_catalog::triggersAndEvents` (MySQL 8.4 and 5.7, MariaDB 11.8 and 10.6: FOLLOWS kept
  through a recreate, events created, altered and renamed in one statement, disabled on
  replicas). `tst_session_servers::editsTriggers*` and `tst_table_browser::triggers` drive
  `ObjectEditor` and `ObjectAction`: a trigger created under its table, changed, renamed, dropped;
  a MySQL event created, rescheduled, renamed, dropped. Sequences (decision 261): the dialect
  tests plan them on PostgreSQL and MariaDB (created with every option, each option changed,
  emptied bounds, renamed and commented, an identity's owner refused, restarted, dropped, the
  checks; SQLite refuses them); `tst_pg_catalog::sequences` (PostgreSQL 13 and 18: a serial's and
  an identity's owners, the last value written, dependencies, copied and read back equal, a new
  type and owner, renamed keeping the OID, restarted) and `tst_mysql_catalog::sequences` (MariaDB
  11.8 and 10.6: the Sequences group, read, copied, changed, renamed, commented, restarted);
  `tst_session_servers::editsSequencePostgres` drives `ObjectEditor` and `ObjectAction`: created
  owned by a column, its type and increment changed, Rename…, Set Value…, Drop…. Types (decision
  262): the dialect tests plan each kind created, an enum's values renamed and added before and
  after, a domain's default, NOT NULL and checks (renamed, changed, dropped, added), a composite's
  attributes (a drop marked destructive), a range renamed in place and otherwise dropped and
  created, the checks; `tst_pg_catalog::types` (PostgreSQL 13 and 18: each kind read with
  collations and functions, its DDL, copied and read back equal, changed on the server, an
  attribute's retype refused while a column uses the type, dependencies);
  `tst_session_servers::editsTypePostgres`: an enum created, values renamed and added, a removal
  refused, a domain's checks, Rename… keeping the OID, Drop… with Cascade. Extensions (decision
  263): the dialect tests plan one created with a schema, version and CASCADE, updated, moved and
  commented, the checks (a rename, a version without an update path, a move when not
  relocatable) and its drop; `tst_pg_catalog::extensions` (PostgreSQL 13 and 18: New
  Extension…'s choices, hstore created at 1.4 and read with its update targets and members, a
  member function's tree path and owner, its DDL, updated, moved and commented, earthdistance
  created with CASCADE and the two extensions' dependencies, cube's drop refused without CASCADE);
  `tst_session_servers::editsExtensionPostgres`: citext created at 1.4 and updated, a member
  function's editor locked, Rename… refused, Drop…. Roles (decision 265): the dialect tests plan one
  created with every attribute, a password (hashed, shown masked), a comment and memberships both
  ways, then renamed and changed (`VALID UNTIL 'infinity'`, admin options given and taken, a
  membership revoked), the checks, and its drop with `REASSIGN OWNED` and `DROP OWNED`;
  `tst_pg_dialect::scramVerifier` compares verifiers with Python's `hashlib` for a fixed salt (a
  non-ASCII password SASLprep'd); `tst_pg_catalog::roles` (PostgreSQL 13 and 18): the Roles group
  after the databases, a group role and a login role created, read back with their memberships,
  the choices and the DDL (no password), the role logging in with its password and not with
  another, renamed by its OID, refused a drop while it owns a table and dropped after
  `REASSIGN OWNED`; `tst_session_servers::editsRolePostgres`: New Role… through `ObjectEditor`
  with a password that logs in, the Log holding only `PASSWORD '•••'`, a later change without the
  password, a hand-typed DDL with the mask refused, Rename… and Drop… after a refused one. MySQL
  accounts (decision 266): `tst_mysql_dialect` plans users and roles for MySQL 8, MariaDB and
  MySQL 5.7 (every clause, the masked display, rename, the admin option taken away with the
  default roles set again, `SET DEFAULT ROLE` both ways, the checks, drops);
  `tst_mysql_catalog::accounts` (MySQL 8.4 and 5.7, MariaDB 11.8 and 10.6): the groups, a role
  and a user created and read back equal, the locked user refused and, unlocked, logging in with
  its password, what runs as it, its DDL without the password, renamed and dropped;
  `tst_session_servers::editsUserMySql`: New User… through `ObjectEditor` with a password logged
  masked that logs in, a default role going with its role, the drop listing a view running as
  it, a role's rename refused, Rename… and Drop…. PostgreSQL's privileges (decision 268):
  `tst_pg_dialect::privilegeChanges` plans a new role's grants of every kind (the grant option
  apart, in GRANT's order, routines with their arguments) and defaults, then revokes, the grant
  option taken away and given, and grants under a renamed role, and the checks;
  `tst_pg_catalog::privileges` (PostgreSQL 13 and 18): the choices (each kind's privileges, the
  objects without the system ones), a role granted on a database, schema, sequence, table, view
  and function, with defaults, read back in the same order with a column privilege as a line,
  its DDL, a table created later by the defaults' role coming with SELECT, the changes read back,
  and DROP OWNED taking them along. MySQL and MariaDB's (decision 269):
  `tst_mysql_dialect::privilegeChanges` plans a user's grants at each level (GRANT OPTION among
  them, a backtick in a name), revokes before grants, a MariaDB role's without a host, and the
  checks; `tst_mysql_catalog::privileges` (MySQL 8.4 and 5.7, MariaDB 11.8 and 10.6): each
  level's choices, a user granted on the server, a database, a table, a view and a function, read
  back equal with column privileges as lines, its DDL, `ALL PRIVILEGES` spread, then changed.
- UI (`tst_ui_smoke`, on SQLite): a view's editor opened through `openStructure()`, its query typed
  and the staged bar and DDL following, the DDL typed into (the banner, the form read-only) and Back
  to the form, the Columns tab, the Dependencies tab (a row opening the table's data); New View…
  with its name focused, applied, the tab renamed; Drop… from the editor's dialog closing the tab;
  light and dark screenshots. `tst_ui_smoke::routineEditor` (PostgreSQL, skipped without
  `OWL_TEST_PG_URL`; the password given in memory, never the keychain): New Function… with its name
  focused and only PostgreSQL's options shown, the form and the Arguments tab (rows, the panel), the
  body typed, applied, the tab titled with the argument types, the body read back as typed, the DDL
  tab, Run… opening the call in a query tab, Drop… closing the tab; light and dark screenshots.
  `tst_ui_smoke::objectTree` also checks where the tree's New Trigger… goes (a table's Triggers
  group, SQLite's database-level one, nothing on Views) and creates a SQLite trigger under a table
  (the table filled in, only SQLite's fields shown, the body typed, applied, read back, dropped);
  `triggerEditor` (PostgreSQL, skipped without `OWL_TEST_PG_URL`): New Trigger… under a table with
  PostgreSQL's fields (event checkboxes, level, function, arguments as literals and parsed back,
  state, comment), applied, Edit Function opening the function's editor, Drop…; `eventEditor`
  (MySQL, skipped without `OWL_TEST_MYSQL_URL`): New Event… every day, applied, switched to once
  at a time (one ALTER EVENT), discarded, Drop…; `sequenceEditor` (PostgreSQL): New Sequence…
  with PostgreSQL's fields, owned by a column, applied and read back, Set Value… from the toolbar,
  Drop…; `typeEditor` (PostgreSQL): New Type… with its name focused, a domain's and a range's
  fields, an enum applied with its Values tab, an existing value's Remove off, a value added after
  it, Drop…; `extensionEditor` (PostgreSQL): New Extension… with the extension field focused,
  ltree at 1.1 applied, the title without a schema, the Members tab, an update offered, no
  Rename…, Drop…; `roleEditor` (PostgreSQL): New Role… with its name focused and Can log in
  ticked, a password masked in the statements with Open in Query Tab off, a membership, applied
  with the password field emptied and no Dependencies tab, its Privileges tab (a table added and
  SELECT clicked, a default privilege with the grant option, applied and read back, revoked),
  Drop… offering to give its objects away; `userEditor` (MySQL 8): New User… with the MySQL
  fields only, a password masked, a default role, applied, its Privileges tab (the database
  added, SELECT clicked, GRANT OPTION, no "G" marks, applied), Drop… naming the view running as it;
  light and dark screenshots. Later kinds add theirs.

## 9. Not in v1

Debugging routines (PL/pgSQL debugger is post-1.0); editing several objects at once; schema compare
and migration scripts; operators, operator classes, casts, collations, aggregates' own form
(aggregates open read-only), foreign data wrappers, publications / subscriptions, event triggers,
policies (RLS) beyond what the table structure shows, tablespaces; MySQL's `mysql.*` tables edited
directly; ownership changes beyond `OWNER TO` in the form.

## 10. Slices

- **a.** The object editor shell and views (decision 253):
  - **a1.** Core + app: `ViewDef`, `ICatalog::view()`, `viewChanges()` for views on the three
    engines, `dropObject()`; `ObjectEditor`; `runDdlPlan()` shared with the structure editor
    (decision 254). Built.
  - **a2.** UI: `ObjectEditorTab` (Definition / Columns / DDL, the staged bar, hand-edited DDL), the
    view form, Edit View… / New View… / Drop… / Rename… in the tree, F4; `ObjectAction` and
    `ObjectActionDialog` (decision 255). Built.
  - **a3.** Materialized views: their form, indexes, Refresh; Dependencies tab (decision 256).
    Built.
- **b.** Functions and procedures:
  - **b1.** Core + app: `RoutineDef`, `ICatalog::routine()`, `routineChanges()`, `dropRoutine()`
    and `routineCall()` on PostgreSQL and MySQL / MariaDB (MySQL's drop-and-create path);
    `ObjectEditor` and `ObjectAction` for them (decision 257). Built.
  - **b2.** UI: the routine form with returns and options, the Arguments tab, the body editor,
    Run…; New Function… / New Procedure…, Edit…, Rename… and Drop… in the tree (decision 258).
    Built.
- **c.** Triggers and MySQL events:
  - **c1.** Core + app: `TriggerDef` extended, `EventDef`, `ICatalog::trigger()` / `event()`,
    `triggerChanges()` / `eventChanges()` on the three engines, their drops; `ObjectEditor` and
    `ObjectAction` for them (decision 259). Built.
  - **c2.** UI: the trigger and event forms, New Trigger… / New Event…, Edit…, Rename… and Drop…
    in the tree (decision 260). Built.
- **d.** Sequences (PostgreSQL, MariaDB), types and extensions (PostgreSQL), one kind each:
  - **d1.** Sequences: `SequenceDef`, `ICatalog::sequence()`, `sequenceChanges()` and
    `restartSequence()`, MariaDB's Sequences group, `ObjectEditor` and `ObjectAction` for them,
    the sequence form, New Sequence… / Edit… / Set Value… (decision 261). Built.
  - **d2.** Types: `TypeDef`, `ICatalog::type()`, `typeChanges()`, `DROP TYPE`, `ObjectEditor`
    and `ObjectAction` for them, the type form and its list tab, New Type… / Edit… (decision 262).
    Built.
  - **d3.** Extensions: `ExtensionDef`, `ICatalog::extension()` and `extensionOf()`,
    `extensionChanges()`, `DROP EXTENSION`, `ObjectEditor` and `ObjectAction` for them, the
    extension form and its Members tab, New Extension… / Edit…, members read-only (decision 263).
    Built.
- **e.** Users and roles:
  - **e1.** Roles / Users in the tree; the role and user forms with membership; passwords:
    - **e1a.** PostgreSQL roles: the Roles group, `RoleDef`, `ICatalog::role()`, `roleChanges()`
      and `dropRole()`, SCRAM-SHA-256 passwords masked everywhere (`DdlStep::display`), the role
      form with memberships, New Role… / Edit… / Rename… / Drop… with REASSIGN / DROP OWNED
      (decision 265). Built.
    - **e1b.** MySQL and MariaDB users (and roles on MySQL 8 / MariaDB): the Users and Roles
      groups, `AccountFeatures`, the user form (host, plugin, lock, expiry, lifetime, limits,
      default roles), passwords sent as typed and masked, Drop… naming what runs as it (decision
      266). Built.
  - **e2.** The Privileges grid with GRANT / REVOKE:
    - **e2a.** The grid and PostgreSQL's privileges on databases, schemas, relations, sequences and
      routines, default privileges, column privileges shown (decision 268). Built.
    - **e2b.** MySQL and MariaDB privileges (server, database, table and view, routine) on the
      same grid, GRANT OPTION a privilege of its own (decision 269). Built.
