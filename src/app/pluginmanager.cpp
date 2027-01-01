// SPDX-License-Identifier: GPL-3.0-or-later
#include "pluginmanager.h"

#include "appcontext.h"
#include "commandregistry.h"
#include "historystore.h"
#include "owl/core/connectionworker.h"
#include "owl/core/queryjob.h"
#include "owl/core/version.h"
#include "owl/plugin/featureplugin.h"
#include "queryrunner.h"
#include "session.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "settings.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJSEngine>
#include <QJsonObject>
#include <QKeySequence>
#include <QLibrary>
#include <QLoggingCategory>
#include <QPluginLoader>
#include <QRegularExpression>

#include <limits>
#include <ranges>

namespace owl::app {

using namespace Qt::StringLiterals;

Q_STATIC_LOGGING_CATEGORY(lcPlugins, "owlsql.plugins")

using plugin::ConnectionRequest;
using plugin::IFeaturePlugin;
using plugin::IPluginHost;
using plugin::ObjectAction;
using plugin::PluginCommand;
using plugin::PluginSetting;
using plugin::QueryRequest;
using plugin::QueryResult;
using plugin::QueryTabInfo;
using plugin::ResultTab;
using plugin::SessionSummary;
using plugin::TabKind;
using plugin::WorkspaceTab;

namespace {
constexpr int NoPreviewLimit = std::numeric_limits<int>::max() / 2;

DbError hostError(DbError::Category category, const QString &message)
{
    DbError error;
    error.category = category;
    error.message = message;
    return error;
}

// A plugin's tab icon if the app bundles it (resources/icons/tabler), else the puzzle piece.
QString bundledIcon(const QString &name)
{
    return QFile::exists(u":/owlsql/icons/tabler/%1.svg"_s.arg(name)) ? name : u"puzzle"_s;
}

} // namespace

struct PluginManager::Query
{
    QString pluginId;
    QueryRequest request;
    QDateTime startedAt;
    QElapsedTimer timer;
    QueryResult result;
    QPointer<QueryJob> job;
    bool awaitingGuard = false;
};

// One plugin's view of OwlSql. Commands are kept until initialize() succeeds, so a plugin that
// fails leaves none behind; settings are added at once, for setting() during initialize().
class PluginHost final : public IPluginHost
{
public:
    PluginHost(PluginManager *manager, QString id)
        : m_manager(manager)
        , m_id(std::move(id))
    { }

    QString pluginId() const override { return m_id; }
    QString appVersion() const override { return core::versionString(); }

    bool addCommand(const PluginCommand &command) override
    {
        const bool taken = m_manager->m_registry->contains(command.id)
            || std::ranges::any_of(m_pending,
                                   [&](const PluginCommand &c) { return c.id == command.id; });
        if (!command.id.startsWith(m_id + u'.') || command.id.size() <= m_id.size() + 1 || taken
            || !command.run) {
            qCWarning(lcPlugins) << m_id << "can't add command" << command.id
                                 << "(outside its prefix, taken, or without a handler)";
            return false;
        }
        if (m_committed)
            commit(command);
        else
            m_pending.append(command);
        return true;
    }

    bool addSetting(const PluginSetting &setting) override
    {
        const int type = setting.defaultValue.metaType().id();
        if (setting.key.isEmpty()
            || (type != QMetaType::Bool && type != QMetaType::Int && type != QMetaType::QString)
            || !m_manager->m_settings->addKey(
                {.name = prefixed(setting.key),
                 .type = static_cast<QMetaType::Type>(type),
                 .defaultValue = setting.defaultValue,
                 .allowed = {},
                 .description = setting.description,
                 .label = setting.label.isEmpty() ? setting.key : setting.label,
                 .section = QStringLiteral("plugins"),
                 .choiceLabels = {},
                 .minimum = 0,
                 .maximum = 0})) {
            qCWarning(lcPlugins) << m_id << "can't add setting" << setting.key
                                 << "(taken, or not a bool, int or string)";
            return false;
        }
        return true;
    }

    QVariant setting(const QString &key) const override
    {
        return m_manager->m_settings->value(prefixed(key));
    }

    bool setSetting(const QString &key, const QVariant &value) override
    {
        return m_manager->m_settings->setValue(prefixed(key), value);
    }

    void showMessage(const QString &title, const QString &text) override
    {
        emit m_manager->messageRequested(title, text);
    }

    QueryTabInfo currentQueryTab() const override { return m_manager->queryTabInfo(); }
    quint64 runQuery(const QueryRequest &request) override
    {
        return m_manager->runQuery(m_id, request);
    }
    void cancelQuery(quint64 id) override { m_manager->cancelQuery(id); }
    bool addResultTab(const QString &tabId, const ResultTab &tab) override
    {
        return m_manager->addResultTab(tabId, tab);
    }

    QList<SessionSummary> sessions() const override { return m_manager->sessionSummaries(); }
    void onSessionsChanged(std::function<void()> changed) override
    {
        if (changed)
            m_manager->m_sessionWatchers.append(std::move(changed));
    }
    quint64 openConnection(const ConnectionRequest &request) override
    {
        return m_manager->openConnection(m_id, request);
    }
    void closeConnection(quint64 connection) override
    {
        if (m_manager->m_connections.value(connection).pluginId == m_id)
            m_manager->closeConnection(connection);
    }
    void readChildren(quint64 connection, const ObjectPath &path,
                      std::function<void(const Result<QList<ObjectNode>> &)> done) override
    {
        m_manager->readCatalog<QList<ObjectNode>>(
            connection, [path](ICatalog &catalog) { return catalog.children(path); },
            std::move(done));
    }
    bool addTabKind(const TabKind &kind) override { return m_manager->addTabKind(m_id, kind); }
    bool openTab(const QString &kind, const QString &state, const QString &key) override
    {
        return m_manager->openTab(m_id, kind, state, key);
    }
    bool openQueryTab(const QString &sessionId, const QString &database,
                      const QString &sql) override
    {
        return m_manager->openQueryTab(sessionId, database, sql);
    }
    bool addObjectAction(const ObjectAction &action) override
    {
        return m_manager->addObjectAction(m_id, action);
    }

    void readTables(quint64 connection, const ObjectPath &container,
                    std::function<void(const Result<QList<TableDef>> &)> done) override
    {
        m_manager->readCatalog<QList<TableDef>>(
            connection, [container](ICatalog &catalog) { return catalog.tables(container); },
            std::move(done));
    }

    // After a successful initialize(): the commands go to the registry.
    void commitCommands()
    {
        m_committed = true;
        for (const PluginCommand &command : std::as_const(m_pending))
            commit(command);
        m_pending.clear();
    }

private:
    QString prefixed(const QString &key) const { return m_id + u'.' + key; }

    void commit(const PluginCommand &command)
    {
        m_manager->m_registry->addCommand({.id = command.id,
                                           .title = command.title,
                                           .category = command.category,
                                           .defaultShortcut = QKeySequence::fromString(
                                               command.defaultShortcut, QKeySequence::PortableText),
                                           .localShortcut = {}});
        m_manager->m_handlers.insert(command.id, command.run);
        m_manager->m_commandIds.append(command.id);
    }

    PluginManager *m_manager;
    QString m_id;
    QList<PluginCommand> m_pending;
    bool m_committed = false;
};

PluginManager::PluginManager(CommandRegistry *commands, Settings *settings, SessionStore *store,
                             SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_registry(commands)
    , m_settings(settings)
    , m_store(store)
    , m_sessions(sessions)
{
    connect(m_registry, &CommandRegistry::triggered, this, &PluginManager::run);
    if (m_store)
        connect(m_store, &SessionStore::changed, this, &PluginManager::notifySessionsChanged);
    if (m_sessions) {
        connect(m_sessions, &SessionManager::sessionStateChanged, this,
                [this](const QString &sessionId) {
                    updateConnections(sessionId);
                    notifySessionsChanged();
                });
        connect(m_sessions, &SessionManager::sessionFailed, this,
                [this](const QString &sessionId) { updateConnections(sessionId); });
    }
}

PluginManager::~PluginManager()
{
    shutdown();
}

PluginManager *PluginManager::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    PluginManager *plugins = AppContext::current()->plugins();
    QJSEngine::setObjectOwnership(plugins, QJSEngine::CppOwnership);
    return plugins;
}

void PluginManager::load(const QStringList &directories)
{
    m_directories << directories;
    for (const QString &directory : directories) {
        const QDir dir(directory);
        const QStringList files = dir.entryList(QDir::Files, QDir::Name);
        for (const QString &file : files) {
            const QString path = dir.absoluteFilePath(file);
            if (QLibrary::isLibrary(path))
                loadFile(path);
        }
    }
    for (const QString &problem : std::as_const(m_problems))
        qCWarning(lcPlugins).noquote() << problem;
    emit pluginsChanged();
}

void PluginManager::loadFile(const QString &path)
{
    const QString file = QFileInfo(path).fileName();
    // The metadata first: a plugin built for another API is never loaded.
    auto *loader = new QPluginLoader(path, this);
    const QJsonObject meta = loader->metaData();
    if (meta.value(QLatin1String("IID")).toString() != QLatin1String(OWL_FEATURE_PLUGIN_IID)) {
        delete loader;
        return; // not a feature plugin
    }
    const QJsonObject info = meta.value(QLatin1String("MetaData")).toObject();
    const int api = info.value(QLatin1String("pluginApi")).toInt(-1);
    const QString id = info.value(QLatin1String("id")).toString();
    const QString name = info.value(QLatin1String("name")).toString(id.isEmpty() ? file : id);
    const QString version = info.value(QLatin1String("version")).toString();
    const QString description = info.value(QLatin1String("description")).toString();
    const auto record = [&](const QString &problem) {
        m_installed << QVariantMap{
            {QStringLiteral("id"), id},           {QStringLiteral("name"), name},
            {QStringLiteral("version"), version}, {QStringLiteral("description"), description},
            {QStringLiteral("file"), path},       {QStringLiteral("loaded"), problem.isEmpty()},
            {QStringLiteral("problem"), problem}};
        if (!problem.isEmpty())
            m_problems << QStringLiteral("%1: %2").arg(file, problem);
    };
    static const QRegularExpression validId(QStringLiteral("^[a-z][a-z0-9-]*$"));
    QString problem;
    if (api != plugin::pluginApiVersion)
        problem = tr("built for plugin API %1, this OwlSql needs %2")
                      .arg(api)
                      .arg(plugin::pluginApiVersion);
    else if (!validId.match(id).hasMatch())
        problem = tr("its id \"%1\" isn't lowercase letters, digits and dashes").arg(id);
    else if (std::ranges::any_of(m_loaded, [&](const Loaded &l) { return l.id == id; }))
        problem = tr("plugin id \"%1\" is already loaded").arg(id);
    if (!problem.isEmpty()) {
        record(problem);
        delete loader;
        return;
    }

    auto *instance = qobject_cast<IFeaturePlugin *>(loader->instance());
    if (!instance) {
        record(loader->errorString());
        delete loader;
        return;
    }
    auto host = std::make_unique<PluginHost>(this, id);
    QString error;
    if (!instance->initialize(host.get(), &error)) {
        record(error.isEmpty() ? tr("it didn't initialize") : error);
        host.reset(); // its pending commands hold the plugin's code
        loader->unload();
        delete loader;
        return;
    }
    host->commitCommands();
    qCInfo(lcPlugins).noquote() << "Loaded" << id << "from" << path;
    record({});
    m_loaded.push_back({.id = id,
                        .name = name,
                        .version = version,
                        .description = description,
                        .file = path,
                        .loader = loader,
                        .plugin = instance,
                        .host = std::move(host)});
}

void PluginManager::shutdown()
{
    if (m_shutDown)
        return;
    m_shutDown = true;
    // Plugins get no callbacks after shutdown(); their models go first.
    const auto queries = std::exchange(m_queries, {});
    for (const auto &query : queries)
        delete query->job.data();
    for (const quint64 id : m_connections.keys())
        closeConnection(id);
    m_sessionWatchers.clear();
    for (const WorkspaceEntry &tab : std::exchange(m_workspaceTabs, {}))
        delete tab.model.data();
    for (const QString &tabId : m_tabs.keys())
        clearResultTabs(tabId);
    for (Loaded &loaded : std::ranges::reverse_view(m_loaded))
        loaded.plugin->shutdown();
    m_handlers.clear();
}

void PluginManager::setCurrentTab(QObject *tab)
{
    if (tab == m_currentTab)
        return;
    m_currentTab = tab;
    emit currentTabChanged();
}

QueryTabInfo PluginManager::queryTabInfo() const
{
    QVariant context;
    if (!m_currentTab || m_currentTab->metaObject()->indexOfMethod("pluginContext()") < 0
        || !QMetaObject::invokeMethod(m_currentTab, "pluginContext",
                                      Q_RETURN_ARG(QVariant, context)))
        return {};
    const QVariantMap map = context.toMap();
    return {.tabId = map.value(u"tabId"_s).toString(),
            .sessionId = map.value(u"sessionId"_s).toString(),
            .sessionName = map.value(u"sessionName"_s).toString(),
            .driver = map.value(u"driver"_s).toString(),
            .database = map.value(u"database"_s).toString(),
            .statement = map.value(u"statement"_s).toString(),
            .selection = map.value(u"selection"_s).toString()};
}

quint64 PluginManager::runQuery(const QString &pluginId, const QueryRequest &request)
{
    const quint64 id = ++m_nextQuery;
    auto query = std::make_shared<Query>();
    query->pluginId = pluginId;
    query->request = request;
    m_queries.insert(id, query);
    const QVariantList statements{QVariantMap{{u"sql"_s, request.sql}, {u"start"_s, 0}}};
    QVariantMap review;
    QString sessionId;
    if (request.connection != 0) {
        const Connection c = m_connections.value(request.connection);
        if (m_shutDown || !c.worker || !m_sessions) {
            finishQuery(id, hostError(DbError::Category::Connection, tr("No such connection")));
            return id;
        }
        sessionId = c.sessionId;
        review = QueryRunner::review(m_sessions->dialectOf(sessionId),
                                     m_sessions->safetyLevelOf(sessionId), statements);
    } else {
        QueryRunner *runner = QueryRunner::forTab(request.tabId);
        if (m_shutDown || !runner) {
            finishQuery(id, hostError(DbError::Category::Other, tr("No such query tab")));
            return id;
        }
        sessionId = runner->sessionId();
        // The tab's safety guard (QueryRunner::review(), sql-editor.md §9).
        review = runner->review(statements);
    }
    if (review.value(u"blocked"_s).toBool()) {
        finishQuery(id,
                    hostError(DbError::Category::Permission,
                              tr("A write without WHERE isn't run on a production session")));
    } else if (review.value(u"confirm"_s).toBool()) {
        query->awaitingGuard = true;
        emit guardRequested(static_cast<int>(id),
                            request.connection != 0 ? QString() : request.tabId, sessionId, review);
    } else {
        startQuery(id);
    }
    return id;
}

void PluginManager::answerGuard(int requestId, bool run)
{
    const auto query = m_queries.value(static_cast<quint64>(requestId));
    if (!query || !query->awaitingGuard)
        return;
    query->awaitingGuard = false;
    if (run)
        startQuery(static_cast<quint64>(requestId));
    else
        finishQuery(static_cast<quint64>(requestId),
                    hostError(DbError::Category::Cancelled, tr("Not run: declined")));
}

void PluginManager::startQuery(quint64 id)
{
    const auto query = m_queries.value(id);
    if (!query)
        return;
    ConnectionWorker *worker = nullptr;
    ExecOptions options;
    if (query->request.connection != 0) {
        const Connection c = m_connections.value(query->request.connection);
        const Session *session = m_sessions ? m_sessions->session(c.sessionId) : nullptr;
        worker = session ? c.worker.data() : nullptr;
        if (worker)
            options = session->defaultExecOptions();
    } else if (QueryRunner *runner = QueryRunner::forTab(query->request.tabId)) {
        worker = runner->pluginWorker();
        options = runner->execOptions();
    }
    if (!worker) {
        finishQuery(id, hostError(DbError::Category::Connection, tr("Not connected")));
        return;
    }
    query->startedAt = QDateTime::currentDateTime();
    query->timer.start();
    const qsizetype maxRows = qMax<qsizetype>(0, query->request.maxRows);
    options.fetchChunk = maxRows + 1; // one more: whether there are more
    options.previewLimitBytes = NoPreviewLimit;
    QueryJob *job = worker->execute(
        {.sql = query->request.sql, .params = {}, .origin = StatementOrigin::Internal}, options);
    query->job = job;
    connect(job, &QueryJob::columnsReady, this,
            [query](const QList<ColumnInfo> &columns, int resultIndex) {
                if (resultIndex == 0)
                    query->result.columns = columns;
            });
    connect(job, &QueryJob::rowsReady, this, [query, maxRows](const RowBatch &batch) {
        for (qsizetype row = 0; row < batch.rowCount(); ++row) {
            if (query->result.rows.size() >= maxRows) {
                query->result.truncated = true;
                return;
            }
            query->result.rows.append(batch.cells.mid(row * batch.columnCount, batch.columnCount));
        }
    });
    connect(job, &QueryJob::message, this,
            [query](const ServerMessage &message) { query->result.messages.append(message); });
    connect(job, &QueryJob::resultFinished, this, [query](int resultIndex, qint64 affected) {
        if (resultIndex == 0)
            query->result.affectedRows = affected;
    });
    connect(job, &QueryJob::stateChanged, this, [this, id, job] {
        switch (job->state()) {
        case QueryJob::State::Paused: // more rows than wanted: the cursor closes with the job
            if (const auto q = m_queries.value(id))
                q->result.truncated = true;
            finishQuery(id, std::nullopt);
            break;
        case QueryJob::State::Finished:
            finishQuery(id, std::nullopt);
            break;
        case QueryJob::State::Failed:
            finishQuery(id, job->error());
            break;
        case QueryJob::State::Cancelled:
            finishQuery(id, hostError(DbError::Category::Cancelled, tr("Cancelled")));
            break;
        default:
            break;
        }
    });
}

void PluginManager::cancelQuery(quint64 id)
{
    const auto query = m_queries.value(id);
    if (!query)
        return;
    if (query->job)
        query->job->cancel();
    else
        finishQuery(id, hostError(DbError::Category::Cancelled, tr("Cancelled")));
}

void PluginManager::finishQuery(quint64 id, const std::optional<DbError> &error)
{
    const auto query = m_queries.take(id);
    if (!query)
        return;
    if (query->job)
        query->job->deleteLater(); // a paused one closes its cursor
    query->result.error = error;
    if (query->request.history && query->timer.isValid())
        recordHistory(*query);
    QMetaObject::invokeMethod(
        this,
        [this, query] {
            if (!m_shutDown && query->request.done)
                query->request.done(query->result);
        },
        Qt::QueuedConnection);
}

// As the user's own statements (HistoryModel::logStatement()): not on production sessions when
// history.skipProd is on; the plugin's name as the source. Only statements that ran: one the guard
// refused or the user declined never reached the server.
void PluginManager::recordHistory(const Query &query)
{
    QString sessionId;
    QString database;
    if (query.request.connection != 0) {
        const Connection c = m_connections.value(query.request.connection);
        sessionId = c.sessionId;
        database = c.database;
    } else if (QueryRunner *runner = QueryRunner::forTab(query.request.tabId)) {
        sessionId = runner->sessionId();
    }
    if (!m_history || !m_sessions || sessionId.isEmpty())
        return;
    const QVariantMap info = m_sessions->info(sessionId);
    if (m_settings && m_settings->value(u"history.skipProd"_s).toBool()
        && info.value(u"level"_s).toString() == u"prod")
        return;
    if (database.isEmpty()) {
        if (const Session *s = m_sessions->session(sessionId))
            database = s->info().params.database;
    }
    QString source = query.pluginId;
    for (const Loaded &loaded : m_loaded) {
        if (loaded.id == query.pluginId)
            source = loaded.name;
    }
    const QueryResult &r = query.result;
    HistoryStore::Record record;
    record.at = query.startedAt;
    record.sessionId = sessionId;
    record.sessionName = info.value(u"name"_s).toString();
    record.driverId = info.value(u"driverId"_s).toString();
    record.database = database;
    record.sql = query.request.sql.trimmed();
    record.durationMs = query.timer.elapsed();
    record.rows = r.affectedRows >= 0 ? r.affectedRows : r.rows.size();
    record.source = source;
    if (r.error) {
        record.status
            = r.error->category == DbError::Category::Cancelled ? u"cancelled"_s : u"error"_s;
        record.error = r.error->message;
    } else {
        record.status = u"ok"_s;
    }
    m_history->record(record);
}

bool PluginManager::addTabKind(const QString &pluginId, const TabKind &kind)
{
    if (!kind.id.startsWith(pluginId + u'.') || kind.id.size() <= pluginId.size() + 1
        || m_tabKinds.contains(kind.id) || !kind.create) {
        qCWarning(lcPlugins) << pluginId << "can't add tab kind" << kind.id
                             << "(outside its prefix, taken, or without create)";
        return false;
    }
    m_tabKinds.insert(kind.id, {.pluginId = pluginId, .create = kind.create, .save = kind.save});
    return true;
}

QString PluginManager::makeWorkspaceTab(const QString &kind, const QString &state,
                                        const QString &key)
{
    const auto it = m_tabKinds.constFind(kind);
    if (m_shutDown || it == m_tabKinds.constEnd())
        return {};
    const WorkspaceTab tab = it->create(state);
    if (!tab.qml.isValid()) {
        delete tab.model;
        return {};
    }
    if (tab.model)
        tab.model->setParent(this);
    const QString uid = u"plugin-tab:%1"_s.arg(++m_nextWorkspaceTab);
    m_workspaceTabs.insert(uid,
                           {.kind = kind,
                            .key = key,
                            .title = tab.title,
                            .icon = bundledIcon(tab.icon),
                            .qml = tab.qml,
                            .model = tab.model});
    return uid;
}

QVariantMap PluginManager::workspaceTabMap(const QString &uid, const WorkspaceEntry &entry)
{
    return {{u"ok"_s, true},           {u"uid"_s, uid},
            {u"title"_s, entry.title}, {u"icon"_s, entry.icon},
            {u"qml"_s, entry.qml},     {u"model"_s, QVariant::fromValue(entry.model.data())}};
}

bool PluginManager::openTab(const QString &pluginId, const QString &kind, const QString &state,
                            const QString &key)
{
    if (m_shutDown || m_tabKinds.value(kind).pluginId != pluginId)
        return false;
    if (!key.isEmpty()) {
        for (auto it = m_workspaceTabs.cbegin(); it != m_workspaceTabs.cend(); ++it) {
            if (it->kind == kind && it->key == key) {
                emit workspaceTabShown(it.key());
                return true;
            }
        }
    }
    const QString uid = makeWorkspaceTab(kind, state, key);
    if (uid.isEmpty())
        return false;
    const WorkspaceEntry &tab = m_workspaceTabs[uid];
    emit workspaceTabOpened(uid, kind, state, key, tab.title, tab.icon);
    return true;
}

bool PluginManager::openQueryTab(const QString &sessionId, const QString &database,
                                 const QString &sql)
{
    if (m_shutDown || !m_store || !m_store->session(sessionId))
        return false;
    emit queryTabRequested(sessionId, database, sql);
    return true;
}

QVariantMap PluginManager::createWorkspaceTab(const QString &kind, const QString &state,
                                              const QString &key)
{
    const QString uid = makeWorkspaceTab(kind, state, key);
    if (uid.isEmpty())
        return {{u"ok"_s, false}, {u"plugin"_s, kind.section(u'.', 0, 0)}};
    return workspaceTabMap(uid, m_workspaceTabs[uid]);
}

QVariantMap PluginManager::workspaceTab(const QString &uid) const
{
    const auto it = m_workspaceTabs.constFind(uid);
    if (it == m_workspaceTabs.constEnd())
        return {{u"ok"_s, false}};
    return workspaceTabMap(uid, *it);
}

QString PluginManager::workspaceTabState(const QString &uid) const
{
    const WorkspaceEntry tab = m_workspaceTabs.value(uid);
    const TabKindEntry kind = m_tabKinds.value(tab.kind);
    return !m_shutDown && kind.save && tab.model ? kind.save(tab.model) : QString();
}

void PluginManager::releaseWorkspaceTab(const QString &uid)
{
    const WorkspaceEntry tab = m_workspaceTabs.take(uid);
    if (tab.model)
        tab.model->deleteLater(); // the tab's view lets go of it first
}

bool PluginManager::addObjectAction(const QString &pluginId, const ObjectAction &action)
{
    const bool taken
        = std::ranges::any_of(m_actions, [&](const ActionEntry &a) { return a.id == action.id; });
    if (!action.id.startsWith(pluginId + u'.') || action.id.size() <= pluginId.size() + 1 || taken
        || !action.run) {
        qCWarning(lcPlugins) << pluginId << "can't add sidebar entry" << action.id
                             << "(outside its prefix, taken, or without run)";
        return false;
    }
    m_actions.append({.id = action.id,
                      .pluginId = pluginId,
                      .title = action.title,
                      .kinds = action.kinds,
                      .drivers = action.drivers,
                      .run = action.run});
    emit pluginsChanged();
    return true;
}

QVariantList PluginManager::objectActions() const
{
    QVariantList out;
    for (const ActionEntry &a : m_actions)
        out << QVariantMap{{u"id"_s, a.id},
                           {u"title"_s, a.title},
                           {u"kinds"_s, a.kinds},
                           {u"drivers"_s, a.drivers}};
    return out;
}

void PluginManager::runObjectAction(const QString &id, const QString &sessionId,
                                    const QVariantList &path)
{
    if (m_shutDown)
        return;
    for (const ActionEntry &a : std::as_const(m_actions)) {
        if (a.id == id)
            a.run(sessionId, ObjectPath::fromVariant(path));
    }
}

void PluginManager::later(std::function<void()> call)
{
    QMetaObject::invokeMethod(
        this,
        [this, call = std::move(call)] {
            if (!m_shutDown)
                call();
        },
        Qt::QueuedConnection);
}

QList<SessionSummary> PluginManager::sessionSummaries() const
{
    QList<SessionSummary> out;
    if (!m_store)
        return out;
    for (const SessionInfo &info : m_store->sessions()) {
        out.append({.id = info.id,
                    .name = info.name,
                    .driver = info.driverId,
                    .level = safetyLevelName(info.safetyLevel),
                    .database = info.params.database,
                    .connected = m_sessions && m_sessions->state(info.id) == u"connected"_s,
                    .readOnly = info.options.readOnly});
    }
    return out;
}

void PluginManager::notifySessionsChanged()
{
    if (m_shutDown)
        return;
    const QList<std::function<void()>> watchers = m_sessionWatchers;
    for (const auto &watcher : watchers)
        watcher();
}

quint64 PluginManager::openConnection(const QString &pluginId, const ConnectionRequest &request)
{
    const quint64 id = ++m_nextConnection;
    const auto failLater = [this, id, opened = request.opened](const DbError &error) {
        if (opened)
            later([id, opened, error] { opened(id, error); });
    };
    if (m_shutDown || !m_store || !m_sessions || !m_store->session(request.sessionId)) {
        failLater(hostError(DbError::Category::Other, tr("No such session")));
        return id;
    }
    m_connections.insert(id,
                         {.pluginId = pluginId,
                          .sessionId = request.sessionId,
                          .database = request.database,
                          .key = u"plugin:%1:%2"_s.arg(pluginId).arg(id),
                          .opened = request.opened,
                          .closed = request.closed,
                          .worker = {},
                          .open = false});
    if (m_sessions->state(request.sessionId) == u"connected"_s)
        updateConnections(request.sessionId);
    else
        m_sessions->open(request.sessionId); // asks for a password as usual
    return id;
}

void PluginManager::updateConnections(const QString &sessionId)
{
    if (!m_sessions)
        return;
    const QString state = m_sessions->state(sessionId);
    Session *session = m_sessions->session(sessionId);
    for (const quint64 id : m_connections.keys()) {
        Connection &c = m_connections[id];
        if (c.sessionId != sessionId)
            continue;
        if (c.open) { // it goes with the session's connections
            if (state != u"connected"_s || !c.worker) {
                if (const auto closed = c.closed)
                    later(closed);
                m_connections.remove(id);
            }
            continue;
        }
        if (state == u"connected"_s && session) {
            // The database only where there are several (SQLite's "main" isn't a file).
            const bool multiple
                = session->driver()->capabilities().has(owl::Capability::MultipleDatabases);
            c.worker = session->workerForTab(c.key, multiple ? c.database : QString());
            c.open = c.worker != nullptr;
            if (const auto opened = c.opened; opened && c.open)
                later([id, opened] { opened(id, std::nullopt); });
            if (c.open)
                continue;
        } else if (state != u"failed"_s && !state.isEmpty()) {
            continue; // connecting, or asking for a password or host key
        }
        const QString error = m_sessions->info(sessionId).value(u"error"_s).toString();
        if (const auto opened = c.opened) {
            const DbError e = hostError(DbError::Category::Connection,
                                        error.isEmpty() ? tr("Not connected") : error);
            later([id, opened, e] { opened(id, e); });
        }
        m_connections.remove(id);
    }
}

void PluginManager::closeConnection(quint64 id)
{
    const Connection c = m_connections.take(id);
    if (!c.open || !m_sessions)
        return;
    if (Session *session = m_sessions->session(c.sessionId))
        session->releaseTab(c.key); // nothing with the "single connection" option
}

template<typename T>
void PluginManager::readCatalog(quint64 connection, std::function<Result<T>(ICatalog &)> task,
                                std::function<void(const Result<T> &)> done)
{
    if (!done)
        return;
    const Connection c = m_connections.value(connection);
    if (m_shutDown || !c.worker) {
        later([done] { done(fail(DbError::Category::Connection, tr("No such connection"))); });
        return;
    }
    const QPointer<PluginManager> self(this);
    c.worker->runTask([self, task = std::move(task), done = std::move(done)](IConnection *conn) {
        Result<T> result = conn
            ? task(conn->catalog())
            : Result<T>(fail(DbError::Category::Connection, tr("Not connected")));
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self, done, result = std::move(result)] {
                if (self && !self->m_shutDown)
                    done(result);
            },
            Qt::QueuedConnection);
    });
}

bool PluginManager::addResultTab(const QString &tabId, const ResultTab &tab)
{
    if (m_shutDown || !QueryRunner::forTab(tabId) || !tab.qml.isValid()) {
        delete tab.model;
        return false;
    }
    if (tab.model)
        tab.model->setParent(this);
    QList<Tab> &tabs = m_tabs[tabId];
    tabs.append(
        {.title = tab.title, .icon = bundledIcon(tab.icon), .qml = tab.qml, .model = tab.model});
    emit resultTabsChanged(tabId, static_cast<int>(tabs.size() - 1));
    return true;
}

QVariantList PluginManager::resultTabs(const QString &tabId) const
{
    QVariantList list;
    for (const Tab &tab : m_tabs.value(tabId)) {
        list << QVariantMap{{u"title"_s, tab.title},
                            {u"icon"_s, tab.icon},
                            {u"qml"_s, tab.qml},
                            {u"model"_s, QVariant::fromValue(tab.model.data())}};
    }
    return list;
}

void PluginManager::clearResultTabs(const QString &tabId)
{
    const QList<Tab> tabs = m_tabs.take(tabId);
    if (tabs.isEmpty())
        return;
    emit resultTabsChanged(tabId, -1);
    for (const Tab &tab : tabs) {
        if (tab.model)
            tab.model->deleteLater(); // the tab's view lets go of it first
    }
}

QStringList PluginManager::listing() const
{
    QStringList lines;
    for (const Loaded &loaded : m_loaded)
        lines << QStringLiteral("Plugin: %1 %2 (%3) %4")
                     .arg(loaded.id, loaded.version, loaded.name, loaded.file);
    for (const QString &problem : m_problems)
        lines << QStringLiteral("Problem: ") + problem;
    return lines;
}

QVariantList PluginManager::installed() const
{
    return m_installed;
}

QVariantList PluginManager::plugins() const
{
    QVariantList list;
    for (const Loaded &loaded : m_loaded) {
        list << QVariantMap{{QStringLiteral("id"), loaded.id},
                            {QStringLiteral("name"), loaded.name},
                            {QStringLiteral("version"), loaded.version},
                            {QStringLiteral("file"), loaded.file}};
    }
    return list;
}

void PluginManager::run(const QString &commandId)
{
    if (const auto it = m_handlers.constFind(commandId); it != m_handlers.constEnd())
        (*it)();
}

} // namespace owl::app
