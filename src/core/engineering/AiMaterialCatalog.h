#ifndef AIMATERIALCATALOG_H
#define AIMATERIALCATALOG_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiMaterialSpec
{
    QString id;                    // canonical ASCII ID, e.g. "steel_45"
    QString displayName;           // canonical display name, e.g. "Сталь 45"
    QString category;              // "steel" | "stainless_steel" | "aluminum" | "copper_alloy" | "titanium" | "cast_iron" | "concrete" | "masonry" | "wood" | "glass" | "insulation" | "polymer" | "custom"
    QString standardRef;           // e.g. "ГОСТ 1050-2013"
    double densityKgM3 = 7850.0;   // kg/m^3
    double youngsModulusGpa = 200.0; // E, GPa
    double yieldStrengthMpa = 245.0; // Re / Rp0.2, MPa (0 for brittle/non-yielding)
    double thermalConductivityWMk = 45.0; // lambda, W/(m*K)
    double poissonRatio = 0.30;
    QString defaultColorHex = QStringLiteral("#8FA3B8");
    bool isCustom = false;
    bool resolvedFromCatalog = false;
    QStringList warnings;          // unknown or partly matched material, unreadable or suspicious override

    QJsonObject toJson() const;
};

/// Pure C++20 catalog of engineering & construction physical materials (S3-04).
/// Supports Cyrillic & Latin standard grades (GOST, AISI, EN, ASTM), custom density/E/yield/lambda
/// overrides, and GOST 2.109 / ISO mass formatting for drawing title blocks.
class AICORE_EXPORT AiMaterialCatalog
{
public:
    /// Returns the full built-in catalog of engineering and construction materials.
    static QList<AiMaterialSpec> allMaterials();

    /// Looks up a material by name or alias (case/whitespace/dash/Cyrillic-Latin tolerant).
    /// A longer text ("Бетон B25 W6 F150") is matched by whole words; displayName keeps the text that was asked for.
    /// Returns true if found in the built-in catalog; otherwise fills Structural Steel with resolvedFromCatalog = false
    /// and a warning.
    static bool lookup(const QString &nameOrAlias, AiMaterialSpec &out);

    /// Resolves a material from a JSON object (part spec or model spec), honoring:
    ///   - "material" (string or object {name, density_kg_m3, E_gpa, yield_mpa, lambda_w_mk})
    ///   - top-level overrides "density_kg_m3", "density_g_cm3", "density", "E_gpa"/"youngs_modulus_gpa",
    ///     "yield_mpa"/"yield_strength_mpa", "lambda_w_mk"/"thermal_conductivity_w_mk"
    /// Falls back to fallbackMaterialName (or Structural Steel) if not specified.
    static AiMaterialSpec resolveFromJson(const QJsonObject &obj,
                                          const QString &fallbackMaterialName = QString());

    /// Formats a mass in kg according to GOST 2.109-73 (ruGost=true -> comma decimal,
    /// automatic significant-digit rounding) or ISO/ASME (ruGost=false -> dot decimal + " kg").
    static QString formatMassForTitleBlock(double massKg, bool ruGost = true);
};

#endif // AIMATERIALCATALOG_H
