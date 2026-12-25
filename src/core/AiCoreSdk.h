#ifndef AICORESDK_H
#define AICORESDK_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

/// Isolation and path configuration supplied by a host application (e.g. VProject / DMS)
/// when embedding prebuilt AiCore SDK binaries outside the standalone application layout.
struct AiSdkInitConfig {
    QString sdkRootDir;
    QString dwgCoreExecutablePath;
    QStringList additionalShxDirs;
    QString tempRootDir;
    QString appDataRootDir;
    bool preferIsolatedPaths = true;
};

/// Central runtime bootstrap & capability probe for embedded AiCore SDK consumers.
class AICORE_EXPORT AiCoreSdk
{
public:
    /// Initialize isolated SDK paths. Validates explicit sdkRootDir and dwgCoreExecutablePath
    /// before mutating global state. Returns false with *errOut set on invalid configuration.
    static bool initialize(const AiSdkInitConfig &config, QString *errOut = nullptr);

    /// Clear isolated SDK configuration and restore any AICORE_DWG_CORE env override
    /// applied by initialize().
    static void reset();

    /// Returns true if initialize() has completed successfully and not been reset().
    static bool isInitialized();

    /// Thread-safe snapshot of the currently active SDK configuration.
    static AiSdkInitConfig config();

    /// Candidate paths for AiDwgCore executable derived from the active AiSdkInitConfig.
    static QStringList resolvedDwgCoreSearchPaths();

    /// First existing AiDwgCore executable from resolvedDwgCoreSearchPaths(), or empty string.
    static QString resolvedDwgCoreExecutable();

    /// Normalized list of additional SHX font directories from the active config.
    static QStringList resolvedShxDirs();

    /// Probes critical in-process runtime dependencies (TLS/SSL backend, QSQLITE + FTS5,
    /// JPEG image encoder, image format plugins, ABI/SDK versions, resolved AiDwgCore path).
    static QJsonObject probeRuntimeCapabilities();
};

#endif // AICORESDK_H
