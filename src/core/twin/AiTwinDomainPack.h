#ifndef AITWINDOMAINPACK_H
#define AITWINDOMAINPACK_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <memory>

class AiBuildingIr;
struct AiIrValidationReport;

struct AICORE_EXPORT AiDerivedDelta
{
    QString kind; // "room_area" | "total_area" | "wall_length" | "panel_power" | "total_electrical_power" | "heating_load" | "parameter"
    QString id;
    double fromValue = 0.0;
    double toValue = 0.0;
    QString unit;

    QJsonObject toJson() const;
};

class AICORE_EXPORT IAiTwinDomainPack
{
public:
    virtual ~IAiTwinDomainPack() = default;

    virtual QString domainId() const = 0;
    virtual QString displayName() const = 0;
    virtual QStringList aliases() const { return {}; }
    virtual bool supportsDomain(const QString &domain) const;

    virtual void validateDomain(const AiBuildingIr &ir, AiIrValidationReport &report) const = 0;
    virtual QJsonObject buildDomainSummary(const AiBuildingIr &ir) const = 0;
    virtual void collectDerivedDeltas(const AiBuildingIr &before,
                                      const AiBuildingIr &after,
                                      QList<AiDerivedDelta> &out) const = 0;
};

class AICORE_EXPORT AiTwinDomainRegistry
{
public:
    static AiTwinDomainRegistry &instance();

    void registerPack(const std::shared_ptr<const IAiTwinDomainPack> &pack);
    const IAiTwinDomainPack *findPack(const QString &domain) const;
    QStringList registeredDomains() const;

private:
    AiTwinDomainRegistry();

    QList<std::shared_ptr<const IAiTwinDomainPack>> mPacks;
};

#endif // AITWINDOMAINPACK_H
