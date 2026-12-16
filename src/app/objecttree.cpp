// SPDX-License-Identifier: GPL-3.0-or-later
#include "objecttree.h"

#include "appcontext.h"
#include "objecttreemodel.h"
#include "uistate.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QSortFilterProxyModel>

namespace owl::app {

namespace {
constexpr auto showSystemKey = "objectTree.showSystem";
}

// Name filter (a match keeps its parents and its children) plus hiding system objects and
// everything below them.
class ObjectTreeFilter : public QSortFilterProxyModel
{
public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

    bool showSystem = false;

    void setShowSystem(bool show)
    {
        beginFilterChange();
        showSystem = show;
        endFilterChange(Direction::Rows);
    }

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override
    {
        if (!showSystem) {
            for (QModelIndex i = sourceModel()->index(sourceRow, 0, sourceParent); i.isValid();
                 i = i.parent()) {
                if (i.data(ObjectTreeModel::SystemRole).toBool())
                    return false;
            }
        }
        if (QSortFilterProxyModel::filterAcceptsRow(sourceRow, sourceParent))
            return true;
        // Below a match: a matching table shows its columns (autoAcceptChildRows would also
        // bring back hidden system rows).
        for (QModelIndex i = sourceParent; i.isValid(); i = i.parent()) {
            if (QSortFilterProxyModel::filterAcceptsRow(i.row(), i.parent()))
                return true;
        }
        return false;
    }
};

ObjectTree::ObjectTree(SessionStore *store, SessionManager *sessions, UiState *uiState,
                       QObject *parent)
    : QObject(parent)
    , m_model(std::make_unique<ObjectTreeModel>(store, sessions, uiState))
    , m_proxy(std::make_unique<ObjectTreeFilter>())
    , m_uiState(uiState)
{
    if (m_uiState)
        m_proxy->showSystem = m_uiState->value(QLatin1String(showSystemKey), false).toBool();
    m_proxy->setSourceModel(m_model.get());
    m_proxy->setFilterRole(ObjectTreeModel::NameRole);
    m_proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    m_proxy->setRecursiveFilteringEnabled(true); // a match keeps its parents

    connect(m_model.get(), &ObjectTreeModel::expandRequested, this,
            [this](const QModelIndex &index) {
                if (const QModelIndex mapped = m_proxy->mapFromSource(index); mapped.isValid())
                    emit expandRequested(mapped);
            });
    connect(m_model.get(), &ObjectTreeModel::collapseRequested, this,
            [this](const QModelIndex &index) {
                if (const QModelIndex mapped = m_proxy->mapFromSource(index); mapped.isValid())
                    emit collapseRequested(mapped);
            });
    connect(m_model.get(), &ObjectTreeModel::currentRequested, this,
            [this](const QModelIndex &index) {
                if (const QModelIndex mapped = m_proxy->mapFromSource(index); mapped.isValid())
                    emit currentRequested(mapped);
            });
}

ObjectTree::~ObjectTree()
{
    m_proxy->setSourceModel(nullptr);
}

ObjectTree *ObjectTree::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    ObjectTree *tree = AppContext::current()->objectTree();
    QJSEngine::setObjectOwnership(tree, QJSEngine::CppOwnership);
    return tree;
}

QAbstractItemModel *ObjectTree::model() const
{
    return m_proxy.get();
}

void ObjectTree::setFilter(const QString &filter)
{
    if (filter == m_filter)
        return;
    m_filter = filter;
    m_proxy->setFilterFixedString(filter.trimmed());
    emit filterChanged();
}

bool ObjectTree::showSystem() const
{
    return m_proxy->showSystem;
}

void ObjectTree::setShowSystem(bool show)
{
    if (show == m_proxy->showSystem)
        return;
    m_proxy->setShowSystem(show);
    if (m_uiState)
        m_uiState->setValue(QLatin1String(showSystemKey), show);
    emit showSystemChanged();
    m_model->restoreExpansion();
}

QModelIndex ObjectTree::toSource(const QModelIndex &index) const
{
    return index.model() == m_proxy.get() ? m_proxy->mapToSource(index) : index;
}

void ObjectTree::expand(const QModelIndex &index)
{
    m_model->expand(toSource(index));
}

void ObjectTree::collapse(const QModelIndex &index)
{
    m_model->collapse(toSource(index));
}

void ObjectTree::refresh(const QModelIndex &index)
{
    m_model->refresh(toSource(index));
}

void ObjectTree::restoreExpansion()
{
    m_model->restoreExpansion();
}

bool ObjectTree::isSessionRemembered(const QString &sessionId) const
{
    return m_model->isSessionRemembered(sessionId);
}

void ObjectTree::setCurrent(const QModelIndex &index)
{
    m_model->setCurrent(toSource(index));
}

QString ObjectTree::sessionOf(const QModelIndex &index) const
{
    return m_model->sessionOf(toSource(index));
}

QVariantList ObjectTree::pathOf(const QModelIndex &index) const
{
    return m_model->pathOf(toSource(index)).toVariant();
}

QVariantMap ObjectTree::nodeInfo(const QModelIndex &index) const
{
    if (!index.isValid())
        return {};
    return {{QStringLiteral("nodeType"), index.data(ObjectTreeModel::NodeTypeRole)},
            {QStringLiteral("kind"), index.data(ObjectTreeModel::KindRole)},
            {QStringLiteral("name"), index.data(ObjectTreeModel::NameRole)},
            {QStringLiteral("icon"), index.data(ObjectTreeModel::IconRole)},
            {QStringLiteral("sessionId"), sessionOf(index)},
            {QStringLiteral("path"), pathOf(index)}};
}

void ObjectTree::copyText(const QString &text) const
{
    if (QClipboard *clipboard = QGuiApplication::clipboard())
        clipboard->setText(text);
}

} // namespace owl::app
