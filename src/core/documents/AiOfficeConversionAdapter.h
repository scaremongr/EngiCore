#ifndef AIOFFICECONVERSIONADAPTER_H
#define AIOFFICECONVERSIONADAPTER_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <functional>

struct AICORE_EXPORT AiOfficeImportCapability
{
    QString extension;
    bool supported = false;
    bool requiresExternalEditor = false;
    QString encodingNotes;
    QString degradationBehavior;
    QString unsupportedReason;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiOfficeConversionRequest
{
    QString sourcePath;
    QString outputPath;
    QString targetFormat = QStringLiteral("pdf");     // "pdf" | "docx"
    QString preferredBackend = QStringLiteral("auto"); // "auto" | "word_com" | "libreoffice" | "native_qt"
    int timeoutMs = 45000;
    bool overwriteDest = false;
    bool simulateEditorsUnavailable = false;
    bool allowNativeFallback = true;
    std::function<bool(const QString &isolatedProfileDir,
                       const QString &srcPath,
                       const QString &dstPath,
                       int timeoutMs,
                       qint64 &spawnedPidOut,
                       bool &timedOutOut,
                       bool &cancelledOut,
                       QString &errOut)> customBackendRunner;
};

struct AICORE_EXPORT AiOfficeConversionResult
{
    bool ok = false;
    QString backendUsed; // "word_com" | "libreoffice" | "custom" | "none"
    QString outputPath;
    QString isolatedProfileDir;
    bool profileCleanedUp = false;
    bool ownProcessTerminated = false;
    qint64 spawnedPid = 0;
    QString reasonCode; // "ok" | "unsupported_format" | "missing_source" | "editor_unavailable" | "timeout" | "cancelled" | "conversion_failed"
    QString degradationNote;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiOfficeConversionAdapter
{
public:
    static AiOfficeImportCapability inspectImportSupport(const QString &filePathOrExt);
    static QJsonArray importPolicyMatrixJson();

    static QString findLibreOfficeExecutable();
    static bool isWordComAvailable();

    static bool convertDocument(const AiOfficeConversionRequest &req,
                                AiOfficeConversionResult &resOut);
};

#endif // AIOFFICECONVERSIONADAPTER_H
