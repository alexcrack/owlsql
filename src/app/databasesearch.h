// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/dialect.h"

#include <QAbstractListModel>
#include <QElapsedTimer>
#include <QPointer>
#include <QQmlEngine>

namespace owl {
class ConnectionWorker;
class QueryJob;
struct RowBatch;
} // namespace owl

namespace owl::app {

class Session;
class SessionManager;

// Find in database (specs/find-in-database.md, decisions 239–241): searches one database's
// tables for text on the tab's own connection and lists the tables with matches, or errors. The
// Find tab's model.
//
// start() lists the tables and their columns in one catalog task (ICatalog::searchableColumns()),
// then runs one read-only statement per table, one after another: a flag per searched column in
// the SELECT list, the conditions ORed in WHERE, LIMIT rowsPerTable + 1. On a prod session it
// waits for confirm() after the listing (confirmationNeeded). stop() cancels the running
// statement and drops the rest. The form's values are read when the search starts.
class DatabaseSearch : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString sessionId READ sessionId WRITE setSessionId NOTIFY sessionIdChanged FINAL)
    Q_PROPERTY(QString tabId READ tabId WRITE setTabId NOTIFY tabIdChanged FINAL)
    // The database the tab's connection is on; empty: the session's.
    Q_PROPERTY(QString database READ database WRITE setDatabase NOTIFY databaseChanged FINAL)
    Q_PROPERTY(QString text READ text WRITE setText NOTIFY formChanged FINAL)
    Q_PROPERTY(Match matchMode READ matchMode WRITE setMatchMode NOTIFY formChanged FINAL)
    Q_PROPERTY(bool matchCase READ matchCase WRITE setMatchCase NOTIFY formChanged FINAL)
    // Also numbers, dates and other columns that aren't text-like, compared as text.
    Q_PROPERTY(bool allTypes READ allTypes WRITE setAllTypes NOTIFY formChanged FINAL)
    Q_PROPERTY(bool includeViews READ includeViews WRITE setIncludeViews NOTIFY formChanged FINAL)
    Q_PROPERTY(int rowsPerTable READ rowsPerTable WRITE setRowsPerTable NOTIFY formChanged FINAL)
    // What the search can be narrowed to (loadScopes()): PostgreSQL's schemas of the tab's
    // database, SQLite's attached databases; none for MySQL (one database per tab). System ones
    // are left out.
    Q_PROPERTY(QStringList scopes READ scopes NOTIFY scopesChanged FINAL)
    // What scopes are: "schema", "database", or empty (nothing to choose).
    Q_PROPERTY(QString scopeKind READ scopeKind NOTIFY scopesChanged FINAL)
    // The scopes searched; empty: all of them.
    Q_PROPERTY(QStringList selectedScopes READ selectedScopes WRITE setSelectedScopes NOTIFY
                   formChanged FINAL)
    // Only these tables, views or materialized views (their ObjectPaths, as QVariantLists: the
    // tree's Find in Table…); empty: all. When set, selectedScopes and includeViews don't apply.
    Q_PROPERTY(QVariantList tables READ tables WRITE setTables NOTIFY formChanged FINAL)
    Q_PROPERTY(State state READ state NOTIFY progressChanged FINAL)
    Q_PROPERTY(bool running READ isRunning NOTIFY progressChanged FINAL)
    // Tables to search (those with searchable columns), searched so far, with matches, and left
    // out for having no searchable column.
    Q_PROPERTY(int tablesTotal READ tablesTotal NOTIFY progressChanged FINAL)
    Q_PROPERTY(int tablesDone READ tablesDone NOTIFY progressChanged FINAL)
    Q_PROPERTY(int tablesMatched READ tablesMatched NOTIFY progressChanged FINAL)
    Q_PROPERTY(int tablesSkipped READ tablesSkipped NOTIFY progressChanged FINAL)
    Q_PROPERTY(qint64 elapsedMs READ elapsedMs NOTIFY progressChanged FINAL)
    // Why the search could not start or stopped early (not a table's own error).
    Q_PROPERTY(QString error READ error NOTIFY progressChanged FINAL)

public:
    enum class Match : quint8 { Contains, Exact, StartsWith };
    Q_ENUM(Match)
    // Idle: nothing run yet. Listing: reading the tables. Confirming: a prod session's search
    // waits for confirm(). Searching: running the statements. Finished / Stopped / Failed: done.
    enum class State : quint8 { Idle, Listing, Confirming, Searching, Finished, Stopped, Failed };
    Q_ENUM(State)

    enum Role : quint16 {
        TableRole = Qt::UserRole + 1, // "schema.table" or "table"
        PathRole, // the table's ObjectPath as a QVariantList
        KindRole, // kind::Table, kind::View, kind::MaterializedView
        IconRole,
        ColumnsRole, // the columns that matched, in table order
        RowsRole, // matching rows counted, at most rowsPerTable
        MoreRole, // more rows than rowsPerTable match
        ErrorRole, // the table's statement failed: the message
    };

    static constexpr int DefaultRowsPerTable = 100;

    // The app's SessionManager (AppContext).
    explicit DatabaseSearch(QObject *parent = nullptr);
    // `sessions` may be null (tests): nothing is searched.
    explicit DatabaseSearch(SessionManager *sessions, QObject *parent = nullptr);
    ~DatabaseSearch() override;

    QString sessionId() const { return m_sessionId; }
    void setSessionId(const QString &id);
    QString tabId() const { return m_tabId; }
    void setTabId(const QString &id);
    QString database() const { return m_database; }
    void setDatabase(const QString &database);

    QString text() const { return m_form.text; }
    void setText(const QString &text);
    Match matchMode() const { return m_form.match; }
    void setMatchMode(Match match);
    bool matchCase() const { return m_form.matchCase; }
    void setMatchCase(bool on);
    bool allTypes() const { return m_form.allTypes; }
    void setAllTypes(bool on);
    bool includeViews() const { return m_form.includeViews; }
    void setIncludeViews(bool on);
    int rowsPerTable() const { return m_form.rowsPerTable; }
    void setRowsPerTable(int rows); // at least 1
    QStringList scopes() const { return m_scopes; }
    QString scopeKind() const { return m_scopeKind; }
    QStringList selectedScopes() const { return m_form.scopes; }
    void setSelectedScopes(const QStringList &scopes);
    QVariantList tables() const;
    void setTables(const QVariantList &tables);

    State state() const { return m_state; }
    bool isRunning() const;
    int tablesTotal() const { return m_total; }
    int tablesDone() const { return m_done; }
    int tablesMatched() const { return m_matched; }
    int tablesSkipped() const { return m_skipped; }
    qint64 elapsedMs() const;
    QString error() const { return m_error; }

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // Starts a search with the form's values, replacing the results (and a running search).
    Q_INVOKABLE void start();
    // Lists the scopes on the tab's connection (opening it); scopesChanged when they arrive.
    Q_INVOKABLE void loadScopes();
    // A prod session's search, waiting after the listing: runs it.
    Q_INVOKABLE void confirm();
    // Cancels the running statement and drops the tables not searched yet.
    Q_INVOKABLE void stop();
    // Stops, and closes the tab's connection (the tab closes).
    Q_INVOKABLE void release();
    // How to open result `row` as an object tab: {path, title, icon, filter} — `filter` the
    // conditions of the columns that matched, ORed: the rows found. Empty for a bad row.
    Q_INVOKABLE QVariantMap openResult(int row) const;
    // Result `row` as SQL (Copy SQL): the SELECT of the rows found — every column, WHERE as in
    // openResult(), no limit; for a table that failed, the search's own statement. Empty for a
    // bad row.
    Q_INVOKABLE QString resultSql(int row) const;
    // resultSql() to the clipboard.
    Q_INVOKABLE void copySql(int row) const;

    // The statement searching `table`'s columns `columns` (indexes into table.columns) — the
    // per-column match flags, the conditions ORed, the row limit — in the session's dialect.
    QString tableSql(const SearchTable &table, const QList<int> &columns) const;

signals:
    void sessionIdChanged();
    void tabIdChanged();
    void databaseChanged();
    void formChanged();
    void progressChanged();
    void scopesChanged();
    // A prod session's search lists `tables` tables and waits for confirm() or stop().
    void confirmationNeeded(int tables);

private:
    struct Form
    {
        QString text;
        Match match = Match::Contains;
        bool matchCase = false;
        bool allTypes = false;
        bool includeViews = false;
        int rowsPerTable = DefaultRowsPerTable;
        QStringList scopes; // selected; empty: all
        QList<ObjectPath> tables; // only these; empty: all
    };
    // A table to search, or searched: its searched columns and what they found.
    struct Item
    {
        SearchTable table;
        QList<int> columns; // indexes into table.columns
        QList<bool> matched; // per searched column
        qint64 rows = 0;
        QString error;
    };

    Session *session() const;
    // The tab's connection (opened on first use), watched for closing under a search.
    ConnectionWorker *tabConnection(Session *s);
    // The tab's database: the one set, else the session's ("" for engines with one per session).
    QString databaseName(const Session &s) const;
    void setScopes(const QStringList &scopes, const QString &kind);
    const IDialect *dialect() const;
    QString condition(const SearchColumn &column) const;
    // Whether the listing keeps `table`: the tables, else views and scopes as the form says.
    bool wanted(const SearchTable &table) const;
    // The matched columns' conditions, ORed: the rows found (empty: none matched).
    QString matchFilter(const Item &item) const;
    void listed(quint64 generation, const Result<QList<SearchTable>> &tables);
    void next();
    void rows(const RowBatch &batch);
    void tableDone(const QString &error);
    void finish(State state, const QString &error = {});
    void setState(State state);

    QPointer<SessionManager> m_sessions;
    QString m_sessionId;
    QString m_tabId;
    QString m_database;
    Form m_form;
    Form m_run; // the running / last search's values
    State m_state = State::Idle;
    QString m_error;
    int m_total = 0;
    int m_done = 0;
    int m_matched = 0;
    int m_skipped = 0;
    QElapsedTimer m_timer;
    qint64 m_finalElapsed = -1;
    quint64 m_generation = 0;
    quint64 m_scopesGeneration = 0;
    QStringList m_scopes;
    QString m_scopeKind;
    bool m_qualify = false; // results name their database (several SQLite ones searched)
    QList<Item> m_queue; // tables still to search
    Item m_current; // the table being searched
    QList<Item> m_results; // tables with matches or errors, in the order they finished
    QPointer<ConnectionWorker> m_worker;
    QPointer<QueryJob> m_job;
};

} // namespace owl::app
