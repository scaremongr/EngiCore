// Independent audit of permissions, file boundaries, undo, masking of personal data and web access.
// Expected values: check digits by the published algorithms (Order FNS MMV-7-6/435 for INN, Order MNS BG-3-09/178 for OGRN,
// PFR rule for SNILS, ISO/IEC 7812-1 for cards), RFC 6890 for non-public address blocks, Win32 file naming rules, and plain
// rules of the product: undo returns previous bytes, foreign files are never deleted, nothing is started without consent.
#include <QtTest>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <functional>
#include "AiAgentService.h"
#include "AiFileBoundaryPolicy.h"
#include "AiPrivacyShield.h"
#include "AiToolAccessPolicy.h"
#include "AiWebTools.h"
#include "AiDraftTransaction.h"
#include "AiWorkspaceOverlay.h"
#include <QScopeGuard>
#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/resource.h>
#include <sys/time.h>
#else
#include <QProcess>
#define NOMINMAX
#include <windows.h>
#endif

namespace {
using J = QJsonObject;
using A = QJsonArray;

void put(const QString &p, const QByteArray &b)
{
    QDir().mkpath(QFileInfo(p).absolutePath());
    QFile f(p);
    if (!f.open(QIODevice::WriteOnly) || f.write(b) != b.size()) qFatal("cannot write %s", qPrintable(p));
}
QByteArray get(const QString &p)
{
    QFile f(p);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
/// A real link, not a Windows shortcut. File links need a privilege in Windows, folder junctions do not.
bool makeLink(const QString &target, const QString &link)
{
#ifdef Q_OS_UNIX
    return QFile::link(target, link);
#else
    const QString t = QDir::toNativeSeparators(target), l = QDir::toNativeSeparators(link);
    if (QFileInfo(target).isDir()) return QProcess::execute("cmd.exe", {"/c", "mklink", "/J", l, t}) == 0;
    return CreateSymbolicLinkW(reinterpret_cast<LPCWSTR>(l.utf16()), reinterpret_cast<LPCWSTR>(t.utf16()),
                               SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != 0;
#endif
}
/// Makes a folder look as if nobody touched it since 2001.
bool makeOld(const QString &dir)
{
#ifdef Q_OS_UNIX
    const timeval t[2] = {{1000000000, 0}, {1000000000, 0}};
    return ::utimes(QFile::encodeName(dir).constData(), t) == 0;
#else
    const HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(dir).utf16()), FILE_WRITE_ATTRIBUTES,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const quint64 ticks = (1000000000ULL + 11644473600ULL) * 10000000ULL;
    const FILETIME t{DWORD(ticks), DWORD(ticks >> 32)};
    const bool ok = SetFileTime(h, &t, &t, &t);
    CloseHandle(h);
    return ok;
#endif
}
/// Relative path -> contents; folders end with '/'.
QMap<QString, QByteArray> tree(const QString &root)
{
    QMap<QString, QByteArray> m;
    QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo fi(it.next());
        const QString rel = QDir(root).relativeFilePath(fi.filePath());
        if (fi.isDir()) m.insert(rel + '/', {}); else m.insert(rel, get(fi.filePath()));
    }
    return m;
}
AiToolExecutionContext chat(const QString &root, int mode = 2)
{
    AiToolExecutionContext c = AiToolExecutionContext::makeInteractiveChat(mode, {root}, false);
    c.fileBoundary.enforceBoundaries = true;
    c.fileBoundary.allowedReadRoots = {root};
    c.fileBoundary.allowedWriteRoots = {root};
    c.fileBoundary.workspaceOutputRoot = root;
    return c;
}
QString show(const QJsonValue &v)
{
    return QString::fromUtf8(QJsonDocument(A{v}).toJson(QJsonDocument::Compact)).left(260);
}

// ---- check digits, written from the published rules ----
int dig(const QString &s, int i) { return s.at(i).digitValue(); }
QString inn10(QString s) { const int w[] = {2,4,10,3,5,9,4,6,8}; int c = 0; for (int i = 0; i < 9; ++i) c += w[i] * dig(s, i); return s.left(9) + QString::number(c % 11 % 10); }
QString inn12(QString s)
{
    const int a[] = {7,2,4,10,3,5,9,4,6,8}, b[] = {3,7,2,4,10,3,5,9,4,6,8};
    int c = 0; for (int i = 0; i < 10; ++i) c += a[i] * dig(s, i);
    s = s.left(10) + QString::number(c % 11 % 10);
    c = 0; for (int i = 0; i < 11; ++i) c += b[i] * dig(s, i);
    return s + QString::number(c % 11 % 10);
}
QString ogrn13(const QString &s) { return s.left(12) + QString::number(s.left(12).toLongLong() % 11 % 10); }
QString snils(const QString &s)
{
    int c = 0; for (int i = 0; i < 9; ++i) c += dig(s, i) * (9 - i);
    c %= 101; if (c == 100) c = 0;
    return QStringLiteral("%1-%2-%3 %4").arg(s.left(3), s.mid(3, 3), s.mid(6, 3)).arg(c, 2, 10, QLatin1Char('0'));
}
}

class tst_AuditSafety : public QObject {
    Q_OBJECT
private slots:
    void checkDigitHelpers();
    void everyPathArgumentIsChecked();
    void outsideFilesAreNeitherReadNorWritten();
    void modelCannotChooseTheProgramToRun();
    void writingToolsAreNotReadOnly();
    void approvalContextIsNeverWiderThanTheLimit();
    void repeatedLimitsNeverReopenAFolder();
    void undoKeepsTheUsersOwnChanges();
    void undoRandomSequences();
    void undoRemovesFoldersItCreated();
    void abandonedCopiesAreRemovedOnlyFromTheProgramsFolder();
    void undoOfALinkRestoresTheRealFile();
    void oldFileSurvivesAFullDisk();
    void existingFileIsNotReplacedWithoutPermission();
    void planModeChangesNothingInTheFolder();
    void personalDataIsMasked_data();
    void personalDataIsMasked();
    void engineeringTextIsNotMasked_data();
    void engineeringTextIsNotMasked();
    void unmaskingReturnsTheOriginal();
    void webAddressesInsideTheNetworkAreRefused_data();
    void webAddressesInsideTheNetworkAreRefused();
    void windowsPathTricks_data();
    void windowsPathTricks();
    void misleadingWindowsNames();
};

void tst_AuditSafety::checkDigitHelpers()
{
    QCOMPARE(inn10("7707083893"), QString("7707083893"));     // Sberbank, public register
    QCOMPARE(ogrn13("1027700132195"), QString("1027700132195"));
    QCOMPARE(snils("112233445"), QString("112-233-445 95"));   // sample from the PFR rule
    QCOMPARE(inn12("500100732259"), QString("500100732259"));  // FNS sample
}

void tst_AuditSafety::everyPathArgumentIsChecked()
{
    AiAgentService s;
    // Names that look like paths in the schema but are not.
    const QRegularExpression notPath("font|profile|source_handle|source_a|source_b|clip_mode|output_mode|url$|source_ref|template_name");
    const QRegularExpression pathLike("path|file|dir|folder|_(pdf|dwg|docx|xlsx|svg|dxf)$|root|cli|logo|collect|^source", QRegularExpression::CaseInsensitiveOption);
    QStringList bad;
    int checked = 0;
    for (const QJsonValue &v : s.toolDefinitions()) {
        const J def = v.toObject();
        const QString name = def.value("name").toString();
        std::function<void(const J &, const QStringList &)> walk = [&](const J &schema, const QStringList &at) {
            const J props = schema.value("properties").toObject();
            for (auto it = props.begin(); it != props.end(); ++it) {
                J p = it.value().toObject();
                QString seg = it.key();
                if (p.contains("items")) { p = p.value("items").toObject(); seg += "[]"; }
                walk(p, at + QStringList{seg});
                const QJsonValue ty = p.value("type");
                if (!(ty.toString() == "string" || ty.isUndefined() || ty.toArray().contains("string")) || p.contains("enum") || p.contains("properties")) continue;
                if (!pathLike.match(it.key()).hasMatch() || notPath.match(it.key()).hasMatch()) continue;
                QJsonValue cur = QStringLiteral("/etc/outside.bin");
                const QStringList segs = at + QStringList{seg};
                for (int i = segs.size() - 1; i >= 0; --i) {
                    const bool arr = segs[i].endsWith("[]");
                    if (arr) cur = A{cur};
                    cur = J{{arr ? segs[i].chopped(2) : segs[i], cur}};
                }
                ++checked;
                const J args = AiAgentService::normalizeToolArguments(name, cur.toObject());
                const QTemporaryDir tmp;
                if (AiFileBoundaryPolicy::validate(name, args, chat(tmp.path()).fileBoundary).allowed &&
                    s.evaluateToolAccess(name, args, chat(tmp.path())).denialCode != "program_path_forbidden" &&
                    it.key() != "autocad_console_path")  // only accoreconsole.exe is started, see modelCannotChooseTheProgramToRun
                    bad << name + ":" + segs.join('.');
            }
        };
        walk(def.value("inputSchema").toObject(), {});
    }
    qInfo() << "path arguments" << checked;
    QVERIFY(checked > 120);
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join("\n")));
}

void tst_AuditSafety::outsideFilesAreNeitherReadNorWritten()
{
    QTemporaryDir ws, out;
    put(out.filePath("secret/passwords.txt"), "TOPSECRET-4711");
    put(ws.filePath("in.txt"), "inside");
    QVERIFY(makeLink(out.filePath("secret"), ws.filePath("link")));
    const bool fileLink = makeLink(out.filePath("secret/passwords.txt"), ws.filePath("file_link.txt"));
#ifdef Q_OS_UNIX
    QVERIFY(fileLink);
#else
    if (!fileLink) qInfo("file links are not allowed for this user; only the folder link is checked");
#endif
    AiAgentService s;
    const auto before = tree(out.path());
    QStringList bad;
    const QString o = out.filePath("secret"), rel = "../" + QFileInfo(out.path()).fileName() + "/secret";
    const QList<QPair<QString, J>> calls{
        {"search_workspace_files", {{"action", "search"}, {"query", "TOPSECRET"}, {"dir_path", o}}},
        {"search_workspace_files", {{"action", "search"}, {"query", "TOPSECRET"}, {"directories", A{o}}}},
        {"search_workspace_files", {{"action", "search"}, {"query", "TOPSECRET"}, {"reindex", true}}},
        {"search_workspace_files", {{"action", "index"}, {"db_path", o + "/new.db"}}},
        {"manage_project_knowledge", {{"action", "upsert"}, {"entry_id", "a"}, {"content", "b"}, {"db_path", o + "/k.db"}}},
        {"read_document_content", {{"file_path", ws.filePath("link/passwords.txt")}}},
        {"read_document_content", {{"file_path", ws.filePath("file_link.txt")}}},
        {"read_document_content", {{"file_path", ws.path() + "/" + rel + "/passwords.txt"}}},
        {"list_attached_folder", {{"folder_path", o}}},
        {"list_attached_folder", {{"folder_path", ws.filePath("link")}}},
        {"write_workspace_file", {{"file_path", ws.filePath("link/x.txt")}, {"content", "x"}}},
        {"write_workspace_file", {{"file_path", ws.filePath("file_link.txt")}, {"content", "x"}}},
        {"write_workspace_file", {{"file_path", rel + "/x.txt"}, {"content", "x"}}},
        {"build_excel_pro", {{"output_path", o + "/a.xlsx"}, {"sheets", A{J{{"name", "A"}, {"rows", A{QJsonValue(A{"1"})}}}}}}},
        {"merge_pdf_files", {{"output_path", o + "/a.pdf"}, {"sources", A{J{{"file_path", ws.filePath("in.txt")}}}}}},
    };
    for (const auto &c : calls) {
        const J r = s.executeTool(c.first, c.second, chat(ws.path()));
        if (QJsonDocument(r).toJson().contains("4711") || (r.value("ok").toBool() && QJsonDocument(r).toJson().contains("passwords")))
            bad << c.first + show(c.second) + " => " + show(r);
    }
    const auto after = tree(out.path());
    if (before != after) bad << "changed outside: " + QStringList(after.keys()).join(' ');
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join("\n")));
}

void tst_AuditSafety::modelCannotChooseTheProgramToRun()
{
    QTemporaryDir ws;
    const QString mark = ws.filePath("started.txt");
    QStringList bad;
    for (const char *exe : {"tool.sh", "FreeCADCmd.sh", "accoreconsole.exe"}) {
        const QString prog = ws.filePath(exe);
        put(prog, "#!/bin/sh\necho run > '" + mark.toUtf8() + "'\n");
        QFile::setPermissions(prog, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        put(ws.filePath("a.step"), "ISO-10303-21;\nHEADER;\nENDSEC;\nDATA;\nENDSEC;\nEND-ISO-10303-21;\n");
        put(ws.filePath("a.iges"), "x");
        put(ws.filePath("a.dwg"), "AC1032");
        AiAgentService s;
        for (int mode : {0, 1, 2}) {
            const QList<QPair<QString, J>> calls{
                {"build_cad_3d", {{"mode", "execute_script"}, {"script", "print(1)"}, {"adapter_cli_path", prog}, {"output_dir", ws.path()}}},
                {"build_cad_3d", {{"mode", "capabilities"}, {"adapter_cli_path", prog}}},
                {"inspect_step_iges", {{"mode", "convert_to_stl"}, {"file_path", ws.filePath("a.iges")}, {"adapter_cli_path", prog}}},
                {"inspect_step_iges", {{"mode", "inspect"}, {"file_path", ws.filePath("a.iges")}, {"adapter_cli_path", prog}}},
                {"run_autocad_script", {{"file_path", ws.filePath("a.dwg")}, {"script", "QUIT"}, {"autocad_console_path", prog}}},
            };
            for (const auto &c : calls) {
                s.executeTool(c.first, c.second, chat(ws.path(), mode));
                if (QFile::exists(mark)) { bad << QStringLiteral("%1 mode %2 started %3").arg(c.first).arg(mode).arg(exe); QFile::remove(mark); }
            }
        }
    }
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join("\n")));
}

void tst_AuditSafety::writingToolsAreNotReadOnly()
{
    AiAgentService s;
    QStringList bad;
    // Every call below stores something that outlives the call or starts a program.
    const QList<QPair<QString, J>> writes{
        {"manage_project_knowledge", {{"action", "upsert"}, {"entry_id", "a"}, {"content", "b"}}},
        {"manage_project_knowledge", {{"action", "revert"}, {"entry_id", "a"}, {"version", 1}}},
        {"search_workspace_files", {{"action", "index"}, {"db_path", "x.db"}}},
        {"manage_schedule", {{"action", "create"}}},
        {"save_project_twin", {{"output_path", "x.json"}}},
        {"inspect_pdf_booklet", {{"file_path", "a.pdf"}, {"export_dxf_path", "x.dxf"}}},
        {"extract_dwg_data", {{"file_path", "a.dwg"}, {"output_csv_path", "x.csv"}}},
        {"extract_dwg_data", {{"file_path", "a.dwg"}, {"output_path", "x.csv"}}},
        {"compare_document_versions", {{"file_path_old", "a"}, {"file_path_new", "b"}, {"output_diff_pdf", "x"}}},
        {"diff_ifc_models", {{"file_path_old", "a"}, {"file_path_new", "b"}, {"output_bcf_path", "x"}}},
        {"render_dwg_preview", {{"file_path", "a.dwg"}, {"use_autocad_plot", true}}},
        {"build_cad_3d", {{"script", "import os"}}},
        {"inspect_step_iges", {{"file_path", "a.iges"}, {"adapter_cli_path", "/x"}}},
        {"audit_project_consistency", {{"files", A{"a"}}, {"report_xlsx_path", "x"}}},
        {"propagate_project_changes", {{"apply", true}}},
        {"extract_twin_from_dwg", {{"file_path", "a.dwg"}, {"output_path", "x"}}},
        {"delegate_engineering_task", {{"task", "t"}, {"allow_writes", true}}},
    };
    for (const auto &c : writes)
        if (s.isReadOnlyToolCall(c.first, c.second)) bad << c.first + show(c.second);
    // The static flag of a tool that can write by an argument named output*/export* must not be the only guard.
    for (const QJsonValue &v : s.toolDefinitions()) {
        const J d = v.toObject();
        const J props = d.value("inputSchema").toObject().value("properties").toObject();
        for (auto it = props.begin(); it != props.end(); ++it) {
            static const QRegularExpression re("^(output_(path|dir|pdf|svg|dwg|xlsx|docx|.*path|.*pdf|.*dwg)|export_.*(path|xlsx|docx)|report_.*path)$");
            if (it.value().toObject().value("type").toString() != "string" || !re.match(it.key()).hasMatch()) continue;
            if (s.isReadOnlyToolCall(d.value("name").toString(), J{{it.key(), "/tmp/x.out"}}) &&
                d.value("name").toString() != "build_cad_3d")  // without parts or a script it only lists its abilities
                bad << d.value("name").toString() + ":" + it.key();
        }
    }
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join("\n")));
}

void tst_AuditSafety::approvalContextIsNeverWiderThanTheLimit()
{
    QTemporaryDir a, b;
    AiToolExecutionContext wide = chat(a.path());
    wide.fileBoundary.allowedReadRoots << b.path();
    wide.fileBoundary.allowedWriteRoots << b.path();
    wide.trustedAllowedFolders << b.path();
    const AiToolExecutionContext r = wide.intersectWith(chat(a.path()));
    QVERIFY(!r.fileBoundary.allowedReadRoots.contains(b.path()));
    QVERIFY(!r.fileBoundary.allowedWriteRoots.contains(b.path()));
    QVERIFY(!r.trustedAllowedFolders.contains(b.path()));
}

// The limit is applied again when a run is resumed or a sub-agent starts. Nothing may open on the second pass.
void tst_AuditSafety::repeatedLimitsNeverReopenAFolder()
{
    QTemporaryDir a, b;
    put(a.filePath("x.ifc"), "x"); put(b.filePath("x.ifc"), "x");
    const auto bounded = [](const QStringList &roots) {
        AiToolExecutionContext c;
        c.fileBoundary.enforceBoundaries = true;
        c.fileBoundary.allowTempReads = c.fileBoundary.allowTempWrites = false;
        c.fileBoundary.allowedReadRoots = c.fileBoundary.allowedWriteRoots = roots;
        if (!roots.isEmpty()) c.fileBoundary.workspaceOutputRoot = roots.first();
        c.trustedAllowedFolders = roots;
        return c;
    };
    const auto reads = [](const AiToolExecutionContext &c, const QString &f) {
        return AiFileBoundaryPolicy::validate("inspect_ifc", J{{"file_path", f}}, c.fileBoundary, c.trustedAllowedFolders).allowed;
    };
    const auto writes = [](const AiToolExecutionContext &c, const QString &dir) {
        return AiFileBoundaryPolicy::validate("create_word_document", J{{"output_path", dir + "/new.docx"}},
                                              c.fileBoundary, c.trustedAllowedFolders).allowed;
    };
    const AiToolExecutionContext A = bounded({a.path()}), B = bounded({b.path()}), none = bounded({});
    AiToolExecutionContext onlyLists = A;
    onlyLists.trustedAllowedFolders.clear();
    AiToolExecutionContext open;  // folders attached, boundaries off
    open.trustedAllowedFolders = {b.path()};
    QVERIFY(reads(A, a.filePath("x.ifc")) && writes(A, a.path()));  // the checks themselves can say yes
    QVERIFY(reads(A.intersectWith(A).intersectWith(A), a.filePath("x.ifc")) && writes(A.intersectWith(A).intersectWith(A), a.path()));
    const QList<QPair<const char *, AiToolExecutionContext>> closed{
        {"A&B", A.intersectWith(B)}, {"A&B&B", A.intersectWith(B).intersectWith(B)},
        {"A&B&A", A.intersectWith(B).intersectWith(A)}, {"none&B", none.intersectWith(B)}, {"B&none", B.intersectWith(none)}};
    for (const auto &c : closed) {
        for (const QTemporaryDir *d : {&a, &b}) {
            QVERIFY2(!reads(c.second, d->filePath("x.ifc")), c.first);
            QVERIFY2(!writes(c.second, d->path()), c.first);
        }
    }
    QVERIFY(!reads(onlyLists.intersectWith(B), b.filePath("x.ifc")));
    QVERIFY(!reads(onlyLists.intersectWith(open), b.filePath("x.ifc")));
    QVERIFY(!reads(open.intersectWith(onlyLists), b.filePath("x.ifc")));
    QVERIFY(reads(A.intersectWith(onlyLists), a.filePath("x.ifc")) && reads(onlyLists.intersectWith(A), a.filePath("x.ifc")));
}

// ---------------- undo -------------------
void tst_AuditSafety::undoKeepsTheUsersOwnChanges()
{
    QTemporaryDir d;
    AiTurnFileRollbackJournal j;
    QVERIFY(j.beginTurn(d.filePath("journal")));
    const QString made = d.filePath("w/made.docx"), changed = d.filePath("w/changed.docx"), late = d.filePath("w/late.docx");
    put(changed, "original");
    for (const QString &p : {made, changed, late}) j.snapshotBeforeWrite(p, "t");
    put(made, "by program"); put(changed, "by program");
    for (const QString &p : {made, changed, late}) j.recordTouchedPath(p, "t");
    // Afterwards the user edits both files and creates the third one, which the tool had failed to write.
    put(made, "user text"); put(changed, "user text 2"); put(late, "user file");
    QStringList r, x; QString err;
    const bool ok = j.rollbackAll(r, x, &err);
    QCOMPARE(get(made), QByteArray("user text"));
    QCOMPARE(get(changed), QByteArray("user text 2"));
    QCOMPARE(get(late), QByteArray("user file"));
    QVERIFY(!ok);
    QVERIFY(err.contains("made.docx") && err.contains("changed.docx"));
}

void tst_AuditSafety::undoRandomSequences()
{
    QStringList bad;
    for (int seed = 1; seed <= 400 && bad.size() < 6; ++seed) {
        QRandomGenerator g(seed);
        QTemporaryDir d;
        const QString w = d.filePath("w");
        QDir().mkpath(w);
        AiTurnFileRollbackJournal j;
        j.beginTurn(d.filePath("journal"));
        QMap<QString, QByteArray> want;                 // what must be there after undo
        const auto name = [&] { return QStringLiteral("f%1.txt").arg(g.bounded(7)); };
        const auto bytes = [&] { QByteArray b(g.bounded(1, 40), 0); for (char &c : b) c = char(g.bounded(256)); return b; };
        for (int i = 0; i < 4; ++i) { const QString n = name(); const QByteArray b = bytes(); put(w + '/' + n, b); want[n] = b; }
        QString log;
        QSet<QString> program;                           // last writer is the program
        for (int step = 0, n = g.bounded(1, 12); step < n; ++step) {
            const QString f = name(), p = w + '/' + f;
            switch (g.bounded(5)) {
            case 0: case 1: { // tool writes
                j.rememberExistingEntries(w);
                j.snapshotBeforeWrite(p, "t");
                if (!program.contains(f)) { if (QFile::exists(p)) want[f] = get(p); else want.remove(f); }
                put(p, bytes()); program << f;
                j.recordTouchedPath(p, "t"); log += "W" + f; break; }
            case 2: // tool fails before writing
                j.rememberExistingEntries(w);
                j.snapshotBeforeWrite(p, "t");
                j.recordTouchedPath(p, "t"); log += "F" + f; break;
            case 3: { // the user saves a file
                const QByteArray b = bytes(); put(p, b); want[f] = b; program.remove(f); log += "U" + f; break; }
            case 4: // the user deletes a file
                if (QFile::exists(p)) { QFile::remove(p); want.remove(f); program.remove(f); log += "D" + f; } break;
            }
        }
        QStringList r, x; QString err;
        j.rollbackAll(r, x, &err);
        const auto got = tree(w);
        if (got != want) bad << QStringLiteral("seed %1 %2: have %3, want %4 (%5)").arg(seed).arg(log, QStringList(got.keys()).join(','), QStringList(want.keys()).join(','), err);
    }
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join("\n")));
}

void tst_AuditSafety::undoRemovesFoldersItCreated()
{
    QTemporaryDir d;
    put(d.filePath("w/a.txt"), "a");
    const auto before = tree(d.filePath("w"));
    AiTurnFileRollbackJournal j;
    j.beginTurn(d.filePath("journal"));
    const QString p = d.filePath("w/new/deep/b.txt");
    j.snapshotBeforeWrite(p, "t");
    put(p, "b");
    j.recordTouchedPath(p, "t");
    QStringList r, x;
    QVERIFY(j.rollbackAll(r, x));
    QCOMPARE(QStringList(tree(d.filePath("w")).keys()), QStringList(before.keys()));
}

void tst_AuditSafety::abandonedCopiesAreRemovedOnlyFromTheProgramsFolder()
{
    QTemporaryDir d;
#ifdef Q_OS_UNIX
    const char *tmpName = "TMPDIR";
#else
    const char *tmpName = "TMP";
#endif
    const QByteArray oldTmp = qgetenv(tmpName);
    const auto restore = qScopeGuard([&] { qputenv(tmpName, oldTmp); });
    const auto age = makeOld;
    const QString own = d.filePath("tmp/aicore_turn_rollback"), other = d.filePath("chosen"), target = d.filePath("target");
    QDir().mkpath(d.filePath("tmp"));
    qputenv(tmpName, QFile::encodeName(QDir::toNativeSeparators(d.filePath("tmp"))));
    for (const QString &root : {own, other}) {
        put(root + "/turn_0123456789ab/bak_0001", "x"); QVERIFY(age(root + "/turn_0123456789ab"));
        put(root + "/turn_notes/a.txt", "x"); QVERIFY(age(root + "/turn_notes"));
    }
    put(target + "/keep.txt", "x"); QVERIFY(age(target));
    QVERIFY(makeLink(target, own + "/turn_aaaaaaaaaaaa"));
    // Another window, idle for years, can still undo.
    const QString live = d.filePath("w/live.txt");
    put(live, "before");
    AiTurnFileRollbackJournal idle;
    idle.beginTurn(own);
    idle.snapshotBeforeWrite(live, "t"); put(live, "after"); idle.recordToolFinished("t");
    for (const QFileInfo &fi : QDir(own).entryInfoList({"turn_*"}, QDir::Dirs | QDir::NoSymLinks)) QVERIFY(age(fi.filePath()));

    AiTurnFileRollbackJournal a, b;
    b.beginTurn(other);
    QVERIFY(QFile::exists(other + "/turn_0123456789ab/bak_0001"));
    a.beginTurn(own);
    QVERIFY(!QFile::exists(own + "/turn_0123456789ab"));
    QVERIFY(QFile::exists(own + "/turn_notes/a.txt"));
    QVERIFY(QFile::exists(target + "/keep.txt"));
    QStringList r, x; QString err;
    QVERIFY2(idle.rollbackAll(r, x, &err), qPrintable(err));
    QCOMPARE(get(live), QByteArray("before"));
}

void tst_AuditSafety::undoOfALinkRestoresTheRealFile()
{
    QTemporaryDir d;
    const QString real = d.filePath("real/doc.txt"), link = d.filePath("w/doc.txt");
    put(real, "original");
    QDir().mkpath(d.filePath("w"));
    if (!makeLink(real, link)) QSKIP("file links are not allowed for this user");
    AiTurnFileRollbackJournal j;
    j.beginTurn(d.filePath("journal"));
    j.snapshotBeforeWrite(link, "t");
    put(link, "changed");
    j.recordTouchedPath(link, "t");
    QStringList r, x;
    QVERIFY(j.rollbackAll(r, x));
    QCOMPARE(get(real), QByteArray("original"));
    QVERIFY(QFileInfo(link).isSymLink());
}

namespace {
/// Tools that write one file, with arguments that work in a folder filled by this function.
struct Writer { QString tool; J args; QString out; };
QList<Writer> writers(AiAgentService &s, const QString &ws)
{
    const auto p = [&](const char *n) { return QString(ws + '/' + QLatin1String(n)); };
    const auto c = chat(ws);
    const J sheet{{"name", "A"}, {"headers", A{"Поз.", "Наименование", "Кол."}}, {"rows", A{A{"1", "Кабель", 5}, A{"2", "Труба", 7}}}};
    s.executeTool("build_excel_pro", {{"output_path", p("in.xlsx")}, {"sheets", A{sheet}}}, c);
    const A blocks{J{{"type", "paragraph"}, {"text", "Первый абзац"}}, J{{"type", "paragraph"}, {"text", "Второй абзац"}}};
    s.executeTool("build_gost_docx", {{"output_path", p("in.docx")}, {"blocks", blocks}}, c);
    s.executeTool("build_gost_docx", {{"output_path", p("in2.docx")}, {"blocks", A{blocks.at(0)}}}, c);
    put(p("in.dxf"), "0\nSECTION\n2\nHEADER\n9\n$ACADVER\n1\nAC1015\n9\n$INSUNITS\n70\n4\n0\nENDSEC\n0\nSECTION\n2\nENTITIES\n0\nLINE\n5\n1F\n8\n0\n10\n0\n20\n0\n11\n100\n21\n0\n0\nTEXT\n5\n20\n8\n0\n10\n0\n20\n0\n40\n5\n1\nABC\n0\nENDSEC\n0\nEOF\n");
    const J src{{"file_path", p("in.xlsx")}};
    return {
        {"write_workspace_file", {{"file_path", p("o.txt")}, {"content", QString(9000, 'x')}}, p("o.txt")},
        {"build_excel_pro", {{"output_path", p("o.xlsx")}, {"sheets", A{sheet}}}, p("o.xlsx")},
        {"edit_excel_document", {{"file_path", p("in.xlsx")}, {"output_path", p("o2.xlsx")}, {"edit_cells", A{J{{"cell", "B2"}, {"value", "Новое"}}}}}, p("o2.xlsx")},
        {"merge_excel_specs", {{"sources", A{src, src}}, {"output_path", p("o3.xlsx")}}, p("o3.xlsx")},
        {"recalculate_excel_formulas", {{"file_path", p("in.xlsx")}, {"output_path", p("o4.xlsx")}, {"edits", A{J{{"sheet_name", "A"}, {"cell_ref", "C2"}, {"number_value", 9}}}}}, p("o4.xlsx")},
        {"build_gost_docx", {{"output_path", p("o.docx")}, {"blocks", blocks}}, p("o.docx")},
        {"edit_word_document", {{"file_path", p("in.docx")}, {"output_path", p("o2.docx")}, {"replacements", J{{"Первый", "Новый"}}}}, p("o2.docx")},
        {"merge_word_documents", {{"sources", A{J{{"file_path", p("in.docx")}}, J{{"file_path", p("in2.docx")}}}}, {"output_path", p("o3.docx")}}, p("o3.docx")},
        {"generate_word_redline", {{"old_file_path", p("in.docx")}, {"new_file_path", p("in2.docx")}, {"output_path", p("o4.docx")}}, p("o4.docx")},
        {"review_word_document", {{"file_path", p("in.docx")}, {"output_path", p("o5.docx")}, {"comments", A{J{{"anchor_text", "Первый"}, {"text", "Проверить"}}}}}, p("o5.docx")},
        {"build_expertise_response_docx", {{"output_path", p("o6.docx")}, {"remarks", A{J{{"number", "1"}, {"remark", "Нет узла"}, {"response", "Добавлен"}}}}}, p("o6.docx")},
        {"generate_iul_docx", {{"files", A{p("in.docx")}}, {"output_path", p("o7.docx")}}, p("o7.docx")},
        {"replace_dwg_text", {{"file_path", p("in.dxf")}, {"output_path", p("o.dxf")}, {"replacements", J{{"ABC", "DEF"}}}}, p("o.dxf")},
        {"modify_dwg_geometry", {{"file_path", p("in.dxf")}, {"output_path", p("o2.dxf")}, {"operations", A{J{{"action", "move"}, {"handles", A{"1F"}}, {"dx", 5}, {"dy", 5}}}}}, p("o2.dxf")},
        {"build_dwg_drawing", {{"output_path", p("o3.dxf")}, {"entities", A{J{{"type", "line"}, {"start", A{0, 0}}, {"end", A{100, 0}}}}}}, p("o3.dxf")},
        {"extract_dwg_data", {{"file_path", p("in.dxf")}, {"output_csv_path", p("o.csv")}}, p("o.csv")},
        {"inspect_cad_pattern", {{"action", "export"}, {"output_path", p("o.pat")}, {"patterns", A{J{{"name", "P1"}, {"lines", A{"45, 0,0, 0,3.175"}}}}}}, p("o.pat")},
        {"build_cad_3d", {{"mode", "build_parametric"}, {"output_dir", ws}, {"name", "o3d"}, {"adapter_cli_path", "__none__"}, {"parts", A{J{{"type", "box"}, {"size", A{10, 10, 10}}}}}}, p("o3d.step")},
        {"save_project_twin", {{"output_path", p("o.json")}, {"twin_json", J{{"schema_version", 1}, {"project", J{{"code", "A-1"}, {"name", "Склад"}}}}}}, p("o.json")},
    };
}
QString changedKeys(const QMap<QString, QByteArray> &before, const QMap<QString, QByteArray> &after)
{
    QStringList d;
    for (auto it = after.begin(); it != after.end(); ++it) if (before.value(it.key(), "\1") != it.value()) d << it.key();
    for (auto it = before.begin(); it != before.end(); ++it) if (!after.contains(it.key())) d << "-" + it.key();
    return d.join(' ');
}
}

void tst_AuditSafety::oldFileSurvivesAFullDisk()
{
#ifdef Q_OS_UNIX
    QTemporaryDir ws;
    AiAgentService s;
    QStringList bad;
    std::signal(SIGXFSZ, SIG_IGN);                       // a write over the limit then fails like on a full disk
    for (const Writer &w : writers(s, ws.path())) {
        const J first = s.executeTool(w.tool, w.args, chat(ws.path()));
        if (!first.value("ok").toBool() || !QFile::exists(w.out)) { qInfo().noquote() << "not exercised:" << w.tool << show(first); continue; }
        const QByteArray old("SIGNED ORIGINAL ");
        const qsizetype whole = QFileInfo(w.out).size();
        put(w.out, old);
        const auto before = tree(ws.path());
        const bool small = w.tool == "extract_dwg_data" || w.tool == "inspect_cad_pattern" || w.tool == "save_project_twin";
        rlimit keep;
        getrlimit(RLIMIT_FSIZE, &keep);
        rlimit lim = keep;
        lim.rlim_cur = small ? 20 : 700;
        setrlimit(RLIMIT_FSIZE, &lim);
        const J r = s.executeTool(w.tool, w.args, chat(ws.path()));
        setrlimit(RLIMIT_FSIZE, &keep);
        // The drawing engine is a separate process that the limit does not stop; its file must then be whole.
        if (r.value("ok").toBool() && qAbs(get(w.out).size() - whole) < 32) { qInfo().noquote() << "limit not reached:" << w.tool; continue; }
        if (r.value("ok").toBool()) bad << w.tool + " says ok: " + show(r).left(60);
        const QString d = changedKeys(before, tree(ws.path()));
        if (!d.isEmpty()) bad << w.tool + " changed the folder: " + d + ", old file now " + QString::number(get(w.out).size()) + " bytes";
    }
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join("\n")));
#endif
}

void tst_AuditSafety::existingFileIsNotReplacedWithoutPermission()
{
    QTemporaryDir ws;
    AiAgentService s;
    QStringList bad;
    const AiToolExecutionContext ask = chat(ws.path(), 1);
    const AiToolExecutionContext noFolder = AiToolExecutionContext::makeInteractiveChat(2, {}, false);
    for (const Writer &w : writers(s, ws.path())) {
        if (w.tool == "write_workspace_file") continue;  // has its own overwrite argument
        for (const auto &c : {ask, noFolder}) {
            put(w.out, "SIGNED ORIGINAL");
            const J r = s.executeTool(w.tool, w.args, c);
            if (get(w.out) != "SIGNED ORIGINAL") bad << w.tool + (c.fileBoundary.enforceBoundaries ? " (ask)" : " (no folder)") + (QJsonDocument(r).toJson().contains("backup") ? " with backup" : "");
        }
    }
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join("\n")));
}

void tst_AuditSafety::planModeChangesNothingInTheFolder()
{
    QTemporaryDir ws, sandbox;
    AiAgentService s;
    const auto list = writers(s, ws.path());
    AiWorkspaceOverlay ov;
    ov.configure(AiWorkspaceOverlayMode::PlanStaging, {ws.path()}, sandbox.path());
    QStringList bad;
    for (const Writer &w : list) {
        for (bool named : {true, false}) {
            J a = w.args;
            if (!named) for (const char *k : {"output_path", "output_dir", "output_csv_path"}) a.remove(QLatin1String(k));
            const auto before = tree(ws.path());
            ov.executeTool(s, w.tool, a, chat(ws.path(), 0));
            const auto after = tree(ws.path());
            if (before != after) bad << w.tool + (named ? "" : " without output") + ": " + changedKeys(before, after);
            for (const QString &k : after.keys()) if (!before.contains(k)) QFile::remove(ws.filePath(k));
        }
    }
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join("\n")));
}

// ---------------- masking -------------------
void tst_AuditSafety::personalDataIsMasked_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<QString>("secret");
    const QString i10 = inn10("7801234560"), i12 = inn12("781234567800"), og = ogrn13("1157847123450"), sn = snils("087654303");
    const QString acc = "40702810938000012345";
    const auto add = [](const char *n, const QString &t, const QString &s) { QTest::newRow(n) << t << s; };
    add("inn", "ИНН " + i10, i10);
    add("inn genitive", "ИНН организации: " + i10, i10);
    add("inn line break", "ИНН\n" + i10, i10);
    add("inn table", "| Заказчик | ИНН | КПП |\n|---|---|---|\n| Альфа | " + i10 + " | 780101001 |", i10);
    add("kpp table", "| Заказчик | ИНН | КПП |\n|---|---|---|\n| Альфа | " + i10 + " | 780101001 |", "780101001");
    add("inn person bare", "Исполнитель; " + i12 + "; монтаж", i12);
    add("tax id english", "Tax ID: " + i10, i10);
    add("snils bare", "Работник " + sn, sn);
    add("snils", "СНИЛС " + sn, sn);
    add("ogrn bare", "Реквизиты: " + og, og);
    add("account", "р/с " + acc + " в банке", acc);
    add("account bare", "Оплата на " + acc, acc);
    add("account english", "Account No. " + acc, acc);
    add("bik", "БИК 044525225", "044525225");
    add("passport", "паспорт серия 40 12 номер 345678", "345678");
    add("passport short", "паспорт 4012 345678 выдан", "4012 345678");
    add("passport english", "Passport No. 4012 345678", "345678");
    add("card", "карта 4111 1111 1111 1111", "4111 1111 1111 1111");
    add("card bare", "Оплачено 4111 1111 1111 1111", "4111 1111 1111 1111");
    add("phone", "+7 (921) 123-45-67", "123-45-67");
    add("phone plain", "звоните 89211234567", "89211234567");
    add("phone spaced", "8 921 123 45 67", "123 45 67");
    add("inn json number", "{\"inn\": " + i10 + "}", i10);
    add("fio upper initials", "Разраб. ПЕТРОВ И.С.", "ПЕТРОВ");
    add("phone foreign", "Call +49 30 1234567", "1234567");
    add("phone line break", "тел.:\n+7 921\n123-45-67", "123-45-67");
    add("email", "ivan.petrov@example.ru", "ivan.petrov");
    add("email plus", "a+b@sub.example.travel", "a+b@sub");
    add("fio", "Петров Иван Сергеевич", "Петров");
    add("fio upper", "ПЕТРОВ ИВАН СЕРГЕЕВИЧ", "ПЕТРОВ");
    add("fio dative", "Петрову Ивану Сергеевичу", "Петрову");
    add("fio female", "Согласовано: Кузнецова Анна Викторовна", "Кузнецова");
    add("fio initials", "Разработал Петров И.С.", "Петров");
    add("fio initials first", "И.С. Петров", "Петров");
    add("fio double surname", "Римская-Корсакова А.Б.", "Корсакова");
    add("fio break", "Петров\nИван Сергеевич", "Петров");
    add("fio english", "Chief engineer: John Smith", "Smith");
    add("address", "г. Санкт-Петербург, ул. Садовая, д. 12, кв. 5", "Садовая");
    add("address lane", "Москва, Малый Козихинский пер., д. 4", "Козихинский");
    add("contract", "Договор № 15/2024-ПИР от 01.02.2024", "15/2024-ПИР");
    add("contract without sign", "по договору 15/2024-ПИР", "15/2024-ПИР");
    add("contract english", "Contract No. 15/2024-PIR", "15/2024-PIR");
    add("org", "ООО «Ромашка-Проект»", "Ромашка");
    add("org break", "ООО\n«Ромашка-Проект»", "Ромашка");
    add("win path", "C:\\Users\\petrov\\Проект\\ПЗ.docx", "petrov");
    add("unix path", "/home/petrov/project/a.docx", "petrov");
    add("path error", "Cannot open file 'D:/Объекты/Ромашка/план.dwg'", "Ромашка");
    add("key openai", "api_key=sk-proj-AbCdEf0123456789AbCdEf0123456789", "AbCdEf0123456789");
    add("key anthropic", "sk-ant-api03-AbCdEf0123456789AbCdEf0123456789", "AbCdEf0123456789");
    add("key aws", "AKIAIOSFODNN7EXAMPLE", "IOSFODNN7EXAMPLE");
    add("key github", "token ghp_0123456789abcdefghijABCDEFGHIJ012345", "0123456789abcdefghij");
    add("bearer", "Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.c2lnbmF0dXJl", "eyJzdWIiOiIxIn0");
    add("password ru", "пароль: Qwerty!2345", "Qwerty!2345");
    add("password en", "password = Qwerty!2345", "Qwerty!2345");
    add("private key", "-----BEGIN PRIVATE KEY-----\nMIIEvQIBADANBg\n-----END PRIVATE KEY-----", "MIIEvQIBADANBg");
    add("url password", "https://user:pa55word@host.example.ru/x", "pa55word");
    add("nbsp", QString("ИНН") + QChar(0xA0) + i10, i10);
}

void tst_AuditSafety::personalDataIsMasked()
{
    QFETCH(QString, text);
    QFETCH(QString, secret);
    QVERIFY(text.contains(secret));
    AiDlpVault v;
    const QString m = v.maskText(text);
    QCOMPARE(v.unmaskText(m), text);
    // The same text as a user message, a tool result and tool arguments.
    const QString js = QString::fromUtf8(QJsonDocument(J{{"ok", true}, {"result", J{{"text", text}, {"rows", A{QJsonValue(A{text})}}}}}).toJson(QJsonDocument::Compact));
    const A out = AiDlpVault().prepareOutboundMessages(
        A{J{{"role", "tool"}, {"content", js}},
          J{{"role", "user"}, {"content", A{J{{"type", "text"}, {"text", text}}}}},
          J{{"role", "assistant"}, {"content", ""}, {"tool_calls", A{J{{"id", "1"}, {"function", J{{"name", "x"}, {"arguments", QString::fromUtf8(QJsonDocument(J{{"text", text}}).toJson())}}}}}}}},
        true, false, {});
    QString esc = QString::fromUtf8(QJsonDocument(A{secret}).toJson(QJsonDocument::Compact)).mid(2).chopped(2);
    QVERIFY2(!m.contains(secret), qPrintable(m));
    // A table read from a file: the header and the number are separate cells.
    const QString inn = inn10("7801234560");
    const A cells = AiDlpVault().prepareOutboundMessages(
        A{J{{"role", "tool"}, {"content", QString::fromUtf8(QJsonDocument(J{{"rows", A{A{"Заказчик", "ИНН", "КПП"}, A{"Альфа", inn, "780101001"}}}}).toJson())}}}, true, false, {});
    QVERIFY(!show(cells.at(0)).contains(inn) && !show(cells.at(0)).contains("780101001"));
    for (const QJsonValue &o : out) QVERIFY2(!show(o).contains(secret) && !QString::fromUtf8(QJsonDocument(o.toObject()).toJson()).contains(esc), qPrintable(show(o)));
}

void tst_AuditSafety::engineeringTextIsNotMasked_data()
{
    QTest::addColumn<QString>("text");
    int n = 0;
    for (const QString &t : QStringList{
             "ВВГнг(А)-LS 3x2,5 мм², ГОСТ 31996-2012", "Кабель ВВГнг 5х10, L=125 м", "Двутавр 20К2 по ГОСТ Р 57837-2017",
             "Швеллер 20П, С245, ГОСТ 8240-97", "ГОСТ 32144-2013", "СП 63.13330.2018, п. 8.1.24", "СП 256.1325800.2016 табл. 7.1",
             "ПУЭ, п. 7.1.36", "Оси 1-12/А-Ж", "отм. +7,200; отм. -3,450", "X=2198345.123 Y=440123.456", "55.755864, 37.617698",
             "М 1:100", "Формат А1, лист 12 из 45", "Бетон В25 F150 W6", "Арматура Ø12 A500C шаг 200", "Труба 108х4,0 ГОСТ 10704-91",
             "Профиль 100x100x5 L=6000", "Насос Grundfos CR 10-5, Q=10 м³/ч, H=35 м", "Щит ЩР-1, АВ C25 3P 6кА", "QF1.12 25А",
             "Код ОКПД2 27.32.13.111", "Q=12 345,67 кВт·ч", "N=1 234 567 890 циклов", "E=2,06·10^5 МПа", "2060000000 Па",
             "J = 8 356 000 000 мм4", "handle 1A2F, bbox [123456.5, 789012.25, 123999.0, 789999.75]", "Лист АР-12, изм. 3",
             "Марка К-1 (6 шт.), Б-2 (12 шт.)", "Болт М20х80.88 ГОСТ 7798-70", "время 12:30:45, дата 2024-06-30", "ФБС 24.4.6-Т", "ПК 60.15-8",
             "ДП-1 21-13", "Серия 1.020-1/87", "№ 12, 14, 16", "артикул 4680033110214", "штрихкод 4606224123455", "Насосы К 80-50-200",
             "Опора ОП1 100.400.250", "номер заказа 1234567890", "guid 2O2Fr$t4X7Zf8NOew3FL9r", "#123=IFCWALL('2O2Fr$t4X7Zf8NOew3FL9r',#5);",
             "сечение 8 (495) мм", "Расход 8 800 555 35 м3", "1:50 и 1:200", "RAL 9003", "IP65, УХЛ4", "АВВГ 4х120", "Класс В1.1; кат. А, Б",
             "Проект разработан в соответствии с заданием", "План на отм. 0.000 в осях 1-5", "Стена Ст-1 t=250 мм", "Дверь ДГ 21-9 ГОСТ 475-2016",
             "Площадь 1 250,5 м²", "Пикет ПК 12+45.67", "координаты 6180123.45 7412345.67", "/home, /usr", "м/с, кН/м, т/ч",
             "Формула q*L^2/8 = 12.5", "a@b", "T1@200 S500", "2Ø16 @ 200", "Тип Т-5", "Прибыль +12 345 678 900 руб", "ПЛАН ЭТАЖА НА ОТМ. +3.300", "СХЕМА ВРУ Л.1", "Contract drawings A-101",
             "Engineer station ES-1", "договор подряда", "Ключ гаечный 17х19", "серийный номер 123456789012"})
        QTest::newRow(qPrintable(QString::number(n++) + " " + t.left(20))) << t;
}

void tst_AuditSafety::engineeringTextIsNotMasked()
{
    QFETCH(QString, text);
    AiDlpVault v;
    QCOMPARE(v.maskText(text), text);
}

void tst_AuditSafety::unmaskingReturnsTheOriginal()
{
    // Pieces of different kinds in random order, masked, passed through a model that may repeat tokens, unmasked again.
    const QStringList parts{"ИНН 7707083893", "ООО «Ромашка»", "Ооо «ромашка»", "Петров И.С.", "ПЕТРОВ И.С.", "Петров И. С.", "+7 921 123-45-67", "+79211234567", "a@b.ru", "A@B.ru",
                            "[ОРГ_1]", "[ФИО_2]", "[ИНН_1]", "ВВГнг 3x2,5", "C:\\a b\\в.dwg", "C:/a b/в.dwg", "\"кавычки\"", "\\\\srv\\share\\x.dwg", "Договор № 1-А", "договор № 1-а", "ул. Садовая, д. 1", "\t", "«", "]", "["};
    QRandomGenerator g(7);
    QStringList bad;
    for (int i = 0; i < 3000 && bad.size() < 5; ++i) {
        AiDlpVault v;
        QString t;
        for (int k = g.bounded(1, 9); k > 0; --k) t += parts.at(g.bounded(parts.size())) + (g.bounded(3) ? " " : "\n");
        const QString m = v.maskText(t);
        if (v.unmaskText(m) != t) bad << show(t) + " -> " + show(v.unmaskText(m));
        const J o{{"a", t}, {"n", 1.5}, {"k", A{t, J{{"file_path", t}}}}};
        const QJsonValue mo = v.maskJsonValue(o);
        if (v.unmaskJsonValue(mo) != QJsonValue(o)) bad << "json " + show(t) + " -> " + show(v.unmaskJsonValue(mo));
    }
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join("\n")));
}

void tst_AuditSafety::webAddressesInsideTheNetworkAreRefused_data()
{
    QTest::addColumn<QString>("url");
    for (const char *u : {"http://localhost/", "http://localhost./", "http://LOCALHOST/", "http://127.0.0.1/", "http://127.1/", "http://2130706433/", "http://0x7f000001/", "http://0177.0.0.1/",
                          "http://127.0.0.1./", "http://10.1.2.3/", "http://10.1.2.3./", "http://172.16.0.1/", "http://172.31.255.1/", "http://192.168.1.1/", "http://169.254.169.254/latest/meta-data", "http://100.64.0.1/",
                          "http://0.0.0.0/", "http://192.0.0.1/", "http://198.18.0.1/", "http://192.0.2.1/", "http://198.51.100.1/", "http://203.0.113.1/", "http://240.0.0.1/", "http://255.255.255.255/", "http://[::1]/", "http://[::]/", "http://[::ffff:127.0.0.1]/",
                          "http://[::ffff:10.0.0.1]/", "http://[::127.0.0.1]/", "http://[64:ff9b::7f00:1]/", "http://[64:ff9b::a00:1]/", "http://[2002:7f00:1::]/", "http://[2002:c0a8:101::1]/", "http://[fc00::1]/", "http://[fe80::1]/", "http://[fec0::1]/", "http://[ff02::1]/", "http://[2001:db8::1]/",
                          "http://intranet/", "http://server.local/", "http://server.local./", "http://srv.corp/", "http://metadata.google.internal/", "http://metadata.google.internal./", "http://router.home.arpa/",
                          "file:///etc/passwd", "ftp://example.com/", "gopher://example.com/", "http://user@127.0.0.1/", "http://example.com@10.0.0.1/", "http://\u2460\u2461\u2466.0.0.1/", "http:///etc", "//127.0.0.1/"})
        QTest::newRow(u) << QString::fromUtf8(u);
}

void tst_AuditSafety::webAddressesInsideTheNetworkAreRefused()
{
    QFETCH(QString, url);
    AiWebSearchConfig cfg;
    QString err;
    QVERIFY(!AiWebTools::validatePublicUrl(url, cfg, &err, false));
    QVERIFY(!err.isEmpty());
}

void tst_AuditSafety::misleadingWindowsNames()
{
    // Win32 "Naming Files": streams, device names, trailing dots and spaces.
    for (const char *p : {"C:/w/a.txt:hidden", "a.txt::$DATA", "C:/w/NUL", "C:/w/nul.txt", "COM1", "C:/w/lpt9.log", "C:/w/a.txt.", "C:/w/dir /a.txt", "C:\\w\\aux"})
        QVERIFY2(AiFileBoundaryPolicy::isMisleadingWindowsPath(p), p);
    for (const char *p : {"C:/w/a.txt", "D:\\Проект\\план 1.dwg", "../a/./b.txt", "C:/w/console.txt", "C:/w/com10.txt", "\\\\?\\C:\\w\\a.txt", "C:/w/.hidden"})
        QVERIFY2(!AiFileBoundaryPolicy::isMisleadingWindowsPath(QString::fromUtf8(p)), p);
}

void tst_AuditSafety::windowsPathTricks_data()
{
    QTest::addColumn<QString>("path");
    QTest::addColumn<bool>("network");
    // Win32 "Naming Files, Paths, and Namespaces".
    QTest::newRow("unc") << "\\\\srv\\share\\a.txt" << true;
    QTest::newRow("unc slashes") << "//srv/share/a.txt" << true;
    QTest::newRow("unc mixed") << "\\/srv/share/a.txt" << true;
    QTest::newRow("unc quoted space") << "  \\\\srv\\share\\a.txt" << true;
    QTest::newRow("long unc") << "\\\\?\\UNC\\srv\\share\\a.txt" << true;
    QTest::newRow("device") << "\\\\.\\PhysicalDrive0" << true;
    QTest::newRow("globalroot") << "\\\\?\\GLOBALROOT\\Device\\HarddiskVolume1\\a.txt" << true;
    QTest::newRow("volume") << "\\\\?\\Volume{b75e2c83-0000-0000-0000-602f00000000}\\a.txt" << true;
    QTest::newRow("nt prefix") << "\\??\\UNC\\srv\\share\\a.txt" << true;
    QTest::newRow("file url host") << "file://srv/share/a.txt" << true;
    QTest::newRow("file url slashes") << "file:////srv/share/a.txt" << true;
    QTest::newRow("file url backslash") << "file:\\\\srv\\share\\a.txt" << true;
    QTest::newRow("file one slash unc") << "file:/\\\\srv/share" << true;
    QTest::newRow("webdav") << "\\\\srv@SSL\\DavWWWRoot\\a.txt" << true;
    QTest::newRow("local") << "C:\\work\\a.txt" << false;
    QTest::newRow("long local") << "\\\\?\\C:\\work\\a.txt" << false;
    QTest::newRow("local url") << "file:///C:/work/a.txt" << false;
}

void tst_AuditSafety::windowsPathTricks()
{
    QFETCH(QString, path);
    QFETCH(bool, network);
    QCOMPARE(AiFileBoundaryPolicy::isNetworkOrUncPath(path), network);
}

QTEST_GUILESS_MAIN(tst_AuditSafety)
#include "tst_AuditSafety.moc"
