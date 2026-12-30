// SPDX-License-Identifier: GPL-3.0-or-later
#include "pluginmanager.h"

#include "appcontext.h"
#include "commandregistry.h"
#include "owl/core/version.h"
#include "owl/plugin/featureplugin.h"
#include "settings.h"

#include <QDir>
#include <QJSEngine>
#include <QJsonObject>
#include <QKeySequence>
#include <QLibrary>
#include <QLoggingCategory>
#include <QPluginLoader>
#include <QRegularExpression>

#include <ranges>

namespace owl::app {

Q_STATIC_LOGGING_CATEGORY(lcPlugins, "owlsql.plugins")

using plugin::IFeaturePlugin;
using plugin::IPluginHost;
using plugin::PluginCommand;
using plugin::PluginSetting;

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

PluginManager::PluginManager(CommandRegistry *commands, Settings *settings, QObject *parent)
    : QObject(parent)
    , m_registry(commands)
    , m_settings(settings)
{
    connect(m_registry, &CommandRegistry::triggered, this, &PluginManager::run);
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
        m_problems << QStringLiteral("%1: %2").arg(file, problem);
        delete loader;
        return;
    }

    auto *instance = qobject_cast<IFeaturePlugin *>(loader->instance());
    if (!instance) {
        m_problems << QStringLiteral("%1: %2").arg(file, loader->errorString());
        delete loader;
        return;
    }
    auto host = std::make_unique<PluginHost>(this, id);
    QString error;
    if (!instance->initialize(host.get(), &error)) {
        m_problems << QStringLiteral("%1: %2").arg(
            file, error.isEmpty() ? tr("it didn't initialize") : error);
        host.reset(); // its pending commands hold the plugin's code
        loader->unload();
        delete loader;
        return;
    }
    host->commitCommands();
    qCInfo(lcPlugins).noquote() << "Loaded" << id << "from" << path;
    m_loaded.push_back({.id = id,
                        .name = info.value(QLatin1String("name")).toString(id),
                        .version = info.value(QLatin1String("version")).toString(),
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
    for (Loaded &loaded : std::ranges::reverse_view(m_loaded))
        loaded.plugin->shutdown();
    m_handlers.clear();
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
