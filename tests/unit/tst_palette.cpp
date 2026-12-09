// SPDX-License-Identifier: GPL-3.0-or-later
// The command palette (decision 220): fuzzy matching and the palette's model.
#include "commandregistry.h"
#include "fuzzymatch.h"
#include "palettemodel.h"

#include <QSignalSpy>
#include <QTest>

using namespace Qt::StringLiterals;
using owl::app::CommandRegistry;
using owl::app::fuzzyMatch;
using owl::app::PaletteModel;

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
};

QTEST_MAIN(TestPalette)
#include "tst_palette.moc"
