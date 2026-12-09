// SPDX-License-Identifier: GPL-3.0-or-later
#include "objectsearch.h"

#include "owl/core/connectionworker.h"
#include "session.h"
#include "sessionmanager.h"

#include <algorithm>

namespace owl::app {

ObjectSearch::ObjectSearch(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
{ }

bool ObjectSearch::hasSessions() const
{
    if (!m_sessions)
        return false;
    const QStringList open = m_sessions->openSessions();
    return std::ranges::any_of(open, [this](const QString &id) {
        const Session *session = m_sessions->session(id);
        return session && session->state() == Session::State::Connected;
    });
}

void ObjectSearch::start(const QString &text)
{
    ++m_generation;
    m_text = text;
    m_pending = 0;
    m_answered = false;
    if (!text.trimmed().isEmpty() && m_sessions) {
        const QStringList open = m_sessions->openSessions();
        for (const QString &id : open) {
            Session *session = m_sessions->session(id);
            if (!session || session->state() != Session::State::Connected)
                continue;
            ++m_pending;
            // Answers are posted to the worker, which lives on this thread; the QPointer drops
            // them if the search is gone by then (as CatalogCache does, decision 139).
            QPointer<ObjectSearch> self(this);
            ConnectionWorker *worker = session->metaWorker();
            const quint64 generation = m_generation;
            const QString name = session->info().name;
            worker->runTask([self, worker, generation, id, name, text](IConnection *connection) {
                QList<Hit> hits;
                if (connection) {
                    if (Result<QList<FoundObject>> found
                        = connection->catalog().search(text, PerSession)) {
                        hits.reserve(found->size());
                        for (FoundObject &f : *found)
                            hits.append(
                                {.sessionId = id, .sessionName = name, .object = std::move(f)});
                    }
                }
                QMetaObject::invokeMethod(
                    worker,
                    [self, generation, hits = std::move(hits)]() mutable {
                        if (self)
                            self->deliver(generation, std::move(hits));
                    },
                    Qt::QueuedConnection);
            });
        }
    }
    if (m_pending == 0) { // nothing to ask
        m_hits.clear();
        m_answered = true;
    }
    emit changed();
}

void ObjectSearch::setHits(const QString &text, QList<Hit> hits)
{
    ++m_generation;
    m_text = text;
    m_pending = 0;
    m_answered = true;
    m_hits = std::move(hits);
    emit changed();
}

void ObjectSearch::deliver(quint64 generation, QList<Hit> hits)
{
    if (generation != m_generation)
        return;
    m_pending = qMax(0, m_pending - 1);
    if (!m_answered) {
        m_hits.clear();
        m_answered = true;
    }
    m_hits.append(std::move(hits));
    emit changed();
}

} // namespace owl::app
