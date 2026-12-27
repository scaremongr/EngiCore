#ifndef AISYSTEMSOLVERS_H
#define AISYSTEMSOLVERS_H

#include "AiCore_global.h"
#include "engineering/AiCalcRegistry.h"

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>

/// Pure C++20 system-level engineering solvers registered into AiCalcRegistry:
///  - frame_beam_2d_3d_fea: 2D/3D direct stiffness FEA for beams, frames, trusses, and stepped shafts
///  - mechanical_tolerance_chain: linear tolerance chains (max-min & RSS 3-sigma) + ISO 286-1/2 (GOST 25346/25347)
///  - hydraulic_duct_network_solver: branched & looped pipe/duct networks (Hardy-Cross / balancing / pump point)
///  - electrical_distribution_tree: hierarchical power distribution tree (load/dU/Ik3/Ik1/selectivity + schematic_graph)
class AICORE_EXPORT AiSystemSolvers
{
public:
    static QList<AiCalcProcedureMeta> procedureCatalog();
    static QString resolveProcedureAlias(const QString& rawProcedureId);
    static bool handlesProcedure(const QString& canonicalProcedureId);

    static AiCalcResult execute(const QString& canonicalProcedureId,
                                const QJsonObject& inputs,
                                const AiCalcProfile& profile,
                                const QMap<QString, QString>& inputSources = {});

    static AiCalcResult solveFrameBeamFea(const QJsonObject& inputs,
                                          const AiCalcProfile& profile,
                                          const QMap<QString, QString>& inputSources = {});

    static AiCalcResult solveMechanicalToleranceChain(const QJsonObject& inputs,
                                                      const AiCalcProfile& profile,
                                                      const QMap<QString, QString>& inputSources = {});

    static AiCalcResult solveHydraulicDuctNetwork(const QJsonObject& inputs,
                                                  const AiCalcProfile& profile,
                                                  const QMap<QString, QString>& inputSources = {});

    static AiCalcResult solveElectricalDistributionTree(const QJsonObject& inputs,
                                                        const AiCalcProfile& profile,
                                                        const QMap<QString, QString>& inputSources = {});
};

#endif // AISYSTEMSOLVERS_H
