-- SPDX-License-Identifier: GPL-3.0-or-later
-- owlsql.db v3: query buffers (docs/specs/app-store.md §3, decision 087, M1.12a). Scratch query
-- tabs autosave their text here; file-backed buffers (file_path) come later.

CREATE TABLE buffer (
  id            TEXT PRIMARY KEY,
  title         TEXT NOT NULL,
  content       TEXT NOT NULL DEFAULT '',
  file_path     TEXT,
  file_mtime    TEXT,
  session_id    TEXT REFERENCES session(id) ON DELETE SET NULL,
  database      TEXT,
  schema        TEXT,
  cursor_pos    INTEGER,
  scroll_y      REAL,
  param_values  TEXT,
  updated_at    TEXT NOT NULL
);
