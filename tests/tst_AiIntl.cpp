#include "AiDwgEngine.h"
#include "AiEngineeringTools.h"
#include "AiTestFixtures.h"
#include "intl/AiUnitCatalog.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

class tst_AiIntl : public QObject
{
    Q_OBJECT

private slots:
    void testInt01UnitCatalogParityAmbiguityTemperaturesAndFractionalFeet();
};

void tst_AiIntl::testInt01UnitCatalogParityAmbiguityTemperaturesAndFractionalFeet()
{
    QString err, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &err), qPrintable(err));

    auto runCSharpConvert = [&](const QJsonObject &reqBody) -> QJsonObject {
        QJsonObject step = reqBody;
        step.insert(QStringLiteral("op"), QStringLiteral("convert_units"));
        const QJsonObject batchResp = AiDwgEngine::runDwgBatch(QJsonArray{step});
        if (!batchResp.value(QStringLiteral("ok")).toBool()) return batchResp;
        const QJsonArray results = batchResp.value(QStringLiteral("result")).toObject()
            .value(QStringLiteral("results")).toArray();
        if (results.isEmpty()) return QJsonObject{{QStringLiteral("ok"), false}};
        const QJsonObject stepRes = results.first().toObject();
        return stepRes.value(QStringLiteral("ok")).toBool()
            ? stepRes.value(QStringLiteral("result")).toObject()
            : stepRes;
    };

    // 1. Cross-language C++ vs C# control vectors (negative temps, area, volume, compound, mass, power)
    struct VectorCase {
        double value;
        QString fromUnit;
        QString toUnit;
        AiUnitProfile profile;
        double expected;
        double tol;
    };
    const QList<VectorCase> vectors = {
        {-40.0, QStringLiteral("degC"), QStringLiteral("degF"), AiUnitProfile::StrictUnambiguous, -40.0, 1e-6},
        {-20.0, QStringLiteral("degC"), QStringLiteral("degF"), AiUnitProfile::StrictUnambiguous, -4.0, 1e-6},
        {10.0, QStringLiteral("delta_C"), QStringLiteral("delta_F"), AiUnitProfile::StrictUnambiguous, 18.0, 1e-6},
        {100.0, QStringLiteral("sq_ft"), QStringLiteral("m2"), AiUnitProfile::StrictUnambiguous, 9.290304, 1e-6},
        {10.0, QStringLiteral("gal_us"), QStringLiteral("gal_uk"), AiUnitProfile::StrictUnambiguous, 8.326741846, 1e-6},
        {10.0, QStringLiteral("hp_metric"), QStringLiteral("W"), AiUnitProfile::StrictUnambiguous, 7354.9875, 1e-4},
        {10.0, QStringLiteral("hp_mech"), QStringLiteral("W"), AiUnitProfile::StrictUnambiguous, 7456.9987158, 1e-4},
        {10.0, QStringLiteral("hp_elec"), QStringLiteral("W"), AiUnitProfile::StrictUnambiguous, 7460.0, 1e-4},
        {2.0, QStringLiteral("ton_short"), QStringLiteral("kg"), AiUnitProfile::StrictUnambiguous, 1814.36948, 1e-5},
        {2.0, QStringLiteral("ton_long"), QStringLiteral("kg"), AiUnitProfile::StrictUnambiguous, 2032.0938176, 1e-5},
        {1.0, QStringLiteral("ton_refrig"), QStringLiteral("kW"), AiUnitProfile::StrictUnambiguous, 3.516852842, 1e-6},
        {1.0, QStringLiteral("kW_m2"), QStringLiteral("btu_h_ft2"), AiUnitProfile::StrictUnambiguous, 316.99833, 1e-4},
        {1.0, QStringLiteral("W_mK"), QStringLiteral("btu_h_ft_F"), AiUnitProfile::StrictUnambiguous, 0.5777893, 1e-5}
    };

    for (const VectorCase &vc : vectors) {
        const AiUnitConversionResult cppRes = AiUnitCatalog::convert(vc.value, vc.fromUnit, vc.toUnit, vc.profile);
        QVERIFY2(cppRes.ok, qPrintable(cppRes.error));
        QVERIFY2(qAbs(cppRes.value - vc.expected) <= vc.tol,
                 qPrintable(QStringLiteral("%1 -> %2: got %3 expected %4").arg(vc.fromUnit, vc.toUnit).arg(cppRes.value).arg(vc.expected)));

        const QJsonObject csRes = runCSharpConvert(QJsonObject{
            {QStringLiteral("value"), vc.value},
            {QStringLiteral("from_unit"), vc.fromUnit},
            {QStringLiteral("to_unit"), vc.toUnit},
            {QStringLiteral("profile"), AiUnitCatalog::profileName(vc.profile)}
        });
        QVERIFY2(csRes.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QJsonDocument(csRes).toJson(QJsonDocument::Compact)));
        const double csVal = csRes.value(QStringLiteral("value")).toDouble();
        QVERIFY2(qAbs(csVal - cppRes.value) <= 1e-6,
                 qPrintable(QStringLiteral("C++/C# drift on %1 -> %2: %3 vs %4").arg(vc.fromUnit, vc.toUnit).arg(cppRes.value).arg(csVal)));
    }

    // 2. Absolute vs relative temperature mismatch & incompatible dimension refusal
    const AiUnitConversionResult tempMix = AiUnitCatalog::convert(10.0, QStringLiteral("delta_C"), QStringLiteral("degC"), AiUnitProfile::StrictUnambiguous);
    QCOMPARE(tempMix.ok, false);
    const QJsonObject csTempMix = runCSharpConvert(QJsonObject{
        {QStringLiteral("value"), 10.0}, {QStringLiteral("from_unit"), QStringLiteral("delta_C")}, {QStringLiteral("to_unit"), QStringLiteral("degC")}, {QStringLiteral("profile"), QStringLiteral("strict")}
    });
    QCOMPARE(csTempMix.value(QStringLiteral("ok")).toBool(), false);

    const AiUnitConversionResult badDim = AiUnitCatalog::convert(5.0, QStringLiteral("m"), QStringLiteral("kg"), AiUnitProfile::StrictUnambiguous);
    QCOMPARE(badDim.ok, false);

    const AiUnitConversionResult subZero = AiUnitCatalog::convert(-300.0, QStringLiteral("degC"), QStringLiteral("K"), AiUnitProfile::StrictUnambiguous);
    QCOMPARE(subZero.ok, false);

    // 3. Ambiguous units (hp, ton, gal, gpm, oz) & CAD Unitless trigger clarification in Strict mode,
    //    while explicit profiles resolve deterministically.
    for (const QString &amb : {QStringLiteral("hp"), QStringLiteral("ton"), QStringLiteral("gal"), QStringLiteral("gpm"), QStringLiteral("oz")}) {
        const AiUnitResolution sr = AiUnitCatalog::resolve(amb, AiUnitProfile::StrictUnambiguous);
        QCOMPARE(sr.ok, false);
        QCOMPARE(sr.ambiguous, true);
        QCOMPARE(sr.clarificationRequired, true);
        QVERIFY(sr.candidateIds.size() >= 2);
    }
    const AiUnitConversionResult hpMetric = AiUnitCatalog::convert(1.0, QStringLiteral("hp"), QStringLiteral("W"), AiUnitProfile::MetricIso);
    QVERIFY(hpMetric.ok);
    QCOMPARE(hpMetric.fromCanonicalId, QStringLiteral("hp_metric"));
    const AiUnitConversionResult hpUs = AiUnitCatalog::convert(1.0, QStringLiteral("hp"), QStringLiteral("W"), AiUnitProfile::ImperialUs);
    QVERIFY(hpUs.ok);
    QCOMPARE(hpUs.fromCanonicalId, QStringLiteral("hp_mech"));

    const AiUnitResolution cadUnitless = AiUnitCatalog::resolveCadInsUnits(QStringLiteral("Unitless"), AiUnitProfile::StrictUnambiguous);
    QCOMPARE(cadUnitless.ok, false);
    QCOMPARE(cadUnitless.clarificationRequired, true);

    const AiUnitResolution ifcMm = AiUnitCatalog::resolveIfcUnit(QStringLiteral("METRE"), QStringLiteral("MILLI"));
    QVERIFY(ifcMm.ok);
    QCOMPARE(ifcMm.canonicalId, QStringLiteral("mm"));

    // 4. Fractional feet-inches parity across C++, AiEngineeringTools tool, and C# UnitCatalog
    double m1 = 0.0;
    QVERIFY2(AiUnitCatalog::parseArchitecturalLength(QStringLiteral("10'-6 1/2\""), &m1, &err), qPrintable(err));
    QVERIFY(qAbs(m1 - 3.2131) < 1e-6);

    const QJsonObject csFt = runCSharpConvert(QJsonObject{
        {QStringLiteral("architectural_length"), QStringLiteral("10'-6 1/2\"")},
        {QStringLiteral("to_unit"), QStringLiteral("mm")}
    });
    QVERIFY2(csFt.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(csFt).toJson(QJsonDocument::Compact)));
    QVERIFY(qAbs(csFt.value(QStringLiteral("meters")).toDouble() - m1) < 1e-6);
    QVERIFY(qAbs(csFt.value(QStringLiteral("value")).toDouble() - 3213.1) < 1e-4);

    // 5. AiEngineeringTools::engineeringCalc integrates strict clarification & architectural_length
    const QJsonObject strictTool = AiEngineeringTools::engineeringCalc(QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("convert")},
        {QStringLiteral("value"), 10.0},
        {QStringLiteral("from_unit"), QStringLiteral("ton")},
        {QStringLiteral("to_unit"), QStringLiteral("kg")},
        {QStringLiteral("strict_units"), true}
    });
    QCOMPARE(strictTool.value(QStringLiteral("ok")).toBool(), false);
    QCOMPARE(strictTool.value(QStringLiteral("clarification_required")).toBool(), true);
}

QTEST_MAIN(tst_AiIntl)
#include "tst_AiIntl.moc"
