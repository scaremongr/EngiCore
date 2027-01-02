#include "twin/AiAnnotationDeconflictor.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>

namespace {

constexpr double kTwoPi = 6.28318530717958647692;

AiRectMm boxForAnn(const AiAnnotationItem2d &a, const AiPoint2dMm &pt)
{
    const double w = a.estimatedWidthMm > 1.0 ? a.estimatedWidthMm : std::max(20.0, a.text.size() * a.textHeightPaperMm * 0.65);
    const double h = a.estimatedHeightMm > 1.0 ? a.estimatedHeightMm : std::max(10.0, a.textHeightPaperMm * 1.4);
    return AiRectMm{pt.xMm - 0.5 * w, pt.yMm - 0.5 * h, pt.xMm + 0.5 * w, pt.yMm + 0.5 * h};
}

double overlapArea(const AiRectMm &a, const AiRectMm &b, double pad = 0.0)
{
    const double ix = std::min(a.maxX + pad, b.maxX) - std::max(a.minX - pad, b.minX);
    const double iy = std::min(a.maxY + pad, b.maxY) - std::max(a.minY - pad, b.minY);
    return (ix > 0.0 && iy > 0.0) ? (ix * iy) : 0.0;
}

bool pointInsideRect(const AiPoint2dMm &p, const AiRectMm &r)
{
    return p.xMm >= r.minX - 1e-6 && p.xMm <= r.maxX + 1e-6 &&
           p.yMm >= r.minY - 1e-6 && p.yMm <= r.maxY + 1e-6;
}

AiPoint2dMm clampToConfinement(const AiAnnotationItem2d &a, const AiPoint2dMm &pt)
{
    if (!a.hasConfinement || !a.confinementBoundsMm.isValid() || a.useLeaderIfMoved) return pt;
    return AiPoint2dMm{
        std::max(a.confinementBoundsMm.minX, std::min(a.confinementBoundsMm.maxX, pt.xMm)),
        std::max(a.confinementBoundsMm.minY, std::min(a.confinementBoundsMm.maxY, pt.yMm))
    };
}

} // namespace

AiAnnotationDeconflictReport AiAnnotationDeconflictor::deconflictAnnotations(
    QList<AiAnnotationItem2d> &annotations,
    const QList<AiRectMm> &hardObstacles,
    double paddingMm,
    int maxIterations)
{
    AiAnnotationDeconflictReport rep;
    if (annotations.isEmpty()) return rep;

    const double pad = std::max(0.0, paddingMm);
    QList<AiRectMm> placed;
    placed.reserve(annotations.size());

    // First pass: greedy concentric-ring search minimizing obstacle + placed overlap.
    for (AiAnnotationItem2d &a : annotations) {
        if (a.hidden) continue;
        const AiPoint2dMm base = clampToConfinement(a, a.preferredPosMm);
        const double w = a.estimatedWidthMm > 1.0 ? a.estimatedWidthMm : std::max(20.0, a.text.size() * a.textHeightPaperMm * 0.65);
        const double h = a.estimatedHeightMm > 1.0 ? a.estimatedHeightMm : std::max(10.0, a.textHeightPaperMm * 1.4);
        a.estimatedWidthMm = w;
        a.estimatedHeightMm = h;

        auto penalty = [&](const AiPoint2dMm &pt) -> double {
            const AiRectMm b = boxForAnn(a, pt);
            double obsPen = 0.0;
            for (const AiRectMm &o : hardObstacles) obsPen += overlapArea(b, o, pad * 0.5);
            double lblPen = 0.0;
            for (const AiRectMm &p : placed) lblPen += overlapArea(b, p, pad);
            const double dist = std::hypot(pt.xMm - base.xMm, pt.yMm - base.yMm);
            return obsPen * 1.0e6 + lblPen * 2.0e6 + dist * 0.01;
        };

        AiPoint2dMm best = base;
        double bestPen = penalty(best);
        if (bestPen > 1.0) {
            const double stepR = std::max(h * 0.9 + pad, w * 0.35);
            for (int ring = 1; ring <= std::max(6, maxIterations); ++ring) {
                const double rad = stepR * static_cast<double>(ring);
                const int samples = 8 + ring * 4;
                for (int s = 0; s < samples; ++s) {
                    const double ang = (kTwoPi * s) / samples;
                    AiPoint2dMm cand{base.xMm + rad * std::cos(ang), base.yMm + rad * std::sin(ang)};
                    cand = clampToConfinement(a, cand);
                    const double p = penalty(cand);
                    if (p + 1e-3 < bestPen) {
                        bestPen = p;
                        best = cand;
                        if (p < 0.01 + rad * 0.02) break;
                    }
                }
                // Early exit once completely overlap-free
                const AiRectMm testBox = boxForAnn(a, best);
                bool clean = true;
                for (const AiRectMm &o : hardObstacles) if (overlapArea(testBox, o, pad * 0.5) > 0.01) { clean = false; break; }
                if (clean) {
                    for (const AiRectMm &p : placed) if (overlapArea(testBox, p, pad) > 0.01) { clean = false; break; }
                }
                if (clean) break;
            }
        }

        a.placedPosMm = best;
        const double disp = std::hypot(best.xMm - a.preferredPosMm.xMm, best.yMm - a.preferredPosMm.yMm);
        a.moved = (disp > 1.0);
        if (a.moved) ++rep.movedCount;
        if (a.moved && !a.useLeaderIfMoved && disp > std::max(w, h) * 0.85) {
            a.useLeaderIfMoved = true;
        }
        placed.append(boxForAnn(a, a.placedPosMm));
    }

    // Second pass: count remaining overlaps and mark collisionFree accurately.
    for (int i = 0; i < annotations.size(); ++i) {
        if (annotations[i].hidden) continue;
        const AiRectMm bi = boxForAnn(annotations[i], annotations[i].placedPosMm);
        bool ok = true;
        for (const AiRectMm &o : hardObstacles) {
            if (overlapArea(bi, o, 0.0) > 0.01) { ok = false; ++rep.remainingOverlaps; }
        }
        for (int j = i + 1; j < annotations.size(); ++j) {
            if (annotations[j].hidden) continue;
            const AiRectMm bj = boxForAnn(annotations[j], annotations[j].placedPosMm);
            if (overlapArea(bi, bj, 0.0) > 0.01) { ok = false; ++rep.remainingOverlaps; }
        }
        annotations[i].collisionFree = ok;
        Q_UNUSED(pointInsideRect);
    }
    return rep;
}

int AiAnnotationDeconflictor::deconflictLeaderShelves(
    QList<AiLayoutSpecialElement2d> &specialElements,
    double minGapMm)
{
    QList<int> leaderIdxs;
    for (int i = 0; i < specialElements.size(); ++i) {
        if (specialElements[i].kind == QLatin1String("pos_leader")) {
            leaderIdxs.append(i);
        }
    }
    if (leaderIdxs.size() <= 1) return 0;

    struct LeaderEntry {
        int idx = 0;
        double targetX = 0.0;
        double targetY = 0.0;
        double shelfX = 0.0;
        double shelfY = 0.0;
        double shelfLen = 75.0;
    };
    QList<LeaderEntry> entries;
    entries.reserve(leaderIdxs.size());
    double minShelfX = 1e18;
    for (int idx : leaderIdxs) {
        const QJsonObject &pr = specialElements[idx].props;
        const QJsonArray ta = pr.value(QStringLiteral("target")).toArray();
        const QJsonArray sa = pr.value(QStringLiteral("shelf")).toArray();
        LeaderEntry e;
        e.idx = idx;
        e.targetX = ta.size() >= 1 ? ta.at(0).toDouble() : 0.0;
        e.targetY = ta.size() >= 2 ? ta.at(1).toDouble() : 0.0;
        e.shelfX = sa.size() >= 1 ? sa.at(0).toDouble() : e.targetX;
        e.shelfY = sa.size() >= 2 ? sa.at(1).toDouble() : (e.targetY + 100.0);
        e.shelfLen = pr.value(QStringLiteral("shelf_length_mm")).toDouble(75.0);
        minShelfX = std::min(minShelfX, e.shelfX);
        entries.append(e);
    }

    // Sort monotonically by targetX so leader shafts never cross.
    std::sort(entries.begin(), entries.end(), [](const LeaderEntry &a, const LeaderEntry &b) {
        if (std::abs(a.targetX - b.targetX) > 1e-3) return a.targetX < b.targetX;
        return a.targetY < b.targetY;
    });

    int fixed = 0;
    double cursorX = minShelfX;
    QList<AiLayoutSpecialElement2d> reordered;
    reordered.reserve(entries.size());
    for (int i = 0; i < entries.size(); ++i) {
        LeaderEntry &e = entries[i];
        const double desiredX = (i == 0) ? minShelfX : std::max(e.targetX, cursorX);
        if (std::abs(desiredX - e.shelfX) > 0.5 || e.idx != leaderIdxs[i]) {
            ++fixed;
        }
        e.shelfX = desiredX;
        cursorX = e.shelfX + std::max(10.0, e.shelfLen) + std::max(2.0, minGapMm);

        AiLayoutSpecialElement2d sp = specialElements[e.idx];
        sp.props.insert(QStringLiteral("shelf"), QJsonArray{e.shelfX, e.shelfY});
        sp.boundsMm = AiRectMm{
            std::min(e.targetX, e.shelfX),
            std::min(e.targetY, e.shelfY),
            std::max(e.targetX, e.shelfX + e.shelfLen),
            std::max(e.targetY, e.shelfY) + 12.0
        };
        reordered.append(sp);
    }
    for (int i = 0; i < leaderIdxs.size(); ++i) {
        specialElements[leaderIdxs[i]] = reordered[i];
    }
    return fixed;
}
