#ifndef AIOOXMLARCHIVE_H
#define AIOOXMLARCHIVE_H

#include "AiCore_global.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

enum class AiOoxmlErrorCode {
    None = 0,
    FileMissingOrEmpty,
    NotZipArchive,
    CorruptArchive,
    PathTraversal,
    SymlinkEntry,
    EncryptedEntry,
    UnsupportedCompression,
    PartCountLimitExceeded,
    SizeLimitExceeded,
    CompressionRatioExceeded,
    TimeoutExceeded,
    Cancelled,
    IoError
};

/// Limits of one container, far above real project files. The ratio is checked only for large parts: white pictures and sheets
/// of equal rows pack 1000:1, and the size of a part is limited anyway.
struct AICORE_EXPORT AiOoxmlLimits
{
    int maxParts = 20000;
    qint64 maxEntryBytes = 256LL * 1024 * 1024;
    qint64 maxTotalBytes = 1024LL * 1024 * 1024;
    int maxCompressionRatio = 200;
    qint64 ratioCheckMinBytes = 64LL * 1024 * 1024;
    int maxDurationMs = 120000;
    qint64 maxArchiveFileBytes = 512LL * 1024 * 1024;
};

struct AICORE_EXPORT AiOoxmlEntryInfo
{
    QString name;
    quint16 compressionMethod = 0;
    quint16 generalPurposeFlags = 0;
    quint32 crc32 = 0;
    quint64 compressedSize = 0;
    quint64 uncompressedSize = 0;
    quint64 localHeaderOffset = 0;
    bool isDirectory = false;
};

// Thread-local RAII scope to tighten OOXML reader limits in deterministic tests.
class AICORE_EXPORT AiOoxmlScopedLimitsOverride
{
public:
    explicit AiOoxmlScopedLimitsOverride(const AiOoxmlLimits &limits);
    ~AiOoxmlScopedLimitsOverride();

    AiOoxmlScopedLimitsOverride(const AiOoxmlScopedLimitsOverride &) = delete;
    AiOoxmlScopedLimitsOverride &operator=(const AiOoxmlScopedLimitsOverride &) = delete;

private:
    bool m_hadPrevious = false;
    AiOoxmlLimits m_previous;
};

// Operation-scoped temporary directory bound to the current OOXML edit/inspection call.
// Guarantees recursive cleanup on early return, error, limit breach, or cancellation.
class AICORE_EXPORT AiOoxmlWorkDir
{
public:
    explicit AiOoxmlWorkDir(const QString &prefix = QStringLiteral("ooxml"),
                            const QString &baseDir = QString());
    ~AiOoxmlWorkDir() = default;

    AiOoxmlWorkDir(const AiOoxmlWorkDir &) = delete;
    AiOoxmlWorkDir &operator=(const AiOoxmlWorkDir &) = delete;

    bool isValid() const;
    QString path() const;
    QString filePath(const QString &relativePath) const;

private:
    QTemporaryDir m_dir;
};

class AICORE_EXPORT AiOoxmlArchive
{
public:
    AiOoxmlArchive() = default;
    ~AiOoxmlArchive();

    AiOoxmlArchive(const AiOoxmlArchive &) = delete;
    AiOoxmlArchive &operator=(const AiOoxmlArchive &) = delete;

    static AiOoxmlLimits effectiveDefaultLimits();
    static QString normalizeEntryPath(const QString &rawPath,
                                      bool *isDirOut = nullptr,
                                      QString *errOut = nullptr);
    static QString resolveRelativePartPath(const QString &baseDirPart,
                                           const QString &relTarget,
                                           QString *errOut = nullptr);
    static QString describeNonZipFormat(const QByteArray &magic);

    bool open(const QString &zipPath,
              const AiOoxmlLimits &limits = effectiveDefaultLimits(),
              QString *errOut = nullptr,
              AiOoxmlErrorCode *codeOut = nullptr);
    void close();
    bool isOpen() const { return m_open; }

    QString archivePath() const { return m_zipPath; }
    const QList<AiOoxmlEntryInfo> &entries() const { return m_entries; }
    QStringList partNames() const;
    bool hasPart(const QString &partName) const;
    QStringList matchingParts(const QString &prefix, const QString &suffix = QString()) const;
    qint64 cumulativeBytesRead() const { return m_cumulativeBytesRead; }

    bool readPart(const QString &partName,
                  QByteArray &outBytes,
                  QString *errOut = nullptr,
                  AiOoxmlErrorCode *codeOut = nullptr);

    bool extractAllToDir(const QString &destDir,
                         QString *errOut = nullptr,
                         AiOoxmlErrorCode *codeOut = nullptr);

    static bool extractZipToDir(const QString &zipPath,
                                const QString &destDir,
                                QString *errOut = nullptr,
                                const AiOoxmlLimits &limits = effectiveDefaultLimits(),
                                AiOoxmlErrorCode *codeOut = nullptr);

private:
    bool readEntryData(const AiOoxmlEntryInfo &entry,
                       QByteArray &outBytes,
                       QString *errOut,
                       AiOoxmlErrorCode *codeOut);
    bool checkCancellationOrTimeout(QString *errOut, AiOoxmlErrorCode *codeOut) const;

    bool m_open = false;
    QString m_zipPath;
    qint64 m_fileSize = 0;
    AiOoxmlLimits m_limits;
    QElapsedTimer m_elapsed;
    qint64 m_cumulativeBytesRead = 0;
    QList<AiOoxmlEntryInfo> m_entries;
    QHash<QString, int> m_partIndexByLowerName;
};

#endif // AIOOXMLARCHIVE_H
