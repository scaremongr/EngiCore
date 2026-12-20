#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibraryInfo>
#include <QProcessEnvironment>

#include "AiAgentService.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "runtime/AiEditSelfVerificationGate.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

static QString loadedModulePath(const wchar_t *moduleName)
{
    HMODULE mod = GetModuleHandleW(moduleName);
    if (!mod) {
        return QString();
    }
    wchar_t buf[32768];
    const DWORD len = GetModuleFileNameW(mod, buf, 32768);
    if (len == 0) {
        return QString();
    }
    return QString::fromWCharArray(buf, static_cast<int>(len));
}
#else
static QString loadedModulePath(const wchar_t *) { return QString(); }
#endif

static QJsonObject runDeliveryScenario(const QJsonObject &j)
{
    const QString scenario = j.value(QStringLiteral("scenario")).toString();
    AiTargetVerificationLedger ledger;
    QString reason;
    AiRunDeliveryStatus status = AiRunDeliveryStatus::Answer;

    if (scenario == QLatin1String("error_a_success_b")) {
        const QString a = j.value(QStringLiteral("target_a")).toString();
        const QString b = j.value(QStringLiteral("target_b")).toString();
        const QString bSha = j.value(QStringLiteral("sha_b")).toString(QStringLiteral("rev_b_1"));
        ledger.recordToolFailure(a, QStringLiteral("modify_dwg_geometry"),
                                 QStringLiteral("invalid_entity"),
                                 QStringLiteral("Ellipse lost on save"));
        AiEditVerificationOutcome okB;
        okB.passed = true;
        okB.status = QStringLiteral("verified");
        okB.afterSha256 = bSha;
        okB.verifiedChecks << QStringLiteral("readback_ok");
        ledger.recordVerification(b, bSha, QStringLiteral("modify_dwg_geometry"), okB);
        status = AiTargetVerificationLedger::classifyDeliveryStatus(
            ledger, true, false, false, true, false, &reason);
    } else if (scenario == QLatin1String("stale_derived_after_upstream_change")) {
        const QString upstream = j.value(QStringLiteral("upstream_path")).toString();
        const QString derived = j.value(QStringLiteral("derived_path")).toString();
        const QString upSha1 = AiEditSelfVerificationGate::computeFileSha256Hex(upstream);
        const QString derSha1 = AiEditSelfVerificationGate::computeFileSha256Hex(derived);
        ledger.registerDependency(derived, upstream);
        AiEditVerificationOutcome okDer;
        okDer.passed = true;
        okDer.status = QStringLiteral("verified");
        okDer.afterSha256 = derSha1;
        ledger.recordVerification(derived, derSha1, QStringLiteral("publish_dwg_album"), okDer);

        // Mutate upstream file content externally to simulate stale derived output.
        QFile uf(upstream);
        if (uf.open(QIODevice::Append)) {
            uf.write("\nUPSTREAM_CHANGED\n");
            uf.close();
        }
        ledger.refreshStaleness();
        status = AiTargetVerificationLedger::classifyDeliveryStatus(
            ledger, true, false, false, true, false, &reason);
        QJsonObject out;
        out[QStringLiteral("scenario")] = scenario;
        out[QStringLiteral("upstream_sha_before")] = upSha1;
        out[QStringLiteral("upstream_sha_after")] = AiEditSelfVerificationGate::computeFileSha256Hex(upstream);
        out[QStringLiteral("delivery_status")] = aiRunDeliveryStatusToString(status);
        out[QStringLiteral("reason")] = reason;
        out[QStringLiteral("ledger")] = ledger.toJson();
        return out;
    } else if (scenario == QLatin1String("stale_with_other_verified")) {
        const QString upstream = j.value(QStringLiteral("upstream_path")).toString();
        const QString derived = j.value(QStringLiteral("derived_path")).toString();
        const QString other = j.value(QStringLiteral("other_path")).toString();
        const QString derSha = AiEditSelfVerificationGate::computeFileSha256Hex(derived);
        const QString otherSha = AiEditSelfVerificationGate::computeFileSha256Hex(other);
        ledger.registerDependency(derived, upstream);
        AiEditVerificationOutcome okDer;
        okDer.passed = true;
        okDer.status = QStringLiteral("verified");
        okDer.afterSha256 = derSha;
        ledger.recordVerification(derived, derSha, QStringLiteral("publish_dwg_album"), okDer);
        AiEditVerificationOutcome okOther;
        okOther.passed = true;
        okOther.status = QStringLiteral("verified");
        okOther.afterSha256 = otherSha;
        ledger.recordVerification(other, otherSha, QStringLiteral("edit_word_document"), okOther);
        QFile uf(upstream);
        if (uf.open(QIODevice::Append)) {
            uf.write("\nUPSTREAM_CHANGED\n");
            uf.close();
        }
        ledger.refreshStaleness();
        status = AiTargetVerificationLedger::classifyDeliveryStatus(
            ledger, true, false, false, true, false, &reason);
    } else if (scenario == QLatin1String("noop_mutation_no_verified")) {
        status = AiTargetVerificationLedger::classifyDeliveryStatus(
            ledger, true, false, false, true, false, &reason);
    } else if (scenario == QLatin1String("gate_no_actual_edit_docx")) {
        const QString beforePath = j.value(QStringLiteral("before_path")).toString();
        const QString afterPath = j.value(QStringLiteral("after_path")).toString();
        AiEditVerificationSpec spec;
        spec.domain = QStringLiteral("docx");
        spec.beforeFilePath = beforePath;
        spec.afterFilePath = afterPath;
        spec.expectedSha256Changed = true;
        spec.reportedChangeCount = 0;
        const AiEditVerificationOutcome ver = AiEditSelfVerificationGate::verifyEdit(spec);
        ledger.recordVerification(afterPath, ver.afterSha256, QStringLiteral("edit_word_document"), ver);
        status = AiTargetVerificationLedger::classifyDeliveryStatus(
            ledger, true, false, false, true, false, &reason);
        QJsonObject out;
        out[QStringLiteral("scenario")] = scenario;
        out[QStringLiteral("verification")] = ver.toJson();
        out[QStringLiteral("delivery_status")] = aiRunDeliveryStatusToString(status);
        out[QStringLiteral("reason")] = reason;
        out[QStringLiteral("ledger")] = ledger.toJson();
        return out;
    } else if (scenario == QLatin1String("empty_output_no_text")) {
        status = AiTargetVerificationLedger::classifyDeliveryStatus(
            ledger, false, false, false, false, false, &reason);
    } else if (scenario == QLatin1String("clarification_required")) {
        AiEditVerificationOutcome clar;
        clar.passed = false;
        clar.status = QStringLiteral("clarification_required");
        clar.clarificationPrompt = QStringLiteral("Select target handle");
        ledger.recordVerification(QStringLiteral("a.dwg"), QString(), QStringLiteral("modify_dwg_geometry"), clar);
        status = AiTargetVerificationLedger::classifyDeliveryStatus(
            ledger, true, false, false, true, false, &reason);
    } else {
        QJsonObject err;
        err[QStringLiteral("error")] = QStringLiteral("unknown_scenario: ") + scenario;
        return err;
    }

    QJsonObject out;
    out[QStringLiteral("scenario")] = scenario;
    out[QStringLiteral("delivery_status")] = aiRunDeliveryStatusToString(status);
    out[QStringLiteral("reason")] = reason;
    out[QStringLiteral("ledger")] = ledger.toJson();
    return out;
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("AiCoreW1IndependentQA"));

    QString inPath = QStringLiteral("in.json");
    QString outPath = QStringLiteral("out.json");
    if (argc >= 3) {
        inPath = QString::fromLocal8Bit(argv[1]);
        outPath = QString::fromLocal8Bit(argv[2]);
    }

    QFile input(inPath);
    if (!input.open(QIODevice::ReadOnly)) {
        return 2;
    }
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(input.readAll(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isArray()) {
        return 4;
    }
    const QJsonArray jobs = doc.array();

    AiAgentService s;
    QJsonArray out;

    for (const QJsonValue &v : jobs) {
        const QJsonObject j = v.toObject();
        const QString mode = j.value(QStringLiteral("mode")).toString();
        QJsonObject entry;

        if (mode == QLatin1String("env")) {
            const auto env = QProcessEnvironment::systemEnvironment();
            entry[QStringLiteral("probe_exe")] = QCoreApplication::applicationFilePath();
            entry[QStringLiteral("aicore_dll")] = loadedModulePath(L"AiCore.dll");
            entry[QStringLiteral("qt_core_dll")] = loadedModulePath(L"Qt6Core.dll");
            entry[QStringLiteral("env_aicore_dwg_core")] = env.value(QStringLiteral("AICORE_DWG_CORE"));
            entry[QStringLiteral("env_aicore_contracts_dir")] = env.value(QStringLiteral("AICORE_CONTRACTS_DIR"));
            entry[QStringLiteral("qt_version")] = QString::fromLatin1(qVersion());
        } else if (mode == QLatin1String("list")) {
            entry[QStringLiteral("defs")] = s.toolDefinitions();
            entry[QStringLiteral("all")] = s.openAiToolDefinitions(false, AiToolScope::All);
            entry[QStringLiteral("compact")] = s.openAiToolDefinitions(true, AiToolScope::All);
            QJsonObject g;
            for (const QJsonValue &dv : s.toolDefinitions()) {
                const QString name = dv.toObject().value(QStringLiteral("name")).toString();
                g[name] = QJsonArray::fromStringList(AiAgentService::groupsContainingTool(name).values());
            }
            entry[QStringLiteral("groups")] = g;
        } else if (mode == QLatin1String("auto")) {
            QStringList ext;
            for (const QJsonValue &e : j.value(QStringLiteral("ext")).toArray()) {
                ext << e.toString();
            }
            const auto groups = s.detectToolGroupsForContext(j.value(QStringLiteral("prompt")).toString(), ext);
            entry[QStringLiteral("groups")] = QJsonArray::fromStringList(groups.values());
            QJsonArray names;
            for (const QJsonValue &x : s.openAiToolDefinitionsForGroups(false, groups)) {
                names.append(x.toObject().value(QStringLiteral("function")).toObject().value(QStringLiteral("name")));
            }
            entry[QStringLiteral("names")] = names;
        } else if (mode == QLatin1String("excel")) {
            AiExcelWorkbookEvalReport r;
            QString err;
            const bool ok = AiExcelFormulaEvaluator::evaluateFile(j.value(QStringLiteral("file")).toString(), r, &err);
            entry = r.toJson();
            entry[QStringLiteral("call_ok")] = ok;
            entry[QStringLiteral("call_err")] = err;
            QJsonObject cells;
            for (auto it = r.cellsByAddress.begin(); it != r.cellsByAddress.end(); ++it) {
                cells[it.key()] = it.value().toJson();
            }
            entry[QStringLiteral("audit_cells")] = cells;
        } else if (mode == QLatin1String("tool")) {
            const QJsonObject args = j.value(QStringLiteral("args")).toObject();
            const QString name = j.value(QStringLiteral("name")).toString();
            entry = s.executeTool(name, args, AiToolExecutionContext::makeTrustedProgrammatic());
        } else if (mode == QLatin1String("delivery")) {
            entry = runDeliveryScenario(j);
        } else {
            entry[QStringLiteral("error")] = QStringLiteral("unknown_mode: ") + mode;
        }
        out.append(entry);
    }

    QFile f(outPath);
    if (!f.open(QIODevice::WriteOnly)) {
        return 3;
    }
    f.write(QJsonDocument(out).toJson(QJsonDocument::Compact));
    return 0;
}
