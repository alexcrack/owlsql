-- history.db v1 (app-store.md §4, decision 199): the queries the user ran, searchable with FTS5.
-- Triggers stay on one line each: migrations are split at ';' at end of line.
CREATE TABLE entry (
  id            INTEGER PRIMARY KEY,
  executed_at   TEXT NOT NULL,
  session_id    TEXT,
  session_name  TEXT NOT NULL,
  driver_id     TEXT NOT NULL,
  database      TEXT,
  schema        TEXT,
  sql           TEXT NOT NULL,
  duration_ms   INTEGER,
  row_count     INTEGER,
  status        TEXT NOT NULL,
  error         TEXT,
  run_count     INTEGER NOT NULL DEFAULT 1
);
CREATE INDEX entry_time ON entry(executed_at);
CREATE INDEX entry_session ON entry(session_id, executed_at);
CREATE VIRTUAL TABLE entry_fts USING fts5(sql, content='entry', content_rowid='id');
CREATE TRIGGER entry_ai AFTER INSERT ON entry BEGIN INSERT INTO entry_fts(rowid, sql) VALUES (new.id, new.sql); END;
CREATE TRIGGER entry_ad AFTER DELETE ON entry BEGIN INSERT INTO entry_fts(entry_fts, rowid, sql) VALUES ('delete', old.id, old.sql); END;
CREATE TRIGGER entry_au AFTER UPDATE OF sql ON entry BEGIN INSERT INTO entry_fts(entry_fts, rowid, sql) VALUES ('delete', old.id, old.sql); INSERT INTO entry_fts(rowid, sql) VALUES (new.id, new.sql); END;
