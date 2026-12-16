#include "AiAgentService.h"
#include "AiArchiveIndex.h"
#include "AiBimEngine.h"
#include "AiCadOfficeEngine.h"
#include "AiCronSchedule.h"
#include "AiDeliverableEngine.h"
#include "AiDomainGuide.h"
#include "AiDwgEngine.h"
#include "AiEngineeringTools.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "AiSchedulerManager.h"
#include "AiSessionStore.h"
#include "AiWordProEngine.h"

#ifdef AICORE_HAS_UI
#include "AiDrawingMarkupCanvas.h"
#include "AiDrawingMarkupModel.h"
#include "AiPlanReviewDialog.h"
#include "AiSessionsSidebar.h"
#include "AiSettingsDialog.h"
#include "AiTranscriptRenderer.h"
#endif

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

namespace {

class DemoHostBridge final : public IAiHostBridge
{
public:
    AiHostAppIdentity appIdentity() const override
    {
        AiHostAppIdentity id;
        id.settingsOrg = QStringLiteral("DemoCadApp");
        id.settingsApp = QStringLiteral("DemoAssistant");
        id.displayName = QStringLiteral("Demo CAD Assistant");
        id.pipePrefix = QStringLiteral("democad-ai");
        return id;
    }

    bool isHostReady() const override { return true; }
    QString currentUserDisplayName() const override { return QStringLiteral("Иван Инженеров"); }

    bool getDocumentInfo(int docId, AiHostDocumentInfo &out) const override
    {
        if (docId != 777) return false;
        out.id = 777;
        out.projectId = 42;
        out.code = QStringLiteral("DEMO-AR-01");
        out.name = QStringLiteral("План 1 этажа");
        out.extension = QStringLiteral("dwg");
        out.isCadDrawing = true;
        return true;
    }

    QString formatHostDocumentShortLabel(int docId) const override
    {
        if (docId == 777) return QStringLiteral("#777 DEMO-AR-01");
        return IAiHostBridge::formatHostDocumentShortLabel(docId);
    }
};

class DemoToolProvider final : public IAiToolProvider
{
public:
    QString providerId() const override { return QStringLiteral("demo_host"); }

    QJsonArray toolDefinitions() const override
    {
        QJsonArray arr;
        arr.append(QJsonObject{
            {"name", QStringLiteral("demo_ping_erp")},
            {"description", QStringLiteral("Demo ERP ping tool registered via IAiToolProvider.")},
            {"readOnly", true},
            {"category", QStringLiteral("demo")},
            {"inputSchema", QJsonObject{
                {"type", QStringLiteral("object")},
                {"properties", QJsonObject{
                    {"code", QJsonObject{{"type", QStringLiteral("string")}, {"description", QStringLiteral("Asset code")}}}
                }},
                {"required", QJsonArray{QStringLiteral("code")}}
            }}
        });
        arr.append(QJsonObject{
            {"name", QStringLiteral("get_context")},
            {"description", QStringLiteral("Custom host context override from DemoToolProvider.")},
            {"readOnly", true},
            {"category", QStringLiteral("context")},
            {"inputSchema", QJsonObject{{"type", QStringLiteral("object")}, {"properties", QJsonObject{}}}}
        });
        return arr;
    }

    QSet<QString> coreToolNames() const override { return {QStringLiteral("demo_ping_erp")}; }
    QHash<QString, QSet<QString>> toolGroups() const override
    {
        return {{QStringLiteral("demo_erp"), {QStringLiteral("demo_ping_erp")}}};
    }
    QStringList extraToolGroupOrder() const override { return {QStringLiteral("demo_erp")}; }
    QHash<QString, QString> toolGroupDescriptions() const override
    {
        return {{QStringLiteral("demo_erp"), QStringLiteral("Demo ERP integration tools")}};
    }

    bool handlesTool(const QString &toolName) const override
    {
        return toolName == QLatin1String("demo_ping_erp") || toolName == QLatin1String("get_context");
    }

    QJsonObject executeTool(const QString &toolName, const QJsonObject &arguments) override
    {
        if (toolName == QLatin1String("demo_ping_erp")) {
            return AiAgentService::makeOk(QJsonObject{
                {"pong", true},
                {"code", arguments.value(QStringLiteral("code")).toString()},
                {"host", AiHostRegistry::host()->appIdentity().settingsOrg}
            });
        }
        if (toolName == QLatin1String("get_context")) {
            return AiAgentService::makeOk(QJsonObject{
                {"mode", QStringLiteral("demo_custom_host")},
                {"user", AiHostRegistry::host()->currentUserDisplayName()}
            });
        }
        return AiAgentService::makeError(QStringLiteral("Unexpected tool"));
    }
};

} // namespace

class tst_AiCore : public QObject
{
    Q_OBJECT

private slots:
    void testStandaloneIdentityAndUniversalTools();
    void testCustomHostBridgeAndToolProviderPlugin();
    void testWordProStandaloneRoundtrip();
    void testExcelProStandaloneRoundtrip();
    void testDwgCoreStandaloneRoundtrip();
    void testIfcBimAndDeliverablesStandalone();
    void testEngineeringCalcNormsAndSqlGuard();
    void testArchiveIndexFts5Standalone();
    void testDlpPrivacyShieldStandalone();
    void testCronScheduleStandalone();
    void testLoopGuardAndNormalization();
#ifdef AICORE_HAS_UI
    void testAiCoreUiWidgetsStandalone();
#endif
};

void tst_AiCore::testStandaloneIdentityAndUniversalTools()
{
    QVERIFY(!AiHostRegistry::hasCustomHost());
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QCOMPARE(id.settingsOrg, QStringLiteral("AiCore"));
    QCOMPARE(id.settingsApp, QStringLiteral("AiAssistant"));

    AiAgentService svc;
    const QJsonArray defs = svc.toolDefinitions();
    QVERIFY2(defs.size() >= 50, qPrintable(QString("Expected >=50 universal tools, got %1").arg(defs.size())));

    QSet<QString> names;
    for (const QJsonValue &v : defs) {
        names.insert(v.toObject().value(QStringLiteral("name")).toString());
    }
    // Universal tools MUST be present
    QVERIFY(names.contains(QStringLiteral("build_gost_docx")));
    QVERIFY(names.contains(QStringLiteral("edit_word_document")));
    QVERIFY(names.contains(QStringLiteral("build_excel_pro")));
    QVERIFY(names.contains(QStringLiteral("inspect_dwg")));
    QVERIFY(names.contains(QStringLiteral("build_dwg_drawing")));
    QVERIFY(names.contains(QStringLiteral("audit_ifc_model")));
    QVERIFY(names.contains(QStringLiteral("generate_iul_docx")));
    QVERIFY(names.contains(QStringLiteral("engineering_calc")));
    QVERIFY(names.contains(QStringLiteral("manage_schedule")));
    QVERIFY(names.contains(QStringLiteral("list_attached_folder")));

    // VProject DB tools MUST NOT be present in standalone AiCore
    QVERIFY(!names.contains(QStringLiteral("list_projects")));
    QVERIFY(!names.contains(QStringLiteral("run_readonly_sql")));
    QVERIFY(!names.contains(QStringLiteral("list_correspondence")));

    const QJsonObject ctxRes = svc.executeTool(QStringLiteral("get_context"), QJsonObject{});
    QVERIFY(ctxRes.value(QStringLiteral("ok")).toBool());
    QCOMPARE(ctxRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("mode")).toString(),
             QStringLiteral("standalone"));

    const QJsonObject guideRes = svc.executeTool(QStringLiteral("get_domain_guide"), QJsonObject{{"topic", "all"}});
    QVERIFY(guideRes.value(QStringLiteral("ok")).toBool());
    QVERIFY(guideRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("guide")).toString().size() > 200);
}

void tst_AiCore::testCustomHostBridgeAndToolProviderPlugin()
{
    DemoHostBridge demoHost;
    DemoToolProvider demoProvider;

    AiHostRegistry::setHost(&demoHost);
    AiHostRegistry::registerToolProvider(&demoProvider);

    auto cleanup = qScopeGuard([&]() {
        AiHostRegistry::unregisterToolProvider(&demoProvider);
        AiHostRegistry::setHost(nullptr);
    });

    QVERIFY(AiHostRegistry::hasCustomHost());
    QCOMPARE(AiHostRegistry::host()->appIdentity().settingsOrg, QStringLiteral("DemoCadApp"));
    QCOMPARE(AiHostRegistry::host()->formatHostDocumentShortLabel(777), QStringLiteral("#777 DEMO-AR-01"));

    AiHostDocumentInfo docInfo;
    QVERIFY(AiHostRegistry::host()->getDocumentInfo(777, docInfo));
    QCOMPARE(docInfo.code, QStringLiteral("DEMO-AR-01"));

    AiAgentService svc;
    const QJsonArray defs = svc.toolDefinitions();
    int ctxCount = 0;
    bool hasPing = false;
    for (const QJsonValue &v : defs) {
        const QString n = v.toObject().value(QStringLiteral("name")).toString();
        if (n == QLatin1String("get_context")) ++ctxCount;
        if (n == QLatin1String("demo_ping_erp")) hasPing = true;
    }
    QCOMPARE(ctxCount, 1); // Host override replaces get_context in-place without duplicates
    QVERIFY(hasPing);
    QVERIFY(AiAgentService::allToolGroupIds().contains(QStringLiteral("demo_erp")));

    const QJsonObject pingRes = svc.executeTool(QStringLiteral("demo_ping_erp"), QJsonObject{{"code", "PUMP-01"}});
    QVERIFY(pingRes.value(QStringLiteral("ok")).toBool());
    QCOMPARE(pingRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("code")).toString(), QStringLiteral("PUMP-01"));
    QCOMPARE(pingRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("host")).toString(), QStringLiteral("DemoCadApp"));

    const QJsonObject ctxRes = svc.executeTool(QStringLiteral("get_context"), QJsonObject{});
    QVERIFY(ctxRes.value(QStringLiteral("ok")).toBool());
    QCOMPARE(ctxRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("mode")).toString(),
             QStringLiteral("demo_custom_host"));
}

void tst_AiCore::testWordProStandaloneRoundtrip()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString docPath = tmp.filePath(QStringLiteral("spec_gost.docx"));
    const QString revPath = tmp.filePath(QStringLiteral("spec_reviewed.docx"));

    AiAgentService svc;
    const QJsonObject buildRes = svc.executeTool(QStringLiteral("build_gost_docx"), QJsonObject{
        {"output_path", docPath},
        {"title", QStringLiteral("Пояснительная записка (Standalone)")},
        {"blocks", QJsonArray{
            QJsonObject{{"type", "heading"}, {"level", 1}, {"text", QStringLiteral("1. Общие положения")}},
            QJsonObject{{"type", "paragraph"}, {"text", QStringLiteral("Проектирование выполнено по СП 60.13330.2020 и ГОСТ Р 21.101-2020.")}},
            QJsonObject{{"type", "table"},
                        {"caption", QStringLiteral("Таблица 1 — Основные показатели")},
                        {"headers", QJsonArray{QStringLiteral("Показатель"), QStringLiteral("Значение")}},
                        {"rows", QJsonArray{QJsonArray{QStringLiteral("Мощность"), QStringLiteral("120 кВт")}}}}
        }}
    });
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(buildRes).toJson(QJsonDocument::Compact)));
    QVERIFY(QFileInfo::exists(docPath));

    const QJsonObject inspRes = svc.executeTool(QStringLiteral("inspect_word_structure"), QJsonObject{
        {"file_path", docPath}
    });
    QVERIFY2(inspRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(inspRes).toJson(QJsonDocument::Compact)));
    const QJsonObject inspObj = inspRes.value(QStringLiteral("result")).toObject();
    QVERIFY(inspObj.value(QStringLiteral("tables")).toArray().size() >= 1);

    const QJsonObject revRes = svc.executeTool(QStringLiteral("review_word_document"), QJsonObject{
        {"file_path", docPath},
        {"output_path", revPath},
        {"author", QStringLiteral("AiCore Reviewer")},
        {"comments", QJsonArray{
            QJsonObject{{"anchor_text", QStringLiteral("120 кВт")}, {"text", QStringLiteral("Уточнить коэффициент спроса")}}
        }}
    });
    QVERIFY2(revRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(revRes).toJson(QJsonDocument::Compact)));
    QVERIFY(QFileInfo::exists(revPath));
}

void tst_AiCore::testExcelProStandaloneRoundtrip()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString xlsxPath = tmp.filePath(QStringLiteral("boq_standalone.xlsx"));

    AiAgentService svc;
    const QJsonObject buildRes = svc.executeTool(QStringLiteral("build_excel_pro"), QJsonObject{
        {"output_path", xlsxPath},
        {"sheets", QJsonArray{
            QJsonObject{
                {"name", QStringLiteral("ВОР")},
                {"headers", QJsonArray{QStringLiteral("Поз."), QStringLiteral("Наименование"), QStringLiteral("Кол-во"), QStringLiteral("Цена"), QStringLiteral("Сумма")}},
                {"rows", QJsonArray{
                    QJsonArray{1, QStringLiteral("Труба Ду50"), 10, 500, QStringLiteral("=C2*D2")},
                    QJsonArray{2, QStringLiteral("Клапан Ду50"), 2, 3500, QStringLiteral("=C3*D3")},
                    QJsonArray{QStringLiteral(""), QStringLiteral("ИТОГО"), QStringLiteral(""), QStringLiteral(""), QStringLiteral("=SUM(E2:E3)")}
                }}
            }
        }}
    });
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(buildRes).toJson(QJsonDocument::Compact)));
    QVERIFY(QFileInfo::exists(xlsxPath));

    const QJsonObject inspRes = svc.executeTool(QStringLiteral("inspect_excel_structure"), QJsonObject{
        {"file_path", xlsxPath}
    });
    QVERIFY2(inspRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(inspRes).toJson(QJsonDocument::Compact)));

    const QJsonObject auditRes = svc.executeTool(QStringLiteral("audit_excel_formulas"), QJsonObject{
        {"file_path", xlsxPath}
    });
    QVERIFY2(auditRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(auditRes).toJson(QJsonDocument::Compact)));
}

void tst_AiCore::testDwgCoreStandaloneRoundtrip()
{
    const QString dwgCoreExe = AiDwgEngine::findDwgCoreExe();
    if (dwgCoreExe.isEmpty()) {
        QSKIP("AiDwgCore.exe not found in search paths; skipping DWG integration test.");
    }

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dwgPath = tmp.filePath(QStringLiteral("standalone_plan.dwg"));
    const QString modPath = tmp.filePath(QStringLiteral("standalone_plan_mod.dwg"));

    AiAgentService svc;
    const QJsonObject buildRes = svc.executeTool(QStringLiteral("build_dwg_drawing"), QJsonObject{
        {"output_path", dwgPath},
        {"format", QStringLiteral("A3")},
        {"orientation", QStringLiteral("landscape")},
        {"cad_script", QStringLiteral(
            "cad.layer('WALLS', 7);\n"
            "cad.rect(0, 0, 6000, 4000);\n"
            "cad.dim(0, 0, 6000, 0, -500);\n"
            "cad.text(3000, 2000, 'ПОМЕЩЕНИЕ 101', 250);\n"
        )},
        {"title_block", QJsonObject{
            {"code", QStringLiteral("AICORE-AR-01")},
            {"name", QStringLiteral("Тестовый план (Standalone)")},
            {"sheet", QStringLiteral("1")}
        }}
    });
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(buildRes).toJson(QJsonDocument::Compact)));
    QVERIFY(QFileInfo::exists(dwgPath));

    const QJsonObject inspRes = svc.executeTool(QStringLiteral("inspect_dwg"), QJsonObject{
        {"file_path", dwgPath}
    });
    QVERIFY2(inspRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(inspRes).toJson(QJsonDocument::Compact)));

    const QJsonObject modRes = svc.executeTool(QStringLiteral("modify_dwg_geometry"), QJsonObject{
        {"file_path", dwgPath},
        {"output_path", modPath},
        {"cad_script", QStringLiteral("cad.layer('EQUIP', 3); cad.circle(1500, 1500, 350);")}
    });
    QVERIFY2(modRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(modRes).toJson(QJsonDocument::Compact)));
    QVERIFY(QFileInfo::exists(modPath));

    const QJsonObject diffRes = svc.executeTool(QStringLiteral("diff_dwg_drawings"), QJsonObject{
        {"file_old", dwgPath},
        {"file_new", modPath}
    });
    QVERIFY2(diffRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(diffRes).toJson(QJsonDocument::Compact)));
}

void tst_AiCore::testIfcBimAndDeliverablesStandalone()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ifcPath = tmp.filePath(QStringLiteral("sample_mge.ifc"));
    {
        QFile f(ifcPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write(
            "ISO-10303-21;\n"
            "HEADER;\n"
            "FILE_DESCRIPTION(('ViewDefinition [CoordinationView_V2.0]'),'2;1');\n"
            "FILE_NAME('sample_mge.ifc','2026-12-15T12:00:00',('Author'),('Org'),'Pre','Orig','Auth');\n"
            "FILE_SCHEMA(('IFC4'));\n"
            "ENDSEC;\n"
            "DATA;\n"
            "#1=IFCPROJECT('0YvctVUKr0kugbFTf53O9L',$,'Standalone BIM',$,$,$,$,$,$);\n"
            "#2=IFCSITE('1YvctVUKr0kugbFTf53O9L',$,'Site 1',$,$,$,$,$,.ELEMENT.,$,$,$,$,$);\n"
            "#3=IFCBUILDING('2YvctVUKr0kugbFTf53O9L',$,'Building A',$,$,$,$,$,.ELEMENT.,$,$,$);\n"
            "#4=IFCBUILDINGSTOREY('3YvctVUKr0kugbFTf53O9L',$,'Level 1',$,$,$,$,$,.ELEMENT.,0.0);\n"
            "#5=IFCWALL('4YvctVUKr0kugbFTf53O9L',$,'Wall-01',$,'Masonry 250',$,$,'W01',.STANDARD.);\n"
            "#6=IFCSPACE('5YvctVUKr0kugbFTf53O9L',$,'101',$,'Office',$,$,'Office 101',.ELEMENT.,.INTERNAL.,0.0);\n"
            "ENDSEC;\n"
            "END-ISO-10303-21;\n");
    }

    AiAgentService svc;
    const QJsonObject auditIfc = svc.executeTool(QStringLiteral("audit_ifc_model"), QJsonObject{{"file_path", ifcPath}});
    QVERIFY2(auditIfc.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(auditIfc).toJson(QJsonDocument::Compact)));

    const QJsonObject boqIfc = svc.executeTool(QStringLiteral("extract_ifc_boq"), QJsonObject{{"file_path", ifcPath}});
    QVERIFY2(boqIfc.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(boqIfc).toJson(QJsonDocument::Compact)));

    const QString iulPath = tmp.filePath(QStringLiteral("iul_standalone.docx"));
    const QJsonObject iulRes = svc.executeTool(QStringLiteral("generate_iul_docx"), QJsonObject{
        {"files", QJsonArray{ifcPath}},
        {"output_path", iulPath},
        {"designation", QStringLiteral("001-26-АР-УЛ")},
        {"document_name", QStringLiteral("Информационно-удостоверяющий лист")}
    });
    QVERIFY2(iulRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(iulRes).toJson(QJsonDocument::Compact)));
    QVERIFY(QFileInfo::exists(iulPath));
}

void tst_AiCore::testEngineeringCalcNormsAndSqlGuard()
{
    AiAgentService svc;
    const QJsonObject calcRes = svc.executeTool(QStringLiteral("engineering_calc"), QJsonObject{
        {"mode", QStringLiteral("expression")},
        {"expression", QStringLiteral("(120 + 80) * 1.15")}
    });
    QVERIFY2(calcRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(calcRes).toJson(QJsonDocument::Compact)));
    QCOMPARE(qRound(calcRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("value")).toDouble()), 230);

    const QJsonObject normRes = svc.executeTool(QStringLiteral("audit_normative_references"), QJsonObject{
        {"text", QStringLiteral("Выполнено согласно СНиП 2.04.05-91* и ГОСТ Р 21.1101-2013.")}
    });
    QVERIFY2(normRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(normRes).toJson(QJsonDocument::Compact)));

    QString reason;
    QVERIFY(AiAgentService::isSafeReadOnlySql(QStringLiteral("SELECT id, name FROM docs LIMIT 10"), &reason));
    QVERIFY(!AiAgentService::isSafeReadOnlySql(QStringLiteral("DELETE FROM docs WHERE id = 1"), &reason));
    QVERIFY(!AiAgentService::isSafeReadOnlySql(QStringLiteral("SELECT 1; DROP TABLE docs"), &reason));
}

void tst_AiCore::testArchiveIndexFts5Standalone()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = tmp.filePath(QStringLiteral("archive_standalone.sqlite"));

    bool fts5 = false;
    QString err;
    QVERIFY2(AiArchiveIndex::ensureInitialized(dbPath, &fts5, &err), qPrintable(err));

    AiArchiveDocRecord rec;
    rec.docKey = QStringLiteral("file:1");
    rec.sourceType = QStringLiteral("file");
    rec.sourceId = 1;
    rec.projectId = 100;
    rec.projectName = QStringLiteral("Standalone Demo");
    rec.versionTag = QStringLiteral("v1");
    rec.code = QStringLiteral("ОВ-01");
    rec.title = QStringLiteral("Система приточной вентиляции П1");
    rec.extension = QStringLiteral("docx");
    rec.content = QStringLiteral("Расход воздуха установки П1 составляет 4500 м3/ч, рекуператор пластинчатый.");

    QVERIFY2(AiArchiveIndex::upsertDocuments({rec}, dbPath, &err), qPrintable(err));

    bool usedFts5 = false;
    const auto hits = AiArchiveIndex::search(QStringLiteral("рекуператор"), 100, QString(), QString(), 10, dbPath, &usedFts5, &err);
    QVERIFY2(!hits.isEmpty(), qPrintable(err));
    QCOMPARE(hits.first().code, QStringLiteral("ОВ-01"));
}

void tst_AiCore::testDlpPrivacyShieldStandalone()
{
    AiPrivacyConfig cfg;
    cfg.dlpMaskingScope = AiPrivacyScope::AllExternal;
    cfg.customProtectedTerms = {QStringLiteral("Проект Альфа-99")};

    AiDlpVault vault;
    vault.setMaskOptions(AiDlpMaskOptions::fromConfig(cfg));

    const QString original = QStringLiteral(
        "Заказчик ООО «СтройТест» (ИНН 7701234567), контакт: ivanov@example.com, "
        "тел. +7 (999) 123-45-67, объект Проект Альфа-99.");
    const QString masked = vault.maskText(original, cfg.customProtectedTerms);
    QVERIFY(masked != original);
    QVERIFY(!masked.contains(QStringLiteral("7701234567")));
    QVERIFY(!masked.contains(QStringLiteral("ivanov@example.com")));
    QVERIFY(!masked.contains(QStringLiteral("Проект Альфа-99")));

    const QString restored = vault.unmaskText(masked);
    QCOMPARE(restored, original);
}

void tst_AiCore::testCronScheduleStandalone()
{
    QString err;
    const AiCronExpression expr = AiCronExpression::parse(QStringLiteral("30 9 * * 1-5"), &err);
    QVERIFY2(expr.isValid(), qPrintable(err));
    const QDateTime from(QDate(2026, 12, 14), QTime(8, 0)); // Monday
    const QDateTime next = expr.nextOccurrenceAfter(from);
    QVERIFY(next.isValid());
    QCOMPARE(next, QDateTime(QDate(2026, 12, 14), QTime(9, 30)));
}

void tst_AiCore::testLoopGuardAndNormalization()
{
    AiToolLoopGuard guard;
    const QJsonObject args{{"file_path", QStringLiteral("C:/tmp/a.dwg")}};
    QCOMPARE(guard.checkBeforeExecute(QStringLiteral("inspect_dwg"), args).action, AiLoopGuardAction::Allow);
    QCOMPARE(guard.checkBeforeExecute(QStringLiteral("inspect_dwg"), args).action, AiLoopGuardAction::WarnRepeat);
    QCOMPARE(guard.checkBeforeExecute(QStringLiteral("inspect_dwg"), args).action, AiLoopGuardAction::BlockLoop);

    QStringList notes;
    const QJsonObject norm = AiAgentService::normalizeToolArguments(
        QStringLiteral("inspect_dwg"),
        QJsonObject{{"path", QStringLiteral("C:/tmp/test.dwg")}},
        &notes);
    QCOMPARE(norm.value(QStringLiteral("file_path")).toString(), QStringLiteral("C:/tmp/test.dwg"));
}

#ifdef AICORE_HAS_UI
void tst_AiCore::testAiCoreUiWidgetsStandalone()
{
    AiDrawingScene scene;
    scene.layoutName = QStringLiteral("Model");
    scene.imageWidth = 1000;
    scene.imageHeight = 800;

    AiDrawingMarkupCanvas canvas(false);
    canvas.setTool(AiDrawingMarkupCanvas::Tool::RectBox);
    QCOMPARE(canvas.tool(), AiDrawingMarkupCanvas::Tool::RectBox);

    AiStagedAction act;
    act.id = QStringLiteral("act1");
    act.toolName = QStringLiteral("build_gost_docx");
    act.summary = QStringLiteral("Создать пояснительную записку");
    act.arguments = QJsonObject{{"output_path", QStringLiteral("C:/demo/out.docx")}};
    const QList<AiDiffRow> diffRows = AiPlanReviewDialog::buildDiffRows(act);
    QVERIFY(!diffRows.isEmpty());

    QList<AiStagedAction> actions{act};
    AiPlanReviewDialog planDlg(&actions, false);
    QCOMPARE(planDlg.outcome(), AiPlanReviewDialog::Outcome::Closed);

    AiSessionsSidebar sidebar;
    sidebar.setVisible(false);
    QVERIFY(!sidebar.isVisible());
}
#endif

QTEST_MAIN(tst_AiCore)
#include "tst_AiCore.moc"
