// SPDX-License-Identifier: GPL-3.0-or-later
#include "owl/core/version.h"

#include <QRegularExpression>
#include <QTest>

using namespace Qt::StringLiterals;

class TestVersion : public QObject
{
    Q_OBJECT

private slots:
    // The values cmake/OwlVersion.cmake worked out: a release's plain version or a dev one with
    // its label, starting with MAJOR.MINOR.PATCH; a build number, a commit and its date.
    void versionFromCMake()
    {
        const QString core = owl::core::versionCore();
        QVERIFY2(QRegularExpression(u"^\\d+\\.\\d+\\.\\d+$"_s).match(core).hasMatch(),
                 qPrintable(core));
        const QString version = owl::core::versionString();
        QVERIFY2(version == core || version.startsWith(core + u"-dev"_s), qPrintable(version));
        QVERIFY(owl::core::buildNumber() >= 0);
        QVERIFY(owl::core::buildNumber() <= 65535);
        QVERIFY(!owl::core::commitHash().isEmpty());
        QVERIFY2(QRegularExpression(u"^\\d{4}-\\d{2}-\\d{2}$"_s)
                     .match(owl::core::commitDate())
                     .hasMatch(),
                 qPrintable(owl::core::commitDate()));
    }
};

QTEST_GUILESS_MAIN(TestVersion)
#include "tst_version.moc"
