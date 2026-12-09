// SPDX-License-Identifier: GPL-3.0-or-later
#include "iconprovider.h"
#include "thememanager.h"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QTest>

using namespace Qt::StringLiterals;
using owl::theme::IconProvider;
using owl::theme::ThemeManager;

class TestTheme : public QObject
{
    Q_OBJECT

private slots:
    void tokenKeyToName_data()
    {
        QTest::addColumn<QString>("key");
        QTest::addColumn<QString>("name");
        QTest::newRow("single") << "danger" << "danger";
        QTest::newRow("two parts") << "bg.canvas" << "bgCanvas";
        QTest::newRow("camel tail") << "bg.selectedInactive" << "bgSelectedInactive";
        QTest::newRow("subtle") << "danger.subtle" << "dangerSubtle";
    }

    void tokenKeyToName()
    {
        QFETCH(QString, key);
        QFETCH(QString, name);
        QCOMPARE(ThemeManager::tokenKeyToName(key), name);
    }

    // Every bundled file defines exactly the tokens the code knows — in both themes.
    void bundledTokenFilesAreComplete()
    {
        ThemeManager theme(ThemeManager::Paths{}, nullptr);
        theme.setMode(ThemeManager::Mode::Light);
        theme.setMode(ThemeManager::Mode::Dark);
        QVERIFY2(theme.loadErrors().isEmpty(), qPrintable(theme.loadErrors().join(u'\n')));
    }

    void metricsMatchDesignSpec()
    {
        ThemeManager theme(ThemeManager::Paths{}, nullptr);
        QCOMPARE(theme.size()->row(), 24);
        QCOMPARE(theme.size()->control(), 28);
        QCOMPARE(theme.radius()->control(), 4);
        QCOMPARE(theme.space()->xxl(), 24);
        QCOMPARE(theme.font()->ui().family(), QStringLiteral("Inter"));
        QCOMPARE(theme.font()->ui().pixelSize(), 13);
        QCOMPARE(theme.font()->code().family(), QStringLiteral("JetBrains Mono"));
    }

    void zoomScalesMetrics()
    {
        ThemeManager theme(ThemeManager::Paths{}, nullptr);
        QSignalSpy fonts(theme.font(), &owl::theme::ThemeFonts::changed);
        QSignalSpy zoom(&theme, &ThemeManager::zoomChanged);
        theme.setZoom(150);
        QCOMPARE(theme.zoom(), 150);
        QCOMPARE(zoom.size(), 1);
        QCOMPARE(fonts.size(), 1);
        QCOMPARE(theme.size()->row(), 36);
        QCOMPARE(theme.space()->xxl(), 36);
        QCOMPARE(theme.radius()->control(), 6);
        QCOMPARE(theme.radius()->pill(), 999);
        QCOMPARE(theme.font()->ui().pixelSize(), 20); // 13 * 1.5 = 19.5
        QCOMPARE(theme.motion()->fast(), 100); // not scaled

        theme.setZoom(1000);
        QCOMPARE(theme.zoom(), ThemeManager::maxZoom);
        theme.setZoom(0);
        QCOMPARE(theme.zoom(), ThemeManager::minZoom);
        QCOMPARE(theme.size()->row(), 12);
        theme.setZoom(100);
        QCOMPARE(theme.size()->row(), 24);
        QCOMPARE(theme.font()->ui().pixelSize(), 13);
    }

    void explicitModesSwitchPalettes()
    {
        ThemeManager theme(ThemeManager::Paths{}, nullptr);
        QSignalSpy themeSpy(&theme, &ThemeManager::themeChanged);
        QSignalSpy colorSpy(theme.color(), &owl::theme::ThemeColors::changed);

        theme.setMode(ThemeManager::Mode::Dark);
        const QColor darkCanvas = theme.color()->bgCanvas();
        QVERIFY(theme.isDark());
        QCOMPARE(theme.name(), QStringLiteral("Owl Dark"));

        theme.setMode(ThemeManager::Mode::Light);
        QVERIFY(!theme.isDark());
        QCOMPARE(theme.name(), QStringLiteral("Owl Light"));
        QCOMPARE(theme.color()->bgCanvas(), QColor(QStringLiteral("#FAF9F7")));
        QVERIFY(theme.color()->bgCanvas() != darkCanvas);
        QVERIFY(themeSpy.count() >= 1);
        QVERIFY(colorSpy.count() >= 1);

        theme.setMode(ThemeManager::Mode::System); // restore global color scheme for other tests
    }

    void reduceMotionZeroesDurations()
    {
        ThemeManager theme(ThemeManager::Paths{}, nullptr);
        QCOMPARE(theme.motion()->fast(), 100);
        theme.setReduceMotion(true);
        QCOMPARE(theme.motion()->fast(), 0);
        QCOMPARE(theme.motion()->normal(), 0);
        theme.setReduceMotion(false);
        QCOMPARE(theme.motion()->normal(), 150);
    }

    void reportsBrokenThemeFiles()
    {
        ThemeManager::Paths paths;
        paths.metrics = QStringLiteral(":/does/not/exist.json");
        ThemeManager theme(paths, nullptr);
        QVERIFY(!theme.loadErrors().isEmpty());
    }

    void fontsAreRegistered()
    {
        ThemeManager::registerFonts();
        const QStringList families = QFontDatabase::families();
        QVERIFY(families.contains(QStringLiteral("Inter")));
        QVERIFY(families.contains(QStringLiteral("JetBrains Mono")));
    }

    void iconProviderTintsIcons()
    {
        IconProvider provider;
        QSize size;
        const QImage image
            = provider.requestImage(QStringLiteral("table?color=%23ff0000"), &size, QSize(32, 32));
        QCOMPARE(size, QSize(32, 32));
        QVERIFY(!image.isNull());

        bool foundRed = false;
        for (int y = 0; y < image.height() && !foundRed; ++y) {
            for (int x = 0; x < image.width() && !foundRed; ++x) {
                const QColor c = image.pixelColor(x, y);
                foundRed = c.alpha() > 200 && c.red() > 200 && c.green() < 40 && c.blue() < 40;
            }
        }
        QVERIFY2(foundRed, "expected opaque red stroke pixels");
    }

    void iconProviderStacksIcons()
    {
        IconProvider provider;
        QSize size;
        const QImage plain
            = provider.requestImage(u"table?color=%23ff0000"_s, &size, QSize(32, 32));
        const QImage stacked
            = provider.requestImage(u"stacked-table?color=%23ff0000"_s, &size, QSize(32, 32));
        QCOMPARE(size, QSize(32, 32));
        QVERIFY(!stacked.isNull());
        QVERIFY(stacked != plain);
        // The back copy shows top right, where the plain icon has nothing (its box is 2..22/24).
        bool backCopy = false;
        for (int y = 0; y < 4 && !backCopy; ++y)
            for (int x = 28; x < 32 && !backCopy; ++x)
                backCopy = stacked.pixelColor(x, y).alpha() > 0;
        QVERIFY(backCopy);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Unknown icon"_s));
        QVERIFY(provider.requestImage(u"stacked-no-such-icon"_s, &size, {}).isNull());
    }

    void objectColorKeys()
    {
        QCOMPARE(ThemeManager::objectColorKey(u"table"_s), u"objectTable"_s);
        QCOMPARE(ThemeManager::objectColorKey(u"stacked-table"_s), u"objectTable"_s);
        QCOMPARE(ThemeManager::objectColorKey(u"box-multiple"_s), u"objectType"_s);
        QCOMPARE(ThemeManager::objectColorKey(u"stacked-bolt"_s), u"objectTrigger"_s);
        QCOMPARE(ThemeManager::objectColorKey(u"refresh"_s), QString());
        // Every key is a colour token.
        ThemeManager theme(ThemeManager::Paths{}, nullptr);
        for (const QString &icon : theme.iconNames()) {
            const QString key = ThemeManager::objectColorKey(icon);
            if (!key.isEmpty())
                QVERIFY2(
                    theme.color()->property(key.toLatin1().constData()).value<QColor>().isValid(),
                    qPrintable(key));
        }
    }

    void iconProviderRejectsBadNames()
    {
        IconProvider provider;
        QSize size;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("Invalid icon name")));
        QVERIFY(provider.requestImage(QStringLiteral("../themes/owl-dark"), &size, {}).isNull());
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("Unknown icon")));
        QVERIFY(provider.requestImage(QStringLiteral("no-such-icon"), &size, {}).isNull());
    }
};

QTEST_MAIN(TestTheme)
#include "tst_theme.moc"
