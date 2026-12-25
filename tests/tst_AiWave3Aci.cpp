#include "AiDwgEngine.h"
#include "AiTestFixtures.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

struct BuildListParityResult {
    bool ok = false;
    QStringList missingInCmake;
    QStringList missingInPri;
    QStringList missingOnDisk;
    QString error;
};

QString findRepoRoot()
{
    QStringList starts;
    starts << QDir::currentPath() << QCoreApplication::applicationDirPath();
    for (const QString &start : starts) {
        QDir dir(start);
        for (int i = 0; i < 8; ++i) {
            if (QFileInfo::exists(dir.filePath(QStringLiteral("CMakeLists.txt")))
                && QFileInfo::exists(dir.filePath(QStringLiteral("src/core/AiCore.pri")))
                && QFileInfo::exists(dir.filePath(QStringLiteral("src/ui/AiCoreUi.pri")))) {
                return dir.absolutePath();
            }
            if (!dir.cdUp()) break;
        }
    }
    return {};
}

QSet<QString> extractCmakeList(const QString &cmakeText, const QString &varName)
{
    QSet<QString> out;
    const QRegularExpression re(
        QStringLiteral(R"(set\s*\(\s*%1\b([^)]*)\))").arg(QRegularExpression::escape(varName)),
        QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch m = re.match(cmakeText);
    if (!m.hasMatch()) return out;
    const QRegularExpression itemRe(QStringLiteral(R"(\bsrc/[^\s#)]+)"));
    auto it = itemRe.globalMatch(m.captured(1));
    while (it.hasNext()) {
        out.insert(it.next().captured(0).trimmed());
    }
    return out;
}

QSet<QString> extractPriList(const QString &priText, const QString &varName, const QString &prefix)
{
    QSet<QString> out;
    const QRegularExpression re(
        QStringLiteral(R"(\b%1\s*\+=\s*(.*?)(?:\r?\n\r?\n|\r?\n[A-Z_]+\s*\+=|\r?\nwin32|\z))")
            .arg(QRegularExpression::escape(varName)),
        QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch m = re.match(priText);
    if (!m.hasMatch()) return out;
    const QRegularExpression itemRe(QStringLiteral(R"(\$\$PWD/([^\s\\]+))"));
    auto it = itemRe.globalMatch(m.captured(1));
    while (it.hasNext()) {
        out.insert(prefix + it.next().captured(1).trimmed());
    }
    return out;
}

BuildListParityResult checkBuildListParity(const QString &cmakeText,
                                           const QString &priText,
                                           const QString &cmakeVar,
                                           const QString &priVar,
                                           const QString &priPrefix,
                                           const QString &repoRoot)
{
    BuildListParityResult r;
    const QSet<QString> cmakeItems = extractCmakeList(cmakeText, cmakeVar);
    const QSet<QString> priItems = extractPriList(priText, priVar, priPrefix);
    if (cmakeItems.isEmpty() || priItems.isEmpty()) {
        r.error = QStringLiteral("Failed to parse %1 (%2) vs %3 (%4)")
                      .arg(cmakeVar)
                      .arg(cmakeItems.size())
                      .arg(priVar)
                      .arg(priItems.size());
        return r;
    }

    for (const QString &item : priItems) {
        if (!cmakeItems.contains(item)) r.missingInCmake.append(item);
    }
    for (const QString &item : cmakeItems) {
        if (!priItems.contains(item)) r.missingInPri.append(item);
    }
    if (!repoRoot.isEmpty()) {
        const QSet<QString> allItems = cmakeItems | priItems;
        for (const QString &item : allItems) {
            if (!QFileInfo::exists(QDir(repoRoot).filePath(item))) {
                r.missingOnDisk.append(item);
            }
        }
    }
    r.missingInCmake.sort();
    r.missingInPri.sort();
    r.missingOnDisk.sort();
    r.ok = r.missingInCmake.isEmpty() && r.missingInPri.isEmpty() && r.missingOnDisk.isEmpty();
    return r;
}

QString readTextFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return QString::fromUtf8(f.readAll());
}

} // namespace

class tst_AiWave3Aci : public QObject
{
    Q_OBJECT

private slots:
    void testW301BuildParityAndRepoListsValid();
    void testW301BuildParityDetectsMissingEntry();
    void testW301Wave3HarnessDwgCoreAndTempIsolation();
};

void tst_AiWave3Aci::testW301BuildParityAndRepoListsValid()
{
    const QString root = findRepoRoot();
    QVERIFY2(!root.isEmpty(), "Failed to locate repository root containing CMakeLists.txt and .pri files.");

    const QString cmakeText = readTextFile(QDir(root).filePath(QStringLiteral("CMakeLists.txt")));
    const QString corePriText = readTextFile(QDir(root).filePath(QStringLiteral("src/core/AiCore.pri")));
    const QString uiPriText = readTextFile(QDir(root).filePath(QStringLiteral("src/ui/AiCoreUi.pri")));
    QVERIFY(!cmakeText.isEmpty());
    QVERIFY(!corePriText.isEmpty());
    QVERIFY(!uiPriText.isEmpty());

    const auto coreH = checkBuildListParity(cmakeText, corePriText,
                                            QStringLiteral("AICORE_CORE_HEADERS"),
                                            QStringLiteral("HEADERS"),
                                            QStringLiteral("src/core/"),
                                            root);
    QVERIFY2(coreH.ok, qPrintable(QStringLiteral("Core headers mismatch: err=%1 cmakeMissing=%2 priMissing=%3 diskMissing=%4")
                                      .arg(coreH.error,
                                           coreH.missingInCmake.join(QLatin1Char(',')),
                                           coreH.missingInPri.join(QLatin1Char(',')),
                                           coreH.missingOnDisk.join(QLatin1Char(',')))));

    const auto coreS = checkBuildListParity(cmakeText, corePriText,
                                            QStringLiteral("AICORE_CORE_SOURCES"),
                                            QStringLiteral("SOURCES"),
                                            QStringLiteral("src/core/"),
                                            root);
    QVERIFY2(coreS.ok, qPrintable(QStringLiteral("Core sources mismatch: err=%1 cmakeMissing=%2 priMissing=%3 diskMissing=%4")
                                      .arg(coreS.error,
                                           coreS.missingInCmake.join(QLatin1Char(',')),
                                           coreS.missingInPri.join(QLatin1Char(',')),
                                           coreS.missingOnDisk.join(QLatin1Char(',')))));

    const auto uiH = checkBuildListParity(cmakeText, uiPriText,
                                          QStringLiteral("AICORE_UI_HEADERS"),
                                          QStringLiteral("HEADERS"),
                                          QStringLiteral("src/ui/"),
                                          root);
    QVERIFY2(uiH.ok, qPrintable(QStringLiteral("UI headers mismatch: err=%1 cmakeMissing=%2 priMissing=%3 diskMissing=%4")
                                    .arg(uiH.error,
                                         uiH.missingInCmake.join(QLatin1Char(',')),
                                         uiH.missingInPri.join(QLatin1Char(',')),
                                         uiH.missingOnDisk.join(QLatin1Char(',')))));

    const auto uiS = checkBuildListParity(cmakeText, uiPriText,
                                          QStringLiteral("AICORE_UI_SOURCES"),
                                          QStringLiteral("SOURCES"),
                                          QStringLiteral("src/ui/"),
                                          root);
    QVERIFY2(uiS.ok, qPrintable(QStringLiteral("UI sources mismatch: err=%1 cmakeMissing=%2 priMissing=%3 diskMissing=%4")
                                    .arg(uiS.error,
                                         uiS.missingInCmake.join(QLatin1Char(',')),
                                         uiS.missingInPri.join(QLatin1Char(',')),
                                         uiS.missingOnDisk.join(QLatin1Char(',')))));
}

void tst_AiWave3Aci::testW301BuildParityDetectsMissingEntry()
{
    const QString fakeCmake = QStringLiteral(
        "set(AICORE_UI_HEADERS\n"
        "    src/ui/Alpha.h\n"
        ")\n");
    const QString fakePri = QStringLiteral(
        "HEADERS += \\\n"
        "    $$PWD/Alpha.h \\\n"
        "    $$PWD/MissingInCmake.h\n");

    const auto mismatch = checkBuildListParity(fakeCmake, fakePri,
                                               QStringLiteral("AICORE_UI_HEADERS"),
                                               QStringLiteral("HEADERS"),
                                               QStringLiteral("src/ui/"),
                                               QString());
    QVERIFY(!mismatch.ok);
    QCOMPARE(mismatch.missingInCmake, QStringList{QStringLiteral("src/ui/MissingInCmake.h")});
    QVERIFY(mismatch.missingInPri.isEmpty());

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const auto missingFile = checkBuildListParity(
        QStringLiteral("set(AICORE_UI_HEADERS\n    src/ui/DoesNotExist.h\n)\n"),
        QStringLiteral("HEADERS += \\\n    $$PWD/DoesNotExist.h\n"),
        QStringLiteral("AICORE_UI_HEADERS"),
        QStringLiteral("HEADERS"),
        QStringLiteral("src/ui/"),
        tmp.path());
    QVERIFY(!missingFile.ok);
    QCOMPARE(missingFile.missingOnDisk, QStringList{QStringLiteral("src/ui/DoesNotExist.h")});
}

void tst_AiWave3Aci::testW301Wave3HarnessDwgCoreAndTempIsolation()
{
    QString exe;
    QString err;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));
    QVERIFY(QFileInfo::exists(exe));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString sampleDwg = QDir(tmp.path()).filePath(QStringLiteral("w301_probe.dwg"));
    QVERIFY2(AiTestFixtures::createSampleDwgWithAttrsAndText(sampleDwg, &err), qPrintable(err));
    const AiTestFileSnapshot snap = AiTestFixtures::snapshotFile(sampleDwg);
    QVERIFY(snap.exists);
    QVERIFY(snap.size > 0);
    QVERIFY(!snap.sha256.isEmpty());
}

QTEST_MAIN(tst_AiWave3Aci)
#include "tst_AiWave3Aci.moc"
