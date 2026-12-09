// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"

#include <QObject>
#include <QPointer>

namespace owl::app {

class SessionManager;

// Finds tables and views by name in every connected session for the command palette (decision
// 221): ICatalog::search() runs on each session's catalog connection, and results come back as
// sessions answer. A newer start() drops the answers to older ones; the older hits stay until the
// first answer replaces them, so the list doesn't blink while typing. Main thread only.
class ObjectSearch : public QObject
{
    Q_OBJECT

public:
    struct Hit
    {
        QString sessionId;
        QString sessionName;
        FoundObject object;
    };

    static constexpr int PerSession = 50;

    // `sessions` may be null (tests): nothing is searched.
    explicit ObjectSearch(SessionManager *sessions, QObject *parent = nullptr);

    // Searches for `text` (empty: forgets the results).
    void start(const QString &text);
    QString text() const { return m_text; }
    const QList<Hit> &hits() const { return m_hits; }
    // Sessions still to answer.
    bool isBusy() const { return m_pending > 0; }
    // Hits found some other way (tests): replaces the current ones as an answer would.
    void setHits(const QString &text, QList<Hit> hits);
    // Whether any session is connected (anything to search in).
    bool hasSessions() const;

signals:
    // Hits or busy changed.
    void changed();

private:
    void deliver(quint64 generation, QList<Hit> hits);

    QPointer<SessionManager> m_sessions;
    QString m_text;
    QList<Hit> m_hits;
    int m_pending = 0;
    quint64 m_generation = 0;
    bool m_answered = true; // a session answered the current search (earlier hits replaced)
};

} // namespace owl::app
