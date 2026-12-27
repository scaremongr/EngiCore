#include "engineering/AiMaterialCatalog.h"

#include "engineering/AiCalcInputReader.h"
#include "intl/AiUnitCatalog.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace {

struct MaterialEntry
{
    AiMaterialSpec spec;
    QStringList aliases;
};

// Lower case, ё -> е, and one code for letters that look the same: "Cт3" typed with a Latin C is Ст3.
QString foldLetters(const QString &raw)
{
    QString s = raw.toLower();
    s.replace(QChar(0x0451), QChar(0x0435));
    static const QString cyrillic = QStringLiteral("авекмнорстух");
    static const QString latin = QStringLiteral("abekmhopctyx");
    for (QChar &c : s) {
        const int i = cyrillic.indexOf(c);
        if (i >= 0) c = latin.at(i);
    }
    return s;
}

QString normalizeKey(const QString &raw)
{
    QString s = foldLetters(raw.trimmed());
    // Unify whitespace, hyphens, underscores, slashes
    s.replace(QRegularExpression(QStringLiteral("[\\s_\\-/.,]+")), QStringLiteral(""));
    return s;
}

QStringList normalizedWords(const QString &text)
{
    static const QRegularExpression separators(QStringLiteral("[\\s,;:()\\[\\]\"«»/\\-_]+"));
    QStringList words;
    for (const QString &word : text.split(separators, Qt::SkipEmptyParts)) {
        const QString n = normalizeKey(word);
        if (!n.isEmpty()) words.append(n);
    }
    return words;
}

// Inflected forms and adjectives of generic material names: "стальной", "бетона", "алюминиевый".
// Whole words only: "керамзитобетон", "стекловата" and "оргстекло" are other materials.
QString genericMaterialId(const QString &word)
{
    static const QList<QPair<QRegularExpression, QString>> stems = []() {
        QList<QPair<QRegularExpression, QString>> list;
        const auto add = [&](const char16_t *pattern, const char *id) {
            list.append({QRegularExpression(QStringLiteral("^(?:%1)$").arg(foldLetters(QString::fromUtf16(pattern)))), QLatin1String(id)});
        };
        add(u"стал(?:ь|и|ью)|стальн.{2,3}|арматур(?:а|ы|ой)|арматурн.{2,3}", "steel_st3");
        add(u"нержавеющ.{2,3}", "steel_12x18n10t");
        add(u"алюмини(?:й|я|ем)|алюминиев.{2,3}", "al_6061_t6");
        add(u"мед(?:ь|и|ью)|медн.{2,3}", "copper_m1");
        add(u"латун(?:ь|и|ью)|латунн.{2,3}", "brass_l63");
        add(u"титан(?:а|ом)?|титанов.{2,3}", "titanium_vt6");
        add(u"чугун(?:а|ом)?|чугунн.{2,3}", "cast_iron_sch20");
        add(u"(?:железо)?бетон(?:а|ом)?|(?:железо)?бетонн.{2,3}", "concrete_b25");
        add(u"кирпич(?:а|ом|и|ей)?|кирпичн.{2,3}", "brick_ceramic");
        add(u"древесин(?:а|ы|ой)|деревянн.{2,3}|сосн(?:а|ы|ой)|соснов.{2,3}", "wood_pine");
        add(u"стекл(?:о|а|ом)|стеклянн.{2,3}", "glass_float");
        return list;
    }();
    for (const auto &stem : stems)
        if (stem.first.match(word).hasMatch()) return stem.second;
    return {};
}

const QList<MaterialEntry> &catalogEntries()
{
    static const QList<MaterialEntry> entries = []() {
        QList<MaterialEntry> list;
        auto add = [&](const QString &id,
                       const QString &displayName,
                       const QString &category,
                       const QString &stdRef,
                       double density,
                       double eGpa,
                       double yieldMpa,
                       double lambda,
                       double poisson,
                       const QString &colorHex,
                       const QStringList &aliases) {
            AiMaterialSpec sp;
            sp.id = id;
            sp.displayName = displayName;
            sp.category = category;
            sp.standardRef = stdRef;
            sp.densityKgM3 = density;
            sp.youngsModulusGpa = eGpa;
            sp.yieldStrengthMpa = yieldMpa;
            sp.thermalConductivityWMk = lambda;
            sp.poissonRatio = poisson;
            sp.defaultColorHex = colorHex;
            sp.resolvedFromCatalog = true;
            list.append(MaterialEntry{sp, aliases});
        };

        // --- Structural & Alloy Steels ---
        add(QStringLiteral("steel_st3"), QStringLiteral("Ст3"), QStringLiteral("steel"),
            QStringLiteral("ГОСТ 380-2005"), 7850.0, 206.0, 245.0, 50.0, 0.30, QStringLiteral("#8C9BAE"),
            {QStringLiteral("Ст3"), QStringLiteral("Ст3сп"), QStringLiteral("Ст3пс"),
             QStringLiteral("St3"), QStringLiteral("St3sp"), QStringLiteral("S235"), QStringLiteral("S235JR"),
             QStringLiteral("A36"), QStringLiteral("Сталь"), QStringLiteral("Steel"),
             QStringLiteral("Structural Steel"), QStringLiteral("Конструкционная сталь")});

        add(QStringLiteral("steel_s245"), QStringLiteral("С245"), QStringLiteral("steel"),
            QStringLiteral("ГОСТ 27772-2021"), 7850.0, 206.0, 245.0, 50.0, 0.30, QStringLiteral("#8596AA"),
            {QStringLiteral("С245"), QStringLiteral("C245"), QStringLiteral("S245"), QStringLiteral("Сталь С245")});

        add(QStringLiteral("steel_s345"), QStringLiteral("С345"), QStringLiteral("steel"),
            QStringLiteral("ГОСТ 27772-2021"), 7850.0, 206.0, 345.0, 47.0, 0.30, QStringLiteral("#7A8DA3"),
            {QStringLiteral("С345"), QStringLiteral("C345"), QStringLiteral("S345"), QStringLiteral("S355"),
             QStringLiteral("S355JR"), QStringLiteral("09Г2С"), QStringLiteral("09G2S"), QStringLiteral("Сталь С345")});

        add(QStringLiteral("steel_45"), QStringLiteral("Сталь 45"), QStringLiteral("steel"),
            QStringLiteral("ГОСТ 1050-2013"), 7850.0, 205.0, 355.0, 48.0, 0.30, QStringLiteral("#7F92A8"),
            {QStringLiteral("Сталь 45"), QStringLiteral("Ст45"), QStringLiteral("45"),
             QStringLiteral("Steel 45"), QStringLiteral("C45"), QStringLiteral("AISI 1045"), QStringLiteral("1045")});

        add(QStringLiteral("steel_40x"), QStringLiteral("40Х"), QStringLiteral("steel"),
            QStringLiteral("ГОСТ 4543-2016"), 7820.0, 210.0, 785.0, 44.0, 0.29, QStringLiteral("#6E8299"),
            {QStringLiteral("40Х"), QStringLiteral("40X"), QStringLiteral("40Kh"), QStringLiteral("Сталь 40Х"),
             QStringLiteral("AISI 5140"), QStringLiteral("41Cr4")});

        // --- Stainless Steels ---
        add(QStringLiteral("steel_12x18n10t"), QStringLiteral("12Х18Н10Т"), QStringLiteral("stainless_steel"),
            QStringLiteral("ГОСТ 5632-2014"), 7920.0, 198.0, 205.0, 15.0, 0.30, QStringLiteral("#B9C6D4"),
            {QStringLiteral("12Х18Н10Т"), QStringLiteral("12X18H10T"), QStringLiteral("12Kh18N10T"),
             QStringLiteral("AISI 321"), QStringLiteral("SS321"), QStringLiteral("Нержавейка"), QStringLiteral("Нержавеющая сталь")});

        add(QStringLiteral("aisi_304"), QStringLiteral("AISI 304"), QStringLiteral("stainless_steel"),
            QStringLiteral("ASTM A240 / 08Х18Н10"), 7900.0, 193.0, 215.0, 16.2, 0.29, QStringLiteral("#C2CFD9"),
            {QStringLiteral("AISI 304"), QStringLiteral("304"), QStringLiteral("SS304"), QStringLiteral("08Х18Н10"),
             QStringLiteral("Stainless Steel"), QStringLiteral("1.4301")});

        add(QStringLiteral("aisi_316"), QStringLiteral("AISI 316"), QStringLiteral("stainless_steel"),
            QStringLiteral("ASTM A240 / 08Х17Н13М2"), 8000.0, 193.0, 205.0, 16.3, 0.29, QStringLiteral("#BAC8D4"),
            {QStringLiteral("AISI 316"), QStringLiteral("AISI 316L"), QStringLiteral("316"), QStringLiteral("316L"),
             QStringLiteral("SS316"), QStringLiteral("10Х17Н13М2Т"), QStringLiteral("1.4401")});

        // --- Aluminum Alloys ---
        add(QStringLiteral("al_d16t"), QStringLiteral("Д16Т"), QStringLiteral("aluminum"),
            QStringLiteral("ГОСТ 4784-2019"), 2780.0, 72.0, 290.0, 130.0, 0.33, QStringLiteral("#CFD8E0"),
            {QStringLiteral("Д16Т"), QStringLiteral("Д16"), QStringLiteral("D16T"), QStringLiteral("D16"),
             QStringLiteral("2024-T3"), QStringLiteral("2024"), QStringLiteral("Дюралюминий")});

        add(QStringLiteral("al_amg6"), QStringLiteral("АМг6"), QStringLiteral("aluminum"),
            QStringLiteral("ГОСТ 4784-2019"), 2640.0, 71.0, 160.0, 117.0, 0.33, QStringLiteral("#D4DDE5"),
            {QStringLiteral("АМг6"), QStringLiteral("AMg6"), QStringLiteral("5056"), QStringLiteral("5083")});

        add(QStringLiteral("al_6061_t6"), QStringLiteral("6061-T6"), QStringLiteral("aluminum"),
            QStringLiteral("ASTM B209 / АД33"), 2700.0, 68.9, 276.0, 167.0, 0.33, QStringLiteral("#D8E1E8"),
            {QStringLiteral("6061-T6"), QStringLiteral("6061"), QStringLiteral("Al 6061"), QStringLiteral("АД33"),
             QStringLiteral("Aluminum"), QStringLiteral("Aluminium"), QStringLiteral("Алюминий"), QStringLiteral("АД31")});

        // --- Non-Ferrous & Cast Metals ---
        add(QStringLiteral("copper_m1"), QStringLiteral("Медь М1"), QStringLiteral("copper_alloy"),
            QStringLiteral("ГОСТ 859-2014"), 8940.0, 117.0, 70.0, 390.0, 0.34, QStringLiteral("#C87551"),
            {QStringLiteral("Медь"), QStringLiteral("Медь М1"), QStringLiteral("М1"), QStringLiteral("Copper"),
             QStringLiteral("Cu"), QStringLiteral("C11000")});

        add(QStringLiteral("brass_l63"), QStringLiteral("Латунь Л63"), QStringLiteral("copper_alloy"),
            QStringLiteral("ГОСТ 15527-2004"), 8440.0, 105.0, 120.0, 110.0, 0.34, QStringLiteral("#D4AF37"),
            {QStringLiteral("Латунь"), QStringLiteral("Латунь Л63"), QStringLiteral("Л63"), QStringLiteral("ЛС59-1"),
             QStringLiteral("Brass"), QStringLiteral("C26000"), QStringLiteral("CuZn37")});

        add(QStringLiteral("titanium_vt6"), QStringLiteral("Титан ВТ6"), QStringLiteral("titanium"),
            QStringLiteral("ГОСТ 19807-91 / Ti-6Al-4V"), 4430.0, 114.0, 880.0, 6.7, 0.34, QStringLiteral("#9AA4B2"),
            {QStringLiteral("ВТ6"), QStringLiteral("Титан ВТ6"), QStringLiteral("Титан"), QStringLiteral("VT6"),
             QStringLiteral("Ti-6Al-4V"), QStringLiteral("Ti6Al4V"), QStringLiteral("Grade 5"), QStringLiteral("Titanium")});

        add(QStringLiteral("cast_iron_sch20"), QStringLiteral("Серый чугун СЧ20"), QStringLiteral("cast_iron"),
            QStringLiteral("ГОСТ 1412-85"), 7200.0, 115.0, 200.0, 48.0, 0.26, QStringLiteral("#5C646C"),
            {QStringLiteral("Серый чугун"), QStringLiteral("Чугун"), QStringLiteral("СЧ20"), QStringLiteral("СЧ25"),
             QStringLiteral("Cast Iron"), QStringLiteral("Grey Cast Iron"), QStringLiteral("EN-GJL-200")});

        // --- Concretes B15..B40 ---
        add(QStringLiteral("concrete_b15"), QStringLiteral("Бетон B15"), QStringLiteral("concrete"),
            QStringLiteral("ГОСТ 26633-2015"), 2350.0, 24.0, 11.0, 1.51, 0.20, QStringLiteral("#B5B9BD"),
            {QStringLiteral("Бетон B15"), QStringLiteral("Бетон В15"), QStringLiteral("B15"), QStringLiteral("В15"),
             QStringLiteral("C12/15"), QStringLiteral("Concrete B15")});

        add(QStringLiteral("concrete_b20"), QStringLiteral("Бетон B20"), QStringLiteral("concrete"),
            QStringLiteral("ГОСТ 26633-2015"), 2400.0, 27.5, 15.0, 1.60, 0.20, QStringLiteral("#AEB3B8"),
            {QStringLiteral("Бетон B20"), QStringLiteral("Бетон В20"), QStringLiteral("B20"), QStringLiteral("В20"),
             QStringLiteral("C16/20"), QStringLiteral("Concrete B20")});

        add(QStringLiteral("concrete_b25"), QStringLiteral("Бетон B25"), QStringLiteral("concrete"),
            QStringLiteral("ГОСТ 26633-2015"), 2450.0, 30.0, 18.5, 1.69, 0.20, QStringLiteral("#A5ABB0"),
            {QStringLiteral("Бетон B25"), QStringLiteral("Бетон В25"), QStringLiteral("B25"), QStringLiteral("В25"),
             QStringLiteral("C20/25"), QStringLiteral("Бетон"), QStringLiteral("Concrete"), QStringLiteral("Железобетон"),
             QStringLiteral("Reinforced Concrete")});

        add(QStringLiteral("concrete_b30"), QStringLiteral("Бетон B30"), QStringLiteral("concrete"),
            QStringLiteral("ГОСТ 26633-2015"), 2480.0, 32.5, 22.0, 1.75, 0.20, QStringLiteral("#9CA2A8"),
            {QStringLiteral("Бетон B30"), QStringLiteral("Бетон В30"), QStringLiteral("B30"), QStringLiteral("В30"),
             QStringLiteral("C25/30"), QStringLiteral("Concrete B30")});

        add(QStringLiteral("concrete_b35"), QStringLiteral("Бетон B35"), QStringLiteral("concrete"),
            QStringLiteral("ГОСТ 26633-2015"), 2500.0, 34.5, 25.5, 1.80, 0.20, QStringLiteral("#9399A0"),
            {QStringLiteral("Бетон B35"), QStringLiteral("Бетон В35"), QStringLiteral("B35"), QStringLiteral("В35"),
             QStringLiteral("C28/35"), QStringLiteral("Concrete B35")});

        add(QStringLiteral("concrete_b40"), QStringLiteral("Бетон B40"), QStringLiteral("concrete"),
            QStringLiteral("ГОСТ 26633-2015"), 2500.0, 36.0, 29.0, 1.85, 0.20, QStringLiteral("#8A9198"),
            {QStringLiteral("Бетон B40"), QStringLiteral("Бетон В40"), QStringLiteral("B40"), QStringLiteral("В40"),
             QStringLiteral("C32/40"), QStringLiteral("Concrete B40")});

        // --- Construction & Architectural Materials ---
        add(QStringLiteral("aac_d500"), QStringLiteral("Газобетон D500"), QStringLiteral("masonry"),
            QStringLiteral("ГОСТ 31360-2007"), 500.0, 2.1, 2.5, 0.12, 0.20, QStringLiteral("#E2E0D8"),
            {QStringLiteral("Газобетон"), QStringLiteral("Газобетон D500"), QStringLiteral("D500"),
             QStringLiteral("AAC"), QStringLiteral("Aerated Concrete"), QStringLiteral("Пенобетон")});

        add(QStringLiteral("brick_ceramic"), QStringLiteral("Кирпич керамический"), QStringLiteral("masonry"),
            QStringLiteral("ГОСТ 530-2012"), 1800.0, 4.0, 12.5, 0.56, 0.22, QStringLiteral("#B85D43"),
            {QStringLiteral("Кирпич"), QStringLiteral("Кирпич керамический"), QStringLiteral("Кирпич М150"),
             QStringLiteral("Brick"), QStringLiteral("Clay Brick"), QStringLiteral("Masonry")});

        add(QStringLiteral("wood_pine"), QStringLiteral("Древесина (сосна)"), QStringLiteral("wood"),
            QStringLiteral("СП 64.13330 / C24"), 500.0, 10.0, 24.0, 0.14, 0.35, QStringLiteral("#C49A6C"),
            {QStringLiteral("Древесина"), QStringLiteral("Дерево"), QStringLiteral("Сосна"), QStringLiteral("Ель"),
             QStringLiteral("Брус"), QStringLiteral("Wood"), QStringLiteral("Timber"), QStringLiteral("Pine"), QStringLiteral("C24")});

        add(QStringLiteral("glass_float"), QStringLiteral("Стекло"), QStringLiteral("glass"),
            QStringLiteral("ГОСТ 111-2014"), 2500.0, 70.0, 45.0, 0.76, 0.22, QStringLiteral("#A8D5E5"),
            {QStringLiteral("Стекло"), QStringLiteral("Glass"), QStringLiteral("Float Glass"), QStringLiteral("Стеклопакет")});

        add(QStringLiteral("mineral_wool"), QStringLiteral("Минвата"), QStringLiteral("insulation"),
            QStringLiteral("ГОСТ 9573-2012"), 80.0, 0.01, 0.04, 0.038, 0.05, QStringLiteral("#E8D68A"),
            {QStringLiteral("Минвата"), QStringLiteral("Минеральная вата"), QStringLiteral("Базальтовая вата"),
             QStringLiteral("Утеплитель"), QStringLiteral("Mineral Wool"), QStringLiteral("Rockwool"), QStringLiteral("Insulation")});

        // --- Engineering Polymers / Plastics ---
        add(QStringLiteral("polymer_pmma"), QStringLiteral("Оргстекло (ПММА)"), QStringLiteral("polymer"),
            QStringLiteral("ГОСТ 17622-72"), 1190.0, 3.0, 70.0, 0.19, 0.37, QStringLiteral("#D6EAF2"),
            {QStringLiteral("Оргстекло"), QStringLiteral("Органическое стекло"), QStringLiteral("ПММА"), QStringLiteral("PMMA"),
             QStringLiteral("Акрил"), QStringLiteral("Acrylic"), QStringLiteral("Acrylic Glass"), QStringLiteral("Plexiglas")});

        add(QStringLiteral("polymer_abs"), QStringLiteral("ABS"), QStringLiteral("polymer"),
            QStringLiteral("ISO 2580"), 1050.0, 2.3, 42.0, 0.17, 0.35, QStringLiteral("#4A5568"),
            {QStringLiteral("ABS"), QStringLiteral("АБС"), QStringLiteral("ABS Plastic"), QStringLiteral("Пластик ABS")});

        add(QStringLiteral("polymer_pla"), QStringLiteral("PLA"), QStringLiteral("polymer"),
            QStringLiteral("3D Printing PLA"), 1240.0, 3.5, 55.0, 0.13, 0.36, QStringLiteral("#5A8F7B"),
            {QStringLiteral("PLA"), QStringLiteral("ПЛА"), QStringLiteral("Polylactic Acid")});

        add(QStringLiteral("polymer_pa6"), QStringLiteral("PA6 (Капролон)"), QStringLiteral("polymer"),
            QStringLiteral("ТУ 2224-036 / ISO 1874"), 1150.0, 2.8, 70.0, 0.25, 0.39, QStringLiteral("#E6E2D3"),
            {QStringLiteral("PA6"), QStringLiteral("PA66"), QStringLiteral("Капролон"), QStringLiteral("Полиамид"),
             QStringLiteral("Nylon"), QStringLiteral("Polyamide")});

        add(QStringLiteral("polymer_ptfe"), QStringLiteral("PTFE (Фторопласт-4)"), QStringLiteral("polymer"),
            QStringLiteral("ГОСТ 10007-80"), 2160.0, 0.5, 23.0, 0.25, 0.46, QStringLiteral("#F0F2F5"),
            {QStringLiteral("PTFE"), QStringLiteral("Фторопласт"), QStringLiteral("Фторопласт-4"),
             QStringLiteral("Ф-4"), QStringLiteral("Teflon"), QStringLiteral("Тефлон")});

        return list;
    }();
    return entries;
}

const MaterialEntry *entryById(const QString &id)
{
    for (const MaterialEntry &e : catalogEntries())
        if (e.spec.id == id) return &e;
    return nullptr;
}

QString kgPerM3(double density) { return QString::number(density, 'g', 5) + QStringLiteral(" кг/м3"); }

// Cellular and lightweight concretes are named by their density: D400 is 400 kg/m3 (GOST 31360, GOST 25820).
double densityGrade(const QStringList &words)
{
    static const QRegularExpression grade(QStringLiteral("^[dд](\\d{3,4})$"));
    static const QRegularExpression light(QStringLiteral("^(?:%1|aac)").arg(normalizeKey(QStringLiteral("газобетон|пенобетон|газосиликат|ячеист|керамзитобетон|полистиролбетон|газоблок|пеноблок"))));
    double density = 0.0;
    bool lightConcrete = words.size() == 1;
    for (const QString &word : words) {
        const QRegularExpressionMatch m = grade.match(word);
        if (m.hasMatch()) density = m.captured(1).toDouble();
        if (light.match(word).hasMatch()) lightConcrete = true;
    }
    return lightConcrete && density >= 100.0 && density <= 2000.0 ? density : 0.0;
}

struct WordMatch
{
    const MaterialEntry *entry = nullptr;
    int first = 0;
    int count = 0;
    int length = 0;
};

// Longest alias made of whole consecutive words of the text. Aliases of digits only ("45", "304") and of one or two
// characters are too weak inside a longer text, and "D16" there is usually a diameter.
QList<WordMatch> matchWords(const QStringList &words)
{
    static const QRegularExpression digitsOnly(QStringLiteral("^\\d+$"));
    QList<WordMatch> matches;
    for (int first = 0; first < words.size(); ++first) {
        QString joined;
        for (int count = 1; count <= 4 && first + count <= words.size(); ++count) {
            joined += words.at(first + count - 1);
            if (joined.size() < 3 || joined == QLatin1String("d16") || digitsOnly.match(joined).hasMatch()) continue;
            for (const MaterialEntry &e : catalogEntries()) {
                for (const QString &alias : e.aliases)
                    if (normalizeKey(alias) == joined) matches.append({&e, first, count, int(joined.size())});
            }
        }
        const QString id = genericMaterialId(words.at(first));
        if (!id.isEmpty()) matches.append({entryById(id), first, 1, 3});
    }
    std::stable_sort(matches.begin(), matches.end(), [](const WordMatch &a, const WordMatch &b) { return a.length > b.length; });
    return matches;
}

// Digits in the words that the match did not use are a grade the catalogue does not know, unless they belong to a standard.
QString unmatchedGrade(const QStringList &words, const WordMatch &match)
{
    static const QRegularExpression standard(QStringLiteral("^(?:%1|din|en|iso|astm|jis)").arg(normalizeKey(QStringLiteral("гост|ту|сто|ост"))));
    static const QRegularExpression concreteClass(QStringLiteral("^[wf]\\d+$"));
    static const QRegularExpression digit(QStringLiteral("\\d"));
    for (int i = 0; i < words.size(); ++i) {
        if (standard.match(words.at(i)).hasMatch()) break;
        if (i >= match.first && i < match.first + match.count) continue;
        if (digit.match(words.at(i)).hasMatch() && !concreteClass.match(words.at(i)).hasMatch()) return words.at(i);
    }
    return {};
}

} // namespace

QJsonObject AiMaterialSpec::toJson() const
{
    QJsonObject json{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), displayName},
        {QStringLiteral("category"), category},
        {QStringLiteral("standard"), standardRef},
        {QStringLiteral("density_kg_m3"), std::round(densityKgM3 * 100.0) * 0.01},
        {QStringLiteral("E_gpa"), std::round(youngsModulusGpa * 1000.0) * 0.001},
        {QStringLiteral("yield_mpa"), std::round(yieldStrengthMpa * 100.0) * 0.01},
        {QStringLiteral("lambda_w_mk"), std::round(thermalConductivityWMk * 1000.0) * 0.001},
        {QStringLiteral("poisson_ratio"), std::round(poissonRatio * 1000.0) * 0.001},
        {QStringLiteral("is_custom"), isCustom},
        {QStringLiteral("resolved_from_catalog"), resolvedFromCatalog}
    };
    if (!warnings.isEmpty()) json.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(warnings));
    return json;
}

QList<AiMaterialSpec> AiMaterialCatalog::allMaterials()
{
    QList<AiMaterialSpec> out;
    const auto &entries = catalogEntries();
    out.reserve(entries.size());
    for (const MaterialEntry &e : entries) {
        out.append(e.spec);
    }
    return out;
}

bool AiMaterialCatalog::lookup(const QString &nameOrAlias, AiMaterialSpec &out)
{
    const QString needle = normalizeKey(nameOrAlias);
    const QString asked = nameOrAlias.trimmed();
    const auto &entries = catalogEntries();
    if (!needle.isEmpty()) {
        for (const MaterialEntry &e : entries) {
            if (normalizeKey(e.spec.id) == needle || normalizeKey(e.spec.displayName) == needle) {
                out = e.spec;
                return true;
            }
            for (const QString &al : e.aliases) {
                if (normalizeKey(al) != needle) continue;
                out = e.spec;
                out.displayName = asked; // the drawing must name the ordered grade (S355), not its analogue in the table
                return true;
            }
        }
        const QStringList words = normalizedWords(nameOrAlias);
        if (const double density = densityGrade(words); density > 0.0) {
            out = entryById(QStringLiteral("aac_d500"))->spec;
            out.id = QStringLiteral("light_concrete_d%1").arg(qRound(density));
            out.displayName = asked;
            out.densityKgM3 = density;
            out.warnings.append(QStringLiteral("Материал '%1': плотность взята из марки, модуль упругости, прочность и теплопроводность - от газобетона D500.").arg(asked));
            return true;
        }
        const QList<WordMatch> matches = matchWords(words);
        if (!matches.isEmpty()) {
            // Longest match wins; when the text names different materials, the first one does.
            WordMatch best = matches.first();
            const auto isSteel = [](const WordMatch &m) { return m.entry->spec.category.endsWith(QLatin1String("steel")); };
            bool several = false;
            for (const WordMatch &other : matches) {
                const bool overlaps = other.first < best.first + best.count && best.first < other.first + other.count;
                if (overlaps || other.entry->spec.category == best.entry->spec.category || (isSteel(other) && isSteel(best))) continue;
                several = true;
                if (other.first < best.first) best = other;
            }
            out = best.entry->spec;
            out.displayName = asked;
            const QString accepted = QStringLiteral("'%1' (%2)").arg(best.entry->spec.displayName, kgPerM3(out.densityKgM3));
            const QString grade = unmatchedGrade(words, best);
            if (several)
                out.warnings.append(QStringLiteral("Материал '%1': названо несколько материалов, приняты свойства %2.").arg(asked, accepted));
            else if (!grade.isEmpty())
                out.warnings.append(QStringLiteral("Материал '%1': марка '%2' не найдена в справочнике, приняты свойства %3.").arg(asked, grade, accepted));
            return true;
        }
    }

    out = entries.first().spec;
    out.resolvedFromCatalog = false;
    if (!asked.isEmpty()) {
        out.displayName = asked;
        out.id = QStringLiteral("custom_") + needle.left(32);
        out.warnings.append(QStringLiteral("Материал '%1' не найден в справочнике: приняты плотность и свойства стали (7850 кг/м3). Задайте density_kg_m3.").arg(asked));
    }
    return false;
}

AiMaterialSpec AiMaterialCatalog::resolveFromJson(const QJsonObject &obj,
                                                  const QString &fallbackMaterialName)
{
    QString matName;
    QJsonObject matObj;
    if (obj.contains(QStringLiteral("material"))) {
        const QJsonValue mv = obj.value(QStringLiteral("material"));
        if (mv.isString()) {
            matName = mv.toString().trimmed();
        } else if (mv.isObject()) {
            matObj = mv.toObject();
            for (const char *key : {"name", "grade", "id"}) {
                if (matName.isEmpty()) matName = matObj.value(QLatin1String(key)).toString().trimmed();
            }
        } else if (mv.isDouble()) {
            matName = QString::number(mv.toDouble()); // steel 45 written as a number
        }
    }
    if (matName.isEmpty()) {
        matName = fallbackMaterialName.trimmed();
    }

    AiMaterialSpec spec;
    lookup(matName, spec);

    // An override that cannot be read is reported and not applied.
    const auto readOverride = [&](const QJsonObject &src, const QStringList &keys, const QString &unit, double *out) {
        for (const QString &key : keys) {
            const QJsonValue v = src.value(key);
            if (v.isUndefined() || v.isNull() || (v.isString() && v.toString().trimmed().isEmpty())) continue;
            const AiCalcInput::ParsedNumber n = AiCalcInput::parseNumber(v);
            double value = n.value;
            bool ok = n.status == AiCalcInput::ParsedNumber::Ok;
            if (ok && !n.suffix.isEmpty()) {
                const AiUnitConversionResult r = AiUnitCatalog::convert(n.value, n.suffix, unit, AiUnitProfile::MetricIso);
                ok = r.ok;
                value = r.value;
            }
            if (!ok || !(value > 0.0)) {
                spec.warnings.append(QStringLiteral("Свойство материала %1 не прочитано и не учтено: '%2'.").arg(key, v.toVariant().toString()));
                continue;
            }
            *out = value;
            spec.isCustom = true;
            return true;
        }
        return false;
    };
    const auto applyDensity = [&](const QJsonObject &src) {
        static const QRegularExpression unitText(QStringLiteral("^\\s*([\\d\\s.,eE+-]+?)\\s*(г/см3|г/см³|g/cm3|g/cm³|т/м3|т/м³|t/m3|кг/м3|кг/м³|kg/m3|kg/m³)\\s*$"));
        const double catalogDensity = spec.densityKgM3;
        for (const char *name : {"density_kg_m3", "density_g_cm3", "density"}) {
            const QString key = QLatin1String(name);
            QJsonObject cell = src;
            double scale = key == QLatin1String("density_g_cm3") ? 1000.0 : 1.0;
            const QRegularExpressionMatch m = unitText.match(src.value(key).toString());
            if (m.hasMatch()) {
                cell.insert(key, m.captured(1));
                const bool perCm3 = !m.captured(2).startsWith(QStringLiteral("кг")) && !m.captured(2).startsWith(QLatin1String("kg"));
                scale = perCm3 ? 1000.0 : 1.0;
            }
            double value = 0.0;
            if (!readOverride(cell, {key}, QString(), &value)) continue;
            double density = value * scale;
            // No unit was given, and "7.85" for steel can only be g/cm3. The lightest solid foams start at about 10 kg/m3.
            if (key == QLatin1String("density") && !m.hasMatch() && density < 25.0) {
                const bool grams = spec.resolvedFromCatalog
                    ? std::fabs(std::log(density * 1000.0 / catalogDensity)) < std::fabs(std::log(density / catalogDensity))
                    : density < 10.0;
                if (grams) {
                    spec.warnings.append(QStringLiteral("density = %1 прочитана в г/см3, то есть %2.").arg(QString::number(density, 'g', 6), kgPerM3(density * 1000.0)));
                    density *= 1000.0;
                }
            }
            const bool plausible = spec.resolvedFromCatalog ? density > catalogDensity / 3.0 && density < catalogDensity * 3.0
                                                            : density >= 10.0 && density <= 23000.0;
            if (!plausible) {
                spec.warnings.append(QStringLiteral("Плотность %1 не похожа на материал '%2'%3: проверьте единицу (нужны кг/м3).")
                                         .arg(kgPerM3(density), spec.displayName, spec.resolvedFromCatalog ? QStringLiteral(" (%1)").arg(kgPerM3(catalogDensity)) : QString()));
            }
            spec.densityKgM3 = density;
            return true;
        }
        return false;
    };
    bool densityGiven = false;
    auto applyOverrides = [&](const QJsonObject &src) {
        densityGiven = applyDensity(src) || densityGiven;
        readOverride(src, {QStringLiteral("E_gpa"), QStringLiteral("e_gpa"), QStringLiteral("youngs_modulus_gpa")}, QStringLiteral("GPa"), &spec.youngsModulusGpa);
        if (spec.youngsModulusGpa > 1500.0)
            spec.warnings.append(QStringLiteral("Модуль упругости %1 ГПа недостижим: вероятно, задан в МПа.").arg(spec.youngsModulusGpa));
        readOverride(src, {QStringLiteral("yield_mpa"), QStringLiteral("yield_strength_mpa")}, QStringLiteral("MPa"), &spec.yieldStrengthMpa);
        readOverride(src, {QStringLiteral("lambda_w_mk"), QStringLiteral("thermal_conductivity_w_mk")}, QStringLiteral("W_mK"), &spec.thermalConductivityWMk);
        double nu = 0.0;
        if (readOverride(src, {QStringLiteral("poisson_ratio")}, QString(), &nu)) {
            if (nu < 0.5) spec.poissonRatio = nu;
            else spec.warnings.append(QStringLiteral("poisson_ratio = %1 вне диапазона (0; 0.5) и не учтён.").arg(nu));
        }
    };

    applyOverrides(obj);
    if (!matObj.isEmpty()) {
        applyOverrides(matObj);
    }

    if (densityGiven && !spec.resolvedFromCatalog && !matName.isEmpty()) {
        spec.warnings.removeFirst(); // "unknown material, steel density assumed" no longer applies
    }
    if (spec.isCustom && !spec.resolvedFromCatalog) {
        spec.category = QStringLiteral("custom");
        if (spec.displayName.isEmpty()) {
            spec.displayName = QStringLiteral("Custom (%1 kg/m3)").arg(qRound(spec.densityKgM3));
        }
    }
    return spec;
}

QString AiMaterialCatalog::formatMassForTitleBlock(double massKg, bool ruGost)
{
    if (!std::isfinite(massKg) || massKg <= 0.0) {
        return QString();
    }
    // GOST 2.109-73 / ISO mass rounding in title block (cell "Масса" in kg without unit for GOST, with "kg" for ISO):
    // < 0.1 kg -> 3 decimals, more for a mass of a few grams so that two digits remain; [0.1, 10) kg -> 2 decimals; [10, 100) kg -> 1 decimal; >= 100 kg -> integer
    int decimals = 2;
    if (massKg < 0.1) {
        decimals = std::max(3, 1 - static_cast<int>(std::floor(std::log10(massKg))));
    } else if (massKg < 10.0) {
        decimals = 2;
    } else if (massKg < 100.0) {
        decimals = 1;
    } else {
        decimals = 0;
    }
    QString formatted = QString::number(massKg, 'f', decimals);
    if (decimals > 0) {
        // Trim redundant trailing zeros only for clean multiples >= 10, keep GOST readability otherwise
        while (formatted.endsWith(QLatin1Char('0')) && formatted.indexOf(QLatin1Char('.')) >= 0) {
            formatted.chop(1);
        }
        if (formatted.endsWith(QLatin1Char('.'))) {
            formatted.chop(1);
        }
    }
    if (ruGost) {
        formatted.replace(QLatin1Char('.'), QLatin1Char(','));
        return formatted;
    }
    return formatted + QStringLiteral(" kg");
}
