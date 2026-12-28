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

AiVec3d minus(const AiVec3d& a, const AiVec3d& b)
{
    return AiVec3d{a.x - b.x, a.y - b.y, a.z - b.z};
}

double dot(const AiVec3d& a, const AiVec3d& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

AiVec3d along(const AiVec3d& a, const AiVec3d& direction, double t)
{
    return AiVec3d{a.x + t * direction.x, a.y + t * direction.y, a.z + t * direction.z};
}

double distance(const AiVec3d& a, const AiVec3d& b)
{
    const AiVec3d d = minus(a, b);
    return std::sqrt(dot(d, d));
}

double pointToSegment(const AiVec3d& p, const AiVec3d& a, const AiVec3d& b)
{
    const AiVec3d d = minus(b, a);
    const double len2 = dot(d, d);
    if (len2 <= 1e-18) {
        return distance(p, a);
    }
    const double t = std::max(0.0, std::min(1.0, dot(minus(p, a), d) / len2));
    return distance(p, along(a, d, t));
}

// Inner points of two segments that come closer than tol; lines that only cross in plan do not meet.
bool segmentsMeetInside(const AiVec3d& a1, const AiVec3d& a2, const AiVec3d& b1, const AiVec3d& b2, double tol, AiVec3d* where)
{
    const AiVec3d da = minus(a2, a1), db = minus(b2, b1), r = minus(a1, b1);
    const double aa = dot(da, da), bb = dot(db, db), ab = dot(da, db);
    const double denom = aa * bb - ab * ab;
    if (denom <= 1e-12 * aa * bb) {
        return false; // parallel
    }
    const double t = (ab * dot(db, r) - bb * dot(da, r)) / denom;
    const double u = (aa * dot(db, r) - ab * dot(da, r)) / denom;
    constexpr double kEps = 1e-4;
    if (t <= kEps || t >= 1.0 - kEps || u <= kEps || u >= 1.0 - kEps) {
        return false;
    }
    const AiVec3d pa = along(a1, da, t), pb = along(b1, db, u);
    *where = AiVec3d{0.5 * (pa.x + pb.x), 0.5 * (pa.y + pb.y), 0.5 * (pa.z + pb.z)};
    return distance(pa, pb) <= std::max(tol, 1e-6);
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
    return distance(startM, endM);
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
        {QStringLiteral("collapsed_double_line_pairs"), collapsedDoubleLinePairs},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)}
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
    int zeroLength = 0;
    for (const AiMepSourceSegment& seg : segments) {
        if (seg.lengthMeters() <= 1e-6) {
            ++zeroLength;
            continue;
        }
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
    if (zeroLength > 0) {
        res.warnings.append(QStringLiteral("Пропущено отрезков нулевой длины: %1.").arg(zeroLength));
    }
    for (auto it = doublePairs.cbegin(); it != doublePairs.cend(); ++it) {
        QList<AiMepSourceSegment> rest = it.value();
        while (!rest.isEmpty()) {
            const AiMepSourceSegment s0 = rest.takeFirst();
            // The other wall of the duct is the segment whose ends lie closest to the ends of this one.
            int partner = -1;
            bool aligned = true;
            double best = 0.0;
            for (int k = 0; k < rest.size(); ++k) {
                const double same = distance(s0.startM, rest.at(k).startM) + distance(s0.endM, rest.at(k).endM);
                const double opposite = distance(s0.startM, rest.at(k).endM) + distance(s0.endM, rest.at(k).startM);
                if (partner < 0 || std::min(same, opposite) < best) {
                    partner = k;
                    best = std::min(same, opposite);
                    aligned = same <= opposite;
                }
            }
            LogicalEdge le{s0.segmentId, {s0.segmentId}, s0.sheetHandle.trimmed().isEmpty() ? QStringList{} : QStringList{s0.sheetHandle.trimmed()},
                           s0.layer, s0.startM, s0.endM, s0.lengthMeters()};
            if (partner < 0) {
                res.warnings.append(QStringLiteral("У отрезка %1 двухлинейной трассы %2 нет второй стенки: длина взята по самому отрезку.").arg(s0.segmentId, it.key()));
                edges.append(le);
                continue;
            }
            const AiMepSourceSegment s1 = rest.takeAt(partner);
            const AiVec3d a = aligned ? s1.startM : s1.endM;
            const AiVec3d b = aligned ? s1.endM : s1.startM;
            if (std::fabs(s0.lengthMeters() - s1.lengthMeters()) > 0.1 * std::max(s0.lengthMeters(), s1.lengthMeters())) {
                res.warnings.append(QStringLiteral("Стенки %1 и %2 двухлинейной трассы %3 отличаются по длине больше чем на 10 %: осевая линия приблизительная.")
                                        .arg(s0.segmentId, s1.segmentId, it.key()));
            }
            le.sourceSegIds << s1.segmentId;
            if (!s1.sheetHandle.trimmed().isEmpty() && !le.sheetHandles.contains(s1.sheetHandle.trimmed())) {
                le.sheetHandles << s1.sheetHandle.trimmed();
            }
            le.startM = {0.5 * (s0.startM.x + a.x), 0.5 * (s0.startM.y + a.y), 0.5 * (s0.startM.z + a.z)};
            le.endM = {0.5 * (s0.endM.x + b.x), 0.5 * (s0.endM.y + b.y), 0.5 * (s0.endM.z + b.z)};
            le.lengthM = distance(le.startM, le.endM);
            edges.append(le);
            res.collapsedDoubleLinePairs++;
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
            const bool sameLine = (distance(edges[i].startM, edges[j].startM) <= 1e-4 && distance(edges[i].endM, edges[j].endM) <= 1e-4)
                               || (distance(edges[i].startM, edges[j].endM) <= 1e-4 && distance(edges[i].endM, edges[j].startM) <= 1e-4);
            if (sameLine) {
                res.warnings.append(QStringLiteral("Отрезки %1 и %2 совпадают: длина посчитана дважды.").arg(edges[i].logicalSegId, edges[j].logicalSegId));
            }
            const bool endpointsTouch =
                distance(edges[i].startM, edges[j].startM) <= tol ||
                distance(edges[i].startM, edges[j].endM) <= tol ||
                distance(edges[i].endM, edges[j].startM) <= tol ||
                distance(edges[i].endM, edges[j].endM) <= tol ||
                pointToSegment(edges[i].startM, edges[j].startM, edges[j].endM) <= tol ||
                pointToSegment(edges[i].endM, edges[j].startM, edges[j].endM) <= tol ||
                pointToSegment(edges[j].startM, edges[i].startM, edges[i].endM) <= tol ||
                pointToSegment(edges[j].endM, edges[i].startM, edges[i].endM) <= tol;
            if (endpointsTouch) {
                unite(i, j);
                continue;
            }

            AiVec3d crossPt;
            if (segmentsMeetInside(edges[i].startM, edges[i].endM, edges[j].startM, edges[j].endM, tol, &crossPt)) {
                QString matchedConnId;
                QString matchedHandle;
                for (const AiMepExplicitConnector& c : connectors) {
                    if (!c.layer.trimmed().isEmpty() && !edges[i].layer.trimmed().isEmpty()
                        && c.layer.trimmed().compare(edges[i].layer.trimmed(), Qt::CaseInsensitive) != 0) {
                        continue;
                    }
                    if (distance(c.positionM, crossPt) <= tol) {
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
    int firstNodeOfComponent = 0; // networks that only pass through the same point do not share a node
    auto addOrReuseNode = [&](const AiVec3d& p, const QString& segId) -> int {
        for (int k = firstNodeOfComponent; k < res.nodes.size(); ++k) {
            AiMepGraphNode& node = res.nodes[k];
            if (distance(node.positionM, p) <= tol) {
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
            if (distance(c.positionM, p) <= tol) {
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

        firstNodeOfComponent = static_cast<int>(res.nodes.size());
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
        // A branch that ends on the middle of another line is a tee: the line goes on in both directions.
        for (int k = firstNodeOfComponent; k < res.nodes.size(); ++k) {
            AiMepGraphNode& node = res.nodes[k];
            for (int idx : g.edgeIndices) {
                const LogicalEdge& le = edges.at(idx);
                if (!node.attachedSegmentIds.contains(le.logicalSegId) && pointToSegment(node.positionM, le.startM, le.endM) <= tol) {
                    node.degree += 2;
                    node.attachedSegmentIds.append(le.logicalSegId);
                }
            }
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
