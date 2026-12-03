// SPDX-License-Identifier: GPL-3.0-or-later
#include "bufferstore.h"

#include "appcontext.h"

#include <QDateTime>
#include <QJSEngine>
#include <QLoggingCategory>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>

using namespace Qt::StringLiterals;

Q_STATIC_LOGGING_CATEGORY(lcBuffers, "owlsql.buffers")

namespace owl::app {

namespace {

QString now()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

} // namespace

BufferStore::BufferStore(const QSqlDatabase &database, QObject *parent)
    : QObject(parent)
    , m_db(database)
{ }

BufferStore *BufferStore::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    BufferStore *store = AppContext::current()->buffers();
    QJSEngine::setObjectOwnership(store, QJSEngine::CppOwnership);
    return store;
}

QString BufferStore::create(const QString &sessionId, const QString &title)
{
    QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!m_db.isValid() || !m_db.isOpen()) {
        m_memory.insert(id,
                        {{u"id"_s, id},
                         {u"title"_s, title},
                         {u"content"_s, QString()},
                         {u"sessionId"_s, sessionId},
                         {u"database"_s, QString()},
                         {u"cursorPos"_s, 0}});
        return id;
    }
    QSqlQuery q(m_db);
    q.prepare(u"INSERT INTO buffer (id, title, content, session_id, updated_at) "
              u"VALUES (?, ?, '', ?, ?)"_s);
    q.addBindValue(id);
    q.addBindValue(title);
    q.addBindValue(sessionId.isEmpty() ? QVariant() : QVariant(sessionId));
    q.addBindValue(now());
    if (!q.exec()) {
        qCWarning(lcBuffers) << "Cannot create a buffer:" << q.lastError().text();
        return {};
    }
    return id;
}

QVariantMap BufferStore::load(const QString &id) const
{
    if (!m_db.isValid() || !m_db.isOpen())
        return m_memory.value(id);
    QSqlQuery q(m_db);
    q.prepare(
        u"SELECT title, content, session_id, database, cursor_pos FROM buffer WHERE id = ?"_s);
    q.addBindValue(id);
    if (!q.exec() || !q.next())
        return {};
    return {{u"id"_s, id},
            {u"title"_s, q.value(0).toString()},
            {u"content"_s, q.value(1).toString()},
            {u"sessionId"_s, q.value(2).toString()},
            {u"database"_s, q.value(3).toString()},
            {u"cursorPos"_s, q.value(4).toInt()}};
}

bool BufferStore::save(const QString &id, const QVariantMap &fields)
{
    static const QHash<QString, QString> columns{{u"content"_s, u"content"_s},
                                                 {u"title"_s, u"title"_s},
                                                 {u"sessionId"_s, u"session_id"_s},
                                                 {u"database"_s, u"database"_s},
                                                 {u"cursorPos"_s, u"cursor_pos"_s}};
    if (!m_db.isValid() || !m_db.isOpen()) {
        auto it = m_memory.find(id);
        if (it == m_memory.end())
            return false;
        for (auto f = fields.cbegin(); f != fields.cend(); ++f) {
            if (columns.contains(f.key()))
                it->insert(f.key(), f.value());
        }
        return true;
    }
    QStringList sets;
    QVariantList values;
    for (auto f = fields.cbegin(); f != fields.cend(); ++f) {
        const QString column = columns.value(f.key());
        if (column.isEmpty())
            continue;
        sets << column + u" = ?"_s;
        const bool nullable = column == u"session_id" || column == u"database";
        values << (nullable && f.value().toString().isEmpty() ? QVariant() : f.value());
    }
    if (sets.isEmpty())
        return true;
    QSqlQuery q(m_db);
    q.prepare(u"UPDATE buffer SET "_s + sets.join(u", "_s) + u", updated_at = ? WHERE id = ?"_s);
    for (const QVariant &v : std::as_const(values))
        q.addBindValue(v);
    q.addBindValue(now());
    q.addBindValue(id);
    if (!q.exec()) {
        qCWarning(lcBuffers) << "Cannot save buffer" << id << q.lastError().text();
        return false;
    }
    return q.numRowsAffected() > 0;
}

void BufferStore::remove(const QString &id)
{
    if (!m_db.isValid() || !m_db.isOpen()) {
        m_memory.remove(id);
        return;
    }
    QSqlQuery q(m_db);
    q.prepare(u"DELETE FROM buffer WHERE id = ?"_s);
    q.addBindValue(id);
    if (!q.exec())
        qCWarning(lcBuffers) << "Cannot remove buffer" << id << q.lastError().text();
}

QString BufferStore::nextTitle(const QString &base) const
{
    QStringList titles;
    if (!m_db.isValid() || !m_db.isOpen()) {
        for (const QVariantMap &b : m_memory)
            titles << b.value(u"title"_s).toString();
    } else {
        QSqlQuery q(m_db);
        if (q.exec(u"SELECT title FROM buffer"_s)) {
            while (q.next())
                titles << q.value(0).toString();
        }
    }
    for (int n = 1;; ++n) {
        const QString title = u"%1 %2"_s.arg(base).arg(n);
        if (!titles.contains(title))
            return title;
    }
}

} // namespace owl::app
