# M2 exit — manual test checklist

Closes the M2 exit item in the [roadmap](../roadmap.md): *can safely modify data and schema on
all Tier-1 engines.* Each item says what to do and, after **→**, what should happen. Anything
else is a bug: open a GitHub issue with the engine, OS and steps, and link it next to the item.

## Run plan

Run sections 1–8 **on each OS** (Linux, Windows, macOS) against one engine. Run the sections
marked *per engine* on **every engine** at least once, on any OS. Copy this file per run, or
keep one copy and note the OS / engine next to each ticked item.

| Section | Per OS | Per engine |
|---|:-:|:-:|
| 0. Setup | ✓ | ✓ |
| 1. Grid editing | ✓ | ✓ |
| 2. Cell and value editors | ✓ | |
| 3. Foreign keys | ✓ | |
| 4. Query results | ✓ | ✓ |
| 5. Transactions | ✓ | ✓ |
| 6. Prod safety | ✓ | |
| 7. Structure editor | ✓ | ✓ |
| 8. New Table | ✓ | ✓ |
| 9. Engine specifics | | ✓ |

Engines: PostgreSQL 18 and 13, MySQL 8.4 and 5.7, MariaDB 11.8 and 10.6, SQLite. The Docker
commands in the [README](../../README.md#integration-tests) start all server versions.

## 0. Setup

- [ ] Create a session per engine. Mark one PostgreSQL session **Prod** and one **Dev** on the
  same server (section 6 needs both).
- [ ] Run the setup script below in a query tab (Ctrl+Shift+Enter) → every statement is
  "done" in Messages; F5 on the database shows `owl_parent`, `owl_child`, `owl_types`.

```sql
-- PostgreSQL. MySQL / MariaDB: INT AUTO_INCREMENT PRIMARY KEY for SERIAL, JSON for JSONB,
-- BLOB for BYTEA, ENUM('a','b','c') for the enum column (drop the CREATE TYPE).
-- SQLite: INTEGER PRIMARY KEY for SERIAL, TEXT for JSONB and the enum, BLOB for BYTEA,
-- BOOLEAN stays, TIMESTAMP stays (stored as text), printf('%.*c', 100000, 'x') for repeat().
CREATE TYPE owl_mood AS ENUM ('a', 'b', 'c');
CREATE TABLE owl_parent (id SERIAL PRIMARY KEY, name TEXT NOT NULL UNIQUE);
CREATE TABLE owl_child (
    id SERIAL PRIMARY KEY,
    parent_id INT REFERENCES owl_parent (id),
    note TEXT,
    qty INT DEFAULT 0 CHECK (qty >= 0)
);
CREATE TABLE owl_types (
    id SERIAL PRIMARY KEY,
    flag BOOLEAN, mood owl_mood, born DATE, seen TIMESTAMP,
    doc JSONB, data BYTEA, big TEXT
);
INSERT INTO owl_parent (name) VALUES ('alpha'), ('beta'), ('gamma');
INSERT INTO owl_child (parent_id, note, qty) VALUES (1, 'one', 1), (2, 'two', 2), (3, 'three', 3);
INSERT INTO owl_types (flag, mood, born, seen, doc, big)
VALUES (true, 'a', '2026-01-01', '2026-01-01 10:00:00', '{"k": [1, 2]}', repeat('x', 100000));
```

## 1. Grid editing (object tab) — per engine

Open `owl_child` from the tree (double-click).

- [ ] Double-click a `note` cell, type a new value, Enter → the cell turns amber, the staged
  bar shows "1 change(s) staged"; nothing has run yet (Log panel shows no UPDATE).
- [ ] Preview SQL → one `UPDATE … WHERE "id" = …`, read-only.
- [ ] Ctrl+S → the bar disappears; reload (Refresh) shows the new value.
- [ ] Select a cell, Delete → it shows NULL (staged); Ctrl+Z undoes, Ctrl+Shift+Z redoes.
- [ ] Ctrl+Insert → a green new row; fill `parent_id` and `note`; Ctrl+S → the row gets its `id`.
- [ ] Select a row, Ctrl+D → a duplicate appears staged; Discard → it goes away.
- [ ] Select two rows, Ctrl+Delete → struck-through red rows; Ctrl+S → they are gone after Refresh.
- [ ] Copy two cells, select another range, Ctrl+V → values pasted into existing rows only.
- [ ] Stage an edit, then change page / sort / filter → asked Apply / Discard / Cancel; each
  does what it says.
- [ ] Stage an edit, close the tab → asked the same; Cancel keeps the tab.
- [ ] Set `qty` to `-1`, Ctrl+S → the server's CHECK error is shown, the row is marked, the
  edit stays staged and nothing else was applied.
- [ ] In a second tool (psql / mysql / sqlite3), change a row you then edit here, Ctrl+S →
  "changed or deleted since it was loaded"; nothing applied.
- [ ] A table without a primary or unique key (create one) → read-only, with the reason on the
  lock icon.

## 2. Cell and value editors

Open `owl_types`.

- [ ] `flag`: Space cycles true → false → NULL; the picker lists them.
- [ ] `mood`: the picker lists `a`, `b`, `c` only. (MySQL `SET` column, if you add one: ticks members.)
- [ ] `born`: the calendar opens; Now, NULL and typing `2026-02-30` → refused with a message.
- [ ] Type `abc` into `id` → refused as you type; never staged.
- [ ] Ctrl+Enter on `doc` → the value editor with colored JSON; Format / Compact work;
  switch to Constructor → a tree; rename a key, change a type, add an item; Stage (Ctrl+Enter) → staged as
  2-space indented JSON with the key order kept.
- [ ] Ctrl+Enter on `big` → the full 100 000 characters load (it was cut short in the grid);
  edit and stage → applied whole.
- [ ] `data`: Load from File… with a PNG → the Image view shows it; Save to File… writes the
  same bytes; Hex view is read-only; type `0xCAFE` into the cell → staged as bytes.

## 3. Foreign keys

- [ ] In `owl_child`, right-click a `parent_id` cell → Go to Referenced Row → `owl_parent`
  opens filtered to that row (`"id" = …` in the WHERE box).
- [ ] Edit `parent_id` → the lookup picker lists parent names; search "bet" finds `beta`;
  pick it → the id is staged.

## 4. Query results — per engine

In a query tab:

- [ ] `SELECT c.id, c.note, p.id AS pid, p.name, upper(p.name) AS up FROM owl_child c JOIN
  owl_parent p ON p.id = c.parent_id` → `note` and `name` are editable; `up` shows a lock
  with a reason; Delete Rows is disabled (two tables).
- [ ] Edit a `note` and a `name`, Apply → two UPDATEs (Preview SQL); rows keep the values
  without re-running.
- [ ] `SELECT id, name FROM owl_parent` → rows can be deleted; Apply removes them.
- [ ] SQLite only: a view over `owl_parent` that keeps `id` → its columns edit `owl_parent`.
- [ ] Stage an edit, run the query again → asked first.

## 5. Transactions — per engine

- [ ] The status bar shows Auto-commit for a new query tab; switch to Manual commit.
- [ ] `UPDATE owl_parent SET name = name || '!'` → "Transaction open · 1 statement(s)" with
  Commit and Rollback; another session (second tool) doesn't see the change yet.
- [ ] Rollback → the change is gone. Repeat and Commit → it stays.
- [ ] With a transaction open, close the tab → Commit / Roll Back / Cancel offered.
- [ ] With a transaction open, disconnect the session or quit → asked before rolling back.
- [ ] Manual commit, edit a query result and Apply → applied inside the open transaction
  (savepoint); still uncommitted until Commit.
- [ ] A failing Apply inside an open transaction → only the apply is undone; earlier statements
  of the transaction are still there.

## 6. Prod safety

On the **Prod** session:

- [ ] The window frame is colored and a PROD badge is shown; query tabs start in Manual commit.
- [ ] Run an `UPDATE` with a `WHERE` → a confirmation lists it before it runs.
- [ ] Run `DELETE FROM owl_child` (no WHERE) → Run stays disabled until the override box is ticked.
- [ ] On the **Dev** session the same `DELETE` without WHERE still asks; a normal UPDATE doesn't.
- [ ] Grid Apply on Prod → opens the SQL preview to confirm first.
- [ ] Commit on Prod → asks with the statement count.
- [ ] Leave a transaction open over 5 minutes without activity → the indicator turns red.
- [ ] Structure Apply on Prod with a DROP COLUMN → the "I understand…" tick is required.

## 7. Structure editor — per engine

F4 on `owl_child` (or Table Structure in the tree's menu).

- [ ] Columns list: rows numbered, types colored, PK / FK icons, `0` default in the type's color.
- [ ] Select `note` → the panel takes half the tab; change the type with the picker (typing
  filters it), Enter → staged, the preview shows the ALTER.
- [ ] Rename `note` to `remark`, set a default `'n/a'`, OK → one change per field in the preview;
  Apply → the tree, the data tab and the structure reload with the new name.
- [ ] Add a column (nullable), move it (MySQL / new tables only) → preview matches.
- [ ] Indexes & keys: + Index, pick columns as chips (drag to reorder), method from the list
  (PostgreSQL / MySQL), a WHERE (PostgreSQL / SQLite) → highlighted; Apply → created.
- [ ] Foreign keys: + Foreign key, pick the referenced table and its columns from the lists → Apply.
- [ ] Checks: + Check `qty < 1000` → highlighted; Apply → enforced (try inserting 5000).
- [ ] Remove a column used by an index → the index shows as removed with it; Revert restores both.
- [ ] Drop a column → marked destructive (red) in the preview; Apply asks once.
- [ ] Make an ALTER fail (e.g. NOT NULL on a column with NULLs) → error shown, nothing applied,
  the edits stay staged.
- [ ] Stage edits, Refresh → asked first; Discard clears them.
- [ ] A data tab with staged row edits → structure Apply is blocked with the reason.
- [ ] DDL section → the CREATE text; Copy and Open in Query Tab work.

## 8. New Table — per engine

- [ ] Tree menu on Tables → New Table… → a tab with the name field focused.
- [ ] Add columns `id` (auto increment), `title` NOT NULL, `parent_id`; a primary key, a unique
  key, an FK to `owl_parent`, a check, an index → the preview is one CREATE (plus CREATE INDEX).
- [ ] Name it after adding keys → their default names follow the table name.
- [ ] Apply → the tab becomes the table's; the tree shows it; inserting a row in the data tab works.
- [ ] Open two New Table tabs at once → they stay separate.

## 9. Engine specifics

### PostgreSQL (18 and 13)
- [ ] Rename a column used in an FK, an index and a check → one transaction, all still valid.
- [ ] Change a column type with existing data that doesn't convert → the whole Apply rolls back.
- [ ] Domain and enum types show in the type picker (after `CREATE DOMAIN posint AS INT CHECK (VALUE > 0)`).

### MySQL / MariaDB (8.4, 5.7, 11.8, 10.6)
- [ ] Several column changes → one `ALTER TABLE …, …`; reorder with FIRST / AFTER only where needed.
- [ ] Drop an FK and add it again under the same name → two statements (the preview says the
  plan isn't all-or-nothing).
- [ ] An expression default (`DEFAULT (uuid())` on 8.4 / 10.6+) survives an unrelated column edit.
- [ ] `TINYINT(1)` shows as a boolean in the grid.

### SQLite
- [ ] Rename / add a nullable column / drop an unused column → native ALTERs in the preview.
- [ ] Change a type or NOT NULL → the rebuild: PRAGMAs first, CREATE `owl_new_…`, copy, drop,
  rename, indexes and triggers recreated, `foreign_key_check`; the preview says the PRAGMAs are restored.
- [ ] A rebuild that would break a foreign key (a row referencing a missing parent) → fails,
  nothing changes.
- [ ] After a rebuild, triggers and indexes are still there; WITHOUT ROWID / STRICT kept.
- [ ] Comment fields are hidden; the index panel has no method.

## Sign-off

| OS | Engine(s) | Date | Issues |
|---|---|---|---|
| Linux | | | |
| Windows | | | |
| macOS | | | |
