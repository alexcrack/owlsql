// SPDX-License-Identifier: GPL-3.0-or-later
#include "objecttreemodel.h"

#include "session.h"
#include "sessionlistmodel.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "uistate.h"

#include <algorithm>
#include <utility>

namespace owl::app {

namespace {

constexpr auto expandedKey = "objectTree.expanded";
constexpr auto collapsedFoldersKey = "objectTree.collapsedFolders"; // folders start expanded
constexpr auto currentKey = "objectTree.current";
// The database made current in each session, by session id: current again after a restart.
constexpr auto currentDatabasesKey = "objectTree.currentDatabases";

// "~52k" for a row estimate.
QString rowBadge(qint64 rows)
{
    if (rows < 1000)
        return QString::number(rows);
    if (rows < 1000000)
        return QStringLiteral("~%1k").arg(
            QString::number(static_cast<double>(rows) / 1000.0, 'f', rows < 10000 ? 1 : 0));
    return QStringLiteral("~%1M").arg(
        QString::number(static_cast<double>(rows) / 1000000.0, 'f', rows < 10000000 ? 1 : 0));
}

} // namespace

struct ObjectTreeModel::Node
{
    enum class Type : quint8 { Root, Folder, Session, Object, Message };

    Type type = Type::Root;
    Node *parent = nullptr;
    int row = 0;
    std::vector<std::unique_ptr<Node>> children;

    QString id; // folder / session id
    QString sessionId; // objects, messages
    QString name; // folder / session name, message text
    ObjectPath path;
    ObjectNode object;
    bool loaded = false;
    bool loading = false;
    bool error = false; // message rows

    QString key() const
    {
        switch (type) {
        case Type::Folder:
            return QStringLiteral("f:") + id;
        case Type::Session:
            return QStringLiteral("s:") + id;
        case Type::Object:
            return QStringLiteral("o:%1|%2").arg(sessionId, path.toString());
        case Type::Message:
            return parent ? parent->key() + QStringLiteral("|message") : QString();
        case Type::Root:
            break;
        }
        return {};
    }

    Node *add(std::unique_ptr<Node> child)
    {
        child->parent = this;
        child->row = static_cast<int>(children.size());
        children.push_back(std::move(child));
        return children.back().get();
    }
};

ObjectTreeModel::ObjectTreeModel(SessionStore *store, SessionManager *sessions, UiState *uiState,
                                 QObject *parent)
    : QAbstractItemModel(parent)
    , m_store(store)
    , m_sessions(sessions)
    , m_uiState(uiState)
    , m_root(std::make_unique<Node>())
{
    if (m_uiState) {
        const QStringList keys = m_uiState->value(QLatin1String(expandedKey)).toStringList();
        m_expanded = QSet<QString>(keys.cbegin(), keys.cend());
        const QStringList folders
            = m_uiState->value(QLatin1String(collapsedFoldersKey)).toStringList();
        m_collapsedFolders = QSet<QString>(folders.cbegin(), folders.cend());
    }
    if (m_store)
        connect(m_store, &SessionStore::changed, this, &ObjectTreeModel::rebuildTop);
    if (m_sessions)
        connect(m_sessions, &SessionManager::sessionStateChanged, this,
                &ObjectTreeModel::sessionStateChanged);
    if (m_sessions)
        connect(m_sessions, &SessionManager::currentDatabaseChanged, this,
                &ObjectTreeModel::currentDatabaseChanged);
    rebuildTop();
}

ObjectTreeModel::~ObjectTreeModel() = default;

// --- QAbstractItemModel ------------------------------------------------------------------------

ObjectTreeModel::Node *ObjectTreeModel::nodeOf(const QModelIndex &index) const
{
    return index.isValid() ? static_cast<Node *>(index.internalPointer()) : m_root.get();
}

QModelIndex ObjectTreeModel::indexOf(const Node *node) const
{
    if (!node || node == m_root.get())
        return {};
    return createIndex(node->row, 0, const_cast<Node *>(node));
}

QModelIndex ObjectTreeModel::index(int row, int column, const QModelIndex &parent) const
{
    const Node *p = nodeOf(parent);
    if (column != 0 || row < 0 || std::cmp_greater_equal(row, p->children.size()))
        return {};
    return createIndex(row, 0, p->children.at(static_cast<size_t>(row)).get());
}

QModelIndex ObjectTreeModel::parent(const QModelIndex &child) const
{
    const Node *n = nodeOf(child);
    return n && n->parent ? indexOf(n->parent) : QModelIndex();
}

int ObjectTreeModel::rowCount(const QModelIndex &parent) const
{
    return parent.column() > 0 ? 0 : static_cast<int>(nodeOf(parent)->children.size());
}

int ObjectTreeModel::columnCount(const QModelIndex &) const
{
    return 1;
}

bool ObjectTreeModel::hasChildren(const QModelIndex &parent) const
{
    const Node *n = nodeOf(parent);
    switch (n->type) {
    case Node::Type::Root:
    case Node::Type::Folder:
        return !n->children.empty();
    case Node::Type::Session:
        return true; // its databases, once connected
    case Node::Type::Object:
        return n->object.hasChildren;
    case Node::Type::Message:
        return false;
    }
    return false;
}

bool ObjectTreeModel::canFetchMore(const QModelIndex &parent) const
{
    const Node *n = nodeOf(parent);
    return parent.isValid() && n->children.empty() && !n->loaded
        && (n->type == Node::Type::Session
            || (n->type == Node::Type::Object && n->object.hasChildren));
}

void ObjectTreeModel::fetchMore(const QModelIndex &) { }

QHash<int, QByteArray> ObjectTreeModel::roleNames() const
{
    return {{Qt::DisplayRole, "display"},
            {NodeTypeRole, "nodeType"},
            {NameRole, "name"},
            {IconRole, "icon"},
            {KindRole, "kind"},
            {BadgeRole, "badge"},
            {TooltipRole, "tooltip"},
            {SystemRole, "isSystem"},
            {LevelRole, "level"},
            {TagRole, "tag"},
            {StateRole, "sessionState"},
            {ErrorRole, "isError"},
            {LoadingRole, "isLoading"},
            {SessionIdRole, "sessionId"},
            {KeyRole, "key"}};
}

// Every role has a value of its type on every row: QML delegates bind them to typed required
// properties.
QVariant ObjectTreeModel::data(const QModelIndex &index, int role) const
{
    QVariant value = rawData(index, role);
    if (value.isValid() || !index.isValid() || (role < NodeTypeRole && role != Qt::DisplayRole))
        return value;
    switch (role) {
    case SystemRole:
    case ErrorRole:
    case LoadingRole:
        return false;
    default:
        return QString();
    }
}

QVariant ObjectTreeModel::rawData(const QModelIndex &index, int role) const
{
    const Node *n = nodeOf(index);
    if (!index.isValid() || !n)
        return {};
    if (role == KeyRole)
        return n->key();
    if (role == SessionIdRole)
        return n->type == Node::Type::Session ? n->id : n->sessionId;

    switch (n->type) {
    case Node::Type::Folder:
        if (role == NodeTypeRole)
            return QStringLiteral("folder");
        if (role == NameRole || role == Qt::DisplayRole)
            return n->name;
        if (role == IconRole)
            return QStringLiteral("folder");
        return {};
    case Node::Type::Session: {
        if (role == NodeTypeRole)
            return QStringLiteral("session");
        if (role == IconRole)
            return QStringLiteral("database");
        const QVariantMap info = m_sessions ? m_sessions->info(n->id) : QVariantMap();
        switch (role) {
        case Qt::DisplayRole:
        case NameRole:
            return info.value(QStringLiteral("name"), n->name);
        case LevelRole:
            return info.value(QStringLiteral("level"));
        case TagRole:
            return info.value(QStringLiteral("tag"));
        case StateRole:
            return info.value(QStringLiteral("state"));
        case BadgeRole:
            return info.value(QStringLiteral("state")).toString() == u"connected"
                ? QString(info.value(QStringLiteral("product")).toString() + u' '
                          + info.value(QStringLiteral("version")).toString())
                : QString();
        case TooltipRole:
            return info.value(QStringLiteral("error")).toString().isEmpty()
                ? info.value(QStringLiteral("driverName"))
                : info.value(QStringLiteral("error"));
        default:
            return {};
        }
    }
    case Node::Type::Object: {
        const ObjectNode &o = n->object;
        switch (role) {
        case NodeTypeRole:
            return QStringLiteral("object");
        case Qt::DisplayRole:
        case NameRole:
            return o.displayName;
        case IconRole:
            return o.icon;
        case KindRole:
            return o.ref.kind;
        case SystemRole:
            return o.isSystem;
        case BadgeRole:
            if (o.badges.contains(QStringLiteral("rows")))
                return rowBadge(o.badges.value(QStringLiteral("rows")).toLongLong());
            if (o.badges.contains(QStringLiteral("type")) && o.ref.kind == kind::Column)
                return o.badges.value(QStringLiteral("type"));
            if (o.ref.kind == kind::Database && m_sessions) {
                // The one the user made current in the tree, else the connection's own.
                const QString current = m_sessions->currentDatabase(n->sessionId);
                if (!current.isEmpty())
                    return current == o.ref.name ? tr("current") : QString();
            }
            if (o.badges.value(QStringLiteral("current")).toBool())
                return tr("current");
            return {};
        case TooltipRole: {
            QStringList lines;
            for (const char *key : {"comment", "definition", "type", "version", "engine", "file"}) {
                const QString v = o.badges.value(QLatin1String(key)).toString();
                if (!v.isEmpty())
                    lines << v;
            }
            return lines.join(u'\n');
        }
        default:
            return {};
        }
    }
    case Node::Type::Message:
        switch (role) {
        case NodeTypeRole:
            return QStringLiteral("message");
        case Qt::DisplayRole:
        case NameRole:
        case TooltipRole:
            return n->name;
        case ErrorRole:
            return n->error;
        case LoadingRole:
            return n->loading;
        default:
            return {};
        }
    case Node::Type::Root:
        break;
    }
    return {};
}

// --- Folders and sessions ----------------------------------------------------------------------

void ObjectTreeModel::rebuildTop()
{
    const QList<FolderInfo> folders = m_store ? m_store->folders() : QList<FolderInfo>();
    const QList<SessionInfo> sessions = m_store ? m_store->sessions() : QList<SessionInfo>();

    // The layout the store wants and the one shown, as keys in tree order.
    QStringList wanted;
    std::function<void(const QString &)> plan = [&](const QString &folderId) {
        for (const FolderInfo &f : folders) {
            if (f.parentId == folderId) {
                wanted << QStringLiteral("f:") + f.id;
                plan(f.id);
                wanted << QStringLiteral("end");
            }
        }
        for (const SessionInfo &s : sessions) {
            if (s.folderId == folderId)
                wanted << QStringLiteral("s:") + s.id;
        }
    };
    plan({});
    QStringList shown;
    std::function<void(const Node *)> walk = [&](const Node *n) {
        for (const auto &c : n->children) {
            shown << c->key();
            if (c->type == Node::Type::Folder) {
                walk(c.get());
                shown << QStringLiteral("end");
            }
        }
    };
    walk(m_root.get());

    QHash<QString, QString> names;
    for (const FolderInfo &f : folders)
        names.insert(QStringLiteral("f:") + f.id, f.name);
    for (const SessionInfo &s : sessions)
        names.insert(QStringLiteral("s:") + s.id, s.name);

    if (wanted == shown) { // only names, colors or levels changed
        std::function<void(Node *)> update = [&](Node *n) {
            for (const auto &c : n->children) {
                c->name = names.value(c->key());
                const QModelIndex i = indexOf(c.get());
                emit dataChanged(i, i);
                if (c->type == Node::Type::Folder)
                    update(c.get());
            }
        };
        update(m_root.get());
        return;
    }

    // The structure changed: rebuild, keeping each session's loaded subtree.
    std::map<QString, std::unique_ptr<Node>> kept;
    std::function<void(Node *)> take = [&](Node *n) {
        for (auto &c : n->children) {
            if (c->type == Node::Type::Folder)
                take(c.get());
            else if (c->type == Node::Type::Session)
                kept[c->id] = std::move(c);
        }
    };
    beginResetModel();
    take(m_root.get());
    m_root = std::make_unique<Node>();
    std::function<void(Node *, const QString &)> build
        = [&](Node *parentNode, const QString &folderId) {
              for (const FolderInfo &f : folders) {
                  if (f.parentId != folderId)
                      continue;
                  auto folder = std::make_unique<Node>();
                  folder->type = Node::Type::Folder;
                  folder->id = f.id;
                  folder->name = f.name;
                  build(parentNode->add(std::move(folder)), f.id);
              }
              for (const SessionInfo &s : sessions) {
                  if (s.folderId != folderId)
                      continue;
                  std::unique_ptr<Node> session;
                  if (auto it = kept.find(s.id); it != kept.end()) {
                      session = std::move(it->second);
                  } else {
                      session = std::make_unique<Node>();
                      session->type = Node::Type::Session;
                      session->id = s.id;
                  }
                  session->name = s.name;
                  parentNode->add(std::move(session));
              }
          };
    build(m_root.get(), {});
    endResetModel();
    requestExpansions(m_root.get());
}

ObjectTreeModel::Node *ObjectTreeModel::sessionNode(const QString &sessionId) const
{
    std::function<Node *(Node *)> find = [&](Node *n) -> Node * {
        for (const auto &c : n->children) {
            if (c->type == Node::Type::Session && c->id == sessionId)
                return c.get();
            if (c->type == Node::Type::Folder) {
                if (Node *found = find(c.get()))
                    return found;
            }
        }
        return nullptr;
    };
    return find(m_root.get());
}

ObjectTreeModel::Node *ObjectTreeModel::findObject(const QString &sessionId,
                                                   const ObjectPath &path) const
{
    Node *n = sessionNode(sessionId);
    for (const ObjectRef &part : path.parts) {
        if (!n)
            return nullptr;
        Node *next = nullptr;
        for (const auto &c : n->children) {
            if (c->type == Node::Type::Object && c->object.ref == part) {
                next = c.get();
                break;
            }
        }
        n = next;
    }
    return n;
}

void ObjectTreeModel::currentDatabaseChanged(const QString &sessionId)
{
    const QString database = m_sessions ? m_sessions->currentDatabase(sessionId) : QString();
    if (m_uiState && !database.isEmpty()) {
        QVariantMap current = m_uiState->value(QLatin1String(currentDatabasesKey)).toMap();
        if (current.value(sessionId).toString() != database) {
            current.insert(sessionId, database);
            m_uiState->setValue(QLatin1String(currentDatabasesKey), current);
        }
    }
    const Node *node = sessionNode(sessionId);
    if (!node)
        return;
    for (const auto &child : node->children) {
        if (child->type == Node::Type::Object && child->object.ref.kind == kind::Database) {
            const QModelIndex index = indexOf(child.get());
            emit dataChanged(index, index, {BadgeRole});
        }
    }
}

void ObjectTreeModel::sessionStateChanged(const QString &sessionId)
{
    Node *node = sessionNode(sessionId);
    if (!node)
        return;
    const QModelIndex index = indexOf(node);
    emit dataChanged(index, index);
    const QString state = m_sessions->state(sessionId);
    const bool wanted = isExpanded(node) || !node->children.empty();
    if (state == u"connected") {
        // Opened here or anywhere else (Welcome tab, a script): show its databases.
        emit expandRequested(index);
        if (!node->loaded && !node->loading)
            load(node);
    } else if (state == u"connecting") {
        if (wanted)
            showMessage(node, tr("Connecting…"), false, true);
    } else if (state == u"needsPassword") {
        if (wanted)
            showMessage(node, tr("Waiting for the password…"), false, true);
    } else if (state == u"needsHostKey") {
        if (wanted)
            showMessage(node, tr("Waiting for the SSH host key to be trusted…"), false, true);
    } else if (state == u"failed") {
        node->loaded = false;
        node->loading = false;
        showMessage(node, m_sessions->info(sessionId).value(QStringLiteral("error")).toString(),
                    true, false);
    } else { // closed
        node->loaded = false;
        node->loading = false;
        clearChildren(node);
        emit collapseRequested(index);
    }
}

// --- Loading -----------------------------------------------------------------------------------

CatalogCache *ObjectTreeModel::cacheFor(const QString &sessionId, const ObjectPath &path)
{
    Session *s = m_sessions ? m_sessions->session(sessionId) : nullptr;
    if (!s || s->state() != Session::State::Connected)
        return nullptr;
    const QString database = path.find(kind::Database);
    CatalogCache *cache = database.isEmpty() ? s->catalog() : s->catalogFor(database);
    if (cache)
        watch(cache, sessionId);
    return cache;
}

void ObjectTreeModel::watch(CatalogCache *cache, const QString &sessionId)
{
    if (m_caches.contains(cache))
        return;
    m_caches.insert(cache, sessionId);
    connect(cache, &CatalogCache::loaded, this,
            [this, cache](CatalogCache::What what, const ObjectPath &path) {
                cacheLoaded(cache, what, path);
            });
    connect(cache, &CatalogCache::loadFailed, this,
            [this, cache](CatalogCache::What what, const ObjectPath &path, const DbError &error) {
                cacheFailed(cache, what, path, error);
            });
    connect(cache, &CatalogCache::invalidated, this,
            [this, cache](const ObjectPath &path) { cacheInvalidated(cache, path); });
    connect(cache, &QObject::destroyed, this, [this, cache] { m_caches.remove(cache); });
}

void ObjectTreeModel::load(Node *node)
{
    const bool isSession = node->type == Node::Type::Session;
    const QString sessionId = isSession ? node->id : node->sessionId;
    const ObjectPath path = isSession ? ObjectPath{} : node->path;
    CatalogCache *cache = cacheFor(sessionId, path);
    if (!cache) {
        if (isSession) {
            m_sessions->open(sessionId); // its state changes bring the children
            return;
        }
        showMessage(node, tr("Not connected"), true, false);
        return;
    }
    if (const std::optional<QList<ObjectNode>> cached = cache->children(path)) {
        fill(node, *cached);
        return;
    }
    node->loading = true;
    showMessage(node, tr("Loading…"), false, true);
    cache->loadChildren(path);
}

void ObjectTreeModel::fill(Node *node, const QList<ObjectNode> &children)
{
    clearChildren(node);
    node->loading = false;
    node->loaded = true;
    const bool isSession = node->type == Node::Type::Session;
    const QString sessionId = isSession ? node->id : node->sessionId;
    Session *session = m_sessions ? m_sessions->session(sessionId) : nullptr;

    std::vector<std::unique_ptr<Node>> rows;
    for (const ObjectNode &o : children) {
        if (isSession && o.ref.kind == kind::Database && session
            && !session->isDatabaseVisible(o.ref.name))
            continue; // hidden by the session's "visible databases"
        auto child = std::make_unique<Node>();
        child->type = Node::Type::Object;
        child->sessionId = sessionId;
        child->path = (isSession ? ObjectPath{} : node->path).child(o.ref);
        child->object = o;
        rows.push_back(std::move(child));
    }
    if (rows.empty()) {
        showMessage(node, tr("Empty"), false, false);
        return;
    }
    // The session's databases are listed: the one current before (a restart, a reconnect) is
    // current again, if it is still there.
    QString remembered;
    if (isSession && m_uiState && m_sessions && m_sessions->currentDatabase(sessionId).isEmpty())
        remembered = m_uiState->value(QLatin1String(currentDatabasesKey))
                         .toMap()
                         .value(sessionId)
                         .toString();
    const bool listed = !remembered.isEmpty() && std::ranges::any_of(rows, [&](const auto &r) {
        return r->object.ref.kind == kind::Database && r->object.ref.name == remembered;
    });
    beginInsertRows(indexOf(node), 0, static_cast<int>(rows.size()) - 1);
    for (auto &r : rows)
        node->add(std::move(r));
    endInsertRows();
    if (listed)
        m_sessions->setCurrentDatabase(sessionId, remembered);
    requestExpansions(node);
    requestCurrent(node);
}

void ObjectTreeModel::showMessage(Node *node, const QString &text, bool error, bool loading)
{
    clearChildren(node);
    auto message = std::make_unique<Node>();
    message->type = Node::Type::Message;
    message->sessionId = node->type == Node::Type::Session ? node->id : node->sessionId;
    message->name = text;
    message->error = error;
    message->loading = loading;
    beginInsertRows(indexOf(node), 0, 0);
    node->add(std::move(message));
    endInsertRows();
}

void ObjectTreeModel::clearChildren(Node *node)
{
    if (node->children.empty())
        return;
    beginRemoveRows(indexOf(node), 0, static_cast<int>(node->children.size()) - 1);
    node->children.clear();
    endRemoveRows();
}

void ObjectTreeModel::cacheLoaded(CatalogCache *cache, CatalogCache::What what,
                                  const ObjectPath &path)
{
    if (what != CatalogCache::What::Children)
        return;
    const QString sessionId = m_caches.value(cache);
    Node *node = path.isRoot() ? sessionNode(sessionId) : findObject(sessionId, path);
    if (node && node->loading)
        fill(node, cache->children(path).value_or(QList<ObjectNode>{}));
}

void ObjectTreeModel::cacheFailed(CatalogCache *cache, CatalogCache::What what,
                                  const ObjectPath &path, const DbError &error)
{
    if (what != CatalogCache::What::Children)
        return;
    const QString sessionId = m_caches.value(cache);
    Node *node = path.isRoot() ? sessionNode(sessionId) : findObject(sessionId, path);
    if (!node)
        return;
    node->loading = false;
    showMessage(node, error.message, true, false);
}

void ObjectTreeModel::cacheInvalidated(CatalogCache *cache, const ObjectPath &path)
{
    const QString sessionId = m_caches.value(cache);
    Session *session = m_sessions ? m_sessions->session(sessionId) : nullptr;
    QList<Node *> affected;
    if (!path.isRoot()) {
        affected << findObject(sessionId, path);
    } else if (session && cache == session->catalog()) {
        affected << sessionNode(sessionId); // the whole meta catalog
    } else if (Node *s = sessionNode(sessionId)) {
        // A per-database catalog: its database's subtree.
        for (const auto &c : s->children) {
            if (c->type == Node::Type::Object && c->object.ref.kind == kind::Database && session
                && session->catalogFor(c->object.ref.name) == cache)
                affected << c.get();
        }
    }
    for (Node *node : std::as_const(affected)) {
        if (!node || !node->loaded)
            continue;
        node->loaded = false;
        clearChildren(node);
        if (isExpanded(node))
            load(node);
    }
}

// --- Expansion ---------------------------------------------------------------------------------

bool ObjectTreeModel::isExpanded(const Node *node) const
{
    if (node->type == Node::Type::Folder)
        return !m_collapsedFolders.contains(node->id);
    return m_expanded.contains(node->key());
}

void ObjectTreeModel::remember(const Node *node, bool expanded)
{
    if (node->type == Node::Type::Message || isExpanded(node) == expanded)
        return;
    const bool folder = node->type == Node::Type::Folder;
    QSet<QString> &set = folder ? m_collapsedFolders : m_expanded;
    const QString key = folder ? node->id : node->key();
    if (expanded != folder)
        set.insert(key);
    else
        set.remove(key);
    if (m_uiState) {
        QStringList keys(set.cbegin(), set.cend());
        keys.sort();
        m_uiState->setValue(QLatin1String(folder ? collapsedFoldersKey : expandedKey), keys);
    }
}

// Asks the view to expand the remembered nodes among `parent`'s children, and below them. Only
// loaded nodes and folders: re-expanding never opens a connection.
void ObjectTreeModel::requestExpansions(Node *parent)
{
    for (const auto &c : parent->children) {
        if (!isExpanded(c.get()))
            continue;
        const bool canShow = c->type == Node::Type::Folder || c->loaded
            || (c->type == Node::Type::Object && c->object.hasChildren);
        if (!canShow)
            continue;
        // The view answers by calling expand(), which may fill `c` (and recurse) right away.
        const bool wasLoaded = c->loaded;
        emit expandRequested(indexOf(c.get()));
        if (c->type == Node::Type::Folder || wasLoaded)
            requestExpansions(c.get());
    }
}

void ObjectTreeModel::expand(const QModelIndex &index)
{
    Node *node = nodeOf(index);
    if (!index.isValid() || !node)
        return;
    remember(node, true);
    switch (node->type) {
    case Node::Type::Folder:
        requestExpansions(node);
        break;
    case Node::Type::Session: {
        const QString state = m_sessions->state(node->id);
        if (state.isEmpty() || state == u"failed") {
            showMessage(node, tr("Connecting…"), false, true);
            m_sessions->open(node->id);
        } else if (state == u"connected" && !node->loaded && !node->loading) {
            load(node);
        }
        break;
    }
    case Node::Type::Object:
        if (!node->loaded && !node->loading)
            load(node);
        break;
    default:
        break;
    }
}

void ObjectTreeModel::collapse(const QModelIndex &index)
{
    if (Node *node = nodeOf(index); index.isValid() && node)
        remember(node, false);
}

void ObjectTreeModel::refresh(const QModelIndex &index)
{
    Node *node = nodeOf(index);
    if (!index.isValid() || !node)
        return;
    if (node->type == Node::Type::Session) {
        if (Session *s = m_sessions->session(node->id); s && s->catalog()) {
            s->catalog()->invalidate({});
            return;
        }
        expand(index);
        return;
    }
    if (node->type != Node::Type::Object)
        return;
    if (CatalogCache *cache = cacheFor(node->sessionId, node->path))
        cache->invalidate(node->path); // → cacheInvalidated reloads it
}

// Asks the view to select the remembered current row if it is among the loaded rows below
// `parent` (once: then it is the view's again).
void ObjectTreeModel::requestCurrent(const Node *parent)
{
    if (m_pendingCurrent.isEmpty())
        return;
    std::function<const Node *(const Node *)> find = [&](const Node *n) -> const Node * {
        for (const auto &c : n->children) {
            if (c->key() == m_pendingCurrent)
                return c.get();
            if (const Node *found = find(c.get()))
                return found;
        }
        return nullptr;
    };
    if (const Node *found = find(parent)) {
        m_pendingCurrent.clear();
        emit currentRequested(indexOf(found));
    }
}

void ObjectTreeModel::restoreExpansion()
{
    // A new view (or a cleared filter) gets the current row back too.
    if (m_uiState)
        m_pendingCurrent = m_uiState->value(QLatin1String(currentKey)).toString();
    requestExpansions(m_root.get());
    requestCurrent(m_root.get());
}

bool ObjectTreeModel::isSessionRemembered(const QString &sessionId) const
{
    return m_expanded.contains(QStringLiteral("s:") + sessionId);
}

void ObjectTreeModel::setCurrent(const QModelIndex &index)
{
    const Node *node = nodeOf(index);
    if (!index.isValid() || !node || node->type == Node::Type::Message)
        return;
    m_pendingCurrent.clear(); // the user moved on
    if (m_uiState)
        m_uiState->setValue(QLatin1String(currentKey), node->key());
}

bool ObjectTreeModel::isRemembered(const QModelIndex &index) const
{
    const Node *node = nodeOf(index);
    return index.isValid() && node && isExpanded(node);
}

ObjectPath ObjectTreeModel::pathOf(const QModelIndex &index) const
{
    const Node *node = nodeOf(index);
    return index.isValid() && node && node->type == Node::Type::Object ? node->path : ObjectPath{};
}

QString ObjectTreeModel::sessionOf(const QModelIndex &index) const
{
    const Node *node = nodeOf(index);
    if (!index.isValid() || !node)
        return {};
    return node->type == Node::Type::Session ? node->id : node->sessionId;
}

} // namespace owl::app
