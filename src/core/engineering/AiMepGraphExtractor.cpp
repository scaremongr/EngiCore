#include "engineering/AiMepGraphExtractor.h"

#include <QHash>
#include <QJsonArray>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace
{

double dist2d(const AiVec3d& a, const AiVec3d& b)
{
    return std::hypot(a.x - b.x, a.y - b.y);
}

double pointToSegDist2d(const AiVec3d& p, const AiVec3d& a, const AiVec3d& b, double* tOut = nullptr)
{
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 1e-18) {
        if (tOut) *tOut = 0.0;
        return dist2d(p, a);
    }
    double t = ((p.x - a.x) * dx + (p.y - a.y) * dy) / len2;
    t = std::max(0.0, std::min(1.0, t));
    if (tOut) *tOut = t;
    const double projX = a.x + t * dx;
    const double projY = a.y + t * dy;
    return std::hypot(p.x - projX, p.y - projY);
}

bool strictSegmentIntersection2d(const AiVec3d& a1, const AiVec3d& a2,
                                 const AiVec3d& b1, const AiVec3d& b2,
                                 AiVec3d* interOut)
{
    const double dxa = a2.x - a1.x;
    const double dya = a2.y - a1.y;
    const double dxb = b2.x - b1.x;
    const double dyb = b2.y - b1.y;
    const double denom = dxa * dyb - dya * dxb;
    if (std::fabs(denom) <= 1e-12) {
        return false;
    }
    const double dx = b1.x - a1.x;
    const double dy = b1.y - a1.y;
    const double t = (dx * dyb - dy * dxb) / denom;
    const double u = (dx * dya - dy * dxa) / denom;
    constexpr double kEps = 1e-4;
    if (t > kEps && t < 1.0 - kEps && u > kEps && u < 1.0 - kEps) {
        if (interOut) {
            interOut->x = a1.x + t * dxa;
            interOut->y = a1.y + t * dya;
            interOut->z = 0.5 * ((a1.z + t * (a2.z - a1.z)) + (b1.z + u * (b2.z - b1.z)));
        }
        return true;
    }
    return false;
}

double roundFixed(double val, int decimals)
{
    const double p = std::pow(10.0, std::max(0, decimals));
    return std::round(val * p) / p;
}

struct LogicalEdge
{
    QString logicalSegId;
    QStringList sourceSegIds;
    QStringList sheetHandles;
    QString layer;
    AiVec3d startM;
    AiVec3d endM;
    double lengthM = 0.0;
};

} // namespace

double AiMepSourceSegment::lengthMeters() const
{
    return std::hypot(endM.x - startM.x, endM.y - startM.y);
}

QJsonObject AiMepSourceSegment::toJson() const
{
    return QJsonObject{
        {QStringLiteral("segment_id"), segmentId},
        {QStringLiteral("sheet_handle"), sheetHandle},
        {QStringLiteral("layer"), layer},
        {QStringLiteral("length_m"), lengthMeters()},
        {QStringLiteral("diameter_or_section"), diameterOrSection},
        {QStringLiteral("is_double_line_pair"), isDoubleLinePair},
        {QStringLiteral("double_line_pair_id"), doubleLinePairId}
    };
}

QString aiMepConnectorKindToString(AiMepConnectorKind kind)
{
    switch (kind) {
    case AiMepConnectorKind::Tee:
        return QStringLiteral("tee");
    case AiMepConnectorKind::CrossFitting:
        return QStringLiteral("cross_fitting");
    case AiMepConnectorKind::Transition:
        return QStringLiteral("transition");
    case AiMepConnectorKind::Elbow:
        return QStringLiteral("elbow");
    case AiMepConnectorKind::EquipmentPort:
        return QStringLiteral("equipment_port");
    }
    return QStringLiteral("unknown");
}

QJsonObject AiMepExplicitConnector::toJson() const
{
    return QJsonObject{
        {QStringLiteral("connector_id"), connectorId},
        {QStringLiteral("sheet_handle"), sheetHandle},
        {QStringLiteral("kind"), aiMepConnectorKindToString(kind)},
        {QStringLiteral("position_m"), QJsonObject{{QStringLiteral("x"), positionM.x}, {QStringLiteral("y"), positionM.y}, {QStringLiteral("z"), positionM.z}}},
        {QStringLiteral("layer"), layer}
    };
}

QJsonObject AiMepGraphNode::toJson() const
{
    return QJsonObject{
        {QStringLiteral("node_id"), nodeId},
        {QStringLiteral("position_m"), QJsonObject{{QStringLiteral("x"), positionM.x}, {QStringLiteral("y"), positionM.y}, {QStringLiteral("z"), positionM.z}}},
        {QStringLiteral("degree"), degree},
        {QStringLiteral("is_break_gap_end"), isBreakGapEnd},
        {QStringLiteral("connector_id"), connectorId},
        {QStringLiteral("attached_segment_ids"), QJsonArray::fromStringList(attachedSegmentIds)}
    };
}

QJsonObject AiMepGraphComponent::toJson() const
{
    return QJsonObject{
        {QStringLiteral("component_id"), componentId},
        {QStringLiteral("layer"), layer},
        {QStringLiteral("segment_ids"), QJsonArray::fromStringList(segmentIds)},
        {QStringLiteral("highlight_handles"), QJsonArray::fromStringList(highlightHandles)},
        {QStringLiteral("connector_ids"), QJsonArray::fromStringList(connectorIds)},
        {QStringLiteral("raw_source_length_m"), rawSourceLengthM},
        {QStringLiteral("design_adjusted_length_m"), designAdjustedLengthM},
        {QStringLiteral("rounded_design_length_m"), roundedDesignLengthM},
        {QStringLiteral("reserve_factor"), reserveFactor},
        {QStringLiteral("rounding_decimals"), roundingDecimals},
        {QStringLiteral("branch_count"), branchCount},
        {QStringLiteral("break_end_count"), breakEndCount},
        {QStringLiteral("crossing_without_connector_count"), crossingWithoutConnectorCount}
    };
}

const AiMepGraphComponent* AiMepGraphResult::findComponent(int componentId) const
{
    for (const AiMepGraphComponent& c : components) {
        if (c.componentId == componentId) return &c;
    }
    return nullptr;
}

QJsonObject AiMepGraphResult::toJson() const
{
    QJsonArray nArr, cArr;
    for (const AiMepGraphNode& n : nodes) nArr.append(n.toJson());
    for (const AiMepGraphComponent& c : components) cArr.append(c.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error_message"), errorMessage},
        {QStringLiteral("nodes"), nArr},
        {QStringLiteral("components"), cArr},
        {QStringLiteral("unlinked_crossing_count"), unlinkedCrossingCount},
        {QStringLiteral("collapsed_double_line_pairs"), collapsedDoubleLinePairs}
    };
}

AiMepGraphResult AiMepGraphExtractor::extract(const QList<AiMepSourceSegment>& segments,
                                                const QList<AiMepExplicitConnector>& connectors,
                                                const AiMepExtractOptions& options)
{
    AiMepGraphResult res;
    if (options.endpointSnapToleranceM < 0.0 || options.designReserveFactor < 1.0) {
        res.ok = false;
        res.errorMessage = QStringLiteral("Invalid extraction options: snap tolerance must be >= 0 and reserve factor >= 1.");
        return res;
    }

    // 1. Collapse double-line duct/pipe pairs into a single centerline edge while keeping all sheet handles
    QList<LogicalEdge> edges;
    QMap<QString, QList<AiMepSourceSegment>> doublePairs;
    for (const AiMepSourceSegment& seg : segments) {
        if (seg.lengthMeters() <= 1e-6) continue;
        if (seg.isDoubleLinePair && !seg.doubleLinePairId.trimmed().isEmpty()) {
            doublePairs[seg.doubleLinePairId.trimmed()].append(seg);
            continue;
        }
        LogicalEdge le;
        le.logicalSegId = seg.segmentId;
        le.sourceSegIds << seg.segmentId;
        if (!seg.sheetHandle.trimmed().isEmpty()) le.sheetHandles << seg.sheetHandle.trimmed();
        le.layer = seg.layer;
        le.startM = seg.startM;
        le.endM = seg.endM;
        le.lengthM = seg.lengthMeters();
        edges.append(le);
    }
    for (auto it = doublePairs.cbegin(); it != doublePairs.cend(); ++it) {
        const QList<AiMepSourceSegment>& pair = it.value();
        if (pair.size() >= 2) {
            const AiMepSourceSegment& s0 = pair.at(0);
            const AiMepSourceSegment& s1 = pair.at(1);
            const bool aligned = (dist2d(s0.startM, s1.startM) + dist2d(s0.endM, s1.endM))
                              <= (dist2d(s0.startM, s1.endM) + dist2d(s0.endM, s1.startM));
            const AiVec3d s1A = aligned ? s1.startM : s1.endM;
            const AiVec3d s1B = aligned ? s1.endM : s1.startM;
            LogicalEdge le;
            le.logicalSegId = s0.segmentId;
            for (const AiMepSourceSegment& s : pair) {
                le.sourceSegIds << s.segmentId;
                if (!s.sheetHandle.trimmed().isEmpty() && !le.sheetHandles.contains(s.sheetHandle.trimmed())) {
                    le.sheetHandles << s.sheetHandle.trimmed();
                }
            }
            le.layer = s0.layer;
            le.startM = {0.5 * (s0.startM.x + s1A.x), 0.5 * (s0.startM.y + s1A.y), 0.5 * (s0.startM.z + s1A.z)};
            le.endM = {0.5 * (s0.endM.x + s1B.x), 0.5 * (s0.endM.y + s1B.y), 0.5 * (s0.endM.z + s1B.z)};
            le.lengthM = dist2d(le.startM, le.endM);
            edges.append(le);
            res.collapsedDoubleLinePairs++;
        } else {
            for (const AiMepSourceSegment& s : pair) {
                LogicalEdge le{s.segmentId, {s.segmentId}, s.sheetHandle.isEmpty() ? QStringList{} : QStringList{s.sheetHandle},
                               s.layer, s.startM, s.endM, s.lengthMeters()};
                edges.append(le);
            }
        }
    }

    if (edges.isEmpty()) {
        res.ok = true;
        return res;
    }

    const int n = edges.size();
    std::vector<int> parent(n);
    std::iota(parent.begin(), parent.end(), 0);
    auto findRoot = [&](int x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };
    auto unite = [&](int a, int b) {
        const int ra = findRoot(a), rb = findRoot(b);
        if (ra != rb) parent[rb] = ra;
    };

    const double tol = options.endpointSnapToleranceM;
    QHash<int, QStringList> edgeConnectors;
    QHash<int, int> edgeUnlinkedCrossings;

    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            if (!edges[i].layer.trimmed().isEmpty() && !edges[j].layer.trimmed().isEmpty()
                && !edges[i].layer.trimmed().compare(edges[j].layer.trimmed(), Qt::CaseInsensitive) == 0) {
                continue;
            }
            const bool endpointsTouch =
                dist2d(edges[i].startM, edges[j].startM) <= tol ||
                dist2d(edges[i].startM, edges[j].endM) <= tol ||
                dist2d(edges[i].endM, edges[j].startM) <= tol ||
                dist2d(edges[i].endM, edges[j].endM) <= tol ||
                pointToSegDist2d(edges[i].startM, edges[j].startM, edges[j].endM) <= tol ||
                pointToSegDist2d(edges[i].endM, edges[j].startM, edges[j].endM) <= tol ||
                pointToSegDist2d(edges[j].startM, edges[i].startM, edges[i].endM) <= tol ||
                pointToSegDist2d(edges[j].endM, edges[i].startM, edges[i].endM) <= tol;
            if (endpointsTouch) {
                unite(i, j);
                continue;
            }

            AiVec3d crossPt;
            if (strictSegmentIntersection2d(edges[i].startM, edges[i].endM, edges[j].startM, edges[j].endM, &crossPt)) {
                QString matchedConnId;
                QString matchedHandle;
                for (const AiMepExplicitConnector& c : connectors) {
                    if (!c.layer.trimmed().isEmpty() && !edges[i].layer.trimmed().isEmpty()
                        && c.layer.trimmed().compare(edges[i].layer.trimmed(), Qt::CaseInsensitive) != 0) {
                        continue;
                    }
                    if (dist2d(c.positionM, crossPt) <= tol) {
                        matchedConnId = c.connectorId;
                        matchedHandle = c.sheetHandle;
                        break;
                    }
                }
                if (!matchedConnId.isEmpty() || options.mergeCrossingWithoutConnector) {
                    unite(i, j);
                    if (!matchedConnId.isEmpty()) {
                        edgeConnectors[i].append(matchedConnId);
                        edgeConnectors[j].append(matchedConnId);
                    }
                    if (!matchedHandle.isEmpty()) {
                        edges[i].sheetHandles.append(matchedHandle);
                    }
                } else {
                    res.unlinkedCrossingCount++;
                    edgeUnlinkedCrossings[i]++;
                    edgeUnlinkedCrossings[j]++;
                }
            }
        }
    }

    // Group edges into deterministic components
    QMap<int, QList<int>> rootToEdges;
    for (int i = 0; i < n; ++i) {
        rootToEdges[findRoot(i)].append(i);
    }

    struct GroupOrder {
        QString firstSegId;
        QList<int> edgeIndices;
    };
    QList<GroupOrder> orderedGroups;
    for (auto it = rootToEdges.cbegin(); it != rootToEdges.cend(); ++it) {
        QStringList segIds;
        for (int idx : it.value()) segIds << edges[idx].logicalSegId;
        std::sort(segIds.begin(), segIds.end());
        orderedGroups.append(GroupOrder{segIds.first(), it.value()});
    }
    std::sort(orderedGroups.begin(), orderedGroups.end(), [](const GroupOrder& a, const GroupOrder& b) {
        return a.firstSegId < b.firstSegId;
    });

    // Snap nodes across all edges
    int nextNodeId = 1;
    auto addOrReuseNode = [&](const AiVec3d& p, const QString& segId) -> int {
        for (AiMepGraphNode& node : res.nodes) {
            if (dist2d(node.positionM, p) <= tol) {
                node.degree++;
                if (!node.attachedSegmentIds.contains(segId)) {
                    node.attachedSegmentIds.append(segId);
                }
                return node.nodeId;
            }
        }
        AiMepGraphNode node;
        node.nodeId = nextNodeId++;
        node.positionM = p;
        node.degree = 1;
        node.attachedSegmentIds.append(segId);
        for (const AiMepExplicitConnector& c : connectors) {
            if (dist2d(c.positionM, p) <= tol) {
                node.connectorId = c.connectorId;
                break;
            }
        }
        res.nodes.append(node);
        return node.nodeId;
    };

    int nextCompId = 1;
    for (const GroupOrder& g : orderedGroups) {
        AiMepGraphComponent comp;
        comp.componentId = nextCompId++;
        comp.layer = edges[g.edgeIndices.first()].layer;
        comp.reserveFactor = options.designReserveFactor;
        comp.roundingDecimals = options.lengthRoundingDecimals;

        QSet<int> compNodes;
        QSet<QString> compHandles;
        QSet<QString> compConns;

        for (int idx : g.edgeIndices) {
            const LogicalEdge& le = edges.at(idx);
            comp.segmentIds.append(le.sourceSegIds);
            comp.rawSourceLengthM += le.lengthM;
            for (const QString& h : le.sheetHandles) {
                if (!h.isEmpty()) compHandles.insert(h);
            }
            for (const QString& cid : edgeConnectors.value(idx)) {
                compConns.insert(cid);
            }
            comp.crossingWithoutConnectorCount += edgeUnlinkedCrossings.value(idx);
            compNodes.insert(addOrReuseNode(le.startM, le.logicalSegId));
            compNodes.insert(addOrReuseNode(le.endM, le.logicalSegId));
        }
        comp.nodeIds = compNodes.values();
        std::sort(comp.nodeIds.begin(), comp.nodeIds.end());
        comp.highlightHandles = compHandles.values();
        std::sort(comp.highlightHandles.begin(), comp.highlightHandles.end());
        comp.connectorIds = compConns.values();
        std::sort(comp.connectorIds.begin(), comp.connectorIds.end());
        comp.designAdjustedLengthM = comp.rawSourceLengthM * options.designReserveFactor;
        comp.roundedDesignLengthM = roundFixed(comp.designAdjustedLengthM, options.lengthRoundingDecimals);
        res.components.append(comp);
    }

    for (AiMepGraphNode& nObj : res.nodes) {
        if (nObj.degree == 1) {
            nObj.isBreakGapEnd = true;
        }
    }
    for (AiMepGraphComponent& c : res.components) {
        for (int nid : c.nodeIds) {
            const AiMepGraphNode& nd = res.nodes.at(nid - 1);
            if (nd.degree >= 3) c.branchCount++;
            if (nd.isBreakGapEnd) c.breakEndCount++;
        }
    }

    res.ok = true;
    return res;
}
