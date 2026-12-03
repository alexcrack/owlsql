// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QSqlDatabase>
#include <QVariantMap>
#include <QtQmlIntegration/qqmlintegration.h>

class QJSEngine;
class QQmlEngine;

namespace owl::app {

// Query tab buffers in owlsql.db (app-store.md §3, decision 087): each scratch query tab's text,
// cursor and session, autosaved by the tab. Main thread only.
//   const id = Buffers.create(sessionId, qsTr("Query 1"));
//   Buffers.load(id).content;  Buffers.save(id, { content, cursorPos });  Buffers.remove(id)
class BufferStore : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Buffers)
    QML_SINGLETON

public:
    // An invalid database keeps buffers in memory only.
    explicit BufferStore(const QSqlDatabase &database, QObject *parent = nullptr);

    static BufferStore *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    // A new empty buffer; returns its id.
    Q_INVOKABLE QString create(const QString &sessionId, const QString &title);
    // { id, title, content, sessionId, database, cursorPos, paramValues (JSON text) }; empty
    // when it doesn't exist.
    Q_INVOKABLE QVariantMap load(const QString &id) const;
    // Updates the given fields: content, title, sessionId, database, cursorPos, paramValues.
    Q_INVOKABLE bool save(const QString &id, const QVariantMap &fields);
    Q_INVOKABLE void remove(const QString &id);
    // "Query N" with the lowest N no buffer uses.
    Q_INVOKABLE QString nextTitle(const QString &base) const;

private:
    QSqlDatabase m_db;
    QHash<QString, QVariantMap> m_memory; // without a database
};

} // namespace owl::app
