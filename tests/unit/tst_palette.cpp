// SPDX-License-Identifier: GPL-3.0-or-later
// The command palette (decision 220): fuzzy matching and the palette's model.
#include "commandregistry.h"
#include "fuzzymatch.h"
#include "historystore.h"
#include "objectsearch.h"
#include "palettemodel.h"
#include "snippetstore.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using owl::ObjectPath;
using owl::app::CommandRegistry;
using owl::app::fuzzyMatch;
using owl::app::HistoryStore;
using owl::app::ObjectSearch;
using owl::app::PaletteModel;
using owl::app::SnippetStore;
namespace kind = owl::kind;
namespace group = owl::group;

class TestPalette : public QObject
{
    Q_OBJECT

    static QList<CommandRegistry::Command> commands()
    {
        const auto command = [](const QString &id, const QString &title, const QString &category,
                                const QString &shortcut = {}) {
            return CommandRegistry::Command{.id = id,
                                            .title = title,
                                            .category = category,
                                            .defaultShortcut = QKeySequence(shortcut),
                                            .localShortcut = {}};
        };
        return {
            command(u"palette.open"_s, u"Command Palette"_s, u"Application"_s, u"Ctrl+K"_s),
            command(u"view.toggleBottomPanel"_s, u"Toggle Bottom Panel"_s, u"View"_s, u"Ctrl+J"_s),
            command(u"view.toggleSidebar"_s, u"Toggle Sidebar"_s, u"View"_s),
            command(u"tree.refresh"_s, u"Refresh"_s, u"Object Tree"_s),
            command(u"grid.insertRow"_s, u"Insert Row"_s, u"Grid"_s),
            command(u"transaction.commit"_s, u"Commit"_s, u"Transaction"_s)};
    }

    // The match, or score -1 and no positions when there is none (no unchecked optional access).
    static owl::app::FuzzyMatch matched(QStringView pattern, QStringView text)
    {
        return fuzzyMatch(pattern, text)
            .value_or(owl::app::FuzzyMatch{.score = -1, .positions = {}});
    }

    // A table or view as a session's catalog finds it: [database, schema, group, object].
    static ObjectSearch::Hit hit(const QString &session, const QString &schema, const QString &name,
                                 QLatin1StringView k = kind::Table)
    {
        const ObjectPath path = ObjectPath{}
                                    .child({.kind = kind::Database, .name = u"app"_s, .oid = {}})
                                    .child({.kind = kind::Schema, .name = schema, .oid = {}})
                                    .child({.kind = kind::Group,
                                            .name = k == kind::View ? group::Views : group::Tables,
                                            .oid = {}})
                                    .child({.kind = k, .name = name, .oid = {}});
        return {.sessionId = session,
                .sessionName = session.toUpper(),
                .object = {.path = path, .icon = k == kind::View ? u"eye"_s : u"table"_s}};
    }

    static QStringList titles(const PaletteModel &model)
    {
        QStringList out;
        for (int i = 0; i < model.rowCount(); ++i)
            out << model.index(i).data(PaletteModel::TitleRole).toString();
        return out;
    }

    static QStringList sections(const PaletteModel &model)
    {
        QStringList out;
        for (int i = 0; i < model.rowCount(); ++i) {
            const QString section = model.index(i).data(PaletteModel::SectionRole).toString();
            if (out.isEmpty() || out.last() != section)
                out << section;
        }
        return out;
    }

    static QStringList ids(const PaletteModel &model)
    {
        QStringList out;
        for (int i = 0; i < model.rowCount(); ++i)
            out << model.index(i).data(PaletteModel::KeyRole).toString();
        return out;
    }

private slots:
    void fuzzy()
    {
        QVERIFY(fuzzyMatch(u"tbp", u"Toggle Bottom Panel").has_value());
        QVERIFY(!fuzzyMatch(u"tpb", u"Toggle Bottom Panel").has_value()); // order matters
        QVERIFY(!fuzzyMatch(u"zz", u"Refresh").has_value());
        QCOMPARE(matched(u"", u"Refresh").score, 0);
        QCOMPARE(matched(u"TOG", u"Toggle Sidebar").positions, (QList<int>{0, 1, 2}));
        // Word starts win over letters inside words.
        QCOMPARE(matched(u"bp", u"Toggle Bottom Panel").positions, (QList<int>{7, 14}));
        // Spaces in the typed text are ignored; camelCase counts as a word start.
        QVERIFY(fuzzyMatch(u"bottom panel", u"Toggle Bottom Panel").has_value());
        QCOMPARE(matched(u"s", u"toggleSidebar").positions, (QList<int>{6}));
        // A prefix beats the same letters spread out, a run beats gaps.
        QVERIFY(matched(u"ref", u"Refresh").score > matched(u"ref", u"Rename Field").score);
        QVERIFY(matched(u"side", u"Toggle Sidebar").score
                > matched(u"side", u"Show System Indexes Detail").score);
    }

    void listsWhatCanRun()
    {
        CommandRegistry registry(commands(), nullptr);
        PaletteModel model;
        model.setRegistry(&registry);
        QCOMPARE(model.count(), 0); // nothing typed, nothing recent

        model.setQuery(u"tog"_s);
        QCOMPARE(ids(model), (QStringList{u"view.toggleSidebar"_s, u"view.toggleBottomPanel"_s}));
        QCOMPARE(model.index(1).data(PaletteModel::ShortcutRole).toString(),
                 QKeySequence(u"Ctrl+J"_s).toString(QKeySequence::NativeText));
        QCOMPARE(model.index(1).data(PaletteModel::DetailRole).toString(), u"View"_s);
        QCOMPARE(model.index(1).data(PaletteModel::MatchesRole).toList().size(), 3);

        // A command that can't run now is hidden, and comes back.
        registry.setEnabled(u"view.toggleSidebar"_s, false);
        QCOMPARE(ids(model), QStringList{u"view.toggleBottomPanel"_s});
        registry.setEnabled(u"view.toggleSidebar"_s, true);
        QCOMPARE(model.count(), 2);

        // Scattered letters don't count: "bott" isn't in "Object Tree · Refresh", and a single
        // letter matches only at a word start.
        model.setQuery(u"bott"_s);
        QCOMPARE(ids(model), QStringList{u"view.toggleBottomPanel"_s});
        model.setQuery(u"f"_s);
        QCOMPARE(model.count(), 0); // "Refresh" has an f, but not at a word start

        // The palette doesn't list itself.
        model.setQuery(u"palette"_s);
        QCOMPARE(model.count(), 0);

        // The category counts too: "grid ins" finds Grid · Insert Row.
        model.setQuery(u"grid ins"_s);
        QCOMPARE(ids(model), QStringList{u"grid.insertRow"_s});
        QCOMPARE(model.index(0).data(PaletteModel::MatchesRole).toList(), (QVariantList{0, 1, 2}));

        // ">" lists every action, by category and title; "> tog" is "tog".
        model.setQuery(u">"_s);
        QCOMPARE(ids(model),
                 (QStringList{u"grid.insertRow"_s, u"tree.refresh"_s, u"transaction.commit"_s,
                              u"view.toggleBottomPanel"_s, u"view.toggleSidebar"_s}));
        model.setQuery(u"> tog"_s);
        QCOMPARE(model.count(), 2);
    }

    void recentPicks()
    {
        CommandRegistry registry(commands(), nullptr);
        PaletteModel model;
        model.setRegistry(&registry);
        QSignalSpy triggered(&registry, &CommandRegistry::triggered);
        QSignalSpy recentChanged(&model, &PaletteModel::recentChanged);

        model.setQuery(u"refresh"_s);
        QCOMPARE(model.count(), 1);
        model.activate(0);
        QCOMPARE(triggered.count(), 1);
        QCOMPARE(triggered.at(0).at(0).toString(), u"tree.refresh"_s);
        QCOMPARE(model.recent(), QStringList{u"tree.refresh"_s});
        QCOMPARE(recentChanged.count(), 1);

        // Nothing typed: the recent picks that can run now, newest first.
        model.setRecent({u"transaction.commit"_s, u"tree.refresh"_s, u"no.such"_s});
        model.setQuery({});
        QCOMPARE(ids(model), (QStringList{u"transaction.commit"_s, u"tree.refresh"_s}));
        QCOMPARE(model.index(0).data(PaletteModel::SectionRole).toString(), u"Recent"_s);
        registry.setEnabled(u"transaction.commit"_s, false);
        QCOMPARE(ids(model), QStringList{u"tree.refresh"_s});

        // A recent pick ranks above an equal match.
        registry.setEnabled(u"transaction.commit"_s, true);
        model.setRecent({u"view.toggleBottomPanel"_s});
        model.setQuery(u"toggle"_s);
        QCOMPARE(ids(model).first(), u"view.toggleBottomPanel"_s);

        // Picking again moves it to the front; the list is capped.
        QStringList many;
        for (int i = 0; i < 20; ++i)
            many << u"x%1"_s.arg(i);
        model.setRecent(many);
        QCOMPARE(model.recent().size(), PaletteModel::MaxRecent);
        model.setQuery(u"commit"_s);
        model.activate(0);
        QCOMPARE(model.recent().first(), u"transaction.commit"_s);
        QCOMPARE(model.recent().size(), PaletteModel::MaxRecent);

        model.activate(5); // out of range: nothing
        QCOMPARE(triggered.count(), 2);
    }

    void objects();
    void history();
    void snippets();
};

// Tables and views of the connected sessions (decision 221).
void TestPalette::objects()
{
    CommandRegistry registry(commands(), nullptr);
    ObjectSearch search(nullptr);
    PaletteModel model;
    model.setRegistry(&registry);
    model.setObjectSearch(&search);
    QSignalSpy chosen(&model, &PaletteModel::objectChosen);

    // No session connected: "@" says so.
    model.setQuery(u"@ord"_s);
    QCOMPARE(model.mode(), u"objects"_s);
    QVERIFY(model.isBusy()); // waiting to search
    QTRY_VERIFY(!model.isBusy());
    QCOMPARE(model.count(), 0);
    QVERIFY(model.emptyText().startsWith(u"Connect to a session"_s));

    // What the sessions found: matched again on the name, best first; scattered letters out.
    search.setHits(u"ord"_s,
                   {hit(u"s1"_s, u"public"_s, u"big_orders"_s, kind::View),
                    hit(u"s1"_s, u"public"_s, u"orders"_s), hit(u"s2"_s, u"sales"_s, u"orders"_s),
                    hit(u"s1"_s, u"public"_s, u"order_totals"_s),
                    hit(u"s1"_s, u"public"_s, u"customer_address"_s)});
    QCOMPARE(titles(model),
             (QStringList{u"orders"_s, u"orders"_s, u"order_totals"_s, u"big_orders"_s}));
    QCOMPARE(model.index(0).data(PaletteModel::KindRole).toString(), u"object"_s);
    QCOMPARE(model.index(0).data(PaletteModel::DetailRole).toString(), u"public · S1"_s);
    QCOMPARE(model.index(1).data(PaletteModel::DetailRole).toString(), u"sales · S2"_s);
    QCOMPARE(model.index(0).data(PaletteModel::IconRole).toString(), u"table"_s);
    QCOMPARE(model.index(3).data(PaletteModel::MatchesRole).toList(), (QVariantList{4, 5, 6}));
    QCOMPARE(sections(model), QStringList{u"Objects"_s});

    // Enter: its data tab; Shift+Enter: its structure. Picked objects become recent picks.
    model.activate(1, true);
    QCOMPARE(chosen.count(), 1);
    QCOMPARE(chosen.at(0).at(0).toString(), u"s2"_s);
    QCOMPARE(ObjectPath::fromVariant(chosen.at(0).at(1)),
             hit(u"s2"_s, u"sales"_s, u"orders"_s).object.path);
    QCOMPARE(chosen.at(0).at(2).toString(), u"orders"_s);
    QCOMPARE(chosen.at(0).at(3).toString(), u"table"_s);
    QCOMPARE(chosen.at(0).at(4).toBool(), true);
    QCOMPARE(model.recent().size(), 1);
    QVERIFY(model.recent().first().startsWith(u'{'));
    // …and rank first among equal matches next time.
    QCOMPARE(model.index(0).data(PaletteModel::DetailRole).toString(), u"sales · S2"_s);

    // Plain text: actions and objects, the better-matching section first.
    registry.setEnabled(u"view.toggleSidebar"_s, true);
    model.setQuery(u"orders"_s);
    search.setHits(u"orders"_s, {hit(u"s1"_s, u"public"_s, u"orders"_s)});
    QCOMPARE(sections(model), QStringList{u"Objects"_s});
    model.setQuery(u"tog"_s);
    search.setHits(u"tog"_s, {hit(u"s1"_s, u"public"_s, u"tags_of_goods"_s)});
    QCOMPARE(sections(model), (QStringList{u"Actions"_s, u"Objects"_s}));

    // Nothing typed: the recent object, then actions; "@" alone: recent objects only.
    model.setRecent({u"tree.refresh"_s, model.recent().first()});
    model.setQuery({});
    QCOMPARE(titles(model), (QStringList{u"Refresh"_s, u"orders"_s}));
    QCOMPARE(sections(model), QStringList{u"Recent"_s});
    model.setQuery(u"@"_s);
    QCOMPARE(titles(model), QStringList{u"orders"_s});
    model.activate(0);
    QCOMPARE(chosen.count(), 2);
    QCOMPARE(chosen.at(1).at(4).toBool(), false);
}

// Statements run before: "#" searches them, the newest first; nothing typed shows the last few.
void TestPalette::history()
{
    QTemporaryDir dir;
    HistoryStore store;
    QString error;
    QVERIFY2(store.open(dir.filePath(u"history.db"_s), dir.filePath(u"backups"_s), &error),
             qPrintable(error));
    const QDateTime base = QDateTime::currentDateTime().addSecs(-60);
    const auto ran = [&](const QString &sql, int seconds) {
        HistoryStore::Record r;
        r.at = base.addSecs(seconds);
        r.sessionId = u"s1"_s;
        r.sessionName = u"local"_s;
        r.driverId = u"sqlite"_s;
        r.sql = sql;
        r.status = u"ok"_s;
        store.record(r);
    };
    ran(u"SELECT *\n  FROM customer"_s, 0);
    ran(u"SELECT count(*) FROM orders"_s, 1);
    for (int i = 0; i < 6; ++i)
        ran(u"UPDATE t SET n = %1"_s.arg(i), 2 + i);
    store.flush();

    CommandRegistry registry(commands(), nullptr);
    PaletteModel model;
    model.setRegistry(&registry);
    model.setHistory(&store);
    QSignalSpy chosen(&model, &PaletteModel::historyChosen);

    model.setQuery(u"#select"_s);
    QCOMPARE(model.mode(), u"history"_s);
    QCOMPARE(titles(model),
             (QStringList{u"SELECT count(*) FROM orders"_s, u"SELECT * FROM customer"_s}));
    QCOMPARE(model.index(0).data(PaletteModel::KindRole).toString(), u"history"_s);
    QVERIFY(model.index(0).data(PaletteModel::DetailRole).toString().startsWith(u"local · "_s));
    QCOMPARE(model.index(0).data(PaletteModel::MatchesRole).toList(),
             (QVariantList{0, 1, 2, 3, 4, 5}));
    model.activate(1);
    QCOMPARE(chosen.count(), 1);
    QCOMPARE(chosen.at(0).at(0).toString(), u"s1"_s);
    QCOMPARE(chosen.at(0).at(1).toString(), u"SELECT *\n  FROM customer"_s);
    QVERIFY(model.recent().isEmpty()); // history isn't a recent pick: it is its own list

    model.setQuery(u"# nothing like this"_s);
    QCOMPARE(model.count(), 0);
    QCOMPARE(model.emptyText(), u"No matching statements"_s);

    model.setQuery({});
    QCOMPARE(model.count(), PaletteModel::RecentHistory);
    QCOMPARE(sections(model), QStringList{u"History"_s});
    QCOMPARE(titles(model).first(), u"UPDATE t SET n = 5"_s);
}

// Saved SQL: "!" lists the snippets for the tab's engine, by name; plain text finds them too
// (decision 224).
void TestPalette::snippets()
{
    SnippetStore store(QSqlDatabase{}); // in memory
    store.save({{u"name"_s, u"Locks"_s},
                {u"body"_s, u"SELECT * FROM pg_locks"_s},
                {u"driverId"_s, u"postgres"_s}});
    store.save({{u"name"_s, u"Row count"_s}, {u"body"_s, u"SELECT count(*)\nFROM t"_s}});
    store.save({{u"name"_s, u"Process list"_s},
                {u"body"_s, u"SHOW FULL PROCESSLIST"_s},
                {u"driverId"_s, u"mysql"_s}});

    CommandRegistry registry(commands(), nullptr);
    PaletteModel model;
    model.setRegistry(&registry);
    model.setSnippets(&store);
    QSignalSpy chosen(&model, &PaletteModel::snippetChosen);

    model.setQuery(u"!"_s);
    QCOMPARE(model.mode(), u"snippets"_s);
    QCOMPARE(titles(model), (QStringList{u"Locks"_s, u"Process list"_s, u"Row count"_s}));
    model.setDriverId(u"postgres"_s);
    QCOMPARE(titles(model), (QStringList{u"Locks"_s, u"Row count"_s}));
    QCOMPARE(model.index(1).data(PaletteModel::KindRole).toString(), u"snippet"_s);
    QCOMPARE(model.index(1).data(PaletteModel::DetailRole).toString(), u"SELECT count(*) FROM t"_s);
    QCOMPARE(sections(model), QStringList{u"Snippets"_s});

    // By name, else by the SQL.
    model.setQuery(u"!rc"_s);
    QCOMPARE(titles(model), QStringList{u"Row count"_s});
    model.setQuery(u"!pg_locks"_s);
    QCOMPARE(titles(model), QStringList{u"Locks"_s});
    model.activate(0);
    QCOMPARE(chosen.count(), 1);
    QCOMPARE(chosen.at(0).at(0).toString(), u"SELECT * FROM pg_locks"_s);
    QVERIFY(model.recent().isEmpty());

    model.setQuery(u"!nothing like this"_s);
    QCOMPARE(model.emptyText(), u"No matching snippets"_s);

    // Plain text: a section of its own, by its best match.
    model.setQuery(u"locks"_s);
    QCOMPARE(sections(model), QStringList{u"Snippets"_s});
    model.setQuery(u"row"_s);
    QCOMPARE(sections(model), (QStringList{u"Snippets"_s, u"Actions"_s}));

    // A new snippet shows up at once.
    store.save({{u"name"_s, u"Rows of t"_s}, {u"body"_s, u"SELECT * FROM t"_s}});
    model.setQuery(u"!"_s);
    QCOMPARE(model.count(), 3);
}

QTEST_MAIN(TestPalette)
#include "tst_palette.moc"
