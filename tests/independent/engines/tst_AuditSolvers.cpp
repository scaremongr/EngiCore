// Independent audit of the four system solvers (frame FEA, tolerance chain and ISO 286, pipe/duct networks, electrical tree).
// Expected values are closed formulas, published tables or hand calculations; none is taken from the solver.
// Slots named defect_* failed at the first run; correct_* passed. Random frames and networks: solvers_reference.py.
#include <QtTest>
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <cmath>

#include "AiAgentService.h"
#include "AiDwgEngine.h"
#include "engineering/AiCalcRegistry.h"

namespace {
using J = QJsonObject;
using A = QJsonArray;
const double PI = std::acos(-1.0);
const double S3 = std::sqrt(3.0);

J js(const char *text)
{
    QJsonParseError e;
    const QJsonDocument d = QJsonDocument::fromJson(QByteArray(text), &e);
    if (e.error != QJsonParseError::NoError) qFatal("bad test JSON: %s in %s", qPrintable(e.errorString()), text);
    return d.object();
}
AiCalcResult run(const char *proc, const J &in, const char *profile = "")
{
    return AiCalcRegistry::execute(QString::fromLatin1(proc), in, QString::fromLatin1(profile));
}
AiCalcResult fea(const J &in) { return run("frame_beam_2d_3d_fea", in); }
AiCalcResult tol(const J &in) { return run("mechanical_tolerance_chain", in); }
AiCalcResult net(const J &in) { return run("hydraulic_duct_network_solver", in); }
AiCalcResult tree(const J &in, const char *profile = "") { return run("electrical_distribution_tree", in, profile); }
double out(const AiCalcResult &r, const char *key) { return r.outputs.value(QString::fromLatin1(key), std::nan("")); }
J item(const AiCalcResult &r, const char *array, const char *id, const char *idKey = "id")
{
    for (const QJsonValue &v : r.details.value(QLatin1String(array)).toArray()) {
        if (v.toObject().value(QLatin1String(idKey)).toString() == QString::fromUtf8(id)) return v.toObject();
    }
    return {};
}
double num(const J &o, const char *key) { return o.value(QLatin1String(key)).toDouble(std::nan("")); }
bool near(double a, double b, double rel, double abs = 0.0) { return std::fabs(a - b) <= rel * std::fabs(b) + abs; }
// Everything the result tells the reader besides numbers.
QString said(const AiCalcResult &r)
{
    QString s = r.warnings.join(QLatin1Char('\n')) + r.limitViolations.join(QLatin1Char('\n')) + r.applicabilityDisclaimer;
    s += QString::fromUtf8(QJsonDocument(J{{"a", r.details.value(QStringLiteral("assumptions"))}, {"n", r.details.value(QStringLiteral("not_checked"))}}).toJson());
    return s.toLower();
}
bool says(const AiCalcResult &r, std::initializer_list<const char *> any)
{
    const QString s = said(r);
    for (const char *w : any) if (s.contains(QString::fromUtf8(w).toLower())) return true;
    return false;
}
J with(J o, const char *key, const QJsonValue &v) { o.insert(QString::fromUtf8(key), v); return o; }
J withIn(J o, const char *array, int i, const char *key, const QJsonValue &v)
{
    A a = o.value(QLatin1String(array)).toArray();
    a[i] = with(a.at(i).toObject(), key, v);
    o.insert(QLatin1String(array), a);
    return o;
}
J plus(J o, const char *array, const J &element)
{
    A a = o.value(QLatin1String(array)).toArray();
    a.append(element);
    o.insert(QLatin1String(array), a);
    return o;
}
QString show(const AiCalcResult &r) { return r.errorMessage + QStringLiteral(" | ") + r.warnings.join(QStringLiteral(" ; ")); }

// Rolled I section with root radii r: A cm2, I cm4, W cm3 about both axes (all dimensions in mm).
struct Props { double a, iz, wz, iy, wy; };
Props rolled(double h, double b, double s, double t, double r)
{
    const double hw = h - 2 * t, y = 4 * r / (3 * PI), q = PI * r * r / 4, qi = r * r * r * r * (PI / 16 - 4 / (9 * PI));
    double iz = b * h * h * h / 12 - (b - s) * hw * hw * hw / 12;
    iz += 4 * (r * r * r * r / 12 + r * r * std::pow(hw / 2 - r / 2, 2) - qi - q * std::pow(hw / 2 - (r - y), 2));
    double iy = 2 * t * b * b * b / 12 + hw * s * s * s / 12;
    iy += 4 * (r * r * r * r / 12 + r * r * std::pow(s / 2 + r / 2, 2) - qi - q * std::pow(s / 2 + (r - y), 2));
    return {(2 * b * t + hw * s + (4 - PI) * r * r) / 100, iz / 1e4, iz / 1e3 / (h / 2), iy / 1e4, iy / 1e3 / (b / 2)};
}

// One member along X from (0,0) fixed to (L,0) free.
J cantilever(const J &section, double L, bool threeD, const J &tip)
{
    J m{{"id", "M"}, {"start", "A"}, {"end", "B"}};
    for (auto it = section.begin(); it != section.end(); ++it) m.insert(it.key(), it.value());
    J load = tip;
    load.insert("node", "B");
    return J{{"dimension", threeD ? "3d" : "2d"},
             {"nodes", A{J{{"id", "A"}, {"x", 0}, {"y", 0}, {"support", "fixed"}}, J{{"id", "B"}, {"x", L}, {"y", 0}}}},
             {"members", A{m}}, {"nodal_loads", A{load}}};
}
J beam(double L, const char *left, const char *right, const J &member = {})
{
    J m{{"id", "M"}, {"start", "A"}, {"end", "B"}, {"profile", "IPE 300"}, {"E_gpa", 210}};
    for (auto it = member.begin(); it != member.end(); ++it) m.insert(it.key(), it.value());
    J a{{"id", "A"}, {"x", 0}, {"y", 0}}, b{{"id", "B"}, {"x", L}, {"y", 0}};
    if (*left) a.insert("support", left);
    if (*right) b.insert("support", right);
    return J{{"dimension", "2d"}, {"nodes", A{a, b}}, {"members", A{m}}};
}

// Darcy-Weisbach with the friction formula the solver declares: 64/Re, above 2320 Altshul.
double darcy(double q, double dM, double L, double zeta, double rho, double nu, double keMm)
{
    const double v = std::fabs(q) / (PI * dM * dM / 4), re = v * dM / nu;
    const double lam = re < 2320 ? 64 / re : 0.11 * std::pow(keMm / 1000 / dM + 68 / re, 0.25);
    return (lam * L / dM + zeta) * rho * v * v / 2;
}
const char *kLine = R"({"medium":"water","fluid_temp_c":20,"nodes":[{"id":"S","role":"source"},{"id":"T","role":"terminal","demand_ls":1.0}],
    "branches":[{"id":"P","from":"S","to":"T","length_m":100,"diameter_mm":50,"roughness_mm":0.2,"zeta_local":0}]})";
const char *kTree = R"({"source":{"id":"TP","transformer_kva":630,"uk_pct":5.5,"transformer_connection":"D/yn"},
    "nodes":[{"id":"P1","parent":"TP","kind":"panel","length_m":20,"S_mm2":70},
             {"id":"L1","parent":"P1","kind":"load","P_kw":10,"cos_phi":0.9,"phases":3,"length_m":30,"S_mm2":6}]})";
}

#define NEAR(actual, expected, rel) \
    do { const double a_ = (actual), e_ = (expected); \
         QVERIFY2(near(a_, e_, rel, 1e-9), qPrintable(QStringLiteral("solver %1, expected %2").arg(a_, 0, 'g', 10).arg(e_, 0, 'g', 10))); } while (0)
#define OK(r) QVERIFY2((r).ok, qPrintable((r).errorMessage))
#define REFUSED(r) QVERIFY2(!(r).ok, "accepted")

class AuditSolvers : public QObject
{
    Q_OBJECT
private slots:
    // --- tables
    void defect_steelCatalogue_data();
    void defect_steelCatalogue();
    void correct_steelCatalogueEnAndAisc_data();
    void correct_steelCatalogueEnAndAisc();
    void defect_unconfirmedProfileIsOffered();
    void defect_iso286AgainstTheStandard();
    void defect_iso286UndefinedClassIsComputed_data();
    void defect_iso286UndefinedClassIsComputed();
    void correct_iso286UsualFits_data();
    void correct_iso286UsualFits();
    // --- frames
    void correct_closedFormulas_data();
    void correct_closedFormulas();
    void defect_peakBetweenDiagramPoints();
    void defect_torsionStressOfClosedTube();
    void defect_shearStress_data();
    void defect_shearStress();
    void defect_pointMomentInSpace_data();
    void defect_pointMomentInSpace();
    void defect_deflectionUnderPointMomentAndOutOfPlaneForce();
    void defect_globalLoadsOnInclinedMember();
    void defect_deflectionIncludesRigidMotion();
    void defect_deflectionOfSplitSpan();
    void correct_springTemperatureHinge();
    void correct_mechanismIsRefused_data();
    void correct_mechanismIsRefused();
    void defect_frameInputIsMisread_data();
    void defect_frameInputIsMisread();
    void defect_frameSilentAssumption_data();
    void defect_frameSilentAssumption();
    void defect_overloadedMemberIsNotReported();
    void defect_autoSelectionWithoutSuitableProfile();
    void defect_autoSelectionReplacesGivenProfile();
    void defect_autoSelectionIgnoresWeakAxis();
    // --- tolerance chains
    void correct_chainByHand();
    void defect_direction_data();
    void defect_direction();
    void defect_toleranceIsHalved();
    void defect_riskCoefficient_data();
    void defect_riskCoefficient();
    void defect_inverseKeepsGivenTolerances();
    void defect_inverseUnitAbove500();
    void defect_zeroNominalLink();
    void defect_chainInputIsMisread_data();
    void defect_chainInputIsMisread();
    // --- networks
    void defect_waterAndAir_data();
    void defect_waterAndAir();
    void defect_glycol_data();
    void defect_glycol();
    void correct_turbulentLineByHand();
    void defect_sameLineAsPipeSizing();
    void defect_laminarFlow();
    void defect_orificeDiameter();
    void defect_autoSizedLoopKeepsItsLimits();
    void defect_exceededLimitIsNotReported();
    void defect_networkInputIsMisread_data();
    void defect_networkInputIsMisread();
    void defect_networkSilentAssumption_data();
    void defect_networkSilentAssumption();
    // --- electrical tree
    void correct_electricalSumsByHand();
    void defect_onePhaseLoadsOnThreePhasePanel();
    void defect_sameNumbersAsGroupCalculation();
    void defect_sameNumbersAsShortCircuit();
    void defect_cableAndBreakerByPue_data();
    void defect_cableAndBreakerByPue();
    void defect_phaseVoltageFollowsLineVoltage();
    void defect_electricalLimitIsNotReported_data();
    void defect_electricalLimitIsNotReported();
    void defect_electricalInputIsMisread_data();
    void defect_electricalInputIsMisread();
    void defect_electricalSilentAssumption_data();
    void defect_electricalSilentAssumption();
    // --- inputs of all four
    void defect_unitsInText_data();
    void hingeNames_data();
    void hingeNames();
    void defect_unitsInText();
    void defect_unknownFieldIsSilent_data();
    void defect_unknownFieldIsSilent();
    void defect_nonFinite_data();
    void defect_nonFinite();
    // --- fragments for the drawing
    void defect_schematicGraphShowsEveryNode();
    void defect_electricalDrawingInventsData();
    void defect_drawingToolTakesTheResults();
    void defect_cableLabelIsWhole();
    void defect_momentDiagramOnTensionSide();
    void defect_supportsLookAlike();
    void defect_loadsAreNotDrawn();
};

// ===================== tables =====================

// GOST R 57837-2017 (beams), GOST 8240-97 table 2 (channels with parallel flanges), GOST 30245-2003 (square tubes).
void AuditSolvers::defect_steelCatalogue_data()
{
    QTest::addColumn<double>("a");
    QTest::addColumn<double>("iz");
    QTest::addColumn<double>("wz");
    QTest::addColumn<double>("iy");
    QTest::addColumn<double>("wy");
    struct Row { const char *name; double a, iz, wz, iy, wy; };
    static const Row rows[] = {
        {"10Б1", 10.32, 171.01, 34.2, 15.92, 5.79}, {"20Б1", 27.16, 1844.26, 184.4, 133.91, 26.78},
        {"25Б1", 32.68, 3537.11, 285.3, 254.83, 41.10}, {"25Б2", 37.66, 4051.73, 324.1, 294.33, 47.09},
        {"30Б1", 40.80, 6318.22, 424.0, 441.92, 59.32}, {"30Б2", 46.78, 7209.26, 480.6, 507.53, 67.67},
        {"35Б1", 52.68, 11094.49, 641.3, 791.51, 90.98}, {"40Б1", 72.16, 20018.83, 1011.1, 1446.96, 145.42},
        {"45Б1", 84.30, 28697.35, 1286.9, 1579.65, 158.76}, {"50Б1", 92.38, 36841.89, 1497.6, 1581.96, 158.99},
        {"50Б2", 101.27, 41869.08, 1688.3, 1844.89, 185.42}, {"20Ш1", 39.01, 2689.74, 277.3, 507.12, 67.62},
        {"25Ш1", 56.24, 6121.23, 501.7, 984.27, 112.49}, {"30Ш1", 72.38, 11338.30, 771.3, 1603.26, 160.33},
        {"35Ш1", 83.17, 17107.05, 1024.4, 2834.62, 227.68}, {"40Ш1", 112.91, 30554.32, 1595.5, 5576.08, 372.98},
        {"10П", 10.9, 175, 34.9, 22.6, 7.37}, {"12П", 13.3, 305, 50.8, 34.9, 9.84}, {"14П", 15.6, 493, 70.4, 51.5, 12.9},
        {"16П", 18.1, 750, 93.8, 72.8, 16.4}, {"18П", 20.7, 1090, 121, 100, 20.6}, {"20П", 23.4, 1530, 153, 134, 25.2},
        {"24П", 30.6, 2910, 243, 248, 39.5}, {"30П", 40.5, 5830, 389, 393, 54.8},
        {"60x4", 8.55, 43.50, 14.50, 43.50, 14.50}, {"80x4", 11.75, 111.0, 27.74, 111.0, 27.74},
        {"100x5", 18.36, 270.9, 54.19, 270.9, 54.19}, {"120x5", 22.36, 485.3, 80.88, 485.3, 80.88},
        {"140x6", 31.23, 920.0, 131.4, 920.0, 131.4}, {"160x6", 36.03, 1405, 175.6, 1405, 175.6}, {"200x8", 59.24, 3565, 356.5, 3565, 356.5}};
    for (const Row &x : rows) QTest::newRow(x.name) << x.a << x.iz << x.wz << x.iy << x.wy;
}

namespace {
void checkSection(const QString &name, const Props &p, double rel)
{
    // Elongation gives A, tip deflections give I, a pure moment gives W.
    const J sec{{"profile", name}, {"E_gpa", 210}, {"G_gpa", 81}};
    const AiCalcResult r = fea(cantilever(sec, 2.0, true, J{{"fx_kn", 1000}, {"fy_kn", 1}, {"fz_kn", 1}}));
    OK(r);
    const J u = item(r, "displacements", "B", "node");
    NEAR(1000e3 * 2 / (210e9 * num(u, "ux_mm") / 1000) * 1e4, p.a, rel);
    NEAR(1e3 * 8 / (3 * 210e9 * num(u, "uy_mm") / 1000) * 1e8, p.iz, rel);
    NEAR(1e3 * 8 / (3 * 210e9 * num(u, "uz_mm") / 1000) * 1e8, p.iy, rel);
    const AiCalcResult mz = fea(cantilever(sec, 2.0, true, J{{"mz_knm", 100}}));
    NEAR(100e3 / (out(mz, "sigma_max_mpa") * 1e6) * 1e6, p.wz, rel);
    const AiCalcResult my = fea(cantilever(sec, 2.0, true, J{{"my_knm", 100}}));
    NEAR(100e3 / (out(my, "sigma_max_mpa") * 1e6) * 1e6, p.wy, rel);
}
}

void AuditSolvers::defect_steelCatalogue()
{
    QFETCH(double, a); QFETCH(double, iz); QFETCH(double, wz); QFETCH(double, iy); QFETCH(double, wy);
    checkSection(QString::fromUtf8(QTest::currentDataTag()), Props{a, iz, wz, iy, wy}, 0.006);
}

// EN 10365: dimensions and root radius, properties computed. AISC Manual, 15th edition: inches.
void AuditSolvers::correct_steelCatalogueEnAndAisc_data()
{
    QTest::addColumn<QList<double>>("d");
    struct Row { const char *name; double h, b, s, t, r; };
    static const Row en[] = {{"IPE 100", 100, 55, 4.1, 5.7, 7}, {"IPE 200", 200, 100, 5.6, 8.5, 12}, {"IPE 300", 300, 150, 7.1, 10.7, 15},
                             {"IPE 400", 400, 180, 8.6, 13.5, 21}, {"IPE 600", 600, 220, 12, 19, 24}, {"HEA 200", 190, 200, 6.5, 10, 18},
                             {"HEA 300", 290, 300, 8.5, 14, 27}, {"HEB 200", 200, 200, 9, 15, 18}, {"HEB 300", 300, 300, 11, 19, 27}};
    for (const Row &x : en) QTest::newRow(x.name) << QList<double>{x.h, x.b, x.s, x.t, x.r};
    struct Us { const char *name; double a, ix, sx, iy, sy; };
    static const Us us[] = {{"W8x18", 5.26, 61.9, 15.2, 7.97, 3.04}, {"W12x26", 7.65, 204, 33.4, 17.3, 5.34}, {"W12x40", 11.7, 307, 51.5, 44.1, 11.0},
                            {"W16x36", 10.6, 448, 56.5, 24.5, 7.00}, {"W18x40", 11.8, 612, 68.4, 19.1, 6.35}, {"W21x50", 14.7, 984, 94.5, 24.9, 7.64},
                            {"W24x62", 18.2, 1550, 131, 34.5, 9.80}, {"W24x84", 24.7, 2370, 196, 94.4, 20.9}};
    for (const Us &x : us) {
        const double i2 = 6.4516, i3 = 16.387064, i4 = 41.6231426;
        QTest::newRow(x.name) << QList<double>{x.a * i2, x.ix * i4, x.sx * i3, x.iy * i4, x.sy * i3, -1};
    }
}

void AuditSolvers::correct_steelCatalogueEnAndAisc()
{
    QFETCH(QList<double>, d);
    const Props p = d.size() == 5 ? rolled(d[0], d[1], d[2], d[3], d[4]) : Props{d[0], d[1], d[2], d[3], d[4]};
    checkSection(QString::fromUtf8(QTest::currentDataTag()), p, 0.012);
}

void AuditSolvers::defect_unconfirmedProfileIsOffered()
{
    REFUSED(fea(cantilever(J{{"profile", QStringLiteral("23Б1")}}, 2, false, J{{"fy_kn", -1}}))); // in neither GOST R 57837-2017 nor STO ASChM 20-93
}

// Every value of ISO 286-2:2010 (6762 of them), at both ends of the size range.
void AuditSolvers::defect_iso286AgainstTheStandard()
{
    QFile f(QFINDTESTDATA("solvers_iso286.txt"));
    QVERIFY2(f.open(QIODevice::ReadOnly), "solvers_iso286.txt");
    static const QList<int> bounds{3, 6, 10, 14, 18, 24, 30, 40, 50, 65, 80, 100, 120, 140, 160, 180, 200, 225, 250, 280, 315, 355, 400, 450, 500, 560,
                                   630, 710, 800, 900, 1000, 1120, 1250, 1400, 1600, 1800, 2000, 2240, 2500, 2800, 3150};
    int checked = 0, wrong = 0;
    QStringList first, classes;
    while (!f.atEnd()) {
        const QList<QByteArray> parts = f.readLine().trimmed().split(' ');
        if (parts.isEmpty() || parts[0].startsWith('#')) continue;
        const QString cls = QString::fromLatin1(parts[0]);
        const bool hole = cls.at(0).isUpper();
        for (int i = 1; i < parts.size(); ++i) {
            const int upper = parts[i].split(':')[0].toInt();
            const QList<QByteArray> dev = parts[i].split(':')[1].split('/');
            const int k = int(bounds.indexOf(upper));
            for (const double d : {double(upper), (k > 0 ? bounds[k - 1] : 1) + 0.5}) {
                const AiCalcResult r = tol(J{{"nominal_mm", d}, {hole ? "hole_class" : "shaft_class", cls}});
                ++checked;
                if (near(out(r, hole ? "hole_ES_um" : "shaft_es_um"), dev[0].toDouble(), 0, 0.051)
                    && near(out(r, hole ? "hole_EI_um" : "shaft_ei_um"), dev[1].toDouble(), 0, 0.051)) continue;
                ++wrong;
                if (!classes.contains(cls)) {
                    classes.append(cls);
                    if (first.size() < 12) {
                        first.append(QStringLiteral("%1 %2: %3/%4 instead of %5/%6").arg(d).arg(cls).arg(out(r, hole ? "hole_ES_um" : "shaft_es_um"))
                                         .arg(out(r, hole ? "hole_EI_um" : "shaft_ei_um")).arg(QString::fromLatin1(dev[0]), QString::fromLatin1(dev[1])));
                    }
                }
            }
        }
    }
    QVERIFY(checked > 13000);
    QVERIFY2(wrong == 0, qPrintable(QStringLiteral("%1 of %2 wrong, %3 classes; %4").arg(wrong).arg(checked).arg(classes.size()).arg(first.join(QStringLiteral("; ")))));
}

// Empty cells of ISO 286-1 tables 1-5: the standard gives no value, so none may be invented.
void AuditSolvers::defect_iso286UndefinedClassIsComputed_data()
{
    QTest::addColumn<double>("d");
    struct Row { const char *cls; double d; };
    static const Row rows[] = {{"h0", 600}, {"H01", 1000}, {"a11", 0.9}, {"B11", 0.9}, {"c11", 600}, {"cd8", 60}, {"ef7", 60}, {"FG7", 80}, {"t6", 20}, {"v7", 12},
                               {"y7", 16}, {"z8", 600}, {"ZC9", 800}, {"j9", 50}, {"j5", 600}, {"J6", 600}, {"K9", 50}, {"N9", 0.9}, {"h14", 0.9}, {"H19", 50}, {"w7", 50}};
    for (const Row &x : rows) QTest::newRow(x.cls) << x.d;
}
void AuditSolvers::defect_iso286UndefinedClassIsComputed()
{
    QFETCH(double, d);
    const QString cls = QString::fromLatin1(QTest::currentDataTag());
    REFUSED(tol(J{{"nominal_mm", d}, {cls.at(0).isUpper() ? "hole_class" : "shaft_class", cls}}));
}

// Recommended fits of ISO 286-1 annex B, clearances by subtraction.
void AuditSolvers::correct_iso286UsualFits_data()
{
    QTest::addColumn<double>("smax"); // positive clearance
    QTest::addColumn<double>("smin");
    QTest::newRow("50 H7/g6") << 50. << 9.;
    QTest::newRow("25 H8/f7") << 74. << 20.;
    QTest::newRow("40 H7/k6") << 23. << -18.;
    QTest::newRow("100 H7/p6") << -2. << -59.;
    QTest::newRow("30 H7/s6") << -14. << -48.;
    QTest::newRow("63 K7/h6") << 28. << -21.;
    QTest::newRow("200 H11/c11") << 820. << 240.;
}
void AuditSolvers::correct_iso286UsualFits()
{
    QFETCH(double, smax); QFETCH(double, smin);
    const AiCalcResult r = tol(J{{"fit", QString::fromLatin1(QTest::currentDataTag())}});
    OK(r);
    NEAR(out(r, "hole_ES_um") - out(r, "shaft_ei_um"), smax, 0);
    NEAR(out(r, "hole_EI_um") - out(r, "shaft_es_um"), smin, 0);
    if (smin >= 0) NEAR(out(r, "min_clearance_um"), smin, 0);
    if (smax <= 0) NEAR(out(r, "min_interference_um"), -smax, 0);
}

// ===================== frames =====================

void AuditSolvers::correct_closedFormulas_data()
{
    QTest::addColumn<QJsonObject>("in");
    QTest::addColumn<double>("m");
    QTest::addColumn<double>("q");
    QTest::addColumn<double>("f"); // mm, 0: not compared
    const double ei = 210e6 * 8356e-8; // kN m2, IPE 300
    const double L = 6;
    const auto load = [](J b, const J &l) { return with(b, "member_loads", A{with(l, "member", "M")}); };
    QTest::newRow("both ends fixed, uniform") << beam(L, "fixed", "fixed", J{{"qy_kn_m", -20}}) << 60. << 60. << 20 * std::pow(L, 4) / (384 * ei) * 1000;
    QTest::newRow("fixed and roller, uniform") << beam(L, "fixed", "roller", J{{"qy_kn_m", -20}}) << 90. << 75. << 0.;
    QTest::newRow("cantilever, triangular load, maximum at the root")
        << load(beam(L, "fixed", ""), js(R"({"q1_y_kn_m":-12,"q2_y_kn_m":0})")) << 72. << 36. << 12 * std::pow(L, 4) / (30 * ei) * 1000;
    QTest::newRow("simple beam, force in the middle") << load(beam(L, "pinned", "roller"), js(R"({"type":"point","a_m":3,"py_kn":-50})")) << 75. << 25. << 50 * 216 / (48 * ei) * 1000;
    QTest::newRow("both ends fixed, force in the middle") << load(beam(L, "fixed", "fixed"), js(R"({"type":"point","a_m":3,"py_kn":-50})")) << 37.5 << 25. << 50 * 216 / (192 * ei) * 1000;
    QTest::newRow("cantilever, force at the tip") << with(beam(L, "fixed", ""), "nodal_loads", A{J{{"node", "B"}, {"fy_kn", -10}}}) << 60. << 10. << 10 * 216 / (3 * ei) * 1000;
    QTest::newRow("simple beam, end moment") << with(beam(L, "pinned", "roller"), "nodal_loads", A{J{{"node", "B"}, {"mz_knm", 30}}}) << 30. << 5. << 0.;
}
void AuditSolvers::correct_closedFormulas()
{
    QFETCH(QJsonObject, in); QFETCH(double, m); QFETCH(double, q); QFETCH(double, f);
    const AiCalcResult r = fea(in);
    OK(r);
    NEAR(out(r, "M_max_knm"), m, 1e-3);
    NEAR(out(r, "Q_max_kn"), q, 1e-3);
    if (f > 0) NEAR(out(r, "max_deflection_mm"), f, 2e-3);
}

void AuditSolvers::defect_peakBetweenDiagramPoints()
{
    // P = 100 kN at 3.3 m of a 10 m beam: M = P a b / L = 221.1 kNm
    J in = with(beam(10, "pinned", "roller"), "member_loads", A{js(R"({"member":"M","type":"point","a_m":3.3,"py_kn":-100})")});
    NEAR(out(fea(in), "M_max_knm"), 221.1, 1e-4);
    // Fixed and roller: the span moment is 9 q L2 / 128 at 5/8 L from the fixed end
    const AiCalcResult r = fea(beam(10, "fixed", "roller", J{{"qy_kn_m", -10}}));
    NEAR(num(item(r, "members", "M"), "Mz_max_knm"), 9 * 10 * 100 / 128., 1e-4);
}

void AuditSolvers::defect_torsionStressOfClosedTube()
{
    // Bredt: tau = T / (2 Am t), 100x100x5, Am = 95 x 95 mm (corner radii reduce it by less than 2 %)
    const AiCalcResult r = fea(cantilever(J{{"profile", "100x5"}}, 2, true, J{{"mx_knm", 5}}));
    OK(r);
    NEAR(out(r, "tau_max_mpa"), 5e6 / (2 * 95 * 95 * 5), 0.03);
}

void AuditSolvers::defect_shearStress_data()
{
    QTest::addColumn<QJsonObject>("section");
    QTest::addColumn<double>("tau"); // MPa under 100 kN
    // tau = Q S / (I s): IPE 300 has S = 314.2 cm3 (half of Wpl = 628.4), I = 8356 cm4, s = 7.1 mm
    QTest::newRow("IPE 300") << J{{"profile", "IPE 300"}} << 100e3 * 314.2e3 / (8356e4 * 7.1);
    // GOST R 57837-2017: 30B1 S = 237.53 cm3, I = 6318.22 cm4, s = 5.5 mm
    QTest::newRow("30Б1") << J{{"profile", QStringLiteral("30Б1")}} << 100e3 * 237.53e3 / (6318.22e4 * 5.5);
    QTest::newRow("rectangle 1.5 Q/A") << J{{"section_shape", "rect"}, {"width_mm", 50}, {"height_mm", 200}} << 1.5 * 100e3 / 1e4;
    QTest::newRow("circle 4/3 Q/A") << J{{"section_shape", "circle"}, {"diameter_mm", 100}} << 4. / 3 * 100e3 / (PI * 2500);
}
void AuditSolvers::defect_shearStress()
{
    QFETCH(QJsonObject, section); QFETCH(double, tau);
    const AiCalcResult r = fea(cantilever(section, 1, false, J{{"fy_kn", -100}}));
    OK(r);
    NEAR(out(r, "tau_max_mpa"), tau, 0.01);
}

void AuditSolvers::defect_pointMomentInSpace_data()
{
    QTest::addColumn<QString>("key");
    QTest::newRow("mx") << "mx_knm";
    QTest::newRow("my") << "my_knm";
    QTest::newRow("mz") << "mz_knm";
}
void AuditSolvers::defect_pointMomentInSpace()
{
    QFETCH(QString, key);
    J in = with(cantilever(J{{"profile", "IPE 300"}}, 4, true, J{}), "member_loads", A{J{{"member", "M"}, {"type", "point"}, {"a_m", 2}, {key, 8}}});
    const AiCalcResult r = fea(in);
    OK(r);
    const QString reaction = key == "mx_knm" ? "Mx_knm" : key == "my_knm" ? "My_knm" : "Mz_knm";
    NEAR(item(r, "reactions", "A", "node").value(reaction).toDouble(), -8, 1e-3);
    QVERIFY(r.details.value("equilibrium_check").toObject().value("balanced").toBool());
}

void AuditSolvers::defect_deflectionUnderPointMomentAndOutOfPlaneForce()
{
    const double eiz = 210e6 * 8356e-8, eiy = 210e6 * 604e-8;
    // Moment M in the middle of a simple beam: the largest deflection is M L2 / (72 sqrt3 EI) at L / sqrt12 from the middle
    J in = with(beam(6, "pinned", "roller"), "member_loads", A{js(R"({"member":"M","type":"point","a_m":3,"mz_knm":60})")});
    NEAR(out(fea(in), "max_deflection_mm"), 60 * 36 / (72 * S3 * eiz) * 1000, 0.01);
    in = with(with(beam(6, "fixed", "fixed"), "dimension", "3d"), "member_loads", A{js(R"({"member":"M","type":"point","a_m":3,"pz_kn":-20})")});
    NEAR(out(fea(in), "max_deflection_mm"), 20 * 216 / (192 * eiy) * 1000, 0.01);
}

void AuditSolvers::defect_globalLoadsOnInclinedMember()
{
    // Cantilever from (0,0) to (3,4), loads in global axes: root moment = sum of x Fy - y Fx
    const auto root = [](const J &load) {
        J in{{"dimension", "2d"}, {"nodes", A{js(R"({"id":"A","x":0,"y":0,"support":"fixed"})"), js(R"({"id":"B","x":3,"y":4})")}},
             {"members", A{js(R"({"id":"M","start":"A","end":"B","profile":"IPE 300"})")}}, {"member_loads", A{with(load, "member", "M")}}};
        return item(fea(in), "reactions", "A", "node");
    };
    J r = root(js(R"({"coord_system":"global","qy_kn_m":-2})"));
    NEAR(num(r, "Ry_kn"), 10, 1e-3);
    NEAR(num(r, "Mz_knm"), 15, 1e-3);
    r = root(js(R"({"coord_system":"global","qx_kn_m":2})"));
    NEAR(num(r, "Rx_kn"), -10, 1e-3);
    QVERIFY(std::fabs(num(r, "Ry_kn")) < 1e-3);
    r = root(js(R"({"coord_system":"global","type":"point","a_m":5,"py_kn":-10})"));
    NEAR(num(r, "Ry_kn"), 10, 1e-3);
    NEAR(num(r, "Mz_knm"), 30, 1e-3);
}

void AuditSolvers::defect_deflectionIncludesRigidMotion()
{
    // A beam on two equal springs under a uniform load sinks by q L / 2 / k = 60 mm; it bends by 5 q L4 / (384 E I)
    J in = beam(6, "", "", J{{"qy_kn_m", -20}});
    in["nodes"] = A{js(R"({"id":"A","x":0,"y":0,"fix_ux":true,"ky_kn_m":1000})"), js(R"({"id":"B","x":6,"y":0,"ky_kn_m":1000})")};
    const double bend = 5 * 20 * 1296 / (384 * 210e6 * 8356e-8) * 1000;
    NEAR(out(fea(in), "max_deflection_utilization"), bend / (6000. / 250), 0.02);
}

void AuditSolvers::defect_deflectionOfSplitSpan()
{
    // The same simple beam as one member and as two members with a node in the middle: one span, one check
    const AiCalcResult one = fea(beam(8, "pinned", "roller", J{{"qy_kn_m", -10}}));
    J in = beam(8, "pinned", "roller", J{{"qy_kn_m", -10}});
    in["nodes"] = A{js(R"({"id":"A","x":0,"y":0,"support":"pinned"})"), js(R"({"id":"C","x":4,"y":0})"), js(R"({"id":"B","x":8,"y":0,"support":"roller"})")};
    in["members"] = A{js(R"({"id":"M","start":"A","end":"C","profile":"IPE 300","E_gpa":210,"qy_kn_m":-10})"),
                      js(R"({"id":"M2","start":"C","end":"B","profile":"IPE 300","E_gpa":210,"qy_kn_m":-10})")};
    const double f = 5 * 10 * 4096 / (384 * 210e6 * 8356e-8) * 1000;
    NEAR(out(one, "max_deflection_utilization"), f / 32, 0.01);
    NEAR(out(fea(in), "max_deflection_utilization"), f / 32, 0.01);
}

void AuditSolvers::correct_springTemperatureHinge()
{
    // Heated by 50 K between fixed ends: N = -E A alpha dT
    AiCalcResult r = fea(beam(6, "fixed", "fixed", J{{"delta_t_c", 50}}));
    NEAR(out(r, "N_max_kn"), 210e6 * 53.8e-4 * 1.2e-5 * 50, 2e-3);
    // Gradient 30 K over 0.3 m, both ends fixed: M = E I alpha dT / h
    r = fea(beam(6, "fixed", "fixed", J{{"delta_t_grad_c", 30}}));
    NEAR(out(r, "M_max_knm"), 210e6 * 8356e-8 * 1.2e-5 * 30 / 0.3, 2e-3);
    // Two spans with a hinge at the middle support work as two simple beams
    J in = beam(5, "pinned", "roller", J{{"qy_kn_m", -8}, {"release_j", true}});
    in = plus(plus(in, "nodes", js(R"({"id":"C","x":10,"y":0,"support":"roller"})")), "members",
              js(R"({"id":"M2","start":"B","end":"C","profile":"IPE 300","qy_kn_m":-8})"));
    r = fea(in);
    OK(r);
    NEAR(out(r, "M_max_knm"), 25, 2e-3);
}

void AuditSolvers::correct_mechanismIsRefused_data()
{
    QTest::addColumn<QJsonObject>("in");
    const J load{{"qy_kn_m", -5}};
    QTest::newRow("one hinge") << beam(5, "pinned", "", load);
    QTest::newRow("two rollers") << beam(5, "roller", "roller", with(load, "qx_kn_m", 1));
    QTest::newRow("no supports") << beam(5, "", "", load);
    QTest::newRow("square of hinged bars without a diagonal") << js(R"({"nodes":[{"id":"1","x":0,"y":0,"support":"pinned"},{"id":"2","x":3,"y":0,"support":"pinned"},
        {"id":"3","x":3,"y":3},{"id":"4","x":0,"y":3}],"members":[{"start":"1","end":"4","type":"truss","A_cm2":10},{"start":"4","end":"3","type":"truss","A_cm2":10},
        {"start":"3","end":"2","type":"truss","A_cm2":10}],"nodal_loads":[{"node":"4","fx_kn":5}]})");
    QTest::newRow("part without supports") << plus(plus(plus(beam(5, "pinned", "roller", load), "nodes", js(R"({"id":"C","x":10,"y":0})")), "nodes", js(R"({"id":"D","x":12,"y":0})")),
                                                   "members", js(R"({"id":"M2","start":"C","end":"D","profile":"IPE 300"})"));
    QTest::newRow("zero length") << beam(0, "pinned", "roller", load);
    QTest::newRow("unknown node") << beam(5, "pinned", "roller", with(load, "end", "X"));
}
void AuditSolvers::correct_mechanismIsRefused()
{
    QFETCH(QJsonObject, in);
    REFUSED(fea(in));
}

void AuditSolvers::defect_frameInputIsMisread_data()
{
    QTest::addColumn<QJsonObject>("in");
    const J ok = beam(5, "pinned", "roller", J{{"qy_kn_m", -5}});
    const auto load = [&](const char *l) { return with(ok, "member_loads", A{js(l)}); };
    QTest::newRow("two nodes with one id") << plus(ok, "nodes", js(R"({"id":"B","x":7,"y":0})"));
    QTest::newRow("two members with one id") << plus(ok, "members", js(R"({"id":"M","start":"A","end":"B","profile":"IPE 200"})"));
    QTest::newRow("unknown support") << withIn(ok, "nodes", 1, "support", "sliding clamp");
    QTest::newRow("unknown profile") << withIn(ok, "members", 0, "profile", "IPE 305");
    QTest::newRow("unknown member type") << withIn(ok, "members", 0, "type", "cable");
    QTest::newRow("unknown section shape") << withIn(withIn(ok, "members", 0, "profile", QJsonValue()), "members", 0, "section_shape", "hexagon");
    QTest::newRow("negative spring") << withIn(ok, "nodes", 1, "ky_kn_m", -100);
    QTest::newRow("point load outside the member") << load(R"({"member":"M","type":"point","a_m":7,"py_kn":-5})");
    QTest::newRow("load out of the plane of a flat scheme") << load(R"({"member":"M","qz_kn_m":3})");
    QTest::newRow("unknown load type") << load(R"({"member":"M","type":"trapezoid","qy_kn_m":-3})");
    QTest::newRow("unknown load axes") << load(R"({"member":"M","coord_system":"project","qy_kn_m":-3})");
    QTest::newRow("unknown dimension") << with(ok, "dimension", "4d");
    QTest::newRow("unknown catalogue") << with(with(ok, "auto_select_section", true), "catalog", "din");
    QTest::newRow("deflection limit 0") << with(ok, "deflection_limit_ratio", 0);
    QTest::newRow("node without a coordinate") << with(ok, "nodes", A{js(R"({"id":"A","x":0,"y":0,"support":"pinned"})"), js(R"({"id":"B","y":0,"support":"roller"})")});
    QTest::newRow("text instead of a number") << withIn(ok, "members", 0, "qy_kn_m", "five");
}
void AuditSolvers::defect_frameInputIsMisread()
{
    QFETCH(QJsonObject, in);
    REFUSED(fea(in));
}

void AuditSolvers::defect_frameSilentAssumption_data()
{
    QTest::addColumn<QJsonObject>("in");
    QTest::addColumn<QStringList>("words");
    const J ok = beam(5, "pinned", "roller", J{{"qy_kn_m", -5}});
    QTest::newRow("strength 240 MPa") << ok << QStringList{"240"};
    QTest::newRow("buckling is not checked") << ok << QStringList{"устойчивост"};
    QTest::newRow("own weight is not included") << ok << QStringList{"собственн"};
    J own = ok;
    own["members"] = A{js(R"({"id":"M","start":"A","end":"B","A_cm2":50,"Iz_cm4":8000,"qy_kn_m":-5})")};
    QTest::newRow("section modulus was not given") << own << QStringList{"Wz"};
}
void AuditSolvers::defect_frameSilentAssumption()
{
    QFETCH(QJsonObject, in); QFETCH(QStringList, words);
    const AiCalcResult r = fea(in);
    OK(r);
    for (const QString &w : words) QVERIFY2(says(r, {w.toUtf8().constData()}), qPrintable(w + QStringLiteral(" is not mentioned")));
}

void AuditSolvers::defect_overloadedMemberIsNotReported()
{
    const AiCalcResult r = fea(beam(8, "pinned", "roller", J{{"profile", "IPE 200"}, {"qy_kn_m", -50}}));
    OK(r);
    QVERIFY(out(r, "max_strength_utilization") > 1);
    QVERIFY2(r.limitViolations.size() >= 2, "strength and deflection are exceeded, no limit violation");
}

void AuditSolvers::defect_autoSelectionWithoutSuitableProfile()
{
    J in = with(beam(12, "pinned", "roller", J{{"qy_kn_m", -400}}), "auto_select_section", true);
    in = withIn(in, "members", 0, "profile", QJsonValue());
    const AiCalcResult r = fea(in);
    QVERIFY2(!r.ok || !r.limitViolations.isEmpty(), "the largest profile is given as suitable");
}

void AuditSolvers::defect_autoSelectionReplacesGivenProfile()
{
    // IPE 400 is given for M; only M2 has no profile
    J in = with(beam(6, "pinned", "roller", J{{"profile", "IPE 400"}, {"qy_kn_m", -5}}), "auto_select_section", true);
    in = with(in, "catalog", "en");
    in = plus(plus(in, "nodes", js(R"({"id":"C","x":12,"y":0,"support":"roller"})")), "members", js(R"({"id":"M2","start":"B","end":"C","qy_kn_m":-5})"));
    const AiCalcResult r = fea(in);
    OK(r);
    QCOMPARE(item(r, "members", "M").value("selected_profile").toString(), QStringLiteral("IPE 400"));
}

void AuditSolvers::defect_autoSelectionIgnoresWeakAxis()
{
    J in = with(beam(6, "fixed", "fixed", J{{"qz_kn_m", -10}}), "dimension", "3d");
    in = with(with(withIn(in, "members", 0, "profile", QJsonValue()), "auto_select_section", true), "catalog", "en");
    const AiCalcResult r = fea(in);
    OK(r);
    QVERIFY2(out(r, "max_strength_utilization") <= 1, qPrintable(QStringLiteral("selected %1, utilization %2")
        .arg(item(r, "members", "M").value("selected_profile").toString()).arg(out(r, "max_strength_utilization"))));
    QVERIFY(out(r, "max_deflection_utilization") <= 1);
}

// ===================== tolerance chains =====================

namespace {
const char *kChain = R"({"links":[{"id":"A1","nominal_mm":60,"direction":"increasing","es_mm":0.2,"ei_mm":0},
    {"id":"A2","nominal_mm":40,"direction":"decreasing","es_mm":0,"ei_mm":-0.1},{"id":"A3","nominal_mm":19,"direction":"decreasing","es_mm":0.05,"ei_mm":-0.05}]})";
}

void AuditSolvers::correct_chainByHand()
{
    const AiCalcResult r = tol(js(kChain));
    OK(r);
    NEAR(out(r, "closing_nominal_mm"), 1, 0);
    NEAR(out(r, "max_min_ES_mm"), 0.2 + 0.1 + 0.05, 0);
    NEAR(out(r, "max_min_EI_mm"), 0 - 0 - 0.05, 0);
    const double t = std::sqrt(0.2 * 0.2 + 0.1 * 0.1 + 0.1 * 0.1); // middle deviation 0.15
    NEAR(out(r, "rss_ES_mm"), 0.15 + t / 2, 1e-3);
    NEAR(out(r, "rss_EI_mm"), 0.15 - t / 2, 2e-3);
}

void AuditSolvers::defect_direction_data()
{
    QTest::addColumn<QJsonValue>("value");
    QTest::addColumn<int>("sign"); // 0: must be refused
    QTest::newRow("decreasing") << QJsonValue("decreasing") << -1;
    QTest::newRow("reducing") << QJsonValue("reducing") << -1;
    QTest::newRow("уменьшающее") << QJsonValue(QStringLiteral("уменьшающее")) << -1;
    QTest::newRow("увеличивающее") << QJsonValue(QStringLiteral("увеличивающее")) << 1;
    QTest::newRow("-1 as text") << QJsonValue("-1") << -1;
    QTest::newRow("unknown word") << QJsonValue("left") << 0;
    QTest::newRow("zero") << QJsonValue(0) << 0;
    QTest::newRow("missing") << QJsonValue() << 0;
}
void AuditSolvers::defect_direction()
{
    QFETCH(QJsonValue, value); QFETCH(int, sign);
    J in = js(kChain);
    A links = in.value("links").toArray();
    J l = links.at(2).toObject();
    l.remove("direction");
    if (!value.isNull()) l.insert("direction", value);
    links[2] = l;
    in["links"] = links;
    const AiCalcResult r = tol(in);
    if (sign == 0) { REFUSED(r); return; }
    OK(r);
    NEAR(out(r, "closing_nominal_mm"), 20 + sign * 19, 0);
}

void AuditSolvers::defect_toleranceIsHalved()
{
    // tolerance_mm is the tolerance T = ES - EI, the same name and meaning as in the output
    const AiCalcResult r = tol(js(R"({"links":[{"nominal_mm":20,"direction":1,"tolerance_mm":0.1},{"nominal_mm":10,"direction":-1,"tolerance_mm":0.2}]})"));
    OK(r);
    NEAR(out(r, "max_min_tolerance_mm"), 0.3, 0);
}

void AuditSolvers::defect_riskCoefficient_data()
{
    // Quantile of the normal distribution: P(|x| > t) = risk
    QTest::addColumn<double>("t");
    QTest::newRow("0.01") << 3.8906;
    QTest::newRow("0.27") << 2.9997;
    QTest::newRow("1") << 2.5758;
    QTest::newRow("2") << 2.3263;
    QTest::newRow("4.5") << 2.0047;
    QTest::newRow("10") << 1.6449;
    QTest::newRow("32") << 0.99446;
}
void AuditSolvers::defect_riskCoefficient()
{
    QFETCH(double, t);
    const AiCalcResult r = tol(with(js(kChain), "risk_pct", QByteArray(QTest::currentDataTag()).toDouble()));
    OK(r);
    NEAR(num(r.details, "t_sigma"), t, 1e-3);
    NEAR(out(r, "rss_tolerance_mm"), t / 3 * std::sqrt(0.06), 1.5e-3);
}

void AuditSolvers::defect_inverseKeepsGivenTolerances()
{
    // A bearing ring with a given tolerance 0.12: the other links share 0.30 - 0.12
    const AiCalcResult r = tol(js(R"({"mode":"inverse","target_tolerance_mm":0.30,"links":[{"id":"A1","nominal_mm":60,"direction":1},{"id":"A2","nominal_mm":41,"direction":-1},
        {"id":"B","nominal_mm":18,"direction":-1,"es_mm":0,"ei_mm":-0.12}]})"));
    OK(r);
    const double a = num(item(r, "allocated_links", "A1"), "max_min_tolerance_mm"), b = num(item(r, "allocated_links", "A2"), "max_min_tolerance_mm");
    NEAR(a + b, 0.18, 2e-3);
    NEAR(num(item(r, "allocated_links", "B"), "max_min_tolerance_mm"), 0.12, 0);
    const double ra = num(item(r, "allocated_links", "A1"), "rss_tolerance_mm"), rb = num(item(r, "allocated_links", "A2"), "rss_tolerance_mm");
    NEAR(std::sqrt(ra * ra + rb * rb + 0.12 * 0.12), 0.30, 2e-3);
}

void AuditSolvers::defect_inverseUnitAbove500()
{
    // ISO 286-1: i = 0.45 D^(1/3) + 0.001 D up to 500 mm, I = 0.004 D + 2.1 above; D is the geometric mean of the range (800-1000)
    const AiCalcResult r = tol(js(R"({"mode":"inverse","target_tolerance_mm":0.5,"links":[{"id":"A1","nominal_mm":900,"direction":1},{"id":"A2","nominal_mm":40,"direction":-1}]})"));
    OK(r);
    NEAR(num(item(r, "allocated_links", "A1"), "tolerance_unit_i_um"), 0.004 * std::sqrt(800. * 1000) + 2.1, 0.01);
    NEAR(num(item(r, "allocated_links", "A2"), "tolerance_unit_i_um"), 0.45 * std::cbrt(std::sqrt(1500.)) + 0.001 * std::sqrt(1500.), 0.01);
}

void AuditSolvers::defect_zeroNominalLink()
{
    // Misalignment and similar links have a zero nominal size
    const AiCalcResult r = tol(plus(js(kChain), "links", js(R"({"id":"e","nominal_mm":0,"direction":1,"es_mm":0.02,"ei_mm":-0.02})")));
    OK(r);
    NEAR(out(r, "max_min_ES_mm"), 0.37, 0);
}

void AuditSolvers::defect_chainInputIsMisread_data()
{
    QTest::addColumn<QJsonObject>("in");
    const J c = js(kChain);
    QTest::newRow("unknown mode") << with(c, "mode", "monte_carlo");
    QTest::newRow("negative k_dist") << withIn(c, "links", 0, "k_dist", -1);
    QTest::newRow("only one deviation") << with(c, "links", A{js(R"({"nominal_mm":10,"direction":1,"es_mm":0.1})")});
    QTest::newRow("class and deviations disagree") << withIn(c, "links", 0, "tolerance_class", "H7");
    QTest::newRow("fit and chain together") << with(c, "fit", "50 H7/g6");
    QTest::newRow("fit and another nominal") << js(R"({"fit":"50 H7/g6","nominal_mm":60})");
    QTest::newRow("fit and another class") << js(R"({"fit":"50 H7/g6","shaft_class":"f7"})");
    QTest::newRow("shaft class given for the hole") << js(R"({"nominal_mm":50,"hole_class":"h7"})");
    QTest::newRow("hole class given for the shaft") << js(R"({"nominal_mm":50,"shaft_class":"G6"})");
    QTest::newRow("two links with one id") << plus(c, "links", js(R"({"id":"A1","nominal_mm":5,"direction":1,"es_mm":0.1,"ei_mm":0})"));
    QTest::newRow("target tolerance in a direct problem") << with(c, "target_tolerance_mm", 0.2);
}
void AuditSolvers::defect_chainInputIsMisread()
{
    QFETCH(QJsonObject, in);
    const AiCalcResult r = tol(in);
    QVERIFY2(!r.ok || !r.warnings.isEmpty(), "accepted without a word");
}

// ===================== networks =====================

void AuditSolvers::defect_waterAndAir_data()
{
    QTest::addColumn<QString>("medium");
    QTest::addColumn<double>("t");
    QTest::addColumn<double>("rho");
    QTest::addColumn<double>("nu"); // 1e-6 m2/s
    // IAPWS-95 and IAPWS 2008; dry air at 101325 Pa
    QTest::newRow("water 5") << "water" << 5. << 999.97 << 1.5182;
    QTest::newRow("water 20") << "water" << 20. << 998.21 << 1.0034;
    QTest::newRow("water 50") << "water" << 50. << 988.03 << 0.5531;
    QTest::newRow("water 90") << "water" << 90. << 965.31 << 0.3257;
    QTest::newRow("water 130") << "water" << 130. << 934.83 << 0.2279;
    QTest::newRow("air -20") << "air" << -20. << 1.394 << 11.63;
    QTest::newRow("air 20") << "air" << 20. << 1.204 << 15.11;
    QTest::newRow("air 100") << "air" << 100. << 0.946 << 23.06;
}
namespace {
// Laminar flow shows the viscosity: lambda = 64 nu / (v d).
void checkMedium(const J &medium, double rho, double nu, double rel)
{
    const double d = 0.1, v = 1000 * nu * 1e-6 / d;
    J in = js(kLine);
    for (auto it = medium.begin(); it != medium.end(); ++it) in.insert(it.key(), it.value());
    in = withIn(in, "branches", 0, "diameter_mm", 100);
    A nodes = in.value("nodes").toArray();
    nodes[1] = J{{"id", "T"}, {"role", "terminal"}, {"demand_ls", v * PI * d * d / 4 * 1000}};
    in["nodes"] = nodes;
    const AiCalcResult r = net(in);
    OK(r);
    NEAR(num(r.details, "density_kg_m3"), rho, 0.004);
    NEAR(num(item(r, "branches", "P"), "lambda") / 0.064 * nu, nu, rel);
}
}
void AuditSolvers::defect_waterAndAir()
{
    QFETCH(QString, medium); QFETCH(double, t); QFETCH(double, rho); QFETCH(double, nu);
    checkMedium(J{{"medium", medium}, {"fluid_temp_c", t}}, rho, nu, 0.015);
}

// Ethylene and propylene glycol in water, per cent by mass (Melinder 2010 through CoolProp 6).
void AuditSolvers::defect_glycol_data()
{
    QTest::addColumn<QString>("medium");
    QTest::addColumn<double>("pct");
    QTest::addColumn<double>("t");
    QTest::addColumn<double>("rho");
    QTest::addColumn<double>("nu");
    QTest::newRow("ethylene 30 % 50 C") << "ethylene_glycol" << 30. << 50. << 1023.4 << 1.017;
    QTest::newRow("ethylene 35 % 5 C") << "ethylene_glycol" << 35. << 5. << 1051.1 << 3.913;
    QTest::newRow("ethylene 45 % -10 C") << "ethylene_glycol" << 45. << -10. << 1071.5 << 10.015;
    QTest::newRow("propylene 35 % 30 C") << "propylene_glycol" << 35. << 30. << 1022.8 << 2.445;
    QTest::newRow("propylene 40 % 20 C") << "propylene_glycol" << 40. << 20. << 1032.3 << 4.247;
    QTest::newRow("propylene 25 % 5 C") << "propylene_glycol" << 25. << 5. << 1024.5 << 4.288;
    QTest::newRow("propylene 45 % 70 C") << "propylene_glycol" << 45. << 70. << 1001.0 << 1.177;
}
void AuditSolvers::defect_glycol()
{
    QFETCH(QString, medium); QFETCH(double, pct); QFETCH(double, t); QFETCH(double, rho); QFETCH(double, nu);
    checkMedium(J{{"medium", medium}, {"glycol_pct", pct}, {"fluid_temp_c", t}}, rho, nu, 0.04);
}

void AuditSolvers::correct_turbulentLineByHand()
{
    // 1 l/s, bore 50 mm, 100 m, sum of local coefficients 5
    const AiCalcResult r = net(withIn(js(kLine), "branches", 0, "zeta_local", 5));
    OK(r);
    NEAR(out(r, "H_req_pa"), darcy(1e-3, 0.05, 100, 5, 998.2, 1.003e-6, 0.2), 2e-3);
    NEAR(out(r, "P_shaft_kw"), out(r, "H_req_pa") * 1e-3 / 1000 / 0.7, 1e-2);
}

void AuditSolvers::defect_sameLineAsPipeSizing()
{
    // DN 50 of the network and DN 50 of hydraulic_pipe_sizing are the same steel pipe of GOST 3262-75 with a 53 mm bore
    J in = js(kLine);
    in["branches"] = A{js(R"({"id":"P","from":"S","to":"T","length_m":100,"DN_mm":50})")};
    const AiCalcResult r = net(in);
    OK(r);
    const AiCalcResult one = run("hydraulic_pipe_sizing", js(R"({"L_m":100,"Q_ls":1,"fixed_dn_mm":50,"system_kind":"cold_water","fluid_temp_c":20,"local_loss_factor":0})"));
    OK(one);
    NEAR(num(item(r, "branches", "P"), "unit_loss_pa_m"), darcy(1e-3, 0.053, 1, 0, 998.2, 1.003e-6, 0.2), 5e-3);
    NEAR(num(item(r, "branches", "P"), "unit_loss_pa_m"), out(one, "unit_head_loss_pa_m"), 2e-3);
}

void AuditSolvers::defect_laminarFlow()
{
    // Re = 0.5: lambda = 128. Re = 2310: still laminar in the other procedures (limit 2320)
    for (const double re : {0.5, 200., 2310.}) {
        J in = js(kLine);
        A nodes = in.value("nodes").toArray();
        nodes[1] = J{{"id", "T"}, {"role", "terminal"}, {"demand_m3s", re * 1.003e-6 / 0.05 * PI * 0.0025 / 4}};
        in["nodes"] = nodes;
        const AiCalcResult r = net(in);
        OK(r);
        NEAR(num(item(r, "branches", "P"), "lambda"), 64 / re, 5e-3);
    }
}

void AuditSolvers::defect_orificeDiameter()
{
    // Thin orifice in a straight pipe, Idelchik, diagram 4-15: zeta = ((1 + 0.707 sqrt(1 - f) - f) / f)^2, f = (d0/D)^2
    const AiCalcResult r = net(js(R"({"medium":"water","fluid_temp_c":20,"nodes":[{"id":"S","role":"source"},{"id":"N","role":"terminal","demand_ls":1},{"id":"F","role":"terminal","demand_ls":1}],
        "branches":[{"id":"a","from":"S","to":"N","length_m":5,"diameter_mm":40},{"id":"b","from":"S","to":"F","length_m":60,"diameter_mm":40}]})"));
    OK(r);
    const J b = item(r, "balancing", "N", "terminal");
    const double zeta = num(b, "required_zeta"), f = std::pow(num(b, "orifice_diameter_mm") / 40, 2);
    QVERIFY(zeta > 1);
    NEAR(std::pow((1 + 0.707 * std::sqrt(1 - f) - f) / f, 2), zeta, 0.03);
}

void AuditSolvers::defect_autoSizedLoopKeepsItsLimits()
{
    // Ring S-1-2-3-S with the draw-off off the axis of symmetry; every branch must keep 1.5 m/s and 250 Pa/m
    const AiCalcResult r = net(js(R"({"medium":"water","fluid_temp_c":15,"auto_size":true,"max_velocity_ms":1.5,"max_unit_loss_pa_m":250,
        "nodes":[{"id":"S","role":"source"},{"id":"1","role":"terminal","demand_ls":1},{"id":"2","role":"terminal","demand_ls":4},{"id":"3","role":"terminal","demand_ls":1}],
        "branches":[{"id":"a","from":"S","to":"1","length_m":60},{"id":"b","from":"1","to":"2","length_m":60},{"id":"c","from":"S","to":"3","length_m":20},{"id":"d","from":"3","to":"2","length_m":20}]})"));
    OK(r);
    for (const QJsonValue &v : r.details.value("branches").toArray()) {
        const J b = v.toObject();
        QVERIFY2((num(b, "velocity_ms") <= 1.5 && num(b, "unit_loss_pa_m") <= 250) || !r.limitViolations.isEmpty(),
                 qPrintable(QStringLiteral("branch %1: %2 m/s, %3 Pa/m, nothing said").arg(b.value("id").toString()).arg(num(b, "velocity_ms")).arg(num(b, "unit_loss_pa_m"))));
    }
}

void AuditSolvers::defect_exceededLimitIsNotReported()
{
    AiCalcResult r = net(withIn(js(kLine), "branches", 0, "diameter_mm", 20)); // 3.2 m/s
    OK(r);
    QVERIFY(!r.limitViolations.isEmpty());
    J in = js(kLine);
    in["branches"] = A{js(R"({"id":"P","from":"S","to":"T","length_m":100})")};
    in["nodes"] = A{js(R"({"id":"S","role":"source"})"), js(R"({"id":"T","role":"terminal","demand_ls":3000})")};
    r = net(in); // nothing in the catalogue carries 3 m3/s at 1.5 m/s
    QVERIFY(!r.ok || !r.limitViolations.isEmpty());
}

void AuditSolvers::defect_networkInputIsMisread_data()
{
    QTest::addColumn<QJsonObject>("in");
    const J ok = js(kLine);
    QTest::newRow("unknown medium") << with(ok, "medium", "mercury");
    QTest::newRow("two sources") << withIn(ok, "nodes", 1, "role", "source");
    QTest::newRow("no source") << withIn(ok, "nodes", 0, "role", "junction");
    QTest::newRow("unknown role") << withIn(ok, "nodes", 1, "role", "valve");
    QTest::newRow("two nodes with one id") << plus(ok, "nodes", js(R"({"id":"T","role":"terminal","demand_ls":2})"));
    QTest::newRow("two branches with one id") << plus(ok, "branches", js(R"({"id":"P","from":"S","to":"T","length_m":5,"diameter_mm":50})"));
    QTest::newRow("draw-off at the source") << withIn(ok, "nodes", 0, "demand_ls", 2);
    QTest::newRow("terminal without a flow") << plus(plus(ok, "nodes", js(R"({"id":"U","role":"terminal"})")), "branches", js(R"({"id":"Q","from":"T","to":"U","length_m":5,"diameter_mm":50})"));
    QTest::newRow("negative local coefficient") << withIn(ok, "branches", 0, "zeta_local", -3);
    QTest::newRow("negative roughness") << withIn(ok, "branches", 0, "roughness_mm", -0.1);
    QTest::newRow("unknown shape") << withIn(ok, "branches", 0, "shape", "oval");
    QTest::newRow("glycol 90 %") << with(with(ok, "medium", "glycol"), "glycol_pct", 90);
    QTest::newRow("water at 400 C") << with(ok, "fluid_temp_c", 400);
    QTest::newRow("flows in two units disagree") << withIn(ok, "nodes", 1, "demand_m3h", 100);
    QTest::newRow("DN and inner diameter disagree") << withIn(ok, "branches", 0, "DN_mm", 100);
    QTest::newRow("one side of a rectangular duct") << withIn(withIn(with(ok, "medium", "air"), "branches", 0, "shape", "rectangular"), "branches", 0, "width_mm", 200);
}
void AuditSolvers::defect_networkInputIsMisread()
{
    QFETCH(QJsonObject, in);
    REFUSED(net(in));
}

void AuditSolvers::defect_networkSilentAssumption_data()
{
    QTest::addColumn<QJsonObject>("in");
    QTest::addColumn<QString>("word");
    J bare = js(kLine);
    bare.remove("medium");
    bare.remove("fluid_temp_c");
    QTest::newRow("medium") << bare << "вода";
    QTest::newRow("temperature") << bare << "°C";
    QTest::newRow("efficiency") << js(kLine) << "КПД";
    QTest::newRow("static height is in the pump head") << withIn(js(kLine), "nodes", 1, "elevation_m", 10) << "геометрич";
}
void AuditSolvers::defect_networkSilentAssumption()
{
    QFETCH(QJsonObject, in); QFETCH(QString, word);
    const AiCalcResult r = net(in);
    OK(r);
    QVERIFY2(says(r, {word.toUtf8().constData()}), qPrintable(word + QStringLiteral(" is not mentioned")));
}

// ===================== electrical tree =====================

void AuditSolvers::correct_electricalSumsByHand()
{
    // 10 kW cos 0.9 and 20 kW cos 0.8, demand 0.8 and 0.9, panel 0.9
    J in = js(kTree);
    in["nodes"] = A{js(R"({"id":"P1","parent":"TP","kind":"panel","ks":0.9,"length_m":20,"S_mm2":70})"),
                    js(R"({"id":"L1","parent":"P1","kind":"load","P_kw":10,"kd":0.8,"cos_phi":0.9,"phases":3,"length_m":30,"S_mm2":10})"),
                    js(R"({"id":"L2","parent":"P1","kind":"load","P_kw":20,"kd":0.9,"cos_phi":0.8,"phases":3,"length_m":30,"S_mm2":16})")};
    const AiCalcResult r = tree(in);
    OK(r);
    const double p = (8 + 18) * 0.9, q = (8 * std::tan(std::acos(0.9)) + 18 * 0.75) * 0.9, s = std::hypot(p, q);
    const J panel = item(r, "nodes", "P1");
    NEAR(num(panel, "P_kw"), p, 1e-3);
    NEAR(num(panel, "Q_kvar"), q, 1e-3);
    NEAR(num(panel, "Ib_a"), s * 1000 / (S3 * 400), 1e-3);
    NEAR(num(panel, "cos_phi"), p / s, 1e-3);
}

void AuditSolvers::defect_onePhaseLoadsOnThreePhasePanel()
{
    // One 230 V load of 3.68 kW: 16 A in one phase and in the feeder; as if spread over three phases it would be 5.3 A
    J in = js(kTree);
    in["nodes"] = A{js(R"({"id":"P1","parent":"TP","kind":"panel","phases":3,"length_m":20,"S_mm2":10})"),
                    js(R"({"id":"L1","parent":"P1","kind":"load","P_kw":3.68,"cos_phi":1,"phases":1,"length_m":10,"S_mm2":4})")};
    AiCalcResult r = tree(in);
    OK(r);
    NEAR(num(item(r, "nodes", "L1"), "Ib_a"), 16, 1e-3);
    NEAR(num(item(r, "nodes", "P1"), "Ib_a"), 16, 1e-3);
    QVERIFY(num(item(r, "nodes", "P1"), "In_a") >= 16);
    // Four equal loads: two of them share a phase
    for (int i = 2; i <= 4; ++i) in = plus(in, "nodes", with(js(R"({"parent":"P1","kind":"load","P_kw":3.68,"cos_phi":1,"phases":1,"length_m":10,"S_mm2":4})"), "id", QStringLiteral("L%1").arg(i)));
    r = tree(in);
    NEAR(num(item(r, "nodes", "P1"), "Ib_a"), 32, 1e-3);
    // Three on one named phase
    for (int i = 1; i <= 3; ++i) in = withIn(in, "nodes", i, "phase", "A");
    r = tree(in);
    NEAR(num(item(r, "nodes", "P1"), "Ib_a"), 48, 1e-3);
}

void AuditSolvers::defect_sameNumbersAsGroupCalculation()
{
    // The same panel by electrical_groups_load_drop and by the tree
    const AiCalcResult g = run("electrical_groups_load_drop", js(R"({"X0_ohm_per_km":0.08,"feeder_L_m":40,"feeder_S_mm2":16,"temp_c":20,
        "groups":[{"name":"L1","P_kw":3,"cos_phi":0.95,"phases":1,"L_m":30,"S_mm2":2.5,"kd":0.9},{"name":"L2","P_kw":4,"cos_phi":0.9,"phases":1,"L_m":25,"S_mm2":4},
                  {"name":"M1","P_kw":11,"cos_phi":0.85,"phases":3,"L_m":45,"S_mm2":6}]})"));
    OK(g);
    const AiCalcResult r = tree(js(R"({"source":{"id":"TP","transformer_kva":630,"uk_pct":5.5,"transformer_connection":"D/yn"},"temp_c":20,
        "nodes":[{"id":"P1","parent":"TP","kind":"panel","phases":3,"length_m":40,"S_mm2":16},
                 {"id":"L1","parent":"P1","kind":"load","P_kw":3,"cos_phi":0.95,"phases":1,"length_m":30,"S_mm2":2.5,"kd":0.9},
                 {"id":"L2","parent":"P1","kind":"load","P_kw":4,"cos_phi":0.9,"phases":1,"length_m":25,"S_mm2":4},
                 {"id":"M1","parent":"P1","kind":"load","P_kw":11,"cos_phi":0.85,"phases":3,"length_m":45,"S_mm2":6}]})"));
    OK(r);
    for (const QJsonValue &v : g.details.value("groups").toArray()) {
        const J a = v.toObject(), b = item(r, "nodes", a.value("name").toString().toUtf8().constData());
        NEAR(num(b, "Ib_a"), num(a, "I_a"), 1e-3);
        NEAR(num(b, "In_a"), num(a, "recommended_mcb_a"), 0);
        NEAR(num(b, "Iz_a"), num(a, "cable_iz_a"), 0);
        NEAR(num(b, "branch_dU_pct"), num(a, "dU_percent"), 5e-3);
        QCOMPARE(b.value("coordination_ok").toBool(), a.value("coordination_ok").toBool());
    }
    const J p = item(r, "nodes", "P1");
    NEAR(num(p, "Ib_a"), out(g, "I_max_phase_a"), 1e-3);
    NEAR(num(p, "branch_dU_pct"), out(g, "feeder_dU_percent"), 1e-2);
}

void AuditSolvers::defect_sameNumbersAsShortCircuit()
{
    const AiCalcResult r = tree(js(R"({"source":{"id":"TP","transformer_kva":400,"uk_pct":4.5,"transformer_connection":"D/yn"},
        "nodes":[{"id":"L1","parent":"TP","kind":"load","P_kw":20,"cos_phi":0.9,"phases":3,"length_m":80,"S_mm2":16,"In_a":50,"mcb_curve":"C"}]})"));
    OK(r);
    const J n = item(r, "nodes", "L1");
    // By hand: transformer 18 mOhm, R 0.3 of it; cable 0.0175 / 16 * 80 = 87.5 mOhm at 20 C, x 6.4 mOhm
    const double z = 0.045 * 160000 / 400e3, rt = 0.3 * z, xt = z * std::sqrt(1 - 0.09), rc = 0.0175 * 80 / 16, xc = 0.08e-3 * 80, hot = 1 + 0.00393 * 50;
    NEAR(num(n, "Ik3_ka"), 1.05 * 400 / S3 / std::hypot(rt + rc, xt + xc) / 1000, 3e-3);
    NEAR(num(n, "Ik1_ka"), 0.95 * 230 / std::hypot(rt + 2 * rc * hot, xt + 2 * xc) / 1000, 3e-3);
    const AiCalcResult s = run("short_circuit_phase_zero", js(R"({"L_m":80,"S_mm2":16,"transformer_kva":400,"transformer_uk_pct":4.5,"transformer_connection":"D/yn","mcb_a":50,"mcb_curve":"C"})"));
    OK(s);
    NEAR(num(n, "Ik3_ka"), out(s, "I_k3_a") / 1000, 2e-3);
    NEAR(num(n, "Ik1_ka"), out(s, "I_k1_min_a") / 1000, 2e-3);
    QCOMPARE(n.value("short_circuit_trip_ok").toBool(), s.details.value("instantaneous_trip_ok").toBool());
}

// PUE tables 1.3.4 and 1.3.5, three-core cable; breaker not below 1.1 Ib.
void AuditSolvers::defect_cableAndBreakerByPue_data()
{
    QTest::addColumn<double>("kw");
    QTest::addColumn<QString>("material");
    QTest::addColumn<double>("in");
    QTest::addColumn<double>("s");
    QTest::newRow("10 kW copper") << 10. << "cu" << 20. << 2.5;   // 16.04 A -> 17.6 -> 20 A -> 21 A
    QTest::newRow("15 kW copper") << 15. << "cu" << 32. << 6.;    // 24.06 -> 26.5 -> 32 -> 34
    QTest::newRow("30 kW copper") << 30. << "cu" << 63. << 16.;   // 48.1 -> 52.9 -> 63 -> 70
    QTest::newRow("60 kW copper") << 60. << "cu" << 125. << 50.;  // 96.2 -> 105.9 -> 125 -> 135
    QTest::newRow("30 kW aluminium") << 30. << "al" << 63. << 25.; // 63 -> 65
    QTest::newRow("60 kW aluminium") << 60. << "al" << 125. << 70.; // 125 -> 135
}
void AuditSolvers::defect_cableAndBreakerByPue()
{
    QFETCH(double, kw); QFETCH(QString, material); QFETCH(double, in); QFETCH(double, s);
    const AiCalcResult r = tree(J{{"source", js(R"({"id":"TP","transformer_kva":1000,"uk_pct":5.5,"transformer_connection":"D/yn"})")},
                                  {"nodes", A{J{{"id", "L"}, {"parent", "TP"}, {"kind", "load"}, {"P_kw", kw}, {"cos_phi", 0.9}, {"phases", 3}, {"length_m", 5}, {"material", material}}}}});
    OK(r);
    const J n = item(r, "nodes", "L");
    NEAR(num(n, "In_a"), in, 0);
    NEAR(num(n, "S_mm2"), s, 0);
}

void AuditSolvers::defect_phaseVoltageFollowsLineVoltage()
{
    // 380 V line voltage means 220 V phase voltage: 2.2 kW is 10 A
    J in = js(kTree);
    in["source"] = with(in.value("source").toObject(), "U_line_v", 380);
    in["nodes"] = A{js(R"({"id":"L1","parent":"TP","kind":"load","P_kw":2.2,"cos_phi":1,"phases":1,"length_m":10,"S_mm2":4})")};
    const AiCalcResult r = tree(in);
    OK(r);
    NEAR(num(item(r, "nodes", "L1"), "Ib_a"), 10, 1e-3);
}

void AuditSolvers::defect_electricalLimitIsNotReported_data()
{
    QTest::addColumn<QJsonObject>("in");
    const J ok = js(kTree);
    QTest::newRow("breaker larger than the cable allows") << withIn(ok, "nodes", 1, "In_a", 63);
    QTest::newRow("breaker smaller than the load") << withIn(ok, "nodes", 1, "In_a", 10);
    QTest::newRow("voltage drop") << withIn(ok, "nodes", 1, "length_m", 500);
    QTest::newRow("no trip at the end of the line") << withIn(withIn(ok, "nodes", 1, "length_m", 250), "nodes", 1, "mcb_curve", "D");
    QTest::newRow("breakers of one rating in series") << withIn(withIn(ok, "nodes", 0, "In_a", 25), "nodes", 1, "In_a", 25);
    QTest::newRow("no breaker and no cable for 5 MW") << withIn(ok, "nodes", 1, "P_kw", 5000);
}
void AuditSolvers::defect_electricalLimitIsNotReported()
{
    QFETCH(QJsonObject, in);
    const AiCalcResult r = tree(in);
    QVERIFY2(!r.ok || !r.limitViolations.isEmpty(), "nothing said");
}

void AuditSolvers::defect_electricalInputIsMisread_data()
{
    QTest::addColumn<QJsonObject>("in");
    const J ok = js(kTree);
    QTest::newRow("Y/Yn transformer") << with(ok, "source", js(R"({"id":"TP","transformer_kva":630,"uk_pct":5.5,"transformer_connection":"Y/Yn"})"));
    QTest::newRow("three-phase load on a one-phase panel") << withIn(ok, "nodes", 0, "phases", 1);
    QTest::newRow("load feeds another load") << plus(ok, "nodes", js(R"({"id":"L2","parent":"L1","kind":"load","P_kw":5,"length_m":5,"S_mm2":4})"));
    QTest::newRow("unknown kind") << withIn(ok, "nodes", 1, "kind", "generator");
    QTest::newRow("unknown material") << withIn(ok, "nodes", 1, "material", "steel");
    QTest::newRow("unknown breaker curve") << withIn(ok, "nodes", 1, "mcb_curve", "Z");
    QTest::newRow("line without a length") << with(ok, "nodes", A{js(R"({"id":"L1","parent":"TP","kind":"load","P_kw":10,"S_mm2":6})")});
    QTest::newRow("negative length") << withIn(ok, "nodes", 1, "length_m", -30);
    QTest::newRow("load given by a panel itself") << withIn(ok, "nodes", 0, "P_kw", 40);
    QTest::newRow("uk 60 %") << with(ok, "source", js(R"({"id":"TP","transformer_kva":630,"uk_pct":60})"));
    QTest::newRow("line and phase voltage disagree") << with(ok, "source", js(R"({"id":"TP","transformer_kva":630,"uk_pct":5.5,"U_line_v":400,"U_phase_v":400})"));
}
void AuditSolvers::defect_electricalInputIsMisread()
{
    QFETCH(QJsonObject, in);
    REFUSED(tree(in));
}

void AuditSolvers::defect_electricalSilentAssumption_data()
{
    QTest::addColumn<QJsonObject>("in");
    QTest::addColumn<QString>("word");
    J bare = js(kTree);
    bare["source"] = js(R"({"id":"TP","transformer_kva":630})");
    bare["nodes"] = A{js(R"({"id":"P1","parent":"TP","kind":"panel","length_m":20})"), js(R"({"id":"L1","parent":"P1","kind":"load","P_kw":10,"length_m":30})")};
    QTest::newRow("uk") << bare << "uk";
    QTest::newRow("winding connection") << bare << "Y/Yн";
    QTest::newRow("cos phi") << bare << "cos";
    QTest::newRow("cable table and laying") << bare << "ПУЭ";
    QTest::newRow("selectivity is only a ratio of ratings") << bare << "селективн";
    QTest::newRow("breaking capacity") << bare << "отключающ";
}
void AuditSolvers::defect_electricalSilentAssumption()
{
    QFETCH(QJsonObject, in); QFETCH(QString, word);
    const AiCalcResult r = tree(in);
    OK(r);
    QVERIFY2(says(r, {word.toUtf8().constData()}), qPrintable(word + QStringLiteral(" is not mentioned")));
}

// ===================== inputs of all four =====================

void AuditSolvers::defect_unitsInText_data()
{
    QTest::addColumn<QString>("proc");
    QTest::addColumn<QJsonObject>("text");
    QTest::addColumn<QJsonObject>("plain");
    QTest::addColumn<QString>("key");
    const J b = beam(5, "pinned", "roller", J{{"qy_kn_m", -5}});
    QTest::newRow("coordinate 5000 mm") << "frame_beam_2d_3d_fea" << withIn(b, "nodes", 1, "x", "5000 mm") << b << "M_max_knm";
    QTest::newRow("load -5 кН/м") << "frame_beam_2d_3d_fea" << withIn(b, "members", 0, "qy_kn_m", QStringLiteral("-5 кН/м")) << b << "M_max_knm";
    QTest::newRow("deflection limit 1/250") << "frame_beam_2d_3d_fea" << with(b, "deflection_limit_ratio", "250") << b << "max_deflection_utilization";
    const J c = js(kChain);
    QTest::newRow("deviation 0,2 мм") << "mechanical_tolerance_chain" << withIn(c, "links", 0, "es_mm", QStringLiteral("0,2 мм")) << c << "max_min_ES_mm";
    QTest::newRow("deviation 200 мкм") << "mechanical_tolerance_chain" << withIn(c, "links", 0, "es_mm", QStringLiteral("200 мкм")) << c << "max_min_ES_mm";
    const J n = js(kLine);
    QTest::newRow("length 100 м") << "hydraulic_duct_network_solver" << withIn(n, "branches", 0, "length_m", QStringLiteral("100 м")) << n << "H_req_pa";
    QTest::newRow("flow 3,6 м3/ч") << "hydraulic_duct_network_solver" << withIn(n, "nodes", 1, "demand_ls", QStringLiteral("3,6 м3/ч")) << n << "H_req_pa";
    const J t = js(kTree);
    QTest::newRow("power 10000 Вт") << "electrical_distribution_tree" << withIn(t, "nodes", 1, "P_kw", QStringLiteral("10000 Вт")) << t << "total_P_kw";
    QTest::newRow("length 30 м") << "electrical_distribution_tree" << withIn(t, "nodes", 1, "length_m", QStringLiteral("30 м")) << t << "max_cumulative_dU_pct";
    QTest::newRow("phases 3ф") << "electrical_distribution_tree" << withIn(t, "nodes", 1, "phases", QStringLiteral("3ф")) << t << "total_P_kw";
}
// Cantilever 2 m carrying a 4 m span on a hinge, 10 kN/m on the span: wall moment 10*4/2*2 = 40, without the hinge 31.1.
void AuditSolvers::hingeNames_data()
{
    QTest::addColumn<QJsonObject>("left");
    QTest::addColumn<QJsonObject>("right");
    QTest::newRow("release_j") << J{{"release_j", true}} << J{};
    QTest::newRow("release_end") << J{{"release_end", true}} << J{};
    QTest::newRow("hinge_start of the next member") << J{} << J{{"hinge_start", true}};
    QTest::newRow("both members say so") << J{{"release_end", true}} << J{{"release_start", true}};
}
void AuditSolvers::hingeNames()
{
    QFETCH(QJsonObject, left); QFETCH(QJsonObject, right);
    J a{{"id", "M1"}, {"start", "A"}, {"end", "B"}, {"profile", "IPE 300"}}, b{{"id", "M2"}, {"start", "B"}, {"end", "C"}, {"profile", "IPE 300"}, {"qy_kn_m", -10}};
    for (auto it = left.begin(); it != left.end(); ++it) a.insert(it.key(), it.value());
    for (auto it = right.begin(); it != right.end(); ++it) b.insert(it.key(), it.value());
    const AiCalcResult r = run("frame_beam_2d_3d_fea", J{{"dimension", "2d"}, {"members", A{a, b}},
        {"nodes", A{J{{"id", "A"}, {"x", 0}, {"y", 0}, {"support", "fixed"}}, J{{"id", "B"}, {"x", 2}, {"y", 0}}, J{{"id", "C"}, {"x", 6}, {"y", 0}, {"support", "roller"}}}}});
    OK(r);
    NEAR(out(r, "M_max_knm"), 40, 1e-3);
}
void AuditSolvers::defect_unitsInText()
{
    QFETCH(QString, proc); QFETCH(QJsonObject, text); QFETCH(QJsonObject, plain); QFETCH(QString, key);
    const AiCalcResult a = run(proc.toLatin1().constData(), text), b = run(proc.toLatin1().constData(), plain);
    OK(b);
    OK(a);
    NEAR(a.outputs.value(key), b.outputs.value(key), 1e-6);
}

void AuditSolvers::defect_unknownFieldIsSilent_data()
{
    QTest::addColumn<QString>("proc");
    QTest::addColumn<QJsonObject>("in");
    QTest::addColumn<QString>("name");
    const J b = beam(5, "pinned", "roller", J{{"qy_kn_m", -5}});
    QTest::newRow("settlement of a support") << "frame_beam_2d_3d_fea" << withIn(b, "nodes", 1, "settlement_mm", 10) << "settlement_mm";
    QTest::newRow("load factor") << "frame_beam_2d_3d_fea" << with(b, "gamma_f", 1.3) << "gamma_f";
    QTest::newRow("distribution of a link") << "mechanical_tolerance_chain" << withIn(js(kChain), "links", 0, "distribution", "uniform") << "distribution";
    QTest::newRow("Hazen-Williams C") << "hydraulic_duct_network_solver" << withIn(js(kLine), "branches", 0, "hazen_c", 120) << "hazen_c";
    QTest::newRow("laying method") << "electrical_distribution_tree" << withIn(js(kTree), "nodes", 1, "laying", "ground") << "laying";
}
void AuditSolvers::defect_unknownFieldIsSilent()
{
    QFETCH(QString, proc); QFETCH(QJsonObject, in); QFETCH(QString, name);
    const AiCalcResult r = run(proc.toLatin1().constData(), in);
    QVERIFY2(r.warnings.join(QLatin1Char(' ')).contains(name) || r.errorMessage.contains(name), "the field is dropped without a word");
}

void AuditSolvers::defect_nonFinite_data()
{
    QTest::addColumn<QString>("proc");
    QTest::addColumn<QJsonObject>("in");
    const J b = beam(5, "pinned", "roller", J{{"qy_kn_m", -5}});
    QTest::newRow("load 1e308") << "frame_beam_2d_3d_fea" << withIn(b, "members", 0, "qy_kn_m", 1e308);
    QTest::newRow("coordinate 1e200") << "frame_beam_2d_3d_fea" << withIn(b, "nodes", 1, "x", 1e200);
    QTest::newRow("deviation 1e308") << "mechanical_tolerance_chain" << withIn(js(kChain), "links", 0, "es_mm", 1e308);
    QTest::newRow("flow 1e300") << "hydraulic_duct_network_solver" << withIn(js(kLine), "nodes", 1, "demand_ls", 1e300);
    QTest::newRow("power 1e306") << "electrical_distribution_tree" << withIn(js(kTree), "nodes", 1, "P_kw", 1e306);
}
void AuditSolvers::defect_nonFinite()
{
    QFETCH(QString, proc); QFETCH(QJsonObject, in);
    REFUSED(run(proc.toLatin1().constData(), in));
}

// ===================== fragments for the drawing =====================

void AuditSolvers::defect_schematicGraphShowsEveryNode()
{
    // A panel without consumers and an unnamed load: each must have a symbol, a breaker and a line to its parent
    J in = plus(js(kTree), "nodes", js(R"({"id":"P2","parent":"P1","kind":"panel","P_kw":12,"cos_phi":0.9,"length_m":15,"S_mm2":10})"));
    const AiCalcResult r = tree(in);
    OK(r);
    const J g = r.details.value("schematic_graph").toObject();
    QSet<QString> ids;
    for (const QJsonValue &v : g.value("nodes").toArray()) {
        const QString id = v.toObject().value("id").toString();
        QVERIFY2(!ids.contains(id), qPrintable(id));
        ids.insert(id);
    }
    for (const QJsonValue &v : g.value("connections").toArray()) {
        for (const char *end : {"from", "to"}) {
            const QString ref = v.toObject().value(QLatin1String(end)).toString();
            QVERIFY2(ids.contains(ref.section(QLatin1Char('.'), 0, 0)), qPrintable(ref));
        }
    }
    const QString all = QString::fromUtf8(QJsonDocument(g).toJson());
    for (const char *w : {"P1", "P2", "L1"}) QVERIFY2(all.contains(QLatin1String(w)), w);
    // An id with a dot would break "node.port"
    const AiCalcResult dot = tree(withIn(js(kTree), "nodes", 1, "id", QStringLiteral("QF1.1")));
    if (dot.ok) {
        for (const QJsonValue &v : dot.details.value("schematic_graph").toObject().value("connections").toArray()) {
            QCOMPARE(v.toObject().value("to").toString().count(QLatin1Char('.')), 1);
        }
    }
}

void AuditSolvers::defect_electricalDrawingInventsData()
{
    J in = js(kTree);
    in["source"] = js(R"({"id":"TP","r_sys_mohm":5,"x_sys_mohm":15})");
    const AiCalcResult r = tree(in);
    OK(r);
    const QString all = QString::fromUtf8(QJsonDocument(r.details).toJson());
    QVERIFY2(!all.contains(QStringLiteral("0 кВА")), "transformer 0 kVA on the drawing");
    QVERIFY2(!all.contains(QStringLiteral("ВВГнг")), "a cable brand nobody gave");
}

void AuditSolvers::defect_drawingToolTakesTheResults()
{
    // The results are announced as ready arguments of the drawing tool; an argument outside its schema is refused as unknown
    const A tools = AiAgentService().toolDefinitions();
    J props;
    for (const QJsonValue &v : tools) {
        if (v.toObject().value("name").toString() == QLatin1String("build_dwg_drawing")) props = v.toObject().value("inputSchema").toObject().value("properties").toObject();
    }
    QVERIFY(!props.isEmpty());
    for (const char *key : {"schematic_graph", "cad_diagrams"}) QVERIFY2(props.contains(QLatin1String(key)), key);
}

void AuditSolvers::defect_cableLabelIsWhole()
{
    J in = js(kTree);
    in = withIn(in, "nodes", 1, "name", QStringLiteral("Насос"));
    for (int i = 2; i <= 4; ++i) {
        in = plus(in, "nodes", J{{"id", QStringLiteral("L%1").arg(i)}, {"parent", "P1"}, {"kind", "load"}, {"P_kw", 3 * i}, {"cos_phi", 0.9}, {"phases", 3}, {"length_m", 30 + i}, {"S_mm2", 10}});
    }
    const AiCalcResult r = tree(in);
    OK(r);
    QTemporaryDir dir;
    const QString file = dir.filePath("tree.dwg");
    const J built = AiDwgEngine::buildDwgDrawing(J{{"output_path", file}, {"schematic_graph", r.details.value("schematic_graph")}});
    QVERIFY2(built.value("ok").toBool(), QJsonDocument(built).toJson().constData());
    const J seen = AiDwgEngine::inspectDwg(J{{"file_path", file}}).value("result").toObject();
    QString texts;
    for (const QJsonValue &v : seen.value("texts").toArray()) texts += v.toObject().value("text").toString() + QLatin1Char('\n');
    int labels = 0;
    for (const QJsonValue &v : r.details.value("schematic_graph").toObject().value("connections").toArray()) {
        const QString label = v.toObject().value("label").toString();
        if (label.isEmpty()) continue;
        ++labels;
        for (const QString &part : label.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
            QVERIFY2(texts.contains(part), qPrintable(part + QStringLiteral(" of \"") + label + QStringLiteral("\" is not in\n") + texts));
        }
    }
    QCOMPARE(labels, 5);
}

namespace {
A onLayer(const AiCalcResult &r, const char *layer)
{
    A all;
    for (const QJsonValue &v : r.details.value("cad_diagrams").toObject().value("entities").toArray()) {
        if (v.toObject().value("layer").toString() == QString::fromUtf8(layer)) all.append(v);
    }
    return all;
}
}

void AuditSolvers::defect_momentDiagramOnTensionSide()
{
    // Building practice: ordinates of M stand on the stretched side. A loaded span stretches the bottom, a loaded cantilever the top
    const auto offset = [](const J &in, bool middle) {
        for (const QJsonValue &v : onLayer(fea(in), "КР_Эпюра_M")) {
            const A p = v.toObject().value("points").toArray();
            if (p.size() > 10) return p.at(middle ? p.size() / 2 : 1).toArray().at(1).toDouble() - p.at(0).toArray().at(1).toDouble();
        }
        return 0.0;
    };
    const double span = offset(beam(6, "pinned", "roller", J{{"qy_kn_m", -10}}), true);
    const double cantilever = offset(beam(3, "fixed", "", J{{"qy_kn_m", -10}}), false);
    QVERIFY2(span < -100 && cantilever > 100, qPrintable(QStringLiteral("span %1, cantilever %2").arg(span).arg(cantilever)));
}

void AuditSolvers::defect_supportsLookAlike()
{
    QStringList kinds;
    for (const char *support : {"fixed", "pinned", "roller"}) {
        const AiCalcResult r = fea(beam(6, support, "fixed", J{{"qy_kn_m", -10}}));
        OK(r);
        const QString shape = QString::fromUtf8(QJsonDocument(onLayer(r, "КР_Опоры")).toJson());
        QVERIFY2(!kinds.contains(shape), support);
        kinds << shape;
    }
}

void AuditSolvers::defect_loadsAreNotDrawn()
{
    J in = beam(6, "pinned", "roller", J{{"qy_kn_m", -13.7}});
    in["member_loads"] = A{js(R"({"member":"M","type":"point","py_kn":-41.3,"a_m":2})")};
    const AiCalcResult r = fea(in);
    OK(r);
    const QString all = QString::fromUtf8(QJsonDocument(r.details.value("cad_diagrams").toObject()).toJson());
    for (const char *w : {"13.7", "41.3"}) QVERIFY2(all.contains(QLatin1String(w)), w);
}

QTEST_GUILESS_MAIN(AuditSolvers)
#include "tst_AuditSolvers.moc"
