// SPDX-License-Identifier: GPL-3.0-or-later
#include "objecteditor.h"

#include "appcontext.h"
#include "ddlrun.h"
#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "owl/core/driver.h"
#include "session.h"
#include "sessionmanager.h"

#include <QPointer>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

QVariantMap viewMap(const ViewDef &v)
{
    return {{u"schema"_s, v.schema},
            {u"name"_s, v.name},
            {u"kind"_s, v.kind},
            {u"query"_s, v.query},
            {u"columnNames"_s, v.columnNames},
            {u"comment"_s, v.comment},
            {u"checkOption"_s, v.checkOption},
            {u"securityBarrier"_s, v.securityBarrier},
            {u"securityInvoker"_s, v.securityInvoker},
            {u"algorithm"_s, v.algorithm},
            {u"definer"_s, v.definer},
            {u"sqlSecurity"_s, v.sqlSecurity}};
}

// Schemas and databases whose objects belong to the server.
bool isSystemSchema(const QString &driverId, const QString &schema)
{
    if (driverId == u"postgres")
        return schema == u"pg_catalog" || schema == u"information_schema";
    if (driverId == u"mysql")
        return QStringList{u"mysql"_s, u"sys"_s, u"performance_schema"_s, u"information_schema"_s}
            .contains(schema.toLower());
    return false;
}

QString statementText(const QStringList &statements)
{
    QString out;
    for (const QString &sql : statements)
        out += sql + u";\n\n"_s;
    return out.chopped(qMin<qsizetype>(out.size(), 1));
}

} // namespace

ObjectEditor::ObjectEditor(QObject *parent)
    : ObjectEditor(AppContext::current()->sessionManager(), parent)
{ }

ObjectEditor::ObjectEditor(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
{
    if (m_sessions)
        connect(m_sessions, &SessionManager::sessionStateChanged, this,
                &ObjectEditor::sessionStateChanged);
}

ObjectEditor::~ObjectEditor()
{
    QObject::disconnect(m_invalidated);
}

void ObjectEditor::setSessionId(const QString &id)
{
    if (id == m_sessionId)
        return;
    m_sessionId = id;
    emit targetChanged();
    emit stateChanged(); // connected
    if (m_complete)
        start();
}

void ObjectEditor::setPath(const QVariantList &path)
{
    const ObjectPath p = ObjectPath::fromVariant(path);
    if (p == m_path)
        return;
    m_path = p;
    m_before.reset();
    emit targetChanged();
    if (m_complete)
        start();
}

void ObjectEditor::componentComplete()
{
    m_complete = true;
    start();
}

Session *ObjectEditor::session() const
{
    return m_sessions && !m_sessionId.isEmpty() ? m_sessions->session(m_sessionId) : nullptr;
}

const IDialect *ObjectEditor::dialect() const
{
    const Session *s = session();
    return s && s->driver() ? &s->driver()->dialect() : nullptr;
}

QString ObjectEditor::kind() const
{
    return m_path.isRoot() ? QString() : m_path.last().kind;
}

bool ObjectEditor::isCreating() const
{
    return !m_path.isRoot() && m_path.last().name.isEmpty();
}

QString ObjectEditor::driverId() const
{
    const Session *s = session();
    return s ? s->info().driverId : QString();
}

bool ObjectEditor::isConnected() const
{
    const Session *s = session();
    return s && s->state() == Session::State::Connected;
}

void ObjectEditor::setLoading(bool loading)
{
    if (loading == m_loading)
        return;
    m_loading = loading;
    emit stateChanged();
}

void ObjectEditor::setError(const QString &message)
{
    if (message == m_error)
        return;
    m_error = message;
    emit stateChanged();
}

void ObjectEditor::sessionStateChanged(const QString &sessionId)
{
    if (sessionId != m_sessionId)
        return;
    emit stateChanged(); // connected
    emit editsChanged(); // lockReason
    const Session *s = session();
    if (s && s->state() == Session::State::Connected) {
        if (!m_before || !m_error.isEmpty())
            start(); // (re)connected
    } else {
        // What is shown stays, marked disconnected; an answer still on its way doesn't count.
        QObject::disconnect(m_invalidated);
        ++m_token;
        setLoading(false);
    }
}

// The catalog dropping this object (F5 in the tree, DDL run anywhere on the session) reloads it,
// unless edits are staged: they stay until applied or discarded.
void ObjectEditor::watch()
{
    QObject::disconnect(m_invalidated);
    Session *s = session();
    CatalogCache *cache = s ? s->catalogFor(m_path.find(kind::Database)) : nullptr;
    if (!cache)
        return;
    m_invalidated
        = connect(cache, &CatalogCache::invalidated, this, [this](const ObjectPath &path) {
              if (m_path.startsWith(path) && changeCount() == 0 && !m_applying)
                  start();
          });
}

void ObjectEditor::start()
{
    Session *s = session();
    if (m_path.isRoot() || !s || s->state() != Session::State::Connected) {
        setLoading(false);
        return;
    }
    if (kind() != kind::View && kind() != kind::MaterializedView) {
        setError(tr("Objects of this kind can't be opened here yet."));
        return;
    }
    watch();
    if (isCreating()) {
        // Nothing to read: an empty view in the schema (or database) the path names. Staged
        // edits survive a reconnect.
        setLoading(false);
        setError({});
        if (!m_before) {
            ViewDef def;
            def.kind = kind();
            def.schema = m_path.find(kind::Schema);
            if (def.schema.isEmpty())
                def.schema = m_path.find(kind::Database);
            m_before = def;
            m_after = def;
            m_createText.clear();
            m_ddlError.clear();
            emit definitionChanged();
            editsUpdated();
        }
        return;
    }
    ConnectionWorker *worker = s->workerFor(m_path.find(kind::Database));
    if (!worker) {
        setError(tr("The database's connection is not available."));
        return;
    }
    setError({});
    setLoading(true);
    const quint64 token = ++m_token;
    const ObjectPath path = m_path;
    QPointer<ObjectEditor> self(this);
    worker->runTask([self, worker, token, path](IConnection *c) {
        Result<ViewDef> view = fail(DbError::Category::Other, u"Not connected"_s);
        Result<QString> ddl = fail(DbError::Category::Other, u"Not connected"_s);
        if (c) {
            view = c->catalog().view(path);
            ddl = c->catalog().ddl(path);
        }
        QMetaObject::invokeMethod(
            worker,
            [self, token, view = std::move(view), ddl = std::move(ddl)] {
                if (self)
                    self->loaded(token, view, ddl);
            },
            Qt::QueuedConnection);
    });
}

void ObjectEditor::loaded(quint64 token, const Result<ViewDef> &view, const Result<QString> &ddl)
{
    if (token != m_token)
        return;
    setLoading(false);
    if (!view) {
        setError(view.error().toString());
        return;
    }
    m_before = *view;
    m_after = *view;
    m_recreate = false;
    m_handEdited = false;
    m_handText.clear();
    m_createText = ddl ? *ddl : QString();
    m_ddlError = ddl ? QString() : ddl.error().toString();
    emit definitionChanged();
    editsUpdated();
}

void ObjectEditor::reload()
{
    if (m_applying)
        return;
    m_recreate = false;
    m_handEdited = false;
    m_handText.clear();
    if (isCreating()) {
        m_before.reset();
        start();
        return;
    }
    if (m_before)
        m_after = *m_before;
    editsUpdated();
    start();
}

QVariantMap ObjectEditor::features() const
{
    const IDialect *dia = dialect();
    const ObjectEditFeatures f = dia ? dia->objectEditFeatures() : ObjectEditFeatures{};
    return {{u"dropCascade"_s, f.dropCascade},
            {u"views"_s, f.views},
            {u"viewComments"_s, f.viewComments},
            {u"checkOption"_s, f.checkOption},
            {u"securityBarrier"_s, f.securityBarrier},
            {u"securityInvoker"_s, f.securityInvoker},
            {u"algorithm"_s, f.algorithm},
            {u"definer"_s, f.definer},
            {u"replaceView"_s, f.replaceView}};
}

QVariantMap ObjectEditor::original() const
{
    return m_before ? viewMap(*m_before) : QVariantMap();
}

QVariantMap ObjectEditor::values() const
{
    return m_before ? viewMap(m_after) : QVariantMap();
}

QStringList ObjectEditor::changed() const
{
    QStringList out;
    if (!m_before)
        return out;
    const QVariantMap was = viewMap(*m_before);
    const QVariantMap now = viewMap(m_after);
    for (auto it = now.cbegin(); it != now.cend(); ++it) {
        if (it.value() != was.value(it.key()))
            out << it.key();
    }
    if (m_recreate)
        out << u"recreate"_s;
    return out;
}

void ObjectEditor::setRecreate(bool recreate)
{
    if (recreate == m_recreate || isCreating() || m_handEdited || !lockReason().isEmpty())
        return;
    m_recreate = recreate;
    editsUpdated();
}

QVariantList ObjectEditor::columns() const
{
    QVariantList out;
    if (!m_before)
        return out;
    for (const ColumnDef &c : m_before->columns)
        out << QVariantMap{{u"name"_s, c.name}, {u"type"_s, c.type}, {u"nullable"_s, c.nullable}};
    return out;
}

QString ObjectEditor::lockReason() const
{
    if (!m_before)
        return tr("The definition is not loaded.");
    const Session *s = session();
    if (!s || s->state() != Session::State::Connected)
        return tr("Not connected.");
    if (s->info().options.readOnly)
        return tr("The session is read-only.");
    const IDialect *dia = dialect();
    if (!dia || !dia->objectEditFeatures().views)
        return tr("Editing views is not available for this engine.");
    if (m_before->kind == kind::MaterializedView)
        return tr("Editing materialized views is not available yet.");
    if (isSystemSchema(driverId(), m_before->schema))
        return tr("System views can't be changed.");
    return {};
}

bool ObjectEditor::set(const QString &field, const QVariant &value)
{
    if (!m_before || m_applying || m_handEdited || !lockReason().isEmpty())
        return false;
    const IDialect *dia = dialect();
    const ObjectEditFeatures f = dia ? dia->objectEditFeatures() : ObjectEditFeatures{};
    ViewDef &v = m_after;
    if (field == u"name")
        v.name = value.toString().trimmed();
    else if (field == u"query")
        v.query = value.toString();
    else if (field == u"columnNames")
        v.columnNames = value.toStringList();
    else if (field == u"comment" && f.viewComments)
        v.comment = value.toString();
    else if (field == u"checkOption" && f.checkOption)
        v.checkOption = value.toString().toUpper();
    else if (field == u"securityBarrier" && f.securityBarrier)
        v.securityBarrier = value.toBool();
    else if (field == u"securityInvoker" && f.securityInvoker)
        v.securityInvoker = value.toBool();
    else if (field == u"algorithm" && f.algorithm)
        v.algorithm = value.toString().toUpper();
    else if (field == u"definer" && f.definer)
        v.definer = value.toString().trimmed();
    else if (field == u"sqlSecurity" && f.definer)
        v.sqlSecurity = value.toString().toUpper();
    else
        return false;
    editsUpdated();
    return true;
}

ViewChange ObjectEditor::viewChange() const
{
    ViewChange change;
    if (m_before)
        change.before = *m_before;
    change.after = m_after;
    change.recreate = m_recreate;
    return change;
}

int ObjectEditor::changeCount() const
{
    if (m_handEdited)
        return 1;
    return static_cast<int>(changed().size());
}

QStringList ObjectEditor::statements() const
{
    if (m_handEdited) {
        const IDialect *dia = dialect();
        QStringList out;
        if (dia) {
            for (const DdlStep &step : scriptPlan(*dia, m_handText, false).steps)
                out << step.sql;
        }
        return out;
    }
    QStringList out;
    if (m_plan && m_plan->has_value()) {
        for (const DdlStep &step : (*m_plan)->steps)
            out << step.sql;
    }
    return out;
}

QString ObjectEditor::previewError() const
{
    if (m_handEdited || !m_plan || m_plan->has_value() || changeCount() == 0)
        return {};
    return m_plan->error().message;
}

QStringList ObjectEditor::destructive() const
{
    QStringList out;
    if (m_handEdited || !m_plan || !m_plan->has_value())
        return out;
    for (const DdlStep &step : (*m_plan)->steps) {
        if (step.destructive)
            out << step.note;
    }
    return out;
}

bool ObjectEditor::isTransactional() const
{
    if (m_handEdited) {
        const Session *s = session();
        return s && s->driver() && s->driver()->capabilities().has(Capability::TransactionalDdl);
    }
    return m_plan && m_plan->has_value() && (*m_plan)->transactional;
}

QString ObjectEditor::ddl() const
{
    if (m_handEdited)
        return m_handText;
    const QStringList steps = statements();
    if (!steps.isEmpty())
        return statementText(steps);
    return m_createText;
}

void ObjectEditor::setDdl(const QString &text)
{
    if (!m_before || m_applying || !lockReason().isEmpty())
        return;
    if (!m_handEdited && text == ddl())
        return;
    if (m_handEdited && text == m_handText)
        return;
    m_handEdited = true;
    m_handText = text;
    emit editsChanged();
}

void ObjectEditor::backToForm()
{
    if (!m_handEdited)
        return;
    m_handEdited = false;
    m_handText.clear();
    emit editsChanged();
}

void ObjectEditor::discard()
{
    if (m_applying)
        return;
    if (m_before)
        m_after = *m_before;
    m_recreate = false;
    m_handEdited = false;
    m_handText.clear();
    editsUpdated();
}

void ObjectEditor::editsUpdated()
{
    const IDialect *dia = dialect();
    m_plan.reset();
    if (m_before && dia && !changed().isEmpty())
        m_plan = dia->viewChanges(viewChange());
    emit editsChanged();
}

void ObjectEditor::apply()
{
    Session *s = session();
    const IDialect *dia = dialect();
    if (m_applying || !s || !dia || !m_before || !lockReason().isEmpty())
        return;
    DdlPlan plan;
    if (m_handEdited) {
        plan = scriptPlan(*dia, m_handText,
                          s->driver()->capabilities().has(Capability::TransactionalDdl));
    } else if (m_plan && m_plan->has_value()) {
        plan = **m_plan;
    }
    if (plan.steps.isEmpty())
        return;
    // A rename or a create moves the tab to the new name; a hand-typed script keeps the path
    // (its names aren't read back).
    ObjectPath newPath = m_path;
    if (!m_handEdited && !newPath.isRoot() && m_after.name != m_before->name) {
        newPath.parts.last().name = m_after.name;
        newPath.parts.last().oid.clear();
    }
    const bool started = runDdlPlan(s, m_path.find(kind::Database), plan, this,
                                    [this, newPath](const QString &error, const QString &failed) {
                                        applyFinished(error, failed, newPath);
                                    });
    if (!started)
        return;
    m_applying = true;
    m_applyError.clear();
    m_failedStatement.clear();
    emit applyStateChanged();
}

void ObjectEditor::applyFinished(const QString &error, const QString &failedSql,
                                 const ObjectPath &newPath)
{
    m_applying = false;
    if (!error.isEmpty()) {
        m_applyError = error;
        m_failedStatement = failedSql;
        emit applyStateChanged();
        return;
    }
    m_applyError.clear();
    m_failedStatement.clear();
    emit applyStateChanged();
    const ObjectPath parent = m_path.parent();
    if (newPath != m_path) {
        m_path = newPath;
        emit targetChanged();
    }
    // What was applied stands until the reload brings the server's own definition.
    if (!m_handEdited || !m_before)
        m_before = m_after;
    else
        m_after = *m_before;
    m_recreate = false;
    m_handEdited = false;
    m_handText.clear();
    editsUpdated();
    // The parent covers both names: the tree lists the object again, and this tab reloads.
    Session *s = session();
    CatalogCache *cache = s ? s->catalogFor(m_path.find(kind::Database)) : nullptr;
    if (cache && !parent.isRoot())
        cache->invalidate(parent);
    else
        start();
    emit applied(m_path.toVariant());
}

} // namespace owl::app
