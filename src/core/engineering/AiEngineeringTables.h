#ifndef AIENGINEERINGTABLES_H
#define AIENGINEERINGTABLES_H

// Tables shared by every engineering procedure: electrical, water, air, glycols, pipes, ducts, steel sections.
#include "engineering/AiCalcRegistry.h"

#include <QString>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace AiTables
{

// Nominal phase voltage of a star network (IEC 60038, GOST 29322-2014, ANSI C84.1).
inline double phaseVoltageFor(double lineV)
{
    static constexpr std::array<std::array<double, 2>, 7> kNominal = {{
        {{208.0, 120.0}}, {{380.0, 220.0}}, {{400.0, 230.0}}, {{415.0, 240.0}}, {{480.0, 277.0}}, {{660.0, 380.0}}, {{690.0, 400.0}}
    }};
    for (const std::array<double, 2>& pair : kNominal) {
        if (std::fabs(lineV - pair[0]) < 0.5) {
            return pair[1];
        }
    }
    return lineV / std::sqrt(3.0);
}

// Insulation temperature limit of PVC cables: the resistance a loaded or short-circuited line really has.
inline constexpr double kHotConductorC = 70.0;
inline constexpr double kAlphaCu = 0.00393;
inline constexpr double kAlphaAl = 0.00403;

inline double conductorRho(const AiCalcProfile& profile, bool isCu)
{
    return isCu ? profile.rhoCuOhmMm2PerM : profile.rhoAlOhmMm2PerM;
}

inline double rhoAt(double rho20, double alphaPerK, double tempC)
{
    return rho20 * (1.0 + alphaPerK * (tempC - 20.0));
}

// Rated currents: IEC 60898-1 up to 125 A, IEC 60947-2 preferred ratings above.
// The design current gets a 10 % margin. Returns 0 when no rating is large enough.
inline int pickBreakerRating(double designA)
{
    static constexpr std::array<int, 30> kRatings = {
        6, 10, 13, 16, 20, 25, 32, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400,
        500, 630, 800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6300
    };
    for (int rating : kRatings) {
        if (rating >= designA * 1.1) {
            return rating;
        }
    }
    return 0;
}

// PUE, continuous current of one three-core wire or cable, conductor 65 C, air 25 C, no correction factors:
// 1.5..120 mm2 in a conduit (tables 1.3.4 copper, 1.3.5 aluminium), 150..185 mm2 in air (tables 1.3.6, 1.3.7).
struct AmpacityRow { double sMm2; double cuA; double alA; };
inline constexpr std::array<AmpacityRow, 14> kAmpacity = {{
    {1.5, 15.0, 0.0}, {2.5, 21.0, 16.0}, {4.0, 27.0, 21.0}, {6.0, 34.0, 26.0}, {10.0, 50.0, 38.0},
    {16.0, 70.0, 55.0}, {25.0, 85.0, 65.0}, {35.0, 100.0, 75.0}, {50.0, 135.0, 105.0}, {70.0, 175.0, 135.0},
    {95.0, 215.0, 165.0}, {120.0, 250.0, 190.0}, {150.0, 305.0, 235.0}, {185.0, 350.0, 270.0}
}};

inline QString ampacitySource()
{
    return QStringLiteral("ПУЭ, один трёхжильный кабель: 1,5–120 мм² в трубе (табл. 1.3.4 Cu, 1.3.5 Al), 150–185 мм² в воздухе (табл. 1.3.6, 1.3.7); жила 65 °C, воздух 25 °C, без поправочных коэффициентов");
}

// Current of the largest tabulated section that does not exceed sMm2; 0 when the table has no such section.
inline double ampacityOf(double sMm2, bool isCu)
{
    double limit = 0.0;
    for (const AmpacityRow& row : kAmpacity) {
        if (sMm2 >= row.sMm2 - 1e-6) {
            limit = isCu ? row.cuA : row.alA;
        }
    }
    return limit;
}

// Smallest tabulated section for the current; 0 when a single cable of the table is not enough.
inline double sectionForAmpacity(double minA, bool isCu)
{
    for (const AmpacityRow& row : kAmpacity) {
        if ((isCu ? row.cuA : row.alA) >= minA - 1e-9) {
            return row.sMm2;
        }
    }
    return 0.0;
}

inline int phaseIndex(const QString& text)
{
    const QString t = text.trimmed().toUpper();
    if (t == QLatin1String("A") || t == QStringLiteral("А") || t == QLatin1String("L1") || t == QLatin1String("1")) return 0;
    if (t == QLatin1String("B") || t == QStringLiteral("В") || t == QLatin1String("L2") || t == QLatin1String("2")) return 1;
    if (t == QLatin1String("C") || t == QStringLiteral("С") || t == QLatin1String("L3") || t == QLatin1String("3")) return 2;
    return -1;
}

struct WaterPoint { double tempC; double rho; double nu; };

// Saturated water, IAPWS-95 density and IAPWS 2008 viscosity.
inline constexpr std::array<WaterPoint, 18> kWater = {{
    {0.0, 999.8, 1.792e-6}, {5.0, 1000.0, 1.518e-6}, {10.0, 999.7, 1.306e-6}, {15.0, 999.1, 1.139e-6}, {20.0, 998.2, 1.003e-6},
    {30.0, 995.6, 0.801e-6}, {40.0, 992.2, 0.658e-6}, {50.0, 988.0, 0.553e-6}, {60.0, 983.2, 0.474e-6}, {70.0, 977.8, 0.413e-6},
    {80.0, 971.8, 0.364e-6}, {90.0, 965.3, 0.325e-6}, {100.0, 958.4, 0.294e-6}, {110.0, 951.0, 0.268e-6}, {120.0, 943.1, 0.246e-6},
    {130.0, 934.8, 0.228e-6}, {140.0, 926.1, 0.212e-6}, {150.0, 917.0, 0.199e-6}
}};

inline WaterPoint waterAt(double tempC)
{
    size_t i = 0;
    while (i + 2 < kWater.size() && tempC > kWater[i + 1].tempC) {
        ++i;
    }
    const WaterPoint& a = kWater[i];
    const WaterPoint& b = kWater[i + 1];
    const double f = (tempC - a.tempC) / (b.tempC - a.tempC);
    return WaterPoint{tempC, a.rho + f * (b.rho - a.rho), a.nu + f * (b.nu - a.nu)};
}

// Aqueous glycols by mass fraction: Melinder (IIR 2010) correlations as in CoolProp. nu in mm2/s.
struct GlycolPoint { double tempC; double rho; double nu; };
struct GlycolRow { double massPct; double freezeC; std::vector<GlycolPoint> points; };
inline const std::vector<GlycolRow> kEthyleneGlycol = {
    {10, -3.4, {{-3.2, 1013.8, 2.591}, {0.0, 1013.6, 2.313}, {10.0, 1012.5, 1.673}, {20.0, 1010.6, 1.261}, {30.0, 1007.8, 0.9868},
         {40.0, 1004.3, 0.7979}, {50.0, 1000.1, 0.6639}, {60.0, 995.2, 0.5661}, {70.0, 989.7, 0.4925}, {80.0, 983.6, 0.4352}, {90.0, 976.8, 0.3891},
         {100.0, 969.6, 0.3505}}},
    {20, -7.9, {{-7.8, 1030.2, 4.168}, {0.0, 1029.1, 3.088}, {10.0, 1026.9, 2.191}, {20.0, 1024.1, 1.623}, {30.0, 1020.6, 1.25},
         {40.0, 1016.4, 0.9969}, {50.0, 1011.6, 0.8199}, {60.0, 1006.2, 0.6926}, {70.0, 1000.2, 0.5986}, {80.0, 993.8, 0.5271},
         {90.0, 986.8, 0.4711}, {100.0, 979.3, 0.4256}}},
    {30, -14.6, {{-14.4, 1048.4, 7.578}, {-10.0, 1047.5, 6.213}, {0.0, 1045.0, 4.113}, {10.0, 1041.8, 2.863}, {20.0, 1038.0, 2.087},
         {30.0, 1033.7, 1.585}, {40.0, 1028.8, 1.25}, {50.0, 1023.4, 1.017}, {60.0, 1017.5, 0.8512}, {70.0, 1011.1, 0.729}, {80.0, 1004.3, 0.6361},
         {90.0, 997.0, 0.563}, {100.0, 989.4, 0.503}}},
    {40, -23.8, {{-23.7, 1067.6, 17.23}, {-20.0, 1066.7, 14.06}, {-10.0, 1063.8, 8.508}, {0.0, 1060.4, 5.48}, {10.0, 1056.4, 3.736},
         {20.0, 1051.9, 2.68}, {30.0, 1046.8, 2.012}, {40.0, 1041.4, 1.57}, {50.0, 1035.4, 1.267}, {60.0, 1029.1, 1.052}, {70.0, 1022.4, 0.8916},
         {80.0, 1015.4, 0.7681}, {90.0, 1008.1, 0.6684}, {100.0, 1000.5, 0.5841}}},
    {50, -36.0, {{-35.8, 1086.5, 57.81}, {-30.0, 1085.1, 38.5}, {-20.0, 1082.2, 20.49}, {-10.0, 1078.7, 11.85}, {0.0, 1074.6, 7.379},
         {10.0, 1070.0, 4.913}, {20.0, 1064.9, 3.468}, {30.0, 1059.4, 2.576}, {40.0, 1053.4, 1.997}, {50.0, 1047.1, 1.603}, {60.0, 1040.5, 1.321},
         {70.0, 1033.6, 1.11}, {80.0, 1026.4, 0.9435}, {90.0, 1019.0, 0.8042}, {100.0, 1011.5, 0.6821}}},
    {60, -51.2, {{-51.1, 1103.9, 404.4}, {-40.0, 1102.1, 140.8}, {-30.0, 1099.6, 62.05}, {-20.0, 1096.3, 30.6}, {-10.0, 1092.4, 16.71},
         {0.0, 1087.9, 9.992}, {10.0, 1082.7, 6.475}, {20.0, 1077.1, 4.498}, {30.0, 1071.1, 3.313}, {40.0, 1064.6, 2.56}, {50.0, 1057.8, 2.053},
         {60.0, 1050.8, 1.69}, {70.0, 1043.5, 1.412}, {80.0, 1036.0, 1.186}, {90.0, 1028.4, 0.9899}, {100.0, 1020.8, 0.8122}}},
};
inline const std::vector<GlycolRow> kPropyleneGlycol = {
    {10, -2.9, {{-2.7, 1009.4, 3.015}, {0.0, 1009.3, 2.719}, {10.0, 1008.3, 1.92}, {20.0, 1006.2, 1.423}, {30.0, 1003.2, 1.102},
         {40.0, 999.4, 0.8843}, {50.0, 994.9, 0.7316}, {60.0, 989.8, 0.62}, {70.0, 984.2, 0.5347}, {80.0, 978.2, 0.4664}, {90.0, 971.9, 0.4089},
         {100.0, 965.5, 0.358}}},
    {20, -7.2, {{-7.0, 1021.1, 5.828}, {0.0, 1020.1, 4.228}, {10.0, 1017.9, 2.824}, {20.0, 1014.8, 2.001}, {30.0, 1010.9, 1.491},
         {40.0, 1006.4, 1.162}, {50.0, 1001.2, 0.9389}, {60.0, 995.6, 0.7812}, {70.0, 989.5, 0.6644}, {80.0, 983.2, 0.5735}, {90.0, 976.6, 0.4986},
         {100.0, 969.9, 0.4335}}},
    {30, -12.8, {{-12.6, 1034.8, 13.93}, {-10.0, 1034.3, 11.92}, {0.0, 1031.6, 6.899}, {10.0, 1028.0, 4.317}, {20.0, 1023.8, 2.896},
         {30.0, 1018.9, 2.065}, {40.0, 1013.4, 1.552}, {50.0, 1007.5, 1.22}, {60.0, 1001.2, 0.9934}, {70.0, 994.5, 0.8318}, {80.0, 987.6, 0.7099},
         {90.0, 980.5, 0.6124}, {100.0, 973.4, 0.5296}}},
    {40, -20.6, {{-20.4, 1049.8, 45.15}, {-10.0, 1046.4, 21.26}, {0.0, 1042.4, 11.4}, {10.0, 1037.6, 6.684}, {20.0, 1032.3, 4.247},
         {30.0, 1026.4, 2.896}, {40.0, 1020.1, 2.099}, {50.0, 1013.3, 1.602}, {60.0, 1006.3, 1.275}, {70.0, 999.1, 1.048}, {80.0, 991.6, 0.8816},
         {90.0, 984.1, 0.7517}, {100.0, 976.6, 0.6435}}},
    {50, -32.2, {{-32.0, 1064.7, 243.5}, {-30.0, 1064.1, 199.7}, {-20.0, 1060.4, 79.91}, {-10.0, 1056.0, 36.08}, {0.0, 1050.9, 18.19},
         {10.0, 1045.3, 10.12}, {20.0, 1039.1, 6.153}, {30.0, 1032.4, 4.044}, {40.0, 1025.4, 2.842}, {50.0, 1018.0, 2.113}, {60.0, 1010.5, 1.644},
         {70.0, 1002.7, 1.325}, {80.0, 994.9, 1.094}, {90.0, 987.1, 0.915}, {100.0, 979.3, 0.7677}}},
    {60, -50.0, {{-49.9, 1077.3, 3563}, {-40.0, 1074.6, 1029}, {-30.0, 1071.0, 341.4}, {-20.0, 1066.7, 130.4}, {-10.0, 1061.7, 56.62},
         {0.0, 1056.0, 27.63}, {10.0, 1049.7, 14.97}, {20.0, 1043.0, 8.896}, {30.0, 1035.9, 5.732}, {40.0, 1028.4, 3.956}, {50.0, 1020.7, 2.89},
         {60.0, 1012.8, 2.208}, {70.0, 1004.8, 1.743}, {80.0, 996.7, 1.405}, {90.0, 988.7, 1.143}, {100.0, 980.8, 0.9271}}},
};

// Refuses mass fractions outside 10..60 %, temperatures below freezing and above 100 C. nu in m2/s.
inline bool glycolAt(bool propylene, double massPct, double tempC, double* rho, double* nu, double* freezeC)
{
    const std::vector<GlycolRow>& rows = propylene ? kPropyleneGlycol : kEthyleneGlycol;
    if (!(massPct >= rows.front().massPct && massPct <= rows.back().massPct)) return false;
    size_t i = 0;
    while (i + 2 < rows.size() && massPct > rows[i + 1].massPct) ++i;
    const double f = (massPct - rows[i].massPct) / (rows[i + 1].massPct - rows[i].massPct);
    *freezeC = rows[i].freezeC + f * (rows[i + 1].freezeC - rows[i].freezeC);
    if (!(tempC > *freezeC && tempC <= 100.0)) return false;
    double r[2], n[2];
    for (size_t k = 0; k < 2; ++k) {
        const std::vector<GlycolPoint>& p = rows[i + k].points;
        size_t j = 0;
        while (j + 2 < p.size() && tempC > p[j + 1].tempC) ++j;
        const double g = (tempC - p[j].tempC) / (p[j + 1].tempC - p[j].tempC);
        r[k] = p[j].rho + g * (p[j + 1].rho - p[j].rho);
        n[k] = std::log(p[j].nu) + g * std::log(p[j + 1].nu / p[j].nu);
    }
    *rho = r[0] + f * (r[1] - r[0]);
    *nu = std::exp(n[0] + f * (n[1] - n[0])) * 1e-6;
    return true;
}

// Dry air: ideal gas density, Sutherland viscosity.
inline WaterPoint airAt(double tempC)
{
    const double tempK = 273.15 + tempC;
    const double rho = 353.0 / tempK;
    return WaterPoint{tempC, rho, 1.716e-5 * std::pow(tempK / 273.15, 1.5) * (273.15 + 110.4) / (tempK + 110.4) / rho};
}

// Outer diameter and wall; the bore follows from them.
struct PipeSize { int dn; double outerMm; double wallMm; };

// GOST 3262-75, ordinary series, up to DN150; GOST 10704-91 with the walls usual for heating networks above.
inline const std::vector<PipeSize> kSteelPipes = {
    {15, 21.3, 2.8}, {20, 26.8, 2.8}, {25, 33.5, 3.2}, {32, 42.3, 3.2}, {40, 48.0, 3.5}, {50, 60.0, 3.5}, {65, 75.5, 4.0}, {80, 88.5, 4.0},
    {100, 114.0, 4.5}, {125, 140.0, 4.5}, {150, 165.0, 4.5}, {200, 219.0, 6.0}, {250, 273.0, 7.0}, {300, 325.0, 8.0}, {400, 426.0, 9.0}, {500, 530.0, 9.0}
};
// ISO 4065, SDR 7.4 (PN 20); dn is the outer diameter.
inline const std::vector<PipeSize> kPolymerPipes = {
    {16, 16.0, 2.2}, {20, 20.0, 2.8}, {25, 25.0, 3.5}, {32, 32.0, 4.4}, {40, 40.0, 5.5}, {50, 50.0, 6.9}, {63, 63.0, 8.6}, {75, 75.0, 10.3},
    {90, 90.0, 12.3}, {110, 110.0, 15.1}, {125, 125.0, 17.1}, {160, 160.0, 21.9}, {200, 200.0, 27.4}, {250, 250.0, 34.2}, {315, 315.0, 43.1}, {400, 400.0, 54.7}
};
// EN 1057.
inline const std::vector<PipeSize> kCopperPipes = {
    {12, 15.0, 1.0}, {15, 18.0, 1.0}, {20, 22.0, 1.0}, {25, 28.0, 1.5}, {32, 35.0, 1.5}, {40, 42.0, 1.5}, {50, 54.0, 2.0}, {65, 76.1, 2.0}, {80, 88.9, 2.0}, {100, 108.0, 2.5}
};

// VSN 353-86: unified outer sizes of round and rectangular ducts.
inline constexpr std::array<int, 22> kRoundDucts = {
    100, 125, 160, 200, 250, 315, 355, 400, 450, 500, 560, 630, 710, 800, 900, 1000, 1120, 1250, 1400, 1600, 1800, 2000
};
struct RectDuct { int h; int w; };
inline constexpr std::array<RectDuct, 33> kRectDucts = {{
    {100, 150}, {150, 150}, {150, 250}, {150, 300}, {250, 250}, {250, 300}, {250, 400}, {250, 500}, {400, 400}, {400, 500}, {400, 600}, {400, 800},
    {500, 500}, {500, 600}, {500, 800}, {500, 1000}, {600, 600}, {600, 800}, {600, 1000}, {600, 1250}, {800, 800}, {800, 1000}, {800, 1250}, {800, 1600},
    {1000, 1000}, {1000, 1250}, {1000, 1600}, {1000, 2000}, {1250, 1250}, {1250, 1600}, {1250, 2000}, {1600, 1600}, {1600, 2000}
}};

// Rolled sections: A, I, W of the standards; torsion constant J by EN 10365 (I sections), EN 10219-2 (tubes), thin plates (channels).
struct SteelSection
{
    const char16_t* designation;
    const char16_t* catalog; // gost | en | aisc
    const char16_t* family;  // i_beam | channel | tube | ipe | hea | heb | w
    double hMm, bMm, twMm, tfMm;
    double areaCm2, izCm4, wzCm3, iyCm4, wyCm3, jCm4, massKgM;
};
// GOST R 57837-2017 (B and Sh), GOST 8240-97 (P), GOST 30245-2003 (square tubes), EN 10365, AISC Manual.
inline const std::vector<SteelSection>& steelCatalog()
{
    static const std::vector<SteelSection> kSections = {
        {u"10Б1", u"gost", u"i_beam", 100, 55, 4.1, 5.7, 10.32, 171, 34.2, 15.92, 5.79, 1.199, 8.1},
        {u"12Б1", u"gost", u"i_beam", 117.6, 64, 3.8, 5.1, 11, 257, 43.8, 22.4, 7, 1.02, 8.7},
        {u"14Б1", u"gost", u"i_beam", 137.4, 73, 3.8, 5.6, 13.4, 435, 63.3, 36.4, 10, 1.366, 10.5},
        {u"16Б1", u"gost", u"i_beam", 157, 82, 4, 5.9, 16.2, 689, 87.8, 54.4, 13.3, 1.983, 12.7},
        {u"18Б1", u"gost", u"i_beam", 177, 91, 4.3, 6.5, 19.6, 1063, 120.1, 81.9, 18, 2.721, 15.4},
        {u"20Б1", u"gost", u"i_beam", 200, 100, 5.5, 8, 27.16, 1844.26, 184.4, 133.9, 26.78, 5.889, 21.3},
        {u"25Б1", u"gost", u"i_beam", 248, 124, 5, 8, 32.68, 3537.11, 285.3, 254.8, 41.1, 6.695, 25.7},
        {u"25Б2", u"gost", u"i_beam", 250, 125, 6, 9, 37.66, 4051.73, 324.1, 294.3, 47.09, 9.801, 29.6},
        {u"30Б1", u"gost", u"i_beam", 298, 149, 5.5, 8, 40.8, 6318.22, 424, 441.9, 59.32, 8.791, 32},
        {u"30Б2", u"gost", u"i_beam", 300, 150, 6.5, 9, 46.78, 7209.26, 480.6, 507.5, 67.67, 12.73, 36.7},
        {u"35Б1", u"gost", u"i_beam", 346, 174, 6, 9, 52.68, 11094.5, 641.3, 791.5, 90.98, 13.74, 41.4},
        {u"35Б2", u"gost", u"i_beam", 350, 175, 7, 11, 63.1, 13560, 774.9, 984, 112.5, 22.93, 49.6},
        {u"40Б1", u"gost", u"i_beam", 396, 199, 7, 11, 72.16, 20018.8, 1011.1, 1446.96, 145.4, 27.06, 56.6},
        {u"40Б2", u"gost", u"i_beam", 400, 200, 8, 13, 84.1, 23720, 1186, 1736, 173.6, 41.99, 66},
        {u"45Б1", u"gost", u"i_beam", 446, 199, 8, 12, 84.3, 28697.3, 1286.9, 1579.65, 158.8, 38.61, 66.2},
        {u"50Б1", u"gost", u"i_beam", 492, 199, 8.8, 12, 92.38, 36841.9, 1497.6, 1581.96, 159, 46.52, 72.5},
        {u"50Б2", u"gost", u"i_beam", 496, 199, 9, 14, 101.3, 41869.1, 1688.3, 1844.89, 185.4, 60.87, 79.5},
        {u"20Ш1", u"gost", u"i_beam", 194, 150, 6, 9, 39.01, 2689.74, 277.3, 507.1, 67.62, 11.01, 30.6},
        {u"25Ш1", u"gost", u"i_beam", 244, 175, 7, 11, 56.24, 6121.23, 501.7, 984.3, 112.5, 23.19, 44.1},
        {u"30Ш1", u"gost", u"i_beam", 294, 200, 8, 12, 72.38, 11338.3, 771.3, 1603.26, 160.3, 36.13, 56.8},
        {u"35Ш1", u"gost", u"i_beam", 334, 249, 8, 11, 83.17, 17107, 1024.4, 2834.62, 227.7, 38.53, 65.3},
        {u"40Ш1", u"gost", u"i_beam", 383, 299, 9.5, 12.5, 112.9, 30554.3, 1595.5, 5576.08, 373, 67.68, 88.6},
        {u"10П", u"gost", u"channel", 100, 46, 4.5, 7.6, 10.9, 175, 34.9, 22.6, 7.37, 1.796, 8.59},
        {u"12П", u"gost", u"channel", 120, 52, 4.8, 7.8, 13.3, 305, 50.8, 34.9, 9.84, 2.274, 10.4},
        {u"14П", u"gost", u"channel", 140, 58, 4.9, 8.1, 15.6, 493, 70.4, 51.5, 12.9, 2.845, 12.3},
        {u"16П", u"gost", u"channel", 160, 64, 5, 8.4, 18.1, 750, 93.8, 72.8, 16.4, 3.501, 14.2},
        {u"18П", u"gost", u"channel", 180, 70, 5.1, 8.7, 20.7, 1090, 121, 100, 20.6, 4.247, 16.3},
        {u"20П", u"gost", u"channel", 200, 76, 5.2, 9, 23.4, 1530, 153, 134, 25.2, 5.092, 18.4},
        {u"24П", u"gost", u"channel", 240, 90, 5.6, 10, 30.6, 2910, 243, 248, 39.5, 8.162, 24},
        {u"30П", u"gost", u"channel", 300, 100, 6.5, 11, 40.5, 5830, 389, 393, 54.8, 12.79, 31.8},
        {u"60x4", u"gost", u"tube", 60, 60, 4, 4, 8.55, 43.5, 14.5, 43.5, 14.5, 72.64, 6.712},
        {u"80x4", u"gost", u"tube", 80, 80, 4, 4, 11.75, 111, 27.74, 111, 27.74, 180.4, 9.224},
        {u"100x5", u"gost", u"tube", 100, 100, 5, 5, 18.36, 270.9, 54.19, 270.9, 54.19, 440.5, 14.41},
        {u"120x5", u"gost", u"tube", 120, 120, 5, 5, 22.36, 485.3, 80.88, 485.3, 80.88, 778.5, 17.55},
        {u"140x6", u"gost", u"tube", 140, 140, 6, 6, 31.23, 920, 131.4, 920, 131.4, 1478.77, 24.52},
        {u"160x6", u"gost", u"tube", 160, 160, 6, 6, 36.03, 1405, 175.6, 1405, 175.6, 2238.9, 28.28},
        {u"200x8", u"gost", u"tube", 200, 200, 8, 8, 59.24, 3565, 356.5, 3565, 356.5, 5815.18, 46.5},
        {u"IPE 100", u"en", u"ipe", 100, 55, 4.1, 5.7, 10.3, 171, 34.2, 15.9, 5.79, 1.2, 8.1},
        {u"IPE 120", u"en", u"ipe", 120, 64, 4.4, 6.3, 13.2, 318, 53, 27.7, 8.65, 1.74, 10.4},
        {u"IPE 140", u"en", u"ipe", 140, 73, 4.7, 6.9, 16.4, 541, 77.3, 44.9, 12.3, 2.45, 12.9},
        {u"IPE 160", u"en", u"ipe", 160, 82, 5, 7.4, 20.1, 869, 109, 68.3, 16.7, 3.6, 15.8},
        {u"IPE 180", u"en", u"ipe", 180, 91, 5.3, 8, 23.9, 1317, 146, 101, 22.2, 4.79, 18.8},
        {u"IPE 200", u"en", u"ipe", 200, 100, 5.6, 8.5, 28.5, 1943, 194, 142, 28.5, 6.98, 22.4},
        {u"IPE 220", u"en", u"ipe", 220, 110, 5.9, 9.2, 33.4, 2772, 252, 205, 37.3, 9.07, 26.2},
        {u"IPE 240", u"en", u"ipe", 240, 120, 6.2, 9.8, 39.1, 3892, 324, 284, 47.3, 12.9, 30.7},
        {u"IPE 270", u"en", u"ipe", 270, 135, 6.6, 10.2, 45.9, 5790, 429, 420, 62.2, 15.9, 36.1},
        {u"IPE 300", u"en", u"ipe", 300, 150, 7.1, 10.7, 53.8, 8356, 557, 604, 80.5, 20.1, 42.2},
        {u"IPE 330", u"en", u"ipe", 330, 160, 7.5, 11.5, 62.6, 11770, 713, 788, 98.5, 28.2, 49.1},
        {u"IPE 360", u"en", u"ipe", 360, 170, 8, 12.7, 72.7, 16270, 904, 1043, 123, 37.3, 57.1},
        {u"IPE 400", u"en", u"ipe", 400, 180, 8.6, 13.5, 84.5, 23130, 1156, 1318, 146, 51.1, 66.3},
        {u"IPE 450", u"en", u"ipe", 450, 190, 9.4, 14.6, 98.8, 33740, 1500, 1676, 176, 66.9, 77.6},
        {u"IPE 500", u"en", u"ipe", 500, 200, 10.2, 16, 116, 48200, 1928, 2142, 214, 89.3, 90.7},
        {u"IPE 550", u"en", u"ipe", 550, 210, 11.1, 17.2, 134, 67120, 2441, 2668, 254, 123, 106},
        {u"IPE 600", u"en", u"ipe", 600, 220, 12, 19, 156, 92080, 3069, 3387, 308, 165, 122},
        {u"HEA 140", u"en", u"hea", 133, 140, 5.5, 8.5, 31.4, 1033, 155, 389, 55.6, 8.1, 24.7},
        {u"HEA 200", u"en", u"hea", 190, 200, 6.5, 10, 53.8, 3692, 389, 1336, 134, 21, 42.3},
        {u"HEA 240", u"en", u"hea", 230, 240, 7.5, 12, 76.8, 7763, 675, 2769, 231, 41.6, 60.3},
        {u"HEA 300", u"en", u"hea", 290, 300, 8.5, 14, 112.5, 18260, 1260, 6310, 421, 85.2, 88.3},
        {u"HEB 160", u"en", u"heb", 160, 160, 8, 13, 54.3, 2492, 311, 889, 111, 31.2, 42.6},
        {u"HEB 200", u"en", u"heb", 200, 200, 9, 15, 78.1, 5696, 570, 2003, 200, 59.3, 61.3},
        {u"HEB 240", u"en", u"heb", 240, 240, 10, 17, 106, 11260, 938, 3923, 327, 102.7, 83.2},
        {u"HEB 300", u"en", u"heb", 300, 300, 11, 19, 149, 25170, 1678, 8563, 571, 185, 117},
        {u"W8x18", u"aisc", u"w", 207, 133, 5.8, 8.4, 33.9, 2580, 249, 332, 49.8, 7.2, 26.8},
        {u"W10x22", u"aisc", u"w", 259, 146, 6.1, 9.1, 41.9, 4910, 379, 474, 65, 9.9, 32.7},
        {u"W12x26", u"aisc", u"w", 310, 165, 5.8, 9.7, 49.4, 8490, 548, 720, 87.3, 12.5, 38.7},
        {u"W12x40", u"aisc", u"w", 302, 203, 7.5, 13.1, 75.5, 12900, 854, 1835, 181, 39.5, 59.5},
        {u"W14x30", u"aisc", u"w", 351, 171, 6.9, 9.8, 57.1, 12100, 689, 816, 95.4, 15.8, 44.6},
        {u"W16x36", u"aisc", u"w", 404, 178, 7.5, 10.9, 68.4, 18650, 924, 1020, 115, 22.7, 53.6},
        {u"W16x57", u"aisc", u"w", 417, 181, 10.9, 18.2, 108.4, 31550, 1514, 1794, 198, 92.4, 84.8},
        {u"W18x40", u"aisc", u"w", 455, 153, 8, 13.3, 76.1, 25470, 1120, 795, 104, 33.7, 59.5},
        {u"W18x65", u"aisc", u"w", 466, 193, 11.4, 19.1, 123.2, 44540, 1911, 2281, 236, 114, 96.7},
        {u"W21x50", u"aisc", u"w", 528, 166, 9.7, 13.6, 94.8, 40960, 1551, 1036, 125, 47.4, 74.4},
        {u"W24x62", u"aisc", u"w", 603, 179, 10.9, 15, 117.4, 64520, 2140, 1436, 160, 71.2, 92.3},
        {u"W24x84", u"aisc", u"w", 612, 229, 11.9, 19.6, 159.4, 98650, 3224, 3929, 343, 154, 125},
    };
    return kSections;
}

inline const SteelSection* findSteelSection(const QString& name)
{
    const auto key = [](QString s) {
        s = s.toUpper();
        s.remove(QLatin1Char(' '));
        s.remove(QLatin1Char('-'));
        s.replace(QChar(0x0425), QLatin1Char('X')); // Cyrillic Ha
        s.replace(QChar(0x00D7), QLatin1Char('X'));
        return s;
    };
    const QString wanted = key(name);
    for (const SteelSection& section : steelCatalog()) {
        if (key(QString::fromUtf16(section.designation)) == wanted) return &section;
    }
    return nullptr;
}

} // namespace AiTables

#endif // AIENGINEERINGTABLES_H
