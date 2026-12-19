// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/dialect.h"
#include "owl/core/queryjob.h"
#include "resultmodel.h"

#include <QModelIndexList>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QQmlParserStatus>

#include <functional>

namespace owl::app {

class Session;
class SessionManager;

// Browses one table or view page by page for an object tab's Data view (specs/data-grid.md §2,
// roadmap 1.11a): `SELECT * … ORDER BY <primary key> LIMIT n OFFSET m` on the session's
// connection for that database, a row count from the catalog's estimate, the page itself, or
// count(*) on request.
//   TableBrowser { sessionId: tab.sessionId; path: tab.path }
class TableBrowser
    : public QObject
    , public QQmlParserStatus
{
    Q_OBJECT
    Q_INTERFACES(QQmlParserStatus)
    QML_ELEMENT
    Q_PROPERTY(QString sessionId READ sessionId WRITE setSessionId NOTIFY targetChanged FINAL)
    Q_PROPERTY(QVariantList path READ path WRITE setPath NOTIFY targetChanged FINAL)
    Q_PROPERTY(owl::app::ResultModel *model READ model CONSTANT FINAL)
    Q_PROPERTY(int pageSize READ pageSize WRITE setPageSize NOTIFY pageChanged FINAL)
    Q_PROPERTY(qint64 offset READ offset NOTIFY pageChanged FINAL)
    Q_PROPERTY(bool hasMore READ hasMore NOTIFY pageChanged FINAL)
    Q_PROPERTY(qint64 totalRows READ totalRows NOTIFY pageChanged FINAL) // -1 = unknown
    Q_PROPERTY(bool totalExact READ totalExact NOTIFY pageChanged FINAL)
    Q_PROPERTY(bool loading READ isLoading NOTIFY stateChanged FINAL)
    Q_PROPERTY(bool counting READ isCounting NOTIFY stateChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY stateChanged FINAL)
    Q_PROPERTY(bool connected READ isConnected NOTIFY stateChanged FINAL)
    Q_PROPERTY(qint64 elapsedMs READ elapsedMs NOTIFY stateChanged FINAL)
    Q_PROPERTY(QString sql READ sql NOTIFY stateChanged FINAL)
    // A raw SQL condition (specs/data-grid.md §3): applied to the pages and count(*).
    Q_PROPERTY(QString where READ where WRITE setWhere NOTIFY queryChanged FINAL)
    // Server-side order: [{ column, descending }]; empty = the primary key's order.
    Q_PROPERTY(QVariantList sort READ sort WRITE setSort NOTIFY queryChanged FINAL)
    // Editing (specs/data-grid.md §5): why the rows can't be edited ("" when they can).
    Q_PROPERTY(QString readOnlyReason READ readOnlyReason NOTIFY editingChanged FINAL)
    // Columns in a foreign key (specs/data-grid.md §7), by name.
    Q_PROPERTY(QStringList foreignKeyColumns READ foreignKeyColumns NOTIFY editingChanged FINAL)
    Q_PROPERTY(bool applying READ isApplying NOTIFY applyStateChanged FINAL)
    Q_PROPERTY(QString applyError READ applyError NOTIFY applyStateChanged FINAL)

public:
    explicit TableBrowser(QObject *parent = nullptr);
    // For tests: a manager other than the application's.
    TableBrowser(SessionManager *sessions, QObject *parent = nullptr);
    ~TableBrowser() override;

    QString sessionId() const { return m_sessionId; }
    void setSessionId(const QString &id);
    QVariantList path() const { return m_path.toVariant(); }
    void setPath(const QVariantList &path);
    ResultModel *model() const { return m_model.get(); }
    int pageSize() const { return m_pageSize; }
    void setPageSize(int size);
    qint64 offset() const { return m_offset; }
    bool hasMore() const { return m_hasMore; }
    qint64 totalRows() const { return m_total; }
    bool totalExact() const { return m_totalExact; }
    bool isLoading() const { return m_loading; }
    bool isCounting() const { return m_countJob != nullptr; }
    QString error() const { return m_error; }
    bool isConnected() const;
    qint64 elapsedMs() const { return m_elapsedMs; }
    QString sql() const { return m_sql; }
    QString where() const { return m_where; }
    void setWhere(const QString &where);
    QVariantList sort() const;
    void setSort(const QVariantList &sort);

    // A header click: cycles the column asc → desc → off; `add` (Shift) keeps the other keys.
    Q_INVOKABLE void toggleSort(const QString &column, bool add);
    // The filter operators for a column's type: [{ id, label, operands (0, 1, 2 or -1 = list) }].
    Q_INVOKABLE QVariantList operatorsFor(const QString &column) const;
    // A condition in the session's dialect, e.g. "price" >= 10 or "name" LIKE '%box%'. Empty
    // when the operator needs a value that is missing.
    Q_INVOKABLE QString condition(const QString &column, const QString &op,
                                  const QString &value = {}, const QString &value2 = {}) const;
    // A quick filter from a shown cell: "eq", "ne", "isNull", "notNull". The cell's own value
    // (NULL → IS [NOT] NULL); empty for a value cut short for display.
    Q_INVOKABLE QString cellCondition(int row, int column, const QString &op) const;
    // Adds a condition to the WHERE box with AND (bracketing a filter that has an OR).
    Q_INVOKABLE void addCondition(const QString &condition);
    // Copy as… (§8) to the clipboard; INSERT and IN lists in the session's dialect.
    Q_INVOKABLE bool copyAs(const QModelIndexList &indexes, const QString &format) const;
    QString formatAs(const QModelIndexList &indexes, const QString &format) const;

    QString readOnlyReason() const { return m_readOnlyReason; }
    bool isApplying() const { return m_applying; }
    QString applyError() const { return m_applyError; }
    // The statements Apply runs, in order (Preview SQL).
    Q_INVOKABLE QStringList changeSql() const;
    // Runs the staged changes in one transaction (decision 102); on success the page reloads,
    // on the first error everything rolls back and the failing row shows the error.
    Q_INVOKABLE void apply();
    // A value cut short for the grid (driver-api.md §6.3): fetches it whole by the row key, then
    // fullValueLoaded / fullValueFailed. False when it can't (no key, an inserted row).
    Q_INVOKABLE bool loadFullValue(int row, int column);
    QStringList foreignKeyColumns() const;
    // The row a foreign key cell points at (§7, Ctrl+Click): { path, title, filter } to open
    // the parent table filtered to it — every column of the key, in the session's dialect.
    // Empty when the column is in no foreign key or a key value is NULL.
    Q_INVOKABLE QVariantMap referenceOf(int row, int column) const;
    // Ctrl+Click: referenceOf(), its path completed from the catalog (PostgreSQL oids, as the
    // object tree has them), then referenceResolved. False when there is nowhere to go.
    Q_INVOKABLE bool followReference(int row, int column);
    // The lookup picker (§7): the parent rows of a single-column foreign key, 50 at a time from
    // `offset`, ordered by key; `search` matches the display column (case-insensitive, anywhere)
    // or the key (from the start; equal for numbers). Then lookupLoaded / lookupFailed.
    Q_INVOKABLE bool lookup(int column, const QString &search, int offset = 0);
    static constexpr int LookupPageSize = 50;
    // The parent column a picker shows next to the key: the first text column with a unique
    // constraint or index of its own, else one named like name / title / label / email…, else
    // the first text column that isn't the key; empty when there is none.
    static QString displayColumnOf(const TableDef &table, const QStringList &key);

    // Drops the staged changes; a page change waiting on them goes ahead.
    Q_INVOKABLE void discardChanges();
    // Keeps the staged changes and drops the page change that waited on them.
    Q_INVOKABLE void cancelPending();

    Q_INVOKABLE void reload();
    Q_INVOKABLE void nextPage();
    Q_INVOKABLE void previousPage();
    Q_INVOKABLE void firstPage();
    Q_INVOKABLE void lastPage(); // needs a known total
    Q_INVOKABLE void countRows(); // exact count(*)
    // The rows' order as browsing reads them (sort, then the key), for Export: [{column,
    // descending}].
    Q_INVOKABLE QVariantList exportOrder() const;
    Q_INVOKABLE void cancel();

    void classBegin() override { m_complete = false; }
    void componentComplete() override;

signals:
    void targetChanged();
    void pageChanged();
    void stateChanged();
    void queryChanged();
    void editingChanged();
    void applyStateChanged();
    // A reload or page change waits: there are staged changes to apply or discard first.
    void changesPending();
    void applied(int statements);
    void fullValueLoaded(int row, int column);
    void fullValueFailed(int row, int column, const QString &error);
    // rows: [{ key, label }] (label empty without a display column); `display` names it.
    void lookupLoaded(int column, int offset, const QVariantList &rows, bool more,
                      const QString &display);
    void lookupFailed(int column, const QString &error);
    void referenceResolved(const QVariantList &path, const QString &title, const QString &filter);

private:
    Session *session() const;
    void start();
    void withTableDef();
    void fetchPage();
    void setError(const QString &message);
    void setLoading(bool loading);
    void sessionStateChanged(const QString &sessionId);
    const IDialect *dialect() const;
    QString category(const QString &column) const;
    void restart(); // first page, unknown total
    // True (and the action kept for later) when staged changes must be applied or discarded
    // first.
    bool deferForChanges(std::function<void()> action);
    void runDeferred();
    void setupEditing(); // after the columns of a page arrived
    void applyFinished(int failedStatement, const QString &error);
    const ForeignKeyDef *foreignKeyOf(const QString &column) const;
    ObjectPath targetOf(const ForeignKeyDef &fk) const;
    // Fills in the oids the engine identifies objects by (from the catalog's listings).
    void resolvePath(ObjectPath path, const std::function<void(const ObjectPath &)> &done);
    void runLookup(const ObjectPath &target, const QString &keyName, int column,
                   const QString &search, int offset);

    QPointer<SessionManager> m_sessions;
    std::unique_ptr<ResultModel> m_model;
    QString m_sessionId;
    ObjectPath m_path;
    bool m_complete = true; // false while QML sets the initial properties
    int m_pageSize = 1000;
    qint64 m_offset = 0;
    bool m_hasMore = false;
    qint64 m_total = -1;
    bool m_totalExact = false;
    bool m_loading = false;
    QString m_error;
    qint64 m_elapsedMs = 0;
    QString m_sql;
    QStringList m_primaryKey;
    QStringList m_rowKey; // primary key, else a unique key of NOT NULL columns
    QHash<QString, ResultModel::EditColumn> m_editColumns; // by column name
    QList<ForeignKeyDef> m_foreignKeys;
    // Waiting for the parent table's definition; a parent whose definition failed.
    QMetaObject::Connection m_lookupConnection;
    QMetaObject::Connection m_lookupFailConnection;
    ObjectPath m_lookupWithoutDef;
    QString m_readOnlyReason;
    bool m_applying = false;
    QString m_applyError;
    QList<int> m_applyRows; // model row of each applied statement
    std::function<void()> m_deferred;
    // The query of the page on screen: restored when a waiting page change is cancelled.
    struct Shown
    {
        qint64 offset = 0;
        QString where;
        QList<SortKey> sort;
        int pageSize = 0;
    } m_shown;
    QString m_where;
    QList<SortKey> m_sort;
    bool m_haveDef = false;
    QPointer<QueryJob> m_job;
    QPointer<QueryJob> m_countJob;
    QMetaObject::Connection m_catalogConnection;
    QMetaObject::Connection m_catalogFailConnection;
};

} // namespace owl::app
