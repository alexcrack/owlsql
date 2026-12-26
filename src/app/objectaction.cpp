// SPDX-License-Identifier: GPL-3.0-or-later
#include "objectaction.h"

#include "appcontext.h"
#include "ddlrun.h"
#include "objecteditor.h"
#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "owl/core/driver.h"
#include "session.h"
#include "sessionmanager.h"

#include <QPointer>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace owl::app {

ObjectAction::ObjectAction(QObject *parent)
    : ObjectAction(AppContext::current()->sessionManager(), parent)
{ }

ObjectAction::ObjectAction(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
{ }

Session *ObjectAction::session() const
{
    return m_sessions && !m_sessionId.isEmpty() ? m_sessions->session(m_sessionId) : nullptr;
}

const IDialect *ObjectAction::dialect() const
{
    const Session *s = session();
    return s && s->driver() ? &s->driver()->dialect() : nullptr;
}

QString ObjectAction::kind() const
{
    return m_path.isRoot() ? QString() : m_path.last().kind;
}

QString ObjectAction::name() const
{
    return m_path.isRoot() ? QString() : m_path.last().name;
}

bool ObjectAction::isRoutine() const
{
    return kind() == kind::Function || kind() == kind::Procedure;
}

bool ObjectAction::isAccount() const
{
    return kind() == kind::Role || kind() == kind::User;
}

bool ObjectAction::canCascade() const
{
    const IDialect *dia = dialect();
    return m_action == u"drop" && !isAccount() && dia && dia->objectEditFeatures().dropCascade;
}

bool ObjectAction::canReassign() const
{
    // PostgreSQL's roles own objects; MySQL's accounts (engines with users) don't.
    const IDialect *dia = dialect();
    return m_action == u"drop" && kind() == kind::Role && dia && dia->objectEditFeatures().roles
        && !dia->objectEditFeatures().users;
}

void ObjectAction::setReassignTo(const QString &role)
{
    if (role == m_reassignTo)
        return;
    m_reassignTo = role;
    replan();
}

void ObjectAction::setDropOwned(bool dropOwned)
{
    if (dropOwned == m_dropOwned)
        return;
    m_dropOwned = dropOwned;
    replan();
}

void ObjectAction::setCascade(bool cascade)
{
    if (cascade == m_cascade)
        return;
    m_cascade = cascade;
    replan();
}

bool ObjectAction::canConcurrently() const
{
    return m_action == u"refresh" && m_view && m_view->withData
        && std::ranges::any_of(m_view->indexes, [](const IndexDef &index) {
               return index.unique && index.predicate.trimmed().isEmpty();
           });
}

void ObjectAction::setConcurrently(bool concurrently)
{
    if (concurrently == m_concurrently)
        return;
    m_concurrently = concurrently;
    replan();
}

void ObjectAction::setValue(const QString &value)
{
    const QString trimmed = value.trimmed();
    if (trimmed == m_value)
        return;
    m_value = trimmed;
    replan();
}

void ObjectAction::setNewName(const QString &name)
{
    const QString trimmed = name.trimmed();
    if (trimmed == m_newName)
        return;
    m_newName = trimmed;
    replan();
}

QString ObjectAction::lockReason() const
{
    const Session *s = session();
    if (m_path.isRoot() || !s)
        return tr("Nothing to change.");
    if (s->state() != Session::State::Connected)
        return tr("Not connected.");
    if (s->info().options.readOnly)
        return tr("The session is read-only.");
    const QString schema = m_path.find(kind::Schema).isEmpty() ? m_path.find(kind::Database)
                                                               : m_path.find(kind::Schema);
    if (isSystemSchema(s->info().driverId, schema))
        return tr("System objects can't be changed.");
    if (isRoutine() && m_action != u"refresh") {
        const IDialect *dia = dialect();
        if (!dia || !dia->objectEditFeatures().routines)
            return tr("Changing functions and procedures is not available for this engine.");
        if (m_loading)
            return kind() == kind::Function ? tr("Reading the function…")
                                            : tr("Reading the procedure…");
        if (!m_loadError.isEmpty())
            return m_loadError;
        return {};
    }
    if (m_action == u"restart") {
        const IDialect *dia = dialect();
        if (kind() != kind::Sequence)
            return tr("Only sequences are restarted.");
        if (!dia || !dia->objectEditFeatures().sequences)
            return tr("Sequences can't be changed on this engine.");
        return {};
    }
    if (isAccount()) {
        const IDialect *dia = dialect();
        const bool user = kind() == kind::User;
        const ObjectEditFeatures f = dia ? dia->objectEditFeatures() : ObjectEditFeatures{};
        if (user ? !f.users : !f.roles)
            return user ? tr("Users can't be changed on this engine.")
                        : tr("Roles can't be changed on this engine.");
        if (m_action != u"drop" && m_action != u"rename")
            return user ? tr("Users are only renamed and dropped.")
                        : tr("Roles are only renamed and dropped.");
        if (m_loading)
            return user ? tr("Reading the user…") : tr("Reading the role…");
        if (!user && m_action == u"rename" && m_accounts.hosts)
            return tr("MySQL and MariaDB can't rename a role.");
        return m_loadError;
    }
    if (kind() == kind::Extension) {
        const IDialect *dia = dialect();
        if (!dia || !dia->objectEditFeatures().extensions)
            return tr("Extensions can't be changed on this engine.");
        if (m_action != u"drop")
            return tr("PostgreSQL can't rename an extension.");
        return {};
    }
    if (m_action == u"rename" || m_action == u"refresh") {
        const IDialect *dia = dialect();
        const ObjectEditFeatures f = dia ? dia->objectEditFeatures() : ObjectEditFeatures{};
        if (m_action == u"rename" && (kind() == kind::Trigger || kind() == kind::Event)) {
            const bool trigger = kind() == kind::Trigger;
            if (trigger ? !f.triggers : !f.events)
                return trigger ? tr("Renaming triggers is not available for this engine.")
                               : tr("Renaming events is not available for this engine.");
            if (m_loading)
                return trigger ? tr("Reading the trigger…") : tr("Reading the event…");
            return m_loadError;
        }
        if (m_action == u"rename" && kind() == kind::Sequence) {
            if (!f.sequences)
                return tr("Renaming sequences is not available for this engine.");
            if (m_loading)
                return tr("Reading the sequence…");
            return m_loadError;
        }
        if (m_action == u"rename" && kind() == kind::Type) {
            if (!f.types)
                return tr("Renaming types is not available for this engine.");
            if (m_loading)
                return tr("Reading the type…");
            return m_loadError;
        }
        if (m_action == u"refresh" && (kind() != kind::MaterializedView || !f.materializedViews))
            return tr("Only materialized views are refreshed.");
        if (kind() == kind::MaterializedView && !f.materializedViews)
            return tr("Materialized views can't be changed on this engine.");
        if (kind() != kind::View && kind() != kind::MaterializedView)
            return tr("Renaming objects of this kind is not available yet.");
        if (!f.views)
            return tr("Renaming views is not available for this engine.");
        if (m_loading)
            return tr("Reading the view…");
        if (!m_loadError.isEmpty())
            return m_loadError;
    }
    return {};
}

void ObjectAction::prepare(const QString &sessionId, const QVariantList &path,
                           const QString &action)
{
    m_sessionId = sessionId;
    m_path = ObjectPath::fromVariant(path);
    m_action = action;
    m_cascade = false;
    m_concurrently = false;
    m_newName = action == u"rename" ? name() : QString();
    m_view.reset();
    m_routine.reset();
    m_trigger.reset();
    m_event.reset();
    m_sequence.reset();
    m_type.reset();
    m_role.reset();
    m_roles.clear();
    m_accounts = {};
    m_definedObjects.clear();
    m_reassignTo.clear();
    m_dropOwned = false;
    m_value.clear();
    m_loadError.clear();
    m_error.clear();
    m_failedStatement.clear();
    m_loading = false;
    ++m_token;
    emit targetChanged();
    const bool read = action == u"rename" || action == u"refresh"
        || ((isRoutine() || isAccount()) && action == u"drop");
    if (read && lockReason().isEmpty()) {
        Session *s = session();
        ConnectionWorker *worker = s->workerFor(m_path.find(kind::Database));
        if (!worker) {
            m_loadError = tr("The database's connection is not available.");
        } else {
            m_loading = true;
            const quint64 token = m_token;
            const ObjectPath target = m_path;
            QPointer<ObjectAction> self(this);
            worker->runTask([self, worker, token, target](IConnection *c) {
                DbError offline;
                offline.message = u"Not connected"_s;
                Read answer{.view = fail(offline),
                            .routine = fail(offline),
                            .trigger = fail(offline),
                            .event = fail(offline),
                            .sequence = fail(offline),
                            .type = fail(offline),
                            .role = fail(offline),
                            .roles = {},
                            .accounts = {},
                            .definedObjects = {}};
                const QString k = target.last().kind;
                if (c && (k == kind::Function || k == kind::Procedure))
                    answer.routine = c->catalog().routine(target);
                else if (c && k == kind::Trigger)
                    answer.trigger = c->catalog().trigger(target);
                else if (c && k == kind::Event)
                    answer.event = c->catalog().event(target);
                else if (c && k == kind::Sequence)
                    answer.sequence = c->catalog().sequence(target);
                else if (c && k == kind::Type)
                    answer.type = c->catalog().type(target);
                else if (c && (k == kind::Role || k == kind::User)) {
                    answer.role = c->catalog().role(target);
                    if (Result<EditChoices> choices = c->catalog().editChoices(target); choices) {
                        answer.roles = choices->roles;
                        answer.accounts = choices->accounts;
                    }
                    // MySQL: what runs as the account (PostgreSQL lists nothing).
                    if (Result<QList<DependencyDef>> used = c->catalog().dependencies(target);
                        used) {
                        for (const DependencyDef &d : *used) {
                            const ObjectPath &p = d.object.path;
                            answer.definedObjects << u"%1.%2 (%3)"_s.arg(
                                p.find(kind::Database), p.last().name, p.last().kind);
                        }
                    }
                } else if (c)
                    answer.view = c->catalog().view(target);
                QMetaObject::invokeMethod(
                    worker,
                    [self, token, answer = std::move(answer)] {
                        if (self)
                            self->loaded(token, answer);
                    },
                    Qt::QueuedConnection);
            });
        }
    }
    emit stateChanged();
    replan();
}

void ObjectAction::loaded(quint64 token, const Read &read)
{
    if (token != m_token)
        return;
    m_loading = false;
    if (isRoutine()) {
        if (read.routine)
            m_routine = *read.routine;
        else
            m_loadError = read.routine.error().toString();
    } else if (kind() == kind::Trigger) {
        if (read.trigger)
            m_trigger = *read.trigger;
        else
            m_loadError = read.trigger.error().toString();
    } else if (kind() == kind::Event) {
        if (read.event)
            m_event = *read.event;
        else
            m_loadError = read.event.error().toString();
    } else if (kind() == kind::Sequence) {
        if (read.sequence)
            m_sequence = *read.sequence;
        else
            m_loadError = read.sequence.error().toString();
    } else if (kind() == kind::Type) {
        if (read.type)
            m_type = *read.type;
        else
            m_loadError = read.type.error().toString();
    } else if (isAccount()) {
        if (read.role)
            m_role = *read.role;
        else
            m_loadError = read.role.error().toString();
        m_accounts = read.accounts;
        m_definedObjects = read.definedObjects;
        // What its objects can go to: another role, not a predefined one.
        for (const QString &role : read.roles) {
            if (role != name() && !role.startsWith(u"pg_"_s))
                m_roles << role;
        }
    } else if (read.view) {
        m_view = *read.view;
    } else {
        m_loadError = read.view.error().toString();
    }
    emit stateChanged();
    replan();
}

void ObjectAction::replan()
{
    m_plan.reset();
    const IDialect *dia = dialect();
    if (dia && lockReason().isEmpty() && isRoutine()) {
        if (m_action == u"drop" && m_routine) {
            m_plan = dia->dropRoutine(*m_routine, m_cascade);
        } else if (m_action == u"rename" && m_routine && !m_newName.isEmpty()
                   && m_newName != m_routine->name) {
            RoutineChange change;
            change.before = *m_routine;
            change.after = *m_routine;
            change.after.name = m_newName;
            m_plan = dia->routineChanges(change);
        }
    } else if (dia && lockReason().isEmpty() && isAccount()) {
        const bool user = kind() == kind::User;
        if (m_action == u"drop" && m_role) {
            m_plan = dia->dropRole(*m_role, user, m_accounts, m_reassignTo, m_dropOwned);
        } else if (m_action == u"rename" && m_role && !m_newName.isEmpty()
                   && m_newName != accountName(*m_role)) {
            RoleChange change;
            change.before = *m_role;
            change.after = *m_role;
            change.user = user;
            change.features = m_accounts;
            // A MySQL account is renamed as name@host (its host can change too).
            if (user ? m_accounts.hosts : m_accounts.roleHosts) {
                const auto [newName, newHost] = splitAccountName(m_newName);
                change.after.name = newName;
                change.after.host = newHost;
            } else {
                change.after.name = m_newName;
            }
            m_plan = dia->roleChanges(change);
        }
    } else if (dia && lockReason().isEmpty()) {
        if (m_action == u"drop") {
            m_plan = dia->dropObject(m_path, m_cascade);
        } else if (m_action == u"rename" && m_trigger && !m_newName.isEmpty()
                   && m_newName != m_trigger->name) {
            TriggerChange change;
            change.before = *m_trigger;
            change.after = *m_trigger;
            change.after.name = m_newName;
            m_plan = dia->triggerChanges(change);
        } else if (m_action == u"rename" && m_event && !m_newName.isEmpty()
                   && m_newName != m_event->name) {
            EventChange change;
            change.before = *m_event;
            change.after = *m_event;
            change.after.name = m_newName;
            m_plan = dia->eventChanges(change);
        } else if (m_action == u"rename" && m_sequence && !m_newName.isEmpty()
                   && m_newName != m_sequence->name) {
            SequenceChange change;
            change.before = *m_sequence;
            change.after = *m_sequence;
            change.after.name = m_newName;
            m_plan = dia->sequenceChanges(change);
        } else if (m_action == u"rename" && m_type && !m_newName.isEmpty()
                   && m_newName != m_type->name) {
            TypeChange change;
            change.before = *m_type;
            change.after = *m_type;
            change.after.name = m_newName;
            m_plan = dia->typeChanges(change);
        } else if (m_action == u"restart") {
            m_plan = dia->restartSequence(m_path, m_value);
        } else if (m_action == u"refresh" && m_view) {
            m_plan = dia->refreshMaterializedView(m_path, m_concurrently && canConcurrently());
        } else if (m_action == u"rename" && m_view && !m_newName.isEmpty()
                   && m_newName != m_view->name) {
            ViewChange change;
            change.before = *m_view;
            change.after = *m_view;
            change.after.name = m_newName;
            m_plan = dia->viewChanges(change);
        }
    }
    emit planChanged();
}

QStringList ObjectAction::statements() const
{
    QStringList out;
    if (m_plan && m_plan->has_value()) {
        for (const DdlStep &step : (*m_plan)->steps)
            out << step.shown();
    }
    return out;
}

QString ObjectAction::previewError() const
{
    return m_plan && !m_plan->has_value() ? m_plan->error().message : QString();
}

QStringList ObjectAction::destructive() const
{
    QStringList out;
    if (m_plan && m_plan->has_value()) {
        for (const DdlStep &step : (*m_plan)->steps) {
            if (step.destructive)
                out << step.note;
        }
    }
    return out;
}

bool ObjectAction::isTransactional() const
{
    return m_plan && m_plan->has_value() && (*m_plan)->transactional;
}

void ObjectAction::run()
{
    Session *s = session();
    if (m_running || !s || !m_plan || !m_plan->has_value() || !lockReason().isEmpty())
        return;
    ObjectPath newPath = m_path;
    if (m_action == u"rename") {
        newPath.parts.last().name = m_newName;
        // ALTER … RENAME TO keeps a PostgreSQL function's, trigger's, sequence's or type's OID.
        const IDialect *dia = dialect();
        const ObjectEditFeatures f = dia ? dia->objectEditFeatures() : ObjectEditFeatures{};
        const bool keeps = (isRoutine() && f.routineRename)
            || (kind() == kind::Trigger && f.triggerRename) || kind() == kind::Sequence
            || kind() == kind::Type || isAccount();
        if (!keeps)
            newPath.parts.last().oid.clear();
    }
    const bool started = runDdlPlan(s, m_path.find(kind::Database), **m_plan, this,
                                    [this, newPath](const QString &error, const QString &failed) {
                                        finished(error, failed, newPath);
                                    });
    if (!started)
        return;
    m_running = true;
    m_error.clear();
    m_failedStatement.clear();
    emit stateChanged();
}

void ObjectAction::finished(const QString &error, const QString &failedSql,
                            const ObjectPath &newPath)
{
    m_running = false;
    m_error = error;
    m_failedStatement = error.isEmpty() ? QString() : failedSql;
    emit stateChanged();
    if (!error.isEmpty())
        return;
    // The parent group lists the object again (gone, or under its new name).
    Session *s = session();
    CatalogCache *cache = s ? s->catalogFor(m_path.find(kind::Database)) : nullptr;
    if (cache && !m_path.parent().isRoot())
        cache->invalidate(m_path.parent());
    emit done(newPath.toVariant());
}

} // namespace owl::app
