#ifndef AIINCREMENTALDISCIPLINEREGISTER_H
#define AIINCREMENTALDISCIPLINEREGISTER_H

#include "AiCore_global.h"
#include "engineering/AiCalcRegistry.h"

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiDisciplineRowInput
{
    QString rowKey;
    QString ifcGlobalId;
    QString dwgRegionHandle;
    QString xlsxCellRef;
    QString discipline;
    double measuredQuantity = 0.0;
    double specQuantity = 0.0;
    double tolerance = 1e-3;
    QString calcProcedureId;
    QJsonObject calcInputs;
    QString calcProfileId = QStringLiteral("gost_32144_2013");
    QString revisionId;
};

struct AICORE_EXPORT AiDisciplineRegisterRow
{
    QString rowKey;
    QString ifcGlobalId;
    QString dwgRegionHandle;
    QString xlsxCellRef;
    QString discipline;
    QString revisionId;
    double measuredQuantity = 0.0;
    double specQuantity = 0.0;
    double deltaQuantity = 0.0;
    bool quantityOk = true;
    bool calcOk = true;
    double calcPrimaryOutput = 0.0;
    QString status;
    QStringList issueCodes;
    QStringList preservedRemarks;
    int recomputeCount = 0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiDisciplineUpdateStats
{
    int totalRows = 0;
    int recomputedRows = 0;
    int untouchedRows = 0;
    QStringList recomputedRowKeys;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiIncrementalDisciplineRegister
{
public:
    AiDisciplineUpdateStats fullRebuild(const QList<AiDisciplineRowInput>& inputs);
    AiDisciplineUpdateStats incrementalUpdate(const QList<AiDisciplineRowInput>& changedInputs,
                                              const QStringList& removedRowKeys = {});
    bool addManualRemark(const QString& rowKey, const QString& remark);

    QList<AiDisciplineRegisterRow> rows() const;
    const AiDisciplineRegisterRow* findRow(const QString& rowKey) const;

    static bool equivalentResults(const AiIncrementalDisciplineRegister& a,
                                  const AiIncrementalDisciplineRegister& b);

    QJsonObject toJson() const;

private:
    static AiDisciplineRegisterRow evaluateRow(const AiDisciplineRowInput& input,
                                               const QStringList& existingRemarks,
                                               int prevRecomputeCount);

    QMap<QString, AiDisciplineRegisterRow> m_rowsByKey;
};

#endif // AIINCREMENTALDISCIPLINEREGISTER_H
