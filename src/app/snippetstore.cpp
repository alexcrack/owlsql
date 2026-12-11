// SPDX-License-Identifier: GPL-3.0-or-later
#include "snippetstore.h"

#include "appcontext.h"

#include <QDateTime>
#include <QJSEngine>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>

#include <algorithm>

using namespace Qt::StringLiterals;

Q_STATIC_LOGGING_CATEGORY(lcSnippets, "owlsql.snippets")

namespace owl::app {

namespace {

QString now()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QVariantMap toMap(const SnippetStore::Snippet &s)
{
    return {{u"id"_s, s.id}, {u"name"_s, s.name}, {u"body"_s, s.body}, {u"driverId"_s, s.driverId}};
}

} // namespace

SnippetStore::SnippetStore(const QSqlDatabase &database, QObject *parent)
    : QObject(parent)
    , m_db(database)
{
    load();
}

SnippetStore *SnippetStore::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    SnippetStore *store = AppContext::current()->snippets();
    QJSEngine::setObjectOwnership(store, QJSEngine::CppOwnership);
    return store;
}

void SnippetStore::load()
{
    m_snippets.clear();
    if (!writable())
        return;
    QSqlQuery q(m_db);
    if (!q.exec(u"SELECT id, name, body, driver_id FROM snippet"_s)) {
        qCWarning(lcSnippets) << "Cannot read snippets:" << q.lastError().text();
        return;
    }
    while (q.next()) {
        m_snippets.append({.id = q.value(0).toString(),
                           .name = q.value(1).toString(),
                           .body = q.value(2).toString(),
                           .driverId = q.value(3).toString()});
    }
    sort();
}

void SnippetStore::sort()
{
    // Case ignored first: the locale's order alone is byte order under the C locale ("Locks"
    // before "active").
    std::ranges::stable_sort(m_snippets, [](const Snippet &a, const Snippet &b) {
        if (const int c = a.name.compare(b.name, Qt::CaseInsensitive); c != 0)
            return c < 0;
        return a.name.localeAwareCompare(b.name) < 0;
    });
}

QList<SnippetStore::Snippet> SnippetStore::snippetsFor(const QString &driverId) const
{
    QList<Snippet> list;
    for (const Snippet &s : m_snippets) {
        if (s.driverId.isEmpty() || driverId.isEmpty() || s.driverId == driverId)
            list.append(s);
    }
    return list;
}

QVariantList SnippetStore::all() const
{
    QVariantList list;
    list.reserve(m_snippets.size());
    for (const Snippet &s : m_snippets)
        list.append(toMap(s));
    return list;
}

QVariantMap SnippetStore::get(const QString &id) const
{
    for (const Snippet &s : m_snippets) {
        if (s.id == id)
            return toMap(s);
    }
    return {};
}

QString SnippetStore::save(const QVariantMap &snippet)
{
    Snippet s{.id = snippet.value(u"id"_s).toString(),
              .name = snippet.value(u"name"_s).toString().trimmed(),
              .body = snippet.value(u"body"_s).toString(),
              .driverId = snippet.value(u"driverId"_s).toString()};
    if (s.name.isEmpty() || s.body.trimmed().isEmpty())
        return {};
    const auto existing = std::ranges::find(m_snippets, s.id, &Snippet::id);
    const bool isNew = s.id.isEmpty() || existing == m_snippets.end();
    if (s.id.isEmpty())
        s.id = QUuid::createUuid().toString(QUuid::WithoutBraces);

    if (writable()) {
        QSqlQuery q(m_db);
        const QString stamp = now();
        if (isNew) {
            q.prepare(u"INSERT INTO snippet (id, name, body, driver_id, created_at, updated_at) "
                      u"VALUES (?, ?, ?, ?, ?, ?)"_s);
            q.addBindValue(s.id);
            q.addBindValue(s.name);
            q.addBindValue(s.body);
            q.addBindValue(s.driverId.isEmpty() ? QVariant() : QVariant(s.driverId));
            q.addBindValue(stamp);
            q.addBindValue(stamp);
        } else {
            q.prepare(u"UPDATE snippet SET name = ?, body = ?, driver_id = ?, updated_at = ? "
                      u"WHERE id = ?"_s);
            q.addBindValue(s.name);
            q.addBindValue(s.body);
            q.addBindValue(s.driverId.isEmpty() ? QVariant() : QVariant(s.driverId));
            q.addBindValue(stamp);
            q.addBindValue(s.id);
        }
        if (!q.exec()) {
            qCWarning(lcSnippets) << "Cannot save snippet" << s.name << q.lastError().text();
            return {};
        }
    }
    QString id = s.id;
    if (isNew)
        m_snippets.append(std::move(s));
    else
        *existing = std::move(s);
    sort();
    emit changed();
    return id;
}

void SnippetStore::remove(const QString &id)
{
    const auto it = std::ranges::find(m_snippets, id, &Snippet::id);
    if (it == m_snippets.end())
        return;
    if (writable()) {
        QSqlQuery q(m_db);
        q.prepare(u"DELETE FROM snippet WHERE id = ?"_s);
        q.addBindValue(id);
        if (!q.exec()) {
            qCWarning(lcSnippets) << "Cannot remove snippet" << id << q.lastError().text();
            return;
        }
    }
    m_snippets.erase(it);
    emit changed();
}

QString SnippetStore::uniqueName(const QString &base) const
{
    const auto taken = [this](const QString &name) {
        return std::ranges::any_of(m_snippets, [&name](const Snippet &s) {
            return s.name.compare(name, Qt::CaseInsensitive) == 0;
        });
    };
    if (!taken(base))
        return base;
    for (int n = 2;; ++n) {
        QString name = u"%1 %2"_s.arg(base).arg(n);
        if (!taken(name))
            return name;
    }
}

QString SnippetStore::nameFor(const QString &body)
{
    static const QRegularExpression space(u"\\s+"_s);
    const QStringList lines = body.trimmed().split(u'\n');
    QString line;
    for (const QString &l : lines) {
        const QString t = l.trimmed();
        if (!t.isEmpty() && !t.startsWith(u"--"_s)) {
            line = t;
            break;
        }
        if (line.isEmpty() && t.startsWith(u"--"_s))
            line = t.mid(2).trimmed(); // a leading comment names it if nothing else does
    }
    QStringList words = line.split(space, Qt::SkipEmptyParts);
    if (words.size() > 6)
        words = words.mid(0, 6);
    QString name = words.join(u' ');
    if (name.endsWith(u';'))
        name.chop(1);
    return name.size() > 60 ? name.left(59) + u'…' : name;
}

} // namespace owl::app
