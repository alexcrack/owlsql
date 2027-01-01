// SPDX-License-Identifier: GPL-3.0-or-later
#include "historymodel.h"

#include "appcontext.h"
#include "session.h"
#include "sessionmanager.h"
#include "settings.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJSEngine>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr qsizetype maxLineLength = 400;
constexpr int dayMs = 24 * 60 * 60 * 1000;

QString oneLine(const QString &sql)
{
    QString line = sql.simplified();
    if (line.size() > maxLineLength)
        line = line.left(maxLineLength) + u'…';
    return line;
}

} // namespace

HistoryModel::HistoryModel(HistoryStore *store, SessionManager *sessions, Settings *settings,
                           QObject *parent)
    : QAbstractListModel(parent)
    , m_store(store)
    , m_sessions(sessions)
    , m_settings(settings)
{
    m_reload.setSingleShot(true);
    m_reload.setInterval(100);
    connect(&m_reload, &QTimer::timeout, this, &HistoryModel::reload);
    if (store)
        connect(store, &HistoryStore::changed, &m_reload, qOverload<>(&QTimer::start));
    if (sessions)
        connect(sessions, &SessionManager::statementLogged, this, &HistoryModel::logStatement);
    m_daily.setInterval(dayMs);
    connect(&m_daily, &QTimer::timeout, this, &HistoryModel::prune);
    m_daily.start();
    prune();
    reload();
}

HistoryModel *HistoryModel::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    HistoryModel *history = AppContext::current()->history();
    QJSEngine::setObjectOwnership(history, QJSEngine::CppOwnership);
    return history;
}

int HistoryModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_entries.size());
}

QVariant HistoryModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_entries.size())
        return {};
    const HistoryStore::Entry &e = m_entries.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
    case SqlLineRole:
        return oneLine(e.sql);
    case IdRole:
        return e.id;
    case TimeRole:
        return e.at.date() == QDate::currentDate() ? e.at.toString(u"HH:mm:ss"_s)
                                                   : e.at.toString(u"yyyy-MM-dd HH:mm"_s);
    case AtRole:
        return e.at;
    case SessionIdRole:
        return e.sessionId;
    case SessionNameRole:
        return e.sessionName;
    case DatabaseRole:
        return e.database;
    case SqlRole:
        return e.sql;
    case StatusRole:
        return e.status;
    case ErrorRole:
        return e.error;
    case DurationRole:
        return e.durationMs;
    case RowsRole:
        return e.rows;
    case RunCountRole:
        return e.runCount;
    case SourceRole:
        return e.source;
    default:
        return {};
    }
}

QHash<int, QByteArray> HistoryModel::roleNames() const
{
    return {{IdRole, "entryId"},
            {TimeRole, "time"},
            {AtRole, "at"},
            {SessionIdRole, "sessionId"},
            {SessionNameRole, "sessionName"},
            {DatabaseRole, "database"},
            {SqlRole, "sql"},
            {SqlLineRole, "sqlLine"},
            {StatusRole, "status"},
            {ErrorRole, "error"},
            {DurationRole, "durationMs"},
            {RowsRole, "rows"},
            {RunCountRole, "runCount"},
            {SourceRole, "source"}};
}

void HistoryModel::setSearch(const QString &search)
{
    if (search == m_search)
        return;
    m_search = search;
    emit filterChanged();
    reload();
}

void HistoryModel::setSessionId(const QString &sessionId)
{
    if (sessionId == m_sessionId)
        return;
    m_sessionId = sessionId;
    emit filterChanged();
    reload();
}

void HistoryModel::setErrorsOnly(bool only)
{
    if (only == m_errorsOnly)
        return;
    m_errorsOnly = only;
    emit filterChanged();
    reload();
}

void HistoryModel::logStatement(const QString &sessionId, const QString &connection,
                                const LogEvent &event)
{
    if (!m_store || event.origin != StatementOrigin::User || !event.done)
        return;
    HistoryStore::Record r;
    r.at = event.at;
    r.sql = event.sql.trimmed();
    r.sessionId = sessionId;
    r.durationMs = event.durationMs;
    r.rows = event.affected >= 0 ? event.affected : event.rows;
    if (event.error) {
        r.status
            = event.error->category == DbError::Category::Cancelled ? u"cancelled"_s : u"error"_s;
        r.error = event.error->message;
    } else {
        r.status = u"ok"_s;
    }
    if (m_sessions) {
        const QVariantMap info = m_sessions->info(sessionId);
        if (m_settings && m_settings->value(u"history.skipProd"_s).toBool()
            && info.value(u"level"_s).toString() == u"prod")
            return;
        r.sessionName = info.value(u"name"_s).toString();
        r.driverId = info.value(u"driverId"_s).toString();
        if (connection.startsWith(u"db:"))
            r.database = connection.mid(3);
        else if (const Session *s = m_sessions->session(sessionId))
            r.database = s->info().params.database;
    }
    m_store->record(r);
}

void HistoryModel::reload()
{
    beginResetModel();
    m_entries = m_store ? m_store->search({.text = m_search,
                                           .sessionId = m_sessionId,
                                           .errorsOnly = m_errorsOnly,
                                           .limit = maxShown})
                        : QList<HistoryStore::Entry>();
    endResetModel();
    emit countChanged();
}

void HistoryModel::remove(int row)
{
    if (!m_store || row < 0 || row >= m_entries.size())
        return;
    m_store->remove(m_entries.at(row).id);
    beginRemoveRows({}, row, row);
    m_entries.removeAt(row);
    endRemoveRows();
    emit countChanged();
}

void HistoryModel::clear()
{
    if (!m_store)
        return;
    m_store->clear();
    beginResetModel();
    m_entries.clear();
    endResetModel();
    emit countChanged();
}

void HistoryModel::copySql(int row) const
{
    if (row < 0 || row >= m_entries.size())
        return;
    if (QClipboard *clipboard = QGuiApplication::clipboard())
        clipboard->setText(m_entries.at(row).sql);
}

QVariantMap HistoryModel::entry(int row) const
{
    if (row < 0 || row >= m_entries.size())
        return {};
    const HistoryStore::Entry &e = m_entries.at(row);
    return {{u"sessionId"_s, e.sessionId}, {u"sql"_s, e.sql}};
}

void HistoryModel::prune()
{
    if (m_store && m_settings)
        m_store->prune(m_settings->value(u"history.retentionDays"_s).toInt());
}

} // namespace owl::app
