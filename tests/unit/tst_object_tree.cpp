// SPDX-License-Identifier: GPL-3.0-or-later
// The sidebar's object tree (M1.10) over a real SQLite session: folders and sessions, lazy loading
// through the session's catalog, remembered expansion across a restart, refresh, the name filter
// and hidden system objects, and what disconnecting does.
#include "appdatabase.h"
#include "objecttree.h"
#include "objecttreemodel.h"
#include "owl/core/driverregistry.h"
#include "secretstore.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "sqlitedriver.h"
#include "uistate.h"

#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

namespace {

QString nameOf(const QModelIndex &index)
{
    return index.data(ObjectTreeModel::NameRole).toString();
}

QStringList namesUnder(const QAbstractItemModel *model, const QModelIndex &parent)
{
    QStringList out;
    for (int r = 0; r < model->rowCount(parent); ++r)
        out << nameOf(model->index(r, 0, parent));
    return out;
}

QModelIndex child(const QAbstractItemModel *model, const QModelIndex &parent, const QString &name)
{
    for (int r = 0; r < model->rowCount(parent); ++r) {
        const QModelIndex i = model->index(r, 0, parent);
        if (nameOf(i) == name)
            return i;
    }
    return {};
}

bool isMessage(const QModelIndex &index)
{
    return index.data(ObjectTreeModel::NodeTypeRole).toString() == u"message";
}

} // namespace

class TestObjectTree : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString m_dbFile;
    std::unique_ptr<AppDatabase> m_db;
    std::unique_ptr<UiState> m_uiState;
    std::unique_ptr<SessionStore> m_store;
    DriverRegistry m_drivers;
    MemorySecretStore m_secrets;
    std::unique_ptr<SessionManager> m_manager;
    QString m_sessionId;

    void execInTarget(const QString &sql)
    {
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"target"_s);
            db.setDatabaseName(m_dbFile);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY2(q.exec(sql), qPrintable(sql));
        }
        QSqlDatabase::removeDatabase(u"target"_s);
    }

    // Waits until `parent` shows real rows (not "Loading…" / "Connecting…").
    // What the TreeView does: expand the rows the model asks for, which loads them.
    static void actAsView(ObjectTreeModel *model)
    {
        QObject::connect(model, &ObjectTreeModel::expandRequested, model, &ObjectTreeModel::expand);
    }

    static bool loaded(const QAbstractItemModel *model, const QModelIndex &parent)
    {
        return QTest::qWaitFor(
            [&] { return model->rowCount(parent) > 0 && !isMessage(model->index(0, 0, parent)); });
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_drivers.add(std::make_shared<sqlite::SqliteDriver>()));
        m_dbFile = m_dir.filePath(u"shop.db"_s);
        execInTarget(u"CREATE TABLE customer (id INTEGER PRIMARY KEY AUTOINCREMENT, email TEXT)"_s);
        execInTarget(u"INSERT INTO customer (email) VALUES ('a@example.com')"_s); // sqlite_sequence
        execInTarget(u"CREATE TABLE orders (id INTEGER PRIMARY KEY, customer_id INTEGER)"_s);
        execInTarget(u"CREATE VIEW recent_orders AS SELECT * FROM orders"_s);

        m_db = std::make_unique<AppDatabase>(u"tree"_s);
        QString error;
        QVERIFY(m_db->open(m_dir.filePath(u"owlsql.db"_s), m_dir.filePath(u"backups"_s), &error));
        m_uiState = std::make_unique<UiState>(m_db.get(), nullptr);
        m_store = std::make_unique<SessionStore>(m_db->database());
        m_manager = std::make_unique<SessionManager>(m_store.get(), &m_drivers, &m_secrets);

        const QString folder = m_manager->addFolder(u"Work"_s);
        QVariantMap d = m_manager->newDraft(u"sqlite"_s, folder);
        d.insert(u"name"_s, u"shop"_s);
        QVariantMap values = d.value(u"values"_s).toMap();
        values.insert(u"database"_s, m_dbFile);
        d.insert(u"values"_s, values);
        m_sessionId = m_manager->save(d).value(u"id"_s).toString();
        QVERIFY(!m_sessionId.isEmpty());
    }

    void cleanup() { m_manager->close(m_sessionId); }

    void foldersAndSessions()
    {
        ObjectTreeModel model(m_store.get(), m_manager.get(), m_uiState.get());
        QCOMPARE(model.rowCount(), 1);
        const QModelIndex folder = model.index(0, 0);
        QCOMPARE(nameOf(folder), u"Work"_s);
        QCOMPARE(folder.data(ObjectTreeModel::NodeTypeRole).toString(), u"folder"_s);
        const QModelIndex session = model.index(0, 0, folder);
        QCOMPARE(nameOf(session), u"shop"_s);
        QCOMPARE(session.data(ObjectTreeModel::NodeTypeRole).toString(), u"session"_s);
        QCOMPARE(session.data(ObjectTreeModel::SessionIdRole).toString(), m_sessionId);
        QCOMPARE(session.data(ObjectTreeModel::StateRole).toString(), QString());
        QVERIFY(model.hasChildren(session)); // can be expanded before connecting
        QVERIFY(model.canFetchMore(session));
        QCOMPARE(model.rowCount(session), 0);

        // Typed defaults for every role (QML binds them to required properties).
        QCOMPARE(folder.data(ObjectTreeModel::BadgeRole).metaType(),
                 QMetaType::fromType<QString>());
        QCOMPARE(folder.data(ObjectTreeModel::SystemRole).metaType(), QMetaType::fromType<bool>());

        // Renaming keeps the rows (no reset); adding a session rebuilds.
        QSignalSpy reset(&model, &QAbstractItemModel::modelReset);
        QVERIFY(m_manager->renameFolder(folder.data(ObjectTreeModel::KeyRole).toString().mid(2),
                                        u"Job"_s));
        QCOMPARE(nameOf(model.index(0, 0)), u"Job"_s);
        QCOMPARE(reset.size(), 0);
        QVERIFY(m_manager->renameFolder(folder.data(ObjectTreeModel::KeyRole).toString().mid(2),
                                        u"Work"_s));
    }

    void expandingLoadsLazily()
    {
        m_uiState->setValue(u"objectTree.expanded"_s, QStringList());
        ObjectTreeModel model(m_store.get(), m_manager.get(), m_uiState.get());
        const QModelIndex session = model.index(0, 0, model.index(0, 0));

        // Expanding a closed session opens it; a placeholder shows meanwhile.
        model.expand(session);
        QCOMPARE(model.rowCount(session), 1);
        QVERIFY(isMessage(model.index(0, 0, session)));
        QVERIFY(model.index(0, 0, session).data(ObjectTreeModel::LoadingRole).toBool());
        QVERIFY(loaded(&model, session));
        QCOMPARE(m_manager->state(m_sessionId), u"connected"_s);
        QCOMPARE(namesUnder(&model, session), QStringList{u"main"_s});
        QCOMPARE(session.data(ObjectTreeModel::BadgeRole).toString().left(6), u"SQLite"_s);

        const QModelIndex main = model.index(0, 0, session);
        QCOMPARE(model.rowCount(main), 0); // nothing loads until expanded
        model.expand(main);
        QVERIFY(loaded(&model, main));
        const QModelIndex tables = child(&model, main, u"Tables"_s);
        QVERIFY(tables.isValid());
        model.expand(tables);
        QVERIFY(loaded(&model, tables));
        QCOMPARE(namesUnder(&model, tables),
                 (QStringList{u"customer"_s, u"orders"_s, u"sqlite_sequence"_s}));
        const QModelIndex customer = child(&model, tables, u"customer"_s);
        QCOMPARE(customer.data(ObjectTreeModel::IconRole).toString(), u"table"_s);
        QCOMPARE(customer.data(ObjectTreeModel::KindRole).toString(), u"table"_s);
        QVERIFY(!customer.data(ObjectTreeModel::SystemRole).toBool());
        QVERIFY(
            child(&model, tables, u"sqlite_sequence"_s).data(ObjectTreeModel::SystemRole).toBool());
        QCOMPARE(model.sessionOf(customer), m_sessionId);
        QCOMPARE(model.pathOf(customer).find(kind::Table), u"customer"_s);

        // Everything expanded is remembered; collapsing forgets it.
        const QStringList remembered = m_uiState->value(u"objectTree.expanded"_s).toStringList();
        QCOMPARE(remembered.size(), 3);
        QVERIFY(model.isRemembered(tables));
        model.collapse(main);
        QVERIFY(!model.isRemembered(main));
        model.expand(main);
    }

    // A restart: nothing connects by itself, but once the session opens the remembered nodes
    // are loaded and handed to the view again.
    void expansionIsRestored()
    {
        {
            // The current row is remembered too.
            ObjectTreeModel before(m_store.get(), m_manager.get(), m_uiState.get());
            actAsView(&before);
            m_manager->open(m_sessionId);
            const QModelIndex shop = before.index(0, 0, before.index(0, 0));
            QVERIFY(loaded(&before, shop));
            const QModelIndex main = before.index(0, 0, shop);
            QVERIFY(loaded(&before, main));
            const QModelIndex tables = child(&before, main, u"Tables"_s);
            QVERIFY(tables.isValid());
            QVERIFY(loaded(&before, tables));
            before.setCurrent(child(&before, tables, u"orders"_s));
            m_manager->close(m_sessionId);
            QTRY_VERIFY(m_manager->state(m_sessionId).isEmpty());
        }

        ObjectTreeModel model(m_store.get(), m_manager.get(), m_uiState.get());
        const QModelIndex session = model.index(0, 0, model.index(0, 0));
        QVERIFY(model.isRemembered(session));
        QVERIFY(model.isSessionRemembered(m_sessionId));
        QVERIFY(!model.isSessionRemembered(u"elsewhere"_s));
        QSignalSpy current(&model, &ObjectTreeModel::currentRequested);
        QSignalSpy requested(&model, &ObjectTreeModel::expandRequested);
        model.restoreExpansion(); // what a new view does
        QCOMPARE(m_manager->state(m_sessionId), QString()); // nothing opened
        for (const QList<QVariant> &args : std::as_const(requested))
            QVERIFY(args.at(0).toModelIndex().data(ObjectTreeModel::NodeTypeRole) != u"session"_s);

        requested.clear();
        actAsView(&model);
        m_manager->open(m_sessionId);
        QTRY_VERIFY(requested.size() >= 3); // the session, main, Tables
        const QModelIndex main = model.index(0, 0, session);
        const QModelIndex tables = child(&model, main, u"Tables"_s);
        QVERIFY(tables.isValid());
        QVERIFY(loaded(&model, tables));
        QStringList names;
        for (const QList<QVariant> &args : std::as_const(requested))
            names << nameOf(args.at(0).toModelIndex());
        QVERIFY2(names.contains(u"Tables"_s), qPrintable(names.join(u", ")));
        // Once its row is loaded, the row current before is asked for, once.
        QTRY_COMPARE(current.size(), 1);
        QCOMPARE(nameOf(current.at(0).at(0).toModelIndex()), u"orders"_s);
        QTest::qWait(50);
        QCOMPARE(current.size(), 1);
        // The view's own choice is the one remembered (a cleared filter asks for it again).
        model.setCurrent(child(&model, tables, u"customer"_s));
        model.restoreExpansion();
        QCOMPARE(current.size(), 2);
        QCOMPARE(nameOf(current.at(1).at(0).toModelIndex()), u"customer"_s);

        // Disconnecting drops the catalog rows and collapses the session.
        QSignalSpy collapse(&model, &ObjectTreeModel::collapseRequested);
        m_manager->close(m_sessionId);
        QCOMPARE(model.rowCount(session), 0);
        QCOMPARE(collapse.size(), 1);
    }

    void refreshReloads()
    {
        ObjectTreeModel model(m_store.get(), m_manager.get(), m_uiState.get());
        actAsView(&model);
        const QModelIndex session = model.index(0, 0, model.index(0, 0));
        model.expand(session);
        QVERIFY(loaded(&model, session));
        const QModelIndex main = model.index(0, 0, session);
        QVERIFY(loaded(&model, main)); // remembered → loads by itself
        const QModelIndex tables = child(&model, main, u"Tables"_s);
        QVERIFY(loaded(&model, tables));
        QCOMPARE(model.rowCount(tables), 3);

        execInTarget(u"CREATE TABLE invoice (id INTEGER PRIMARY KEY)"_s);
        QCOMPARE(model.rowCount(tables), 3); // cached
        model.refresh(tables);
        QTRY_VERIFY(child(&model, tables, u"invoice"_s).isValid());
        execInTarget(u"DROP TABLE invoice"_s);

        // Refreshing the session reloads it all, keeping what was expanded.
        model.refresh(session);
        QVERIFY(loaded(&model, session));
        const QModelIndex main2 = model.index(0, 0, session);
        QVERIFY(loaded(&model, main2));
        const QModelIndex tables2 = child(&model, main2, u"Tables"_s);
        QVERIFY(loaded(&model, tables2));
        QVERIFY(!child(&model, tables2, u"invoice"_s).isValid());
    }

    void filterAndSystemObjects()
    {
        ObjectTree tree(m_store.get(), m_manager.get(), m_uiState.get());
        QAbstractItemModel *proxy = tree.model();
        ObjectTreeModel *model = tree.sourceModel();
        actAsView(model);
        const QModelIndex session = model->index(0, 0, model->index(0, 0));
        model->expand(session);
        QVERIFY(loaded(model, session));
        const QModelIndex main = model->index(0, 0, session);
        QVERIFY(loaded(model, main));
        const QModelIndex tables = child(model, main, u"Tables"_s);
        QVERIFY(loaded(model, tables));

        const auto proxyTables = [&] {
            const QModelIndex s = proxy->index(0, 0, proxy->index(0, 0));
            return child(proxy, child(proxy, s, u"main"_s), u"Tables"_s);
        };
        QVERIFY(!tree.showSystem());
        QCOMPARE(namesUnder(proxy, proxyTables()), (QStringList{u"customer"_s, u"orders"_s}));
        tree.setShowSystem(true);
        QCOMPARE(namesUnder(proxy, proxyTables()).size(), 3);
        QVERIFY(m_uiState->value(u"objectTree.showSystem"_s).toBool());
        tree.setShowSystem(false);

        // A match keeps its parents; other loaded rows go.
        tree.setFilter(u"CUST"_s);
        QCOMPARE(proxy->rowCount(), 1);
        QCOMPARE(namesUnder(proxy, proxyTables()), QStringList{u"customer"_s});
        const QModelIndex proxySession = proxy->index(0, 0, proxy->index(0, 0));
        QCOMPARE(namesUnder(proxy, child(proxy, proxySession, u"main"_s)),
                 QStringList{u"Tables"_s});
        QCOMPARE(tree.sessionOf(proxySession), m_sessionId);
        tree.setFilter(u"no such thing"_s);
        QCOMPARE(proxy->rowCount(), 0);
        tree.setFilter({});
        QCOMPARE(proxy->rowCount(), 1);

        // Requests from the model arrive as proxy indexes.
        QSignalSpy requested(&tree, &ObjectTree::expandRequested);
        tree.restoreExpansion();
        QVERIFY(!requested.isEmpty());
        for (const QList<QVariant> &args : std::as_const(requested))
            QCOMPARE(args.at(0).toModelIndex().model(), proxy);
    }

    void failedSessionShowsTheError()
    {
        QVariantMap d = m_manager->newDraft(u"sqlite"_s);
        d.insert(u"name"_s, u"missing"_s);
        QVariantMap values = d.value(u"values"_s).toMap();
        values.insert(u"database"_s, m_dir.filePath(u"no/such/dir/x.db"_s));
        d.insert(u"values"_s, values);
        const QString id = m_manager->save(d).value(u"id"_s).toString();
        QVERIFY(!id.isEmpty());

        ObjectTreeModel model(m_store.get(), m_manager.get(), m_uiState.get());
        QModelIndex session;
        for (int r = 0; r < model.rowCount(); ++r) {
            if (model.index(r, 0).data(ObjectTreeModel::SessionIdRole) == id)
                session = model.index(r, 0);
        }
        QVERIFY(session.isValid());
        model.expand(session);
        QTRY_COMPARE(m_manager->state(id), u"failed"_s);
        QCOMPARE(model.rowCount(session), 1);
        const QModelIndex message = model.index(0, 0, session);
        QVERIFY(isMessage(message));
        QVERIFY(message.data(ObjectTreeModel::ErrorRole).toBool());
        QVERIFY(!nameOf(message).isEmpty());
        m_manager->close(id);
        QVERIFY(m_manager->remove(id));
    }

    void cleanupTestCase()
    {
        m_manager.reset();
        m_store.reset();
        m_uiState.reset();
        m_db.reset();
    }
};

QTEST_MAIN(TestObjectTree)
#include "tst_object_tree.moc"
