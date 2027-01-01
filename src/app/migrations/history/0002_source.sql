-- history.db v2 (app-store.md §4, plugins.md §3.5): what ran the statement when it wasn't the user
-- in a query tab: a feature plugin's name ("Activity"). NULL: the user.
ALTER TABLE entry ADD COLUMN source TEXT;
