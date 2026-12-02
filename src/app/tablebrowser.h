// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/queryjob.h"

#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QQmlParserStatus>

namespace owl::app {

class ResultModel;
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

    Q_INVOKABLE void reload();
    Q_INVOKABLE void nextPage();
    Q_INVOKABLE void previousPage();
    Q_INVOKABLE void firstPage();
    Q_INVOKABLE void lastPage(); // needs a known total
    Q_INVOKABLE void countRows(); // exact count(*)
    Q_INVOKABLE void cancel();

    void classBegin() override { m_complete = false; }
    void componentComplete() override;

signals:
    void targetChanged();
    void pageChanged();
    void stateChanged();

private:
    Session *session() const;
    void start();
    void withTableDef();
    void fetchPage();
    void setError(const QString &message);
    void setLoading(bool loading);
    void sessionStateChanged(const QString &sessionId);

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
    bool m_haveDef = false;
    QPointer<QueryJob> m_job;
    QPointer<QueryJob> m_countJob;
    QMetaObject::Connection m_catalogConnection;
    QMetaObject::Connection m_catalogFailConnection;
};

} // namespace owl::app
