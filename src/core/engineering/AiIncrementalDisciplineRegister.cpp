#include "engineering/AiIncrementalDisciplineRegister.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>

QJsonObject AiDisciplineRegisterRow::toJson() const
{
    return QJsonObject{
        {QStringLiteral("row_key"), rowKey},
        {QStringLiteral("ifc_global_id"), ifcGlobalId},
        {QStringLiteral("dwg_region_handle"), dwgRegionHandle},
        {QStringLiteral("xlsx_cell_ref"), xlsxCellRef},
        {QStringLiteral("discipline"), discipline},
        {QStringLiteral("revision_id"), revisionId},
        {QStringLiteral("measured_quantity"), measuredQuantity},
        {QStringLiteral("spec_quantity"), specQuantity},
        {QStringLiteral("delta_quantity"), deltaQuantity},
        {QStringLiteral("quantity_ok"), quantityOk},
        {QStringLiteral("calc_ok"), calcOk},
        {QStringLiteral("calc_primary_output"), calcPrimaryOutput},
        {QStringLiteral("status"), status},
        {QStringLiteral("issue_codes"), QJsonArray::fromStringList(issueCodes)},
        {QStringLiteral("preserved_remarks"), QJsonArray::fromStringList(preservedRemarks)},
        {QStringLiteral("recompute_count"), recomputeCount}
    };
}

QJsonObject AiDisciplineUpdateStats::toJson() const
{
    return QJsonObject{
        {QStringLiteral("total_rows"), totalRows},
        {QStringLiteral("recomputed_rows"), recomputedRows},
        {QStringLiteral("untouched_rows"), untouchedRows},
        {QStringLiteral("recomputed_row_keys"), QJsonArray::fromStringList(recomputedRowKeys)}
    };
}

AiDisciplineRegisterRow AiIncrementalDisciplineRegister::evaluateRow(const AiDisciplineRowInput& input,
                                                                     const QStringList& existingRemarks,
                                                                     int prevRecomputeCount)
{
    AiDisciplineRegisterRow row;
    row.rowKey = input.rowKey;
    row.ifcGlobalId = input.ifcGlobalId;
    row.dwgRegionHandle = input.dwgRegionHandle;
    row.xlsxCellRef = input.xlsxCellRef;
    row.discipline = input.discipline;
    row.revisionId = input.revisionId;
    row.measuredQuantity = input.measuredQuantity;
    row.specQuantity = input.specQuantity;
    row.deltaQuantity = input.measuredQuantity - input.specQuantity;
    row.quantityOk = (std::fabs(row.deltaQuantity) <= std::max(0.0, input.tolerance));
    row.preservedRemarks = existingRemarks;
    row.recomputeCount = prevRecomputeCount + 1;

    if (!row.quantityOk) {
        row.issueCodes.append(QStringLiteral("quantity_mismatch"));
    }

    if (!input.calcProcedureId.trimmed().isEmpty()) {
        const AiCalcResult cr = AiCalcRegistry::execute(
            input.calcProcedureId, input.calcInputs, input.calcProfileId);
        row.calcOk = cr.ok;
        if (cr.ok && !cr.outputs.isEmpty()) {
            if (cr.outputs.contains(QStringLiteral("dU_percent"))) {
                row.calcPrimaryOutput = cr.outputs.value(QStringLiteral("dU_percent"));
            } else {
                row.calcPrimaryOutput = cr.outputs.cbegin().value();
            }
            if (!cr.warnings.isEmpty()) {
                row.issueCodes.append(QStringLiteral("calc_warning"));
            }
        } else {
            row.issueCodes.append(QStringLiteral("calc_unverifiable"));
        }
    }

    if (row.quantityOk && row.calcOk && row.issueCodes.isEmpty()) {
        row.status = QStringLiteral("ok");
    } else if (!row.calcOk) {
        row.status = QStringLiteral("unverifiable_calc");
    } else {
        row.status = QStringLiteral("attention_required");
    }
    return row;
}

AiDisciplineUpdateStats AiIncrementalDisciplineRegister::fullRebuild(const QList<AiDisciplineRowInput>& inputs)
{
    const QMap<QString, AiDisciplineRegisterRow> previous = m_rowsByKey;
    m_rowsByKey.clear();

    AiDisciplineUpdateStats stats;
    for (const AiDisciplineRowInput& in : inputs) {
        const QString key = in.rowKey.trimmed();
        if (key.isEmpty()) continue;
        const auto prevIt = previous.constFind(key);
        const QStringList oldRemarks = (prevIt != previous.constEnd()) ? prevIt->preservedRemarks : QStringList{};
        const int oldCount = (prevIt != previous.constEnd()) ? prevIt->recomputeCount : 0;
        m_rowsByKey.insert(key, evaluateRow(in, oldRemarks, oldCount));
        stats.recomputedRowKeys.append(key);
        stats.recomputedRows++;
    }
    stats.totalRows = m_rowsByKey.size();
    stats.untouchedRows = 0;
    return stats;
}

AiDisciplineUpdateStats AiIncrementalDisciplineRegister::incrementalUpdate(const QList<AiDisciplineRowInput>& changedInputs,
                                                                           const QStringList& removedRowKeys)
{
    for (const QString& rmKey : removedRowKeys) {
        m_rowsByKey.remove(rmKey.trimmed());
    }

    AiDisciplineUpdateStats stats;
    QSet<QString> touched;
    for (const AiDisciplineRowInput& in : changedInputs) {
        const QString key = in.rowKey.trimmed();
        if (key.isEmpty()) continue;
        const auto prevIt = m_rowsByKey.constFind(key);
        const QStringList oldRemarks = (prevIt != m_rowsByKey.constEnd()) ? prevIt->preservedRemarks : QStringList{};
        const int oldCount = (prevIt != m_rowsByKey.constEnd()) ? prevIt->recomputeCount : 0;
        m_rowsByKey.insert(key, evaluateRow(in, oldRemarks, oldCount));
        touched.insert(key);
        stats.recomputedRowKeys.append(key);
        stats.recomputedRows++;
    }
    stats.totalRows = m_rowsByKey.size();
    stats.untouchedRows = std::max(0, stats.totalRows - static_cast<int>(touched.size()));
    return stats;
}

bool AiIncrementalDisciplineRegister::addManualRemark(const QString& rowKey, const QString& remark)
{
    auto it = m_rowsByKey.find(rowKey.trimmed());
    if (it == m_rowsByKey.end() || remark.trimmed().isEmpty()) {
        return false;
    }
    it->preservedRemarks.append(remark.trimmed());
    return true;
}

QList<AiDisciplineRegisterRow> AiIncrementalDisciplineRegister::rows() const
{
    QList<AiDisciplineRegisterRow> out;
    out.reserve(m_rowsByKey.size());
    for (auto it = m_rowsByKey.cbegin(); it != m_rowsByKey.cend(); ++it) {
        out.append(it.value());
    }
    return out;
}

const AiDisciplineRegisterRow* AiIncrementalDisciplineRegister::findRow(const QString& rowKey) const
{
    const auto it = m_rowsByKey.constFind(rowKey.trimmed());
    if (it == m_rowsByKey.constEnd()) return nullptr;
    return &it.value();
}

bool AiIncrementalDisciplineRegister::equivalentResults(const AiIncrementalDisciplineRegister& a,
                                                          const AiIncrementalDisciplineRegister& b)
{
    if (a.m_rowsByKey.size() != b.m_rowsByKey.size()) {
        return false;
    }
    for (auto it = a.m_rowsByKey.cbegin(); it != a.m_rowsByKey.cend(); ++it) {
        const auto bit = b.m_rowsByKey.constFind(it.key());
        if (bit == b.m_rowsByKey.constEnd()) return false;
        const AiDisciplineRegisterRow& ra = it.value();
        const AiDisciplineRegisterRow& rb = bit.value();
        if (ra.ifcGlobalId != rb.ifcGlobalId
            || ra.dwgRegionHandle != rb.dwgRegionHandle
            || ra.xlsxCellRef != rb.xlsxCellRef
            || ra.discipline != rb.discipline
            || std::fabs(ra.measuredQuantity - rb.measuredQuantity) > 1e-9
            || std::fabs(ra.specQuantity - rb.specQuantity) > 1e-9
            || ra.quantityOk != rb.quantityOk
            || ra.calcOk != rb.calcOk
            || std::fabs(ra.calcPrimaryOutput - rb.calcPrimaryOutput) > 1e-9
            || ra.status != rb.status
            || ra.issueCodes != rb.issueCodes) {
            return false;
        }
    }
    return true;
}

QJsonObject AiIncrementalDisciplineRegister::toJson() const
{
    QJsonArray arr;
    for (auto it = m_rowsByKey.cbegin(); it != m_rowsByKey.cend(); ++it) {
        arr.append(it->toJson());
    }
    return QJsonObject{
        {QStringLiteral("row_count"), m_rowsByKey.size()},
        {QStringLiteral("rows"), arr}
    };
}
