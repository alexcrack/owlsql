// SPDX-License-Identifier: GPL-3.0-or-later
#include "sessionmanager.h"

#include "appcontext.h"
#include "importers/connectionimporter.h"
#include "owl/core/connectionworker.h"
#include "owl/core/driverregistry.h"
#include "secretstore.h"
#include "session.h"
#include "sessionlistmodel.h"
#include "sessionstore.h"
#include "sshtunnel.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <functional>

namespace owl::app {

namespace {

QString typeName(FormField::Type type)
{
    switch (type) {
    case FormField::Type::Password:
        return QStringLiteral("password");
    case FormField::Type::Integer:
        return QStringLiteral("integer");
    case FormField::Type::Bool:
        return QStringLiteral("bool");
    case FormField::Type::Choice:
        return QStringLiteral("choice");
    case FormField::Type::File:
        return QStringLiteral("file");
    case FormField::Type::Directory:
        return QStringLiteral("directory");
    case FormField::Type::Multiline:
        return QStringLiteral("multiline");
    case FormField::Type::Text:
        break;
    }
    return QStringLiteral("text");
}

QString stateName(Session::State state)
{
    switch (state) {
    case Session::State::Connecting:
        return QStringLiteral("connecting");
    case Session::State::NeedsPassword:
        return QStringLiteral("needsPassword");
    case Session::State::Connected:
        return QStringLiteral("connected");
    case Session::State::Failed:
        return QStringLiteral("failed");
    case Session::State::NeedsHostKey:
        return QStringLiteral("needsHostKey");
    case Session::State::Disconnected:
        break;
    }
    return {};
}

QVariantMap result(bool ok, const QString &error = {})
{
    QVariantMap m{{QStringLiteral("ok"), ok}};
    if (!error.isEmpty())
        m.insert(QStringLiteral("error"), error);
    return m;
}

} // namespace

SessionManager::SessionManager(SessionStore *store, DriverRegistry *drivers, SecretStore *secrets,
                               QObject *parent)
    : QObject(parent)
    , m_store(store)
    , m_drivers(drivers)
    , m_secrets(secrets)
    , m_model(std::make_unique<SessionListModel>(this))
{
    if (m_store) {
        const auto refresh = [this] {
            m_model->setContent(m_store->folders(), m_store->sessions());
            emit foldersChanged();
        };
        connect(m_store, &SessionStore::changed, this, refresh);
        refresh();
    }
}

SessionManager::~SessionManager()
{
    // Sessions (children) close their connections; the model goes before them.
    m_model.reset();
}

SessionManager *SessionManager::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    SessionManager *manager = AppContext::current()->sessionManager();
    QJSEngine::setObjectOwnership(manager, QJSEngine::CppOwnership);
    return manager;
}

QVariantList SessionManager::drivers() const
{
    // Tier-1 engines first, in a fixed order; other drivers after them.
    static const QStringList preferred{QStringLiteral("postgres"), QStringLiteral("mysql"),
                                       QStringLiteral("sqlite")};
    QList<IDriver *> all = m_drivers->drivers();
    std::ranges::stable_sort(all, {}, [](const IDriver *d) {
        const qsizetype i = preferred.indexOf(d->id());
        return i < 0 ? preferred.size() : i;
    });
    QVariantList out;
    for (IDriver *d : all)
        out.append(QVariantMap{{QStringLiteral("id"), d->id()},
                               {QStringLiteral("name"), d->displayName()}});
    return out;
}

QVariantList SessionManager::folders() const
{
    QVariantList out;
    if (!m_store)
        return out;
    const QList<FolderInfo> all = m_store->folders();
    std::function<void(const QString &, int)> add = [&](const QString &parent, int depth) {
        for (const FolderInfo &f : all) {
            if (f.parentId != parent)
                continue;
            out.append(QVariantMap{{QStringLiteral("id"), f.id},
                                   {QStringLiteral("name"), f.name},
                                   {QStringLiteral("depth"), depth}});
            add(f.id, depth + 1);
        }
    };
    add({}, 0);
    return out;
}

bool SessionManager::keychainAvailable() const
{
    return m_secrets && m_secrets->isAvailable();
}

void SessionManager::setActiveSession(const QString &id)
{
    if (id == m_active)
        return;
    m_active = id;
    emit activeSessionChanged();
}

IDriver *SessionManager::driverFor(const QString &driverId) const
{
    return m_drivers ? m_drivers->driver(driverId) : nullptr;
}

QVariantList SessionManager::form(const QString &driverId) const
{
    QVariantList out;
    IDriver *driver = driverFor(driverId);
    if (!driver)
        return out;
    for (const FormField &f : driver->connectionForm().fields) {
        QVariantList choices;
        for (const FormChoice &c : f.choices)
            choices.append(QVariantMap{{QStringLiteral("value"), c.value},
                                       {QStringLiteral("label"), c.label}});
        out.append(QVariantMap{
            {QStringLiteral("key"), f.key},
            {QStringLiteral("type"), typeName(f.type)},
            {QStringLiteral("label"), f.label},
            {QStringLiteral("group"), f.group},
            {QStringLiteral("default"), f.defaultValue},
            {QStringLiteral("choices"), choices},
            {QStringLiteral("required"), f.required},
            {QStringLiteral("minimum"), f.minimum},
            {QStringLiteral("maximum"), f.maximum},
            {QStringLiteral("placeholder"), f.placeholder},
            {QStringLiteral("help"), f.help},
            {QStringLiteral("visibleWhenKey"), f.visibleWhenKey},
            {QStringLiteral("visibleWhenValue"), f.visibleWhenValue},
        });
    }
    return out;
}

namespace {

// The draft's "ssh" map (the session editor's SSH tab): enabled, host, port, user, auth, keyFile,
// useSshConfig, proxyJump, and the login's secret (the password or the key's passphrase): `secret`
// as typed (never filled in), `saveSecret` (keychain, else asked), `hasStoredSecret`.
QVariantMap sshDraft(const SessionInfo &info, bool keychain)
{
    const SshOptions o = info.ssh.value_or(SshOptions{});
    const QLatin1StringView name = Session::sshSecret(o);
    const SecretMode mode = name.isEmpty() ? SecretMode::None : info.secretMode(name);
    return {{QStringLiteral("enabled"), info.ssh.has_value()},
            {QStringLiteral("host"), o.host},
            {QStringLiteral("port"), o.port},
            {QStringLiteral("user"), o.user},
            {QStringLiteral("auth"), sshAuthName(o.auth)},
            {QStringLiteral("keyFile"), o.keyFile},
            {QStringLiteral("useSshConfig"), o.useSshConfig},
            {QStringLiteral("proxyJump"), o.proxyJump},
            {QStringLiteral("secret"), QString()},
            {QStringLiteral("saveSecret"), mode != SecretMode::Ask && keychain},
            {QStringLiteral("hasStoredSecret"), mode == SecretMode::Keychain}};
}

// How saving a draft changes one secret: its new mode, and what to write or remove.
struct SecretChange
{
    QLatin1StringView name;
    SecretMode mode = SecretMode::None;
    QString typed;
    bool wasStored = false;
};

// `used`: the session needs the secret (the form has the field, the login method takes it).
// Saved in the keychain: a typed value is stored, a blank one keeps what is stored or means
// none (trust / peer login, a key without a passphrase). Not saved: asked on connect — except a
// key's passphrase, asked only when the key turns out to be encrypted (Session::openMeta).
SecretChange secretChange(const SessionInfo &info, QLatin1StringView name, bool used,
                          const QString &typed, bool save)
{
    SecretChange c{.name = name,
                   .mode = SecretMode::None,
                   .typed = typed,
                   .wasStored = info.secretMode(name) == SecretMode::Keychain};
    if (used) {
        if (save)
            c.mode = !typed.isEmpty() || c.wasStored ? SecretMode::Keychain : SecretMode::None;
        else
            c.mode = name == secret::SshKeyPassphrase ? SecretMode::None : SecretMode::Ask;
    }
    return c;
}

std::optional<SshOptions> sshFromDraft(const QVariantMap &draft)
{
    if (!draft.value(QStringLiteral("enabled")).toBool())
        return std::nullopt;
    SshOptions o;
    o.host = draft.value(QStringLiteral("host")).toString().trimmed();
    const int port = draft.value(QStringLiteral("port"), 22).toInt();
    o.port = port > 0 && port <= 65535 ? static_cast<quint16>(port) : 22;
    o.user = draft.value(QStringLiteral("user")).toString().trimmed();
    o.auth = sshAuthFromName(draft.value(QStringLiteral("auth")).toString());
    o.keyFile = draft.value(QStringLiteral("keyFile")).toString().trimmed();
    o.useSshConfig = draft.value(QStringLiteral("useSshConfig")).toBool();
    o.proxyJump = draft.value(QStringLiteral("proxyJump")).toString().trimmed();
    return o;
}

} // namespace

namespace {

// Reads `names` from the keychain one after the other into `values`, then calls `done`.
void readSecrets(SecretStore *secrets, const QString &sessionId, QList<QLatin1StringView> names,
                 QHash<QString, QString> values,
                 const std::function<void(const QHash<QString, QString> &)> &done)
{
    if (names.isEmpty() || !secrets) {
        done(values);
        return;
    }
    const QLatin1StringView name = names.takeFirst();
    secrets->read(
        sessionId, name,
        [secrets, sessionId, names, values, done, name](const SecretStore::Outcome &o) mutable {
            if (o.ok)
                values.insert(name, o.value);
            readSecrets(secrets, sessionId, names, values, done);
        });
}

} // namespace

QVariantMap SessionManager::toDraft(const SessionInfo &info, const QString &password) const
{
    QVariantMap values;
    if (IDriver *driver = driverFor(info.driverId)) {
        ConnectionParams p = info.params;
        p.password = password;
        values = formValues(driver->connectionForm(), p);
    }
    const SecretMode mode = info.secretMode(secret::Password);
    return {{QStringLiteral("id"), info.id},
            {QStringLiteral("name"), info.name},
            {QStringLiteral("driverId"), info.driverId},
            {QStringLiteral("folderId"), info.folderId},
            {QStringLiteral("level"), safetyLevelName(info.safetyLevel)},
            {QStringLiteral("tag"), info.color},
            {QStringLiteral("notes"), info.notes},
            {QStringLiteral("startupScript"), info.options.startupScript},
            {QStringLiteral("readOnly"), info.options.readOnly},
            {QStringLiteral("ssh"), sshDraft(info, keychainAvailable())},
            {QStringLiteral("savePassword"), mode != SecretMode::Ask && keychainAvailable()},
            {QStringLiteral("hasStoredPassword"), mode == SecretMode::Keychain},
            {QStringLiteral("values"), values}};
}

QVariantMap SessionManager::newDraft(const QString &driverId, const QString &folderId) const
{
    SessionInfo info;
    info.driverId = driverId;
    info.folderId = folderId;
    info.secretModes.insert(secret::Password, SecretMode::None);
    QVariantMap draft = toDraft(info);
    draft.insert(QStringLiteral("savePassword"), keychainAvailable());
    return draft;
}

QVariantMap SessionManager::draft(const QString &sessionId) const
{
    if (!m_store)
        return {};
    const std::optional<SessionInfo> info = m_store->session(sessionId);
    return info ? toDraft(*info) : QVariantMap();
}

QVariantMap SessionManager::draftFromUrl(const QString &url, const QString &folderId) const
{
    const Result<ImportBundle> bundle = importFromUrl(*m_drivers, url);
    if (!bundle)
        return {{QStringLiteral("error"), bundle.error().message}};
    const ImportedSession &s = bundle->sessions.first();
    SessionInfo info = s.info;
    info.folderId = folderId;
    QVariantMap draft = toDraft(info, s.password);
    draft.insert(QStringLiteral("savePassword"), keychainAvailable());
    return draft;
}

Result<SessionInfo> SessionManager::infoFromDraft(const QVariantMap &draft, QString *password) const
{
    const QString driverId = draft.value(QStringLiteral("driverId")).toString();
    IDriver *driver = driverFor(driverId);
    if (!driver)
        return fail(DbError::Category::Unsupported, tr("Unknown driver \"%1\"").arg(driverId));
    SessionInfo info;
    const QString id = draft.value(QStringLiteral("id")).toString();
    if (!id.isEmpty() && m_store) {
        if (std::optional<SessionInfo> existing = m_store->session(id))
            info = *existing; // keeps what the form does not edit
    }
    Result<ConnectionParams> params = paramsFromForm(driver->connectionForm(), driverId,
                                                     draft.value(QStringLiteral("values")).toMap());
    if (!params)
        return fail(params.error());
    *password = params->password;
    params->password.clear();
    info.id = id;
    info.driverId = driverId;
    info.params = *params;
    info.name = draft.value(QStringLiteral("name")).toString().trimmed();
    info.folderId = draft.value(QStringLiteral("folderId")).toString();
    info.safetyLevel = safetyLevelFromName(draft.value(QStringLiteral("level")).toString());
    info.color = draft.value(QStringLiteral("tag")).toString();
    info.notes = draft.value(QStringLiteral("notes")).toString();
    info.options.startupScript = draft.value(QStringLiteral("startupScript")).toString();
    info.options.readOnly = draft.value(QStringLiteral("readOnly")).toBool();
    info.ssh = sshFromDraft(draft.value(QStringLiteral("ssh")).toMap());
    return info;
}

QVariantMap SessionManager::validate(const QVariantMap &draft) const
{
    QVariantMap errors;
    if (draft.value(QStringLiteral("name")).toString().trimmed().isEmpty())
        errors.insert(QStringLiteral("name"), tr("Give the session a name"));
    IDriver *driver = driverFor(draft.value(QStringLiteral("driverId")).toString());
    if (!driver) {
        errors.insert(QStringLiteral("driverId"), tr("Choose a database engine"));
        return errors;
    }
    QList<FieldError> problems;
    (void)paramsFromForm(driver->connectionForm(), driver->id(),
                         draft.value(QStringLiteral("values")).toMap(), &problems);
    for (const FieldError &e : problems)
        errors.insert(e.key, e.message);
    if (const std::optional<SshOptions> ssh
        = sshFromDraft(draft.value(QStringLiteral("ssh")).toMap())) {
        if (ssh->host.isEmpty())
            errors.insert(QStringLiteral("ssh.host"), tr("Enter the SSH server"));
        if (ssh->auth == SshOptions::Auth::Key && ssh->keyFile.isEmpty())
            errors.insert(QStringLiteral("ssh.keyFile"), tr("Choose the private key file"));
        const int port
            = draft.value(QStringLiteral("ssh")).toMap().value(QStringLiteral("port"), 22).toInt();
        if (port < 1 || port > 65535)
            errors.insert(QStringLiteral("ssh.port"), tr("Between 1 and 65535"));
        if (const Result<QList<SshDestination>> jumps = parseProxyJump(ssh->proxyJump); !jumps)
            errors.insert(QStringLiteral("ssh.proxyJump"), jumps.error().message);
    }
    return errors;
}

QVariantMap SessionManager::save(const QVariantMap &draft)
{
    if (!m_store)
        return result(false, tr("Sessions cannot be saved: the app database is not available"));
    if (const QVariantMap errors = validate(draft); !errors.isEmpty())
        return result(false, errors.first().toString());
    QString password;
    Result<SessionInfo> info = infoFromDraft(draft, &password);
    if (!info)
        return result(false, info.error().message);

    const bool hasPasswordField = driverFor(info->driverId)->connectionForm().field(u"password");
    const QVariantMap ssh = draft.value(QStringLiteral("ssh")).toMap();
    const QLatin1StringView sshSecret = Session::sshSecretOf(*info);
    const QString sshTyped = ssh.value(QStringLiteral("secret")).toString();
    const bool saveSsh = ssh.value(QStringLiteral("saveSecret")).toBool() && keychainAvailable();
    const QList<SecretChange> changes{
        secretChange(*info, secret::Password, hasPasswordField, password,
                     draft.value(QStringLiteral("savePassword")).toBool() && keychainAvailable()),
        secretChange(*info, secret::SshPassword, sshSecret == secret::SshPassword, sshTyped,
                     saveSsh),
        secretChange(*info, secret::SshKeyPassphrase, sshSecret == secret::SshKeyPassphrase,
                     sshTyped, saveSsh),
    };
    for (const SecretChange &c : changes) {
        if (c.name == secret::Password || c.mode != SecretMode::None)
            info->secretModes.insert(c.name, c.mode);
        else
            info->secretModes.remove(c.name);
    }
    const Result<SessionInfo> saved = m_store->saveSession(*info);
    if (!saved)
        return result(false, saved.error().message);
    for (const SecretChange &c : changes) {
        if (c.mode == SecretMode::Keychain && !c.typed.isEmpty())
            m_secrets->write(saved->id, c.name, c.typed);
        else if (c.mode != SecretMode::Keychain && c.wasStored && m_secrets)
            m_secrets->remove(saved->id, c.name);
    }
    QVariantMap out = result(true);
    out.insert(QStringLiteral("id"), saved->id);
    return out;
}

bool SessionManager::remove(const QString &sessionId)
{
    if (!m_store)
        return false;
    close(sessionId);
    if (!m_store->removeSession(sessionId))
        return false;
    if (m_secrets)
        m_secrets->removeAll(sessionId);
    return true;
}

QString SessionManager::duplicate(const QString &sessionId)
{
    if (!m_store)
        return {};
    const Result<SessionInfo> copy = m_store->duplicateSession(sessionId);
    return copy ? copy->id : QString();
}

QString SessionManager::addFolder(const QString &name, const QString &parentId)
{
    if (!m_store || name.trimmed().isEmpty())
        return {};
    const Result<FolderInfo> folder = m_store->addFolder(name.trimmed(), parentId);
    return folder ? folder->id : QString();
}

bool SessionManager::renameFolder(const QString &folderId, const QString &name)
{
    if (!m_store || name.trimmed().isEmpty())
        return false;
    std::optional<FolderInfo> f = m_store->folder(folderId);
    if (!f)
        return false;
    f->name = name.trimmed();
    return m_store->updateFolder(*f).has_value();
}

bool SessionManager::removeFolder(const QString &folderId)
{
    return m_store && m_store->removeFolder(folderId).has_value();
}

void SessionManager::setFolderExpanded(const QString &folderId, bool expanded)
{
    if (!m_store)
        return;
    std::optional<FolderInfo> f = m_store->folder(folderId);
    if (!f || f->expanded == expanded)
        return;
    f->expanded = expanded;
    (void)m_store->updateFolder(*f);
}

bool SessionManager::moveSession(const QString &sessionId, const QString &folderId, int position)
{
    return m_store && m_store->moveSession(sessionId, folderId, position).has_value();
}

QString SessionManager::localPath(const QUrl &url)
{
    return url.isLocalFile() ? QDir::toNativeSeparators(url.toLocalFile()) : url.toString();
}

// --- Test connection ---------------------------------------------------------------------------

void SessionManager::test(const QVariantMap &draft)
{
    cancelTest();
    QString password;
    Result<SessionInfo> info = infoFromDraft(draft, &password);
    if (!info) {
        emit testFinished(false, info.error().message);
        return;
    }
    m_testDraft = draft;
    m_testHostKey.reset();
    IDriver *driver = driverFor(info->driverId);
    QStringList startup;
    for (const StatementSpan &s : driver->dialect().split(info->options.startupScript))
        startup << s.in(info->options.startupScript).toString();

    m_testWorker = std::make_unique<ConnectionWorker>(driver);
    ConnectionWorker *worker = m_testWorker.get();
    connect(worker, &ConnectionWorker::opened, this, [this, worker] {
        const ServerInfo server = worker->serverInfo();
        finishTest(true, tr("Connected to %1 %2").arg(server.product, server.version));
    });
    connect(worker, &ConnectionWorker::openFailed, this,
            [this, name = info->name](const DbError &error) {
                // An SSH server not known yet: the dialog offers to trust it and test again.
                if (m_testTunnel)
                    m_testHostKey = m_testTunnel->unknownHostKey();
                finishTest(false, error.toString());
                if (m_testHostKey)
                    requestHostKey({}, name, *m_testHostKey);
            });
    emit testingChanged();

    // The secrets typed in the form; blank ones that are stored come from the keychain.
    QHash<QString, QString> typed{{secret::Password, password}};
    QList<QLatin1StringView> stored;
    const QLatin1StringView sshSecret = Session::sshSecretOf(*info);
    if (!sshSecret.isEmpty())
        typed.insert(
            sshSecret,
            draft.value(QStringLiteral("ssh")).toMap().value(QStringLiteral("secret")).toString());
    for (auto it = typed.cbegin(); it != typed.cend(); ++it) {
        const QLatin1StringView name = it.key() == secret::Password ? secret::Password : sshSecret;
        if (it.value().isEmpty() && !info->id.isEmpty() && m_secrets
            && info->secretMode(name) == SecretMode::Keychain)
            stored << name;
    }

    const auto go = [this, worker = QPointer(worker), info = *info, startup,
                     driver](const QHash<QString, QString> &values) {
        if (!worker || worker != m_testWorker.get())
            return;
        ConnectionParams params = info.params;
        params.password = values.value(secret::Password);
        // Through the SSH server, as the session would connect; its own tunnel, closed with
        // the test's connection.
        m_testTunnel.reset();
        if (Session::usesTunnel(info)) {
            SshTunnelConfig config = Session::tunnelConfig(info, *driver, m_knownHostsFile);
            config.password = values.value(secret::SshPassword);
            config.keyPassphrase = values.value(secret::SshKeyPassphrase);
            m_testTunnel = std::make_shared<SshTunnel>(config);
        }
        worker->open(params, startup, m_testTunnel);
    };
    readSecrets(m_secrets, info->id, stored, typed, go);
}

void SessionManager::finishTest(bool ok, const QString &message)
{
    m_testTunnel.reset(); // the worker still holds it until its connection closes
    if (m_testWorker)
        m_testWorker.release()->deleteLater(); // we are inside its signal
    emit testingChanged();
    emit testFinished(ok, message);
}

void SessionManager::cancelTest()
{
    if (!m_testWorker)
        return;
    // The connect may block for its timeout: let it end on its own and drop the answer.
    ConnectionWorker *worker = m_testWorker.release();
    m_testTunnel.reset();
    disconnect(worker, nullptr, this, nullptr);
    connect(worker, &ConnectionWorker::opened, worker, &QObject::deleteLater);
    connect(worker, &ConnectionWorker::openFailed, worker, &QObject::deleteLater);
    emit testingChanged();
}

// --- Import / export ---------------------------------------------------------------------------

QVariantMap SessionManager::inspectImport(const QUrl &file)
{
    return inspectImportPath(file.isLocalFile() ? file.toLocalFile() : file.toString());
}

namespace {

// "db.internal:5432/app", the socket or the file: where a session connects, for people.
QString endpointOf(const SessionInfo &s)
{
    const ConnectionParams &p = s.params;
    if (p.transport == ConnectionParams::Transport::Socket)
        return p.database.isEmpty() ? p.socketPath : p.socketPath + u'/' + p.database;
    if (p.host.isEmpty())
        return p.database;
    QString out = p.host;
    if (p.port != 0)
        out += u':' + QString::number(p.port);
    if (!p.database.isEmpty())
        out += u'/' + p.database;
    return out;
}

// "Prod/EU": the bundle folder path of a session.
QString folderPathOf(const ImportBundle &bundle, QString id)
{
    QStringList names;
    while (!id.isEmpty() && names.size() < 64) {
        const auto it = std::ranges::find_if(bundle.folders,
                                             [&id](const FolderInfo &f) { return f.id == id; });
        if (it == bundle.folders.cend())
            break;
        names.prepend(it->name);
        id = it->parentId;
    }
    return names.join(u'/');
}

ConflictPolicy policyFromName(const QString &name)
{
    if (name == u"replace")
        return ConflictPolicy::Replace;
    if (name == u"skip")
        return ConflictPolicy::Skip;
    return ConflictPolicy::KeepBoth;
}

} // namespace

QVariantList SessionManager::importSources() const
{
    QVariantList found;
    QVariantList others;
    const QList<ImportCandidate> candidates = owl::app::importCandidates();
    for (const ConnectionImporter *importer : connectionImporters()) {
        const QStringList patterns = importer->filePatterns();
        const QVariantMap base{
            {QStringLiteral("id"), importer->id()},
            {QStringLiteral("name"), importer->name()},
            {QStringLiteral("hint"), importer->fileHint()},
            {QStringLiteral("filters"),
             QStringList{QStringLiteral("%1 (%2)").arg(importer->name(), patterns.join(u' ')),
                         tr("All files (*)")}},
            {QStringLiteral("path"), QString()},
            {QStringLiteral("count"), 0}};
        bool any = false;
        for (const ImportCandidate &c : candidates) {
            if (c.importer != importer)
                continue;
            any = true;
            QVariantMap row = base;
            row.insert(QStringLiteral("path"), c.path);
            QFile f(c.path);
            if (!f.open(QIODevice::ReadOnly)) {
                row.insert(QStringLiteral("count"), -1);
                row.insert(QStringLiteral("error"), f.errorString());
            } else if (const Result<ImportBundle> read = importer->read(c.path, f.readAll())) {
                row.insert(QStringLiteral("count"), static_cast<int>(read->sessions.size()));
            } else {
                row.insert(QStringLiteral("count"), -1);
                row.insert(QStringLiteral("error"), read.error().message);
            }
            found.append(row);
        }
        if (!any)
            others.append(base);
    }
    return found + others;
}

QVariantMap SessionManager::inspectImportPath(const QString &path)
{
    m_pendingImport.reset();
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return result(false, tr("Cannot read %1: %2").arg(path, f.errorString()));
    const QByteArray bytes = f.readAll();
    const ConnectionImporter *importer = importerFor(path, bytes);
    if (!importer)
        return result(false,
                      tr("Not a connections file OwlSql knows (OwlSql, HeidiSQL, pgAdmin 4, "
                         "DBeaver, MySQL Workbench, .pgpass, .my.cnf)"));
    Result<ImportBundle> read = importer->read(path, bytes);
    if (!read)
        return result(false, read.error().message);
    ImportBundle bundle = std::move(*read);

    QVariantList rows;
    for (qsizetype i = 0; i < bundle.sessions.size(); ++i) {
        const ImportedSession &s = bundle.sessions.at(i);
        const IDriver *driver = m_drivers ? m_drivers->driver(s.info.driverId) : nullptr;
        const QString existing = m_store ? existingSessionFor(*m_store, s.info) : QString();
        const std::optional<SessionInfo> match
            = existing.isEmpty() ? std::nullopt : m_store->session(existing);
        rows.append(QVariantMap{
            {QStringLiteral("index"), static_cast<int>(i)},
            {QStringLiteral("name"), s.info.name},
            {QStringLiteral("driverId"), s.info.driverId},
            {QStringLiteral("driverName"), driver ? driver->displayName() : s.info.driverId},
            {QStringLiteral("endpoint"),
             s.info.ssh && Session::usesTunnel(s.info)
                 ? endpointOf(s.info) + tr(" via %1").arg(s.info.ssh->host)
                 : endpointOf(s.info)},
            {QStringLiteral("folder"), folderPathOf(bundle, s.info.folderId)},
            {QStringLiteral("hasPassword"), !s.password.isEmpty()},
            {QStringLiteral("status"),
             existing.isEmpty() ? QStringLiteral("new") : QStringLiteral("exists")},
            {QStringLiteral("existingName"), match ? match->name : QString()},
            // The same id: OwlSql's own export imported again, which updates it.
            {QStringLiteral("policy"),
             s.info.id.isEmpty() ? QStringLiteral("skip") : QStringLiteral("replace")},
            {QStringLiteral("warnings"), s.warnings}});
    }
    QVariantList skipped;
    for (const SkippedEntry &e : std::as_const(bundle.skipped))
        skipped.append(
            QVariantMap{{QStringLiteral("name"), e.name}, {QStringLiteral("reason"), e.reason}});

    QVariantMap out = result(true);
    out.insert(QStringLiteral("source"), importer->id());
    out.insert(QStringLiteral("sourceName"), importer->name());
    out.insert(QStringLiteral("keychain"), keychainAvailable());
    out.insert(QStringLiteral("rows"), rows);
    out.insert(QStringLiteral("skipped"), skipped);
    out.insert(QStringLiteral("warnings"), bundle.warnings);
    m_pendingImport = std::move(bundle);
    return out;
}

QStringList SessionManager::importFilters() const
{
    QStringList all;
    QStringList filters;
    for (const ConnectionImporter *importer : connectionImporters()) {
        const QStringList patterns = importer->filePatterns();
        filters << QStringLiteral("%1 (%2)").arg(importer->name(), patterns.join(u' '));
        for (const QString &p : patterns) {
            if (!all.contains(p))
                all << p;
        }
    }
    filters.prepend(tr("All supported (%1)").arg(all.join(u' ')));
    filters << tr("All files (*)");
    return filters;
}

QVariantMap SessionManager::applyImport(const QVariantList &rows, const QVariantMap &policies,
                                        const QString &folderId, const QString &newFolderName)
{
    if (!m_store || !m_pendingImport)
        return result(false, tr("Nothing to import"));
    ImportSelection selection;
    for (const QVariant &row : rows)
        selection.sessions.append(row.toInt());
    for (auto it = policies.cbegin(); it != policies.cend(); ++it)
        selection.policies.insert(it.key().toInt(), policyFromName(it.value().toString()));

    QString folderName;
    if (!folderId.isEmpty()) {
        const std::optional<FolderInfo> f = m_store->folder(folderId);
        if (!f)
            return result(false, tr("The folder was removed"));
        selection.parentFolderId = f->id;
        folderName = f->name;
    } else if (const QString name = newFolderName.trimmed(); !name.isEmpty()) {
        const QList<FolderInfo> folders = m_store->folders();
        const auto same = std::ranges::find_if(folders, [&name](const FolderInfo &f) {
            return f.parentId.isEmpty() && f.name == name;
        });
        if (same != folders.cend()) {
            selection.parentFolderId = same->id;
        } else {
            const Result<FolderInfo> added = m_store->addFolder(name, {});
            if (!added)
                return result(false, added.error().message);
            selection.parentFolderId = added->id;
        }
        folderName = name;
    }

    const Result<QList<SessionInfo>> written
        = owl::app::applyImport(*m_store, m_secrets, *m_pendingImport, selection);
    m_pendingImport.reset();
    if (!written)
        return result(false, written.error().message);

    QStringList ids;
    for (const SessionInfo &s : *written)
        ids << s.id;
    // Show the first one: its folders open.
    if (!written->isEmpty()) {
        for (QString id = written->first().folderId; !id.isEmpty();) {
            setFolderExpanded(id, true);
            const std::optional<FolderInfo> f = m_store->folder(id);
            id = f ? f->parentId : QString();
        }
    }
    QVariantMap out = result(true);
    out.insert(QStringLiteral("imported"), static_cast<int>(written->size()));
    out.insert(QStringLiteral("skipped"), static_cast<int>(rows.size() - written->size()));
    out.insert(QStringLiteral("ids"), ids);
    out.insert(QStringLiteral("folderName"), folderName);
    return out;
}

QVariantMap SessionManager::exportTo(const QUrl &file, const QStringList &sessionIds)
{
    if (!m_store)
        return result(false, tr("Nothing to export"));
    QList<SessionInfo> sessions;
    QSet<QString> folderIds;
    const QList<FolderInfo> allFolders = m_store->folders();
    for (const SessionInfo &s : m_store->sessions()) {
        if (!sessionIds.isEmpty() && !sessionIds.contains(s.id))
            continue;
        sessions.append(s);
        for (QString id = s.folderId; !id.isEmpty() && !folderIds.contains(id);) {
            folderIds.insert(id);
            const auto it
                = std::ranges::find_if(allFolders, [&](const FolderInfo &f) { return f.id == id; });
            id = it == allFolders.cend() ? QString() : it->parentId;
        }
    }
    QList<FolderInfo> folders;
    for (const FolderInfo &f : allFolders) {
        if (folderIds.contains(f.id))
            folders.append(f);
    }
    QFile out(file.isLocalFile() ? file.toLocalFile() : file.toString());
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return result(false, tr("Cannot write %1: %2").arg(out.fileName(), out.errorString()));
    out.write(exportSessions(folders, sessions).toJson(QJsonDocument::Indented));
    QVariantMap r = result(true);
    r.insert(QStringLiteral("exported"), static_cast<int>(sessions.size()));
    return r;
}

// --- Open sessions -----------------------------------------------------------------------------

Session *SessionManager::session(const QString &sessionId) const
{
    return m_open.value(sessionId);
}

void SessionManager::open(const QString &sessionId)
{
    if (Session *s = session(sessionId)) {
        setActiveSession(sessionId);
        if (s->state() == Session::State::Failed || s->state() == Session::State::Disconnected)
            s->connectToServer();
        else if (s->state() == Session::State::NeedsPassword)
            requestSecret(s);
        else if (const auto key = s->unknownHostKey();
                 key && s->state() == Session::State::NeedsHostKey)
            requestHostKey(sessionId, s->info().name, *key);
        return;
    }
    if (!m_store)
        return;
    const std::optional<SessionInfo> info = m_store->session(sessionId);
    if (!info) {
        emit sessionFailed(sessionId, tr("No such session"));
        return;
    }
    IDriver *driver = driverFor(info->driverId);
    if (!driver) {
        emit sessionFailed(sessionId, tr("The %1 driver is not available").arg(info->driverId));
        return;
    }
    auto *s = new Session(info.value(), driver, m_secrets, this);
    s->setSshKnownHostsFile(m_knownHostsFile);
    m_open.insert(sessionId, s);
    m_openOrder.append(sessionId);
    connect(s, &Session::stateChanged, this, [this, sessionId] {
        m_model->refreshStates();
        emit sessionStateChanged(sessionId);
        if (sessionId == m_active)
            emit activeSessionChanged();
    });
    connect(s, &Session::passwordRequired, this, [this, s] { requestSecret(s); });
    connect(s, &Session::hostKeyUnknown, this, [this, s, sessionId] {
        if (const std::optional<SshHostKey> key = s->unknownHostKey())
            requestHostKey(sessionId, s->info().name, *key);
    });
    connect(s, &Session::connected, this, [this, sessionId] {
        if (m_store)
            (void)m_store->markUsed(sessionId);
    });
    connect(s, &Session::failed, this, [this, sessionId](const DbError &error) {
        emit sessionFailed(sessionId, error.toString());
    });
    connect(s, &Session::statementLogged, this,
            [this, sessionId](const LogEvent &event, const QString &connection) {
                emit statementLogged(sessionId, connection, event);
            });
    connect(s, &Session::noticeLogged, this,
            [this, sessionId](const ServerMessage &message, const QString &connection) {
                emit noticeLogged(sessionId, connection, message);
            });
    connect(s, &Session::infoChanged, this, [this, s] {
        if (m_store)
            (void)m_store->saveSession(s->info());
    });
    emit openSessionsChanged();
    setActiveSession(sessionId);
    m_model->refreshStates();
    s->connectToServer();
}

void SessionManager::requestSecret(const Session *session)
{
    const SessionInfo &info = session->info();
    const QLatin1StringView asking = session->askingFor();
    QString title = tr("Password for %1").arg(info.name);
    if (info.ssh && asking == secret::SshPassword) {
        title = tr("SSH password for %1")
                    .arg(info.ssh->user.isEmpty() ? info.ssh->host
                                                  : info.ssh->user + u'@' + info.ssh->host);
    } else if (info.ssh && asking == secret::SshKeyPassphrase) {
        title = tr("Passphrase for %1").arg(info.ssh->keyFile);
    }
    emit passwordRequested(info.id, info.name, title);
}

void SessionManager::requestHostKey(const QString &requestId, const QString &name,
                                    const SshHostKey &key)
{
    const QString host
        = key.port == 22 ? key.host : QStringLiteral("%1:%2").arg(key.host).arg(key.port);
    emit hostKeyRequested(requestId, name, host, key.type, key.fingerprint);
}

void SessionManager::trustHostKey(const QString &requestId)
{
    if (!requestId.isEmpty()) {
        if (Session *s = session(requestId))
            s->trustHostKey();
        return;
    }
    const std::optional<SshHostKey> key = std::exchange(m_testHostKey, std::nullopt);
    if (!key)
        return;
    if (const Result<void> r = SshTunnel::trustHostKey(m_knownHostsFile, *key); !r) {
        emit testFinished(false, r.error().message);
        return;
    }
    test(m_testDraft);
}

void SessionManager::providePassword(const QString &sessionId, const QString &password,
                                     bool remember) const
{
    if (Session *s = session(sessionId))
        s->providePassword(password, remember);
}

void SessionManager::requestClose(const QString &sessionId)
{
    if (const int n = openTransactions(sessionId); n > 0)
        emit closeConfirmationNeeded(sessionId, n);
    else
        close(sessionId);
}

int SessionManager::openTransactions(const QString &sessionId) const
{
    int n = 0;
    for (auto it = m_open.cbegin(); it != m_open.cend(); ++it) {
        if (sessionId.isEmpty() || it.key() == sessionId)
            n += it.value()->openTransactions();
    }
    return n;
}

QString SessionManager::currentDatabase(const QString &sessionId) const
{
    return m_currentDatabases.value(sessionId);
}

void SessionManager::setCurrentDatabase(const QString &sessionId, const QString &database)
{
    const Session *s = m_open.value(sessionId);
    // SQLite's "main" is not something to connect to: one database per file.
    if (!s || !s->driver() || !s->driver()->capabilities().has(Capability::MultipleDatabases)
        || m_currentDatabases.value(sessionId) == database)
        return;
    m_currentDatabases.insert(sessionId, database);
    emit currentDatabaseChanged(sessionId, database);
}

void SessionManager::close(const QString &sessionId)
{
    Session *s = m_open.take(sessionId);
    if (!s)
        return;
    m_openOrder.removeAll(sessionId);
    m_currentDatabases.remove(sessionId);
    s->disconnect(this);
    s->disconnectFromServer();
    s->deleteLater();
    emit openSessionsChanged();
    if (m_active == sessionId)
        setActiveSession(m_openOrder.isEmpty() ? QString() : m_openOrder.last());
    m_model->refreshStates();
    emit sessionStateChanged(sessionId);
}

QString SessionManager::state(const QString &sessionId) const
{
    const Session *s = session(sessionId);
    return s ? stateName(s->state()) : QString();
}

QVariantMap SessionManager::info(const QString &sessionId) const
{
    if (sessionId.isEmpty())
        return {};
    SessionInfo info;
    QString error;
    ServerInfo server;
    if (const Session *s = session(sessionId)) {
        info = s->info();
        error = s->lastError().message;
        server = s->serverInfo();
    } else if (m_store) {
        if (std::optional<SessionInfo> stored = m_store->session(sessionId))
            info = *stored;
    }
    if (info.id.isEmpty())
        return {};
    const IDriver *driver = driverFor(info.driverId);
    return {
        {QStringLiteral("id"), info.id},
        {QStringLiteral("name"), info.name},
        {QStringLiteral("level"), safetyLevelName(info.safetyLevel)},
        {QStringLiteral("tag"), info.color.isEmpty() ? defaultTag(info.safetyLevel) : info.color},
        {QStringLiteral("state"), state(sessionId)},
        {QStringLiteral("error"), error},
        {QStringLiteral("product"), server.product},
        {QStringLiteral("version"), server.version},
        {QStringLiteral("driverName"), driver ? driver->displayName() : info.driverId},
        {QStringLiteral("driverId"), info.driverId},
        // The SSH server a tunneled session goes through; empty without a tunnel.
        {QStringLiteral("via"), info.ssh && Session::usesTunnel(info) ? info.ssh->host : QString()},
        // Several databases per session (PostgreSQL, MySQL); SQLite's are attached ones.
        {QStringLiteral("multipleDatabases"),
         driver && driver->capabilities().has(Capability::MultipleDatabases)},
        // Tables live in schemas (PostgreSQL), not straight in a database.
        {QStringLiteral("schemas"), driver && driver->capabilities().has(Capability::Schemas)}};
}

} // namespace owl::app

namespace owl::app {

const IDialect *SessionManager::dialectOf(const QString &sessionId) const
{
    if (const Session *s = session(sessionId))
        return &s->driver()->dialect();
    if (!m_store)
        return nullptr;
    const std::optional<SessionInfo> info = m_store->session(sessionId);
    const IDriver *driver = info ? driverFor(info->driverId) : nullptr;
    return driver ? &driver->dialect() : nullptr;
}

SafetyLevel SessionManager::safetyLevelOf(const QString &sessionId) const
{
    if (const Session *s = session(sessionId))
        return s->info().safetyLevel;
    const std::optional<SessionInfo> info = m_store ? m_store->session(sessionId) : std::nullopt;
    return info ? info->safetyLevel : SafetyLevel::Dev;
}

} // namespace owl::app
