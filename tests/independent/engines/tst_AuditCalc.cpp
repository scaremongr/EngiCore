// Independent audit of the calculation engines (AiCalcRegistry, AiEngineeringSolver, engineering_calc modes,
// AiMepGraphCalcVerifier, AiMaterialCatalog, 3D mass properties). Expected values are hand calculations, published tables
// or definitions; none is taken from the engine. Slots named defect_* fail now on purpose; correct_* must pass.
#include <QtTest>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <cmath>
#include <functional>

#include "AiAgentService.h"
#include "AiEngineeringTools.h"
#include "engineering/AiCalcRegistry.h"
#include "engineering/AiEngineeringSolver.h"
#include "engineering/AiMaterialCatalog.h"
#include "engineering/AiMepGraphCalcVerifier.h"
#include "engineering/AiParametric3dEngine.h"
#include "intl/AiUnitCatalog.h"

namespace {
const double PI = std::acos(-1.0);
const double S3 = std::sqrt(3.0);
using J = QJsonObject;
using A = QJsonArray;

AiCalcResult reg(const char *proc, const J &in, const char *profile = "")
{
    return AiCalcRegistry::execute(QString::fromLatin1(proc), in, QString::fromLatin1(profile));
}
J nb(const char *script, const J &in = {}) { return AiEngineeringSolver::evaluateScript(QString::fromUtf8(script), in); }
bool okOf(const J &r) { return r.value("ok").toBool(); }
double val(const J &r, const char *key = "x") { return r.value("results").toObject().value(key).toObject().value("value").toDouble(std::nan("")); }
QString unit(const J &r, const char *key = "x") { return r.value("results").toObject().value(key).toObject().value("unit").toString(); }
bool near(double a, double b, double rel) { return std::fabs(a - b) <= rel * std::max(std::fabs(b), 1e-300); }
J calc(const J &args) { return AiEngineeringTools::engineeringCalc(args); }
J body(const J &r) { return r.value("result").toObject(); }
// Colebrook-White by fixed-point iteration
double colebrook(double re, double relK)
{
    double f = 0.02;
    for (int i = 0; i < 100; ++i) f = std::pow(-2.0 * std::log10(relK / 3.7 + 2.51 / (re * std::sqrt(f))), -2.0);
    return f;
}
AiMepSourceSegment seg(const char *id, AiVec3d a, AiVec3d b)
{
    AiMepSourceSegment s;
    s.segmentId = QString::fromLatin1(id);
    s.layer = QStringLiteral("P");
    s.startM = a;
    s.endM = b;
    return s;
}
}

#define NEAR(actual, expected, rel) \
    do { const double a_ = (actual), e_ = (expected); \
         QVERIFY2(near(a_, e_, rel), qPrintable(QStringLiteral("engine %1, expected %2").arg(a_, 0, 'g', 10).arg(e_, 0, 'g', 10))); } while (0)

class AuditCalc : public QObject
{
    Q_OBJECT
private slots:
    // The service stamps its own arguments (_access_mode, _channel ...) on every call: the user must not read about them.
    void serviceArgumentsAreNotReported()
    {
        AiAgentService svc;
        const QJsonObject r = svc.executeTool("engineering_calc", QJsonObject{{"procedure", "three_phase_current"},
            {"inputs", QJsonObject{{"P_kw", 15}, {"cos_phi", 0.9}, {"colour", "red"}}}}, AiToolExecutionContext::makeInteractiveChat(1, {}, true));
        const QByteArray text = QJsonDocument(r).toJson(QJsonDocument::Compact);
        QVERIFY2(r.value("ok").toBool() && text.contains("colour"), text);
        const QByteArray quote = QStringLiteral("«_").toUtf8();
        QVERIFY2(!text.contains(quote), text);
    }
    // ===================== notebook: defects =====================
    void defect_scriptMustNotAbortTheProcess_data();
    void defect_scriptMustNotAbortTheProcess();
    void defect_longExpressionMustNotOverflowTheStack_data();
    void defect_longExpressionMustNotOverflowTheStack();
    void defect_missingOperatorIsSilentlyDropped();
    void defect_continuationLineIsSilentlyDropped();
    void defect_digitGroupingIsReadAsUnitFactor();
    void defect_roundingWorksInMetresNotInDisplayedUnit();
    void defect_poleIsReportedAsRoot_data();
    void defect_poleIsReportedAsRoot();
    void defect_rootOutsideIntervalOrMissingIsReported_data();
    void defect_rootOutsideIntervalOrMissingIsReported();
    void defect_rootAbsoluteToleranceReturnsIntervalEnd();
    void defect_mechanismStiffnessMatrixIsSolved();
    void defect_differentListsCompareEqual();
    void defect_smallSiQuantitiesCompareEqual();
    void defect_nonFiniteResultIsOk_data();
    void defect_nonFiniteResultIsOk();
    void defect_listElementsHaveMixedUnitsWithoutLabels();
    void defect_vectorFunctionsDropDimensions();
    void defect_unreadableInputValueBecomesZero();
    void defect_celsiusConvertsToKelvinWithoutOffset();
    void defect_fractionalIndexIsRounded();
    // ===================== engineering_calc simple modes: defects =====================
    void defect_formulaMixesParametersThatDifferInCase();
    void defect_formulaTreatsAluminumAsCopper();
    void defect_formulaAcceptsEfficiencyAboveOne();
    void defect_convertIgnoresPrefixCase_data();
    void defect_convertIgnoresPrefixCase();
    void defect_defaultRoundingDestroysSmallValues_data();
    void defect_defaultRoundingDestroysSmallValues();
    void defect_logMeansDifferentThingsInTwoModes();
    void defect_tableSumGuessesUnreadableCells_data();
    void defect_tableSumGuessesUnreadableCells();
    // ===================== registry: defects =====================
    void defect_unreadableStringFallsBackToDefault_data();
    void defect_unreadableStringFallsBackToDefault();
    void defect_unknownInputNameIsIgnored_data();
    void defect_unknownInputNameIsIgnored();
    void defect_contradictoryInputsAreNotReported_data();
    void defect_contradictoryInputsAreNotReported();
    void defect_breakerRatingGivenAsTextDisablesTheCheck();
    void defect_mainBreakerBelowDesignCurrent();
    void defect_mainBreakerForSinglePhaseLoad();
    void defect_autoUpgradeClaimsCoordinationThatFails();
    void defect_phaseVoltageDoesNotMatchLineVoltage_data();
    void defect_phaseVoltageDoesNotMatchLineVoltage();
    void defect_steelBeamCatalogueOverstatesSections_data();
    void defect_steelBeamCatalogueOverstatesSections();
    void defect_beamPassesWithRealUtilisationAboveOne();
    void defect_shearStrengthIgnoresGivenSteelStrength();
    void defect_rafterAcceptsImpossibleLoadFactor();
    void defect_assumedPeSectionIsReportedAsManual();
    void defect_copperPipeUsesSteelDiameters();
    void defect_waterDensityIsClampedAbove120C();
    void defect_gost32144ProfileUses400V();
    void defect_infiniteResultIsOk();
    // ===================== MEP graph and verifier: defects =====================
    void defect_verticalPipeLengthIsLost();
    void defect_pipesAtDifferentElevationsAreJoined();
    void defect_verifierPassesBranchAboveDropLimit();
    void defect_verifierComparesPercentWithVolts();
    // ===================== materials and mass: defects =====================
    void defect_materialNameMatchesWrongDensity_data();
    void defect_materialNameMatchesWrongDensity();
    void defect_unknownMaterialGetsSteelMass();
    void defect_densityInGramsPerCm3IsTakenAsKgPerM3();
    void defect_cylinderMassIsThatOfAPolygonPrism();
    void defect_smallMassPrintsAsZero();

    // ===================== verified correct =====================
    void correct_notebookExpressions_data();
    void correct_notebookExpressions();
    void correct_notebookUnits_data();
    void correct_notebookUnits();
    void correct_notebookRefusals_data();
    void correct_notebookRefusals();
    void correct_solversOnKnownProblems();
    void correct_unitCatalogue_data();
    void correct_unitCatalogue();
    void correct_currents();
    void correct_voltageDrop();
    void correct_groupsSmallPanel();
    void correct_shortCircuit();
    void correct_shortCircuitTemperatureChangesTheTripVerdict();
    void correct_pipeHydraulicsAgainstColebrookAndPoiseuille();
    void correct_pipeSelectionKeepsItsLimits();
    void correct_ductAgainstColebrookAndHuebscher();
    void correct_heatLoss();
    void correct_beamForces_data();
    void correct_beamForces();
    void correct_beamSelfConsistentUtilisation();
    void correct_rafterAndFoundation();
    void correct_registryRefusals_data();
    void correct_registryRefusals();
    void correct_simpleFormulasAndTable();
    void correct_densities_data();
    void correct_densities();
    void correct_boxAndAssemblyInertia();
    void correct_planarGraphAndDeviation();
};

// ---------------------------------------------------------------- notebook defects
static int runChild(const QString &kind)
{
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--eval"), kind});
    if (!p.waitForFinished(20000)) { p.kill(); p.waitForFinished(); return -1; }
    return p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -2;
}

// AiEngineeringSolver.h promises a sandbox that returns {ok:false,error,line}. A script must never end the host process.
void AuditCalc::defect_scriptMustNotAbortTheProcess_data()
{
    QTest::addColumn<QString>("kind");
    for (const char *k : {"return", "break", "continue"}) QTest::newRow(k) << QString::fromLatin1(k);
}
void AuditCalc::defect_scriptMustNotAbortTheProcess()
{
    QFETCH(QString, kind);
    QCOMPARE(runChild(QStringLiteral("control")), 0);
    QVERIFY2(runChild(kind) == 0, "child process running the script was terminated by an uncaught exception");
}
void AuditCalc::defect_longExpressionMustNotOverflowTheStack_data()
{
    QTest::addColumn<QString>("kind");
    for (const char *k : {"sum", "paren"}) QTest::newRow(k) << QString::fromLatin1(k);
}
void AuditCalc::defect_longExpressionMustNotOverflowTheStack()
{
    QFETCH(QString, kind);
    QVERIFY2(runChild(kind) == 0, "child process crashed (stack overflow)");
}

// Algebra: M = x F with x=5, F=2 is 10 (implicit product) or a syntax error; it can never be 5.
void AuditCalc::defect_missingOperatorIsSilentlyDropped()
{
    const J r = nb("x=5; F=2\nM = x F\noutput('x',M)");
    QVERIFY2(!okOf(r) || near(val(r), 10, 1e-9), qPrintable(QStringLiteral("M = x F gives %1").arg(val(r))));
}
// Arithmetic: 1+2+3 = 6; a line that starts with '+' is either a continuation or an error.
void AuditCalc::defect_continuationLineIsSilentlyDropped()
{
    const J r = nb("a=1; b=2; c=3\nt = a\n  + b\n  + c\noutput('x',t)");
    QVERIFY2(!okOf(r) || near(val(r), 6, 1e-9), qPrintable(QStringLiteral("a + b + c gives %1").arg(val(r))));
}
// 1_500 is the usual digit grouping (Python, C#, Java, Rust): 1500. A bare number is not a unit.
void AuditCalc::defect_digitGroupingIsReadAsUnitFactor()
{
    const J r = nb("output('x',1_500+0)");
    QVERIFY2(!okOf(r) || near(val(r), 1500, 1e-9), qPrintable(QStringLiteral("1_500 gives %1").arg(val(r))));
}
// ceil(12.3 mm) = 13 mm.
void AuditCalc::defect_roundingWorksInMetresNotInDisplayedUnit()
{
    const J r = nb("output('x',ceil(12.3_mm),'mm')\noutput('y',round(1234.4_mm),'mm')");
    QVERIFY2(!okOf(r) || near(val(r), 13, 1e-9), qPrintable(QStringLiteral("ceil(12.3 mm) = %1 mm").arg(val(r))));
    NEAR(val(r, "y"), 1234, 1e-9);
}
// 1/(x-0.3) and tan(x) on [1,2] have a pole, not a zero, where the sign changes.
void AuditCalc::defect_poleIsReportedAsRoot_data()
{
    QTest::addColumn<QByteArray>("script");
    QTest::newRow("reciprocal") << QByteArray("output('x',solve_root(fn(x)=>1/(x-0.3),0,1))");
    QTest::newRow("tan") << QByteArray("output('x',solve_root(fn(x)=>tan(x),1,2))");
}
void AuditCalc::defect_poleIsReportedAsRoot()
{
    QFETCH(QByteArray, script);
    const J r = nb(script.constData());
    QVERIFY2(!okOf(r), qPrintable(QStringLiteral("no zero exists, engine returned %1").arg(val(r), 0, 'g', 12)));
}
// exp(-x) and 1/x have no zero at all; x^2-4 has none in the requested interval [3,5].
void AuditCalc::defect_rootOutsideIntervalOrMissingIsReported_data()
{
    QTest::addColumn<QByteArray>("script");
    QTest::newRow("exp") << QByteArray("output('x',solve_root(fn(x)=>exp(-x),0,1))");
    QTest::newRow("1/x") << QByteArray("output('x',solve_root(fn(x)=>1/x,1,2))");
    QTest::newRow("outside") << QByteArray("output('x',solve_root(fn(x)=>x^2-4,3,5))");
}
void AuditCalc::defect_rootOutsideIntervalOrMissingIsReported()
{
    QFETCH(QByteArray, script);
    const J r = nb(script.constData());
    QVERIFY2(!okOf(r), qPrintable(QStringLiteral("no root in the interval, engine returned %1").arg(val(r), 0, 'g', 12)));
}
// Side of a square bar with I = 0.005^4/12 m^4 is 0.005 m by definition.
void AuditCalc::defect_rootAbsoluteToleranceReturnsIntervalEnd()
{
    const J r = nb("output('x',solve_root(fn(b)=>b^4/12-0.005^4/12,0.001,0.1))");
    QVERIFY(okOf(r));
    NEAR(val(r), 0.005, 1e-3);
}
// Two bars in series without any support: K*(1,1,1)^T = 0, so K is singular (structural mechanics); no finite answer exists.
void AuditCalc::defect_mechanismStiffnessMatrixIsSolved()
{
    const J r = nb("k1=2.06e11*0.001/3\nk2=2.06e11*0.002/4\nK=[[k1,-k1,0],[-k1,k1+k2,-k2],[0,-k2,k2]]\n"
                   "u=solve_linear(K,[0,0,1000])\noutput('x',u[2])");
    QVERIFY2(!okOf(r), qPrintable(QStringLiteral("singular matrix solved: u = %1 m").arg(val(r))));
}
void AuditCalc::defect_differentListsCompareEqual()
{
    const J r = nb("assert([1,2]==[3,4],'lists')");
    QVERIFY2(!okOf(r) || !r.value("all_assertions_passed").toBool(), "assert([1,2]==[3,4]) passed");
}
// 1 mm4 differs from 0 mm4.
void AuditCalc::defect_smallSiQuantitiesCompareEqual()
{
    const J r = nb("assert(1_mm4==0_mm4,'I')");
    QVERIFY2(!r.value("all_assertions_passed").toBool(), "assert(1 mm4 == 0 mm4) passed");
}
// acos is defined on [-1,1]; the engine already refuses sqrt(-1) and ln(0), and mode 'expression' refuses acos(1.2).
void AuditCalc::defect_nonFiniteResultIsOk_data()
{
    QTest::addColumn<QByteArray>("script");
    QTest::newRow("acos") << QByteArray("output('x',acos(1.2))");
    QTest::newRow("overflow") << QByteArray("output('x',1e308*100)");
    QTest::newRow("max hides NaN") << QByteArray("output('x',max([5,acos(2)]))");
}
void AuditCalc::defect_nonFiniteResultIsOk()
{
    QFETCH(QByteArray, script);
    const J r = nb(script.constData());
    QVERIFY2(!okOf(r), "undefined value reported with ok=true");
}
// Both elements are 100 mm.
void AuditCalc::defect_listElementsHaveMixedUnitsWithoutLabels()
{
    const J r = nb("output('x',[100_mm, 100_mm+0_mm])");
    const A a = r.value("results").toObject().value("x").toArray();
    QVERIFY2(a.size() == 2 && a.at(0) == a.at(1), qPrintable(QStringLiteral("two equal lengths printed as %1 and %2")
             .arg(a.at(0).toDouble()).arg(a.at(1).toDouble())));
}
// |(3 mm, 4 mm)| = 5 mm = 0.005 m; a bare 0.005 with no unit loses the dimension the schema calls strict.
void AuditCalc::defect_vectorFunctionsDropDimensions()
{
    const J r = nb("output('x',norm([3_mm,4_mm]))\noutput('y',dot([2_kN],[3_m]))");
    QVERIFY2(!okOf(r) || (!unit(r).isEmpty() && !unit(r, "y").isEmpty()), "length and moment reported as dimensionless");
}
// "12,5" is 12.5 (the same tool family accepts a decimal comma) or an error; it is never 0.
void AuditCalc::defect_unreadableInputValueBecomesZero()
{
    const J r = nb("output('x',d*2,'mm')", J{{"d", J{{"value", "12,5"}, {"unit", "mm"}}}});
    QVERIFY2(!okOf(r) || near(val(r), 25, 1e-9), qPrintable(QStringLiteral("2*12,5 mm = %1 mm").arg(val(r))));
}
// Definition of the Celsius scale (SI Brochure): T/K = t/degC + 273.15. mode 'convert' of the same tool returns 293.15.
void AuditCalc::defect_celsiusConvertsToKelvinWithoutOffset()
{
    const J r = nb("output('x',to(20_degC,'K'))");
    QVERIFY2(!okOf(r) || near(val(r), 293.15, 1e-9), qPrintable(QStringLiteral("20 degC = %1 K").arg(val(r))));
}
void AuditCalc::defect_fractionalIndexIsRounded()
{
    QVERIFY2(!okOf(nb("a=[10,20,30]\noutput('x',a[1.5])")), "a[1.5] returned an element");
}

// ---------------------------------------------------------------- simple modes defects
// pi*(100^2-80^2)/4 = 2827.433
void AuditCalc::defect_formulaMixesParametersThatDifferInCase()
{
    const J r = calc(J{{"mode", "formula"}, {"expression", "pi*(D^2-d^2)/4"}, {"params", J{{"D", 100}, {"d", 80}}}});
    QVERIFY(!okOf(r) || near(body(r).value("value").toDouble(), 2827.433388, 1e-6));
}
// Aluminium resistivity is about 1.6 times that of copper (0.0282 against 0.0175 in the engine's own profile):
// sqrt3*20*0.0282*50/4*0.85 = 10.38 V. The registry accepts the word "aluminum"; this mode silently uses copper.
void AuditCalc::defect_formulaTreatsAluminumAsCopper()
{
    const J r = calc(J{{"mode", "formula"}, {"formula", "voltage_drop"},
                       {"params", J{{"I_a", 20}, {"L_m", 50}, {"S_mm2", 4}, {"material", "aluminum"}}}});
    if (!okOf(r)) return;
    NEAR(body(r).value("dU_v").toDouble(), S3 * 20 * 0.0282 * 50 / 4 * 0.85, 1e-3);
}
void AuditCalc::defect_formulaAcceptsEfficiencyAboveOne()
{
    const J r = calc(J{{"mode", "formula"}, {"formula", "three_phase_current"}, {"params", J{{"P_kw", 45}, {"eta", 92}}}});
    QVERIFY2(!okOf(r), qPrintable(QStringLiteral("eta=92 accepted, I=%1 A").arg(body(r).value("I_a").toDouble())));
}
// SI prefixes are case sensitive (SI Brochure, table 7): m = 1e-3, M = 1e6.
void AuditCalc::defect_convertIgnoresPrefixCase_data()
{
    QTest::addColumn<QString>("from"); QTest::addColumn<QString>("to"); QTest::addColumn<double>("expected");
    QTest::newRow("mW") << "mW" << "W" << 5e-3;
    QTest::newRow("mPa") << "mPa" << "Pa" << 5e-3;
    QTest::newRow("Mg") << "Mg" << "kg" << 5e3;
    QTest::newRow("mWt ru") << QStringLiteral("мВт") << QStringLiteral("Вт") << 5e-3;
}
void AuditCalc::defect_convertIgnoresPrefixCase()
{
    QFETCH(QString, from); QFETCH(QString, to); QFETCH(double, expected);
    const J r = calc(J{{"mode", "convert"}, {"value", 5}, {"from_unit", from}, {"to_unit", to}});
    if (!okOf(r)) return; // refusal is acceptable
    NEAR(body(r).value("raw_value").toDouble(), expected, 1e-9);
}
// 'value' and 'formatted' must keep the number: 2.5 mm2 = 2.5e-6 m2; b*h^3/12 = 0.05*0.1^3/12 = 4.1667e-6 m4.
void AuditCalc::defect_defaultRoundingDestroysSmallValues_data()
{
    QTest::addColumn<J>("args"); QTest::addColumn<double>("expected");
    QTest::newRow("2.5 mm2") << J{{"mode", "convert"}, {"value", 2.5}, {"from_unit", "mm2"}, {"to_unit", "m2"}} << 2.5e-6;
    QTest::newRow("0.4 mm2") << J{{"mode", "convert"}, {"value", 0.4}, {"from_unit", "mm2"}, {"to_unit", "m2"}} << 4e-7;
    QTest::newRow("inertia") << J{{"mode", "expression"}, {"expression", "0.05*0.1^3/12"}} << 0.05 * 0.001 / 12;
}
void AuditCalc::defect_defaultRoundingDestroysSmallValues()
{
    QFETCH(J, args); QFETCH(double, expected);
    NEAR(body(calc(args)).value("value").toDouble(), expected, 1e-3);
}
// Within one tool the same text must have one meaning.
void AuditCalc::defect_logMeansDifferentThingsInTwoModes()
{
    // The meaning must be the same in both modes; refusing the ambiguous name in both is the same meaning too.
    const J r = calc(J{{"mode", "expression"}, {"expression", "log(100)"}});
    const J s = nb("output('x',log(100))");
    QCOMPARE(okOf(r), okOf(s));
    if (!okOf(r)) return;
    const double e = body(r).value("value").toDouble();
    const double n = val(s);
    QVERIFY2(near(e, n, 1e-6), qPrintable(QStringLiteral("log(100): expression %1, notebook %2").arg(e).arg(n)));
}
// 10*100 = 1000; 1234.50+10 = 1244.50; 100+20% = 120. A cell that cannot be read must be reported.
void AuditCalc::defect_tableSumGuessesUnreadableCells_data()
{
    QTest::addColumn<J>("args"); QTest::addColumn<double>("expected");
    QTest::newRow("qty '10 pcs'") << J{{"mode", "table_sum"}, {"items", A{J{{"qty", QStringLiteral("10 шт")}, {"unit_price", 100}}}}} << 1000.0;
    QTest::newRow("price '1,234.50'") << J{{"mode", "table_sum"}, {"items", A{J{{"qty", 1}, {"unit_price", "1,234.50"}}, J{{"qty", 1}, {"unit_price", 10}}}}} << 1244.5;
    QTest::newRow("vat '20%'") << J{{"mode", "table_sum"}, {"vat_rate", "20%"}, {"items", A{J{{"qty", 1}, {"unit_price", 100}}}}} << 120.0;
}
void AuditCalc::defect_tableSumGuessesUnreadableCells()
{
    QFETCH(J, args); QFETCH(double, expected);
    const J r = calc(args);
    if (!okOf(r) || body(r).contains("warnings")) return;
    NEAR(body(r).value("grand_total_with_vat").toDouble(), expected, 1e-9);
}

// ---------------------------------------------------------------- registry defects
// Accept: refusal, a warning, or the hand-computed value.
#define REFUSE_WARN_OR(res, key, expected, rel) \
    do { if (!(res).ok || !(res).warnings.isEmpty()) return; NEAR((res).outputs.value(QStringLiteral(key)), expected, rel); } while (0)

void AuditCalc::defect_unreadableStringFallsBackToDefault_data()
{
    QTest::addColumn<QByteArray>("proc"); QTest::addColumn<J>("in"); QTest::addColumn<QString>("key"); QTest::addColumn<double>("expected");
    // I = P/(sqrt3 U cos)
    QTest::newRow("U '380 V'") << QByteArray("three_phase_current") << J{{"P_kw", 45}, {"U_v", QStringLiteral("380 В")}, {"cos_phi", 0.85}} << "I_a" << 45000 / (S3 * 380 * 0.85);
    QTest::newRow("cos '0,6'") << QByteArray("three_phase_current") << J{{"P_kw", 45}, {"cos_phi", "0,6"}, {"U_v", 400}} << "I_a" << 45000 / (S3 * 400 * 0.6);
    // single phase: 2*I*rho*L/S*cos/230, I = 3500/(230*0.85)
    QTest::newRow("phases '1ph'") << QByteArray("voltage_drop") << J{{"P_kw", 3.5}, {"L_m", 30}, {"S_mm2", 2.5}, {"phases", "1ph"}} << "dU_percent" << 2 * 3500.0 / 230 * 0.0175 * 30 / 2.5 / 230 * 100;
}
void AuditCalc::defect_unreadableStringFallsBackToDefault()
{
    QFETCH(QByteArray, proc); QFETCH(J, in); QFETCH(QString, key); QFETCH(double, expected);
    const AiCalcResult r = reg(proc.constData(), in);
    if (!r.ok || !r.warnings.isEmpty()) return;
    NEAR(r.outputs.value(key), expected, 5e-3);
}
void AuditCalc::defect_unknownInputNameIsIgnored_data()
{
    QTest::addColumn<QByteArray>("proc"); QTest::addColumn<J>("in"); QTest::addColumn<QString>("key"); QTest::addColumn<double>("expected");
    QTest::newRow("cosphi") << QByteArray("three_phase_current") << J{{"P_kw", 45}, {"cosphi", 0.5}, {"U_v", 400}} << "I_a" << 45000 / (S3 * 400 * 0.5);
    // Q = A/R*dT: wall 10/2*50=250, door 4/0.5*50=400, ceiling 20/2*50=500
    QTest::newRow("door and ceiling") << QByteArray("heat_loss_radiators")
        << J{{"wall_area_m2", 10}, {"R_wall", 2}, {"door_area_m2", 4}, {"R_door", 0.5}, {"ceiling_area_m2", 20}, {"R_ceiling", 2}, {"t_inside_c", 20}, {"t_outside_c", -30}}
        << "transmission_loss_w" << 1150.0;
    QTest::newRow("window beside items") << QByteArray("heat_loss_radiators")
        << J{{"envelope_items", A{J{{"area_m2", 10}, {"R_m2kw", 2}}}}, {"window_area_m2", 5}, {"R_window", 0.5}, {"t_inside_c", 20}, {"t_outside_c", -30}}
        << "transmission_loss_w" << 750.0;
}
void AuditCalc::defect_unknownInputNameIsIgnored()
{
    QFETCH(QByteArray, proc); QFETCH(J, in); QFETCH(QString, key); QFETCH(double, expected);
    const AiCalcResult r = reg(proc.constData(), in);
    if (!r.ok || !r.warnings.isEmpty()) return;
    NEAR(r.outputs.value(key), expected, 5e-3);
}
// The registry has status contradictory_inputs and uses it for I_a/P_kw; these pairs bypass it.
void AuditCalc::defect_contradictoryInputsAreNotReported_data()
{
    QTest::addColumn<QByteArray>("proc"); QTest::addColumn<J>("in"); QTest::addColumn<int>("allowedWarnings");
    QTest::newRow("L_m=5, L_mm=50000") << QByteArray("voltage_drop") << J{{"I_a", 10}, {"L_m", 5}, {"L_mm", 50000}, {"S_mm2", 2.5}} << 0;
    QTest::newRow("D_mm=50, D_m=0.1") << QByteArray("pipe_flow") << J{{"D_mm", 50}, {"D_m", 0.1}, {"V_ms", 1}} << 0;
    QTest::newRow("duct Q_m3h=1000, Q_m3s=1") << QByteArray("duct_aerodynamics_sizing") << J{{"Q_m3h", 1000}, {"Q_m3s", 1}, {"L_m", 10}} << 0;
    QTest::newRow("strip and pad load") << QByteArray("preliminary_structural_sizing")
        << J{{"element_type", "foundation"}, {"soil_R_kpa", 200}, {"linear_load_kn_m", 60}, {"axial_load_kn", 900}} << 1; // 1 = the constant disclaimer
}
void AuditCalc::defect_contradictoryInputsAreNotReported()
{
    QFETCH(QByteArray, proc); QFETCH(J, in); QFETCH(int, allowedWarnings);
    const AiCalcResult r = reg(proc.constData(), in);
    QVERIFY2(!r.ok || r.warnings.size() > allowedWarnings, "one of two contradictory inputs was dropped without a word");
}
// A 25 A breaker on 2.5 mm2 Cu (Iz=21 A) violates In<=Iz; the number 25 is refused, the usual text "C25" switches the check off.
void AuditCalc::defect_breakerRatingGivenAsTextDisablesTheCheck()
{
    auto run = [](const QJsonValue &in) {
        return reg("electrical_groups_load_drop", J{{"groups", A{J{{"P_kw", 5}, {"L_m", 10}, {"S_mm2", 2.5}, {"phases", 3}, {"cos_phi", 0.9}, {"mcb_a", in}}}}});
    };
    QVERIFY(!run(25).details.value("all_groups_coordinated_ok").toBool()); // control
    const AiCalcResult g = run(QStringLiteral("C25"));
    const AiCalcResult k = reg("short_circuit_phase_zero", J{{"L_m", 300}, {"S_mm2", 1.5}, {"mcb_a", "C25"}});
    QVERIFY2(!g.ok || !g.warnings.isEmpty() || !g.details.value("all_groups_coordinated_ok").toBool(), "mcb_a='C25' replaced by an automatic rating without a word");
    QVERIFY2(!k.ok || !k.warnings.isEmpty() || k.details.contains("instantaneous_trip_ok"), "trip check skipped without a word");
}
// Ib <= In (GOST R 50571.4.43 / IEC 60364-4-43, 433.1). 600 kW at 400 V, cos 0.9: Ib = 962 A; the answer is a 400 A breaker.
void AuditCalc::defect_mainBreakerBelowDesignCurrent()
{
    A g;
    for (int i = 0; i < 6; ++i) g.append(J{{"P_kw", 100}, {"L_m", 10}, {"S_mm2", 95}, {"phases", 3}, {"cos_phi", 0.9}});
    const AiCalcResult r = reg("electrical_groups_load_drop", J{{"groups", g}});
    if (!r.ok || !r.warnings.isEmpty()) return;
    const double ib = 600000 / (S3 * 400 * 0.9);
    QVERIFY2(r.outputs.value("recommended_main_mcb_a") >= ib,
             qPrintable(QStringLiteral("main breaker %1 A for Ib=%2 A, no warnings").arg(r.outputs.value("recommended_main_mcb_a")).arg(ib)));
}
// One 10 kW single-phase group at 230 V loads its phase with 43.5 A, so the main breaker carries 43.5 A too.
void AuditCalc::defect_mainBreakerForSinglePhaseLoad()
{
    const AiCalcResult r = reg("electrical_groups_load_drop",
        J{{"groups", A{J{{"P_kw", 10}, {"L_m", 10}, {"S_mm2", 16}, {"phases", 1}, {"cos_phi", 1}}}}});
    if (!r.ok || !r.warnings.isEmpty()) return;
    QVERIFY2(r.outputs.value("recommended_main_mcb_a") >= 10000.0 / 230,
             qPrintable(QStringLiteral("main breaker %1 A for a phase current of 43.5 A").arg(r.outputs.value("recommended_main_mcb_a"))));
}
// 220 kW: Ib=318 A, In=400 A, Iz=370 A. In<=Iz is false, but the text says the section was raised "to satisfy" it.
void AuditCalc::defect_autoUpgradeClaimsCoordinationThatFails()
{
    const AiCalcResult r = reg("electrical_groups_load_drop",
        J{{"auto_upgrade_cable", true}, {"groups", A{J{{"P_kw", 220}, {"L_m", 10}, {"S_mm2", 150}, {"phases", 3}, {"cos_phi", 1}}}}});
    QVERIFY(r.ok);
    const bool coordinated = r.details.value("all_groups_coordinated_ok").toBool();
    const QString w = r.warnings.join(' ');
    QVERIFY2(coordinated || !w.contains(QStringLiteral("для выполнения условия")) || w.contains(QStringLiteral("не выполн")), qPrintable(w));
}
// In a star system U_phase = U_line/sqrt3 (480 -> 277 V as in ANSI C84.1 480Y/277; 690 -> 398 V).
// Zloop by hand: R = 0.015+2*0.0175*10/16, X = 0.025+2*0.0008.
void AuditCalc::defect_phaseVoltageDoesNotMatchLineVoltage_data()
{
    QTest::addColumn<J>("in"); QTest::addColumn<QByteArray>("profile"); QTest::addColumn<double>("uLine");
    QTest::newRow("nec_us_480") << J{{"L_m", 10}, {"S_mm2", 16}} << QByteArray("nec_us_480") << 480.0;
    QTest::newRow("U_line_v=690") << J{{"L_m", 10}, {"S_mm2", 16}, {"U_line_v", 690}} << QByteArray("") << 690.0;
}
void AuditCalc::defect_phaseVoltageDoesNotMatchLineVoltage()
{
    QFETCH(J, in); QFETCH(QByteArray, profile); QFETCH(double, uLine);
    const AiCalcResult r = reg("short_circuit_phase_zero", in, profile.constData());
    const double z = std::hypot(0.015 + 2 * 0.0175 * 10 / 16, 0.025 + 2 * 0.0008);
    REFUSE_WARN_OR(r, "I_k1_a", 0.95 * uLine / S3 / z, 0.01);
}

// Published values: GOST 26020-83, table 1 (meganorm.ru/Data2/1/4294852/4294852643.htm), I-beams B1.
// 25B1 is absent there: 248x124x5x8, Ix=3537 cm4, Wx=285.3 cm3 (STO ASChM 20-93 size), which also follows from the geometry.
// 3 % is allowed; the row is chosen by a load that makes the engine select this profile.
void AuditCalc::defect_steelBeamCatalogueOverstatesSections_data()
{
    QTest::addColumn<QString>("name"); QTest::addColumn<double>("wx"); QTest::addColumn<double>("ix");
    QTest::newRow("12B1") << QStringLiteral("12Б1") << 43.8 << 257.0;
    QTest::newRow("14B1") << QStringLiteral("14Б1") << 63.3 << 435.0;
    QTest::newRow("16B1") << QStringLiteral("16Б1") << 87.8 << 689.0;
    QTest::newRow("18B1") << QStringLiteral("18Б1") << 120.1 << 1063.0;
    QTest::newRow("25B1") << QStringLiteral("25Б1") << 285.3 << 3537.0;
    QTest::newRow("30B1") << QStringLiteral("30Б1") << 427.0 << 6328.0;
}
static AiCalcResult beamForW(double w) // simply supported 1 m, moment only: M[kNm] = W*Ry*gc/1000, stress governed
{
    return reg("preliminary_structural_sizing", J{{"element_type", "beam"}, {"span_m", 4}, {"deflection_limit_ratio", 100},
               {"q_kn_m", w * 240 * 0.95 / 1000 * 8 / 16}});
}
void AuditCalc::defect_steelBeamCatalogueOverstatesSections()
{
    QFETCH(QString, name); QFETCH(double, wx); QFETCH(double, ix);
    for (double w = 30; w < 700; w *= 1.01) {
        const AiCalcResult r = beamForW(w);
        if (!r.ok || r.details.value("profile_designation").toString() != name) continue;
        const double w2 = r.details.value("W_provided_cm3").toDouble(), i2 = r.details.value("I_provided_cm4").toDouble();
        QVERIFY2(w2 <= wx * 1.03 && i2 <= ix * 1.03,
                 qPrintable(QStringLiteral("%1: engine W=%2 I=%3, table W=%4 I=%5").arg(name).arg(w2).arg(i2).arg(wx).arg(ix)));
        return;
    }
    QFAIL("profile not selected by any load");
}
// q=15.4 kN/m, L=6 m: M = qL^2/8 = 69.3 kNm. For the proposed 25B1 sigma = 69.3e3/285.3 = 242.9 MPa > 0.95*240 = 228 MPa.
void AuditCalc::defect_beamPassesWithRealUtilisationAboveOne()
{
    const AiCalcResult r = reg("preliminary_structural_sizing", J{{"element_type", "beam"}, {"span_m", 6}, {"q_kn_m", 15.4}, {"deflection_limit_ratio", 100}});
    QVERIFY(r.ok);
    if (r.details.value("profile_designation").toString() != QStringLiteral("25Б1")) return;
    const double real = 15.4 * 36 / 8 * 1000 / 285.3 / (0.95 * 240);
    QVERIFY2(real <= 1.0, qPrintable(QStringLiteral("25B1 proposed with utilisation %1, real %2").arg(r.outputs.value("strength_utilization")).arg(real)));
}
// SP 16.13330.2017: Rs = 0.58 Ry. Given Ry = 200 MPa, tau_allow = 0.58*200*0.95 = 110.2 MPa; Q = 50 kN on the reported section.
void AuditCalc::defect_shearStrengthIgnoresGivenSteelStrength()
{
    const AiCalcResult r = reg("preliminary_structural_sizing", J{{"element_type", "beam"}, {"span_m", 0.5}, {"P_point_kn", 100}, {"ry_mpa", 200}});
    QVERIFY(r.ok);
    NEAR(r.outputs.value("shear_utilization"), r.outputs.value("shear_stress_mpa") / (0.58 * 200 * 0.95), 0.01);
}
// A load factor cannot be negative; beams already require 1.0..1.5. Deflection utilisation comes out as -0.893.
void AuditCalc::defect_rafterAcceptsImpossibleLoadFactor()
{
    const AiCalcResult r = reg("preliminary_structural_sizing", J{{"element_type", "rafter"}, {"span_m", 5}, {"snow_load_kpa", 2}, {"gamma_f", -1}});
    QVERIFY2(!r.ok, qPrintable(QStringLiteral("gamma_f=-1 accepted, deflection utilisation %1").arg(r.outputs.value("deflection_utilization"))));
}
void AuditCalc::defect_assumedPeSectionIsReportedAsManual()
{
    const AiCalcResult r = reg("short_circuit_phase_zero", J{{"L_m", 50}, {"S_mm2", 50}});
    for (const AiCalcInputValue &v : r.resolvedInputs)
        if (v.name == QLatin1String("S_pe_mm2")) QVERIFY2(!v.provided && v.source != QLatin1String("manual"), "S_pe was assumed equal to S but is marked source=manual, provided=true");
}
// EN 1057 copper tube 28 mm: wall 0.9..1.5 mm, bore 25.0..26.2 mm. 27.1 mm is the bore of a GOST 3262 steel DN25 pipe.
void AuditCalc::defect_copperPipeUsesSteelDiameters()
{
    const AiCalcResult r = reg("hydraulic_pipe_sizing", J{{"Q_ls", 0.3}, {"L_m", 10}, {"pipe_material", "copper"}, {"fixed_dn_mm", 25}});
    if (!r.ok || !r.warnings.isEmpty()) return;
    QVERIFY2(r.outputs.value("d_inner_mm") <= 26.3, qPrintable(QStringLiteral("copper DN25 bore %1 mm").arg(r.outputs.value("d_inner_mm"))));
}
// Steam tables (IAPWS): saturated water at 150 C has 917 kg/m3. The accepted range is (0,150] C.
void AuditCalc::defect_waterDensityIsClampedAbove120C()
{
    const AiCalcResult r = reg("hydraulic_pipe_sizing", J{{"Q_ls", 0.5}, {"L_m", 10}, {"fluid_temp_c", 150}});
    if (!r.ok || !r.warnings.isEmpty()) return;
    NEAR(r.details.value("density_kg_m3").toDouble(), 917.0, 0.01);
}
// GOST 32144-2013, 4.2.2: the standard nominal low voltage is 220 V (phase-neutral) and 380 V (phase-phase).
void AuditCalc::defect_gost32144ProfileUses400V()
{
    AiCalcProfile p;
    QVERIFY(AiCalcRegistry::resolveProfile(QStringLiteral("gost_32144_2013"), &p));
    QCOMPARE(p.threePhaseVoltageV, 380.0);
    QCOMPARE(p.singlePhaseVoltageV, 220.0);
}
void AuditCalc::defect_infiniteResultIsOk()
{
    const AiCalcResult r = reg("three_phase_current", J{{"P_kw", 1e308}});
    QVERIFY2(!r.ok || std::isfinite(r.outputs.value("I_a")), "infinite current reported with ok=true");
}

// ---------------------------------------------------------------- MEP defects
// 10 m horizontal + 30 m riser = 40 m; 30 m plan with 40 m rise = 50 m (3-4-5 triangle). The schema takes [x,y,z].
void AuditCalc::defect_verticalPipeLengthIsLost()
{
    AiMepExtractOptions o; o.designReserveFactor = 1.0;
    const AiMepGraphResult g = AiMepGraphExtractor::extract({seg("a", {0, 0, 0}, {10, 0, 0}), seg("b", {10, 0, 0}, {10, 0, 30})}, {}, o);
    const AiMepGraphResult s = AiMepGraphExtractor::extract({seg("a", {0, 0, 0}, {30, 0, 40})}, {}, o);
    QVERIFY(g.ok && s.ok);
    QCOMPARE(s.components.first().rawSourceLengthM, 50.0);
    double sum = 0;
    for (const auto &c : g.components) sum += c.rawSourceLengthM;
    QCOMPARE(sum, 40.0);
}
void AuditCalc::defect_pipesAtDifferentElevationsAreJoined()
{
    const AiMepGraphResult g = AiMepGraphExtractor::extract({seg("a", {0, 0, 0}, {10, 0, 0}), seg("b", {10, 0, 3}, {20, 0, 3})});
    QVERIFY2(g.components.size() == 2, "ends 3 m apart in height were joined into one network");
}
static AiNormReferenceRecord norm()
{
    AiNormReferenceRecord n;
    n.normId = QStringLiteral("N"); n.publisher = QStringLiteral("P"); n.edition = QStringLiteral("2024");
    n.sourceRef = QStringLiteral("s"); n.scope = QStringLiteral("MEP"); n.confirmedSource = true;
    n.verifiedAtUtcIso = QDateTime::currentDateTimeUtc().addDays(-1).toString(Qt::ISODate);
    return n;
}
static AiMepVerificationProtocol verify(double ref, const QString &unitName)
{
    AiMepExtractOptions o; o.designReserveFactor = 1.0;
    AiMepBranchCalcInput in;
    in.componentId = 1;
    in.parameters = J{{"I_a", 50}, {"S_mm2", 4}, {"cos_phi", 1}};
    in.hasReferenceValue = true; in.referenceValue = ref; in.referenceUnit = unitName;
    return AiMepGraphCalcVerifier::verifyGraph(AiMepGraphExtractor::extract({seg("a", {0, 0, 0}, {100, 0, 0})}, {}, o), {in}, norm());
}
// By hand sqrt3*50*0.0175*100/4/400 = 9.47 %, above the 5 % limit the same calculation applies.
void AuditCalc::defect_verifierPassesBranchAboveDropLimit()
{
    const AiMepVerificationProtocol p = verify(9.47, QStringLiteral("%"));
    QCOMPARE(p.entries.size(), 1);
    QVERIFY(!p.entries.first().calcResult.warnings.isEmpty()); // the calculation itself noticed
    QVERIFY2(!p.allBranchesVerifiedPassed || !p.entries.first().reasons.isEmpty() || p.toMarkdownReport().contains(QStringLiteral("limit")),
             "9.47 % drop with a 5 % limit: verdict pass, no reason, nothing in the report");
}
// The drop is 37.9 V = 9.47 %. A reference of 9.47 V must not match.
void AuditCalc::defect_verifierComparesPercentWithVolts()
{
    const AiMepVerificationProtocol p = verify(9.47, QStringLiteral("V"));
    QVERIFY2(!p.allBranchesVerifiedPassed, "9.47 % accepted as equal to 9.47 V");
}

// ---------------------------------------------------------------- materials and mass defects
void AuditCalc::defect_materialNameMatchesWrongDensity_data()
{
    QTest::addColumn<QString>("name"); QTest::addColumn<double>("lo"); QTest::addColumn<double>("hi");
    QTest::newRow("acrylic glass") << QStringLiteral("Оргстекло") << 1170.0 << 1200.0;              // GOST 17622-72: 1.18-1.19 g/cm3
    QTest::newRow("expanded clay concrete") << QStringLiteral("Керамзитобетон") << 500.0 << 2000.0; // light concrete D500..D2000 (GOST 25820)
    QTest::newRow("AAC D400") << QStringLiteral("Газобетон D400") << 390.0 << 410.0;                // D400 means 400 kg/m3 (GOST 31360)
    QTest::newRow("AAC D600") << QStringLiteral("Газобетон D600") << 590.0 << 610.0;
    QTest::newRow("glass wool") << QStringLiteral("Стекловата") << 10.0 << 200.0;                    // GOST 10499: up to about 75 kg/m3
}
void AuditCalc::defect_materialNameMatchesWrongDensity()
{
    QFETCH(QString, name); QFETCH(double, lo); QFETCH(double, hi);
    AiMaterialSpec s;
    if (!AiMaterialCatalog::lookup(name, s)) return; // honest miss
    QVERIFY2(s.densityKgM3 >= lo && s.densityKgM3 <= hi,
             qPrintable(QStringLiteral("%1 resolved to %2, %3 kg/m3").arg(name, s.displayName).arg(s.densityKgM3)));
}
static J box(double x, double y, double z) { return J{{"name", "b"}, {"type", "box"}, {"size", A{x, y, z}}}; }
static bool build(const J &spec, AiParametric3dModel &m) { QString e; const bool ok = AiParametric3dEngine::buildFromJson(spec, m, &e); if (!ok) qWarning() << e; return ok; }

// Oak is about 700 kg/m3, never 7850. The only hint is material_spec.resolved_from_catalog=false inside mass_properties.
void AuditCalc::defect_unknownMaterialGetsSteelMass()
{
    AiParametric3dModel m;
    if (!build(J{{"name", "t"}, {"material", QStringLiteral("Дуб")}, {"parts", A{box(1000, 1000, 100)}}}, m)) return;
    const J s = m.toSummaryJson();
    if (s.contains("warnings") || s.value("mass_properties").toObject().contains("warnings")) return;
    QVERIFY2(m.totalMassKg < 100.0, qPrintable(QStringLiteral("0.1 m3 of oak weighs %1 kg, label %2").arg(m.totalMassKg).arg(m.primaryMaterialLabel)));
}
// Steel is 7.85 g/cm3; a "density" of 7.85 can only mean g/cm3 (or must be refused). 1 dm3 weighs 7.85 kg.
void AuditCalc::defect_densityInGramsPerCm3IsTakenAsKgPerM3()
{
    AiParametric3dModel m;
    if (!build(J{{"name", "t"}, {"material", "Steel"}, {"density", 7.85}, {"parts", A{box(100, 100, 100)}}}, m)) return;
    NEAR(m.totalMassKg, 7.85, 0.01);
}
// m = pi/4*d^2*L*rho = 61.654 kg for a shaft 100 x 1000 mm; 0.2 % is allowed (title block shows 61,7).
void AuditCalc::defect_cylinderMassIsThatOfAPolygonPrism()
{
    AiParametric3dModel m;
    QVERIFY(build(J{{"name", "t"}, {"material", "Steel"}, {"parts", A{J{{"name", "c"}, {"type", "cylinder"}, {"radius", 50}, {"height", 1000}}}}}, m));
    NEAR(m.totalMassKg, PI / 4 * 0.01 * 7850, 0.002);
}
void AuditCalc::defect_smallMassPrintsAsZero()
{
    const QString s = AiMaterialCatalog::formatMassForTitleBlock(0.0004, true);
    QVERIFY2(s != QLatin1String("0"), "a 0.4 g part gets mass 0 in the title block");
}

// ================================================================ verified correct
void AuditCalc::correct_notebookExpressions_data()
{
    QTest::addColumn<QByteArray>("e"); QTest::addColumn<double>("v");
    auto r = [](const char *e, double v) { QTest::newRow(e) << QByteArray(e) << v; };
    r("-2^2", -4); r("(-2)^2", 4); r("2^3^2", 512); r("2^-1", 0.5); r("2+3*4", 14); r("10-4-3", 3); r("16/4/2", 2); r("7%3", 1);
    r("2**10", 1024); r("sin(30_deg)", 0.5); r("cos(60_deg)", 0.5); r("atan2(1,1)", PI / 4); r("sqrt(16)", 4); r("cbrt(27)", 3);
    r("ln(e^2)", 2); r("log10(1000)", 3); r("exp(0)", 1); r("min(3,1,2)", 1); r("max([3,1,2])", 3); r("mean([1,2,6])", 3);
    r("det([[2,1],[1,3]])", 5); r("dot([1,2,3],[4,5,6])", 32); r("norm([3,4])", 5); r("1.5e3+1", 1501); r("round(2.345678,2)", 2.35);
}
void AuditCalc::correct_notebookExpressions()
{
    QFETCH(QByteArray, e); QFETCH(double, v);
    const J r = nb(("output('x'," + e + ")").constData());
    QVERIFY2(okOf(r), qPrintable(r.value("error").toString()));
    NEAR(val(r), v, 1e-12);
}
// Factors: SI Brochure and NIST SP 811.
void AuditCalc::correct_notebookUnits_data()
{
    QTest::addColumn<QByteArray>("e"); QTest::addColumn<QByteArray>("u"); QTest::addColumn<double>("v");
    auto r = [](const char *e, const char *u, double v) { QTest::newRow(e) << QByteArray(e) << QByteArray(u) << v; };
    r("12.5_kN*4200_mm", "kN*m", 52.5); r("1_kWh", "MJ", 3.6); r("1_in", "mm", 25.4); r("1_ft", "m", 0.3048); r("1_lb", "kg", 0.45359237);
    r("1_lbf", "N", 4.4482216152605); r("1_psi", "Pa", 6894.757293168); r("1_bar", "kPa", 100); r("1_kgf", "N", 9.80665); r("36_m3_h", "L/s", 10);
    r("100_kN/(200_mm*50_mm)", "MPa", 10); r("230_V/10_Ohm", "A", 23); r("230_V*10_A", "kW", 2.3); r("1000_kg_m3*g0*10_m", "kPa", 98.0665);
    r("5_kN/2_m^2", "kPa", 1.25); r("sqrt(9_m2)", "m", 3); r("180_deg", "rad", PI); r("2_h", "min", 120); r("1_t", "kg", 1000); r("1_cm4", "mm^4", 1e4);
    r("-5_mm", "m", -0.005); r("60_kN*3_m/(400_cm3)", "MPa", 450);
}
void AuditCalc::correct_notebookUnits()
{
    QFETCH(QByteArray, e); QFETCH(QByteArray, u); QFETCH(double, v);
    const J r = nb(("output('x'," + e + ",'" + u + "')").constData());
    QVERIFY2(okOf(r), qPrintable(r.value("error").toString()));
    NEAR(val(r), v, 1e-9);
}
void AuditCalc::correct_notebookRefusals_data()
{
    QTest::addColumn<QByteArray>("s");
    for (const char *s : {"x=10_kW+5_MPa", "x=5_mm+3", "x=1/0", "x=sqrt(-1)", "x=ln(0)", "x=3,5", "x=q+1", "x=(1+2", "x=to(5_mm,'kg')", "x=5_foo",
                          "x=sin(5_mm)", "x=solve_linear([[1,2],[2,4]],[1,2])", "x=solve_linear([[1,2]],[1])", "x=solve_root(fn(x)=>x^2+1,-1,1)",
                          "while(true){ x=1 }", "fn f(x){ return f(x) }\nf(1)", "x=[1,2][5]", "x=2_m^0.5", "x=1_mm<2", "x='a"})
        QTest::newRow(s) << QByteArray(s);
}
void AuditCalc::correct_notebookRefusals()
{
    QFETCH(QByteArray, s);
    const J r = nb(s.constData());
    QVERIFY(!okOf(r));
    QVERIFY(!r.value("error").toString().isEmpty());
}
void AuditCalc::correct_solversOnKnownProblems()
{
    // 2x+y-z=8, -3x-y+2z=-11, -2x+y+2z=-3 -> (2,3,-1), textbook example
    J r = nb("u=solve_linear([[2,1,-1],[-3,-1,2],[-2,1,2]],[8,-11,-3])\noutput('x',u[0]);output('y',u[1]);output('z',u[2])");
    NEAR(val(r, "x"), 2, 1e-12); NEAR(val(r, "y"), 3, 1e-12); NEAR(val(r, "z"), -1, 1e-12);
    NEAR(val(nb("output('x',solve_root(fn(x)=>x^3-x-2,1,2))")), 1.5213797068045676, 1e-9);
    NEAR(val(nb("output('x',solve_root(fn(x)=>cos(x)-x,0,1))")), 0.7390851332151607, 1e-9);
    const J c = nb("f=solve_root(fn(f)=>1/sqrt(f)+2*log10(0.0001/3.7+2.51/(1e5*sqrt(f))),0.005,0.1)\noutput('x',f)");
    NEAR(val(c), colebrook(1e5, 1e-4), 1e-7);
    // two equal spans under q: middle support moment -qL^2/8, by three moments: 2*(L+L)*M = -q(L^3+L^3)/4
    NEAR(val(nb("q=10;L=6\nM=solve_linear([[4*L]],[-q*2*L^3/4])\noutput('x',M[0])")), -45, 1e-12);
}
// NIST SP 811 / definitions
void AuditCalc::correct_unitCatalogue_data()
{
    QTest::addColumn<double>("v"); QTest::addColumn<QString>("a"); QTest::addColumn<QString>("b"); QTest::addColumn<double>("e");
    auto r = [](double v, const char *a, const char *b, double e) { QTest::newRow(qPrintable(QStringLiteral("%1 %2").arg(QString::fromUtf8(a), QString::fromUtf8(b)))) << v << QString::fromUtf8(a) << QString::fromUtf8(b) << e; };
    r(1, "Гкал/ч", "кВт", 1163); r(20, "C", "K", 293.15); r(-40, "°C", "°F", -40); r(212, "F", "C", 100); r(10, "м вод.ст.", "кПа", 98.0665);
    r(760, "мм рт.ст.", "кПа", 101.325); r(1, "кгс/см2", "бар", 0.980665); r(3.6, "м3/ч", "л/с", 1); r(1, "gal_us", "l", 3.785411784);
    r(1, "hp_mech", "W", 745.6998715822702); r(1, "лс", "Вт", 735.49875); r(1, "psi", "kPa", 6.894757293168); r(1, "ft2", "m2", 0.09290304);
    r(1, "acre", "m2", 4046.8564224); r(1, "cfm", "m3/h", 1.69901082); r(36, "km/h", "m/s", 10); r(1, "ton_refrig", "kW", 3.5168528);
    r(1, "atm", "bar", 1.01325); r(10, "delta_F", "delta_C", 5.555555556); r(1, "Гкал", "кВт*ч", 1163); r(1, "га", "м2", 1e4); r(1, "т/ч", "кг/с", 0.2777777778);
}
void AuditCalc::correct_unitCatalogue()
{
    QFETCH(double, v); QFETCH(QString, a); QFETCH(QString, b); QFETCH(double, e);
    const AiUnitConversionResult r = AiUnitCatalog::convert(v, a, b, AiUnitProfile::MetricIso);
    QVERIFY2(r.ok, qPrintable(r.error));
    NEAR(r.value, e, 1e-6);
}
void AuditCalc::correct_currents()
{
    AiCalcResult r = reg("three_phase_current", J{{"P_kw", 45}, {"U_v", 380}, {"cos_phi", 0.85}, {"eta", 0.92}});
    NEAR(r.outputs.value("I_a"), 45000 / (S3 * 380 * 0.85 * 0.92), 2e-4);
    NEAR(r.outputs.value("Q_kvar"), 45 / 0.92 * std::tan(std::acos(0.85)), 5e-4);
    r = reg("single_phase_current", J{{"P_kw", 2.2}, {"U_v", 220}, {"cos_phi", 1}});
    NEAR(r.outputs.value("I_a"), 10, 1e-6);
}
void AuditCalc::correct_voltageDrop()
{
    // three-phase: sqrt3*I*L*(rho_t/S*cos + x0*sin), rho_70 = 0.0175*(1+0.00393*50)
    AiCalcResult r = reg("voltage_drop", J{{"I_a", 100}, {"L_m", 100}, {"S_mm2", 35}, {"cos_phi", 0.8}, {"X0_ohm_per_km", 0.08}, {"temp_c", 70}, {"U_v", 400}});
    NEAR(r.outputs.value("dU_v"), S3 * 100 * 100 * (0.0175 * 1.1965 / 35 * 0.8 + 0.08e-3 * 0.6), 1e-3);
    // single-phase: factor 2
    r = reg("voltage_drop", J{{"I_a", 16}, {"L_mm", 20000}, {"S_mm2", 2.5}, {"cos_phi", 1}, {"phases", 1}, {"U_v", 230}});
    NEAR(r.outputs.value("dU_v"), 4.48, 1e-3);
    NEAR(r.outputs.value("dU_percent"), 1.95, 3e-3);
    const AiCalcResult al = reg("voltage_drop", J{{"I_a", 16}, {"L_m", 20}, {"S_mm2", 2.5}, {"cos_phi", 1}, {"phases", 1}, {"material", "al"}});
    NEAR(al.outputs.value("dU_v"), 4.48 * 0.0282 / 0.0175, 1e-3);
    QVERIFY(!reg("voltage_drop", J{{"I_a", 50}, {"L_m", 100}, {"S_mm2", 4}}).warnings.isEmpty()); // over 5 % warns
}
// 11 kW, 3 ph, 400 V, cos 0.85: Ib=18.68 A; In=25 A; 4 mm2 Cu: Iz=27 A (PUE table 1.3.4, one three-core cable). 2.5 mm2 (21 A) must fail.
void AuditCalc::correct_groupsSmallPanel()
{
    for (double s : {4.0, 2.5}) {
        const AiCalcResult r = reg("electrical_groups_load_drop", J{{"groups", A{J{{"P_kw", 11}, {"L_m", 30}, {"S_mm2", s}, {"phases", 3}, {"cos_phi", 0.85}}}}, {"panel_U_v", 400}});
        const J g = r.details.value("groups").toArray().first().toObject();
        NEAR(g.value("I_a").toDouble(), 11000 / (S3 * 400 * 0.85), 1e-3);
        QCOMPARE(g.value("coordination_ok").toBool(), s > 3.0);
        QCOMPARE(g.value("recommended_s_mm2").toDouble(), 4.0);
        QCOMPARE(r.warnings.isEmpty(), s > 3.0);
    }
}
// 400 kVA, uk 4.5 %, 60 m 16 mm2 Cu: Zt = 0.045*400^2/400e3 = 18 mOhm, R/Z = 0.3 as the engine documents by its split.
void AuditCalc::correct_shortCircuit()
{
    const AiCalcResult r = reg("short_circuit_phase_zero", J{{"transformer_kva", 400}, {"transformer_uk_pct", 4.5}, {"L_m", 60}, {"S_mm2", 16}, {"mcb_a", 63}, {"mcb_curve", "C"}});
    const double rt = 0.018 * 0.3, xt = std::sqrt(0.018 * 0.018 - rt * rt), rc = 0.0175 * 60 / 16, xc = 0.0048;
    NEAR(r.outputs.value("I_k1_a"), 0.95 * 230 / std::hypot(rt + 2 * rc, xt + 2 * xc), 1e-3);
    NEAR(r.outputs.value("I_k3_a"), 1.05 * 400 / S3 / std::hypot(rt + rc, xt + xc), 1e-3);
    QVERIFY(r.details.value("instantaneous_trip_ok").toBool()); // 1569 A > 1.1*10*63 = 693 A
}
// L=80 m, 2.5 mm2 Cu, C16 (needs 1.1*10*16 = 176 A). By hand: 192 A at 20 C, 161 A at 70 C. Both values are right;
// the default is 20 C, so the optimistic verdict is the default one (see the report, question).
void AuditCalc::correct_shortCircuitTemperatureChangesTheTripVerdict()
{
    for (double t : {20.0, 70.0}) {
        const AiCalcResult r = reg("short_circuit_phase_zero", J{{"L_m", 80}, {"S_mm2", 2.5}, {"mcb_a", 16}, {"mcb_curve", "C"}, {"temp_c", t}});
        const double rc = 0.0175 * (1 + 0.00393 * (t - 20)) * 80 / 2.5;
        NEAR(r.outputs.value("I_k1_a"), 0.95 * 230 / std::hypot(0.015 + 2 * rc, 0.025 + 2 * 0.0064), 1e-3);
        QCOMPARE(r.details.value("instantaneous_trip_ok").toBool(), t < 50);
    }
}
void AuditCalc::correct_pipeHydraulicsAgainstColebrookAndPoiseuille()
{
    // steel DN32 (35.9 mm), 1 l/s, 15 C, k=0.2 mm. Altshul against Colebrook, 5 % allowed
    AiCalcResult r = reg("hydraulic_pipe_sizing", J{{"Q_ls", 1}, {"L_m", 10}, {"system_kind", "cold_water"}, {"fixed_dn_mm", 32}});
    const double d = 0.0359, v = 0.001 / (PI * d * d / 4), re = v * d / 1.139e-6;
    NEAR(r.outputs.value("velocity_ms"), v, 1e-3);
    NEAR(r.outputs.value("unit_head_loss_pa_m"), colebrook(re, 0.2 / 35.9) / d * 999.1 * v * v / 2, 0.05);
    // laminar: dp/L = 128 mu Q/(pi d^4)
    r = reg("hydraulic_pipe_sizing", J{{"Q_ls", 0.01}, {"L_m", 10}, {"system_kind", "cold_water"}, {"fixed_dn_mm", 15}});
    // GOST 3262-75, ordinary DN15 pipe: 21.3x2.8 mm, bore 15.7 mm (the first version of this test took 16 mm from the engine)
    NEAR(r.outputs.value("unit_head_loss_pa_m"), 128 * 999.1 * 1.139e-6 * 1e-5 / (PI * std::pow(0.0157, 4)), 2e-3);
    // heating: G = Q/(c dT): 10 kW, 20 K, 70 C -> 0.1194 kg/s -> 0.1221 l/s
    r = reg("hydraulic_pipe_sizing", J{{"Q_kw", 10}, {"delta_t_k", 20}, {"L_m", 10}});
    NEAR(r.outputs.value("flow_ls"), 10 / (4.19 * 20) / 977.8 * 1000, 5e-3);
}
void AuditCalc::correct_pipeSelectionKeepsItsLimits()
{
    int checked = 0;
    for (const char *mat : {"steel", "ppr"})
        for (double q = 0.02; q < 60; q *= 1.7) {
            const AiCalcResult r = reg("hydraulic_pipe_sizing", J{{"Q_ls", q}, {"L_m", 10}, {"pipe_material", mat}, {"system_kind", "cold_water"}});
            if (!r.ok) continue;
            const double d = r.outputs.value("d_inner_mm") / 1000;
            QVERIFY(q / 1000 / (PI * d * d / 4) <= 1.5 * 1.002);
            QVERIFY(r.outputs.value("unit_head_loss_pa_m") <= 250);
            ++checked;
        }
    QVERIFY(checked >= 25);
}
void AuditCalc::correct_ductAgainstColebrookAndHuebscher()
{
    AiCalcResult r = reg("duct_aerodynamics_sizing", J{{"Q_m3h", 1000}, {"L_m", 10}});
    QCOMPARE(r.outputs.value("selected_diameter_mm"), 315.0);
    const double d = 0.315, v = 1000 / 3600.0 / (PI * d * d / 4);
    NEAR(r.outputs.value("velocity_ms"), v, 2e-3);
    NEAR(r.outputs.value("friction_loss_pa"), colebrook(v * d / 1.506e-5, 0.1 / 315) / d * 1.204 * v * v / 2 * 10, 0.05);
    // ASHRAE Fundamentals, circular equivalent of 500x300: 420 mm; hydraulic diameter 2ab/(a+b) = 375 mm
    r = reg("duct_aerodynamics_sizing", J{{"Q_m3h", 2000}, {"L_m", 10}, {"shape", "rectangular"}, {"fixed_width_mm", 500}, {"fixed_height_mm", 300}});
    NEAR(r.outputs.value("equivalent_diameter_mm"), 420, 2e-3);
    NEAR(r.outputs.value("hydraulic_diameter_mm"), 375, 1e-6);
}
void AuditCalc::correct_heatLoss()
{
    const AiCalcResult r = reg("heat_loss_radiators", J{{"envelope_items", A{J{{"area_m2", 10}, {"R_m2kw", 2}}, J{{"area_m2", 3}, {"U_w_m2k", 1.5}, {"add_coeff", 0.1}}}},
        {"t_inside_c", 20}, {"t_outside_c", -30}, {"room_volume_m3", 50}, {"air_changes_h", 1}, {"reserve_coeff", 1.0}, {"section_nominal_w", 180}, {"t_supply_c", 75}, {"t_return_c", 55}});
    const double tr = 250 + 3 * 1.5 * 1.1 * 50, inf = 1.204 * 1005 / 3600 * 50 * 50;
    NEAR(r.outputs.value("transmission_loss_w"), tr, 1e-3);
    NEAR(r.outputs.value("infiltration_loss_w"), inf, 2e-3);
    const double sec = 180 * std::pow(45.0 / 70, 1.3);
    NEAR(r.outputs.value("section_power_w"), sec, 1e-3);
    QCOMPARE(r.outputs.value("sections_required"), std::ceil((tr + inf) / sec));
}
// Handbook coefficients: q=10 kN/m, L=6 m; P=10 kN at midspan (cantilever: at the end)
void AuditCalc::correct_beamForces_data()
{
    QTest::addColumn<QString>("sup"); QTest::addColumn<int>("n"); QTest::addColumn<double>("mq"); QTest::addColumn<double>("vq"); QTest::addColumn<double>("mp"); QTest::addColumn<double>("vp");
    QTest::newRow("simple") << "simply_supported" << 1 << 45.0 << 30.0 << 15.0 << 5.0;
    QTest::newRow("cantilever") << "cantilever" << 1 << 180.0 << 60.0 << 60.0 << 10.0;
    QTest::newRow("fixed") << "fixed_fixed" << 1 << 30.0 << 30.0 << 7.5 << 5.0;
    QTest::newRow("propped") << "fixed_pinned" << 1 << 45.0 << 37.5 << 11.25 << 6.88;
    QTest::newRow("two spans") << "multi_span" << 2 << 45.0 << 37.5 << 11.25 << 6.88;
    QTest::newRow("three spans") << "multi_span" << 3 << 36.0 << 36.0 << 10.5 << 6.75;
}
void AuditCalc::correct_beamForces()
{
    QFETCH(QString, sup); QFETCH(int, n); QFETCH(double, mq); QFETCH(double, vq); QFETCH(double, mp); QFETCH(double, vp);
    J in{{"element_type", "beam"}, {"span_m", 6}, {"support_condition", sup}, {"span_count", n}, {"q_kn_m", 10}, {"deflection_limit_ratio", 100}};
    AiCalcResult r = reg("beam_sizing", in);
    QVERIFY(r.ok);
    NEAR(r.outputs.value("M_max_knm"), mq, 1e-3); NEAR(r.outputs.value("Q_max_kn"), vq, 1e-3);
    in.remove("q_kn_m"); in.insert("P_point_kn", 10);
    r = reg("beam_sizing", in);
    NEAR(r.outputs.value("M_max_knm"), mp, 1e-3); NEAR(r.outputs.value("Q_max_kn"), vp, 1e-3);
}
// f = 5 q L^4/(384 E I); I_req for L/250 with the characteristic load q/1.15
void AuditCalc::correct_beamSelfConsistentUtilisation()
{
    const AiCalcResult r = reg("beam_sizing", J{{"span_m", 6}, {"q_kn_m", 10}});
    NEAR(r.outputs.value("I_required_cm4"), 5 * 10000 / 1.15 * std::pow(6, 4) / (384 * 2.06e11) / (6.0 / 250) * 1e8, 1e-3);
    NEAR(r.outputs.value("W_required_cm3"), 45e3 / 228, 1e-3);
    QVERIFY(r.outputs.value("deflection_utilization") <= 1 && r.outputs.value("strength_utilization") <= 1);
}
void AuditCalc::correct_rafterAndFoundation()
{
    // vertical load on plan 2+0.5/cos30, step 0.6 m, span 5 m: M = q l^2/8
    AiCalcResult r = reg("rafter_sizing", J{{"span_m", 5}, {"snow_load_kpa", 2}, {"roof_slope_deg", 30}, {"rafter_spacing_m", 0.6}});
    NEAR(r.outputs.value("M_max_knm"), (2 + 0.5 / std::cos(PI / 6)) * 0.6 * 25 / 8, 2e-3);
    r = reg("rafter_sizing", J{{"span_m", 4}, {"snow_load_kpa", 1.8}, {"roof_slope_deg", 45}});
    QCOMPARE(r.details.value("snow_mu").toDouble(), 0.5); // SP 20.13330, B.1: linear between 30 and 60 degrees
    r = reg("foundation_sizing", J{{"soil_R_kpa", 200}, {"linear_load_kn_m", 60}, {"foundation_depth_m", 1.2}});
    NEAR(r.outputs.value("selected_width_m"), 0.35, 1e-9);
    NEAR(r.outputs.value("actual_pressure_kpa"), 60 / 0.35 + 24, 1e-3);
    r = reg("foundation_sizing", J{{"soil_R_kpa", 200}, {"axial_load_kn", 900}, {"foundation_depth_m", 1.2}});
    NEAR(r.outputs.value("selected_width_m"), 2.3, 1e-9); // sqrt(900/176) = 2.261
}
void AuditCalc::correct_registryRefusals_data()
{
    QTest::addColumn<QByteArray>("p"); QTest::addColumn<J>("in");
    auto r = [](const char *n, const char *p, const J &in) { QTest::newRow(n) << QByteArray(p) << in; };
    r("P=0", "three_phase_current", {{"P_kw", 0}}); r("P<0", "three_phase_current", {{"P_kw", -1}}); r("cos>1", "three_phase_current", {{"P_kw", 1}, {"cos_phi", 1.2}});
    r("eta=92", "three_phase_current", {{"P_kw", 1}, {"eta", 92}}); r("no P", "three_phase_current", {}); r("phases=2", "voltage_drop", {{"I_a", 1}, {"L_m", 1}, {"S_mm2", 1}, {"phases", 2}});
    r("I vs P", "voltage_drop", {{"I_a", 100}, {"P_kw", 1}, {"L_m", 1}, {"S_mm2", 1}}); r("iron", "voltage_drop", {{"I_a", 1}, {"L_m", 1}, {"S_mm2", 1}, {"material", "fe"}});
    r("V vs Q", "pipe_flow", {{"D_mm", 50}, {"V_ms", 1}, {"Q_m3h", 100}}); r("D=0", "pipe_flow", {{"D_mm", 0}, {"V_ms", 1}});
    r("R vs U", "heat_loss_radiators", {{"wall_area_m2", 1}, {"R_wall", 2}, {"U_wall", 2}, {"t_outside_c", -10}}); r("warmer outside", "heat_loss_radiators", {{"wall_area_m2", 1}, {"R_wall", 2}, {"t_outside_c", 30}});
    r("empty groups", "electrical_groups_load_drop", {{"groups", A{}}}); r("curve K", "short_circuit_phase_zero", {{"L_m", 1}, {"S_mm2", 1}, {"mcb_curve", "K"}});
    r("Q_ls vs Q_m3h", "hydraulic_pipe_sizing", {{"Q_ls", 1}, {"Q_m3h", 1}, {"L_m", 1}}); r("too much flow", "hydraulic_pipe_sizing", {{"Q_ls", 5000}, {"L_m", 1}});
    r("one side", "duct_aerodynamics_sizing", {{"Q_m3h", 1}, {"L_m", 1}, {"shape", "rect"}, {"fixed_width_mm", 100}}); r("beam 40 m", "beam_sizing", {{"span_m", 40}, {"q_kn_m", 1}});
    r("weak soil", "foundation_sizing", {{"soil_R_kpa", 25}, {"linear_load_kn_m", 1}}); r("unknown", "no_such_procedure", {});
}
void AuditCalc::correct_registryRefusals()
{
    QFETCH(QByteArray, p); QFETCH(J, in);
    const AiCalcResult r = reg(p.constData(), in);
    QVERIFY(!r.ok);
    QVERIFY(!r.errorMessage.isEmpty());
}
void AuditCalc::correct_simpleFormulasAndTable()
{
    // GOST 10704: pipe 108x4 weighs 10.26 kg/m
    J r = body(calc(J{{"mode", "formula"}, {"formula", "steel_pipe_weight"}, {"params", J{{"D_outer_mm", 108}, {"wall_mm", 4}}}}));
    NEAR(r.value("weight_per_m_kg").toDouble(), 10.26, 1e-3);
    // 10 m3/h, 20 K: 10*4.1868*20/3.6 = 232.6 kW = 0.2 Gcal/h
    r = body(calc(J{{"mode", "formula"}, {"formula", "heat_power"}, {"params", J{{"G_m3h", 10}, {"dT_c", 20}}}}));
    NEAR(r.value("Q_kw").toDouble(), 232.6, 1e-3); NEAR(r.value("Q_gcal_h").toDouble(), 0.2, 1e-3);
    r = body(calc(J{{"mode", "table_sum"}, {"vat_rate", 20}, {"items", A{J{{"qty", "2,5"}, {"unit_price", "1 234,50"}}}}}));
    NEAR(r.value("grand_total_with_vat").toDouble(), 3703.5, 1e-9);
    r = body(calc(J{{"mode", "table_sum"}, {"vat_rate", 20}, {"vat_included", true}, {"items", A{J{{"qty", 1}, {"unit_price", 120}}}}}));
    NEAR(r.value("vat_amount").toDouble(), 20, 1e-9);
    NEAR(body(calc(J{{"mode", "expression"}, {"expression", "-2^2+2^3^2"}})).value("value").toDouble(), 508, 1e-12);
    QVERIFY(!okOf(calc(J{{"mode", "expression"}, {"expression", "acos(1.2)"}})));
    QVERIFY(!okOf(calc(J{{"mode", "convert"}, {"value", 1}, {"from_unit", "kg"}, {"to_unit", "m"}})));
}
// Handbook densities (GOST/ASTM data sheets), 1.5 % allowed
void AuditCalc::correct_densities_data()
{
    QTest::addColumn<QString>("n"); QTest::addColumn<double>("d");
    auto r = [](const char *n, double d) { QTest::newRow(n) << QString::fromUtf8(n) << d; };
    r("Ст3", 7850); r("Сталь 45", 7826); r("09Г2С", 7850); r("40Х", 7820); r("12Х18Н10Т", 7920); r("AISI 304", 7930); r("AISI 316", 8000); r("Д16Т", 2780); r("АМг6", 2640);
    r("6061-T6", 2700); r("Медь М1", 8940); r("Латунь Л63", 8440); r("ВТ6", 4430); r("Стекло", 2500); r("ABS", 1050); r("PLA", 1240); r("Капролон", 1150); r("Сосна", 500);
}
void AuditCalc::correct_densities()
{
    QFETCH(QString, n); QFETCH(double, d);
    AiMaterialSpec s;
    QVERIFY(AiMaterialCatalog::lookup(n, s));
    NEAR(s.densityKgM3, d, 0.015);
}
void AuditCalc::correct_boxAndAssemblyInertia()
{
    AiParametric3dModel m;
    QVERIFY(build(J{{"name", "t"}, {"material", "Steel"}, {"parts", A{box(100, 200, 300)}}}, m));
    const double k = 0.1 * 0.2 * 0.3 * 7850; // 47.1 kg
    NEAR(m.totalMassKg, k, 1e-9);
    NEAR(m.inertiaTensorKgMm2[0], k / 12 * (200 * 200 + 300 * 300), 1e-9);
    NEAR(m.inertiaTensorKgMm2[1], k / 12 * (100 * 100 + 300 * 300), 1e-9);
    NEAR(m.inertiaTensorKgMm2[2], k / 12 * (100 * 100 + 200 * 200), 1e-9);
    // two equal cubes 1 m apart along x: Steiner adds m*0.5^2 each to Iyy, Izz
    AiParametric3dModel t;
    J b = box(100, 100, 100); b.insert("translate", A{1000, 0, 0});
    QVERIFY(build(J{{"name", "t"}, {"material", "Steel"}, {"parts", A{box(100, 100, 100), b}}}, t));
    const double c = 7.85, own = c / 6 * 10000;
    NEAR(t.totalMassKg, 2 * c, 1e-9);
    NEAR(t.centerOfMassMm[0] - t.parts.first().centerOfMassMm[0], 500, 1e-9);
    NEAR(t.inertiaTensorKgMm2[0], 2 * own, 1e-9);
    NEAR(t.inertiaTensorKgMm2[1], 2 * (own + c * 250000), 1e-9);
}
void AuditCalc::correct_planarGraphAndDeviation()
{
    const AiMepGraphResult g = AiMepGraphExtractor::extract({seg("a", {0, 0, 0}, {10, 0, 0}), seg("b", {10, 0, 0}, {10, 5, 0})});
    QCOMPARE(g.components.size(), 1);
    NEAR(g.components.first().rawSourceLengthM, 15, 1e-12);
    NEAR(g.components.first().roundedDesignLengthM, 16.5, 1e-12);
    const AiMepVerificationProtocol p = verify(8.0, QStringLiteral("%")); // hand value is 9.47
    QCOMPARE(p.failCount, 1);
    NEAR(p.entries.first().computedValue, S3 * 50 * 0.0175 * 100 / 4 / 400 * 100, 1e-3);
}

int main(int argc, char **argv)
{
    if (argc == 3 && QByteArray(argv[1]) == "--eval") { // child mode for scripts that may kill the process
        const QByteArray k = argv[2];
        QString s = QStringLiteral("x=5\nreturn x");
        if (k == "control") s = QStringLiteral("x=5");
        else if (k == "break") s = QStringLiteral("break");
        else if (k == "continue") s = QStringLiteral("continue");
        else if (k == "sum") s = QStringLiteral("x=1") + QStringLiteral("+1").repeated(30000);
        else if (k == "paren") s = QStringLiteral("x=") + QStringLiteral("(").repeated(100000) + QStringLiteral("1") + QStringLiteral(")").repeated(100000);
        AiEngineeringSolver::evaluateScript(s);
        return 0;
    }
    QCoreApplication app(argc, argv);
    AuditCalc t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_AuditCalc.moc"
