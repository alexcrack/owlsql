// SPDX-License-Identifier: GPL-3.0-or-later
// Loads the QML windows offscreen in both themes and fails on any QML warning.
// Set OWL_SCREENSHOT_DIR to also save <window>-<theme>.png screenshots there.
#include "appcontext.h"
#include "binaryvalue.h"
#include "commandregistry.h"
#include "databasesearch.h"
#include "editorcontroller.h"
#include "export/dataexport.h"
#include "historymodel.h"
#include "iconprovider.h"
#include "import/csvimport.h"
#include "jsontreemodel.h"
#include "keybindings.h"
#include "logmodel.h"
#include "objectaction.h"
#include "objecteditor.h"
#include "objecttree.h"
#include "objecttreemodel.h"
#include "owl/core/driver.h"
#include "owl/core/driverregistry.h"
#include "owl/core/version.h"
#include "pluginmanager.h"
#include "resultmodel.h"
#include "session.h"
#include "sessionlistmodel.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "settings.h"
#include "snippetstore.h"
#include "sqlcompleter.h"
#include "tablebrowser.h"
#include "tablestructure.h"
#include "testserver.h"
#include "thememanager.h"
#include "uistate.h"

#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QItemSelectionModel>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QtQml/qqmlextensionplugin.h>

#include <functional>

Q_IMPORT_QML_PLUGIN(OwlSql_ThemePlugin)
Q_IMPORT_QML_PLUGIN(OwlSql_StylePlugin)
Q_IMPORT_QML_PLUGIN(OwlSql_AppPlugin)
Q_IMPORT_QML_PLUGIN(OwlSql_UiPlugin)

using namespace Qt::StringLiterals;
using owl::theme::ThemeManager;

namespace {

void saveShot(QQuickWindow *window, const QString &name)
{
    const QString dir = qEnvironmentVariable("OWL_SCREENSHOT_DIR");
    if (dir.isEmpty())
        return;
    QDir().mkpath(dir);
    QVERIFY(window->grabWindow().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
}

// Items made by Loaders and Repeaters are not QObject children of the window: walk the items.
QQuickItem *findItem(QQuickItem *item, const QString &objectName)
{
    if (item->objectName() == objectName)
        return item;
    for (QQuickItem *child : item->childItems()) {
        if (QQuickItem *found = findItem(child, objectName))
            return found;
    }
    return nullptr;
}

// Every item named `objectName` under `item` (the visual tree).
void findItems(QQuickItem *item, const QString &objectName, QList<QQuickItem *> &out)
{
    if (item->objectName() == objectName)
        out << item;
    for (QQuickItem *child : item->childItems())
        findItems(child, objectName, out);
}

} // namespace

class TestUiSmoke : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dataDir;
    std::unique_ptr<owl::app::AppContext> m_context;

    // A session on a test server; its password is given in memory when asked, never the
    // keychain (disconnect passwordRequested once it is connected).
    QString saveServerSession(const owl::test::TestServer &server, const QString &name)
    {
        owl::app::SessionManager *sessions = m_context->sessionManager();
        QVariantMap d = sessions->draftFromUrl(
            qEnvironmentVariable(server.urlVariable.toLocal8Bit().constData()));
        d.insert(u"name"_s, name);
        d.insert(u"savePassword"_s, false);
        const QString id = sessions->save(d).value(u"id"_s).toString();
        const QString password = server.params.password;
        connect(sessions, &owl::app::SessionManager::passwordRequested, this,
                [sessions, password](const QString &sessionId) {
                    sessions->providePassword(sessionId, password, false);
                });
        return id;
    }

    // Runs `sql` on a test server through its own connection (fixtures, cleanup).
    QString execOn(const owl::test::TestServer &server, const QString &driverId,
                   const QStringList &sql)
    {
        owl::IDriver *driver = m_context->drivers()->driver(driverId);
        if (!driver)
            return u"no driver "_s + driverId;
        std::unique_ptr<owl::IConnection> connection = driver->createConnection();
        if (owl::Result<void> opened = connection->open(server.params); !opened)
            return opened.error().toString();
        for (const QString &statement : sql) {
            owl::Statement st;
            st.sql = statement;
            owl::Result<std::unique_ptr<owl::IResultCursor>> c = connection->execute(st, {});
            if (!c)
                return statement + u": "_s + c.error().toString();
            (*c)->close();
        }
        connection->close();
        return {};
    }

private slots:
    void initTestCase()
    {
        qputenv("OWL_DRIVER_DIR", OWL_DRIVER_DIR); // the real driver plugins
        // The sample feature plugin and the fake ones (fake.run: plugin statements).
        qputenv("OWL_PLUGIN_DIR",
                QByteArray(QByteArray(OWL_SAMPLE_PLUGIN_DIR) + QDir::listSeparator().toLatin1()
                           + OWL_TEST_PLUGIN_DIR));
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
        QQuickStyle::setStyle(QStringLiteral("OwlSql.Style"));
        // Isolated settings and owlsql.db for this test run.
        m_context = std::make_unique<owl::app::AppContext>(
            owl::app::AppPaths::underRoot(m_dataDir.path()));
        QString error;
        QVERIFY2(m_context->initialize(&error), qPrintable(error));
    }

    void windowLoadsCleanly_data()
    {
        QTest::addColumn<QString>("component");
        QTest::addColumn<ThemeManager::Mode>("mode");
        for (const char *component : {"Main", "Gallery"}) {
            QTest::addRow("%s-light", component) << component << ThemeManager::Mode::Light;
            QTest::addRow("%s-dark", component) << component << ThemeManager::Mode::Dark;
        }
    }

    void windowLoadsCleanly()
    {
        QFETCH(QString, component);
        QFETCH(ThemeManager::Mode, mode);

        ThemeManager::instance()->setMode(mode);
        const QString shotName = component.toLower()
            + (mode == ThemeManager::Mode::Light ? QStringLiteral("-light")
                                                 : QStringLiteral("-dark"));

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", component);

        QCOMPARE(engine.rootObjects().size(), 1);
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QTest::qWait(150); // let async icon images arrive

        // QML must share the C++ instance, so the window follows the selected mode.
        auto *qmlTheme = engine.singletonInstance<ThemeManager *>("OwlSql.Theme", "Theme");
        QCOMPARE(qmlTheme, ThemeManager::instance());
        QCOMPARE(window->color(), ThemeManager::instance()->color()->bgCanvas());

        saveShot(window, shotName);

        // Gallery: open the menu and the dialog too, so popups are exercised.
        if (component == QLatin1String("Gallery")) {
            auto *menu = window->findChild<QObject *>(QStringLiteral("galleryMenu"));
            auto *dialog = window->findChild<QObject *>(QStringLiteral("galleryDialog"));
            QVERIFY(menu);
            QVERIFY(dialog);
            QVERIFY(QMetaObject::invokeMethod(menu, "popup", Q_ARG(QPointF, QPointF(40, 420))));
            QTest::qWait(250);
            saveShot(window, shotName + QStringLiteral("-menu"));
            QVERIFY(QMetaObject::invokeMethod(menu, "close"));
            QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
            QTest::qWait(250);
            saveShot(window, shotName + QStringLiteral("-dialog"));
        }

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    void sessionManager_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // The Welcome tab with saved sessions: folder tree, the editor generated from a driver's form,
    // and an open prod session (status bar, sidebar, prod frame). Fails on any QML warning.
    void sessionManager()
    {
        QFETCH(ThemeManager::Mode, mode);
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;

        owl::app::SessionManager *sessions = m_context->sessionManager();
        QVERIFY(sessions);
        QCOMPARE(sessions->drivers().size(), 3);
        static QString prodId;
        static QString liteId;
        if (prodId.isEmpty()) {
            const QString work = sessions->addFolder(u"Work"_s);
            const QString clients = sessions->addFolder(u"Clients"_s, work);
            const auto add = [&](const QString &driver, const QString &name, const QString &folder,
                                 const QString &level, const QVariantMap &values,
                                 const QVariantMap &ssh = {}) {
                QVariantMap d = sessions->newDraft(driver, folder);
                d.insert(u"name"_s, name);
                d.insert(u"level"_s, level);
                if (!ssh.isEmpty())
                    d.insert(u"ssh"_s, ssh);
                QVariantMap v = d.value(u"values"_s).toMap();
                v.insert(values);
                d.insert(u"values"_s, v);
                const QVariantMap r = sessions->save(d);
                if (!r.value(u"ok"_s).toBool())
                    qWarning("save failed: %s", qPrintable(r.value(u"error"_s).toString()));
                return r.value(u"id"_s).toString();
            };
            prodId = add(u"postgres"_s, u"prod-pg"_s, work, u"prod"_s,
                         {{u"host"_s, u"db.internal"_s},
                          {u"user"_s, u"app"_s},
                          {u"database"_s, u"app_db"_s},
                          {u"ssl.mode"_s, u"verify-full"_s}},
                         {{u"enabled"_s, true},
                          {u"host"_s, u"bastion.example.com"_s},
                          {u"user"_s, u"deploy"_s},
                          {u"auth"_s, u"key"_s},
                          {u"keyFile"_s, u"~/.ssh/id_ed25519"_s}});
            add(u"postgres"_s, u"stage-pg"_s, work, u"staging"_s,
                {{u"host"_s, u"stage.internal"_s}, {u"user"_s, u"app"_s}});
            add(u"mysql"_s, u"shop-mysql"_s, clients, u"dev"_s,
                {{u"host"_s, u"127.0.0.1"_s}, {u"user"_s, u"root"_s}, {u"database"_s, u"shop"_s}});
            liteId = add(u"sqlite"_s, u"local-lite"_s, QString(), u"prod"_s,
                         {{u"database"_s, u":memory:"_s}});
            QVERIFY(!prodId.isEmpty() && !liteId.isEmpty());
        }

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *welcome = window->findChild<QObject *>(u"welcomePage"_s);
        QVERIFY(welcome);

        QVERIFY(QMetaObject::invokeMethod(welcome, "select", Q_ARG(QString, prodId)));
        QTest::qWait(250);
        QVERIFY(welcome->property("editing").toBool());
        saveShot(window, u"welcome-sessions-"_s + theme);

        // The SSH tab (ssh-tunnels.md §5): offered for server engines, not for SQLite.
        auto *editor = findItem(window->contentItem(), u"sessionEditor"_s);
        auto *editorTabs = findItem(window->contentItem(), u"sessionEditorTabs"_s);
        QVERIFY(editor && editorTabs);
        const auto tabTitles = [editor] {
            QStringList titles;
            for (const QVariant &t : editor->property("tabs").toList())
                titles << t.toMap().value(u"title"_s).toString();
            return titles;
        };
        const qsizetype sshTab = tabTitles().indexOf(u"SSH"_s);
        QVERIFY(sshTab > 0);
        editorTabs->setProperty("currentIndex", static_cast<int>(sshTab));
        QTest::qWait(150);
        saveShot(window, u"welcome-ssh-"_s + theme);
        editorTabs->setProperty("currentIndex", 0);

        // An SSH server not known yet (ssh-tunnels.md §4): its fingerprint, Trust or Cancel.
        auto *hostKeyDialog = window->findChild<QObject *>(u"hostKeyDialog"_s);
        QVERIFY(hostKeyDialog);
        emit sessions->hostKeyRequested(prodId, u"prod-pg"_s, u"bastion.example.com"_s,
                                        u"ssh-ed25519"_s,
                                        u"SHA256:47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU"_s);
        QTRY_VERIFY(hostKeyDialog->property("opened").toBool());
        QTest::qWait(150);
        saveShot(window, u"ssh-host-key-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(hostKeyDialog, "reject"));
        QTRY_VERIFY(!hostKeyDialog->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(welcome, "select", Q_ARG(QString, liteId)));
        QTest::qWait(100);
        QVERIFY(!tabTitles().contains(u"SSH"_s));

        // An open prod session: status bar, sidebar and the red frame.
        sessions->open(liteId);
        QTRY_COMPARE(sessions->state(liteId), u"connected"_s);
        QCOMPARE(sessions->activeSession(), liteId);
        QVERIFY(QMetaObject::invokeMethod(welcome, "select", Q_ARG(QString, liteId)));
        QTest::qWait(250);
        saveShot(window, u"welcome-prod-open-"_s + theme);
        sessions->close(liteId);
        QTRY_VERIFY(sessions->state(liteId).isEmpty());

        QVERIFY(QMetaObject::invokeMethod(welcome, "startNew", Q_ARG(QString, QString())));
        QTest::qWait(150);
        saveShot(window, u"welcome-new-"_s + theme);

        // Import (decision 222, design-system.md §8.7). Step 1: where the connections are.
        QVERIFY(QMetaObject::invokeMethod(welcome, "startImport"));
        auto *importDialog = window->findChild<QObject *>(u"importDialog"_s);
        auto *importer = window->findChild<QObject *>(u"importDialogHost"_s);
        QVERIFY(importDialog && importer);
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QTest::qWait(150);
        saveShot(window, u"import-"_s + theme);
        // Choose a file…: the file dialog opens over the import dialog, which stays open.
        auto *chooseFile = window->findChild<QObject *>(u"chooseImportFile"_s);
        auto *fileDialog = window->findChild<QObject *>(u"importFileDialog"_s);
        QVERIFY(chooseFile && fileDialog);
        QVERIFY(QMetaObject::invokeMethod(chooseFile, "click"));
        QTRY_VERIFY(fileDialog->property("visible").toBool());
        QTest::qWait(200);
        QVERIFY(importDialog->property("visible").toBool());
        saveShot(window, u"import-file-dialog-"_s + theme);
        // Qt Quick's own file dialog (no native one offscreen) is a window of its own, on top.
        for (QWindow *w : QGuiApplication::allWindows()) {
            if (w != window && w->isVisible())
                if (auto *popup = qobject_cast<QQuickWindow *>(w))
                    saveShot(popup, u"import-file-dialog-window-"_s + theme);
        }
        QVERIFY(QMetaObject::invokeMethod(fileDialog, "reject"));
        QTRY_VERIFY(!fileDialog->property("visible").toBool());
        QVERIFY(importDialog->property("opened").toBool());

        // Step 2: DBeaver's connections, one row each; an unsupported one listed, not imported.
        const QString dbeaver
            = QStringLiteral(OWL_IMPORTER_FIXTURES) + u"/dbeaver/data-sources.json"_s;
        QVERIFY(QMetaObject::invokeMethod(importer, "inspect", Q_ARG(QString, dbeaver)));
        QTRY_VERIFY(importer->property("choosing").toBool());
        const int count = importer->property("checkedCount").toInt();
        QVERIFY(count > 0);
        QTest::qWait(150);
        saveShot(window, u"import-choose-"_s + theme);

        QSet<QString> idsBefore;
        for (const owl::app::SessionInfo &si : m_context->sessions()->sessions())
            idsBefore.insert(si.id);
        const qsizetype before = sessions->model()->rowCount();
        auto *apply = window->findChild<QObject *>(u"importApply"_s);
        QVERIFY(apply);
        QVERIFY(QMetaObject::invokeMethod(apply, "click"));
        QTRY_VERIFY(!importDialog->property("visible").toBool());
        QVERIFY(!welcome->property("importNotice").toString().isEmpty());
        QVERIFY(sessions->model()->rowCount() > before);
        QTest::qWait(150);
        saveShot(window, u"import-done-"_s + theme);

        // Again: every row exists now.
        QVERIFY(QMetaObject::invokeMethod(importer, "inspect", Q_ARG(QString, dbeaver)));
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QTest::qWait(150);
        saveShot(window, u"import-exists-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(importDialog, "reject"));
        QTRY_VERIFY(!importDialog->property("visible").toBool());

        // Leave the sessions as they were for the other tests.
        for (const QVariant &v : sessions->folders()) {
            const QVariantMap f = v.toMap();
            if (f.value(u"name"_s) == u"DBeaver"_s && f.value(u"depth"_s).toInt() == 0)
                sessions->removeFolder(f.value(u"id"_s).toString());
        }
        QVERIFY(!idsBefore.contains(welcome->property("selectedId").toString())); // an imported one
        for (const owl::app::SessionInfo &si : m_context->sessions()->sessions()) {
            if (!idsBefore.contains(si.id))
                sessions->remove(si.id);
        }
        welcome->setProperty("importNotice", QString());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    void objectTree_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // The sidebar's object tree over an open SQLite session, expanded down to its tables, then
    // filtered. Fails on any QML warning.
    void objectTree()
    {
        QFETCH(ThemeManager::Mode, mode);
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;

        owl::app::SessionManager *sessions = m_context->sessionManager();
        static QString shopId;
        if (shopId.isEmpty()) {
            const QString file = m_dataDir.filePath(u"shop.db"_s);
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"shop"_s);
                db.setDatabaseName(file);
                QVERIFY(db.open());
                QSqlQuery q(db);
                for (const QString &sql :
                     {u"CREATE TABLE customer (id INTEGER PRIMARY KEY, email TEXT)"_s,
                      u"CREATE TABLE orders (id INTEGER PRIMARY KEY, customer_id INTEGER)"_s,
                      u"CREATE INDEX orders_customer ON orders (customer_id)"_s,
                      u"CREATE VIEW recent_orders AS SELECT * FROM orders"_s,
                      u"CREATE TABLE product (id INTEGER PRIMARY KEY, name TEXT NOT NULL, "
                      u"price NUMERIC, weight REAL, in_stock BOOLEAN, added DATE, note TEXT, "
                      u"image BLOB, spec JSON, category_id INTEGER REFERENCES category (id))"_s,
                      u"CREATE TABLE category (id INTEGER PRIMARY KEY, name TEXT)"_s,
                      u"INSERT INTO category VALUES (1, 'Tools'), (2, 'Garden'), (3, 'Kitchen')"_s})
                    QVERIFY2(q.exec(sql), qPrintable(sql));
                for (int i = 1; i <= 40; ++i) {
                    QVERIFY(q.exec(
                        u"INSERT INTO product VALUES (%1, 'Product %1', %2, %3, %4, "
                        u"'2026-0%5-1%6', %7, x'0102030405060708090a0b0c0d0e0f1011', "
                        u"'{\"color\":\"red\",\"sizes\":[1,2,3],\"tags\":{\"new\":true}}', %8)"_s
                            .arg(i)
                            .arg(i * 3.25)
                            .arg(i * 0.1)
                            .arg(i % 2)
                            .arg(1 + i % 9)
                            .arg(i % 10)
                            .arg(i % 3 == 0 ? u"NULL"_s
                                            : u"'line one\nline two of note %1'"_s.arg(i))
                            .arg(1 + (i % 3))));
                }
            }
            QSqlDatabase::removeDatabase(u"shop"_s);
            QVariantMap d = sessions->newDraft(u"sqlite"_s);
            d.insert(u"name"_s, u"local-shop"_s);
            QVariantMap v = d.value(u"values"_s).toMap();
            v.insert(u"database"_s, file);
            d.insert(u"values"_s, v);
            shopId = sessions->save(d).value(u"id"_s).toString();
            QVERIFY(!shopId.isEmpty());
        }

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *view = window->findChild<QQuickItem *>(u"objectTree"_s);
        QVERIFY(view);
        owl::app::ObjectTree *tree = m_context->objectTree();
        QAbstractItemModel *model = tree->model();

        const auto find = [model](const QModelIndex &parent, const QString &name) {
            for (int r = 0; r < model->rowCount(parent); ++r) {
                const QModelIndex i = model->index(r, 0, parent);
                if (i.data(owl::app::ObjectTreeModel::NameRole).toString() == name)
                    return i;
            }
            return QModelIndex();
        };
        // Expands a row in the view, as a click would, and waits for its children.
        const auto expand = [&](const QModelIndex &index) {
            int row = -1;
            QVERIFY(QMetaObject::invokeMethod(view, "rowAtIndex", Q_RETURN_ARG(int, row),
                                              Q_ARG(QModelIndex, index)));
            QVERIFY(row >= 0);
            QVERIFY(QMetaObject::invokeMethod(view, "expand", Q_ARG(int, row)));
            QTRY_VERIFY(model->rowCount(index) > 0
                        && model->index(0, 0, index).data(owl::app::ObjectTreeModel::NodeTypeRole)
                            != u"message"_s);
        };

        QModelIndex session = find({}, u"local-shop"_s);
        QVERIFY(session.isValid());
        expand(session); // connects
        QCOMPARE(sessions->state(shopId), u"connected"_s);
        const QModelIndex main = find(session, u"main"_s);
        expand(main);
        expand(find(main, u"Tables"_s));
        expand(find(find(main, u"Tables"_s), u"orders"_s));
        expand(find(main, u"Views"_s));
        QTest::qWait(250);
        saveShot(window, u"object-tree-"_s + theme);

        // The tree's menu: where New Trigger… puts a trigger (a table's Triggers group, or
        // SQLite's database-level one); no events on SQLite.
        auto *treeMenu = window->findChild<QObject *>(u"objectTreeMenu"_s);
        QVERIFY(treeMenu);
        const auto menuPaths = [&](const QModelIndex &index) {
            QQuickItem *rowItem = nullptr;
            if (!QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, rowItem),
                                           Q_ARG(QModelIndex, index))
                || !rowItem)
                return QStringList{u"no row"_s};
            treeMenu->setProperty("row", QVariant::fromValue(rowItem));
            treeMenu->setProperty("index", QVariant::fromValue(index));
            QStringList out;
            for (const char *property : {"triggersPath", "eventsPath"}) {
                QStringList names;
                for (const QVariant &part : treeMenu->property(property).toList())
                    names << part.toMap().value(u"name"_s).toString();
                out << names.join(u'/');
            }
            return out;
        };
        const QModelIndex tablesGroup = find(main, u"Tables"_s);
        QCOMPARE(menuPaths(find(tablesGroup, u"product"_s)),
                 (QStringList{u"main/tables/product/triggers"_s, QString()}));
        QCOMPARE(menuPaths(find(main, u"Triggers"_s)),
                 (QStringList{u"main/triggers"_s, QString()}));
        QCOMPARE(menuPaths(find(main, u"Views"_s)), (QStringList{QString(), QString()}));

        // Feature plugins' entries: the sample's on a database, the fake's on a table and on the
        // session (not its PostgreSQL-only one: a SQLite session). Sample: List Tables opens a
        // workspace tab that reads the database's tables; asked again, it shows that tab.
        const auto pluginActions = [&](const QModelIndex &index) {
            menuPaths(index); // points the menu at the row
            QStringList ids;
            for (const QVariant &action : treeMenu->property("pluginActions").toList())
                ids << action.toMap().value(u"id"_s).toString();
            return ids;
        };
        QCOMPARE(pluginActions(main), QStringList{u"sample.listTables"_s});
        QCOMPARE(pluginActions(find(tablesGroup, u"product"_s)), QStringList{u"fake.where"_s});
        QCOMPARE(pluginActions(session), QStringList{u"fake.where"_s});
        pluginActions(main);
        auto *listTables = treeMenu->findChild<QObject *>(u"pluginAction:sample.listTables"_s);
        QVERIFY(listTables);
        const int tabsBeforePlugin = window->property("tabCount").toInt();
        QVERIFY(QMetaObject::invokeMethod(listTables, "triggered"));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabsBeforePlugin + 1);
        QTRY_VERIFY(findItem(window->contentItem(), u"sampleTablesList"_s));
        QQuickItem *tablesList = findItem(window->contentItem(), u"sampleTablesList"_s);
        QTRY_VERIFY2(tablesList->property("count").toInt() == 5, // and the view
                     qPrintable(findItem(window->contentItem(), u"sampleTablesMessage"_s)
                                    ->property("text")
                                    .toString()));
        QTest::qWait(100);
        saveShot(window, u"plugin-tables-"_s + theme);
        window->setProperty("currentTab", 0);
        QVERIFY(QMetaObject::invokeMethod(listTables, "triggered"));
        QTRY_COMPARE(window->property("currentTab").toInt(), tabsBeforePlugin);
        QCOMPARE(window->property("tabCount").toInt(), tabsBeforePlugin + 1);
        QVERIFY(QMetaObject::invokeMethod(window, "closeTab", Q_ARG(int, tabsBeforePlugin),
                                          Q_ARG(QVariant, false)));
        QCOMPARE(window->property("tabCount").toInt(), tabsBeforePlugin);
        treeMenu->setProperty("row", QVariant());
        treeMenu->setProperty("index", QVariant());

        // Open a table in a tab: its first page in the grid.
        auto *sidebar = window->findChild<QObject *>(u"sidebar"_s);
        QVERIFY(sidebar);
        QVERIFY(QMetaObject::invokeMethod(
            sidebar, "activate",
            Q_ARG(QVariant, QVariant::fromValue(find(find(main, u"Tables"_s), u"product"_s)))));
        QTRY_COMPARE(window->property("tabCount").toInt(), 2);
        QTRY_VERIFY2(findItem(window->contentItem(), u"dataGridTable"_s),
                     qPrintable(warnings.join(u'\n')));
        QQuickItem *grid = findItem(window->contentItem(), u"dataGridTable"_s);
        QTRY_COMPARE(grid->property("rows").toInt(), 40);
        QTest::qWait(250);
        saveShot(window, u"object-tab-"_s + theme);

        // Filtered through the WHERE box, sorted by a header, one column hidden.
        QQuickItem *where = findItem(window->contentItem(), u"whereField"_s);
        QVERIFY(where);
        auto *browser = grid->parentItem()->property("browser").value<owl::app::TableBrowser *>();
        QVERIFY(browser);
        where->setProperty("text", u"id > 30"_s);
        QVERIFY(QMetaObject::invokeMethod(where, "accepted"));
        QCOMPARE(browser->where(), u"id > 30"_s);
        QTRY_COMPARE(grid->property("rows").toInt(), 10);
        browser->toggleSort(u"name"_s, false);
        browser->toggleSort(u"name"_s, false);
        QTRY_VERIFY(!browser->isLoading());
        browser->model()->setColumnVisible(u"id"_s, false);
        QTest::qWait(250);
        saveShot(window, u"object-tab-filtered-"_s + theme);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
        browser->model()->resetColumns();
        browser->setSort({});
        browser->setWhere({});
        QTRY_COMPARE(grid->property("rows").toInt(), 40);

        // Staged edits (M2.1a): an edited cell, a deleted and an inserted row, the staged bar,
        // the SQL preview; then discarded.
        owl::app::ResultModel *rows = browser->model();
        QTRY_VERIFY(rows->isEditable());
        QVERIFY(rows->setText(1, 1, u"Renamed product"_s));
        rows->setNull({rows->index(1, 6)});
        rows->deleteRows({rows->index(3, 0)});
        const int added = rows->insertRow();
        QVERIFY(rows->setText(added, 1, u"New product"_s));
        QTRY_VERIFY(findItem(window->contentItem(), u"stagedBar"_s)->isVisible());
        QTest::qWait(250);
        saveShot(window, u"object-tab-edits-"_s + theme);
        QObject *preview = nullptr; // a popup: a QObject child of the object tab
        for (QQuickItem *up = grid; up && !preview; up = up->parentItem())
            preview = up->findChild<QObject *>(u"previewDialog"_s);
        QVERIFY(preview);
        QQuickItem *previewButton
            = findItem(findItem(window->contentItem(), u"stagedBar"_s), u"previewChanges"_s);
        QVERIFY(previewButton);
        QVERIFY(QMetaObject::invokeMethod(previewButton, "clicked"));
        QTRY_VERIFY(preview->property("opened").toBool());
        QTRY_VERIFY(findItem(window->contentItem(), u"previewSql"_s));
        QVERIFY(findItem(window->contentItem(), u"previewSql"_s)
                    ->property("text")
                    .toString()
                    .contains(u"DELETE FROM \"main\".\"product\" WHERE \"id\" = 4"_s));
        QTest::qWait(250);
        saveShot(window, u"object-tab-preview-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(preview, "close"));
        QTRY_VERIFY(!preview->property("visible").toBool());
        browser->discardChanges();
        QCOMPARE(rows->changeCount(), 0);
        QTRY_COMPARE(grid->property("rows").toInt(), 40);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        // Cell editors (M2.1b): a list for booleans, the typed editor flags a bad date, the
        // calendar picks one.
        QQuickItem *dataGrid = grid->parentItem();
        const auto popup = [dataGrid](const QString &name) {
            return dataGrid->findChild<QObject *>(name);
        };
        QVERIFY(QMetaObject::invokeMethod(dataGrid, "openPicker", Q_ARG(int, 2), Q_ARG(int, 4),
                                          Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(popup(u"choicePicker"_s)->property("opened").toBool());
        QTest::qWait(200);
        saveShot(window, u"cell-editor-bool-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(popup(u"choicePicker"_s), "choose", Q_ARG(int, 1)));
        QTRY_VERIFY(!popup(u"choicePicker"_s)->property("visible").toBool());
        QCOMPARE(rows->changeCount(), 1); // id 3: true → false

        QVERIFY(QMetaObject::invokeMethod(grid, "edit", Q_ARG(QModelIndex, rows->index(1, 5))));
        QTRY_VERIFY(findItem(grid, u"cellEditor"_s));
        QQuickItem *editor = findItem(grid, u"cellEditor"_s);
        editor->setProperty("text", u"2026-02-30"_s);
        QVERIFY(editor->property("error").toBool());
        QTest::qWait(700); // the tooltip
        saveShot(window, u"cell-editor-invalid-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(grid, "closeEditor"));

        QVERIFY(QMetaObject::invokeMethod(dataGrid, "openPicker", Q_ARG(int, 3), Q_ARG(int, 5),
                                          Q_ARG(QVariant, QVariant())));
        QObject *calendar = popup(u"datePicker"_s);
        QTRY_VERIFY(calendar->property("opened").toBool());
        QTest::qWait(200);
        saveShot(window, u"cell-editor-date-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(calendar, "setText", Q_ARG(QString, u"2026-07-04"_s)));
        QVERIFY(QMetaObject::invokeMethod(calendar, "accept"));
        QTRY_VERIFY(!calendar->property("visible").toBool());
        QCOMPARE(rows->index(3, 5).data().toString(), u"2026-07-04"_s);
        QCOMPARE(rows->changeCount(), 2);
        browser->discardChanges();
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        // The value editor (M2.1b-2): JSON formatted and colored; long text edited and staged.
        QObject *valueEditor = popup(u"valueEditor"_s);
        QVERIFY(valueEditor);
        QVERIFY(QMetaObject::invokeMethod(dataGrid, "openValueEditor", Q_ARG(int, 0), Q_ARG(int, 8),
                                          Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(valueEditor->property("opened").toBool());
        auto *valueArea = valueEditor->findChild<QQuickItem *>(u"valueArea"_s);
        QVERIFY(valueArea);
        QVERIFY(valueArea->property("text").toString().startsWith(u"{\n  \"color\": \"red\""_s));
        QTest::qWait(250);
        saveShot(window, u"value-editor-json-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(valueEditor, "accept")); // unchanged: nothing staged
        QTRY_VERIFY(!valueEditor->property("visible").toBool());
        QCOMPARE(rows->changeCount(), 0);

        // The constructor (M2.1b-3): the same document as a tree; an edit there is staged as
        // text with the key order kept. The mode is remembered for the next JSON value.
        QVERIFY(QMetaObject::invokeMethod(dataGrid, "openValueEditor", Q_ARG(int, 0), Q_ARG(int, 8),
                                          Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(valueEditor->property("opened").toBool());
        QVERIFY(
            QMetaObject::invokeMethod(valueEditor, "setMode", Q_ARG(QString, u"constructor"_s)));
        QVERIFY(valueEditor->property("constructing").toBool());
        auto *constructor = valueEditor->findChild<QQuickItem *>(u"jsonConstructor"_s);
        QVERIFY(constructor && constructor->isVisible());
        auto *json = qvariant_cast<owl::app::JsonTreeModel *>(constructor->property("json"));
        QVERIFY(json);
        QCOMPARE(json->nodeCount(), 8);
        QTest::qWait(250);
        saveShot(window, u"value-editor-constructor-"_s + theme);
        const QModelIndex doc = json->index(0, 0);
        QVERIFY(json->setValue(json->index(0, 0, doc), u"blue"_s));
        json->addChild(json->index(1, 0, doc), u"number"_s);
        QVERIFY(QMetaObject::invokeMethod(valueEditor, "accept"));
        QTRY_VERIFY(!valueEditor->property("visible").toBool());
        QCOMPARE(rows->changeCount(), 1);
        QCOMPARE(rows->editText(0, 8).remove(u'\n').remove(u' '),
                 u"{\"color\":\"blue\",\"sizes\":[1,2,3,0],\"tags\":{\"new\":true}}"_s);
        browser->discardChanges();
        QVERIFY(QMetaObject::invokeMethod(dataGrid, "openValueEditor", Q_ARG(int, 1), Q_ARG(int, 8),
                                          Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(valueEditor->property("opened").toBool());
        QVERIFY(valueEditor->property("constructing").toBool());
        QVERIFY(QMetaObject::invokeMethod(valueEditor, "setMode", Q_ARG(QString, u"code"_s)));
        QVERIFY(QMetaObject::invokeMethod(valueEditor, "accept"));
        QTRY_VERIFY(!valueEditor->property("visible").toBool());
        QCOMPARE(rows->changeCount(), 0);

        QVERIFY(QMetaObject::invokeMethod(dataGrid, "openValueEditor", Q_ARG(int, 0), Q_ARG(int, 6),
                                          Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(valueEditor->property("opened").toBool());
        valueArea->setProperty("text", u"First line\nSecond line\n\nA longer third paragraph."_s);
        QTest::qWait(250);
        saveShot(window, u"value-editor-text-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(valueEditor, "accept"));
        QTRY_VERIFY(!valueEditor->property("visible").toBool());
        QCOMPARE(rows->changeCount(), 1);
        QCOMPARE(rows->editText(0, 6), u"First line\nSecond line\n\nA longer third paragraph."_s);
        browser->discardChanges();
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        // The binary editor (M2.1b-4): hex lines; a picture loaded from a file shows as the
        // image and is staged on OK.
        QVERIFY(QMetaObject::invokeMethod(dataGrid, "openValueEditor", Q_ARG(int, 0), Q_ARG(int, 7),
                                          Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(valueEditor->property("opened").toBool());
        QVERIFY(valueEditor->property("binary").toBool());
        QCOMPARE(valueEditor->property("mode").toString(), u"hex"_s);
        auto *binaryViewer = valueEditor->findChild<QQuickItem *>(u"binaryViewer"_s);
        QVERIFY(binaryViewer && binaryViewer->isVisible());
        auto *bytes = qvariant_cast<owl::app::BinaryValue *>(binaryViewer->property("value"));
        QVERIFY(bytes);
        QCOMPARE(bytes->size(), 17);
        QTest::qWait(250);
        saveShot(window, u"value-editor-hex-"_s + theme);

        QTemporaryDir pictures;
        const QString picture = pictures.filePath(u"owl.png"_s);
        {
            QImage image(240, 160, QImage::Format_ARGB32);
            image.fill(QColor(u"#3b82f6"_s));
            for (int x = 0; x < 240; ++x)
                for (int y = 60; y < 100; ++y)
                    image.setPixelColor(x, y, QColor(u"#f59e0b"_s));
            QVERIFY(image.save(picture, "PNG"));
        }
        QVERIFY(QMetaObject::invokeMethod(valueEditor, "loadFile",
                                          Q_ARG(QUrl, QUrl::fromLocalFile(picture))));
        QCOMPARE(valueEditor->property("mode").toString(), u"image"_s);
        QCOMPARE(bytes->imageSize(), QSize(240, 160));
        QTest::qWait(300);
        saveShot(window, u"value-editor-image-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(valueEditor, "accept"));
        QTRY_VERIFY(!valueEditor->property("visible").toBool());
        QCOMPARE(rows->changeCount(), 1);
        QFile png(picture);
        QVERIFY(png.open(QIODevice::ReadOnly));
        QCOMPARE(rows->bytesAt(0, 7), png.readAll());
        browser->discardChanges();
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        // Foreign keys (M2.2): the lookup picker lists the parent's rows with their name and
        // writes the key; following the key opens the parent table filtered to that row.
        QCOMPARE(browser->foreignKeyColumns(), QStringList{u"category_id"_s});
        QVERIFY(QMetaObject::invokeMethod(dataGrid, "openValueEditor", Q_ARG(int, 0), Q_ARG(int, 9),
                                          Q_ARG(QVariant, QVariant())));
        QObject *lookup = popup(u"lookupPicker"_s);
        QVERIFY(lookup);
        QTRY_VERIFY(lookup->property("opened").toBool());
        QTRY_COMPARE(lookup->property("rows").toList().size(), 3);
        QCOMPARE(lookup->property("display").toString(), u"name"_s);
        QTest::qWait(250);
        saveShot(window, u"fk-lookup-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(lookup, "choose", Q_ARG(int, 2)));
        QTRY_VERIFY(!lookup->property("visible").toBool());
        QCOMPARE(rows->editText(0, 9), u"3"_s);
        browser->discardChanges();

        const int productTab = window->property("currentTab").toInt();
        QVERIFY(
            QMetaObject::invokeMethod(dataGrid, "followReference", Q_ARG(int, 0), Q_ARG(int, 9)));
        QTRY_COMPARE(window->property("tabCount").toInt(), 3);
        QQuickItem *categoryTab = nullptr;
        const std::function<void(QQuickItem *)> walk = [&](QQuickItem *item) {
            if (item->objectName() == u"objectTab"
                && item->property("stateKey").toString().contains(u"\"category\""_s))
                categoryTab = item;
            for (QQuickItem *child : item->childItems())
                walk(child);
        };
        walk(window->contentItem());
        QVERIFY(categoryTab);
        auto *categoryGrid = findItem(categoryTab, u"dataGridTable"_s);
        QVERIFY(categoryGrid);
        QTRY_COMPARE(categoryGrid->property("rows").toInt(), 1);
        auto *categoryBrowser
            = categoryGrid->parentItem()->property("browser").value<owl::app::TableBrowser *>();
        QCOMPARE(categoryBrowser->where(), u"\"id\" = 2"_s);
        QTest::qWait(250);
        saveShot(window, u"fk-jump-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(window, "closeTab",
                                          Q_ARG(int, window->property("currentTab").toInt()),
                                          Q_ARG(QVariant, true)));
        QTRY_COMPARE(window->property("tabCount").toInt(), 2);
        window->setProperty("currentTab", productTab);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        // The command palette (decision 220): Ctrl+K, type, Enter runs the best match; with
        // nothing typed it lists the recent picks; Ctrl+Shift+P opens it too, Esc closes it.
        {
            const bool panel = window->property("bottomPanelVisible").toBool();
            QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
            QQuickItem *paletteField = findItem(window->contentItem(), u"paletteField"_s);
            QVERIFY(paletteField);
            QTRY_VERIFY(paletteField->hasActiveFocus());
            for (const QChar c : u"bott"_s)
                QTest::keyClick(window, c.toLatin1());
            QQuickItem *paletteList = findItem(window->contentItem(), u"paletteList"_s);
            QTRY_VERIFY(paletteList->property("count").toInt() >= 1);
            QTest::qWait(150);
            saveShot(window, u"command-palette-"_s + theme);
            QTest::keyClick(window, Qt::Key_Return);
            QTRY_COMPARE(window->property("bottomPanelVisible").toBool(), !panel);
            QTRY_VERIFY(!paletteField->isVisible());

            QTest::keyClick(window, Qt::Key_P, Qt::ControlModifier | Qt::ShiftModifier);
            QTRY_VERIFY(paletteField->hasActiveFocus());
            QTRY_VERIFY(paletteList->property("count").toInt() >= 1); // the recent pick
            QTest::keyClick(window, Qt::Key_Return);
            QTRY_COMPARE(window->property("bottomPanelVisible").toBool(), panel);

            QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
            QTRY_VERIFY(paletteField->hasActiveFocus());
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(!paletteField->isVisible());
            QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
        }

        // Objects (decision 221): "@custo" finds the session's customer table; Enter opens its
        // data, Shift+Enter its structure.
        {
            const int tabs = window->property("tabCount").toInt();
            const int dataTab = window->property("currentTab").toInt();
            const auto palettePick = [&](const QString &typed) {
                QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
                QTRY_VERIFY(findItem(window->contentItem(), u"paletteField"_s));
                QQuickItem *paletteField = findItem(window->contentItem(), u"paletteField"_s);
                QQuickItem *paletteList = findItem(window->contentItem(), u"paletteList"_s);
                QTRY_VERIFY(paletteField->hasActiveFocus());
                for (const QChar c : typed)
                    QTest::keyClick(window, c.toLatin1());
                QTRY_VERIFY(paletteList->property("count").toInt() >= 1);
            };
            palettePick(u"@custo"_s);
            QTest::qWait(150);
            saveShot(window, u"command-palette-objects-"_s + theme);
            QTest::keyClick(window, Qt::Key_Return);
            QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
            palettePick(u"@custo"_s);
            QTest::keyClick(window, Qt::Key_Return, Qt::ShiftModifier);
            QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 2);
            QTRY_VERIFY(findItem(window->contentItem(), u"structureTab"_s));
            auto *commands = owl::app::CommandRegistry::instance();
            commands->trigger(u"workspace.closeTab"_s);
            QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
            window->setProperty("currentTab", tabs);
            commands->trigger(u"workspace.closeTab"_s);
            QTRY_COMPARE(window->property("tabCount").toInt(), tabs);
            window->setProperty("currentTab", dataTab);
            QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
        }

        // The product's structure in its own tab (decision 212): F4 on the data tab.
        QTest::keyClick(window, Qt::Key_F4);
        QTRY_COMPARE(window->property("tabCount").toInt(), 3);
        QTRY_VERIFY(findItem(window->contentItem(), u"structureTab"_s));
        QQuickItem *structureTab = findItem(window->contentItem(), u"structureTab"_s);
        QQuickItem *columnsList = findItem(structureTab, u"columnsList"_s);
        QVERIFY(columnsList);
        QTRY_VERIFY(findItem(columnsList, u"structureRows"_s)->property("count").toInt() > 0);
        // SQLite is edited (decision 215): the name is a field; it has no comments.
        QTRY_VERIFY(findItem(structureTab, u"tableNameField"_s)->isVisible());
        QVERIFY(!findItem(structureTab, u"tableCommentField"_s)->isVisible());
        QVERIFY(!findItem(structureTab, u"structureStaged"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"structure-columns-"_s + theme);
        // The column's panel (decision 217): half the tab; the type is picked from the
        // engine's types, filtered as it is typed.
        auto *structure = structureTab->findChild<owl::app::TableStructure *>();
        QVERIFY(structure);
        QTRY_VERIFY(structure->typeChoices().contains(u"REAL"_s));
        columnsList->setProperty("currentRow", 3); // weight REAL
        QQuickItem *columnPanel = findItem(structureTab, u"columnPanel"_s);
        QTRY_VERIFY(columnPanel->isVisible());
        QTRY_VERIFY(qAbs(columnPanel->width() - structureTab->width() / 2) < 2);
        QQuickItem *typeField = findItem(columnPanel, u"columnType"_s);
        QVERIFY(typeField);
        typeField->forceActiveFocus();
        QTRY_VERIFY(typeField->hasActiveFocus());
        QTest::keySequence(window, QKeySequence::SelectAll);
        for (const char key : {'N', 'U', 'M'})
            QTest::keyClick(window, key);
        auto *choiceList = typeField->findChild<QQuickItem *>(u"choiceList"_s);
        QVERIFY(choiceList);
        QTRY_VERIFY(choiceList->isVisible());
        QCOMPARE(choiceList->property("count").toInt(), 1); // NUMERIC
        QTest::qWait(150);
        saveShot(window, u"structure-type-choice-"_s + theme);
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(structure->columns().at(3).toMap().value(u"type"_s).toString(), u"NUMERIC"_s);
        structure->discard();
        // Keys and foreign keys: columns as chips, the referenced table's columns to pick.
        findItem(structureTab, u"structureSections"_s)->setProperty("currentIndex", 2);
        QQuickItem *fkList = findItem(structureTab, u"foreignKeysList"_s);
        fkList->setProperty("currentRow", 0);
        QTRY_VERIFY(findItem(structureTab, u"foreignKeysPanel"_s)->isVisible());
        QTRY_COMPARE(structure->tableColumns().value(u"main.category"_s).toStringList(),
                     (QStringList{u"id"_s, u"name"_s}));
        QVERIFY(structure->tableChoices().contains(u"category"_s));
        QTest::qWait(150);
        saveShot(window, u"structure-foreign-key-"_s + theme);
        findItem(structureTab, u"structureSections"_s)->setProperty("currentIndex", 1);
        QQuickItem *indexList = findItem(structureTab, u"indexesList"_s);
        const int index = structure->addItem(u"indexes"_s, u"index"_s);
        QVERIFY(structure->setItemValue(u"indexes"_s, index, u"columns"_s,
                                        QStringList{u"name"_s, u"lower(note)"_s}));
        QVERIFY(structure->setItemValue(u"indexes"_s, index, u"predicate"_s, u"price > 0"_s));
        indexList->setProperty("currentRow", index);
        QTRY_VERIFY(findItem(structureTab, u"indexesPanel"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"structure-index-"_s + theme);
        structure->discard();
        findItem(structureTab, u"structureSections"_s)->setProperty("currentIndex", 0);
        // A type change rebuilds the table: the preview starts with the PRAGMAs it sets.
        QVERIFY(structure->setColumnValue(3, u"type"_s, u"TEXT"_s));
        QTRY_VERIFY(findItem(structureTab, u"structureStaged"_s)->isVisible());
        QQuickItem *sqlPreview = findItem(structureTab, u"structurePreview"_s);
        QVERIFY(sqlPreview);
        QTRY_VERIFY(
            sqlPreview->property("text").toString().startsWith(u"PRAGMA foreign_keys = OFF"_s));
        QVERIFY(sqlPreview->property("text").toString().contains(u"owl_new_product"_s));
        QTest::qWait(150);
        saveShot(window, u"structure-rebuild-"_s + theme);
        // The columns list (decision 218): numbered rows, types in their family's color (a typed
        // type by its name), plain defaults in that color and SQL ones highlighted.
        {
            const QVariantList columns = structure->columns();
            QCOMPARE(columns.at(0).toMap().value(u"family"_s).toString(), u"integer"_s);
            QCOMPARE(columns.at(2).toMap().value(u"family"_s).toString(), u"real"_s);
            QCOMPARE(columns.at(3).toMap().value(u"family"_s).toString(), u"text"_s);
            QCOMPARE(columns.at(5).toMap().value(u"family"_s).toString(), u"datetime"_s);
        }
        QVERIFY(findItem(columnsList, u"rowNumber"_s));
        QVERIFY(!findItem(columnsList, u"sqlCell"_s));
        QVERIFY(structure->setColumnValue(2, u"defaultExpr"_s, u"0"_s));
        QVERIFY(structure->setColumnValue(5, u"defaultExpr"_s, u"CURRENT_DATE"_s));
        QTRY_VERIFY(findItem(columnsList, u"sqlCell"_s));
        QCOMPARE(findItem(columnsList, u"sqlCell"_s)->property("text").toString(),
                 u"CURRENT_DATE"_s);
        QTest::qWait(150);
        saveShot(window, u"structure-defaults-"_s + theme);
        structure->discard();
        QTRY_VERIFY(!findItem(structureTab, u"structureStaged"_s)->isVisible());
        QQuickItem *sectionsBar = findItem(structureTab, u"structureSections"_s);
        QVERIFY(sectionsBar);
        // Kind icons in the key, foreign key and check lists; WHERE and checks highlighted.
        const int partial = structure->addItem(u"indexes"_s, u"index"_s);
        QVERIFY(partial >= 0);
        QVERIFY(
            structure->setItemValue(u"indexes"_s, partial, u"columns"_s, QStringList{u"name"_s}));
        QVERIFY(structure->setItemValue(u"indexes"_s, partial, u"predicate"_s,
                                        u"price > 0 AND note IS NOT NULL"_s));
        sectionsBar->setProperty("currentIndex", 1);
        QTRY_VERIFY(findItem(findItem(structureTab, u"indexesList"_s), u"sqlCell"_s));
        QTest::qWait(150);
        saveShot(window, u"structure-indexes-list-"_s + theme);
        sectionsBar->setProperty("currentIndex", 2);
        QTest::qWait(150);
        saveShot(window, u"structure-foreign-keys-list-"_s + theme);
        const int check = structure->addItem(u"checks"_s);
        QVERIFY(check >= 0);
        QVERIFY(structure->setItemValue(u"checks"_s, check, u"expression"_s,
                                        u"weight BETWEEN 0 AND 1000"_s));
        sectionsBar->setProperty("currentIndex", 3);
        QTRY_VERIFY(findItem(findItem(structureTab, u"checksList"_s), u"sqlCell"_s));
        QTest::qWait(150);
        saveShot(window, u"structure-checks-list-"_s + theme);
        structure->discard();
        QTRY_VERIFY(!findItem(structureTab, u"structureStaged"_s)->isVisible());
        sectionsBar->setProperty("currentIndex", 5);
        QQuickItem *ddlText = findItem(structureTab, u"ddlText"_s);
        QVERIFY(ddlText);
        QTRY_VERIFY(ddlText->property("text").toString().contains(u"CREATE TABLE"_s));
        QTest::qWait(150);
        saveShot(window, u"structure-ddl-"_s + theme);
        // F4 again focuses the same tab; then it closes without asking.
        window->setProperty("currentTab", productTab);
        owl::app::CommandRegistry::instance()->trigger(u"object.structure"_s);
        QTRY_COMPARE(window->property("currentTab").toInt(), 2);
        QCOMPARE(window->property("tabCount").toInt(), 3);
        owl::app::CommandRegistry::instance()->trigger(u"workspace.closeTab"_s);
        QTRY_COMPARE(window->property("tabCount").toInt(), 2);
        window->setProperty("currentTab", productTab);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        // New Table… (decision 216): an empty structure tab, the name field focused.
        const QVariantList tables{QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, u"main"_s}},
                                  QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"tables"_s}}};
        QVERIFY(QMetaObject::invokeMethod(window, "newTable", Q_ARG(QString, shopId),
                                          Q_ARG(QVariant, QVariant(tables))));
        QTRY_COMPARE(window->property("tabCount").toInt(), 3);
        QTRY_VERIFY(findItem(window->contentItem(), u"structureTab"_s));
        QQuickItem *newTab = findItem(window->contentItem(), u"structureTab"_s);
        auto *created = newTab->findChild<owl::app::TableStructure *>();
        QVERIFY(created);
        QTRY_VERIFY(created->isCreating() && created->isLoaded());
        QTRY_VERIFY(findItem(newTab, u"tableNameField"_s)->hasActiveFocus());
        QVERIFY(!findItem(newTab, u"openDataButton"_s)->isVisible());
        created->setTableName(u"invoice"_s);
        const int first = created->addColumn();
        QVERIFY(created->setColumnValue(first, u"name"_s, u"id"_s));
        QVERIFY(created->setColumnValue(first, u"type"_s, u"INTEGER"_s));
        const int key = created->addItem(u"indexes"_s, u"primary"_s);
        QVERIFY(created->setItemValue(u"indexes"_s, key, u"columns"_s, u"id"_s));
        created->addColumn();
        QQuickItem *createSql = findItem(newTab, u"structurePreview"_s);
        QTRY_VERIFY(createSql->property("text").toString().startsWith(u"CREATE TABLE"_s));
        QTest::qWait(150);
        saveShot(window, u"structure-new-table-"_s + theme);
        created->discard();
        owl::app::CommandRegistry::instance()->trigger(u"workspace.closeTab"_s);
        QTRY_COMPARE(window->property("tabCount").toInt(), 2);
        window->setProperty("currentTab", productTab);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        // A view in its object editor (database-objects.md §2): F4's path for views opens it;
        // an edit shows in the DDL tab and the staged bar; typing into the DDL takes over.
        {
            const QVariantMap mainDb{{u"kind"_s, u"database"_s}, {u"name"_s, u"main"_s}};
            const QVariantMap viewsGroup{{u"kind"_s, u"group"_s}, {u"name"_s, u"views"_s}};
            const QVariantList viewPath{
                mainDb, viewsGroup,
                QVariantMap{{u"kind"_s, u"view"_s}, {u"name"_s, u"recent_orders"_s}}};
            QVERIFY(QMetaObject::invokeMethod(window, "openStructure", Q_ARG(QString, shopId),
                                              Q_ARG(QVariant, QVariant(viewPath)),
                                              Q_ARG(QString, u"recent_orders"_s)));
            QTRY_COMPARE(window->property("tabCount").toInt(), 3);
            QTRY_VERIFY(findItem(window->contentItem(), u"objectEditorTab"_s));
            QQuickItem *editorTab = findItem(window->contentItem(), u"objectEditorTab"_s);
            auto *viewEditor = editorTab->findChild<owl::app::ObjectEditor *>();
            QVERIFY(viewEditor);
            QTRY_VERIFY(viewEditor->isLoaded());
            QCOMPARE(viewEditor->lockReason(), QString());
            QQuickItem *nameField = findItem(editorTab, u"viewNameField"_s);
            QVERIFY(nameField);
            QCOMPARE(nameField->property("text").toString(), u"recent_orders"_s);
            QVERIFY(!findItem(editorTab, u"viewCommentField"_s)->isVisible()); // SQLite
            QVERIFY(!findItem(editorTab, u"viewCheckOption"_s)->isVisible());
            QQuickItem *queryArea
                = findItem(findItem(editorTab, u"viewQueryEditor"_s), u"sqlEditorArea"_s);
            QVERIFY(queryArea);
            QCOMPARE(queryArea->property("text").toString(), u"SELECT * FROM orders"_s);
            QTest::qWait(150);
            saveShot(window, u"object-editor-view-"_s + theme);

            // Typing the query stages it; the DDL follows.
            queryArea->setProperty("text", u"SELECT * FROM orders WHERE id > 10"_s);
            QTRY_COMPARE(viewEditor->changeCount(), 1);
            QTRY_VERIFY(findItem(editorTab, u"objectEditorStaged"_s)->isVisible());
            QQuickItem *ddlArea
                = findItem(findItem(editorTab, u"objectEditorDdl"_s), u"sqlEditorArea"_s);
            QVERIFY(ddlArea);
            QTRY_VERIFY(ddlArea->property("text").toString().startsWith(u"DROP VIEW"_s));
            QVERIFY(!viewEditor->isHandEdited());
            QTest::qWait(150);
            saveShot(window, u"object-editor-staged-"_s + theme);
            QQuickItem *sections = findItem(editorTab, u"objectEditorSections"_s);
            sections->setProperty("currentIndex", 6); // DDL
            ddlArea->setProperty("text",
                                 u"DROP VIEW recent_orders;\nCREATE VIEW recent_orders "
                                 u"AS SELECT id FROM orders;"_s);
            QTRY_VERIFY(viewEditor->isHandEdited());
            QTRY_VERIFY(findItem(editorTab, u"objectEditorHandBanner"_s)->isVisible());
            QVERIFY(!nameField->isEnabled());
            QTest::qWait(150);
            saveShot(window, u"object-editor-ddl-hand-"_s + theme);
            viewEditor->backToForm();
            QTRY_VERIFY(!findItem(editorTab, u"objectEditorHandBanner"_s)->isVisible());
            QTRY_VERIFY(ddlArea->property("text").toString().startsWith(u"DROP VIEW"_s));
            viewEditor->discard();
            QTRY_COMPARE(queryArea->property("text").toString(), u"SELECT * FROM orders"_s);
            QTRY_VERIFY(!findItem(editorTab, u"objectEditorStaged"_s)->isVisible());
            sections->setProperty("currentIndex", 2);
            QTRY_COMPARE(viewEditor->columns().size(), 2);
            QTest::qWait(150);
            saveShot(window, u"object-editor-columns-"_s + theme);
            // Dependencies (decision 256): SQLite's by name; a row opens the table's data.
            QVERIFY(!findItem(editorTab, u"objectEditorIndexesSection"_s)->isVisible());
            sections->setProperty("currentIndex", 4);
            QTRY_COMPARE(viewEditor->dependencies().size(), 1);
            QCOMPARE(viewEditor->dependencies().first().toMap().value(u"name"_s).toString(),
                     u"orders"_s);
            QQuickItem *dependencyList = findItem(editorTab, u"objectEditorDependencies"_s);
            QVERIFY(dependencyList);
            QTRY_COMPARE(findItem(dependencyList, u"structureRows"_s)->property("count").toInt(),
                         1);
            QTest::qWait(150);
            saveShot(window, u"object-editor-dependencies-"_s + theme);
            QVERIFY(QMetaObject::invokeMethod(dependencyList, "activated", Q_ARG(int, 0)));
            QTRY_COMPARE(window->property("tabCount").toInt(), 4);
            QTRY_COMPARE(window->property("title").toString(), u"orders — OwlSql"_s);
            owl::app::CommandRegistry::instance()->trigger(u"workspace.closeTab"_s);
            QTRY_COMPARE(window->property("tabCount").toInt(), 3);
            window->setProperty("currentTab", 2);
            owl::app::CommandRegistry::instance()->trigger(u"workspace.closeTab"_s);
            QTRY_COMPARE(window->property("tabCount").toInt(), 2);
            QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

            // New View…: the name field focused; Apply creates it and the tab follows.
            QVERIFY(QMetaObject::invokeMethod(
                window, "newObject", Q_ARG(QString, shopId),
                Q_ARG(QVariant, QVariant(QVariantList{mainDb, viewsGroup})),
                Q_ARG(QString, u"view"_s)));
            QTRY_COMPARE(window->property("tabCount").toInt(), 3);
            QTRY_VERIFY(findItem(window->contentItem(), u"objectEditorTab"_s));
            QQuickItem *newViewTab = findItem(window->contentItem(), u"objectEditorTab"_s);
            auto *createdView = newViewTab->findChild<owl::app::ObjectEditor *>();
            QVERIFY(createdView);
            QTRY_VERIFY(createdView->isCreating() && createdView->isLoaded());
            QTRY_VERIFY(findItem(newViewTab, u"viewNameField"_s)->hasActiveFocus());
            QVERIFY(createdView->set(u"name"_s, u"cheap_products"_s));
            QVERIFY(
                createdView->set(u"query"_s, u"SELECT id, name FROM product WHERE price < 20"_s));
            QTRY_VERIFY(findItem(newViewTab, u"objectEditorStaged"_s)->isVisible());
            QTest::qWait(150);
            saveShot(window, u"object-editor-new-view-"_s + theme);
            QVERIFY(QMetaObject::invokeMethod(newViewTab, "confirmApply"));
            QTRY_VERIFY(!createdView->isCreating());
            QCOMPARE(createdView->applyError(), QString());
            QTRY_COMPARE(window->property("title").toString(), u"cheap_products · View — OwlSql"_s);

            // Drop… from the viewEditor: the dialog with the statement; the tab closes.
            QVERIFY(QMetaObject::invokeMethod(newViewTab, "dropRequested"));
            auto *dialog = window->findChild<QObject *>(u"objectActionDialog"_s);
            QVERIFY(dialog);
            QTRY_VERIFY(dialog->property("opened").toBool());
            auto *action = dialog->findChild<owl::app::ObjectAction *>();
            QVERIFY(action);
            QCOMPARE(action->statements(), QStringList{u"DROP VIEW \"main\".\"cheap_products\""_s});
            QTest::qWait(150);
            saveShot(window, u"object-drop-dialog-"_s + theme);
            action->run();
            QTRY_COMPARE(window->property("tabCount").toInt(), 2);
            QTRY_VERIFY(!dialog->property("visible").toBool());
            QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

            // New Trigger… on a table (decision 260): the table filled in, only SQLite's fields
            // shown, the body typed; Apply, the tab titled; Drop… closes it.
            const QVariantList productTriggers{
                mainDb, QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"tables"_s}},
                QVariantMap{{u"kind"_s, u"table"_s}, {u"name"_s, u"product"_s}},
                QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"triggers"_s}}};
            QVERIFY(QMetaObject::invokeMethod(window, "newObject", Q_ARG(QString, shopId),
                                              Q_ARG(QVariant, QVariant(productTriggers)),
                                              Q_ARG(QString, u"trigger"_s)));
            QTRY_COMPARE(window->property("tabCount").toInt(), 3);
            QTRY_COMPARE(window->property("title").toString(), u"New Trigger — OwlSql"_s);
            QTRY_VERIFY(findItem(window->contentItem(), u"objectEditorTab"_s));
            QQuickItem *triggerTab = findItem(window->contentItem(), u"objectEditorTab"_s);
            auto *trigger = triggerTab->findChild<owl::app::ObjectEditor *>();
            QVERIFY(trigger);
            QTRY_VERIFY(trigger->isCreating() && trigger->isLoaded());
            QTRY_VERIFY(findItem(triggerTab, u"triggerNameField"_s)->hasActiveFocus());
            QCOMPARE(findItem(triggerTab, u"triggerTableField"_s)->property("text").toString(),
                     u"product"_s);
            QVERIFY(findItem(triggerTab, u"triggerWhen"_s)->isVisible());
            QVERIFY(findItem(triggerTab, u"triggerEvent"_s)->isVisible()); // one event
            QVERIFY(!findItem(triggerTab, u"triggerFunction"_s)->isVisible()); // PostgreSQL's
            QVERIFY(!findItem(triggerTab, u"triggerLevel"_s)->isVisible());
            QVERIFY(!findItem(triggerTab, u"triggerOrder"_s)->isVisible()); // MySQL's
            QVERIFY(!findItem(triggerTab, u"triggerCommentField"_s)->isVisible());
            QVERIFY(!findItem(triggerTab, u"objectEditorOpenData"_s)->isVisible());
            QVERIFY(trigger->set(u"name"_s, u"product_repriced"_s));
            QVERIFY(trigger->set(u"timing"_s, u"AFTER"_s));
            QVERIFY(trigger->set(u"events"_s, QStringList{u"UPDATE"_s}));
            QTRY_VERIFY(findItem(triggerTab, u"triggerUpdateColumns"_s)->isVisible());
            QVERIFY(trigger->set(u"updateColumns"_s, QStringList{u"price"_s}));
            QVERIFY(trigger->set(u"when"_s, u"new.price <> old.price"_s));
            QQuickItem *triggerBody
                = findItem(findItem(triggerTab, u"triggerBodyEditor"_s), u"sqlEditorArea"_s);
            QVERIFY(triggerBody);
            triggerBody->setProperty("text",
                                     u"UPDATE product SET note = 'repriced' WHERE id = new.id"_s);
            QTRY_COMPARE(trigger->values().value(u"body"_s).toString(),
                         u"UPDATE product SET note = 'repriced' WHERE id = new.id"_s);
            QCOMPARE(trigger->previewError(), QString());
            QTRY_VERIFY(findItem(triggerTab, u"objectEditorStaged"_s)->isVisible());
            QTest::qWait(150);
            saveShot(window, u"object-editor-new-trigger-"_s + theme);
            QVERIFY(QMetaObject::invokeMethod(triggerTab, "confirmApply"));
            QTRY_VERIFY(!trigger->isCreating());
            QCOMPARE(trigger->applyError(), QString());
            QTRY_COMPARE(window->property("title").toString(),
                         u"product_repriced · Trigger — OwlSql"_s);
            QTRY_VERIFY(trigger->isLoaded() && !trigger->isLoading());
            QCOMPARE(trigger->original().value(u"updateColumns"_s).toStringList(),
                     QStringList{u"price"_s});
            QCOMPARE(triggerBody->property("text").toString(),
                     u"UPDATE product SET note = 'repriced' WHERE id = new.id;"_s);

            QVERIFY(QMetaObject::invokeMethod(triggerTab, "dropRequested"));
            QTRY_VERIFY(dialog->property("opened").toBool());
            QCOMPARE(dialog->property("title").toString(), u"Drop trigger “product_repriced”?"_s);
            QTRY_COMPARE(action->statements(),
                         QStringList{u"DROP TRIGGER \"main\".\"product_repriced\""_s});
            action->run();
            QTRY_COMPARE(window->property("tabCount").toInt(), 2);
            QTRY_VERIFY(!dialog->property("visible").toBool());
            window->setProperty("currentTab", productTab);
            QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
        }

        // A query tab: highlighted SQL, the statement at the cursor tinted, run with Ctrl+Enter.
        QVERIFY(QMetaObject::invokeMethod(window, "newQuery", Q_ARG(QString, shopId)));
        QTRY_COMPARE(window->property("tabCount").toInt(), 3);
        QTRY_VERIFY(findItem(window->contentItem(), u"queryTab"_s));
        QQuickItem *queryTab = findItem(window->contentItem(), u"queryTab"_s);
        QQuickItem *area = findItem(queryTab, u"sqlEditorArea"_s);
        QVERIFY(area);
        area->setProperty(
            "text",
            u"-- products\nSELECT id, name, price\n  FROM product\n WHERE id <= 5;\n\n"
            u"SELECT count(*) FROM product;\n"_s);
        area->setProperty("cursorPosition", 20);
        window->requestActivate();
        area->forceActiveFocus();
        QTest::qWait(300); // the statement index follows edits after 150 ms
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        const auto queryRows = [queryTab] {
            QQuickItem *table = findItem(queryTab, u"dataGridTable"_s);
            return table ? table->property("rows").toInt() : -1;
        };
        QTRY_COMPARE(queryRows(), 5);
        QQuickItem *summary = findItem(queryTab, u"runSummary"_s);
        QVERIFY(summary);
        QTRY_VERIFY2(summary->property("text").toString().startsWith(u"5 row"_s),
                     qPrintable(summary->property("text").toString()));
        QTest::qWait(250);
        saveShot(window, u"query-tab-"_s + theme);
        // A failing statement: the error in the status line.
        area->setProperty("text", u"SELECT * FROM missing_table;"_s);
        QVERIFY(QMetaObject::invokeMethod(queryTab, "run", Q_ARG(QString, u"all"_s)));
        QTRY_VERIFY(summary->property("text").toString().contains(u"missing_table"_s));
        QTest::qWait(150);
        auto *editorController = findItem(queryTab, u"sqlEditor"_s)
                                     ->property("controller")
                                     .value<owl::app::EditorController *>();
        QVERIFY(editorController);
        QTRY_VERIFY(editorController->hasError());
        QTRY_VERIFY(findItem(queryTab, u"runMessages"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"query-tab-error-"_s + theme);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        // A placeholder asks for its value; two statements with rows give two result tabs.
        area->setProperty("text",
                          u"SELECT id, name FROM product WHERE id <= :max;\n\n"
                          u"SELECT count(*) AS n FROM product;\n"_s);
        QVERIFY(QMetaObject::invokeMethod(queryTab, "run", Q_ARG(QString, u"all"_s)));
        auto *paramsDialog = queryTab->findChild<QObject *>(u"paramsDialog"_s);
        QVERIFY(paramsDialog);
        QTRY_VERIFY(paramsDialog->property("opened").toBool());
        QTRY_VERIFY(findItem(window->contentItem(), u"paramValue"_s));
        findItem(window->contentItem(), u"paramValue"_s)->setProperty("text", u"3"_s);
        QTest::qWait(250);
        saveShot(window, u"query-tab-params-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(paramsDialog, "accept"));
        QTRY_COMPARE(queryTab->property("resultTabs").toList().size(), 2);
        QTRY_VERIFY(!editorController->hasError());
        QTRY_COMPARE(queryRows(), 1); // the last result: count(*)
        QQuickItem *resultTabs = findItem(queryTab, u"resultTabs"_s);
        QVERIFY(resultTabs);
        QVERIFY(QMetaObject::invokeMethod(resultTabs, "setCurrentIndex", Q_ARG(int, 0)));
        QTRY_COMPARE(queryRows(), 3);
        QTest::qWait(150);
        saveShot(window, u"query-tab-results-"_s + theme);

        // Zoom scales the whole window and comes back.
        ThemeManager::instance()->setZoom(150);
        QTest::qWait(150);
        saveShot(window, u"zoom-150-"_s + theme);
        ThemeManager::instance()->setZoom(100);
        QTest::qWait(50);

        // Values colored by type family.
        area->setProperty("text",
                          u"SELECT 42 AS integer_v, 4.25 AS real_v, 'text' AS text_v, "
                          u"x'CAFE' AS binary_v, NULL AS null_v;"_s);
        QVERIFY(QMetaObject::invokeMethod(queryTab, "run", Q_ARG(QString, u"all"_s)));
        QTRY_COMPARE(queryTab->property("resultTabs").toList().size(), 1);
        QTRY_COMPARE(queryRows(), 1);
        QTest::qWait(150);
        saveShot(window, u"grid-types-"_s + theme);

        // An unbounded write asks first; cancelled, nothing runs.
        area->setProperty("text", u"DELETE FROM product;"_s);
        QVERIFY(QMetaObject::invokeMethod(queryTab, "run", Q_ARG(QString, u"all"_s)));
        auto *guardDialog = queryTab->findChild<QObject *>(u"runGuardDialog"_s);
        QVERIFY(guardDialog);
        QTRY_VERIFY(guardDialog->property("opened").toBool());
        QTest::qWait(250);
        saveShot(window, u"query-tab-guard-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(guardDialog, "reject"));
        QTRY_VERIFY(!guardDialog->property("visible").toBool());
        QCOMPARE(queryTab->property("resultTabs").toList().size(), 1); // the type colors run
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        // Manual commit (decision 211): the status bar shows the open transaction with Commit /
        // Rollback; closing the tab asks what to do with it.
        QQuickItem *chrome = window->contentItem(); // the footer included
        QVERIFY(QMetaObject::invokeMethod(queryTab, "setAutocommit", Q_ARG(bool, false)));
        QQuickItem *toggle = findItem(chrome, u"autocommitToggle"_s);
        QVERIFY(toggle);
        QTRY_VERIFY(toggle->isVisible());
        area->setProperty("text", u"UPDATE product SET name = name WHERE id = 1;"_s);
        QVERIFY(QMetaObject::invokeMethod(queryTab, "run", Q_ARG(QString, u"all"_s)));
        QTRY_COMPARE(queryTab->property("txState").toString(), u"open"_s);
        QQuickItem *commitButton = findItem(chrome, u"commitButton"_s);
        QVERIFY(commitButton);
        QTRY_VERIFY(commitButton->isVisible());
        QVERIFY(!toggle->isVisible());
        QTest::qWait(150);
        saveShot(window, u"transaction-open-"_s + theme);
        QVERIFY(
            QMetaObject::invokeMethod(window, "closeTab", Q_ARG(int, 2), Q_ARG(QVariant, false)));
        auto *closeTx = window->findChild<QObject *>(u"closeTxDialog"_s);
        QVERIFY(closeTx);
        QTRY_VERIFY(closeTx->property("opened").toBool());
        QTest::qWait(250);
        saveShot(window, u"transaction-close-tab-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(closeTx, "reject"));
        QTRY_VERIFY(!closeTx->property("visible").toBool());
        QCOMPARE(window->property("tabCount").toInt(), 3);
        QVERIFY(QMetaObject::invokeMethod(queryTab, "rollback"));
        QTRY_COMPARE(queryTab->property("txState").toString(), u"idle"_s);
        QTRY_VERIFY(toggle->isVisible());
        QVERIFY(QMetaObject::invokeMethod(queryTab, "setAutocommit", Q_ARG(bool, true)));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        // The Log: every statement sent, catalog queries included; an entry opens in a new tab.
        window->setProperty("bottomPanelVisible", true);
        auto *log = owl::app::AppContext::current()->log();
        QVERIFY(log);
        QQuickItem *logList = findItem(window->contentItem(), u"logList"_s);
        QVERIFY(logList);
        QTRY_VERIFY(logList->property("count").toInt() > 0);
        const auto logRow = [log](const QString &sql) {
            for (int row = 0; row < log->rowCount(); ++row) {
                if (log->data(log->index(row), owl::app::LogModel::SqlRole).toString() == sql)
                    return row;
            }
            return -1;
        };
        const QString counted = u"SELECT count(*) AS n FROM product"_s;
        QVERIFY(logRow(counted) >= 0);
        QCOMPARE(log->data(log->index(logRow(counted)), owl::app::LogModel::KindRole).toString(),
                 u"user"_s);
        const int all = log->rowCount();
        log->setShowInternal(false);
        QVERIFY(log->rowCount() < all);
        QTest::qWait(250);
        saveShot(window, u"log-panel-"_s + theme);
        QQuickItem *logView = findItem(window->contentItem(), u"logView"_s);
        QVERIFY(logView);
        QVERIFY(QMetaObject::invokeMethod(logView, "openEntry", Q_ARG(int, logRow(counted))));
        QTRY_COMPARE(window->property("tabCount").toInt(), 4);
        const auto currentEditorText = [window] {
            QVariant tab;
            QMetaObject::invokeMethod(window, "currentQueryTab", Q_RETURN_ARG(QVariant, tab));
            auto *item = tab.value<QQuickItem *>();
            QQuickItem *editorArea = item ? findItem(item, u"sqlEditorArea"_s) : nullptr;
            return editorArea ? editorArea->property("text").toString() : QString();
        };
        QTRY_COMPARE(currentEditorText(), counted);

        // History: what the user ran (not browsing or catalog queries), searchable.
        auto *history = owl::app::AppContext::current()->history();
        QVERIFY(history && history->isAvailable());
        QQuickItem *bottomPanel = findItem(window->contentItem(), u"bottomPanel"_s);
        QVERIFY(bottomPanel);
        bottomPanel->setProperty("currentIndex", 1);
        QQuickItem *historyList = findItem(window->contentItem(), u"historyList"_s);
        QVERIFY(historyList);
        const auto historyRow = [history](const QString &sql) {
            for (int row = 0; row < history->rowCount(); ++row) {
                if (history->data(history->index(row), owl::app::HistoryModel::SqlRole).toString()
                    == sql)
                    return row;
            }
            return -1;
        };
        QTRY_VERIFY(historyRow(counted) >= 0);
        QVERIFY(historyRow(u"SELECT * FROM missing_table"_s) >= 0);
        for (int row = 0; row < history->rowCount(); ++row) {
            QVERIFY(!history->data(history->index(row), owl::app::HistoryModel::SqlRole)
                         .toString()
                         .contains(u"LIMIT 1001"_s)); // browsing is not history
        }
        QTest::qWait(250);
        saveShot(window, u"history-panel-"_s + theme);
        history->setSearch(u"missing"_s);
        QVERIFY(history->rowCount() >= 1); // history outlives the light run
        for (int row = 0; row < history->rowCount(); ++row) {
            QVERIFY(history->data(history->index(row), owl::app::HistoryModel::SqlRole)
                        .toString()
                        .contains(u"missing"_s));
        }
        QTest::qWait(150);
        saveShot(window, u"history-search-"_s + theme);
        QQuickItem *historyView = findItem(window->contentItem(), u"historyView"_s);
        QVERIFY(historyView);
        QVERIFY(QMetaObject::invokeMethod(historyView, "openEntry", Q_ARG(int, 0)));
        QTRY_COMPARE(window->property("tabCount").toInt(), 5);
        QTRY_COMPARE(currentEditorText(), u"SELECT * FROM missing_table"_s);
        history->setSearch({});
        bottomPanel->setProperty("currentIndex", 0);
        QVERIFY(
            QMetaObject::invokeMethod(window, "closeTab", Q_ARG(int, 4), Q_ARG(QVariant, true)));
        log->setShowInternal(true);
        window->setProperty("bottomPanelVisible", false);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
        QVERIFY(
            QMetaObject::invokeMethod(window, "closeTab", Q_ARG(int, 3), Q_ARG(QVariant, true)));
        QVERIFY(
            QMetaObject::invokeMethod(window, "closeTab", Q_ARG(int, 2), Q_ARG(QVariant, true)));
        QCOMPARE(window->property("tabCount").toInt(), 2);

        tree->setFilter(u"cust"_s);
        QTest::qWait(250);
        saveShot(window, u"object-tree-filtered-"_s + theme);
        tree->setFilter({});

        // Disconnected, the tab keeps its rows and says so; closing it leaves the Welcome tab.
        sessions->close(shopId);
        QTRY_VERIFY(sessions->state(shopId).isEmpty());
        QTest::qWait(150);
        saveShot(window, u"object-tab-disconnected-"_s + theme);
        owl::app::CommandRegistry::instance()->trigger(u"workspace.closeTab"_s);
        QCOMPARE(window->property("tabCount").toInt(), 1);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    // The shell reacts to real key presses and to commands triggered through the registry.
    void shellShortcutsAndCommands()
    {
        ThemeManager::instance()->setMode(ThemeManager::Mode::Dark);
        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QCOMPARE(window->property("bottomPanelVisible").toBool(), false);
        QTest::keyClick(window, Qt::Key_J, Qt::ControlModifier);
        QTRY_COMPARE(window->property("bottomPanelVisible").toBool(), true);
        QTest::keyClick(window, Qt::Key_J, Qt::ControlModifier);
        QTRY_COMPARE(window->property("bottomPanelVisible").toBool(), false);

        QCOMPARE(window->property("sidebarVisible").toBool(), true);
        QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier);
        QTRY_COMPARE(window->property("sidebarVisible").toBool(), false);

        auto *commands = owl::app::CommandRegistry::instance();
        commands->trigger(QStringLiteral("view.toggleSidebar"));
        QCOMPARE(window->property("sidebarVisible").toBool(), true);

        QCOMPARE(window->property("tabCount").toInt(), 1);
        commands->trigger(QStringLiteral("workspace.closeTab"));
        QCOMPARE(window->property("tabCount").toInt(), 0);
        commands->trigger(QStringLiteral("workspace.showWelcome"));
        QCOMPARE(window->property("tabCount").toInt(), 1);
        commands->trigger(QStringLiteral("workspace.showWelcome")); // no duplicate tab
        QCOMPARE(window->property("tabCount").toInt(), 1);

        commands->trigger(QStringLiteral("view.toggleBottomPanel"));
        QTest::qWait(150);
        saveShot(window, QStringLiteral("main-dark-panel"));
        commands->trigger(QStringLiteral("view.toggleBottomPanel"));

        // About: the version, and the build number and commit (decision 270).
        commands->trigger(QStringLiteral("help.about"));
        QTRY_VERIFY(findItem(window->contentItem(), u"aboutBuild"_s));
        QQuickItem *build = findItem(window->contentItem(), u"aboutBuild"_s);
        QTRY_VERIFY(build->isVisible());
        QCOMPARE(build->property("text").toString(),
                 u"Build %1, %2 (%3)"_s.arg(owl::core::buildNumber())
                     .arg(owl::core::commitHash(), owl::core::commitDate()));
        QTest::qWait(150);
        saveShot(window, QStringLiteral("about-dark"));
    }

    // Help → Plugins: each plugin found, loaded or not, with its version, description or problem
    // (what --list-plugins prints).
    void pluginsDialog()
    {
        for (const auto mode : {ThemeManager::Mode::Light, ThemeManager::Mode::Dark}) {
            ThemeManager::instance()->setMode(mode);
            QQmlApplicationEngine engine;
            owl::theme::IconProvider::install(engine);
            engine.loadFromModule("OwlSql.Ui", "Main");
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
            QVERIFY(window);
            QVERIFY(QTest::qWaitForWindowExposed(window));

            owl::app::CommandRegistry::instance()->trigger(QStringLiteral("help.plugins"));
            QTRY_VERIFY(findItem(window->contentItem(), u"pluginList"_s));
            QQuickItem *list = findItem(window->contentItem(), u"pluginList"_s);
            QTRY_VERIFY(list->isVisible());
            // The sample, the good fake and the two refused fakes.
            QTRY_COMPARE(list->property("count").toInt(), m_context->plugins()->installed().size());
            QCOMPARE(list->property("count").toInt(), 4);
            // Each row shows its status; a refused one its problem (the list scrolled to it).
            const auto shown = [list](const QString &name) {
                QList<QQuickItem *> items;
                findItems(list, name, items);
                QStringList texts;
                for (const QQuickItem *item : std::as_const(items)) {
                    if (item->isVisible())
                        texts << item->property("text").toString();
                }
                return texts;
            };
            QVERIFY(shown(u"pluginStatus"_s).contains(u"Loaded"_s));
            QTest::qWait(150);
            saveShot(window,
                     mode == ThemeManager::Mode::Light ? u"plugins-light"_s : u"plugins-dark"_s);
            QMetaObject::invokeMethod(list, "positionViewAtEnd");
            QTRY_VERIFY(shown(u"pluginStatus"_s).contains(u"Not loaded"_s));
            QVERIFY(shown(u"pluginProblem"_s).join(u'\n').contains(u"no license"_s));
        }
    }

    // A feature plugin's command runs from the window and shows its message
    // (specs/plugins.md §3.1).
    void pluginCommand()
    {
        QVERIFY(m_context->plugins()->commands().contains(u"sample.greet"_s));
        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *message = window->findChild<QObject *>(u"pluginMessage"_s);
        QVERIFY(message);
        owl::app::CommandRegistry::instance()->trigger(u"sample.greet"_s);
        QTRY_VERIFY(message->property("opened").toBool());
        QCOMPARE(message->property("title").toString(), u"Sample plugin"_s);
        QVERIFY(message->property("text").toString().startsWith(u"Hello from a plugin"_s));
        saveShot(window, u"plugin-message"_s);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    // A plugin's statements run on the query tab's connection, through its guard; its result
    // tab shows the plugin's QML until the tab runs again (specs/plugins.md §3.2).
    void pluginQuery()
    {
        owl::app::SessionManager *sessions = m_context->sessionManager();
        owl::app::Settings *settings = m_context->settings();
        auto *commands = owl::app::CommandRegistry::instance();
        const auto addLite = [&](const QString &name, const QString &level) {
            QVariantMap d = sessions->newDraft(u"sqlite"_s, QString());
            d.insert(u"name"_s, name);
            d.insert(u"level"_s, level);
            QVariantMap v = d.value(u"values"_s).toMap();
            v.insert(u"database"_s, u":memory:"_s);
            d.insert(u"values"_s, v);
            return sessions->save(d).value(u"id"_s).toString();
        };
        static QString devId;
        static QString prodId;
        if (devId.isEmpty()) {
            devId = addLite(u"plugin-dev"_s, u"dev"_s);
            prodId = addLite(u"plugin-prod"_s, u"prod"_s);
            QVERIFY(!devId.isEmpty() && !prodId.isEmpty());
        }

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        // A query tab, connected by running a statement.
        const auto openTab = [&](const QString &sessionId, const QString &sql) -> QQuickItem * {
            if (!QMetaObject::invokeMethod(window, "newQuery", Q_ARG(QString, sessionId)))
                return nullptr;
            QQuickItem *tab = nullptr;
            for (int i = 0; i < 100 && !tab; ++i) {
                QList<QQuickItem *> tabs;
                findItems(window->contentItem(), u"queryTab"_s, tabs);
                for (QQuickItem *t : std::as_const(tabs)) {
                    if (t->isVisible() && t->property("sessionId").toString() == sessionId)
                        tab = t;
                }
                if (!tab)
                    QTest::qWait(20);
            }
            if (!tab)
                return nullptr;
            findItem(tab, u"sqlEditorArea"_s)->setProperty("text", sql);
            findItem(tab, u"sqlEditorArea"_s)->setProperty("cursorPosition", 3);
            QTest::qWait(300); // the statement index follows edits after 150 ms
            QMetaObject::invokeMethod(tab, "run", Q_ARG(QString, u"all"_s));
            return tab;
        };
        const auto runFake = [&](const QString &sql) {
            settings->setValue(u"fake.outcome"_s, QString());
            settings->setValue(u"fake.sql"_s, sql);
            commands->trigger(u"fake.run"_s);
        };

        QQuickItem *queryTab = openTab(devId, u"SELECT 42 AS answer, 'x' AS name;"_s);
        QVERIFY(queryTab);
        QTRY_COMPARE(queryTab->property("resultTabs").toList().size(), 1);

        // Describe Statement: the sample plugin's tab, its QML given its model.
        commands->trigger(u"sample.describe"_s);
        QTRY_COMPARE(queryTab->property("pluginTabs").toList().size(), 1);
        QQuickItem *pluginTab = findItem(queryTab, u"pluginResultTab"_s);
        QVERIFY(pluginTab);
        QTRY_VERIFY(pluginTab->property("item").value<QObject *>());
        auto *model
            = pluginTab->property("item").value<QObject *>()->property("model").value<QObject *>();
        QVERIFY(model);
        const QPointer<QObject> modelAlive(model);
        QCOMPARE(model->property("columns").toList().size(), 2);
        QCOMPARE(model->property("columns").toList().first().toMap().value(u"name"_s), u"answer"_s);
        QTest::qWait(150);
        saveShot(window, u"plugin-result-tab"_s);

        // Rows past maxRows are cut, and say so.
        runFake(u"SELECT 1 AS a UNION ALL SELECT 2 UNION ALL SELECT 3"_s);
        QTRY_COMPARE(settings->value(u"fake.outcome"_s).toString(),
                     u"rows:2 truncated:1 columns:a"_s);
        runFake(u"SELECT * FROM missing_table"_s);
        QTRY_VERIFY(settings->value(u"fake.outcome"_s).toString().startsWith(u"error:"_s));

        // Running the tab again clears the plugin's tab.
        QVERIFY(QMetaObject::invokeMethod(queryTab, "run", Q_ARG(QString, u"all"_s)));
        QTRY_COMPARE(queryTab->property("pluginTabs").toList().size(), 0);
        QTRY_VERIFY(modelAlive.isNull()); // deleted by the host
        QVERIFY(QMetaObject::invokeMethod(window, "closeTab",
                                          Q_ARG(int, window->property("currentTab").toInt()),
                                          Q_ARG(QVariant, true)));

        // Production: an unbounded write is refused, a write asks first.
        queryTab = openTab(prodId, u"SELECT 1;"_s);
        QVERIFY(queryTab);
        QTRY_COMPARE(queryTab->property("resultTabs").toList().size(), 1);
        auto *guard = queryTab->findChild<QObject *>(u"runGuardDialog"_s);
        QVERIFY(guard);
        runFake(u"DELETE FROM t"_s);
        QTRY_VERIFY(
            settings->value(u"fake.outcome"_s).toString().startsWith(u"error:Permission:"_s));
        QVERIFY(!guard->property("opened").toBool());
        runFake(u"DELETE FROM t WHERE a = 1"_s);
        QTRY_VERIFY(guard->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(guard, "reject"));
        QTRY_COMPARE(settings->value(u"fake.outcome"_s).toString(),
                     u"error:Cancelled:Not run: declined"_s);
        runFake(u"DELETE FROM t WHERE a = 1"_s);
        QTRY_VERIFY(guard->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(guard, "accept"));
        QTRY_VERIFY(settings->value(u"fake.outcome"_s).toString().contains(u"no such table"_s));
        QVERIFY(QMetaObject::invokeMethod(window, "closeTab",
                                          Q_ARG(int, window->property("currentTab").toInt()),
                                          Q_ARG(QVariant, true)));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    // A plugin's own connections (specs/plugins.md §3.3): the session opened for it, statements
    // through the session's guard (a dialog over the window), the bulk table read, and the
    // connection going when the session disconnects.
    void pluginConnection()
    {
        owl::app::SessionManager *sessions = m_context->sessionManager();
        owl::app::Settings *settings = m_context->settings();
        auto *commands = owl::app::CommandRegistry::instance();
        static QTemporaryDir files;
        const QString file = files.filePath(u"plugin.db"_s);
        if (QFile db(file); !db.exists()) // SQLite sessions open existing files
            QVERIFY(db.open(QIODevice::WriteOnly));
        const auto addLite = [&](const QString &name, const QString &level) {
            QVariantMap d = sessions->newDraft(u"sqlite"_s, QString());
            d.insert(u"name"_s, name);
            d.insert(u"level"_s, level);
            QVariantMap v = d.value(u"values"_s).toMap();
            v.insert(u"database"_s, file);
            d.insert(u"values"_s, v);
            return sessions->save(d).value(u"id"_s).toString();
        };
        static QString devId;
        static QString prodId;
        if (devId.isEmpty()) {
            devId = addLite(u"own-dev"_s, u"dev"_s);
            prodId = addLite(u"own-prod"_s, u"prod"_s);
            QVERIFY(!devId.isEmpty() && !prodId.isEmpty());
        }

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        const auto fake
            = [&](const QString &command, const QString &key = {}, const QString &value = {}) {
                  settings->setValue(u"fake.outcome"_s, QString());
                  if (!key.isEmpty())
                      settings->setValue(u"fake."_s + key, value);
                  commands->trigger(u"fake."_s + command);
              };
        const auto outcome = [&] {
            return settings->value(u"fake.outcome"_s).toString();
        };

        // The session isn't open: the host opens it for the plugin.
        QCOMPARE(sessions->state(devId), QString());
        fake(u"open"_s, u"session"_s, u"own-dev"_s);
        QTRY_COMPARE(outcome(), u"opened"_s);
        QCOMPARE(sessions->state(devId), u"connected"_s);
        fake(u"sessions"_s);
        QTRY_VERIFY2(outcome().contains(u"own-dev:dev:1"_s), qPrintable(outcome()));
        QVERIFY(outcome().contains(u"own-prod:prod:0"_s));

        fake(u"runOwn"_s, u"sql"_s, u"CREATE TABLE parent (id INTEGER PRIMARY KEY)"_s);
        QTRY_VERIFY2(outcome().startsWith(u"rows:0"_s), qPrintable(outcome()));
        fake(u"runOwn"_s, u"sql"_s,
             u"CREATE TABLE child (id INTEGER PRIMARY KEY, "
             u"parent_id INTEGER REFERENCES parent (id))"_s);
        QTRY_VERIFY2(outcome().startsWith(u"rows:0"_s), qPrintable(outcome()));
        fake(u"tables"_s, u"container"_s, u"main"_s);
        QTRY_COMPARE(outcome(), u"tables:child,parent"_s);

        // Asked for (plugin API 5), a statement goes to the query history with the plugin's name.
        owl::app::HistoryStore *history = m_context->historyStore();
        settings->setValue(u"fake.history"_s, true);
        fake(u"runOwn"_s, u"sql"_s, u"SELECT 'plugin history' AS marker"_s);
        QTRY_VERIFY2(outcome().startsWith(u"rows:1"_s), qPrintable(outcome()));
        settings->setValue(u"fake.history"_s, false);
        fake(u"runOwn"_s, u"sql"_s, u"SELECT 'plugin polling' AS marker"_s);
        QTRY_VERIFY2(outcome().startsWith(u"rows:1"_s), qPrintable(outcome()));
        history->flush();
        const QList<owl::app::HistoryStore::Entry> recorded = history->search(
            {.text = u"plugin"_s, .sessionId = devId, .errorsOnly = false, .limit = 10});
        QCOMPARE(recorded.size(), 1);
        QCOMPARE(recorded.first().sql, u"SELECT 'plugin history' AS marker"_s);
        QCOMPARE(recorded.first().source, u"Fake feature"_s);
        QCOMPARE(recorded.first().sessionName, u"own-dev"_s);
        QCOMPARE(recorded.first().status, u"ok"_s);
        QCOMPARE(recorded.first().rows, 1);

        // A query tab with the plugin's statement, not run.
        const int tabsBefore = window->property("tabCount").toInt();
        fake(u"openQuery"_s, u"sql"_s, u"SELECT 'from a plugin'"_s);
        QCOMPARE(outcome(), u"query tab"_s);
        QTRY_COMPARE(window->property("tabCount").toInt(), tabsBefore + 1);
        QCOMPARE(window->property("currentTab").toInt(), tabsBefore);
        QVERIFY(QMetaObject::invokeMethod(window, "closeTab", Q_ARG(int, tabsBefore),
                                          Q_ARG(QVariant, true))); // its text: no question
        QCOMPARE(window->property("tabCount").toInt(), tabsBefore); // the workspace as it was
        fake(u"close"_s);

        // Production: a write asks over the window, an unbounded one is refused.
        fake(u"open"_s, u"session"_s, u"own-prod"_s);
        QTRY_COMPARE(outcome(), u"opened"_s);
        auto *guard = window->findChild<QObject *>(u"pluginGuardDialog"_s);
        QVERIFY(guard);
        fake(u"runOwn"_s, u"sql"_s, u"DELETE FROM child"_s);
        QTRY_VERIFY2(outcome().startsWith(u"error:Permission:"_s), qPrintable(outcome()));
        fake(u"runOwn"_s, u"sql"_s, u"DELETE FROM child WHERE id = 1"_s);
        QTRY_VERIFY(guard->property("opened").toBool());
        QTest::qWait(150);
        saveShot(window, u"plugin-guard"_s);
        QVERIFY(QMetaObject::invokeMethod(guard, "accept"));
        QTRY_VERIFY2(outcome().startsWith(u"rows:0"_s), qPrintable(outcome()));

        // Disconnecting the session closes the plugin's connection.
        sessions->close(prodId);
        QTRY_COMPARE(outcome(), u"closed"_s);
        sessions->close(devId);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    // A feature plugin's workspace tabs come back after a restart (specs/plugins.md §3.4): the
    // sample's List Tables tab from its state, waiting to be asked; one whose plugin is missing
    // as a placeholder that keeps its state.
    void pluginWorkspaceTabs()
    {
        owl::app::UiState *ui = m_context->uiState();
        const QVariant tabsBefore = ui->value(u"workspace.tabs"_s);
        const QVariant currentBefore = ui->value(u"workspace.currentTab"_s);
        const QString tablesState
            = uR"({"path":[{"kind":"database","name":"main"}],"sessionId":"nowhere"})"_s;
        ui->setValue(
            u"workspace.tabs"_s,
            QVariantList{QVariantMap{{u"kind"_s, u"plugin"_s},
                                     {u"title"_s, u"Activity"_s},
                                     {u"icon"_s, u"puzzle"_s},
                                     {u"path"_s, u"gone.activity"_s},
                                     {u"viewState"_s, QVariantMap{{u"state"_s, u"keep"_s}}}},
                         QVariantMap{{u"kind"_s, u"plugin"_s},
                                     {u"title"_s, u"Tables: main"_s},
                                     {u"icon"_s, u"table"_s},
                                     {u"path"_s, u"sample.tables"_s},
                                     {u"viewState"_s,
                                      QVariantMap{{u"state"_s, tablesState},
                                                  {u"key"_s, u"nowhere/main"_s}}}}});
        ui->setValue(u"workspace.currentTab"_s, 0);
        {
            QQmlApplicationEngine engine;
            owl::theme::IconProvider::install(engine);
            QStringList warnings;
            connect(&engine, &QQmlEngine::warnings, this,
                    [&warnings](const QList<QQmlError> &errors) {
                        for (const QQmlError &e : errors)
                            warnings << e.toString();
                    });
            engine.loadFromModule("OwlSql.Ui", "Main");
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
            QVERIFY(window);
            QVERIFY(QTest::qWaitForWindowExposed(window));
            QCOMPARE(window->property("tabCount").toInt(), 2);
            QTRY_VERIFY(findItem(window->contentItem(), u"pluginTabMissing"_s));
            QQuickItem *missing = findItem(window->contentItem(), u"pluginTabMissing"_s);
            QVERIFY(missing->isVisible());
            QTest::qWait(100);
            saveShot(window, u"plugin-missing"_s);

            window->setProperty("currentTab", 1);
            QTRY_VERIFY(findItem(window->contentItem(), u"sampleTablesLoad"_s));
            QQuickItem *load = findItem(window->contentItem(), u"sampleTablesLoad"_s);
            QTRY_VERIFY(load->isVisible());
            QCOMPARE(load->property("text").toString(), u"Read Tables"_s);
            QVERIFY(
                findItem(window->contentItem(), u"sampleTablesList"_s)->property("count").toInt()
                == 0); // a restored tab doesn't connect by itself

            QVERIFY(QMetaObject::invokeMethod(window, "saveWorkspace"));
            const QVariantList saved = ui->value(u"workspace.tabs"_s).toList();
            QCOMPARE(saved.size(), 2);
            QCOMPARE(saved.at(0).toMap().value(u"path"_s), u"gone.activity"_s);
            QCOMPARE(saved.at(0).toMap().value(u"viewState"_s).toMap().value(u"state"_s),
                     u"keep"_s);
            QCOMPARE(saved.at(1).toMap().value(u"viewState"_s).toMap().value(u"state"_s),
                     tablesState);
            QCOMPARE(saved.at(1).toMap().value(u"viewState"_s).toMap().value(u"key"_s),
                     u"nowhere/main"_s); // its key too: still one tab per key
            QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
        }
        ui->setValue(u"workspace.tabs"_s,
                     tabsBefore.isValid() ? tabsBefore : QVariant(QVariantList{u"welcome"_s}));
        ui->setValue(u"workspace.currentTab"_s, currentBefore);
    }

    void settingsDialog_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // Settings (decision 223): every page renders, a switch saves at once, and a shortcut is
    // recorded from real key presses without triggering the window's shortcuts.
    void settingsDialog()
    {
        QFETCH(ThemeManager::Mode, mode);
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        owl::app::Settings *settings = m_context->settings();
        owl::app::Keybindings *keybindings = m_context->keybindings();
        auto *commands = owl::app::CommandRegistry::instance();

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *dialog = window->findChild<QObject *>(u"settingsDialog"_s);
        QVERIFY(dialog);
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QQuickItem *content = window->contentItem(); // the root item: the overlay too
        // Each row has a control per type; only its own is visible.
        const std::function<QQuickItem *(QQuickItem *, const QString &)> visibleChild
            = [&visibleChild](QQuickItem *parent, const QString &name) -> QQuickItem * {
            if (!parent)
                return nullptr;
            for (QQuickItem *child : parent->childItems()) {
                if (child->objectName() == name && child->isVisible())
                    return child;
                if (QQuickItem *found = visibleChild(child, name))
                    return found;
            }
            return nullptr;
        };
        const auto click = [&](QQuickItem *item) {
            QVERIFY(item);
            QTest::mouseClick(
                window, Qt::LeftButton, {},
                item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
        };

        for (const QString &page :
             {u"appearance"_s, u"editor"_s, u"grid"_s, u"history"_s, u"plugins"_s}) {
            dialog->setProperty("page", page);
            QTest::qWait(100);
            saveShot(window, u"settings-"_s + page + u"-"_s + theme);
        }
        // The sample plugin's setting, on the Plugins page (specs/plugins.md §3.1).
        QVERIFY(findItem(content, u"settingsPage_plugins"_s));
        QVERIFY(findItem(content, u"setting_sample.greeting"_s));

        // A switch writes settings.json at once; the reset button restores the default.
        dialog->setProperty("page", u"appearance"_s);
        QTest::qWait(50);
        QQuickItem *motion = findItem(content, u"setting_ui.reduceMotion"_s);
        QVERIFY(motion);
        QVERIFY(settings->isDefault(u"ui.reduceMotion"_s));
        click(visibleChild(motion, u"control"_s));
        QTRY_VERIFY(settings->value(u"ui.reduceMotion"_s).toBool());
        click(visibleChild(motion, u"reset"_s));
        QTRY_VERIFY(settings->isDefault(u"ui.reduceMotion"_s));

        // Search finds settings on every page.
        dialog->setProperty("query", u"history"_s);
        QTest::qWait(50);
        QVERIFY(findItem(content, u"setting_history.skipProd"_s));
        QVERIFY(!findItem(content, u"setting_ui.zoom"_s));
        saveShot(window, u"settings-search-"_s + theme);
        dialog->setProperty("query", QString());

        // Shortcuts: click the keys, press new ones.
        click(findItem(content, u"settingsPage_shortcuts"_s));
        QTRY_COMPARE(dialog->property("page").toString(), u"shortcuts"_s);
        QTest::qWait(100);
        saveShot(window, u"settings-shortcuts-"_s + theme);
        QQuickItem *panel = findItem(content, u"shortcut_view.toggleBottomPanel"_s);
        QVERIFY(panel);
        click(visibleChild(panel, u"keys"_s));
        QTest::keyClick(window, Qt::Key_L, Qt::ControlModifier | Qt::AltModifier);
        QTRY_COMPARE(commands->shortcut(u"view.toggleBottomPanel"_s), u"Ctrl+Alt+L"_s);

        // Ctrl+B while recording is the new key, not Toggle Sidebar; the clash is shown.
        const bool sidebar = window->property("sidebarVisible").toBool();
        click(visibleChild(findItem(content, u"shortcut_view.toggleBottomPanel"_s), u"keys"_s));
        QTest::keyClick(window, Qt::Key_B, Qt::ControlModifier);
        QTRY_COMPARE(commands->shortcut(u"view.toggleBottomPanel"_s), u"Ctrl+B"_s);
        QCOMPARE(window->property("sidebarVisible").toBool(), sidebar);
        QCOMPARE(keybindings->commandUsing(u"Ctrl+B"_s, u"view.toggleBottomPanel"_s),
                 u"view.toggleSidebar"_s);
        QTest::qWait(100);
        saveShot(window, u"settings-shortcut-clash-"_s + theme);

        click(visibleChild(findItem(content, u"shortcut_view.toggleBottomPanel"_s), u"reset"_s));
        QTRY_COMPARE(commands->shortcut(u"view.toggleBottomPanel"_s), u"Ctrl+J"_s);

        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    void snippets_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // Snippets (decision 224): save the statement under the cursor as one, rename it, insert it
    // with "!" in the palette; the query tab's Snippets menu and the Snippets dialog.
    void snippets()
    {
        QFETCH(ThemeManager::Mode, mode);
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        owl::app::SessionManager *sessions = m_context->sessionManager();
        owl::app::SnippetStore *store = m_context->snippets();
        auto *commands = owl::app::CommandRegistry::instance();
        static QString liteId;
        if (liteId.isEmpty()) {
            QVariantMap d = sessions->newDraft(u"sqlite"_s, QString());
            d.insert(u"name"_s, u"snippet-lite"_s);
            QVariantMap v = d.value(u"values"_s).toMap();
            v.insert(u"database"_s, u":memory:"_s);
            d.insert(u"values"_s, v);
            liteId = sessions->save(d).value(u"id"_s).toString();
            QVERIFY(!liteId.isEmpty());
        }

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QVERIFY(QMetaObject::invokeMethod(window, "newQuery", Q_ARG(QString, liteId)));
        QTRY_VERIFY(findItem(window->contentItem(), u"queryTab"_s));
        QQuickItem *queryTab = findItem(window->contentItem(), u"queryTab"_s);
        QQuickItem *area = findItem(queryTab, u"sqlEditorArea"_s);
        QVERIFY(area);
        area->setProperty("text", u"SELECT 1;\n\nSELECT 42 AS answer;\n"_s);
        area->setProperty("cursorPosition", 14);
        QTest::qWait(300); // the statement index follows edits after 150 ms

        // Save as Snippet: the statement under the cursor, named after its first words.
        auto *dialog = window->findChild<QObject *>(u"snippetsDialog"_s);
        QVERIFY(dialog);
        commands->trigger(u"snippet.save"_s);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_COMPARE(store->snippets().size(), 1);
        QCOMPARE(store->snippets().first().name, u"SELECT 42 AS answer"_s);
        QCOMPARE(store->snippets().first().body.trimmed(), u"SELECT 42 AS answer;"_s);
        QCOMPARE(store->snippets().first().driverId, u"sqlite"_s);
        QVERIFY(QMetaObject::invokeMethod(dialog, "setDraft", Q_ARG(QString, u"name"_s),
                                          Q_ARG(QVariant, u"The answer"_s)));
        QTRY_COMPARE(store->snippets().first().name, u"The answer"_s); // saved as you type
        QTest::qWait(150);
        saveShot(window, u"snippets-dialog-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // "!" in the palette: Enter inserts it at the cursor.
        area->setProperty("text", u"-- here: "_s);
        area->setProperty("cursorPosition", 9);
        commands->trigger(u"snippet.insert"_s);
        QQuickItem *paletteList = findItem(window->contentItem(), u"paletteList"_s);
        QVERIFY(paletteList);
        QTRY_COMPARE(paletteList->property("count").toInt(), 1);
        QTest::qWait(150);
        saveShot(window, u"snippets-palette-"_s + theme);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(area->property("text").toString(), u"-- here: SELECT 42 AS answer;"_s);

        // The toolbar's menu lists it too.
        QQuickItem *button = findItem(queryTab, u"snippetsButton"_s);
        QVERIFY(button);
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint());
        auto *menu = queryTab->findChild<QObject *>(u"snippetMenu"_s);
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("opened").toBool());
        QTest::qWait(150);
        saveShot(window, u"snippets-menu-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(menu, "close"));

        for (const owl::app::SnippetStore::Snippet &s : store->snippets())
            store->remove(s.id);
        QVERIFY(QMetaObject::invokeMethod(window, "closeTab",
                                          Q_ARG(int, window->property("currentTab").toInt()),
                                          Q_ARG(QVariant, true)));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    void completion_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // Completion in a query tab (sql-editor.md §4): typing "o." opens the popup with the alias's
    // columns, typing filters, ↓ ↑ and Enter accept; Ctrl+Space offers keywords; Esc closes it.
    void completion()
    {
        QFETCH(ThemeManager::Mode, mode);
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        owl::app::SessionManager *sessions = m_context->sessionManager();
        static QString liteId;
        if (liteId.isEmpty()) {
            const QString file = m_dataDir.filePath(u"complete.db"_s);
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"complete"_s);
                db.setDatabaseName(file);
                QVERIFY(db.open());
                QSqlQuery q(db);
                QVERIFY(q.exec(u"CREATE TABLE customer (id INTEGER PRIMARY KEY, email TEXT)"_s));
                QVERIFY(q.exec(u"CREATE TABLE orders (id INTEGER PRIMARY KEY, "
                               u"customer_id INTEGER, total NUMERIC, placed DATE)"_s));
            }
            QSqlDatabase::removeDatabase(u"complete"_s);
            QVariantMap d = sessions->newDraft(u"sqlite"_s, QString());
            d.insert(u"name"_s, u"complete-lite"_s);
            QVariantMap v = d.value(u"values"_s).toMap();
            v.insert(u"database"_s, file);
            d.insert(u"values"_s, v);
            liteId = sessions->save(d).value(u"id"_s).toString();
            QVERIFY(!liteId.isEmpty());
        }
        sessions->open(liteId);
        QTRY_COMPARE(sessions->state(liteId), u"connected"_s);

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QVERIFY(QMetaObject::invokeMethod(window, "newQuery", Q_ARG(QString, liteId)));
        QTRY_VERIFY(findItem(window->contentItem(), u"queryTab"_s));
        QQuickItem *queryTab = findItem(window->contentItem(), u"queryTab"_s);
        QQuickItem *editor = findItem(queryTab, u"sqlEditor"_s);
        QQuickItem *area = findItem(queryTab, u"sqlEditorArea"_s);
        QVERIFY(editor && area);
        auto *popup = editor->findChild<QObject *>(u"completionPopup"_s);
        QVERIFY(popup);
        const QString start = u"SELECT *\n  FROM orders o\n WHERE "_s;
        area->setProperty("text", start);
        area->setProperty("cursorPosition", int(start.size()));
        area->forceActiveFocus();
        QTest::qWait(300);
        const auto typeText = [window](const QString &text) {
            for (const QChar c : text)
                QTest::keyClick(window, c.toLatin1());
        };

        typeText(u"o."_s);
        QTRY_VERIFY(popup->property("visible").toBool());
        typeText(u"to"_s);
        auto *controller = editor->property("controller").value<owl::app::EditorController *>();
        QVERIFY(controller);
        owl::app::SqlCompleter *completer = controller->completer();
        QTRY_COMPARE(completer->index(0).data(owl::app::SqlCompleter::LabelRole).toString(),
                     u"total"_s);
        QTest::qWait(150);
        saveShot(window, u"completion-"_s + theme);
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Up);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(area->property("text").toString(), start + u"o.total"_s);
        QVERIFY(!popup->property("visible").toBool());

        // Ctrl+Space after an operand: what can follow it.
        QTest::keyClick(window, Qt::Key_Space);
        QTest::keyClick(window, Qt::Key_Space, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("visible").toBool());
        QStringList keywords;
        for (int r = 0; r < completer->rowCount(); ++r)
            keywords << completer->index(r).data(owl::app::SqlCompleter::LabelRole).toString();
        QVERIFY2(keywords.contains(u"IS NULL"_s), qPrintable(keywords.join(u", ")));
        QTest::qWait(150);
        saveShot(window, u"completion-keywords-"_s + theme);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!popup->property("visible").toBool());
        QCOMPARE(area->property("text").toString(), start + u"o.total "_s);

        // A function: its signature and description under the list; Tab leaves the cursor
        // between its parentheses.
        area->setProperty("text", u"SELECT upp"_s);
        area->setProperty("cursorPosition", 10);
        QTest::keyClick(window, Qt::Key_Space, Qt::ControlModifier);
        QTRY_VERIFY(popup->property("visible").toBool());
        QQuickItem *signature = findItem(window->contentItem(), u"completionSignature"_s);
        QVERIFY(signature);
        QTRY_COMPARE(signature->property("text").toString(), u"upper(X) → text"_s);
        QTest::qWait(150);
        saveShot(window, u"completion-function-"_s + theme);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_COMPARE(area->property("text").toString(), u"SELECT upper()"_s);
        QCOMPARE(area->property("cursorPosition").toInt(), 13);

        QVERIFY(QMetaObject::invokeMethod(window, "closeTab",
                                          Q_ARG(int, window->property("currentTab").toInt()),
                                          Q_ARG(QVariant, true)));
        sessions->close(liteId);
        QTRY_VERIFY(sessions->state(liteId).isEmpty());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    // Layout survives a restart: UiState writes to owlsql.db and the shell restores from it.
    void findInDatabase_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // Find in Database (specs/find-in-database.md §2): the command opens a Find tab on the current
    // tab's session; a search lists the tables with matches and a failing view's error; opening a
    // result shows its object tab with the WHERE filled in; a prod session asks first; closing the
    // tab closes its connection.
    void findInDatabase()
    {
        QFETCH(ThemeManager::Mode, mode);
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        owl::app::SessionManager *sessions = m_context->sessionManager();
        auto *commands = owl::app::CommandRegistry::instance();
        static QString liteId;
        static QString prodId;
        static QString attachedId;
        if (liteId.isEmpty()) {
            const QString file = m_dataDir.filePath(u"find.db"_s);
            const QString archive = m_dataDir.filePath(u"find-archive.db"_s);
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"findArchive"_s);
                db.setDatabaseName(archive);
                QVERIFY(db.open());
                QSqlQuery q(db);
                QVERIFY(q.exec(u"CREATE TABLE old_customers (email TEXT)"_s));
                QVERIFY(q.exec(u"INSERT INTO old_customers VALUES ('alice@old.example.com')"_s));
            }
            QSqlDatabase::removeDatabase(u"findArchive"_s);
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"find"_s);
                db.setDatabaseName(file);
                QVERIFY(db.open());
                QSqlQuery q(db);
                for (
                    const QString &sql : {
                        u"CREATE TABLE customers (id INTEGER PRIMARY KEY, email TEXT, notes TEXT)"_s,
                        u"INSERT INTO customers VALUES (1, 'alice@example.com', NULL), "
                        u"(2, 'bob@example.com', 'friend of Alice'), (3, 'carol@example.com', '')"_s,
                        u"CREATE TABLE orders (id INTEGER PRIMARY KEY, customer_email TEXT)"_s,
                        u"INSERT INTO orders VALUES (1, 'alice@example.com'), (2, 'x')"_s,
                        u"CREATE TABLE event_log (id INTEGER PRIMARY KEY, message TEXT)"_s,
                        u"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n "
                        u"WHERE i < 150) INSERT INTO event_log SELECT i, 'alice login ' || i "
                        u"FROM n"_s,
                        u"CREATE TABLE images (id INTEGER PRIMARY KEY, data BLOB)"_s,
                        // Fails when read: abs() of the smallest integer overflows.
                        u"CREATE VIEW broken AS SELECT notes FROM customers "
                        u"WHERE abs(-9223372036854775807 - 1) > 0"_s,
                    })
                    QVERIFY2(q.exec(sql), qPrintable(sql));
            }
            QSqlDatabase::removeDatabase(u"find"_s);
            const auto add
                = [&](const QString &name, const QString &level, const QString &startup = {}) {
                      QVariantMap d = sessions->newDraft(u"sqlite"_s);
                      d.insert(u"name"_s, name);
                      d.insert(u"level"_s, level);
                      d.insert(u"startupScript"_s, startup);
                      QVariantMap v = d.value(u"values"_s).toMap();
                      v.insert(u"database"_s, file);
                      d.insert(u"values"_s, v);
                      return sessions->save(d).value(u"id"_s).toString();
                  };
            liteId = add(u"find-lite"_s, u"dev"_s);
            prodId = add(u"find-prod"_s, u"prod"_s);
            attachedId = add(u"find-attached"_s, u"dev"_s,
                             u"ATTACH DATABASE '%1' AS archive"_s.arg(archive));
            QVERIFY(!liteId.isEmpty() && !prodId.isEmpty() && !attachedId.isEmpty());
        }

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        const int tabsBefore = window->property("tabCount").toInt();

        // From a query tab on the session: a Find tab on the same session.
        QVERIFY(QMetaObject::invokeMethod(window, "newQuery", Q_ARG(QString, liteId)));
        QTRY_VERIFY(findItem(window->contentItem(), u"queryTab"_s));
        QVERIFY(commands->isEnabled(u"database.findText"_s));
        commands->trigger(u"database.findText"_s);
        QTRY_VERIFY(findItem(window->contentItem(), u"findTab"_s));
        QQuickItem *findTab = findItem(window->contentItem(), u"findTab"_s);
        QCOMPARE(findTab->property("sessionId").toString(), liteId);
        auto *search = findTab->property("searchModel").value<QAbstractItemModel *>();
        QVERIFY(search);
        QTest::qWait(150);
        saveShot(window, u"find-empty-"_s + theme);

        // Typed text, views included: three tables with matches and the failing view.
        QQuickItem *field = findItem(findTab, u"findText"_s);
        QVERIFY(field);
        field->setProperty("text", u"alice"_s);
        QCOMPARE(search->property("text").toString(), u"alice"_s);
        search->setProperty("includeViews", true);
        QVERIFY(QMetaObject::invokeMethod(findTab, "find"));
        QTRY_COMPARE(search->property("state").toInt(),
                     static_cast<int>(owl::app::DatabaseSearch::State::Finished));
        QCOMPARE(search->property("tablesMatched").toInt(), 3);
        QCOMPARE(search->rowCount(), 4);
        QCOMPARE(window->property("title").toString(), u"Find: alice — OwlSql"_s);
        const QHash<int, QByteArray> roles = search->roleNames();
        const auto role = [&](const QByteArray &name) {
            return roles.key(name);
        };
        int customers = -1;
        for (int row = 0; row < search->rowCount(); ++row) {
            const QModelIndex index = search->index(row, 0);
            const QString table = index.data(role("table")).toString();
            if (table == u"customers"_s)
                customers = row;
            if (table == u"broken"_s)
                QVERIFY(!index.data(role("error")).toString().isEmpty());
            if (table == u"event_log"_s) {
                QCOMPARE(index.data(role("rows")).toInt(), 100);
                QVERIFY(index.data(role("more")).toBool());
            }
        }
        QVERIFY(customers >= 0);
        QCOMPARE(search->index(customers, 0).data(role("columns")).toStringList(),
                 (QStringList{u"email"_s, u"notes"_s}));
        QTest::qWait(150);
        saveShot(window, u"find-results-"_s + theme);

        // Opening a result: the object tab, its WHERE set to the matching columns' conditions.
        const int findIndex = window->property("currentTab").toInt();
        QVERIFY(QMetaObject::invokeMethod(findTab, "open", Q_ARG(int, customers)));
        QTRY_VERIFY(findItem(window->contentItem(), u"objectTab"_s));
        QQuickItem *where = findItem(window->contentItem(), u"whereField"_s);
        QVERIFY(where);
        QTRY_VERIFY(where->property("text").toString().contains(u"\"email\""_s));
        QVERIFY(where->property("text").toString().contains(u" OR "_s));
        QQuickItem *grid = findItem(window->contentItem(), u"dataGridTable"_s);
        QVERIFY(grid);
        QTRY_COMPARE(grid->property("rows").toInt(), 2);
        QTest::qWait(250);
        saveShot(window, u"find-opened-"_s + theme);

        // Closing the Find tab closes its connection.
        auto *session = sessions->session(liteId);
        QVERIFY(session);
        const QString tabId = findTab->property("tabId").toString();
        QVERIFY(session->tabWorker(tabId));
        QVERIFY(QMetaObject::invokeMethod(window, "closeTab", Q_ARG(int, findIndex),
                                          Q_ARG(QVariant, true)));
        QVERIFY(!session->tabWorker(tabId));

        // A prod session: the search waits for confirmation after listing the tables.
        QVERIFY(QMetaObject::invokeMethod(window, "openFind", Q_ARG(QString, prodId),
                                          Q_ARG(QString, QString()), Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(findItem(window->contentItem(), u"findTab"_s)
                    && findItem(window->contentItem(), u"findTab"_s)->isVisible());
        QQuickItem *prodTab = nullptr;
        {
            QList<QQuickItem *> tabs;
            findItems(window->contentItem(), u"findTab"_s, tabs);
            for (QQuickItem *t : tabs) {
                if (t->property("sessionId").toString() == prodId)
                    prodTab = t;
            }
        }
        QVERIFY(prodTab);
        auto *prodSearch = prodTab->property("searchModel").value<QAbstractItemModel *>();
        QVERIFY(prodSearch);
        prodSearch->setProperty("text", u"alice"_s);
        QVERIFY(QMetaObject::invokeMethod(prodTab, "find")); // connects first
        auto *confirm = prodTab->findChild<QObject *>(u"findConfirmDialog"_s);
        QVERIFY(confirm);
        QTRY_VERIFY(confirm->property("opened").toBool());
        QVERIFY(confirm->property("text").toString().contains(u"find-prod"_s));
        QCOMPARE(prodSearch->rowCount(), 0);
        QTest::qWait(150);
        saveShot(window, u"find-prod-confirm-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(confirm, "accept"));
        QTRY_COMPARE(prodSearch->property("state").toInt(),
                     static_cast<int>(owl::app::DatabaseSearch::State::Finished));
        QCOMPARE(prodSearch->property("tablesMatched").toInt(), 3);

        // Attached databases: the picker lists them; one picked, only it is searched.
        sessions->open(attachedId);
        QTRY_COMPARE(sessions->state(attachedId), u"connected"_s);
        QVERIFY(QMetaObject::invokeMethod(window, "openFind", Q_ARG(QString, attachedId),
                                          Q_ARG(QString, QString()), Q_ARG(QVariant, QVariant())));
        QQuickItem *scopedTab = nullptr;
        QTRY_VERIFY([&] {
            QList<QQuickItem *> tabs;
            findItems(window->contentItem(), u"findTab"_s, tabs);
            for (QQuickItem *t : tabs) {
                if (t->property("sessionId").toString() == attachedId)
                    scopedTab = t;
            }
            return scopedTab != nullptr;
        }());
        auto *scoped = scopedTab->property("searchModel").value<QAbstractItemModel *>();
        QTRY_COMPARE(scoped->property("scopes").toStringList(),
                     (QStringList{u"main"_s, u"archive"_s}));
        QQuickItem *scopes = findItem(scopedTab, u"findScopes"_s);
        QVERIFY(scopes);
        QTRY_VERIFY(scopes->isVisible());
        QVERIFY(scopes->property("text").toString().startsWith(u"All databases"_s));
        QVERIFY(QMetaObject::invokeMethod(scopedTab, "setScope", Q_ARG(QString, u"main"_s),
                                          Q_ARG(bool, false)));
        QCOMPARE(scoped->property("selectedScopes").toStringList(), QStringList{u"archive"_s});
        QVERIFY(QMetaObject::invokeMethod(scopedTab, "setScope", Q_ARG(QString, u"archive"_s),
                                          Q_ARG(bool, false))); // the last one stays
        QCOMPARE(scoped->property("selectedScopes").toStringList(), QStringList{u"archive"_s});
        scoped->setProperty("text", u"alice"_s);
        QVERIFY(QMetaObject::invokeMethod(scopedTab, "find"));
        QTRY_COMPARE(scoped->property("state").toInt(),
                     static_cast<int>(owl::app::DatabaseSearch::State::Finished));
        QCOMPARE(scoped->rowCount(), 1);
        QVERIFY(QMetaObject::invokeMethod(scopes, "clicked"));
        auto *scopePopup = scopedTab->findChild<QObject *>(u"findScopePopup"_s);
        QVERIFY(scopePopup);
        QTRY_VERIFY(scopePopup->property("opened").toBool());
        QTest::qWait(150);
        saveShot(window, u"find-scopes-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(scopePopup, "close"));
        QTRY_VERIFY(!scopePopup->property("visible").toBool());

        // From the tree's menu: Find in Database… on the attached database picks it; Find in
        // Table… searches the one table, until widened.
        auto *sidebar = window->findChild<QObject *>(u"sidebar"_s);
        QVERIFY(sidebar);
        QAbstractItemModel *treeModel = m_context->objectTree()->model();
        const auto child = [treeModel](const QModelIndex &parent, const QString &name) {
            for (int r = 0; r < treeModel->rowCount(parent); ++r) {
                const QModelIndex i = treeModel->index(r, 0, parent);
                if (i.data(owl::app::ObjectTreeModel::NameRole).toString() == name)
                    return i;
            }
            return QModelIndex();
        };
        auto *treeView = window->findChild<QQuickItem *>(u"objectTree"_s);
        QVERIFY(treeView);
        // Expands a row in the view, as a click would, and waits for its children.
        const auto expand = [&](const QModelIndex &index) {
            int row = -1;
            QVERIFY(QMetaObject::invokeMethod(treeView, "rowAtIndex", Q_RETURN_ARG(int, row),
                                              Q_ARG(QModelIndex, index)));
            QVERIFY(row >= 0);
            QVERIFY(QMetaObject::invokeMethod(treeView, "expand", Q_ARG(int, row)));
            QTRY_VERIFY(
                treeModel->rowCount(index) > 0
                && treeModel->index(0, 0, index).data(owl::app::ObjectTreeModel::NodeTypeRole)
                    != u"message"_s);
        };
        const QModelIndex attachedNode = child({}, u"find-attached"_s);
        QVERIFY(attachedNode.isValid());
        expand(attachedNode);
        const QModelIndex archiveNode = child(attachedNode, u"archive"_s);
        QVERIFY(archiveNode.isValid());
        QVariant target;
        QVERIFY(QMetaObject::invokeMethod(sidebar, "findTargetOf", Q_RETURN_ARG(QVariant, target),
                                          Q_ARG(QVariant, QVariant::fromValue(archiveNode))));
        QCOMPARE(target.toMap().value(u"options"_s).toMap().value(u"scope"_s).toString(),
                 u"archive"_s);
        const auto lastFindTab = [&] {
            QList<QQuickItem *> tabs;
            findItems(window->contentItem(), u"findTab"_s, tabs);
            for (QQuickItem *t : tabs) {
                if (t->isVisible())
                    return t;
            }
            return static_cast<QQuickItem *>(nullptr);
        };
        int tabs = window->property("tabCount").toInt();
        QVERIFY(QMetaObject::invokeMethod(sidebar, "findAt",
                                          Q_ARG(QVariant, QVariant::fromValue(archiveNode))));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        QTRY_VERIFY(lastFindTab() && lastFindTab() != scopedTab);
        QQuickItem *archiveTab = lastFindTab();
        auto *archiveSearch = archiveTab->property("searchModel").value<QAbstractItemModel *>();
        QTRY_COMPARE(archiveSearch->property("selectedScopes").toStringList(),
                     QStringList{u"archive"_s});

        const QModelIndex mainNode = child(attachedNode, u"main"_s);
        expand(mainNode);
        const auto optionsOf = [&](const QModelIndex &index) {
            QVariant t;
            [&] {
                QVERIFY(QMetaObject::invokeMethod(sidebar, "findTargetOf",
                                                  Q_RETURN_ARG(QVariant, t),
                                                  Q_ARG(QVariant, QVariant::fromValue(index))));
            }();
            return t.toMap().value(u"options"_s).toMap();
        };
        const QVariantMap views = optionsOf(child(mainNode, u"Views"_s));
        QCOMPARE(views.value(u"scope"_s).toString(), u"main"_s);
        QVERIFY(views.value(u"includeViews"_s).toBool());
        QCOMPARE(optionsOf(attachedNode).value(u"scope"_s).toString(), QString());
        QVERIFY(optionsOf(child(mainNode, u"Indexes"_s)).isEmpty()); // not offered
        const QModelIndex tablesNode = child(mainNode, u"Tables"_s);
        expand(tablesNode);
        const QModelIndex customersNode = child(tablesNode, u"customers"_s);
        QVERIFY(customersNode.isValid());
        tabs = window->property("tabCount").toInt();
        QVERIFY(QMetaObject::invokeMethod(sidebar, "findAt",
                                          Q_ARG(QVariant, QVariant::fromValue(customersNode))));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        QTRY_VERIFY(lastFindTab() && lastFindTab() != archiveTab);
        QQuickItem *tableTab = lastFindTab();
        auto *tableSearch = tableTab->property("searchModel").value<QAbstractItemModel *>();
        QTRY_COMPARE(tableSearch->property("tables").toList().size(), 1);
        QQuickItem *tableLabel = findItem(tableTab, u"findTable"_s);
        QVERIFY(tableLabel);
        QTRY_VERIFY(tableLabel->isVisible());
        QCOMPARE(tableLabel->property("text").toString(), u"customers"_s);
        QVERIFY(!findItem(tableTab, u"findScopes"_s)->isVisible());
        tableSearch->setProperty("text", u"alice"_s);
        QVERIFY(QMetaObject::invokeMethod(tableTab, "find"));
        QTRY_COMPARE(tableSearch->property("state").toInt(),
                     static_cast<int>(owl::app::DatabaseSearch::State::Finished));
        QCOMPARE(tableSearch->rowCount(), 1);
        QTest::qWait(150);
        saveShot(window, u"find-table-"_s + theme);
        QQuickItem *widen = findItem(tableTab, u"findWholeDatabase"_s);
        QVERIFY(widen);
        QVERIFY(QMetaObject::invokeMethod(widen, "clicked"));
        QCOMPARE(tableSearch->property("tables").toList().size(), 0);
        QTRY_VERIFY(!tableLabel->isVisible());

        while (window->property("tabCount").toInt() > tabsBefore)
            QVERIFY(QMetaObject::invokeMethod(window, "closeTab",
                                              Q_ARG(int, window->property("tabCount").toInt() - 1),
                                              Q_ARG(QVariant, true)));
        sessions->close(liteId);
        sessions->close(prodId);
        sessions->close(attachedId);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    void exportDialog_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // Export (specs/export-import.md §2): Export… on an object tab opens the dialog with the
    // table's filter, a preview of the format, the grid's hidden columns left out; Export writes
    // every row, not the page; an existing file asks first. A query result that only reads is run
    // again; one that writes is exported from the grid's rows.
    void exportDialog()
    {
        QFETCH(ThemeManager::Mode, mode);
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        owl::app::SessionManager *sessions = m_context->sessionManager();
        auto *commands = owl::app::CommandRegistry::instance();
        static QString liteId;
        const QString file = m_dataDir.filePath(u"export.db"_s);
        if (liteId.isEmpty()) {
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"export"_s);
                db.setDatabaseName(file);
                QVERIFY(db.open());
                QSqlQuery q(db);
                for (const QString &sql : {
                         u"CREATE TABLE customers (id INTEGER PRIMARY KEY, name TEXT, "
                         u"country TEXT, notes TEXT)"_s,
                         u"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n "
                         u"WHERE i < 1500) INSERT INTO customers SELECT i, 'Customer ' || i, "
                         u"CASE WHEN i % 3 = 0 THEN 'DE' ELSE 'FR' END, NULL FROM n"_s,
                         u"UPDATE customers SET notes = 'says \"hi\", often' WHERE id = 3"_s,
                         u"CREATE TABLE log (id INTEGER PRIMARY KEY, text TEXT)"_s,
                     })
                    QVERIFY2(q.exec(sql), qPrintable(sql));
            }
            QSqlDatabase::removeDatabase(u"export"_s);
            QVariantMap d = sessions->newDraft(u"sqlite"_s);
            d.insert(u"name"_s, u"export-lite"_s);
            QVariantMap v = d.value(u"values"_s).toMap();
            v.insert(u"database"_s, file);
            d.insert(u"values"_s, v);
            liteId = sessions->save(d).value(u"id"_s).toString();
            QVERIFY(!liteId.isEmpty());
        }
        // The options last used are remembered: start from the defaults.
        for (const QString &key : {u"export.format"_s, u"export.csv"_s, u"export.sql"_s,
                                   u"export.jsonl"_s, u"export.folder"_s})
            m_context->uiState()->setValue(key, QVariant());
        const QString out = m_dataDir.filePath(u"customers-%1.csv"_s.arg(theme));
        QFile::remove(out);

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        sessions->open(liteId);
        QTRY_COMPARE(sessions->state(liteId), u"connected"_s);

        const int tabsBefore = window->property("tabCount").toInt();
        // An object tab with a filter and a hidden column.
        const QVariantList path{QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, u"main"_s}},
                                QVariantMap{{u"kind"_s, u"table"_s}, {u"name"_s, u"customers"_s}}};
        QVERIFY(QMetaObject::invokeMethod(
            window, "openObject", Q_ARG(QString, liteId), Q_ARG(QVariant, QVariant(path)),
            Q_ARG(QString, u"customers"_s), Q_ARG(QString, u"table"_s),
            Q_ARG(QString, u"country = 'DE'"_s)));
        // The current tab: tabs of the last row come back on start.
        const auto currentTab = [window] {
            return window->property("currentTabItem").value<QQuickItem *>();
        };
        QTRY_VERIFY(currentTab() && currentTab()->objectName() == u"objectTab"_s);
        QQuickItem *objectTab = currentTab();
        QQuickItem *grid = findItem(objectTab, u"dataGridTable"_s);
        QVERIFY(grid);
        QTRY_VERIFY(grid->property("rows").toInt() > 0);
        auto *browser = objectTab->findChild<owl::app::TableBrowser *>();
        QVERIFY(browser);
        browser->model()->setColumnVisible(u"notes"_s, false);
        QTRY_VERIFY(commands->isEnabled(u"grid.export"_s));
        commands->trigger(u"grid.export"_s);

        auto *host = window->findChild<QQuickItem *>(u"exportDialogHost"_s);
        QVERIFY(host);
        auto *dialog = host->findChild<QObject *>(u"exportDialog"_s);
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(host->property("format").toString(), u"csv"_s);
        QQuickItem *rows = findItem(window->contentItem(), u"exportRows"_s);
        QVERIFY(rows);
        QVERIFY2(rows->property("text").toString().contains(u"WHERE country = 'DE'"_s),
                 qPrintable(rows->property("text").toString()));
        QCOMPARE(findItem(window->contentItem(), u"exportColumns"_s)->property("text").toString(),
                 u"3 of 4"_s);
        QQuickItem *preview = findItem(window->contentItem(), u"exportPreview"_s);
        QVERIFY(preview);
        QVERIFY(preview->property("text").toString().startsWith(u"id,name,country\n"_s));
        QVERIFY2(host->property("previewText")
                     .toString()
                     .startsWith(u"id,name,country\r\n3,Customer 3,DE\r\n"_s),
                 qPrintable(host->property("previewText").toString()));
        QVERIFY(host->property("filePath").toString().endsWith(u"/customers.csv"_s));
        QTest::qWait(200);
        saveShot(window, u"export-csv-"_s + theme);

        // Another format: its options and preview.
        QVERIFY(QMetaObject::invokeMethod(host, "setFormat", Q_ARG(QString, u"sql"_s)));
        QVERIFY(host->property("filePath").toString().endsWith(u"/customers.sql"_s));
        QVERIFY2(
            preview->property("text").toString().startsWith(
                u"INSERT INTO \"main\".\"customers\" (\"id\", \"name\", \"country\") VALUES\n"_s),
            qPrintable(preview->property("text").toString()));
        QTRY_VERIFY(findItem(window->contentItem(), u"exportCreateTable"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"export-sql-"_s + theme);

        // CSV with a semicolon, to a file: every row of the filter, not the page.
        QVERIFY(QMetaObject::invokeMethod(host, "setFormat", Q_ARG(QString, u"csv"_s)));
        QVERIFY(QMetaObject::invokeMethod(host, "setOption", Q_ARG(QString, u"delimiter"_s),
                                          Q_ARG(QVariant, u";"_s)));
        host->setProperty("filePath", out);
        QVERIFY(QMetaObject::invokeMethod(host, "startExport", Q_ARG(bool, false)));
        auto *exporter = host->findChild<owl::app::DataExport *>(u"dataExport"_s);
        QVERIFY(exporter);
        QTRY_COMPARE(exporter->state(), owl::app::DataExport::State::Finished);
        QCOMPARE(exporter->rows(), 500);
        QFile written(out);
        QVERIFY(written.open(QIODevice::ReadOnly));
        const QByteArray csv = written.readAll();
        written.close();
        QVERIFY(csv.startsWith("id;name;country\r\n3;Customer 3;DE\r\n6;Customer 6;DE\r\n"));
        QCOMPARE(csv.count("\r\n"), 501);
        QQuickItem *progress = findItem(window->contentItem(), u"exportProgress"_s);
        QTRY_VERIFY(progress->property("text").toString().startsWith(u"Exported 500 row"_s));
        QVERIFY(findItem(window->contentItem(), u"exportShowFolder"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"export-done-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(host->property("statusText").toString(), QString());

        // Again to the same file: asks first; the options are remembered.
        commands->trigger(u"grid.export"_s);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(host->property("format").toString(), u"csv"_s);
        QCOMPARE(host->property("options").toMap().value(u"delimiter"_s).toString(), u";"_s);
        host->setProperty("filePath", out);
        QVERIFY(QMetaObject::invokeMethod(host, "startExport", Q_ARG(bool, false)));
        auto *replace = host->findChild<QObject *>(u"exportReplaceDialog"_s);
        QVERIFY(replace);
        QTRY_VERIFY(replace->property("opened").toBool());
        QCOMPARE(exporter->state(), owl::app::DataExport::State::Finished); // not started
        QVERIFY(QMetaObject::invokeMethod(replace, "reject"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // A query that reads: run again, every row.
        QVERIFY(QMetaObject::invokeMethod(window, "newQuery", Q_ARG(QString, liteId)));
        QTRY_VERIFY(currentTab() && currentTab()->objectName() == u"queryTab"_s);
        QQuickItem *queryTab = currentTab();
        QQuickItem *area = findItem(queryTab, u"sqlEditorArea"_s);
        QVERIFY(area);
        area->setProperty("text", u"SELECT id, name FROM customers ORDER BY id DESC;"_s);
        QVERIFY(QMetaObject::invokeMethod(queryTab, "run", Q_ARG(QString, u"all"_s)));
        QTRY_VERIFY(findItem(queryTab, u"dataGridTable"_s)
                    && findItem(queryTab, u"dataGridTable"_s)->property("rows").toInt() > 0);
        QTRY_VERIFY(commands->isEnabled(u"grid.export"_s));
        commands->trigger(u"grid.export"_s);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(host->property("filePath").toString().endsWith(u"/result.csv"_s));
        QVERIFY(!findItem(window->contentItem(), u"exportRowsNote"_s)->isVisible());
        QVERIFY(QMetaObject::invokeMethod(host, "setFormat", Q_ARG(QString, u"jsonl"_s)));
        const QString jsonl = m_dataDir.filePath(u"result-%1.jsonl"_s.arg(theme));
        QFile::remove(jsonl);
        host->setProperty("filePath", jsonl);
        QVERIFY(QMetaObject::invokeMethod(host, "startExport", Q_ARG(bool, false)));
        QTRY_COMPARE(exporter->state(), owl::app::DataExport::State::Finished);
        QCOMPARE(exporter->rows(), 1500);
        QFile lines(jsonl);
        QVERIFY(lines.open(QIODevice::ReadOnly));
        QVERIFY(lines.readLine().startsWith(R"({"id":1500,"name":"Customer 1500"})"));
        lines.close();
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // A statement that writes isn't run again: the grid's rows.
        area->setProperty("text",
                          u"INSERT INTO log (text) VALUES ('a'), ('b') RETURNING id, text;"_s);
        QVERIFY(QMetaObject::invokeMethod(queryTab, "run", Q_ARG(QString, u"all"_s)));
        const auto resultRows = [queryTab] {
            QQuickItem *table = findItem(queryTab, u"dataGridTable"_s);
            return table ? table->property("rows").toInt() : -1;
        };
        QTRY_COMPARE(resultRows(), 2);
        commands->trigger(u"grid.export"_s);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(host->property("fromGrid").toBool());
        QTRY_VERIFY(findItem(window->contentItem(), u"exportRowsNote"_s)->isVisible());
        QVERIFY(QMetaObject::invokeMethod(host, "setFormat", Q_ARG(QString, u"csv"_s)));
        QTest::qWait(150);
        saveShot(window, u"export-from-grid-"_s + theme);
        const QString fromGrid = m_dataDir.filePath(u"log-%1.csv"_s.arg(theme));
        QFile::remove(fromGrid);
        host->setProperty("filePath", fromGrid);
        QVERIFY(QMetaObject::invokeMethod(host, "startExport", Q_ARG(bool, false)));
        QTRY_COMPARE(exporter->state(), owl::app::DataExport::State::Finished);
        QCOMPARE(exporter->rows(), 2);
        QFile logFile(fromGrid);
        QVERIFY(logFile.open(QIODevice::ReadOnly));
        const QByteArray logCsv = logFile.readAll();
        QVERIFY(logCsv.startsWith("id;text\r\n"));
        QVERIFY(logCsv.contains(";a\r\n") && logCsv.endsWith(";b\r\n"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // Closed while it runs: the status bar's item, back to the dialog; Cancel leaves no file.
        area->setProperty("text",
                          u"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 "
                          u"FROM n) SELECT i FROM n;"_s);
        QVERIFY(QMetaObject::invokeMethod(queryTab, "run", Q_ARG(QString, u"all"_s)));
        QTRY_VERIFY(resultRows() > 0);
        commands->trigger(u"grid.export"_s);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(!host->property("fromGrid").toBool());
        const QString endless = m_dataDir.filePath(u"endless-%1.csv"_s.arg(theme));
        host->setProperty("filePath", endless);
        QVERIFY(QMetaObject::invokeMethod(host, "startExport", Q_ARG(bool, false)));
        QTRY_VERIFY(exporter->rows() > 5000);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QQuickItem *status = findItem(window->contentItem(), u"exportStatus"_s);
        if (!status) // the footer is outside the content item
            status = window->findChild<QQuickItem *>(u"exportStatus"_s);
        QVERIFY(status);
        QTRY_VERIFY(status->isVisible());
        QVERIFY(status->property("text").toString().startsWith(u"Exporting endless-"_s));
        QTest::qWait(100);
        saveShot(window, u"export-status-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(status, "clicked"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(findItem(window->contentItem(), u"exportCancel"_s)->isVisible());
        QVERIFY(QMetaObject::invokeMethod(host, "cancelExport"));
        QTRY_COMPARE(exporter->state(), owl::app::DataExport::State::Cancelled);
        QVERIFY(!QFile::exists(endless));
        QTRY_VERIFY(findItem(window->contentItem(), u"exportProgress"_s)
                        ->property("text")
                        .toString()
                        .startsWith(u"Cancelled"_s));
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));

        while (window->property("tabCount").toInt() > tabsBefore)
            QVERIFY(QMetaObject::invokeMethod(window, "closeTab",
                                              Q_ARG(int, window->property("tabCount").toInt() - 1),
                                              Q_ARG(QVariant, true)));
        sessions->close(liteId);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    void csvImportDialog_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // Import CSV (specs/export-import.md §4): from an object tab, a file's format detected, its
    // columns matched by name, the preview with a value that won't convert marked; a required
    // column left out stops Import; a production session confirms with the statement; the rows
    // go in and the tab reloads.
    void csvImportDialog()
    {
        QFETCH(ThemeManager::Mode, mode);
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        owl::app::SessionManager *sessions = m_context->sessionManager();
        auto *commands = owl::app::CommandRegistry::instance();
        const QString file = m_dataDir.filePath(u"import-%1.db"_s.arg(theme));
        QFile::remove(file);
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"csvimport"_s);
            db.setDatabaseName(file);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec(u"CREATE TABLE person (id INTEGER PRIMARY KEY, full_name TEXT NOT "
                           u"NULL, age INTEGER, note TEXT DEFAULT 'none')"_s));
        }
        QSqlDatabase::removeDatabase(u"csvimport"_s);
        const auto add = [&](const QString &name, const QString &level) {
            QVariantMap d = sessions->newDraft(u"sqlite"_s);
            d.insert(u"name"_s, name);
            d.insert(u"level"_s, level);
            QVariantMap v = d.value(u"values"_s).toMap();
            v.insert(u"database"_s, file);
            d.insert(u"values"_s, v);
            return sessions->save(d).value(u"id"_s).toString();
        };
        const QString liteId = add(u"import-" + theme, u"dev"_s);
        const QString prodId = add(u"import-prod-" + theme, u"prod"_s);
        const QString csv = m_dataDir.filePath(u"people-%1.csv"_s.arg(theme));
        {
            QFile f(csv);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("Full Name;Age;Comment\nAlice;31;first\nBob;abc;\"says \"\"hi\"\"\"\n"
                    "Carol;;third\n");
        }

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        const int tabsBefore = window->property("tabCount").toInt();
        sessions->open(liteId);
        QTRY_COMPARE(sessions->state(liteId), u"connected"_s);
        const QVariantList path{QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, u"main"_s}},
                                QVariantMap{{u"kind"_s, u"table"_s}, {u"name"_s, u"person"_s}}};
        QVERIFY(QMetaObject::invokeMethod(
            window, "openObject", Q_ARG(QString, liteId), Q_ARG(QVariant, QVariant(path)),
            Q_ARG(QString, u"person"_s), Q_ARG(QString, u"table"_s), Q_ARG(QString, QString())));
        const auto currentTab = [window] {
            return window->property("currentTabItem").value<QQuickItem *>();
        };
        QTRY_VERIFY(currentTab() && currentTab()->objectName() == u"objectTab"_s);
        QQuickItem *objectTab = currentTab();
        QTRY_VERIFY(commands->isEnabled(u"table.importCsv"_s));
        commands->trigger(u"table.importCsv"_s);

        auto *host = window->findChild<QQuickItem *>(u"csvImportDialogHost"_s);
        QVERIFY(host);
        auto *dialog = host->findChild<QObject *>(u"csvImportDialog"_s);
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *importer = host->findChild<owl::app::CsvImport *>(u"csvImport"_s);
        QVERIFY(importer);
        QTRY_COMPARE(importer->columns().size(), 4);
        QVERIFY(!findItem(window->contentItem(), u"csvStart"_s)->isEnabled()); // no file yet
        QTest::qWait(150);
        saveShot(window, u"csv-import-empty-"_s + theme);

        // A file: `;` detected, the columns matched by name, Bob's age marked.
        QVERIFY(QMetaObject::invokeMethod(host, "setFile", Q_ARG(QString, csv)));
        QCOMPARE(importer->options().value(u"delimiter"_s).toString(), u";"_s);
        QCOMPARE(importer->mapping().value(u"full_name"_s).toInt(), 0);
        QCOMPARE(importer->mapping().value(u"age"_s).toInt(), 1);
        QCOMPARE(importer->mapping().value(u"note"_s).toInt(), int(owl::app::CsvImport::Default));
        QCOMPARE(host->property("badCount").toInt(), 1);
        QQuickItem *problems = findItem(window->contentItem(), u"csvProblems"_s);
        QVERIFY(problems);
        QVERIFY2(problems->property("text").toString().startsWith(u"1 value"_s),
                 qPrintable(problems->property("text").toString()));
        QCOMPARE(findItem(window->contentItem(), u"csvPreviewTitle"_s)->property("text").toString(),
                 u"Preview (first 3 row(s))"_s);
        QVERIFY(findItem(window->contentItem(), u"csvStart"_s)->isEnabled());
        QTest::qWait(200);
        saveShot(window, u"csv-import-"_s + theme);

        // A required column left out stops Import.
        QVERIFY(QMetaObject::invokeMethod(host, "setSource", Q_ARG(QString, u"full_name"_s),
                                          Q_ARG(int, int(owl::app::CsvImport::Default))));
        QTRY_VERIFY(!findItem(window->contentItem(), u"csvStart"_s)->isEnabled());
        QVERIFY(problems->property("text").toString().startsWith(u"full_name needs a value"_s));
        QVERIFY(QMetaObject::invokeMethod(host, "setSource", Q_ARG(QString, u"full_name"_s),
                                          Q_ARG(int, 0)));
        QVERIFY(
            QMetaObject::invokeMethod(host, "setSource", Q_ARG(QString, u"note"_s), Q_ARG(int, 2)));

        // Import: the rows go in, the tab reloads.
        QVERIFY(QMetaObject::invokeMethod(host, "startImport", Q_ARG(bool, false)));
        QTRY_COMPARE(importer->state(), owl::app::CsvImport::State::Finished);
        QCOMPARE(importer->rows(), 3);
        QQuickItem *progress = findItem(window->contentItem(), u"csvProgress"_s);
        QTRY_VERIFY(progress->property("text").toString().startsWith(
            u"Imported 3 row(s) into person in"_s));
        QQuickItem *grid = findItem(objectTab, u"dataGridTable"_s);
        QVERIFY(grid);
        QTRY_COMPARE(grid->property("rows").toInt(), 3);
        QTest::qWait(150);
        saveShot(window, u"csv-import-done-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());

        // Production: asks first, with the statement.
        sessions->open(prodId);
        QTRY_COMPARE(sessions->state(prodId), u"connected"_s);
        QVERIFY(QMetaObject::invokeMethod(host, "open", Q_ARG(QString, prodId),
                                          Q_ARG(QVariant, QVariant(path))));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_COMPARE(importer->columns().size(), 4);
        QVERIFY(QMetaObject::invokeMethod(host, "setFile", Q_ARG(QString, csv)));
        importer->setDeleteFirst(true);
        QVERIFY(QMetaObject::invokeMethod(host, "startImport", Q_ARG(bool, false)));
        auto *confirm = host->findChild<QObject *>(u"csvProdDialog"_s);
        QVERIFY(confirm);
        QTRY_VERIFY(confirm->property("opened").toBool());
        const QString question = confirm->property("text").toString();
        QVERIFY2(question.contains(u"INSERT INTO \"main\".\"person\" (\"full_name\", \"age\") "
                                   u"VALUES (?, ?)"_s),
                 qPrintable(question));
        QVERIFY(question.contains(u"deleted first"_s));
        QVERIFY(!host->property("started").toBool()); // not until confirmed
        QVERIFY(!importer->isRunning());
        QTest::qWait(150);
        saveShot(window, u"csv-import-prod-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(confirm, "reject"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());

        while (window->property("tabCount").toInt() > tabsBefore)
            QVERIFY(QMetaObject::invokeMethod(window, "closeTab",
                                              Q_ARG(int, window->property("tabCount").toInt() - 1),
                                              Q_ARG(QVariant, true)));
        sessions->close(liteId);
        sessions->close(prodId);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    void csvImportNewTable_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // Import CSV into a new table (specs/export-import.md §4.1): the name from the file, the
    // columns' names and inferred types, a key, the CREATE TABLE shown; a column renamed and
    // retyped; the table created with the rows and opened; on production the question names it.
    void csvImportNewTable()
    {
        QFETCH(ThemeManager::Mode, mode);
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        owl::app::SessionManager *sessions = m_context->sessionManager();
        const QString file = m_dataDir.filePath(u"import-new-%1.db"_s.arg(theme));
        QFile::remove(file);
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"csvimportnew"_s);
            db.setDatabaseName(file);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec(u"CREATE TABLE other (id INTEGER)"_s));
        }
        QSqlDatabase::removeDatabase(u"csvimportnew"_s);
        const auto add = [&](const QString &name, const QString &level) {
            QVariantMap d = sessions->newDraft(u"sqlite"_s);
            d.insert(u"name"_s, name);
            d.insert(u"level"_s, level);
            QVariantMap v = d.value(u"values"_s).toMap();
            v.insert(u"database"_s, file);
            d.insert(u"values"_s, v);
            return sessions->save(d).value(u"id"_s).toString();
        };
        const QString liteId = add(u"import-new-" + theme, u"dev"_s);
        const QString prodId = add(u"import-new-prod-" + theme, u"prod"_s);
        const QString csv = m_dataDir.filePath(u"Orders 2026-%1.csv"_s.arg(theme));
        {
            QFile f(csv);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("Order Id,Customer,Total,Paid,Placed\n"
                    "1,Alice,12.50,yes,2026-01-02\n"
                    "2,Bob,7,no,2026-01-03\n"
                    "3,Carol,abc,yes,2026-01-04\n");
        }

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        const int tabsBefore = window->property("tabCount").toInt();
        sessions->open(liteId);
        QTRY_COMPARE(sessions->state(liteId), u"connected"_s);
        QVERIFY(!sessions->info(liteId).value(u"schemas"_s).toBool());
        const QVariantList tables{QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, u"main"_s}},
                                  QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"tables"_s}}};

        auto *host = window->findChild<QQuickItem *>(u"csvImportDialogHost"_s);
        QVERIFY(host);
        auto *dialog = host->findChild<QObject *>(u"csvImportDialog"_s);
        QVERIFY(dialog);
        auto *importer = host->findChild<owl::app::CsvImport *>(u"csvImport"_s);
        QVERIFY(importer);
        QVERIFY(QMetaObject::invokeMethod(host, "openNew", Q_ARG(QString, liteId),
                                          Q_ARG(QVariant, QVariant(tables))));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("title").toString(), u"Import into a new table"_s);
        QVERIFY(importer->createTable());
        QTRY_VERIFY(importer->typeChoices().contains(u"INTEGER"_s));

        // The file: the name from it, the columns and their types from the rows.
        QVERIFY(QMetaObject::invokeMethod(host, "setFile", Q_ARG(QString, csv)));
        QCOMPARE(host->property("newName").toString(), u"orders_2026_"_s + theme);
        QStringList columns;
        for (const QVariant &v : importer->newColumns())
            columns << v.toMap().value(u"name"_s).toString() + u' '
                    + v.toMap().value(u"type"_s).toString();
        QCOMPARE(columns,
                 (QStringList{u"order_id INTEGER"_s, u"customer TEXT"_s, u"total TEXT"_s,
                              u"paid BOOLEAN"_s, u"placed DATE"_s}));
        QQuickItem *start = findItem(window->contentItem(), u"csvStart"_s);
        QVERIFY(start->isEnabled());
        QVERIFY(!findItem(window->contentItem(), u"csvDeleteFirst"_s)->isVisible());

        // Total retyped (Carol's "abc" marked then), the id as the key, Customer renamed.
        QVERIFY(QMetaObject::invokeMethod(host, "setNewColumn", Q_ARG(int, 2),
                                          Q_ARG(QString, u"type"_s), Q_ARG(QString, u"NUMERIC"_s)));
        QCOMPARE(host->property("badCount").toInt(), 1);
        QQuickItem *key = findItem(window->contentItem(), u"csvKey_0"_s);
        QVERIFY(key);
        key->setProperty("checked", true);
        QVERIFY(QMetaObject::invokeMethod(key, "toggled"));
        QTRY_COMPARE(importer->primaryKey(), u"order_id"_s);
        QVERIFY(QMetaObject::invokeMethod(host, "setNewColumn", Q_ARG(int, 0),
                                          Q_ARG(QString, u"name"_s), Q_ARG(QString, u"id"_s)));
        QCOMPARE(importer->primaryKey(), u"id"_s); // the key follows the rename
        QQuickItem *sql = findItem(window->contentItem(), u"csvCreateSql"_s);
        QVERIFY(sql);
        const QString create = sql->property("text").toString();
        QVERIFY2(create.startsWith(u"CREATE TABLE \"main\".\"orders_2026_"_s), qPrintable(create));
        QVERIFY2(create.contains(u"\"total\" NUMERIC"_s), qPrintable(create));
        QVERIFY2(create.contains(u"\"id\" INTEGER PRIMARY KEY"_s), qPrintable(create));
        QTest::qWait(200);
        saveShot(window, u"csv-import-new-"_s + theme);

        // No name: a problem.
        QVERIFY(QMetaObject::invokeMethod(host, "setName", Q_ARG(QString, QString())));
        QTRY_VERIFY(!start->isEnabled());
        QCOMPARE(findItem(window->contentItem(), u"csvProblems"_s)->property("text").toString(),
                 u"Name the new table.\n1 value(s) in the preview won't convert to their column's "
                 u"type; the server decides."_s);
        QVERIFY(QMetaObject::invokeMethod(host, "setName", Q_ARG(QString, u"orders"_s)));
        QTRY_VERIFY(start->isEnabled());

        // Import: created, the rows in (SQLite keeps "abc" as text), then opened.
        QVERIFY(QMetaObject::invokeMethod(host, "startImport", Q_ARG(bool, false)));
        QTRY_COMPARE(importer->state(), owl::app::CsvImport::State::Finished);
        QCOMPARE(importer->rows(), 3);
        QTRY_VERIFY(findItem(window->contentItem(), u"csvProgress"_s)
                        ->property("text")
                        .toString()
                        .startsWith(u"Created orders and imported 3 row(s) in"_s));
        QQuickItem *open = findItem(window->contentItem(), u"csvOpenTable"_s);
        QVERIFY(open && open->isVisible());
        QTest::qWait(150);
        saveShot(window, u"csv-import-new-done-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(open, "clicked"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        const auto currentTab = [window] {
            return window->property("currentTabItem").value<QQuickItem *>();
        };
        QTRY_VERIFY(currentTab() && currentTab()->objectName() == u"objectTab"_s);
        QQuickItem *grid = findItem(currentTab(), u"dataGridTable"_s);
        QVERIFY(grid);
        QTRY_COMPARE(grid->property("rows").toInt(), 3);

        // Production: the question names the table and shows its CREATE.
        sessions->open(prodId);
        QTRY_COMPARE(sessions->state(prodId), u"connected"_s);
        QVERIFY(QMetaObject::invokeMethod(host, "openNew", Q_ARG(QString, prodId),
                                          Q_ARG(QVariant, QVariant(tables))));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(host, "setFile", Q_ARG(QString, csv)));
        QVERIFY(QMetaObject::invokeMethod(host, "startImport", Q_ARG(bool, false)));
        auto *confirm = host->findChild<QObject *>(u"csvProdDialog"_s);
        QVERIFY(confirm);
        QTRY_VERIFY(confirm->property("opened").toBool());
        const QString question = confirm->property("text").toString();
        QVERIFY2(question.startsWith(u"Create the table orders_2026_"_s), qPrintable(question));
        QVERIFY2(question.contains(u"CREATE TABLE"_s), qPrintable(question));
        QVERIFY2(question.contains(u"INSERT INTO"_s), qPrintable(question));
        QVERIFY(!importer->isRunning());
        QVERIFY(QMetaObject::invokeMethod(confirm, "reject"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());

        while (window->property("tabCount").toInt() > tabsBefore)
            QVERIFY(QMetaObject::invokeMethod(window, "closeTab",
                                              Q_ARG(int, window->property("tabCount").toInt() - 1),
                                              Q_ARG(QVariant, true)));
        sessions->close(liteId);
        sessions->close(prodId);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }

    void layoutIsRestoredAfterRestart()
    {
        {
            QQmlApplicationEngine engine;
            owl::theme::IconProvider::install(engine);
            engine.loadFromModule("OwlSql.Ui", "Main");
            QObject *window = engine.rootObjects().value(0);
            QVERIFY(window);
            window->setProperty("bottomPanelVisible", true);
            window->setProperty("sidebarVisible", false);
            owl::app::CommandRegistry::instance()->trigger(QStringLiteral("workspace.closeTab"));
            QCOMPARE(window->property("tabCount").toInt(), 0);
        }
        m_context->uiState()->flush();

        // A fresh UiState reads back from the database, like a new process would.
        owl::app::UiState reloaded(m_context->database(), nullptr);
        QCOMPARE(reloaded.value(QStringLiteral("layout.bottomPanelVisible")).toBool(), true);
        QCOMPARE(reloaded.value(QStringLiteral("layout.sidebarVisible")).toBool(), false);
        QCOMPARE(reloaded.value(QStringLiteral("workspace.tabs")).toList().size(), 0);

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        engine.loadFromModule("OwlSql.Ui", "Main");
        QObject *window = engine.rootObjects().value(0);
        QVERIFY(window);
        QCOMPARE(window->property("bottomPanelVisible").toBool(), true);
        QCOMPARE(window->property("sidebarVisible").toBool(), false);
        QCOMPARE(window->property("tabCount").toInt(), 0);
    }

    // The workspace survives a restart (decisions 090, 228): query text typed just before
    // quitting, each tab's view (editor scroll, WHERE filter), the bottom panel's tab; a session
    // connected at quit reconnects when its tab is shown, a production one doesn't.
    void workspaceIsRestoredAfterRestart()
    {
        owl::app::SessionManager *sessions = m_context->sessionManager();
        const QString file = m_dataDir.filePath(u"restore.db"_s);
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"restore"_s);
            db.setDatabaseName(file);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec(u"CREATE TABLE item (id INTEGER PRIMARY KEY, name TEXT)"_s));
            for (int i = 1; i <= 200; ++i)
                QVERIFY(q.exec(u"INSERT INTO item VALUES (%1, 'item %1')"_s.arg(i)));
        }
        QSqlDatabase::removeDatabase(u"restore"_s);
        const auto add = [&](const QString &name, const QString &database, const QString &level) {
            QVariantMap d = sessions->newDraft(u"sqlite"_s);
            d.insert(u"name"_s, name);
            d.insert(u"level"_s, level);
            QVariantMap v = d.value(u"values"_s).toMap();
            v.insert(u"database"_s, database);
            d.insert(u"values"_s, v);
            return sessions->save(d).value(u"id"_s).toString();
        };
        const QString liteId = add(u"restore-lite"_s, file, u"dev"_s);
        const QString prodId = add(u"restore-prod"_s, u":memory:"_s, u"prod"_s);
        QVERIFY(!liteId.isEmpty() && !prodId.isEmpty());

        QString typed;
        for (int i = 1; i <= 200; ++i)
            typed += u"SELECT %1;\n"_s.arg(i);
        {
            QQmlApplicationEngine engine;
            owl::theme::IconProvider::install(engine);
            engine.loadFromModule("OwlSql.Ui", "Main");
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
            QVERIFY(window);
            QVERIFY(QTest::qWaitForWindowExposed(window));
            const int before = window->property("tabCount").toInt();
            sessions->open(liteId);
            sessions->open(prodId);
            QTRY_COMPARE(sessions->state(liteId), u"connected"_s);
            QTRY_COMPARE(sessions->state(prodId), u"connected"_s);

            const QVariantList path{QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, u"main"_s}},
                                    QVariantMap{{u"kind"_s, u"table"_s}, {u"name"_s, u"item"_s}}};
            QVERIFY(QMetaObject::invokeMethod(window, "openObject", Q_ARG(QString, liteId),
                                              Q_ARG(QVariant, QVariant(path)),
                                              Q_ARG(QString, u"item"_s), Q_ARG(QString, u"table"_s),
                                              Q_ARG(QString, u"id > 100"_s)));
            // A Find tab on the table, searched: its form comes back, its results don't.
            const QVariantMap findOptions{{u"scope"_s, u"main"_s}, {u"table"_s, path}};
            QVERIFY(QMetaObject::invokeMethod(window, "openFind", Q_ARG(QString, liteId),
                                              Q_ARG(QString, QString()),
                                              Q_ARG(QVariant, findOptions)));
            QTRY_VERIFY(findItem(window->contentItem(), u"findTab"_s));
            QQuickItem *findTab = findItem(window->contentItem(), u"findTab"_s);
            auto *search = findTab->property("searchModel").value<QAbstractItemModel *>();
            QVERIFY(search);
            QTRY_COMPARE(search->property("tables").toList().size(), 1);
            search->setProperty("text", u"Item 15"_s);
            search->setProperty("matchCase", false);
            search->setProperty("rowsPerTable", 5);
            QVERIFY(QMetaObject::invokeMethod(findTab, "find"));
            QTRY_COMPARE(search->property("state").toInt(),
                         static_cast<int>(owl::app::DatabaseSearch::State::Finished));
            QCOMPARE(search->rowCount(), 1);
            QVERIFY(QMetaObject::invokeMethod(window, "newQuery", Q_ARG(QString, prodId)));
            QVERIFY(QMetaObject::invokeMethod(window, "newQuery", Q_ARG(QString, liteId)));
            QTRY_COMPARE(window->property("tabCount").toInt(), before + 4);
            const int liteQuery = window->property("currentTab").toInt();

            QQuickItem *queryTab = nullptr;
            QList<QQuickItem *> queryTabs;
            findItems(window->contentItem(), u"queryTab"_s, queryTabs);
            for (QQuickItem *item : std::as_const(queryTabs)) {
                if (item->property("sessionId").toString() == liteId)
                    queryTab = item;
            }
            QVERIFY(queryTab);
            QQuickItem *editor = findItem(queryTab, u"sqlEditor"_s);
            QVERIFY(editor);
            // Typed and quit at once: inside the autosave's second.
            findItem(queryTab, u"sqlEditorArea"_s)->setProperty("text", typed);
            // The cursor on line 35, in the part scrolled to.
            editor->setProperty("cursorPosition", static_cast<int>(typed.indexOf(u"SELECT 35;"_s)));
            QTest::qWait(100);
            editor->setProperty("contentY", 400);
            QTest::qWait(50);
            QCOMPARE(editor->property("contentY").toInt(), 400);
            auto *bottomPanel = window->findChild<QObject *>(u"bottomPanel"_s);
            QVERIFY(bottomPanel);
            bottomPanel->setProperty("currentIndex", 1);
            QCOMPARE(window->property("currentTab").toInt(), liteQuery);
            window->close();
        }
        m_context->uiState()->flush();
        sessions->close(liteId);
        sessions->close(prodId);
        QTRY_VERIFY(sessions->state(liteId).isEmpty());
        QTRY_VERIFY(sessions->state(prodId).isEmpty());

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        // The current tab's session reconnects.
        QTRY_COMPARE(sessions->state(liteId), u"connected"_s);

        QQuickItem *queryTab = nullptr;
        QQuickItem *prodTab = nullptr;
        QList<QQuickItem *> queryTabs;
        findItems(window->contentItem(), u"queryTab"_s, queryTabs);
        for (QQuickItem *item : std::as_const(queryTabs)) {
            if (item->property("sessionId").toString() == liteId)
                queryTab = item;
            else if (item->property("sessionId").toString() == prodId)
                prodTab = item;
        }
        QVERIFY(queryTab && prodTab);
        QCOMPARE(findItem(queryTab, u"sqlEditorArea"_s)->property("text").toString(), typed);
        QTRY_COMPARE(findItem(queryTab, u"sqlEditor"_s)->property("contentY").toInt(), 400);
        QQuickItem *objectTab = findItem(window->contentItem(), u"objectTab"_s);
        QVERIFY(objectTab);
        QCOMPARE(findItem(objectTab, u"whereField"_s)->property("text").toString(), u"id > 100"_s);
        QCOMPARE(window->findChild<QObject *>(u"bottomPanel"_s)->property("currentIndex").toInt(),
                 1);

        QQuickItem *findTab = findItem(window->contentItem(), u"findTab"_s);
        QVERIFY(findTab);
        auto *search = findTab->property("searchModel").value<QAbstractItemModel *>();
        QCOMPARE(search->property("text").toString(), u"Item 15"_s);
        QCOMPARE(search->property("rowsPerTable").toInt(), 5);
        QCOMPARE(search->property("selectedScopes").toStringList(), QStringList{u"main"_s});
        QCOMPARE(search->property("tables").toList().size(), 1);
        QCOMPARE(search->rowCount(), 0);
        QCOMPARE(findItem(findTab, u"findTable"_s)->property("text").toString(), u"item"_s);
        QQuickItem *empty = findItem(findTab, u"findEmpty"_s);
        QVERIFY(empty);
        QCOMPARE(empty->property("title").toString(), u"Run the search again"_s);
        for (int i = 0; i < window->property("tabCount").toInt(); ++i) {
            window->setProperty("currentTab", i);
            if (findTab->isVisible())
                break;
        }
        QVERIFY(findTab->isVisible());
        QCOMPARE(window->property("title").toString(), u"Find: Item 15 — OwlSql"_s);
        QTest::qWait(200);
        saveShot(window, u"find-restored"_s);
        QVERIFY(QMetaObject::invokeMethod(empty, "actionTriggered")); // Find Again
        QTRY_COMPARE(search->property("state").toInt(),
                     static_cast<int>(owl::app::DatabaseSearch::State::Finished));
        QCOMPARE(search->rowCount(), 1);
        QVERIFY(!empty->isVisible());

        // Copy SQL: the rows found.
        QVERIFY(QMetaObject::invokeMethod(search, "copySql", Q_ARG(int, 0)));
        const QString copied = QGuiApplication::clipboard()->text();
        QVERIFY2(copied.startsWith(u"SELECT * FROM \"main\".\"item\" WHERE "_s),
                 qPrintable(copied));

        // Production: shown, not reconnected.
        const int tabs = window->property("tabCount").toInt();
        for (int i = 0; i < tabs; ++i) {
            window->setProperty("currentTab", i);
            QTest::qWait(50);
        }
        QTest::qWait(300);
        QVERIFY(sessions->state(prodId).isEmpty());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        for (int i = tabs - 1; i >= 0; --i)
            QVERIFY(QMetaObject::invokeMethod(window, "closeTab", Q_ARG(int, i),
                                              Q_ARG(QVariant, true)));
        sessions->close(liteId);
        QTRY_VERIFY(sessions->state(liteId).isEmpty());
        sessions->remove(liteId);
        sessions->remove(prodId);
    }

    // The object tree survives a restart: a session connected at quit whose row was expanded
    // reconnects with no tab of its own once the sidebar is shown, its remembered rows expand
    // again and the current row is selected; a production one stays disconnected and collapsed.
    void objectTreeIsRestoredAfterRestart()
    {
        owl::app::SessionManager *sessions = m_context->sessionManager();
        const QString file = m_dataDir.filePath(u"tree-restore.db"_s);
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"treeRestore"_s);
            db.setDatabaseName(file);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec(u"CREATE TABLE alpha (id INTEGER PRIMARY KEY)"_s));
            QVERIFY(q.exec(u"CREATE TABLE beta (id INTEGER PRIMARY KEY)"_s));
        }
        QSqlDatabase::removeDatabase(u"treeRestore"_s);
        const auto add = [&](const QString &name, const QString &database, const QString &level) {
            QVariantMap d = sessions->newDraft(u"sqlite"_s);
            d.insert(u"name"_s, name);
            d.insert(u"level"_s, level);
            QVariantMap v = d.value(u"values"_s).toMap();
            v.insert(u"database"_s, database);
            d.insert(u"values"_s, v);
            return sessions->save(d).value(u"id"_s).toString();
        };
        const QString liteId = add(u"tree-lite"_s, file, u"dev"_s);
        const QString prodId = add(u"tree-prod"_s, u":memory:"_s, u"prod"_s);
        QVERIFY(!liteId.isEmpty() && !prodId.isEmpty());

        QAbstractItemModel *model = m_context->objectTree()->model();
        const auto find = [model](const QModelIndex &parent, const QString &name) {
            for (int r = 0; r < model->rowCount(parent); ++r) {
                const QModelIndex i = model->index(r, 0, parent);
                if (i.data(owl::app::ObjectTreeModel::NameRole).toString() == name)
                    return i;
            }
            return QModelIndex();
        };
        const auto rowOf = [](QQuickItem *view, const QModelIndex &index) {
            int row = -1;
            QMetaObject::invokeMethod(view, "rowAtIndex", Q_RETURN_ARG(int, row),
                                      Q_ARG(QModelIndex, index));
            return row;
        };
        const auto isExpanded = [&](QQuickItem *view, const QModelIndex &index) {
            bool expanded = false;
            QMetaObject::invokeMethod(view, "isExpanded", Q_RETURN_ARG(bool, expanded),
                                      Q_ARG(int, rowOf(view, index)));
            return expanded;
        };
        const auto loaded = [model](const QModelIndex &index) {
            return model->rowCount(index) > 0
                && model->index(0, 0, index).data(owl::app::ObjectTreeModel::NodeTypeRole)
                != u"message"_s;
        };
        m_context->uiState()->setValue(u"layout.sidebarVisible"_s, true);
        {
            QQmlApplicationEngine engine;
            owl::theme::IconProvider::install(engine);
            engine.loadFromModule("OwlSql.Ui", "Main");
            auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
            QVERIFY(window);
            QVERIFY(QTest::qWaitForWindowExposed(window));
            auto *view = window->findChild<QQuickItem *>(u"objectTree"_s);
            QVERIFY(view);
            const auto expand = [&](const QModelIndex &index) {
                QVERIFY(QMetaObject::invokeMethod(view, "expand", Q_ARG(int, rowOf(view, index))));
                QTRY_VERIFY(loaded(index));
            };
            const QModelIndex lite = find({}, u"tree-lite"_s);
            expand(lite);
            const QModelIndex main = find(lite, u"main"_s);
            expand(main);
            const QModelIndex tables = find(main, u"Tables"_s);
            expand(tables);
            auto *selection = view->property("selectionModel").value<QItemSelectionModel *>();
            QVERIFY(selection);
            selection->setCurrentIndex(find(tables, u"beta"_s),
                                       QItemSelectionModel::ClearAndSelect);
            expand(find({}, u"tree-prod"_s));
            QCOMPARE(sessions->state(prodId), u"connected"_s);
            window->setProperty("sidebarVisible", false); // hidden at quit
            window->close();
        }
        m_context->uiState()->flush();
        sessions->close(liteId);
        sessions->close(prodId);
        QTRY_VERIFY(sessions->state(liteId).isEmpty());
        QTRY_VERIFY(sessions->state(prodId).isEmpty());

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *view = window->findChild<QQuickItem *>(u"objectTree"_s);
        QVERIFY(view);
        QTest::qWait(300);
        QVERIFY(sessions->state(liteId).isEmpty()); // nothing shows it yet
        window->setProperty("sidebarVisible", true);
        QTRY_COMPARE(sessions->state(liteId), u"connected"_s);
        const QModelIndex lite = find({}, u"tree-lite"_s);
        QTRY_VERIFY(loaded(lite));
        const QModelIndex main = find(lite, u"main"_s);
        QTRY_VERIFY(loaded(main));
        const QModelIndex tables = find(main, u"Tables"_s);
        QTRY_VERIFY(loaded(tables));
        QTRY_VERIFY(isExpanded(view, tables));
        QVERIFY(isExpanded(view, lite) && isExpanded(view, main));
        auto *selection = view->property("selectionModel").value<QItemSelectionModel *>();
        QVERIFY(selection);
        QTRY_COMPARE(selection->currentIndex(), QPersistentModelIndex(find(tables, u"beta"_s)));
        QTest::qWait(300);
        QVERIFY(sessions->state(prodId).isEmpty());
        QVERIFY(!isExpanded(view, find({}, u"tree-prod"_s)));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        sessions->close(liteId);
        QTRY_VERIFY(sessions->state(liteId).isEmpty());
        sessions->remove(liteId);
        sessions->remove(prodId);
    }

    void routineEditor_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // A PostgreSQL function in its object editor (database-objects.md §3.2, decision 258): New
    // Function…, the form and the Arguments tab, Apply, the tab titled with the argument types,
    // the DDL, Run… and Drop…. Needs OWL_TEST_PG_URL; skips without it. Fails on any QML warning.
    void routineEditor()
    {
        QFETCH(ThemeManager::Mode, mode);
        const owl::test::TestServer server
            = owl::test::testServer("OWL_TEST_PG_URL", u"postgres"_s);
        if (!server.error.isEmpty())
            QFAIL(qPrintable(server.error));
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;

        // The password stays in memory: asked for on connect, never in the keychain.
        owl::app::SessionManager *sessions = m_context->sessionManager();
        QVariantMap d = sessions->draftFromUrl(
            qEnvironmentVariable(server.urlVariable.toLocal8Bit().constData()));
        d.insert(u"name"_s, u"pg-routines"_s);
        d.insert(u"savePassword"_s, false);
        const QString id = sessions->save(d).value(u"id"_s).toString();
        QVERIFY(!id.isEmpty());
        const QString password = server.params.password;
        connect(sessions, &owl::app::SessionManager::passwordRequested, this,
                [sessions, password](const QString &sessionId) {
                    sessions->providePassword(sessionId, password, false);
                });

        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        sessions->open(id);
        QTRY_COMPARE_WITH_TIMEOUT(sessions->state(id), u"connected"_s, 15000);
        disconnect(sessions, &owl::app::SessionManager::passwordRequested, this, nullptr);
        if (auto *passwordDialog = window->findChild<QObject *>(u"passwordDialog"_s))
            QVERIFY(QMetaObject::invokeMethod(passwordDialog, "close"));
        const int tabs = window->property("tabCount").toInt();

        // New Function…: the name focused, the defaults of PL/pgSQL.
        const QString name
            = u"owl_ui_total_%1_%2"_s.arg(theme).arg(QDateTime::currentMSecsSinceEpoch() % 1000000);
        const QVariantList functions{
            QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, server.params.database}},
            QVariantMap{{u"kind"_s, u"schema"_s}, {u"name"_s, u"public"_s}},
            QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"functions"_s}}};
        QVERIFY(QMetaObject::invokeMethod(window, "newObject", Q_ARG(QString, id),
                                          Q_ARG(QVariant, QVariant(functions)),
                                          Q_ARG(QString, u"function"_s)));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        QList<QQuickItem *> editorTabs;
        QTRY_VERIFY((editorTabs.clear(),
                     findItems(window->contentItem(), u"objectEditorTab"_s, editorTabs),
                     !editorTabs.isEmpty()));
        QQuickItem *editorTab = editorTabs.constLast();
        auto *editor = editorTab->findChild<owl::app::ObjectEditor *>();
        QVERIFY(editor);
        QTRY_VERIFY(editor->isCreating() && editor->isLoaded());
        QTRY_VERIFY(findItem(editorTab, u"routineNameField"_s)->hasActiveFocus());
        QCOMPARE(editor->values().value(u"language"_s).toString(), u"plpgsql"_s);
        QVERIFY(findItem(editorTab, u"routineVolatility"_s)->isVisible());
        QVERIFY(!findItem(editorTab, u"routineDeterministic"_s)->isVisible()); // MySQL's
        QVERIFY(!findItem(editorTab, u"objectEditorRun"_s)->isVisible());

        QVERIFY(editor->set(u"name"_s, name));
        QVERIFY(editor->set(u"returnType"_s, u"numeric"_s));
        QVERIFY(editor->set(u"volatility"_s, u"IMMUTABLE"_s));
        QVERIFY(editor->set(u"comment"_s, u"Price times quantity"_s));
        QVERIFY(editor->set(u"arguments"_s,
                            QVariantList{QVariantMap{{u"mode"_s, u"IN"_s},
                                                     {u"name"_s, u"price"_s},
                                                     {u"type"_s, u"numeric"_s}},
                                         QVariantMap{{u"mode"_s, u"IN"_s},
                                                     {u"name"_s, u"qty"_s},
                                                     {u"type"_s, u"integer"_s},
                                                     {u"defaultValue"_s, u"1"_s}}}));
        QQuickItem *bodyArea
            = findItem(findItem(editorTab, u"routineBodyEditor"_s), u"sqlEditorArea"_s);
        QVERIFY(bodyArea);
        bodyArea->setProperty("text", u"BEGIN\n  RETURN price * qty;\nEND;"_s);
        QTRY_COMPARE(editor->values().value(u"body"_s).toString(),
                     u"BEGIN\n  RETURN price * qty;\nEND;"_s);
        QTRY_VERIFY(findItem(editorTab, u"objectEditorStaged"_s)->isVisible());
        QCOMPARE(editor->previewError(), QString());
        QTest::qWait(150);
        saveShot(window, u"routine-new-"_s + theme);

        // The Arguments tab: a row per argument; the panel edits the selected one.
        QQuickItem *sections = findItem(editorTab, u"objectEditorSections"_s);
        QVERIFY(sections);
        sections->setProperty("currentIndex", 1);
        QQuickItem *arguments = findItem(editorTab, u"routineArguments"_s);
        QVERIFY(arguments);
        QTRY_COMPARE(findItem(arguments, u"structureRows"_s)->property("count").toInt(), 2);
        arguments->setProperty("currentRow", 1);
        QTRY_VERIFY(findItem(editorTab, u"routineArgumentPanel"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"routine-arguments-"_s + theme);
        sections->setProperty("currentIndex", 0);

        // Apply: created; the tab is titled with the argument types (overloads share a name).
        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->isCreating(), 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE(window->property("title").toString(),
                     u"%1(numeric, integer) · Function — OwlSql"_s.arg(name));
        QTRY_VERIFY(editor->isLoaded());
        QCOMPARE(editor->original().value(u"comment"_s).toString(), u"Price times quantity"_s);
        // The body read back as it was typed (not with the line breaks around it).
        QCOMPARE(editor->original().value(u"body"_s).toString(),
                 u"BEGIN\n  RETURN price * qty;\nEND;"_s);
        QVERIFY(findItem(editorTab, u"objectEditorRun"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"routine-function-"_s + theme);

        // The DDL tab: what the function is now.
        sections->setProperty("currentIndex", 6);
        QQuickItem *ddlArea
            = findItem(findItem(editorTab, u"objectEditorDdl"_s), u"sqlEditorArea"_s);
        QVERIFY(ddlArea);
        QTRY_VERIFY(ddlArea->property("text").toString().contains(u"CREATE OR REPLACE FUNCTION"_s));
        QTest::qWait(150);
        saveShot(window, u"routine-ddl-"_s + theme);
        sections->setProperty("currentIndex", 0);

        // Run…: the call in a new query tab, a parameter per argument.
        const QString call = editor->callText();
        QVERIFY(call.contains(u":price"_s));
        QVERIFY(QMetaObject::invokeMethod(findItem(editorTab, u"objectEditorRun"_s), "clicked"));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 2);
        const auto shownQuery = [window] {
            QList<QQuickItem *> found;
            findItems(window->contentItem(), u"queryTab"_s, found);
            for (QQuickItem *tab : found) {
                if (tab->isVisible())
                    return findItem(tab, u"sqlEditorArea"_s)->property("text").toString();
            }
            return QString();
        };
        QTRY_COMPARE(shownQuery(), call);
        QVERIFY(QMetaObject::invokeMethod(window, "closeTab", Q_ARG(int, tabs + 1),
                                          Q_ARG(QVariant, true)));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        window->setProperty("currentTab", tabs);

        // Drop…: the statement names the arguments (overloads share a name); the tab closes.
        QVERIFY(QMetaObject::invokeMethod(editorTab, "dropRequested"));
        auto *dialog = window->findChild<QObject *>(u"objectActionDialog"_s);
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *action = dialog->findChild<owl::app::ObjectAction *>();
        QVERIFY(action);
        QCOMPARE(
            action->statements(),
            QStringList{
                u"DROP FUNCTION \"public\".\"%1\"(IN \"price\" numeric, IN \"qty\" integer)"_s.arg(
                    name)});
        QTest::qWait(150);
        QCOMPARE(dialog->property("title").toString(), u"Drop function “%1”?"_s.arg(name));
        saveShot(window, u"routine-drop-dialog-"_s + theme);
        action->run();
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        sessions->close(id);
        QTRY_VERIFY(sessions->state(id).isEmpty());
        sessions->remove(id);
    }

    void triggerEditor_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // A PostgreSQL trigger in its object editor (database-objects.md §3.3, decision 260): New
    // Trigger… under a table, PostgreSQL's fields (events, level, function and arguments, state),
    // Apply, Edit Function opening the function's editor, Drop…. Needs OWL_TEST_PG_URL; skips
    // without it. Fails on any QML warning.
    void triggerEditor()
    {
        QFETCH(ThemeManager::Mode, mode);
        const owl::test::TestServer server
            = owl::test::testServer("OWL_TEST_PG_URL", u"postgres"_s);
        if (!server.error.isEmpty())
            QFAIL(qPrintable(server.error));
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        const QString suffix
            = u"%1_%2"_s.arg(theme).arg(QDateTime::currentMSecsSinceEpoch() % 1000000);
        const QString table = u"owl_ui_item_"_s + suffix;
        const QString function = u"owl_ui_touch_"_s + suffix;
        const QString name = u"owl_ui_audit_"_s + suffix;
        QCOMPARE(execOn(server, u"postgres"_s,
                        {u"CREATE TABLE public.%1 (id integer PRIMARY KEY, price numeric, "
                         "note text)"_s.arg(table),
                         u"CREATE FUNCTION public.%1() RETURNS trigger LANGUAGE plpgsql "
                         "AS $$ BEGIN RETURN NEW; END $$"_s.arg(function)}),
                 QString());

        owl::app::SessionManager *sessions = m_context->sessionManager();
        const QString id = saveServerSession(server, u"pg-triggers"_s);
        QVERIFY(!id.isEmpty());
        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        sessions->open(id);
        QTRY_COMPARE_WITH_TIMEOUT(sessions->state(id), u"connected"_s, 15000);
        disconnect(sessions, &owl::app::SessionManager::passwordRequested, this, nullptr);
        if (auto *passwordDialog = window->findChild<QObject *>(u"passwordDialog"_s))
            QVERIFY(QMetaObject::invokeMethod(passwordDialog, "close"));
        const int tabs = window->property("tabCount").toInt();

        // New Trigger… under the table: it starts there; PostgreSQL's fields, no body.
        const QVariantList triggers{
            QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, server.params.database}},
            QVariantMap{{u"kind"_s, u"schema"_s}, {u"name"_s, u"public"_s}},
            QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"tables"_s}},
            QVariantMap{{u"kind"_s, u"table"_s}, {u"name"_s, table}},
            QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"triggers"_s}}};
        QVERIFY(QMetaObject::invokeMethod(window, "newObject", Q_ARG(QString, id),
                                          Q_ARG(QVariant, QVariant(triggers)),
                                          Q_ARG(QString, u"trigger"_s)));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        QList<QQuickItem *> editorTabs;
        QTRY_VERIFY((editorTabs.clear(),
                     findItems(window->contentItem(), u"objectEditorTab"_s, editorTabs),
                     !editorTabs.isEmpty()));
        QQuickItem *editorTab = editorTabs.constLast();
        auto *editor = editorTab->findChild<owl::app::ObjectEditor *>();
        QVERIFY(editor);
        QTRY_VERIFY(editor->isCreating() && editor->isLoaded());
        QTRY_VERIFY(findItem(editorTab, u"triggerNameField"_s)->hasActiveFocus());
        QCOMPARE(editor->values().value(u"table"_s).toString(), table);
        QTRY_VERIFY_WITH_TIMEOUT(editor->triggerFunctions().contains(function), 15000);
        QVERIFY(findItem(editorTab, u"triggerFunction"_s)->isVisible());
        QVERIFY(findItem(editorTab, u"triggerEventTRUNCATE"_s)->isVisible());
        QVERIFY(findItem(editorTab, u"triggerLevel"_s)->isVisible());
        QVERIFY(findItem(editorTab, u"triggerEnabled"_s)->isVisible());
        QVERIFY(findItem(editorTab, u"triggerCommentField"_s)->isVisible());
        QVERIFY(!findItem(editorTab, u"triggerEvent"_s)->isVisible()); // one event: MySQL's
        QVERIFY(!findItem(editorTab, u"triggerBodyEditor"_s)->isVisible());
        QVERIFY(!findItem(editorTab, u"triggerOrder"_s)->isVisible());

        QVERIFY(editor->set(u"name"_s, name));
        QVERIFY(editor->set(u"events"_s, QStringList{u"INSERT"_s, u"UPDATE"_s}));
        QVERIFY(editor->set(u"when"_s, u"new.price > 0"_s));
        QVERIFY(editor->set(u"function"_s, function));
        QVERIFY(editor->set(u"functionArguments"_s, QStringList{u"audit"_s, u"it's"_s}));
        QVERIFY(editor->set(u"comment"_s, u"Keeps a log"_s));
        QTRY_COMPARE(findItem(editorTab, u"triggerArguments"_s)->property("text").toString(),
                     u"'audit', 'it''s'"_s);
        QVERIFY(findItem(editorTab, u"triggerEventUPDATE"_s)->property("checked").toBool());
        QCOMPARE(editor->previewError(), QString());
        QTRY_VERIFY(findItem(editorTab, u"objectEditorStaged"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"trigger-new-"_s + theme);

        // The arguments typed: quoted literals and bare words, back to a list.
        auto *form = findItem(editorTab, u"triggerForm"_s);
        QVERIFY(form);
        QVariant parsed;
        QVERIFY(QMetaObject::invokeMethod(form, "parseArguments", Q_RETURN_ARG(QVariant, parsed),
                                          Q_ARG(QString, u" 'a, b', plain , 'it''s',''"_s)));
        QCOMPARE(parsed.toStringList(), (QStringList{u"a, b"_s, u"plain"_s, u"it's"_s, QString()}));

        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->isCreating(), 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE(window->property("title").toString(), u"%1 · Trigger — OwlSql"_s.arg(name));
        QTRY_VERIFY(editor->isLoaded() && !editor->isLoading());
        QCOMPARE(editor->original().value(u"functionArguments"_s).toStringList(),
                 (QStringList{u"audit"_s, u"it's"_s}));
        QCOMPARE(editor->original().value(u"comment"_s).toString(), u"Keeps a log"_s);
        QQuickItem *editFunction = findItem(editorTab, u"triggerEditFunction"_s);
        QTRY_VERIFY(editFunction->isEnabled()); // its function, from the dependencies
        QTest::qWait(150);
        saveShot(window, u"trigger-postgres-"_s + theme);

        // Edit Function: the function's editor in a new tab.
        QVERIFY(QMetaObject::invokeMethod(editFunction, "clicked"));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 2);
        QTRY_COMPARE(window->property("title").toString(),
                     u"%1() · Function — OwlSql"_s.arg(function));
        QVERIFY(QMetaObject::invokeMethod(window, "closeTab", Q_ARG(int, tabs + 1),
                                          Q_ARG(QVariant, true)));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        window->setProperty("currentTab", tabs);

        // Drop…: on its table; the tab closes.
        QVERIFY(QMetaObject::invokeMethod(editorTab, "dropRequested"));
        auto *dialog = window->findChild<QObject *>(u"objectActionDialog"_s);
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *action = dialog->findChild<owl::app::ObjectAction *>();
        QVERIFY(action);
        QTRY_COMPARE(action->statements(),
                     QStringList{u"DROP TRIGGER \"%1\" ON \"public\".\"%2\""_s.arg(name, table)});
        QCOMPARE(dialog->property("title").toString(), u"Drop trigger “%1”?"_s.arg(name));
        action->run();
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        sessions->close(id);
        QTRY_VERIFY(sessions->state(id).isEmpty());
        sessions->remove(id);
        QCOMPARE(execOn(server, u"postgres"_s,
                        {u"DROP TABLE public.%1"_s.arg(table),
                         u"DROP FUNCTION public.%1()"_s.arg(function)}),
                 QString());
    }

    void sequenceEditor_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // A PostgreSQL sequence (decision 261): New Sequence… with its name focused and
    // PostgreSQL's fields, owned by a column, applied and read back; Set Value… from the
    // toolbar; Drop… closing the tab.
    void sequenceEditor()
    {
        QFETCH(ThemeManager::Mode, mode);
        const owl::test::TestServer server
            = owl::test::testServer("OWL_TEST_PG_URL", u"postgres"_s);
        if (!server.error.isEmpty())
            QFAIL(qPrintable(server.error));
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        const QString suffix
            = u"%1_%2"_s.arg(theme).arg(QDateTime::currentMSecsSinceEpoch() % 1000000);
        const QString table = u"owl_ui_ticket_"_s + suffix;
        const QString name = u"owl_ui_ticket_no_"_s + suffix;
        QCOMPARE(
            execOn(server, u"postgres"_s,
                   {u"CREATE TABLE public.%1 (no bigint PRIMARY KEY, note text)"_s.arg(table)}),
            QString());

        owl::app::SessionManager *sessions = m_context->sessionManager();
        const QString id = saveServerSession(server, u"pg-sequences"_s);
        QVERIFY(!id.isEmpty());
        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        sessions->open(id);
        QTRY_COMPARE_WITH_TIMEOUT(sessions->state(id), u"connected"_s, 15000);
        disconnect(sessions, &owl::app::SessionManager::passwordRequested, this, nullptr);
        if (auto *passwordDialog = window->findChild<QObject *>(u"passwordDialog"_s))
            QVERIFY(QMetaObject::invokeMethod(passwordDialog, "close"));
        const int tabs = window->property("tabCount").toInt();

        // New Sequence… in public's Sequences group: a bigint, PostgreSQL's fields.
        const QVariantList sequences{
            QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, server.params.database}},
            QVariantMap{{u"kind"_s, u"schema"_s}, {u"name"_s, u"public"_s}},
            QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"sequences"_s}}};
        QVERIFY(QMetaObject::invokeMethod(window, "newObject", Q_ARG(QString, id),
                                          Q_ARG(QVariant, QVariant(sequences)),
                                          Q_ARG(QString, u"sequence"_s)));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        QList<QQuickItem *> editorTabs;
        QTRY_VERIFY((editorTabs.clear(),
                     findItems(window->contentItem(), u"objectEditorTab"_s, editorTabs),
                     !editorTabs.isEmpty()));
        QQuickItem *editorTab = editorTabs.constLast();
        auto *editor = editorTab->findChild<owl::app::ObjectEditor *>();
        QVERIFY(editor);
        QTRY_VERIFY(editor->isCreating() && editor->isLoaded());
        QTRY_VERIFY(findItem(editorTab, u"sequenceNameField"_s)->hasActiveFocus());
        QCOMPARE(window->property("title").toString(), u"New Sequence — OwlSql"_s);
        QVERIFY(findItem(editorTab, u"sequenceDataType"_s)->isVisible());
        QVERIFY(findItem(editorTab, u"sequenceOwnerTable"_s)->isVisible());
        QVERIFY(!findItem(editorTab, u"sequenceReached"_s)->isVisible());
        QVERIFY(!findItem(editorTab, u"objectEditorSetValue"_s)->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(editor->tables().contains(table), 15000);

        QVERIFY(editor->set(u"name"_s, name));
        QVERIFY(editor->set(u"start"_s, u"100"_s));
        QVERIFY(editor->set(u"increment"_s, u"5"_s));
        QVERIFY(editor->set(u"ownedByTable"_s, table));
        QVERIFY(editor->set(u"ownedByColumn"_s, u"no"_s));
        QVERIFY(editor->set(u"comment"_s, u"Ticket numbers"_s));
        QTRY_COMPARE(findItem(editorTab, u"sequenceStart"_s)->property("text").toString(),
                     u"100"_s);
        QCOMPARE(editor->previewError(), QString());
        QTRY_VERIFY(findItem(editorTab, u"objectEditorStaged"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"sequence-new-"_s + theme);

        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->isCreating(), 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE(window->property("title").toString(), u"%1 · Sequence — OwlSql"_s.arg(name));
        QTRY_VERIFY(editor->isLoaded() && !editor->isLoading());
        // The server's definition once it is read again: the bigint's maximum.
        QTRY_COMPARE_WITH_TIMEOUT(editor->original().value(u"maximum"_s).toString(),
                                  u"9223372036854775807"_s, 10000);
        QCOMPARE(editor->original().value(u"ownedByTable"_s).toString(), table);
        QTRY_COMPARE(findItem(editorTab, u"sequenceReached"_s)->property("text").toString(),
                     u"Not used yet"_s);
        QQuickItem *setValue = findItem(editorTab, u"objectEditorSetValue"_s);
        QTRY_VERIFY(setValue->isVisible() && setValue->isEnabled());
        QTest::qWait(150);
        saveShot(window, u"sequence-postgres-"_s + theme);

        // Set Value…: the window's dialog with the next value.
        QVERIFY(QMetaObject::invokeMethod(setValue, "clicked"));
        auto *dialog = window->findChild<QObject *>(u"objectActionDialog"_s);
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *action = dialog->findChild<owl::app::ObjectAction *>();
        QVERIFY(action);
        QCOMPARE(dialog->property("title").toString(),
                 u"Set the value of sequence “%1”"_s.arg(name));
        QTRY_VERIFY(
            findItem(dialog->property("contentItem").value<QQuickItem *>(), u"objectActionValue"_s)
                ->hasActiveFocus());
        action->setValue(u"500"_s);
        QCOMPARE(action->statements(),
                 QStringList{u"ALTER SEQUENCE \"public\".\"%1\" RESTART WITH 500"_s.arg(name)});
        QTest::qWait(150);
        saveShot(window, u"sequence-set-value-"_s + theme);
        action->run();
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(action->error(), QString());

        // Drop…: the tab closes.
        QVERIFY(QMetaObject::invokeMethod(editorTab, "dropRequested"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_COMPARE(action->statements(),
                     QStringList{u"DROP SEQUENCE \"public\".\"%1\""_s.arg(name)});
        QCOMPARE(dialog->property("title").toString(), u"Drop sequence “%1”?"_s.arg(name));
        action->run();
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        sessions->close(id);
        QTRY_VERIFY(sessions->state(id).isEmpty());
        sessions->remove(id);
        QCOMPARE(execOn(server, u"postgres"_s, {u"DROP TABLE public.%1"_s.arg(table)}), QString());
    }

    void typeEditor_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // A PostgreSQL type (decision 262): New Type… with its name focused and the kind to pick
    // (a domain's and a range's fields), an enum with values in the Values tab, applied and read
    // back; an existing value can't be removed, a new one is added after it; Drop… closing the
    // tab.
    void typeEditor()
    {
        QFETCH(ThemeManager::Mode, mode);
        const owl::test::TestServer server
            = owl::test::testServer("OWL_TEST_PG_URL", u"postgres"_s);
        if (!server.error.isEmpty())
            QFAIL(qPrintable(server.error));
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        const QString name = u"owl_ui_status_%1_%2"_s.arg(theme).arg(
            QDateTime::currentMSecsSinceEpoch() % 1000000);

        owl::app::SessionManager *sessions = m_context->sessionManager();
        const QString id = saveServerSession(server, u"pg-types"_s);
        QVERIFY(!id.isEmpty());
        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        sessions->open(id);
        QTRY_COMPARE_WITH_TIMEOUT(sessions->state(id), u"connected"_s, 15000);
        disconnect(sessions, &owl::app::SessionManager::passwordRequested, this, nullptr);
        if (auto *passwordDialog = window->findChild<QObject *>(u"passwordDialog"_s))
            QVERIFY(QMetaObject::invokeMethod(passwordDialog, "close"));
        const int tabs = window->property("tabCount").toInt();

        // New Type… in public's Types group: an enum to start with, the kind to pick.
        const QVariantList types{
            QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, server.params.database}},
            QVariantMap{{u"kind"_s, u"schema"_s}, {u"name"_s, u"public"_s}},
            QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"types"_s}}};
        QVERIFY(QMetaObject::invokeMethod(window, "newObject", Q_ARG(QString, id),
                                          Q_ARG(QVariant, QVariant(types)),
                                          Q_ARG(QString, u"type"_s)));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        QList<QQuickItem *> editorTabs;
        QTRY_VERIFY((editorTabs.clear(),
                     findItems(window->contentItem(), u"objectEditorTab"_s, editorTabs),
                     !editorTabs.isEmpty()));
        QQuickItem *editorTab = editorTabs.constLast();
        auto *editor = editorTab->findChild<owl::app::ObjectEditor *>();
        QVERIFY(editor);
        QTRY_VERIFY(editor->isCreating() && editor->isLoaded());
        QTRY_VERIFY(findItem(editorTab, u"typeNameField"_s)->hasActiveFocus());
        QCOMPARE(window->property("title").toString(), u"New Type — OwlSql"_s);
        QQuickItem *variety = findItem(editorTab, u"typeVariety"_s);
        QVERIFY(variety->isEnabled());
        QQuickItem *membersSection = findItem(editorTab, u"objectEditorArgumentsSection"_s);
        QTRY_VERIFY(membersSection->isVisible());
        QCOMPARE(membersSection->property("text").toString(), u"Values"_s);
        QTRY_VERIFY_WITH_TIMEOUT(editor->types().contains(u"integer"_s), 15000);
        QVERIFY(editor->set(u"name"_s, name));

        // A domain's fields, then a range's (not applied).
        QVERIFY(editor->set(u"variety"_s, u"domain"_s));
        QTRY_VERIFY(findItem(editorTab, u"typeBaseType"_s)->isVisible());
        QCOMPARE(membersSection->property("text").toString(), u"Checks"_s);
        QVERIFY(!findItem(editorTab, u"typeSubtype"_s)->isVisible());
        QVERIFY(editor->set(u"baseType"_s, u"integer"_s));
        QVERIFY(editor->set(u"defaultValue"_s, u"1"_s));
        QVERIFY(editor->set(u"notNull"_s, true));
        QTRY_COMPARE(editor->statements(),
                     QStringList{u"CREATE DOMAIN \"public\".\"%1\" AS integer DEFAULT 1 NOT "
                                 "NULL"_s.arg(name)});
        QTest::qWait(150);
        saveShot(window, u"type-new-domain-"_s + theme);
        QVERIFY(editor->set(u"variety"_s, u"range"_s));
        QTRY_VERIFY(findItem(editorTab, u"typeSubtype"_s)->isVisible());
        QTRY_VERIFY(!membersSection->isVisible());
        QVERIFY(editor->set(u"subtype"_s, u"numeric"_s));
        QTRY_COMPARE(editor->statements(),
                     QStringList{u"CREATE TYPE \"public\".\"%1\" AS RANGE (SUBTYPE = "
                                 "numeric)"_s.arg(name)});
        QTest::qWait(150);
        saveShot(window, u"type-new-range-"_s + theme);

        // An enum with two values, in the Values tab.
        QVERIFY(editor->set(u"variety"_s, u"enum"_s));
        QVERIFY(editor->set(u"values"_s,
                            QVariantList{QVariantMap{{u"name"_s, u"open"_s}},
                                         QVariantMap{{u"name"_s, u"closed"_s}}}));
        QTRY_COMPARE(membersSection->property("text").toString(), u"Values 2"_s);
        QVERIFY(editor->set(u"comment"_s, u"Ticket states"_s));
        QCOMPARE(editor->previewError(), QString());
        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->isCreating(), 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE(window->property("title").toString(), u"%1 · Type — OwlSql"_s.arg(name));
        QTRY_VERIFY(editor->isLoaded() && !editor->isLoading());
        QTRY_VERIFY(!variety->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(editor->ddl().contains(u"COMMENT ON TYPE"_s), 10000);

        // The Values tab: an existing value can't be removed; one added after it.
        QQuickItem *sections = findItem(editorTab, u"objectEditorSections"_s);
        sections->setProperty("currentIndex", 1);
        QQuickItem *pane = findItem(editorTab, u"typeMembersPane"_s);
        QTRY_VERIFY(pane->isVisible());
        pane->setProperty("currentRow", 0);
        QTRY_VERIFY(!findItem(editorTab, u"typeRemoveMember"_s)->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(findItem(editorTab, u"typeAddMember"_s), "clicked"));
        QTRY_COMPARE(pane->property("currentRow").toInt(), 1);
        QTRY_VERIFY(findItem(editorTab, u"typeRemoveMember"_s)->isEnabled());
        QTRY_COMPARE(editor->statements(),
                     QStringList{u"ALTER TYPE \"public\".\"%1\" ADD VALUE 'value3' AFTER "
                                 "'open'"_s.arg(name)});
        QTRY_VERIFY(findItem(editorTab, u"typeMemberPanel"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"type-enum-values-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_VERIFY_WITH_TIMEOUT(editor->changeCount() == 0 && !editor->isApplying(), 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE_WITH_TIMEOUT(editor->original().value(u"values"_s).toList().size(), 3, 10000);
        QTRY_COMPARE(membersSection->property("text").toString(), u"Values 3"_s);

        // Drop…: the tab closes.
        QVERIFY(QMetaObject::invokeMethod(editorTab, "dropRequested"));
        auto *dialog = window->findChild<QObject *>(u"objectActionDialog"_s);
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *action = dialog->findChild<owl::app::ObjectAction *>();
        QVERIFY(action);
        QTRY_COMPARE(action->statements(), QStringList{u"DROP TYPE \"public\".\"%1\""_s.arg(name)});
        QCOMPARE(dialog->property("title").toString(), u"Drop type “%1”?"_s.arg(name));
        action->run();
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        sessions->close(id);
        QTRY_VERIFY(sessions->state(id).isEmpty());
        sessions->remove(id);
    }

    void extensionEditor_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // A PostgreSQL extension (decision 263): New Extension… with the extension to pick focused,
    // ltree at its oldest version (the integration tests use others on the same server),
    // applied, its Members tab, the update offered, no Rename…, Drop… closing the tab.
    void extensionEditor()
    {
        QFETCH(ThemeManager::Mode, mode);
        const owl::test::TestServer server
            = owl::test::testServer("OWL_TEST_PG_URL", u"postgres"_s);
        if (!server.error.isEmpty())
            QFAIL(qPrintable(server.error));
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        QCOMPARE(execOn(server, u"postgres"_s, {u"DROP EXTENSION IF EXISTS ltree CASCADE"_s}),
                 QString());

        owl::app::SessionManager *sessions = m_context->sessionManager();
        const QString id = saveServerSession(server, u"pg-extensions"_s);
        QVERIFY(!id.isEmpty());
        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        sessions->open(id);
        QTRY_COMPARE_WITH_TIMEOUT(sessions->state(id), u"connected"_s, 15000);
        disconnect(sessions, &owl::app::SessionManager::passwordRequested, this, nullptr);
        if (auto *passwordDialog = window->findChild<QObject *>(u"passwordDialog"_s))
            QVERIFY(QMetaObject::invokeMethod(passwordDialog, "close"));
        const int tabs = window->property("tabCount").toInt();

        // New Extension… in the database's Extensions group.
        const QVariantList extensions{
            QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, server.params.database}},
            QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"extensions"_s}}};
        QVERIFY(QMetaObject::invokeMethod(window, "newObject", Q_ARG(QString, id),
                                          Q_ARG(QVariant, QVariant(extensions)),
                                          Q_ARG(QString, u"extension"_s)));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        QList<QQuickItem *> editorTabs;
        QTRY_VERIFY((editorTabs.clear(),
                     findItems(window->contentItem(), u"objectEditorTab"_s, editorTabs),
                     !editorTabs.isEmpty()));
        QQuickItem *editorTab = editorTabs.constLast();
        auto *editor = editorTab->findChild<owl::app::ObjectEditor *>();
        QVERIFY(editor);
        QTRY_VERIFY(editor->isCreating() && editor->isLoaded());
        QCOMPARE(window->property("title").toString(), u"New Extension — OwlSql"_s);
        QTRY_VERIFY(findItem(editorTab, u"extensionNameField"_s)->hasActiveFocus());
        QQuickItem *cascade = findItem(editorTab, u"extensionCascade"_s);
        QVERIFY(cascade);
        QVERIFY(cascade->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!editor->extensions().isEmpty(), 15000);
        QVERIFY(editor->set(u"name"_s, u"ltree"_s));
        QVERIFY(editor->set(u"version"_s, u"1.1"_s));
        QTRY_VERIFY(
            !findItem(editorTab, u"extensionDescription"_s)->property("text").toString().isEmpty());
        QTRY_COMPARE(editor->statements(),
                     QStringList{u"CREATE EXTENSION \"ltree\" VERSION '1.1'"_s});
        QTest::qWait(150);
        saveShot(window, u"extension-new-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->isCreating(), 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE(window->property("title").toString(), u"ltree · Extension — OwlSql"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!editor->original().value(u"members"_s).toList().isEmpty(), 10000);
        QVERIFY(!findItem(editorTab, u"extensionNameField"_s)->isEnabled());
        QVERIFY(!cascade->isVisible());
        QVERIFY(findItem(editorTab, u"extensionVersion"_s)->isEnabled()); // an update is offered
        QCOMPARE(findItem(editorTab, u"objectEditorTitle"_s)->property("text").toString(),
                 u"ltree"_s);
        QTest::qWait(150);
        saveShot(window, u"extension-definition-"_s + theme);

        // The Members tab, in the Columns tab's place.
        QQuickItem *membersSection = findItem(editorTab, u"objectEditorColumnsSection"_s);
        QTRY_VERIFY(membersSection->isVisible());
        QVERIFY(membersSection->property("text").toString().startsWith(u"Members "_s));
        findItem(editorTab, u"objectEditorSections"_s)->setProperty("currentIndex", 2);
        QTRY_VERIFY(findItem(editorTab, u"objectEditorMembers"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"extension-members-"_s + theme);

        // No Rename… for extensions; Drop…: the tab closes.
        auto *renameItem = editorTab->findChild<QObject *>(u"objectEditorRename"_s);
        QVERIFY(renameItem);
        QVERIFY(!renameItem->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(editorTab, "dropRequested"));
        auto *dialog = window->findChild<QObject *>(u"objectActionDialog"_s);
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *action = dialog->findChild<owl::app::ObjectAction *>();
        QVERIFY(action);
        QTRY_COMPARE(action->statements(), QStringList{u"DROP EXTENSION \"ltree\""_s});
        QCOMPARE(dialog->property("title").toString(), u"Drop extension “ltree”?"_s);
        action->run();
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        sessions->close(id);
        QTRY_VERIFY(sessions->state(id).isEmpty());
        sessions->remove(id);
    }

    void roleEditor_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // A PostgreSQL role (decision 265): New Role… in the Roles group with its name focused and
    // Can log in ticked, a password (masked in the statements, Open in Query Tab off) and a
    // membership, applied with the password field emptied, no Dependencies tab; its Privileges
    // tab (decision 268): a table added and SELECT clicked, a default privilege, applied and read
    // back, then revoked; Drop… offering to give its objects away, the tab closing.
    void roleEditor()
    {
        QFETCH(ThemeManager::Mode, mode);
        const owl::test::TestServer server
            = owl::test::testServer("OWL_TEST_PG_URL", u"postgres"_s);
        if (!server.error.isEmpty())
            QFAIL(qPrintable(server.error));
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        QCOMPARE(execOn(server, u"postgres"_s,
                        {u"DROP TABLE IF EXISTS public.owl_ui_priv"_s,
                         u"DO $$ BEGIN IF EXISTS (SELECT FROM pg_roles WHERE rolname = "
                         "'owl_ui_role') THEN DROP OWNED BY owl_ui_role; DROP ROLE owl_ui_role; "
                         "END IF; END $$"_s,
                         u"CREATE TABLE public.owl_ui_priv (id int)"_s}),
                 QString());

        owl::app::SessionManager *sessions = m_context->sessionManager();
        const QString id = saveServerSession(server, u"pg-roles"_s);
        QVERIFY(!id.isEmpty());
        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        sessions->open(id);
        QTRY_COMPARE_WITH_TIMEOUT(sessions->state(id), u"connected"_s, 15000);
        disconnect(sessions, &owl::app::SessionManager::passwordRequested, this, nullptr);
        if (auto *passwordDialog = window->findChild<QObject *>(u"passwordDialog"_s))
            QVERIFY(QMetaObject::invokeMethod(passwordDialog, "close"));
        const int tabs = window->property("tabCount").toInt();

        // New Role… in the server's Roles group.
        const QVariantList roles{QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"roles"_s}}};
        QVERIFY(QMetaObject::invokeMethod(window, "newObject", Q_ARG(QString, id),
                                          Q_ARG(QVariant, QVariant(roles)),
                                          Q_ARG(QString, u"role"_s)));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        QList<QQuickItem *> editorTabs;
        QTRY_VERIFY((editorTabs.clear(),
                     findItems(window->contentItem(), u"objectEditorTab"_s, editorTabs),
                     !editorTabs.isEmpty()));
        QQuickItem *editorTab = editorTabs.constLast();
        auto *editor = editorTab->findChild<owl::app::ObjectEditor *>();
        QVERIFY(editor);
        QTRY_VERIFY(editor->isCreating() && editor->isLoaded());
        QCOMPARE(window->property("title").toString(), u"New Role — OwlSql"_s);
        QTRY_VERIFY(findItem(editorTab, u"roleNameField"_s)->hasActiveFocus());
        QVERIFY(findItem(editorTab, u"roleCanLogin"_s)->property("checked").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(editor->roles().contains(u"pg_monitor"_s), 15000);
        QVERIFY(editor->set(u"name"_s, u"owl_ui_role"_s));
        QVERIFY(editor->set(u"password"_s, u"secret"_s));
        QVERIFY(editor->set(u"connectionLimit"_s, 4));
        QVERIFY(editor->set(
            u"memberOf"_s,
            QVariantList{QVariantMap{{u"role"_s, u"pg_monitor"_s}, {u"admin"_s, false}}}));
        QTRY_VERIFY(findItem(editorTab, u"roleMembership_memberOf_pg_monitor"_s));
        QTRY_COMPARE(editor->statements(),
                     (QStringList{u"CREATE ROLE \"owl_ui_role\" WITH LOGIN CONNECTION LIMIT 4 "
                                  "PASSWORD '•••'"_s,
                                  u"GRANT \"pg_monitor\" TO \"owl_ui_role\""_s}));
        QVERIFY(!findItem(editorTab, u"objectEditorOpenInQuery"_s)->isEnabled());
        QTest::qWait(150);
        saveShot(window, u"role-new-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->isCreating(), 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE(window->property("title").toString(), u"owl_ui_role · Role — OwlSql"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!editor->original().value(u"memberOf"_s).toList().isEmpty(),
                                 10000);
        QCOMPARE(findItem(editorTab, u"rolePasswordField"_s)->property("text").toString(),
                 QString());
        QCOMPARE(findItem(editorTab, u"roleConnectionLimit"_s)->property("text").toString(),
                 u"4"_s);
        QCOMPARE(findItem(editorTab, u"objectEditorTitle"_s)->property("text").toString(),
                 u"owl_ui_role"_s);
        QVERIFY(!findItem(editorTab, u"objectEditorDependenciesSection"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"role-definition-"_s + theme);

        // Privileges: a table added from the list, SELECT clicked; a default privilege.
        QVERIFY(findItem(editorTab, u"objectEditorPrivilegesSection"_s)->isVisible());
        QQuickItem *sections = findItem(editorTab, u"objectEditorSections"_s);
        sections->setProperty("currentIndex", 5);
        QQuickItem *grid = findItem(editorTab, u"privilegeGrid"_s);
        QVERIFY(grid);
        QTRY_VERIFY(grid->isVisible());
        QVERIFY(findItem(grid, u"privilegeNone"_s)->isVisible());
        QVERIFY(QMetaObject::invokeMethod(grid, "addObject",
                                          Q_ARG(QString, u"table public.owl_ui_priv"_s)));
        QTRY_VERIFY(findItem(grid, u"privilegeRow_public.owl_ui_priv"_s));
        QQuickItem *row = findItem(grid, u"privilegeRow_public.owl_ui_priv"_s);
        QQuickItem *select = findItem(row, u"privilegeCell_SELECT"_s);
        QVERIFY(select);
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            select->mapToScene(QPointF(select->width() / 2, select->height() / 2)).toPoint());
        QTRY_COMPARE(editor->statements(),
                     QStringList{u"GRANT SELECT ON TABLE \"public\".\"owl_ui_priv\" TO "
                                 "\"owl_ui_role\""_s});
        QVERIFY(QMetaObject::invokeMethod(grid, "addDefault", Q_ARG(QString, u"postgres"_s),
                                          Q_ARG(QString, u"public"_s),
                                          Q_ARG(QString, u"tables"_s)));
        QTRY_VERIFY(findItem(grid, u"privilegeDefault_postgres_public_tables"_s));
        QQuickItem *defaultRow = findItem(grid, u"privilegeDefault_postgres_public_tables"_s);
        QVERIFY(QMetaObject::invokeMethod(grid, "setCell", Q_ARG(QString, u"defaultPrivileges"_s),
                                          Q_ARG(QVariant, defaultRow->property("modelData")),
                                          Q_ARG(QString, u"INSERT"_s), Q_ARG(bool, true),
                                          Q_ARG(bool, true)));
        QTRY_COMPARE(editor->statements().size(), 2);
        QCOMPARE(editor->statements().last(),
                 u"ALTER DEFAULT PRIVILEGES FOR ROLE \"postgres\" IN SCHEMA \"public\" GRANT "
                 "INSERT ON TABLES TO \"owl_ui_role\" WITH GRANT OPTION"_s);
        QTest::qWait(150);
        saveShot(window, u"role-privileges-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_COMPARE_WITH_TIMEOUT(editor->changeCount(), 0, 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE_WITH_TIMEOUT(editor->original().value(u"privileges"_s).toList().size(), 1,
                                  10000);
        QCOMPARE(editor->original().value(u"defaultPrivileges"_s).toList().size(), 1);
        // Revoked again, so the role drops without DROP OWNED.
        QVERIFY(editor->set(u"privileges"_s, QVariantList()));
        QVERIFY(editor->set(u"defaultPrivileges"_s, QVariantList()));
        QTRY_COMPARE(editor->statements().size(), 2);
        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_COMPARE_WITH_TIMEOUT(editor->changeCount(), 0, 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_VERIFY_WITH_TIMEOUT(editor->original().value(u"privileges"_s).toList().isEmpty(),
                                 10000);

        // Drop…: what it owns can be given away first; the tab closes.
        QVERIFY(QMetaObject::invokeMethod(editorTab, "dropRequested"));
        auto *dialog = window->findChild<QObject *>(u"objectActionDialog"_s);
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *action = dialog->findChild<owl::app::ObjectAction *>();
        QVERIFY(action);
        QTRY_COMPARE(action->statements(), QStringList{u"DROP ROLE \"owl_ui_role\""_s});
        QCOMPARE(dialog->property("title").toString(), u"Drop role “owl_ui_role”?"_s);
        QVERIFY(!action->canCascade());
        QTRY_VERIFY(!action->roles().isEmpty());
        auto *reassign = dialog->findChild<QObject *>(u"objectActionReassign"_s);
        QVERIFY(reassign);
        QVERIFY(reassign->property("visible").toBool());
        QVERIFY(reassign->property("enabled").toBool());
        QVERIFY(
            !dialog->findChild<QObject *>(u"objectActionCascade"_s)->property("visible").toBool());
        QTest::qWait(150);
        saveShot(window, u"role-drop-"_s + theme);
        action->run();
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        sessions->close(id);
        QTRY_VERIFY(sessions->state(id).isEmpty());
        sessions->remove(id);
        QCOMPARE(execOn(server, u"postgres"_s, {u"DROP TABLE public.owl_ui_priv"_s}), QString());
    }

    void userEditor_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // A MySQL user (decision 266): New User… with its name focused and host '%', the MySQL
    // fields (no Can log in, attributes or Valid until), a password masked in the statements, a
    // role granted and made its default, applied; its Privileges tab (decision 269): the
    // database added, SELECT clicked and GRANT OPTION given, no "G" marks, applied and read back;
    // Drop… listing a view that runs as it, without PostgreSQL's options; the tab closing. Needs
    // OWL_TEST_MYSQL_URL (MySQL 8).
    void userEditor()
    {
        QFETCH(ThemeManager::Mode, mode);
        const owl::test::TestServer server
            = owl::test::testServer("OWL_TEST_MYSQL_URL", u"mysql"_s);
        if (!server.error.isEmpty())
            QFAIL(qPrintable(server.error));
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        const QString db = server.params.database;
        QCOMPARE(execOn(server, u"mysql"_s,
                        {u"DROP VIEW IF EXISTS `%1`.owl_ui_as_app"_s.arg(db),
                         u"DROP USER IF EXISTS 'owl_ui_app'@'%'"_s,
                         u"DROP ROLE IF EXISTS 'owl_ui_reader'@'%'"_s,
                         u"CREATE ROLE 'owl_ui_reader'@'%'"_s}),
                 QString());

        owl::app::SessionManager *sessions = m_context->sessionManager();
        const QString id = saveServerSession(server, u"mysql-users"_s);
        QVERIFY(!id.isEmpty());
        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        sessions->open(id);
        QTRY_COMPARE_WITH_TIMEOUT(sessions->state(id), u"connected"_s, 15000);
        disconnect(sessions, &owl::app::SessionManager::passwordRequested, this, nullptr);
        if (auto *passwordDialog = window->findChild<QObject *>(u"passwordDialog"_s))
            QVERIFY(QMetaObject::invokeMethod(passwordDialog, "close"));
        const int tabs = window->property("tabCount").toInt();

        // New User… in the server's Users group.
        const QVariantList users{QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"users"_s}}};
        QVERIFY(QMetaObject::invokeMethod(window, "newObject", Q_ARG(QString, id),
                                          Q_ARG(QVariant, QVariant(users)),
                                          Q_ARG(QString, u"user"_s)));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        QList<QQuickItem *> editorTabs;
        QTRY_VERIFY((editorTabs.clear(),
                     findItems(window->contentItem(), u"objectEditorTab"_s, editorTabs),
                     !editorTabs.isEmpty()));
        QQuickItem *editorTab = editorTabs.constLast();
        auto *editor = editorTab->findChild<owl::app::ObjectEditor *>();
        QVERIFY(editor);
        QTRY_VERIFY(editor->isCreating() && editor->isLoaded());
        QCOMPARE(window->property("title").toString(), u"New User — OwlSql"_s);
        QTRY_VERIFY(findItem(editorTab, u"roleNameField"_s)->hasActiveFocus());
        QTRY_VERIFY_WITH_TIMEOUT(editor->roles().contains(u"owl_ui_reader@%"_s), 15000);
        QTRY_VERIFY(findItem(editorTab, u"roleHostField"_s)->isVisible());
        QCOMPARE(findItem(editorTab, u"roleHostField"_s)->property("text").toString(), u"%"_s);
        QVERIFY(findItem(editorTab, u"roleAuthPlugin"_s)->isVisible());
        QVERIFY(findItem(editorTab, u"roleLocked"_s)->isVisible());
        QVERIFY(!findItem(editorTab, u"roleCanLogin"_s)->isVisible());
        QVERIFY(!findItem(editorTab, u"roleValidUntil"_s)->isVisible());
        QVERIFY(!findItem(editorTab, u"roleMembers"_s)->isVisible());
        QVERIFY(editor->set(u"name"_s, u"owl_ui_app"_s));
        QVERIFY(editor->set(u"password"_s, u"secret"_s));
        QVERIFY(editor->set(u"maxQueries"_s, 500));
        QVERIFY(editor->set(
            u"memberOf"_s,
            QVariantList{QVariantMap{{u"role"_s, u"owl_ui_reader@%"_s}, {u"admin"_s, false}}}));
        QTRY_VERIFY(findItem(editorTab, u"roleMembership_memberOf_owl_ui_reader@%"_s));
        QQuickItem *membership = findItem(editorTab, u"roleMembership_memberOf_owl_ui_reader@%"_s);
        QQuickItem *defaultBox = findItem(membership, u"roleMembershipDefault"_s);
        QVERIFY(defaultBox && defaultBox->isVisible());
        QVERIFY(editor->set(u"defaultRoles"_s, QStringList{u"owl_ui_reader@%"_s}));
        QTRY_VERIFY(defaultBox->property("checked").toBool());
        QTRY_COMPARE(editor->statements(),
                     (QStringList{u"CREATE USER 'owl_ui_app'@'%' IDENTIFIED BY '•••' WITH "
                                  "MAX_QUERIES_PER_HOUR 500"_s,
                                  u"GRANT 'owl_ui_reader'@'%' TO 'owl_ui_app'@'%'"_s,
                                  u"SET DEFAULT ROLE 'owl_ui_reader'@'%' TO 'owl_ui_app'@'%'"_s}));
        QVERIFY(!findItem(editorTab, u"objectEditorOpenInQuery"_s)->isEnabled());
        QTest::qWait(150);
        saveShot(window, u"user-new-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->isCreating(), 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE(window->property("title").toString(), u"owl_ui_app@% · User — OwlSql"_s);
        QTRY_VERIFY_WITH_TIMEOUT(
            !editor->original().value(u"defaultRoles"_s).toStringList().isEmpty(), 10000);
        QCOMPARE(findItem(editorTab, u"rolePasswordField"_s)->property("text").toString(),
                 QString());
        QCOMPARE(findItem(editorTab, u"roleMaxQueries"_s)->property("text").toString(), u"500"_s);
        // The plugin it was given, once read back.
        QTRY_VERIFY_WITH_TIMEOUT(!editor->original().value(u"authPlugin"_s).toString().isEmpty(),
                                 10000);
        QTRY_VERIFY(findItem(editorTab, u"roleAuthPlugin"_s)->property("currentText").toString()
                    != u"Server default"_s);
        QTest::qWait(150);
        saveShot(window, u"user-definition-"_s + theme);

        // Privileges: the session's database added, SELECT clicked, GRANT OPTION given.
        QVERIFY(findItem(editorTab, u"objectEditorPrivilegesSection"_s)->isVisible());
        findItem(editorTab, u"objectEditorSections"_s)->setProperty("currentIndex", 5);
        QQuickItem *grid = findItem(editorTab, u"privilegeGrid"_s);
        QVERIFY(grid);
        QTRY_VERIFY(grid->isVisible());
        QVERIFY(QMetaObject::invokeMethod(grid, "addObject", Q_ARG(QString, u"database "_s + db)));
        QTRY_VERIFY(findItem(grid, u"privilegeRow_"_s + db));
        QQuickItem *row = findItem(grid, u"privilegeRow_"_s + db);
        QQuickItem *select = findItem(row, u"privilegeCell_SELECT"_s);
        QVERIFY(select && select->isVisible());
        QTest::mouseClick(
            window, Qt::LeftButton, {},
            select->mapToScene(QPointF(select->width() / 2, select->height() / 2)).toPoint());
        QTRY_COMPARE(editor->statements(),
                     QStringList{u"GRANT SELECT ON `%1`.* TO 'owl_ui_app'@'%'"_s.arg(db)});
        // The grid's rows are made again as the privileges change.
        QTRY_VERIFY(findItem(grid, u"privilegeRow_"_s + db));
        row = findItem(grid, u"privilegeRow_"_s + db);
        QVERIFY(!findItem(row, u"privilegeGrantOption_SELECT"_s)->isVisible());
        QVERIFY(QMetaObject::invokeMethod(grid, "setCell", Q_ARG(QString, u"privileges"_s),
                                          Q_ARG(QVariant, row->property("modelData")),
                                          Q_ARG(QString, u"GRANT OPTION"_s), Q_ARG(bool, true),
                                          Q_ARG(bool, false)));
        QTRY_COMPARE(
            editor->statements(),
            QStringList{u"GRANT SELECT, GRANT OPTION ON `%1`.* TO 'owl_ui_app'@'%'"_s.arg(db)});
        QTest::qWait(150);
        saveShot(window, u"user-privileges-"_s + theme);
        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_COMPARE_WITH_TIMEOUT(editor->changeCount(), 0, 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE_WITH_TIMEOUT(editor->original().value(u"privileges"_s).toList().size(), 1,
                                  10000);

        // Drop…: the view running as it is named; no PostgreSQL options; the tab closes.
        QCOMPARE(execOn(server, u"mysql"_s,
                        {u"CREATE DEFINER = 'owl_ui_app'@'%' VIEW `%1`.owl_ui_as_app AS SELECT 1 "
                         "AS one"_s.arg(db)}),
                 QString());
        QVERIFY(QMetaObject::invokeMethod(editorTab, "dropRequested"));
        auto *dialog = window->findChild<QObject *>(u"objectActionDialog"_s);
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *action = dialog->findChild<owl::app::ObjectAction *>();
        QVERIFY(action);
        QTRY_COMPARE(action->statements(), QStringList{u"DROP USER 'owl_ui_app'@'%'"_s});
        QCOMPARE(dialog->property("title").toString(), u"Drop user “owl_ui_app@%”?"_s);
        QVERIFY(!action->canReassign());
        QCOMPARE(action->definedObjects(), QStringList{u"%1.owl_ui_as_app (view)"_s.arg(db)});
        QTRY_VERIFY(dialog->findChild<QObject *>(u"objectActionDefinedObjects"_s)
                        ->property("visible")
                        .toBool());
        QVERIFY(
            !dialog->findChild<QObject *>(u"objectActionReassign"_s)->property("visible").toBool());
        QTest::qWait(150);
        saveShot(window, u"user-drop-"_s + theme);
        action->run();
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        sessions->close(id);
        QTRY_VERIFY(sessions->state(id).isEmpty());
        sessions->remove(id);
        QCOMPARE(execOn(server, u"mysql"_s,
                        {u"DROP VIEW IF EXISTS `%1`.owl_ui_as_app"_s.arg(db),
                         u"DROP ROLE IF EXISTS 'owl_ui_reader'@'%'"_s}),
                 QString());
    }

    void eventEditor_data()
    {
        QTest::addColumn<ThemeManager::Mode>("mode");
        QTest::addRow("light") << ThemeManager::Mode::Light;
        QTest::addRow("dark") << ThemeManager::Mode::Dark;
    }

    // A MySQL event in its object editor (database-objects.md §3.3, decision 260): New Event…
    // every day, Apply, once at a time instead (one ALTER EVENT), Drop…. Needs OWL_TEST_MYSQL_URL;
    // skips without it. Fails on any QML warning.
    void eventEditor()
    {
        QFETCH(ThemeManager::Mode, mode);
        const owl::test::TestServer server
            = owl::test::testServer("OWL_TEST_MYSQL_URL", u"mysql"_s);
        if (!server.error.isEmpty())
            QFAIL(qPrintable(server.error));
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        ThemeManager::instance()->setMode(mode);
        const QString theme = mode == ThemeManager::Mode::Light ? u"light"_s : u"dark"_s;
        const QString name = u"owl_ui_nightly_%1_%2"_s.arg(theme).arg(
            QDateTime::currentMSecsSinceEpoch() % 1000000);
        const QString database = server.params.database;

        owl::app::SessionManager *sessions = m_context->sessionManager();
        const QString id = saveServerSession(server, u"mysql-events"_s);
        QVERIFY(!id.isEmpty());
        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&warnings](const QList<QQmlError> &errors) {
            for (const QQmlError &e : errors)
                warnings << e.toString();
        });
        engine.loadFromModule("OwlSql.Ui", "Main");
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().value(0));
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        sessions->open(id);
        QTRY_COMPARE_WITH_TIMEOUT(sessions->state(id), u"connected"_s, 15000);
        disconnect(sessions, &owl::app::SessionManager::passwordRequested, this, nullptr);
        if (auto *passwordDialog = window->findChild<QObject *>(u"passwordDialog"_s))
            QVERIFY(QMetaObject::invokeMethod(passwordDialog, "close"));
        const int tabs = window->property("tabCount").toInt();

        // New Event…: every day to start with, the name focused.
        const QVariantList events{QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, database}},
                                  QVariantMap{{u"kind"_s, u"group"_s}, {u"name"_s, u"events"_s}}};
        QVERIFY(QMetaObject::invokeMethod(window, "newObject", Q_ARG(QString, id),
                                          Q_ARG(QVariant, QVariant(events)),
                                          Q_ARG(QString, u"event"_s)));
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs + 1);
        QList<QQuickItem *> editorTabs;
        QTRY_VERIFY((editorTabs.clear(),
                     findItems(window->contentItem(), u"objectEditorTab"_s, editorTabs),
                     !editorTabs.isEmpty()));
        QQuickItem *editorTab = editorTabs.constLast();
        auto *editor = editorTab->findChild<owl::app::ObjectEditor *>();
        QVERIFY(editor);
        QTRY_VERIFY(editor->isCreating() && editor->isLoaded());
        QTRY_VERIFY(findItem(editorTab, u"eventNameField"_s)->hasActiveFocus());
        QCOMPARE(editor->values().value(u"unit"_s).toString(), u"DAY"_s);
        QVERIFY(findItem(editorTab, u"eventInterval"_s)->isVisible());
        QVERIFY(findItem(editorTab, u"eventStarts"_s)->isVisible());
        QVERIFY(!findItem(editorTab, u"eventAt"_s)->isVisible());

        QVERIFY(editor->set(u"name"_s, name));
        QVERIFY(editor->set(u"status"_s, u"DISABLED"_s));
        QVERIFY(editor->set(u"comment"_s, u"Resets a counter"_s));
        QQuickItem *bodyArea
            = findItem(findItem(editorTab, u"eventBodyEditor"_s), u"sqlEditorArea"_s);
        QVERIFY(bodyArea);
        bodyArea->setProperty("text", u"SET @owl_ui_counter = 0"_s);
        QTRY_COMPARE(editor->values().value(u"body"_s).toString(), u"SET @owl_ui_counter = 0"_s);
        QCOMPARE(editor->previewError(), QString());
        QTRY_VERIFY(findItem(editorTab, u"objectEditorStaged"_s)->isVisible());
        QTest::qWait(150);
        saveShot(window, u"event-new-"_s + theme);

        QVERIFY(QMetaObject::invokeMethod(editorTab, "confirmApply"));
        QTRY_VERIFY_WITH_TIMEOUT(!editor->isCreating(), 10000);
        QCOMPARE(editor->applyError(), QString());
        QTRY_COMPARE(window->property("title").toString(), u"%1 · Event — OwlSql"_s.arg(name));
        QTRY_VERIFY(editor->isLoaded() && !editor->isLoading());
        QCOMPARE(editor->original().value(u"status"_s).toString(), u"DISABLED"_s);
        QVERIFY(!editor->original().value(u"starts"_s).toString().isEmpty()); // when created

        // Once at a time instead: one ALTER EVENT.
        auto *form = findItem(editorTab, u"eventForm"_s);
        QVERIFY(form);
        QVERIFY(QMetaObject::invokeMethod(form, "setRecurring", Q_ARG(bool, false)));
        QTRY_VERIFY(findItem(editorTab, u"eventAt"_s)->isVisible());
        QVERIFY(!findItem(editorTab, u"eventInterval"_s)->isVisible());
        QCOMPARE(editor->previewError(), QString());
        QCOMPARE(editor->statements().size(), 1);
        QVERIFY2(editor->statements().first().contains(
                     u"ON SCHEDULE AT CURRENT_TIMESTAMP + INTERVAL 1 HOUR"_s),
                 qPrintable(editor->statements().first()));
        QTest::qWait(150);
        saveShot(window, u"event-once-"_s + theme);
        editor->discard();
        QTRY_VERIFY(findItem(editorTab, u"eventInterval"_s)->isVisible());

        QVERIFY(QMetaObject::invokeMethod(editorTab, "dropRequested"));
        auto *dialog = window->findChild<QObject *>(u"objectActionDialog"_s);
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto *action = dialog->findChild<owl::app::ObjectAction *>();
        QVERIFY(action);
        QCOMPARE(action->statements(), QStringList{u"DROP EVENT `%1`.`%2`"_s.arg(database, name)});
        QCOMPARE(dialog->property("title").toString(), u"Drop event “%1”?"_s.arg(name));
        action->run();
        QTRY_COMPARE(window->property("tabCount").toInt(), tabs);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));

        sessions->close(id);
        QTRY_VERIFY(sessions->state(id).isEmpty());
        sessions->remove(id);
    }

    // Theme commands go through settings.json, so the choice is remembered.
    void themeCommandsPersistToSettings()
    {
        auto *commands = owl::app::CommandRegistry::instance();
        commands->trigger(QStringLiteral("view.themeLight")); // no window needed: handled by QML
        QQmlApplicationEngine engine;
        owl::theme::IconProvider::install(engine);
        engine.loadFromModule("OwlSql.Ui", "Main");
        QVERIFY(!engine.rootObjects().isEmpty());
        commands->trigger(QStringLiteral("view.themeDark"));
        QCOMPARE(ThemeManager::instance()->mode(), ThemeManager::Mode::Dark);
        QCOMPARE(m_context->settings()->value(QStringLiteral("theme.mode")).toString(),
                 QStringLiteral("dark"));
    }

    void cleanupTestCase()
    {
        ThemeManager::instance()->setMode(ThemeManager::Mode::System);
        m_context.reset();
    }
};

// As the application does (decision 264): each QML garbage collection in one go, not
// incrementally, which crashed in QV4::MarkStack::drain now and then. Set before any QML engine
// exists.
static void collectGarbageInOneGo()
{
    if (qEnvironmentVariableIsEmpty("QV4_GC_TIMELIMIT"))
        qputenv("QV4_GC_TIMELIMIT", "0");
}
Q_CONSTRUCTOR_FUNCTION(collectGarbageInOneGo)

QTEST_MAIN(TestUiSmoke)
#include "tst_ui_smoke.moc"
