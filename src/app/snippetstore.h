// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QList>
#include <QObject>
#include <QSqlDatabase>
#include <QVariantList>
#include <QVariantMap>
#include <QtQmlIntegration/qqmlintegration.h>

class QJSEngine;
class QQmlEngine;

namespace owl::app {

// Snippets in owlsql.db (app-store.md §3, decision 224): named SQL to insert into a query tab,
// for one engine or any. All of them are kept in memory (there are tens, not thousands); every
// change is written through. Main thread only.
//   Snippets.all  ->  [{ id, name, body, driverId }], by name
//   const id = Snippets.save({ name, body, driverId });  Snippets.save({ id, name, … });
//   Snippets.remove(id)
class SnippetStore : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Snippets)
    QML_SINGLETON

    Q_PROPERTY(QVariantList all READ all NOTIFY changed FINAL)

public:
    struct Snippet
    {
        QString id;
        QString name;
        QString body;
        QString driverId; // empty: any engine
    };

    // An invalid database keeps snippets in memory only.
    explicit SnippetStore(const QSqlDatabase &database, QObject *parent = nullptr);

    static SnippetStore *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    // By name, case-insensitively.
    QList<Snippet> snippets() const { return m_snippets; }
    // The snippets for an engine: its own and those for any engine.
    QList<Snippet> snippetsFor(const QString &driverId) const;
    QVariantList all() const;

    Q_INVOKABLE QVariantMap get(const QString &id) const;
    // Creates (no id) or updates a snippet; returns its id, "" if the name or body is empty or
    // the write failed.
    Q_INVOKABLE QString save(const QVariantMap &snippet);
    Q_INVOKABLE void remove(const QString &id);
    // `base`, or "base 2", "base 3"… if a snippet already has that name.
    Q_INVOKABLE QString uniqueName(const QString &base) const;
    // A name for a snippet from its SQL: the first words of the first line.
    Q_INVOKABLE static QString nameFor(const QString &body);

signals:
    void changed();

private:
    bool writable() const { return m_db.isValid() && m_db.isOpen(); }
    void load();
    void sort();

    QSqlDatabase m_db;
    QList<Snippet> m_snippets;
};

} // namespace owl::app
