#ifndef AILOCALIZATIONCATALOG_H
#define AILOCALIZATIONCATALOG_H

#include "AiCore_global.h"
#include "AiToolAccessPolicy.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>

struct AICORE_EXPORT AiCanonicalToolRoute
{
    bool matched = false;
    QString toolName;
    QString normalizedAction;
    AiToolEffects requiredEffects = AiToolEffect::None;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiLocalizationCatalog
{
public:
    static QString normalizeLanguage(const QString& locale);

    static QStringList requiredMessageKeys();

    static QStringList findMissingKeys(const QString& language);

    static QString translateCode(const QString& messageCode,
                                 const QString& language,
                                 const QVariantMap& params = {},
                                 bool* foundOut = nullptr);

    static bool parseLocalizedNumber(const QString& text,
                                     const QString& sourceLocale,
                                     double* outValue,
                                     QString* errOut = nullptr);

    static QStringList resolveOcrLanguages(const QString& sourceDocumentLocale,
                                           const QString& uiLanguage,
                                           const QStringList& explicitOverride = {});

    static AiCanonicalToolRoute resolveCanonicalToolRoute(const QString& userQuery,
                                                            const QString& queryLanguage = QString());
};

#endif // AILOCALIZATIONCATALOG_H
