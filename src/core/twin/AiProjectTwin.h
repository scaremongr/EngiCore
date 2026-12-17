#ifndef AIPROJECTTWIN_H
#define AIPROJECTTWIN_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QMap>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>
#include <memory>

class AiProjectTwin;

struct AICORE_EXPORT AiTwinProjectMeta
{
    QString code;
    QString name;
    QString stage;
    QString units = QStringLiteral("mm");
    QString standardsProfile = QStringLiteral("RU_GOST");
    QJsonObject metrics;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiTwinProjectMeta &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiTwinParameter
{
    QString name;
    QJsonValue value;
    QString unit;
    QString formula;
    QString description;

    QJsonObject toJson() const;
    static bool fromJson(const QString &name, const QJsonObject &obj, AiTwinParameter &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiDatumAxis
{
    QString id;
    QString name;
    double coordMm = 0.0;
    QJsonObject meta;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiDatumAxis &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiTwinDatums
{
    QList<AiDatumAxis> x;
    QList<AiDatumAxis> y;
    QList<AiDatumAxis> z;

    const AiDatumAxis *findX(const QString &id) const;
    const AiDatumAxis *findY(const QString &id) const;
    const AiDatumAxis *findZ(const QString &id) const;
    const AiDatumAxis *findAny(const QString &id) const;

    bool resolveXY(const QString &axisX,
                   const QString &axisY,
                   double dxMm,
                   double dyMm,
                   double &outX,
                   double &outY,
                   QString *errOut = nullptr) const;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiTwinDatums &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiTwinNode
{
    QString id;
    QString kind;
    QString parentId;
    QString hostId;
    QString datumRef;
    QJsonObject props;
    QString material;
    QString layer;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiTwinNode &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiTwinConstraint
{
    QString id;
    QString kind;
    QString sourceId;
    QString targetId;
    QJsonObject params;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiTwinConstraint &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiTwinArtifact
{
    QString logicalId;
    QString path;
    QString kind;
    QStringList dependsOn;
    QString sourceIrSha256;
    QString fileSha256;
    QString status;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiTwinArtifact &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiTwinValidationIssue
{
    QString severity; // "error" | "warning"
    int rule = 0;     // 1..4 universal core, 5+ domain pack
    QString code;
    QString elementId;
    QString message;
    QJsonObject details;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiTwinValidationReport
{
    bool ok = false;
    QString domain;
    bool domainPackLoaded = false;
    QString irSha256;
    QList<AiTwinValidationIssue> errors;
    QList<AiTwinValidationIssue> warnings;
    QJsonObject summary;

    QJsonObject toJson() const;
};

/// Pluggable Domain IR pack interface (Layer 2).
/// Industry-neutral core delegates domain-specific validation, derived deltas,
/// and domain digest formatting to the registered pack matching `twin.domain`.
class AICORE_EXPORT IAiTwinDomainPack
{
public:
    virtual ~IAiTwinDomainPack() = default;

    virtual QString domainId() const = 0;
    virtual bool validate(const AiProjectTwin &twin,
                          QStringList &errorsOut,
                          QStringList &warningsOut) const = 0;
    virtual QJsonArray computeDerivedDeltas(const AiProjectTwin &oldTwin,
                                            const AiProjectTwin &newTwin) const = 0;
    virtual QString formatDomainDigest(const AiProjectTwin &twin) const = 0;

    // Optional structured hooks with clean industry-neutral defaults
    virtual void validateStructured(const AiProjectTwin &twin,
                                    QList<AiTwinValidationIssue> &errorsOut,
                                    QList<AiTwinValidationIssue> &warningsOut) const;
    virtual QSet<QString> collectDomainEntityIds(const AiProjectTwin &twin) const;
    virtual void collectDomainDiff(const AiProjectTwin &oldTwin,
                                   const AiProjectTwin &newTwin,
                                   const QSet<QString> &changedDatumX,
                                   const QSet<QString> &changedDatumY,
                                   const QSet<QString> &changedDatumZ,
                                   const QSet<QString> &changedParamKeys,
                                   QStringList &addedOut,
                                   QStringList &modifiedOut,
                                   QStringList &removedOut,
                                   QSet<QString> &changedTokensOut) const;
    virtual QJsonObject buildDomainInspectSummary(const AiProjectTwin &twin,
                                                  bool includeResolvedGeometry) const;
    virtual bool recognizesSemanticPrefix(const QString &semanticId) const;
    virtual bool hasSemanticTarget(const AiProjectTwin &twin,
                                   const QString &semanticId) const;
};

class AICORE_EXPORT AiTwinDomainRegistry
{
public:
    static AiTwinDomainRegistry &instance();

    void registerPack(std::shared_ptr<IAiTwinDomainPack> pack);
    void unregisterPack(const QString &domainId);
    std::shared_ptr<IAiTwinDomainPack> findPack(const QString &domainId) const;
    QStringList registeredDomainIds() const;

private:
    AiTwinDomainRegistry();
    mutable QMutex mMutex;
    QMap<QString, std::shared_ptr<IAiTwinDomainPack>> mPacks;
};

/// Universal, industry-neutral Project Twin IR (Layer 1).
class AICORE_EXPORT AiProjectTwin
{
public:
    static constexpr int kSupportedSchemaVersion = 1;

    int schemaVersion = kSupportedSchemaVersion;
    QString domain;
    AiTwinProjectMeta project;
    QMap<QString, AiTwinParameter> parameters;
    AiTwinDatums datums;
    QList<AiTwinNode> nodes;
    QList<AiTwinConstraint> constraints;
    QJsonObject domainData;
    QList<AiTwinArtifact> artifacts;

    QJsonObject toJson(bool includeArtifacts = true) const;
    QByteArray toCanonicalModelJson() const;
    QString computeModelSha256() const;

    static bool fromJson(const QJsonObject &obj, AiProjectTwin &out, QString *errOut = nullptr);
    static bool loadFromFile(const QString &filePath, AiProjectTwin &out, QString *errOut = nullptr);
    bool saveToFile(const QString &filePath, QString *errOut = nullptr) const;

    const AiTwinNode *findNode(const QString &id) const;
    const AiTwinConstraint *findConstraint(const QString &id) const;
    const AiTwinArtifact *findArtifact(const QString &logicalId) const;
    AiTwinArtifact *findArtifactMutable(const QString &logicalId);

    QJsonObject buildInspectSummary(bool includeResolvedGeometry = true) const;
    AiTwinValidationReport validate() const;
};

#endif // AIPROJECTTWIN_H
