#ifndef AIOOXMLPACKAGE_H
#define AIOOXMLPACKAGE_H

#include "AiCore_global.h"
#include "AiOoxmlArchive.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

class QDomDocument;
class QIODevice;

enum class AiOoxmlPackageKind {
    Unknown = 0,
    Docx,
    Docm,
    Dotx,
    Dotm,
    Xlsx,
    Xlsm,
    Xltx,
    Xltm
};

enum class AiOoxmlPartStatus {
    PreservedOpaque = 0,
    ReadOnly,
    ModifiedVerified,
    Unverifiable
};

struct AICORE_EXPORT AiOoxmlRelationship
{
    QString id;
    QString type;
    QString target;
    QString targetMode;
    QString resolvedPartPath;
    bool isExternal = false;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiOoxmlContentTypes
{
    QHash<QString, QString> defaultsByExt;
    QHash<QString, QString> overridesByPart;

    QString contentTypeForPart(const QString &partPath) const;
};

struct AICORE_EXPORT AiOoxmlPartInfo
{
    QString partPath;
    QString contentType;
    QByteArray sha256;
    qint64 uncompressedBytes = 0;
    bool isXml = false;
    bool isRelationships = false;
    bool isBinary = false;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiOoxmlPackageAudit
{
    bool ok = false;
    AiOoxmlPackageKind detectedKind = AiOoxmlPackageKind::Unknown;
    bool hasMacros = false;
    bool hasDigitalSignatures = false;
    bool hasExternalLinks = false;
    bool hasUnsupportedParts = false;
    int totalParts = 0;
    int totalRelationships = 0;
    QString mainPartPath;
    QStringList errors;
    QStringList warnings;
    QStringList unsupportedFeatures;
    QList<AiOoxmlPartInfo> parts;
    QMap<QString, QList<AiOoxmlRelationship>> relationshipsBySource;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiOoxmlDraftCommitReport
{
    bool ok = false;
    QString outputPath;
    QStringList modifiedParts;
    QStringList addedParts;
    QStringList removedParts;
    QStringList preservedParts;
    QMap<QString, AiOoxmlPartStatus> partStatuses;
    QStringList unchangedHashMismatches;
    QStringList validationErrors;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiOoxmlPackage
{
public:
    AiOoxmlPackage() = default;

    static QString packageKindToString(AiOoxmlPackageKind kind);
    static QString partStatusToString(AiOoxmlPartStatus status);
    static QString normalizePartPath(const QString &rawPath);

    /// Every XML part of an Office file becomes a tree through these functions: no DTD, limited depth and number of elements.
    static bool setDomContent(QDomDocument &dom, const QByteArray &xmlBytes, QString *errorMsgOut = nullptr);
    static bool setDomContent(QDomDocument &dom, QIODevice *device, QString *errorMsgOut = nullptr);

    /// Parses XML into QDomDocument while preserving whitespace-only text nodes
    /// (such as <w:t xml:space="preserve"> </w:t>) on both Qt 6.4 and Qt 6.5+.
    static bool setDomContentPreserveSpaces(QDomDocument &dom,
                                            const QByteArray &xmlBytes,
                                            QString *errorMsgOut = nullptr,
                                            int *errorLineOut = nullptr,
                                            int *errorColOut = nullptr);
    static bool setDomContentPreserveSpaces(QDomDocument &dom,
                                            const QString &xmlText,
                                            QString *errorMsgOut = nullptr,
                                            int *errorLineOut = nullptr,
                                            int *errorColOut = nullptr);
    static bool setDomContentPreserveSpaces(QDomDocument &dom,
                                            QIODevice *device,
                                            QString *errorMsgOut = nullptr,
                                            int *errorLineOut = nullptr,
                                            int *errorColOut = nullptr);

    bool open(const QString &packagePath,
              const AiOoxmlLimits &limits = AiOoxmlArchive::effectiveDefaultLimits(),
              QString *errOut = nullptr,
              AiOoxmlErrorCode *codeOut = nullptr);
    void clear();
    bool isOpen() const { return m_open; }

    QString packagePath() const { return m_packagePath; }
    qint64 fileSize() const { return m_fileSize; }
    QByteArray packageSha256() const { return m_packageSha256; }

    QStringList partPaths() const;
    bool hasPart(const QString &partPath) const;
    QByteArray partBytes(const QString &partPath) const;
    QByteArray partSha256(const QString &partPath) const;
    QString mainDocumentPartPath() const;
    const AiOoxmlContentTypes &contentTypes() const { return m_contentTypes; }

    AiOoxmlPackageAudit audit() const;

    bool commitDraftToFile(const QString &destPath,
                           const QHash<QString, QByteArray> &modifiedParts,
                           const QSet<QString> &allowedModifiedParts,
                           const QSet<QString> &removedParts,
                           bool allowDropSignatures,
                           bool overwriteDest,
                           AiOoxmlDraftCommitReport &reportOut) const;

private:
    bool m_open = false;
    QString m_packagePath;
    qint64 m_fileSize = 0;
    QByteArray m_packageSha256;
    QMap<QString, QByteArray> m_partBytesByPath;
    QHash<QString, QByteArray> m_partSha256ByPath;
    QHash<QString, QString> m_canonicalPathByLower;
    AiOoxmlContentTypes m_contentTypes;
    AiOoxmlPackageAudit m_audit;
};

#endif // AIOOXMLPACKAGE_H
