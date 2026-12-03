// SPDX-License-Identifier: GPL-3.0-or-later
#include "logmodel.h"

#include "appcontext.h"
#include "sessionmanager.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJSEngine>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr qsizetype maxLineLength = 400;

QString oneLine(const QString &sql)
{
    QString line = sql.simplified();
    if (line.size() > maxLineLength)
        line = line.left(maxLineLength) + u'…';
    return line;
}

} // namespace

LogModel::LogModel(SessionManager *sessions, QObject *parent)
    : QAbstractListModel(parent)
    , m_sessions(sessions)
{
    if (!sessions)
        return;
    connect(sessions, &SessionManager::statementLogged, this, &LogModel::logStatement);
    connect(sessions, &SessionManager::noticeLogged, this, &LogModel::logNotice);
    // Names are looked up once per session; a rename shows from its next connection.
    connect(sessions, &SessionManager::openSessionsChanged, this,
            [this] { m_sessionNames.clear(); });
}

LogModel *LogModel::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    LogModel *log = AppContext::current()->log();
    QJSEngine::setObjectOwnership(log, QJSEngine::CppOwnership);
    return log;
}

int LogModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_visible.size());
}

const LogModel::Entry &LogModel::entryAt(int row) const
{
    return m_entries.at(static_cast<size_t>(m_visible.at(row) - m_firstSeq));
}

QVariant LogModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_visible.size())
        return {};
    const Entry &e = entryAt(index.row());
    switch (role) {
    case Qt::DisplayRole:
    case SqlLineRole:
        return oneLine(e.sql);
    case TimeRole:
        return e.at.toString(u"HH:mm:ss.zzz"_s);
    case AtRole:
        return e.at;
    case SessionIdRole:
        return e.sessionId;
    case SessionNameRole:
        return e.sessionName;
    case ConnectionRole:
        return e.connection;
    case KindRole:
        switch (e.kind) {
        case Kind::User:
            return u"user"_s;
        case Kind::Browse:
            return u"browse"_s;
        case Kind::Internal:
            return u"internal"_s;
        case Kind::Notice:
            return u"notice"_s;
        }
        return {};
    case SqlRole:
        return e.sql;
    case StatusRole:
        if (e.kind == Kind::Notice)
            return e.warning ? u"warning"_s : u"notice"_s;
        if (!e.done)
            return u"running"_s;
        if (e.cancelled)
            return u"cancelled"_s;
        return e.error.isEmpty() ? u"ok"_s : u"error"_s;
    case DurationRole:
        return e.durationMs;
    case RowsRole:
        return e.rows;
    case AffectedRole:
        return e.affected;
    case ErrorRole:
        return e.error;
    default:
        return {};
    }
}

QHash<int, QByteArray> LogModel::roleNames() const
{
    return {{TimeRole, "time"},
            {AtRole, "at"},
            {SessionIdRole, "sessionId"},
            {SessionNameRole, "sessionName"},
            {ConnectionRole, "connection"},
            {KindRole, "kind"},
            {SqlRole, "sql"},
            {SqlLineRole, "sqlLine"},
            {StatusRole, "status"},
            {DurationRole, "durationMs"},
            {RowsRole, "rows"},
            {AffectedRole, "affected"},
            {ErrorRole, "error"}};
}

void LogModel::setCapacity(int capacity)
{
    capacity = qMax(1, capacity);
    if (capacity == m_capacity)
        return;
    m_capacity = capacity;
    trim();
    emit capacityChanged();
}

void LogModel::setFilter(bool &member, bool value)
{
    if (member == value)
        return;
    member = value;
    refilter();
}

void LogModel::setShowUser(bool value)
{
    setFilter(m_showUser, value);
}

void LogModel::setShowBrowse(bool value)
{
    setFilter(m_showBrowse, value);
}

void LogModel::setShowInternal(bool value)
{
    setFilter(m_showInternal, value);
}

void LogModel::setShowNotices(bool value)
{
    setFilter(m_showNotices, value);
}

void LogModel::setErrorsOnly(bool value)
{
    setFilter(m_errorsOnly, value);
}

void LogModel::setSearch(const QString &search)
{
    if (search == m_search)
        return;
    m_search = search;
    refilter();
}

void LogModel::logStatement(const QString &sessionId, const QString &connection,
                            const LogEvent &event)
{
    if (auto it = m_statements.constFind(event.id); it != m_statements.cend()) {
        const qint64 seq = *it;
        Entry &e = m_entries.at(static_cast<size_t>(seq - m_firstSeq));
        e.done = event.done;
        e.durationMs = event.durationMs;
        e.rows = event.rows;
        e.affected = event.affected;
        if (event.error) {
            e.error = event.error->message;
            e.cancelled = event.error->category == DbError::Category::Cancelled;
        }
        if (event.done)
            m_statements.erase(it);
        updated(seq);
        return;
    }
    Entry e;
    e.statementId = event.id;
    e.at = event.at;
    e.sessionId = sessionId;
    e.sessionName = sessionName(sessionId);
    e.connection = connection;
    switch (event.origin) {
    case StatementOrigin::User:
        e.kind = Kind::User;
        break;
    case StatementOrigin::Browse:
        e.kind = Kind::Browse;
        break;
    case StatementOrigin::Internal:
        e.kind = Kind::Internal;
        break;
    }
    e.sql = event.sql;
    e.done = event.done;
    e.durationMs = event.durationMs;
    e.rows = event.rows;
    e.affected = event.affected;
    if (event.error) {
        e.error = event.error->message;
        e.cancelled = event.error->category == DbError::Category::Cancelled;
    }
    if (!event.done)
        m_statements.insert(event.id, m_firstSeq + static_cast<qint64>(m_entries.size()));
    append(std::move(e));
}

void LogModel::logNotice(const QString &sessionId, const QString &connection,
                         const ServerMessage &message)
{
    Entry e;
    e.at = QDateTime::currentDateTime();
    e.sessionId = sessionId;
    e.sessionName = sessionName(sessionId);
    e.connection = connection;
    e.kind = Kind::Notice;
    e.sql = message.text;
    e.done = true;
    e.warning = message.severity == ServerMessage::Severity::Warning;
    append(std::move(e));
}

void LogModel::clear()
{
    if (m_entries.empty())
        return;
    beginResetModel();
    m_firstSeq += static_cast<qint64>(m_entries.size());
    m_entries.clear();
    m_statements.clear();
    m_visible.clear();
    endResetModel();
    emit countChanged();
}

void LogModel::copySql(int row) const
{
    if (row < 0 || row >= m_visible.size())
        return;
    if (QClipboard *clipboard = QGuiApplication::clipboard())
        clipboard->setText(entryAt(row).sql);
}

QVariantMap LogModel::entry(int row) const
{
    if (row < 0 || row >= m_visible.size())
        return {};
    const Entry &e = entryAt(row);
    return {
        {u"sessionId"_s, e.sessionId}, {u"sql"_s, e.sql}, {u"kind"_s, data(index(row), KindRole)}};
}

bool LogModel::matches(const Entry &e) const
{
    switch (e.kind) {
    case Kind::User:
        if (!m_showUser)
            return false;
        break;
    case Kind::Browse:
        if (!m_showBrowse)
            return false;
        break;
    case Kind::Internal:
        if (!m_showInternal)
            return false;
        break;
    case Kind::Notice:
        if (!m_showNotices)
            return false;
        break;
    }
    if (m_errorsOnly && e.error.isEmpty() && !e.warning)
        return false;
    if (!m_search.isEmpty() && !e.sql.contains(m_search, Qt::CaseInsensitive)
        && !e.error.contains(m_search, Qt::CaseInsensitive)
        && !e.sessionName.contains(m_search, Qt::CaseInsensitive))
        return false;
    return true;
}

void LogModel::append(Entry entry)
{
    const qint64 seq = m_firstSeq + static_cast<qint64>(m_entries.size());
    const bool shown = matches(entry);
    m_entries.push_back(std::move(entry));
    if (shown) {
        const int row = static_cast<int>(m_visible.size());
        beginInsertRows({}, row, row);
        m_visible.append(seq);
        endInsertRows();
    }
    trim();
    emit countChanged();
}

void LogModel::updated(qint64 seq)
{
    const Entry &e = m_entries.at(static_cast<size_t>(seq - m_firstSeq));
    const auto it = std::ranges::lower_bound(m_visible, seq);
    const int row = static_cast<int>(it - m_visible.begin());
    const bool wasShown = it != m_visible.end() && *it == seq;
    const bool shown = matches(e);
    if (wasShown && shown) {
        emit dataChanged(index(row), index(row));
    } else if (wasShown) {
        beginRemoveRows({}, row, row);
        m_visible.removeAt(row);
        endRemoveRows();
        emit countChanged();
    } else if (shown) {
        beginInsertRows({}, row, row);
        m_visible.insert(row, seq);
        endInsertRows();
        emit countChanged();
    }
}

void LogModel::trim()
{
    bool changed = false;
    while (m_entries.size() > static_cast<size_t>(m_capacity)) {
        if (!m_visible.isEmpty() && m_visible.constFirst() == m_firstSeq) {
            beginRemoveRows({}, 0, 0);
            m_visible.removeFirst();
            endRemoveRows();
        }
        if (const quint64 id = m_entries.front().statementId; id != 0)
            m_statements.remove(id);
        m_entries.pop_front();
        ++m_firstSeq;
        changed = true;
    }
    if (changed)
        emit countChanged();
}

void LogModel::refilter()
{
    beginResetModel();
    m_visible.clear();
    for (size_t i = 0; i < m_entries.size(); ++i) {
        if (matches(m_entries[i]))
            m_visible.append(m_firstSeq + static_cast<qint64>(i));
    }
    endResetModel();
    emit filterChanged();
    emit countChanged();
}

QString LogModel::sessionName(const QString &sessionId)
{
    auto it = m_sessionNames.constFind(sessionId);
    if (it != m_sessionNames.cend())
        return *it;
    const QString name
        = m_sessions ? m_sessions->info(sessionId).value(u"name"_s).toString() : QString();
    m_sessionNames.insert(sessionId, name);
    return name;
}

} // namespace owl::app
