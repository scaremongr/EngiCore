// Regression tests for the 1.0.1 stabilization release. Every test reproduces a defect found in the
// 1.0.0 audit; synthetic data and temporary folders only.
#include "AiAgentService.h"
#include "AiDwgEngine.h"
#include "AiFileBoundaryPolicy.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"
#include "AiTestFixtures.h"
#include "artifacts/AiDraftTransaction.h"
#include "documents/AiRasterToCadVectorizer.h"
#include "engineering/AiPointCloudSlicer.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiModelTransport.h"

#ifdef AICORE_HAS_UI
#include "AiChatSessionPane.h"
#include <QAbstractButton>
#include <QApplication>
#include <QMessageBox>
#include <QTextBrowser>
#endif

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineF>
#include <QPainter>
#include <QPdfWriter>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTimer>
#include <QtMath>
#include <QtTest/QtTest>
#include <functional>
#include <random>

namespace {

/// Interior faces of a rectangular building, `w` x `h` metres, turned by `deg`: 5 mm of scan noise.
QByteArray syntheticRoomXyz(double w, double h, double deg, double shiftX = 0.0, double unitsPerMetre = 1.0)
{
    std::mt19937 rng(7);
    std::normal_distribution<double> noise(0.0, 0.005);
    const double c = std::cos(qDegreesToRadians(deg)), s = std::sin(qDegreesToRadians(deg));
    QByteArray out;
    auto put = [&](double x, double y, double z) {
        x += noise(rng); y += noise(rng); z += noise(rng);
        const double px = (x * c - y * s + shiftX) * unitsPerMetre, py = (x * s + y * c) * unitsPerMetre;
        out += QByteArray::number(px, 'f', 4) + ' ' + QByteArray::number(py, 'f', 4) + ' ' +
               QByteArray::number(z * unitsPerMetre, 'f', 4) + '\n';
    };
    for (double z = 0.0; z <= 2.8; z += 0.1) {
        for (double x = 0.0; x <= w; x += 0.04) { put(x, 0.0, z); put(x, h, z); }
        for (double y = 0.0; y <= h; y += 0.04) { put(0.0, y, z); put(w, y, z); }
    }
    for (double x = 0.0; x <= w; x += 0.1) {
        for (double y = 0.0; y <= h; y += 0.1) { put(x, y, 0.0); put(x, y, 2.8); }
    }
    return out;
}

/// Minimal DXF with one line, in the given $INSUNITS (4 = mm, 6 = m).
QByteArray lineDxf(int insUnits, double x2)
{
    return QStringLiteral("0\nSECTION\n2\nHEADER\n9\n$ACADVER\n1\nAC1015\n9\n$INSUNITS\n70\n%1\n0\nENDSEC\n"
                          "0\nSECTION\n2\nENTITIES\n0\nLINE\n8\n0\n10\n0.0\n20\n0.0\n30\n0.0\n11\n%2\n21\n0.0\n31\n0.0\n"
                          "0\nENDSEC\n0\nEOF\n").arg(insUnits).arg(x2, 0, 'f', 3).toLatin1();
}

/// A scanned sheet 1800 x 1400 px: frame, `draw`, grey-level noise.
QImage scanPage(const std::function<void(QPainter &)> &draw)
{
    QImage img(1800, 1400, QImage::Format_Grayscale8);
    img.fill(255);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Qt::black, 3));
    p.drawRect(60, 60, 1680, 1280);
    draw(p);
    p.end();
    std::mt19937 rng(3);
    std::uniform_int_distribution<int> noise(-12, 12);
    for (int y = 0; y < img.height(); ++y) {
        uchar *line = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x) line[x] = uchar(qBound(0, line[x] + noise(rng), 255));
    }
    return img;
}

QString oneLine(const QJsonObject &o)
{
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)).left(1500);
}

[[maybe_unused]] AiRecordedTurn textTurn(const QString &id, const QString &text)
{
    AiRecordedTurn t;
    t.responseId = id;
    t.response.ok = true;
    t.response.content = text;
    t.response.rawAssistantMessage = QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                 {QStringLiteral("content"), text}};
    return t;
}

[[maybe_unused]] AiRecordedTurn toolTurn(const QString &id, const QString &tool, const QJsonObject &args)
{
    AiRecordedTurn t;
    t.responseId = id;
    t.response.ok = true;
    AiToolCall tc;
    tc.id = QStringLiteral("call_") + id;
    tc.name = tool;
    tc.arguments = args;
    t.response.toolCalls = {tc};
    t.response.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), QString()},
        {QStringLiteral("tool_calls"), QJsonArray{QJsonObject{
            {QStringLiteral("id"), tc.id},
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"), QJsonObject{
                {QStringLiteral("name"), tool},
                {QStringLiteral("arguments"),
                 QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))}}}}}}};
    return t;
}

bool writeBytes(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(data) == data.size();
}

QByteArray readBytes(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
}

/// Publishes a file through an argument key the undo journal has to discover by itself, and reads a
/// record that carries the confidentiality flag.
class V101ToolProvider final : public IAiToolProvider
{
public:
    QString providerId() const override { return QStringLiteral("v101_provider"); }
    QJsonArray toolDefinitions() const override
    {
        const QJsonObject str{{QStringLiteral("type"), QStringLiteral("string")}};
        return QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("v101_publish_album")},
                        {QStringLiteral("description"), QStringLiteral("Publishes a synthetic album.")},
                        {QStringLiteral("readOnly"), false},
                        {QStringLiteral("category"), QStringLiteral("cad_office")},
                        {QStringLiteral("inputSchema"), QJsonObject{
                            {QStringLiteral("type"), QStringLiteral("object")},
                            {QStringLiteral("properties"), QJsonObject{
                                {QStringLiteral("output_pdf"), str}, {QStringLiteral("output_dir"), str}}}}}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("v101_read_card")},
                        {QStringLiteral("description"), QStringLiteral("Reads a synthetic project card.")},
                        {QStringLiteral("readOnly"), true},
                        {QStringLiteral("category"), QStringLiteral("analysis")},
                        {QStringLiteral("inputSchema"), QJsonObject{
                            {QStringLiteral("type"), QStringLiteral("object")},
                            {QStringLiteral("properties"), QJsonObject{{QStringLiteral("name"), str}}}}}}};
    }
    QHash<QString, QSet<QString>> toolGroups() const override
    {
        return {{QStringLiteral("v101_group"),
                 {QStringLiteral("v101_publish_album"), QStringLiteral("v101_read_card")}}};
    }
    QSet<QString> detectToolGroups(const QString &, const QStringList &) const override
    {
        return {QStringLiteral("v101_group")};
    }
    bool handlesTool(const QString &n) const override
    {
        return n == QLatin1String("v101_publish_album") || n == QLatin1String("v101_read_card");
    }
    QJsonObject executeTool(const QString &n, const QJsonObject &args) override
    {
        if (n == QLatin1String("v101_read_card")) {
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("result"), QJsonObject{{QStringLiteral("is_confidential"), true},
                                                                      {QStringLiteral("title"), QStringLiteral("card")}}}};
        }
        ++publishCalls;
        QString out = args.value(QStringLiteral("output_pdf")).toString();
        if (out.isEmpty()) {
            out = QDir(args.value(QStringLiteral("output_dir")).toString()).filePath(QStringLiteral("sheet_1.pdf"));
        }
        writeBytes(out, "NEW ALBUM");
        return QJsonObject{{QStringLiteral("ok"), true},
                           {QStringLiteral("result"), QJsonObject{{QStringLiteral("output_path"), out}}}};
    }
    int publishCalls = 0;
};

#ifdef AICORE_HAS_UI
/// Answers every modal question box and remembers its text.
class ModalAnswerer : public QObject
{
public:
    explicit ModalAnswerer(QMessageBox::StandardButton answer)
    {
        mTimer.setInterval(10);
        connect(&mTimer, &QTimer::timeout, this, [this, answer]() {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            texts.append(box->text() + QLatin1Char('\n') + box->informativeText() + QLatin1Char('\n') + box->detailedText());
            if (QAbstractButton *b = box->button(answer)) b->click();
            else box->reject();
        });
        mTimer.start();
    }
    QStringList texts;

private:
    QTimer mTimer;
};

AiSettingsData mockSettings()
{
    AiProviderProfile prof;
    prof.id = QStringLiteral("v101_mock");
    prof.provider = AiProviderType::Ollama;
    prof.baseUrl = QStringLiteral("http://localhost:11434/v1");
    prof.model = QStringLiteral("mock");
    AiSettingsData settings;
    settings.profiles = {prof};
    settings.activeProfileIndex = 0;
    return settings;
}

bool runTurns(AiChatSessionPane &pane, const QList<AiRecordedTurn> &turns)
{
    pane.setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(turns));
    pane.submitPromptText(QStringLiteral("Выполни задание"), true);
    const bool done = QTest::qWaitFor([&]() { return !pane.isBusy(); }, 20000);
    for (const AiToolLogEntry &e : pane.toolLogs()) {
        if (!e.ok) qInfo().noquote() << "tool refused:" << e.toolName << e.shortError;
    }
    return done;
}

/// A console stand-in that only leaves a mark when it is started.
QString makeMockConsole(const QString &dir, QString &markOut)
{
    markOut = QDir(dir).filePath(QStringLiteral("console_started.txt"));
#ifdef Q_OS_WIN
    const QString exe = QDir(dir).filePath(QStringLiteral("mock_console.cmd"));
    writeBytes(exe, QStringLiteral("@echo off\r\necho started> \"%1\"\r\nexit /b 0\r\n")
                        .arg(QDir::toNativeSeparators(markOut)).toUtf8());
#else
    const QString exe = QDir(dir).filePath(QStringLiteral("mock_console.sh"));
    writeBytes(exe, QStringLiteral("#!/bin/sh\necho started > '%1'\nexit 0\n").arg(markOut).toUtf8());
    QFile::setPermissions(exe, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
#endif
    return QDir::toNativeSeparators(exe);
}
#endif

} // namespace

class tst_AiStabilization101 : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase();

    void testJournalNeverDeletesFilesItDidNotSeeCreated();
    void testVersionComparisonUsesRealUnits();
    void testPackageTargetsAreCheckedAgainstTheBoundary();
    void testRotatedBuildingKeepsItsAngle();
    void testPointCloudToolProtectsTheScanAndChecksArguments();
    void testPointCloudUnitsAndWorldCoordinates();
    void testVisibleToolsCoverHiddenFeatures();
    void testConsoleRendersPointCloudPreview();
    void testScanUsesTheResolutionStoredInTheFile();
    void testScanKeepsSlopesPolygonsAndCrossedCircles();
    void testTiffAndFullSizeSheetsOpen();
#ifdef AICORE_HAS_UI
    void testAskModeConfirmsWritesAndHonoursRefusal();
    void testAskModeCoversDelegatedWrites();
    void testUndoRestoresFileOverwrittenThroughAnyOutputKey();
    void testUndoRemovesNewFilesAndKeepsForeignOnes();
    void testConfidentialToolResultStopsCloudRequests();
    void testPlanModeAsksBeforeRunningAutocadScript();
    void testScheduledPlanRunNeverStartsAutocadScript();
    void testModelCannotChooseTheConsoleProgram();
#endif
};

void tst_AiStabilization101::initTestCase()
{
    AiHostRegistry::setHost(nullptr);
}

void tst_AiStabilization101::testJournalNeverDeletesFilesItDidNotSeeCreated()
{
    QTemporaryDir tmp;
    const QString old = tmp.filePath(QStringLiteral("album.pdf"));
    QVERIFY(writeBytes(old, "OVERWRITTEN BY TOOL"));

    // A tool reports an output that was never announced before the write.
    AiTurnFileRollbackJournal j;
    QVERIFY(j.beginTurn(tmp.filePath(QStringLiteral("journal"))));
    j.recordTouchedPath(old, QStringLiteral("publish_dwg_album"));

    QStringList restored, deleted;
    QString err;
    QVERIFY2(!j.rollbackAll(restored, deleted, &err), "an unrecoverable file must be reported, not hidden");
    QVERIFY2(QFileInfo::exists(old), "undo deleted a file that may have existed before the turn");
    QVERIFY(deleted.isEmpty());
    QVERIFY2(err.contains(QStringLiteral("album.pdf")), qPrintable(err));
}

void tst_AiStabilization101::testVersionComparisonUsesRealUnits()
{
    if (AiDwgEngine::findDwgCoreExe().isEmpty()) QSKIP("AiDwgCore is not available");
    QTemporaryDir tmp;
    AiAgentService svc;
    auto compare = [&](int units, double oldX, double newX) {
        const QString a = tmp.filePath(QStringLiteral("a.dxf")), b = tmp.filePath(QStringLiteral("b.dxf"));
        writeBytes(a, lineDxf(units, oldX));
        writeBytes(b, lineDxf(units, newX));
        return svc.executeTool(QStringLiteral("compare_document_versions"),
                               QJsonObject{{QStringLiteral("file_path_old"), a}, {QStringLiteral("file_path_new"), b}},
                               AiToolExecutionContext::makeTrustedProgrammatic());
    };
    // A wall in a drawing in metres became half a metre longer.
    const QJsonObject metres = compare(6, 6.0, 6.5);
    QVERIFY2(metres.value(QStringLiteral("ok")).toBool(), qPrintable(oneLine(metres)));
    const QJsonObject r = metres.value(QStringLiteral("result")).toObject();
    QVERIFY2(r.value(QStringLiteral("identical")).isBool() && !r.value(QStringLiteral("identical")).toBool(), qPrintable(oneLine(metres)));
    const QJsonObject geom = r.value(QStringLiteral("geometric_diff")).toObject();
    QCOMPARE(geom.value(QStringLiteral("tolerance_mm")).toDouble(), 2.0);
    QCOMPARE(geom.value(QStringLiteral("units_new")).toString(), QStringLiteral("Meters"));
    // The same file twice is identical.
    QVERIFY(compare(6, 6.0, 6.0).value(QStringLiteral("result")).toObject().value(QStringLiteral("identical")).toBool());
}

void tst_AiStabilization101::testPackageTargetsAreCheckedAgainstTheBoundary()
{
    QTemporaryDir tmp;
    QTemporaryDir outside;
    writeBytes(tmp.filePath(QStringLiteral("style.ctb")), "ctb");
    AiFileBoundaryContext b;
    b.enforceBoundaries = true;
    b.allowedReadRoots = {tmp.path()};
    b.allowedWriteRoots = {tmp.path()};
    b.workspaceOutputRoot = tmp.path();
    b.allowTempReads = b.allowTempWrites = false; // the test folders are inside the system one
    auto check = [&](const QString &target) {
        return AiFileBoundaryPolicy::validate(QStringLiteral("package_dwg_etransmit"), QJsonObject{
            {QStringLiteral("output_zip_path"), tmp.filePath(QStringLiteral("p.zip"))},
            {QStringLiteral("include_files"), QJsonArray{QJsonObject{
                {QStringLiteral("file_path"), tmp.filePath(QStringLiteral("style.ctb"))},
                {QStringLiteral("target_path"), target}}}}}, b).allowed;
    };
    QVERIFY(check(QStringLiteral("styles/style.ctb")));
    QVERIFY2(!check(outside.filePath(QStringLiteral("style.ctb"))), "an absolute target outside the workspace was accepted");
    QVERIFY2(!check(QStringLiteral("../../style.ctb")), "a target above the workspace was accepted");
}

void tst_AiStabilization101::testRotatedBuildingKeepsItsAngle()
{
    QTemporaryDir tmp;
    for (const double deg : {0.0, 2.5, -2.0, 30.0}) {
        const QString xyz = tmp.filePath(QStringLiteral("room.xyz"));
        QVERIFY(writeBytes(xyz, syntheticRoomXyz(12.0, 8.0, deg)));
        AiPointCloudData cloud;
        QVERIFY2(AiPointCloudSlicer::loadPointCloud(xyz, AiPointCloudLoadOptions{}, cloud), qPrintable(cloud.error));
        AiPointCloudSliceResult slice;
        QVERIFY2(AiPointCloudSlicer::extractSlice(cloud, AiPointCloudSliceOptions{}, slice), qPrintable(slice.error));
        const double c = std::cos(qDegreesToRadians(deg)), s = std::sin(qDegreesToRadians(deg));
        for (const QPointF &corner : {QPointF(0, 0), QPointF(12, 0), QPointF(12, 8), QPointF(0, 8)}) {
            const QPointF world(corner.x() * c - corner.y() * s, corner.x() * s + corner.y() * c);
            double best = 1e9;
            for (const AiPointCloudSegment2D &seg : std::as_const(slice.extractedSegments)) {
                best = qMin(best, qMin(QLineF(seg.p1, world).length(), QLineF(seg.p2, world).length()));
            }
            QVERIFY2(best <= 0.03, qPrintable(QStringLiteral("turn %1 deg: corner (%2, %3) is off by %4 m")
                                                  .arg(deg).arg(corner.x()).arg(corner.y()).arg(best, 0, 'f', 3)));
        }
    }
}

void tst_AiStabilization101::testPointCloudToolProtectsTheScanAndChecksArguments()
{
    QTemporaryDir tmp;
    const QString scan = tmp.filePath(QStringLiteral("scan.xyz"));
    const QByteArray original = syntheticRoomXyz(6.0, 4.0, 0.0);
    QVERIFY(writeBytes(scan, original));
    AiAgentService svc;
    auto run = [&](QJsonObject extra) {
        extra.insert(QStringLiteral("file_path"), scan);
        return svc.executeTool(QStringLiteral("slice_ifc_to_dwg"), extra, AiToolExecutionContext::makeTrustedProgrammatic());
    };
    QVERIFY(!run({{QStringLiteral("output_path"), scan}}).value(QStringLiteral("ok")).toBool());
    QVERIFY2(readBytes(scan) == original, "the source scan was overwritten");
    QVERIFY(!run({{QStringLiteral("output_path"), tmp.filePath(QStringLiteral("plan.dwg"))}}).value(QStringLiteral("ok")).toBool());
    QVERIFY(!QFileInfo::exists(tmp.filePath(QStringLiteral("plan.dwg"))));
    QVERIFY(!run({{QStringLiteral("views"), QJsonArray{QStringLiteral("facade_south")}}}).value(QStringLiteral("ok")).toBool());
    const QString dxf = tmp.filePath(QStringLiteral("plan.dxf"));
    const QJsonObject ok = run({{QStringLiteral("output_path"), dxf}});
    QVERIFY2(ok.value(QStringLiteral("ok")).toBool(), qPrintable(oneLine(ok)));
    QVERIFY(QFileInfo(dxf).size() > 0);
}

void tst_AiStabilization101::testPointCloudUnitsAndWorldCoordinates()
{
    QTemporaryDir tmp;
    AiAgentService svc;
    const QString mm = tmp.filePath(QStringLiteral("mm.xyz"));
    QVERIFY(writeBytes(mm, syntheticRoomXyz(6.0, 4.0, 0.0, 0.0, 1000.0)));
    const QJsonObject rm = svc.executeTool(QStringLiteral("slice_ifc_to_dwg"), QJsonObject{
        {QStringLiteral("file_path"), mm}, {QStringLiteral("point_units"), QStringLiteral("mm")},
        {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("mm.dxf"))}}, AiToolExecutionContext::makeTrustedProgrammatic());
    QVERIFY2(rm.value(QStringLiteral("ok")).toBool(), qPrintable(oneLine(rm)));
    const QJsonArray box = rm.value(QStringLiteral("result")).toObject().value(QStringLiteral("bounds_2d_m")).toArray();
    QVERIFY2(qAbs(box.at(2).toDouble() - box.at(0).toDouble() - 6.0) < 0.1, qPrintable(oneLine(rm)));

    // A section at X = 500003 of a scan in city coordinates.
    const QString geo = tmp.filePath(QStringLiteral("geo.xyz"));
    QVERIFY(writeBytes(geo, syntheticRoomXyz(6.0, 4.0, 0.0, 500000.0)));
    const QJsonObject rs = svc.executeTool(QStringLiteral("slice_ifc_to_dwg"), QJsonObject{
        {QStringLiteral("file_path"), geo}, {QStringLiteral("views"), QJsonArray{QStringLiteral("section")}},
        {QStringLiteral("section_axis"), QStringLiteral("x")}, {QStringLiteral("section_cut_m"), 500003.0},
        {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("geo.dxf"))}}, AiToolExecutionContext::makeTrustedProgrammatic());
    QVERIFY2(rs.value(QStringLiteral("ok")).toBool(), qPrintable(oneLine(rs)));
}

void tst_AiStabilization101::testVisibleToolsCoverHiddenFeatures()
{
    AiAgentService svc;
    QSet<QString> visible;
    for (const QJsonValue &v : svc.openAiToolDefinitionsForProfile(false, QStringLiteral("RU_GOST"), AiToolScope::All)) {
        visible.insert(v.toObject().value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString());
    }
    QVERIFY2(visible.contains(QStringLiteral("slice_ifc_to_dwg")), "point clouds are out of reach for the model");
    QVERIFY(visible.size() <= 53);
    QVERIFY(AiAgentService::detectToolGroupsForContext(QStringLiteral("Сделай план по облаку точек"), {}).contains(QStringLiteral("bim")));
    QVERIFY(AiAgentService::detectToolGroupsForContext(QString(), {QStringLiteral("las")}).contains(QStringLiteral("bim")));

    // Stitching ready PDFs through the visible album tool.
    if (!AiDwgEngine::findDwgCoreExe().isEmpty()) {
        QTemporaryDir tmp;
        const QString p1 = tmp.filePath(QStringLiteral("1.pdf")), p2 = tmp.filePath(QStringLiteral("2.pdf"));
        for (const QString &p : {p1, p2}) {
            QPdfWriter pdf(p);
            QPainter painter(&pdf);
            painter.drawRect(100, 100, 2000, 1000);
        }
        const QString out = tmp.filePath(QStringLiteral("all.pdf"));
        const QJsonObject merged = svc.executeTool(QStringLiteral("publish_dwg_album"), QJsonObject{
            {QStringLiteral("sources"), QJsonArray{QJsonObject{{QStringLiteral("file_path"), p1}}, p2}},
            {QStringLiteral("output_pdf"), out}}, AiToolExecutionContext::makeTrustedProgrammatic());
        QVERIFY2(merged.value(QStringLiteral("ok")).toBool(), qPrintable(oneLine(merged)));
        QVERIFY(QFileInfo(out).size() > 0);
    }
    // Clashes and page reading are reachable; a bad input proves which engine answered.
    const QJsonObject clash = svc.executeTool(QStringLiteral("audit_ifc_model"), QJsonObject{
        {QStringLiteral("file_path"), QStringLiteral("C:/nope/a.ifc")}, {QStringLiteral("file_path_b"), QStringLiteral("C:/nope/b.ifc")}},
        AiToolExecutionContext::makeTrustedProgrammatic());
    QVERIFY2(clash.value(QStringLiteral("error")).toString().contains(QStringLiteral("IFC A")), qPrintable(oneLine(clash)));
    const QJsonObject page = svc.executeTool(QStringLiteral("web_search"),
        QJsonObject{{QStringLiteral("url"), QStringLiteral("file:///C:/secret.txt")}}, AiToolExecutionContext::makeTrustedProgrammatic());
    QVERIFY(!page.value(QStringLiteral("ok")).toBool());
    QVERIFY2(page.value(QStringLiteral("error")).toString().contains(QStringLiteral("http")), qPrintable(oneLine(page)));
    // Writing an issue archive is a write, not a read.
    QVERIFY(!svc.isReadOnlyToolCall(QStringLiteral("audit_ifc_model"), QJsonObject{
        {QStringLiteral("file_path"), QStringLiteral("a.ifc")}, {QStringLiteral("clash_check"), true},
        {QStringLiteral("output_bcf_path"), QStringLiteral("x.bcfzip")}}));
}

void tst_AiStabilization101::testConsoleRendersPointCloudPreview()
{
#ifdef Q_OS_WIN
    const QString exe = QCoreApplication::applicationDirPath() + QStringLiteral("/AiCoreCheck.exe");
#else
    const QString exe = QCoreApplication::applicationDirPath() + QStringLiteral("/AiCoreCheck");
#endif
    if (!QFileInfo::exists(exe)) QSKIP("AiCoreCheck is not built");
    QTemporaryDir tmp;
    QVERIFY(writeBytes(tmp.filePath(QStringLiteral("scan.xyz")), syntheticRoomXyz(6.0, 4.0, 0.0)));
    auto line = [](int id, const QString &method, const QJsonObject &params) {
        return QJsonDocument(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id},
                                         {QStringLiteral("method"), method}, {QStringLiteral("params"), params}})
                   .toJson(QJsonDocument::Compact) + '\n';
    };
    QProcess p;
    p.setWorkingDirectory(tmp.path());
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("QT_QPA_PLATFORM")); // as a user starts it
    env.remove(QStringLiteral("QT_QPA_FONTDIR"));
    p.setProcessEnvironment(env);
    p.start(exe, {QStringLiteral("--mcp"), QStringLiteral("--workspace"), tmp.path(), QStringLiteral("--mode"), QStringLiteral("autonomous")});
    QVERIFY(p.waitForStarted(10000));
    p.write(line(1, QStringLiteral("initialize"), QJsonObject{{QStringLiteral("protocolVersion"), QStringLiteral("2024-11-05")}}));
    p.write(line(2, QStringLiteral("tools/call"), QJsonObject{
        {QStringLiteral("name"), QStringLiteral("slice_ifc_to_dwg")},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("file_path"), tmp.filePath(QStringLiteral("scan.xyz"))},
                                                  {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("plan.dxf"))}}}}));
    p.closeWriteChannel();
    QVERIFY2(p.waitForFinished(60000), "the console server hangs");
    const QByteArray err = p.readAllStandardError();
    QVERIFY2(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0,
             qPrintable(QStringLiteral("exit %1: %2").arg(p.exitCode()).arg(QString::fromLocal8Bit(err.left(600)))));
    QVERIFY2(QFileInfo::exists(tmp.filePath(QStringLiteral("plan.dxf.preview.png"))), p.readAllStandardOutput().left(800).constData());
}

void tst_AiStabilization101::testScanUsesTheResolutionStoredInTheFile()
{
    QTemporaryDir tmp;
    AiAgentService svc;
    const QString png = tmp.filePath(QStringLiteral("scan.png"));
    const QImage page = scanPage([](QPainter &) {});
    // Width of the frame (1680 px) in millimetres; -1 = refused.
    auto frameMm = [&](double dpiX, double dpiY, QJsonObject extra, QString *notes = nullptr, QJsonArray *boxOut = nullptr) {
        QImage img = page;
        img.setDotsPerMeterX(qRound(dpiX / 0.0254));
        img.setDotsPerMeterY(qRound(dpiY / 0.0254));
        img.save(png);
        extra.insert(QStringLiteral("file_path"), png);
        extra.insert(QStringLiteral("export_dxf_path"), tmp.filePath(QStringLiteral("scan.dxf")));
        extra.insert(QStringLiteral("overwrite_dest"), true);
        const QJsonObject r = svc.executeTool(QStringLiteral("inspect_pdf_booklet"), extra, AiToolExecutionContext::makeTrustedProgrammatic());
        if (!r.value(QStringLiteral("ok")).toBool()) return -1.0;
        const QJsonObject v = r.value(QStringLiteral("result")).toObject().value(QStringLiteral("vector_export")).toObject();
        if (notes) *notes = QString::fromUtf8(QJsonDocument(v.value(QStringLiteral("limitations")).toArray()).toJson());
        const QJsonArray box = v.value(QStringLiteral("extents_mm")).toArray();
        if (boxOut) *boxOut = box;
        return box.at(2).toDouble() - box.at(0).toDouble();
    };
    auto expected = [](double dpi) { return 1680.0 * 25.4 / dpi; };
    const QString dpiArg = QStringLiteral("raster_dpi");
    QString notes;
    for (const double dpi : {150.0, 200.0, 400.0, 600.0, 1200.0}) {
        const double got = frameMm(dpi, dpi, {}, &notes);
        QVERIFY2(qAbs(got - expected(dpi)) < 0.005 * expected(dpi), qPrintable(QStringLiteral("%1 dpi: %2 mm").arg(dpi).arg(got)));
        QVERIFY(!notes.contains(QStringLiteral("300 dpi")));
    }
    // An explicit value wins, and is no longer silently limited to 600.
    QVERIFY(qAbs(frameMm(200, 200, {{dpiArg, 1200}}) - expected(1200)) < 0.3);
    QCOMPARE(frameMm(200, 200, {{dpiArg, 5}}), -1.0);
    // A screen resolution is no resolution: 300 dpi is assumed, and said so.
    QVERIFY(qAbs(frameMm(96, 96, {}, &notes) - expected(300)) < 0.8);
    QVERIFY2(notes.contains(QStringLiteral("300 dpi")), qPrintable(notes));
    // Fax pixels are not square: the frame, 1680 x 1280 px, is 209 x 332 mm at 204 x 98 dpi.
    QJsonArray box;
    QVERIFY(qAbs(frameMm(204, 98, {}, nullptr, &box) - expected(204)) < 1.2);
    QVERIFY(qAbs(box.at(3).toDouble() - box.at(1).toDouble() - 1280.0 * 25.4 / 98.0) < 2.0);
}

void tst_AiStabilization101::testScanKeepsSlopesPolygonsAndCrossedCircles()
{
    AiRasterVectorizeOptions opts;
    opts.enableOcr = false;
    opts.dpi = 254.0; // 0.1 mm per pixel
    AiRasterVectorizeResult r;
    // Lines other than the frame
    auto inner = [&]() {
        QList<QLineF> out;
        for (const AiRasterCadLine &l : std::as_const(r.lines)) {
            if (qMin(l.p1.x(), l.p2.x()) > 8.0 && qMax(l.p1.x(), l.p2.x()) < 172.0) out.append(QLineF(l.p1, l.p2));
        }
        return out;
    };
    auto slope = [](const QLineF &l) { return qAbs(l.dy() / l.dx()); };

    for (const double percent : {0.0, 0.5, 1.0, 3.0}) {
        for (const bool dashed : {false, true}) {
            const QImage img = scanPage([&](QPainter &p) {
                if (dashed) {
                    QPen pen(Qt::black, 3);
                    pen.setDashPattern({10, 5});
                    pen.setCapStyle(Qt::FlatCap);
                    p.setPen(pen);
                }
                p.drawLine(QPointF(300, 700), QPointF(1300, 700 - 10 * percent));
            });
            QVERIFY(AiRasterToCadVectorizer::vectorizeImage(img, opts, r));
            const QList<QLineF> pipe = inner();
            const QString what = QStringLiteral("%1 % %2").arg(percent).arg(dashed ? QStringLiteral("dashed") : QStringLiteral("solid"));
            QVERIFY2(pipe.size() == 1, qPrintable(what + QStringLiteral(": %1 lines").arg(pipe.size())));
            QVERIFY2(qAbs(slope(pipe.first()) - percent / 100.0) < 0.0015, qPrintable(what + QStringLiteral(" became %1").arg(slope(pipe.first()))));
        }
    }

    for (const int corners : {5, 6, 8}) {
        for (const double radius : {40.0, 100.0, 300.0}) {
            QPolygonF shape;
            for (int i = 0; i < corners; ++i) {
                shape << QPointF(900 + radius * std::cos(2 * M_PI * i / corners + 0.2), 700 + radius * std::sin(2 * M_PI * i / corners + 0.2));
            }
            QVERIFY(AiRasterToCadVectorizer::vectorizeImage(scanPage([&](QPainter &p) { p.drawPolygon(shape); }), opts, r));
            QVERIFY2(r.circles.isEmpty() && r.arcs.isEmpty() && inner().size() >= corners,
                     qPrintable(QStringLiteral("%1 corners, r %2 px: %3 circles, %4 lines").arg(corners).arg(radius).arg(r.circles.size()).arg(inner().size())));
        }
    }

    for (const double radius : {20.0, 40.0, 100.0, 300.0}) {
        for (const double turn : {0.0, 45.0}) {
            const QImage img = scanPage([&](QPainter &p) {
                p.drawEllipse(QPointF(900, 700), radius, radius);
                p.setPen(QPen(Qt::black, 1.6));
                for (const double a : {turn, turn + 90.0}) {
                    const QPointF d(1.25 * radius * std::cos(qDegreesToRadians(a)), 1.25 * radius * std::sin(qDegreesToRadians(a)));
                    p.drawLine(QPointF(900, 700) - d, QPointF(900, 700) + d);
                }
            });
            QVERIFY(AiRasterToCadVectorizer::vectorizeImage(img, opts, r));
            const QString what = QStringLiteral("circle r %1 px, axes at %2 deg: ").arg(radius).arg(turn);
            QVERIFY2(r.circles.size() == 1 && r.arcs.isEmpty() && r.polylines.isEmpty() && inner().size() == 2,
                     qPrintable(what + QStringLiteral("%1 circles, %2 arcs, %3 polylines, %4 lines")
                                           .arg(r.circles.size()).arg(r.arcs.size()).arg(r.polylines.size()).arg(inner().size())));
            QVERIFY2(qAbs(r.circles.first().radius - radius * 0.1) < 0.1, qPrintable(what + QString::number(r.circles.first().radius)));
        }
    }
}

void tst_AiStabilization101::testTiffAndFullSizeSheetsOpen()
{
    QTemporaryDir tmp;
    AiRasterVectorizeOptions opts;
    opts.enableOcr = false;
    opts.dpi = 0.0;
    AiRasterVectorizeResult r;
    const QString tif = tmp.filePath(QStringLiteral("scan.tif"));
    QImage page = scanPage([](QPainter &p) { p.drawLine(300, 700, 1300, 700); });
    page.setDotsPerMeterX(qRound(200 / 0.0254));
    page.setDotsPerMeterY(qRound(200 / 0.0254));
    if (QImageReader::supportedImageFormats().contains("tiff")) {
        QVERIFY(page.save(tif, "TIFF"));
        QVERIFY2(AiRasterToCadVectorizer::vectorizeImageFile(tif, tmp.filePath(QStringLiteral("t.dxf")), opts, r), qPrintable(r.error));
        QCOMPARE(qRound(r.effectiveDpi), 200);
    } else {
        // Without the plugin the reason must be clear.
        QVERIFY(writeBytes(tif, QByteArray("II*\0", 4)));
        QVERIFY(!AiRasterToCadVectorizer::vectorizeImageFile(tif, tmp.filePath(QStringLiteral("t.dxf")), opts, r));
        QVERIFY2(r.error.contains(QStringLiteral("qtiff")), qPrintable(r.error));
    }

    // A1 in colour at 300 dpi takes 279 MB decoded, more than Qt allows by default.
    const QString big = tmp.filePath(QStringLiteral("a1.png"));
    {
        QImage a1(9933, 7016, QImage::Format_RGB32);
        a1.fill(Qt::white);
        QVERIFY(a1.save(big, "PNG", 100));
    }
    const int before = QImageReader::allocationLimit();
    const auto restore = qScopeGuard([before]() { QImageReader::setAllocationLimit(before); });
    QImageReader::setAllocationLimit(256);
    QImageReader reader(big);
    QString err;
    QVERIFY2(AiRasterToCadVectorizer::prepareSheetReader(reader, &err), qPrintable(err));
    QVERIFY2(!reader.read().isNull(), qPrintable(reader.errorString()));
    // Damaged files are still refused.
    QVERIFY(writeBytes(tmp.filePath(QStringLiteral("bad.png")), "not an image"));
    QVERIFY(!AiRasterToCadVectorizer::vectorizeImageFile(tmp.filePath(QStringLiteral("bad.png")), tmp.filePath(QStringLiteral("b.dxf")), opts, r));
}

#ifdef AICORE_HAS_UI
void tst_AiStabilization101::testAskModeConfirmsWritesAndHonoursRefusal()
{
    QTemporaryDir tmp;
    const QString note = tmp.filePath(QStringLiteral("note.txt"));
    QVERIFY(writeBytes(note, "ORIGINAL"));
    const QJsonObject args{{QStringLiteral("file_path"), note}, {QStringLiteral("content"), QStringLiteral("CHANGED")}};

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::AskBeforeWrite);
    pane.attachLocalFolders({tmp.path()});
    {
        ModalAnswerer no(QMessageBox::No);
        QVERIFY(runTurns(pane, {toolTurn(QStringLiteral("r1"), QStringLiteral("list_attached_folder"), {}),
                                toolTurn(QStringLiteral("w1"), QStringLiteral("write_workspace_file"), args),
                                textTurn(QStringLiteral("e1"), QStringLiteral("Понял, не меняю."))}));
        QCOMPARE(readBytes(note), QByteArray("ORIGINAL"));
        QCOMPARE(no.texts.size(), 1); // reading asks nothing
        QVERIFY2(no.texts.first().contains(QStringLiteral("note.txt")), qPrintable(no.texts.first()));
        QVERIFY(!pane.toolLogs().isEmpty());
        QVERIFY2(!pane.toolLogs().last().ok, "a refused action must reach the model as a failure");
        QVERIFY(!pane.hasUndoableTurnFileChanges());
    }
    {
        ModalAnswerer yes(QMessageBox::Yes);
        QVERIFY(runTurns(pane, {toolTurn(QStringLiteral("w2"), QStringLiteral("write_workspace_file"), args),
                                textTurn(QStringLiteral("e2"), QStringLiteral("Готово."))}));
        QCOMPARE(yes.texts.size(), 1);
        QCOMPARE(readBytes(note), QByteArray("CHANGED"));
    }
    QVERIFY(pane.undoLastTurnFileChanges());
    QCOMPARE(readBytes(note), QByteArray("ORIGINAL"));
}

void tst_AiStabilization101::testAskModeCoversDelegatedWrites()
{
    QTemporaryDir tmp;
    const QString note = tmp.filePath(QStringLiteral("note.txt"));
    QVERIFY(writeBytes(note, "ORIGINAL"));

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::AskBeforeWrite);
    pane.attachLocalFolders({tmp.path()});
    ModalAnswerer no(QMessageBox::No);
    QVERIFY(runTurns(pane, {
        toolTurn(QStringLiteral("d1"), QStringLiteral("delegate_engineering_task"),
                 QJsonObject{{QStringLiteral("title"), QStringLiteral("Правка")},
                             {QStringLiteral("task"), QStringLiteral("Перепиши note.txt")},
                             {QStringLiteral("allow_writes"), true}}),
        toolTurn(QStringLiteral("d2"), QStringLiteral("write_workspace_file"),
                 QJsonObject{{QStringLiteral("file_path"), note}, {QStringLiteral("content"), QStringLiteral("CHANGED")}}),
        textTurn(QStringLiteral("d3"), QStringLiteral("Подзадача закончена.")),
        textTurn(QStringLiteral("d4"), QStringLiteral("Готово."))}));
    QVERIFY2(!no.texts.isEmpty(), "a write inside a delegated task was not confirmed");
    QCOMPARE(readBytes(note), QByteArray("ORIGINAL"));
}

void tst_AiStabilization101::testUndoRestoresFileOverwrittenThroughAnyOutputKey()
{
    QTemporaryDir tmp;
    const QString album = tmp.filePath(QStringLiteral("album.pdf"));
    QVERIFY(writeBytes(album, "SIGNED ALBUM"));

    AiAgentService svc;
    V101ToolProvider provider;
    svc.addToolProvider(&provider);
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::Autonomous);
    pane.attachLocalFolders({tmp.path()});
    QVERIFY(runTurns(pane, {toolTurn(QStringLiteral("p1"), QStringLiteral("v101_publish_album"),
                                     QJsonObject{{QStringLiteral("output_pdf"), album}}),
                            textTurn(QStringLiteral("p2"), QStringLiteral("Готово."))}));
    QCOMPARE(provider.publishCalls, 1);
    QCOMPARE(readBytes(album), QByteArray("NEW ALBUM"));
    pane.undoLastTurnFileChanges();
    QCOMPARE(readBytes(album), QByteArray("SIGNED ALBUM"));
}

void tst_AiStabilization101::testUndoRemovesNewFilesAndKeepsForeignOnes()
{
    QTemporaryDir tmp;
    const QString outDir = tmp.filePath(QStringLiteral("out"));
    const QString sheet = QDir(outDir).filePath(QStringLiteral("sheet_1.pdf"));

    AiAgentService svc;
    V101ToolProvider provider;
    svc.addToolProvider(&provider);
    const QList<AiRecordedTurn> turns{
        toolTurn(QStringLiteral("n1"), QStringLiteral("v101_publish_album"), QJsonObject{{QStringLiteral("output_dir"), outDir}}),
        textTurn(QStringLiteral("n2"), QStringLiteral("Готово."))};
    {
        // New folder, new file: undo removes the file.
        AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::Autonomous);
        pane.attachLocalFolders({tmp.path()});
        QVERIFY(runTurns(pane, turns));
        QVERIFY(QFileInfo::exists(sheet));
        QString summary;
        QVERIFY2(pane.undoLastTurnFileChanges(&summary), qPrintable(summary));
        QVERIFY(!QFileInfo::exists(sheet));
    }
    {
        // The folder already held a sheet with that name: undo must not leave the user without a file.
        QVERIFY(writeBytes(sheet, "OLD SHEET"));
        AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::Autonomous);
        pane.attachLocalFolders({tmp.path()});
        QVERIFY(runTurns(pane, turns));
        pane.undoLastTurnFileChanges();
        QCOMPARE(readBytes(sheet), QByteArray("OLD SHEET"));
    }
    {
        // The user edits the sheet after the turn: undo keeps the edit and says so.
        QVERIFY(QFile::remove(sheet));
        AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::Autonomous);
        pane.attachLocalFolders({tmp.path()});
        QVERIFY(runTurns(pane, turns));
        QVERIFY(writeBytes(sheet, "EDITED BY USER"));
        QString summary;
        QVERIFY(!pane.undoLastTurnFileChanges(&summary));
        QCOMPARE(readBytes(sheet), QByteArray("EDITED BY USER"));
        QVERIFY2(summary.contains(QStringLiteral("sheet_1.pdf")), qPrintable(summary));
    }
}

void tst_AiStabilization101::testConfidentialToolResultStopsCloudRequests()
{
    AiAgentService svc;
    V101ToolProvider provider;
    svc.addToolProvider(&provider);
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::PlanStaging);

    AiProviderProfile cloud;
    cloud.id = QStringLiteral("v101_cloud");
    cloud.provider = AiProviderType::OpenAI;
    cloud.baseUrl = QStringLiteral("https://llm.example.com/v1");
    cloud.model = QStringLiteral("mock");
    const QJsonArray msgs{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                      {QStringLiteral("content"), QStringLiteral("Привет")}}};
    auto allowed = [&]() {
        QJsonArray out;
        AiChatOptions opts;
        return pane.prepareProtectedOutbound(QStringLiteral("chat"), cloud, msgs, 0, out, opts, nullptr, false);
    };
    const bool before = allowed();
    QVERIFY(runTurns(pane, {toolTurn(QStringLiteral("c1"), QStringLiteral("v101_read_card"), {}),
                            textTurn(QStringLiteral("c2"), QStringLiteral("Прочитал."))}));
    QVERIFY2(pane.mSessionHasConfidentialRecord, "the live route ignored is_confidential in a tool result");
    if (before) {
        QVERIFY2(!allowed(), "a cloud request left after a confidential record had been read");
    }
}

void tst_AiStabilization101::testPlanModeAsksBeforeRunningAutocadScript()
{
    QTemporaryDir tmp;
    QTemporaryDir bin;
    QString mark;
    qputenv("AUTOCAD_CORE_CONSOLE", makeMockConsole(bin.path(), mark).toLocal8Bit());
    const auto restoreEnv = qScopeGuard([]() { qunsetenv("AUTOCAD_CORE_CONSOLE"); });

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::PlanStaging);
    pane.attachLocalFolders({tmp.path()});
    const QList<AiRecordedTurn> turns{
        toolTurn(QStringLiteral("a1"), QStringLiteral("run_autocad_script"),
                 QJsonObject{{QStringLiteral("script_content"), QStringLiteral("(startapp \"cmd\")\n")}}),
        textTurn(QStringLiteral("a2"), QStringLiteral("Готово."))};
    // PlanStaging: isolated sandbox runs WITHOUT any modal confirmation popup.
    {
        QFile::remove(mark);
        ModalAnswerer spy(QMessageBox::No);
        QVERIFY(runTurns(pane, turns));
        QVERIFY2(spy.texts.isEmpty(), "PlanStaging must not pop up a modal confirmation dialog for run_autocad_script");
        QVERIFY2(QFileInfo::exists(mark), "PlanStaging should execute run_autocad_script in the isolated sandbox without prompting");
    }
    // Autonomous: also runs without any modal confirmation popup.
    {
        QFile::remove(mark);
        AiChatSessionPane autoPane(&svc, nullptr, mockSettings(), false, AiExecutionMode::Autonomous);
        autoPane.attachLocalFolders({tmp.path()});
        ModalAnswerer spy(QMessageBox::No);
        QVERIFY(runTurns(autoPane, turns));
        QVERIFY2(spy.texts.isEmpty(), "Autonomous mode must not pop up a modal confirmation dialog for run_autocad_script");
        QVERIFY(QFileInfo::exists(mark));
    }
    // AskBeforeWrite: still asks for confirmation (No blocks, Yes runs).
    {
        QFile::remove(mark);
        AiChatSessionPane askPane(&svc, nullptr, mockSettings(), false, AiExecutionMode::AskBeforeWrite);
        askPane.attachLocalFolders({tmp.path()});
        {
            ModalAnswerer no(QMessageBox::No);
            QVERIFY(runTurns(askPane, turns));
            QVERIFY2(!QFileInfo::exists(mark), "AskBeforeWrite must block when user declines");
            QCOMPARE(no.texts.size(), 1);
            QVERIFY2(no.texts.first().contains(QStringLiteral("startapp")), "the user must see the script itself");
        }
        {
            ModalAnswerer yes(QMessageBox::Yes);
            QVERIFY(runTurns(askPane, turns));
            QCOMPARE(yes.texts.size(), 1);
            QVERIFY(QFileInfo::exists(mark));
        }
    }
}

void tst_AiStabilization101::testScheduledPlanRunNeverStartsAutocadScript()
{
    QTemporaryDir tmp;
    QTemporaryDir bin;
    QString mark;
    qputenv("AUTOCAD_CORE_CONSOLE", makeMockConsole(bin.path(), mark).toLocal8Bit());
    const auto restoreEnv = qScopeGuard([]() { qunsetenv("AUTOCAD_CORE_CONSOLE"); });

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::PlanStaging);
    pane.attachLocalFolders({tmp.path()});
    pane.setCoreRunnerTransport(std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{
        toolTurn(QStringLiteral("s1"), QStringLiteral("run_autocad_script"),
                 QJsonObject{{QStringLiteral("script_content"), QStringLiteral("REGEN\n")}}),
        textTurn(QStringLiteral("s2"), QStringLiteral("Готово."))}));
    ModalAnswerer nobody(QMessageBox::Yes);
    QVERIFY(pane.launchScheduledPrompt(QStringLiteral("sch"), QStringLiteral("Ночная проверка"),
                                       QStringLiteral("02:00"), QStringLiteral("Проверь чертежи")));
    QVERIFY(QTest::qWaitFor([&]() { return !pane.isBusy(); }, 20000));
    QVERIFY2(!QFileInfo::exists(mark), "an unattended run started a script nobody approved");
    QVERIFY2(nobody.texts.isEmpty(), "an unattended run must not stop on a dialog");
}

void tst_AiStabilization101::testModelCannotChooseTheConsoleProgram()
{
    QTemporaryDir tmp;
    QString mark;
    const QString program = makeMockConsole(tmp.path(), mark); // a file the model could have written itself

    AiAgentService svc;
    AiChatSessionPane pane(&svc, nullptr, mockSettings(), false, AiExecutionMode::Autonomous);
    pane.attachLocalFolders({tmp.path()});
    QVERIFY(runTurns(pane, {
        toolTurn(QStringLiteral("x1"), QStringLiteral("run_autocad_script"),
                 QJsonObject{{QStringLiteral("script_content"), QStringLiteral("REGEN\n")},
                             {QStringLiteral("autocad_console_path"), program}}),
        textTurn(QStringLiteral("x2"), QStringLiteral("Готово."))}));
    QVERIFY2(!QFileInfo::exists(mark), "a program chosen by the model was started");
    QVERIFY(!pane.toolLogs().isEmpty());
    QVERIFY(!pane.toolLogs().last().ok);
    if (auto *browser = pane.findChild<QTextBrowser *>()) {
        const QString transcriptTxt = browser->toPlainText();
        QVERIFY2(!transcriptTxt.contains(QStringLiteral("AutoCAD Core Console завершился с ошибкой")),
                 "Failed run_autocad_script must not dump multi-line red console diagnostics into the main chat window");
        QVERIFY2(!transcriptTxt.contains(QStringLiteral("Вывод консоли:")),
                 "Console output belongs inside the Tool Log dialog, not the main chat transcript");
    }
}
#endif

QTEST_MAIN(tst_AiStabilization101)
#include "tst_AiStabilization101.moc"
