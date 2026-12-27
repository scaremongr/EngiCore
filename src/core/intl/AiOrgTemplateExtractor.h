#ifndef AIORGTEMPLATEEXTRACTOR_H
#define AIORGTEMPLATEEXTRACTOR_H

#include "AiCore_global.h"
#include "intl/AiDrawingProfile.h"
#include "intl/AiStandardsPackManager.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

struct AICORE_EXPORT AiOrgTemplateExtractRequest
{
    QString packId;            // e.g. "org.kb-promstroy"
    QString version = QStringLiteral("1.0.0");
    QString organizationName;  // e.g. "АО «НИИ Проектинжиниринг»"
    QString region = QStringLiteral("RU");
    QStringList dwgSamples;    // 0..N reference .dwg/.dxf files
    QStringList docxSamples;   // 0..N reference .docx files
    QStringList xlsxSamples;   // 0..N reference .xlsx files
    QString repositoryRoot;    // Standards pack repo root (writes packs/<packId>/<version>/)
    bool activateSnapshot = false;
};

struct AICORE_EXPORT AiOrgTemplateExtractResult
{
    bool ok = false;
    QString errorMessage;
    QString packDirectory;
    AiStandardsPackValidationResult validation;
    AiStandardsUpdateStageResult activation;
    AiDrawingStandardProfile drawingProfile;
    QJsonObject cadRules;
    QJsonObject docxRules;
    QJsonObject xlsxRules;
    QJsonObject summary;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiOrgAuditViolation
{
    QString code;      // unauthorized_layer | unauthorized_font | page_margin_mismatch | missing_title_block | missing_stamp_attribute | missing_required_column | unauthorized_text_style
    QString severity;  // error | warning
    QString message;
    QJsonObject details;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiOrgAuditResult
{
    bool ok = false;
    bool compliant = false;
    QString filePath;
    QString fileType; // dwg | docx | xlsx
    QString packId;
    QString packVersion;
    QVector<AiOrgAuditViolation> violations;
    QString errorMessage;

    QJsonObject toJson() const;
};

/// Cross-format corporate standards extractor ("Сними стандарт с образца"):
/// Extracts CAD (.dwg/.dxf), Word (.docx), and Excel (.xlsx) rules from 1..N reference
/// enterprise files into a SHA-256 verified AiStandardsPackManager pack, and audits
/// new deliverables against that pack.
class AICORE_EXPORT AiOrgTemplateExtractor
{
public:
    static AiOrgTemplateExtractResult extractAndBuildPack(const AiOrgTemplateExtractRequest& request);

    static AiOrgAuditResult auditAgainstOrgPack(const QString& filePath,
                                                const AiStandardsPackDescriptor& packDescriptor);
};

#endif // AIORGTEMPLATEEXTRACTOR_H
