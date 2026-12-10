-- SPDX-License-Identifier: GPL-3.0-or-later
-- owlsql.db v4: snippets (docs/specs/app-store.md §3, decision 224): saved SQL to insert into a
-- query tab, for one engine or any (driver_id NULL).

CREATE TABLE snippet (
  id          TEXT PRIMARY KEY,
  name        TEXT NOT NULL,
  body        TEXT NOT NULL,
  driver_id   TEXT,
  tags        TEXT,
  created_at  TEXT NOT NULL,
  updated_at  TEXT NOT NULL
);
