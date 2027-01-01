// SPDX-License-Identifier: GPL-3.0-or-later
#include "appcontext.h"

#include "appdatabase.h"
#include "bufferstore.h"
#include "commandregistry.h"
#include "historymodel.h"
#include "historystore.h"
#include "keybindings.h"
#include "logmodel.h"
#include "objecttree.h"
#include "owl/core/driverregistry.h"
#include "pluginmanager.h"
#include "secretstore.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "settings.h"
#include "snippetstore.h"
#include "thememanager.h"
#include "uistate.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QThreadPool>

Q_STATIC_LOGGING_CATEGORY(lcApp, "owlsql.app")

namespace owl::app {

namespace {
AppContext *s_current = nullptr;
}

AppContext::AppContext(AppPaths paths, QObject *parent)
    : QObject(parent)
    , m_paths(std::move(paths))
    , m_database(std::make_unique<AppDatabase>())
    , m_drivers(std::make_unique<DriverRegistry>())
{
    Q_ASSERT_X(!s_current, "AppContext", "only one AppContext may exist at a time");
    s_current = this;
}

AppContext::~AppContext()
{
    QThreadPool::globalInstance()
        ->waitForDone(); // editors split scripts with the drivers' dialects
    delete m_plugins; // shuts the plugins down while the services they use still exist
    m_plugins = nullptr;
    delete m_uiState; // flushes into the database before it closes
    m_uiState = nullptr;
    delete m_log;
    m_log = nullptr;
    delete m_history;
    m_history = nullptr;
    delete m_objectTree;
    m_objectTree = nullptr;
    delete m_sessionManager; // closes open sessions before the drivers go
    m_sessionManager = nullptr;
    delete m_historyStore; // commits pending writes
    m_historyStore = nullptr;
    delete m_sessions;
    m_sessions = nullptr;
    delete m_buffers;
    m_buffers = nullptr;
    delete m_snippets;
    m_snippets = nullptr;
    m_database.reset();
    if (s_current == this)
        s_current = nullptr;
}

AppContext *AppContext::current()
{
    Q_ASSERT_X(s_current, "AppContext::current", "create an AppContext before loading QML");
    return s_current;
}

AppContext *AppContext::currentIfAny()
{
    return s_current;
}

bool AppContext::initialize(QString *error)
{
    if (!m_paths.ensureExists())
        qCWarning(lcApp) << "Cannot create" << m_paths.configDir << "or" << m_paths.dataDir;

    QString dbError;
    if (!m_database->open(m_paths.appDatabaseFile(), m_paths.backupsDir(), &dbError)) {
        if (m_database->lastErrorKind() == AppDatabase::ErrorKind::NewerSchema) {
            *error = dbError;
            return false;
        }
        qCWarning(lcApp).noquote() << dbError << "- UI state will not be remembered";
    }

    m_settings = new Settings(m_paths.settingsFile(), this);
    m_uiState = new UiState(m_database->isOpen() ? m_database.get() : nullptr, this);
    m_keybindings = new Keybindings(m_paths.keybindingsFile(), CommandRegistry::instance(), this);
    m_secrets = new KeychainSecretStore(this);
    if (m_database->isOpen())
        m_sessions = new SessionStore(m_database->database(), this);
    else
        qCWarning(lcApp) << "Sessions are unavailable without owlsql.db";
    m_buffers
        = new BufferStore(m_database->isOpen() ? m_database->database() : QSqlDatabase(), this);
    m_snippets
        = new SnippetStore(m_database->isOpen() ? m_database->database() : QSqlDatabase(), this);
    loadDrivers();
    m_sessionManager = new SessionManager(m_sessions, m_drivers.get(), m_secrets, this);
    m_sessionManager->setSshKnownHostsFile(m_paths.sshKnownHostsFile());
    // Feature plugins add commands and settings: keybindings.json is read again for theirs.
    m_plugins = new PluginManager(CommandRegistry::instance(), m_settings, m_sessions,
                                  m_sessionManager, this);
    loadPlugins();
    m_keybindings->reload();
    m_objectTree = new ObjectTree(m_sessions, m_sessionManager, m_uiState, this);
    m_log = new LogModel(m_sessionManager, this);
    m_historyStore = new HistoryStore(this);
    QString historyError;
    if (!m_historyStore->open(m_paths.historyDatabaseFile(), m_paths.backupsDir(), &historyError))
        qCWarning(lcApp).noquote() << historyError << "- query history is off";
    m_history = new HistoryModel(m_historyStore, m_sessionManager, m_settings, this);
    m_plugins->setHistory(m_historyStore);

    connect(m_settings, &Settings::valueChanged, this, &AppContext::applyThemeSettings);
    applyThemeSettings();

    if (auto *app = QCoreApplication::instance())
        connect(app, &QCoreApplication::aboutToQuit, m_uiState, &UiState::flush);
    if (auto *app = QCoreApplication::instance())
        connect(app, &QCoreApplication::aboutToQuit, m_plugins, &PluginManager::shutdown);
    return true;
}

namespace {

// The binary's own directory, through links: the packages start it from /usr/bin/owlsql, a link to
// /opt/owlsql/bin/owlsql (decision 271), and Qt's path keeps the link.
QDir binaryDir()
{
    const QFileInfo binary(QCoreApplication::applicationFilePath());
    const QString canonical = binary.canonicalFilePath();
    return {canonical.isEmpty() ? binary.absolutePath() : QFileInfo(canonical).absolutePath()};
}

// Where the drivers or the feature plugins are: `name` next to the binary (Windows, macOS
// bundle), in the build tree, or in <prefix>/lib/owlsql on Linux. `variable` (OWL_DRIVER_DIR,
// OWL_PLUGIN_DIR) replaces them, a list separated like PATH.
QStringList libraryDirs(const char *variable, const QString &name)
{
    if (const QString env = qEnvironmentVariable(variable); !env.isEmpty())
        return env.split(QDir::listSeparator(), Qt::SkipEmptyParts);
    if (!QCoreApplication::instance())
        return {};
    const QDir app = binaryDir();
    return {app.filePath(name), app.filePath(QStringLiteral("../") + name),
            app.filePath(QStringLiteral("../lib/owlsql/") + name)};
}

} // namespace

void AppContext::loadDrivers()
{
    const QStringList dirs = libraryDirs("OWL_DRIVER_DIR", QStringLiteral("drivers"));
    for (const QString &dir : std::as_const(dirs)) {
        if (!QDir(dir).exists())
            continue;
        for (const QString &problem : m_drivers->loadPlugins(dir))
            qCWarning(lcApp).noquote() << problem;
    }
    qCInfo(lcApp).noquote() << "Drivers:" << m_drivers->ids().join(u", ");
}

void AppContext::loadPlugins()
{
    QStringList dirs = libraryDirs("OWL_PLUGIN_DIR", QStringLiteral("plugins"));
    dirs.removeIf([](const QString &dir) { return !QDir(dir).exists(); });
    m_plugins->load(dirs);
}

void AppContext::applyThemeSettings()
{
    auto *theme = theme::ThemeManager::instance();
    const QString mode = m_settings->value(QStringLiteral("theme.mode")).toString();
    theme->setMode(mode == QLatin1String("light")      ? theme::ThemeManager::Mode::Light
                       : mode == QLatin1String("dark") ? theme::ThemeManager::Mode::Dark
                                                       : theme::ThemeManager::Mode::System);
    theme->setReduceMotion(m_settings->value(QStringLiteral("ui.reduceMotion")).toBool());
    theme->setZoom(m_settings->value(QStringLiteral("ui.zoom")).toInt());
}

} // namespace owl::app
