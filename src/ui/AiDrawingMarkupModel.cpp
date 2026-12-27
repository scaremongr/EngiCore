#include "AiDrawingMarkupModel.h"
#include "AiDwgEngine.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QHash>
#include <QHashFunctions>
#include <QJsonArray>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <cmath>

namespace {

QRectF parseBoxArray(const QJsonArray &arr)
{
    if (arr.size() < 4) return {};
    const double x1 = arr.at(0).toDouble();
    const double y1 = arr.at(1).toDouble();
    const double x2 = arr.at(2).toDouble();
    const double y2 = arr.at(3).toDouble();
    return QRectF(qMin(x1, x2), qMin(y1, y2), std::abs(x2 - x1), std::abs(y2 - y1));
}

void parseMatrix6(const QJsonArray &arr, double out[6])
{
    out[0] = 1; out[1] = 0; out[2] = 0; out[3] = 1; out[4] = 0; out[5] = 0;
    if (arr.size() < 6) return;
    for (int i = 0; i < 6; ++i) out[i] = arr.at(i).toDouble();
}

QPointF applyMat(const double m[6], const QPointF &pt)
{
    return QPointF(m[0] * pt.x() + m[1] * pt.y() + m[4],
                   m[2] * pt.x() + m[3] * pt.y() + m[5]);
}

double rectAreaSafe(const QRectF &r)
{
    return qMax(1.0, r.width()) * qMax(1.0, r.height());
}

int entityTypePickBias(const QString &t)
{
    if (t == QLatin1String("TEXT") || t == QLatin1String("MTEXT") ||
        t == QLatin1String("DIMENSION") || t == QLatin1String("MLEADER"))
        return 0;
    if (t == QLatin1String("INSERT") || t == QLatin1String("TABLE"))
        return 1;
    if (t == QLatin1String("CIRCLE") || t == QLatin1String("ARC") ||
        t == QLatin1String("ELLIPSE") || t == QLatin1String("SPLINE"))
        return 2;
    if (t == QLatin1String("LINE") || t == QLatin1String("LWPOLYLINE") ||
        t == QLatin1String("POLYLINE2D"))
        return 3;
    return 4; // HATCH, SOLID, etc.
}

double distPointToRect(const QPointF &pt, const QRectF &r)
{
    const double dx = pt.x() < r.left() ? (r.left() - pt.x()) : (pt.x() > r.right() ? (pt.x() - r.right()) : 0.0);
    const double dy = pt.y() < r.top() ? (r.top() - pt.y()) : (pt.y() > r.bottom() ? (pt.y() - r.bottom()) : 0.0);
    return std::hypot(dx, dy);
}

bool isGiganticEnclosingFrame(const QRectF &entPx, const QRectF &selPx)
{
    // If the selection is strictly inside the entity's bounding box and the entity is
    // dramatically larger than the selection on both axes (e.g. sheet border or whole building wall),
    // avoid falsely capturing that background frame when user boxed a small detail inside it.
    if (selPx.width() < 4.0 && selPx.height() < 4.0) return false;
    const bool encloses = entPx.left() < selPx.left() - 8.0 && entPx.right() > selPx.right() + 8.0 &&
                          entPx.top() < selPx.top() - 8.0 && entPx.bottom() > selPx.bottom() + 8.0;
    if (!encloses) return false;
    return (entPx.width() > selPx.width() * 3.0) && (entPx.height() > selPx.height() * 3.0);
}

QString fmtNum(double v, double spanHint)
{
    const int dec = (spanHint < 25.0) ? 2 : (spanHint < 250.0 ? 1 : 0);
    QString s = QString::number(v, 'f', dec);
    if (dec > 0) {
        while (s.endsWith(QChar('0'))) s.chop(1);
        if (s.endsWith(QChar('.'))) s.chop(1);
    }
    if (s == QLatin1String("-0")) s = QStringLiteral("0");
    return s;
}

void drawArrowHeadPainter(QPainter &p, const QPointF &from, const QPointF &tip, double headLen, const QColor &fillCol)
{
    const QPointF d = tip - from;
    const double len = std::hypot(d.x(), d.y());
    if (len < 1e-3) return;
    const QPointF u(d.x() / len, d.y() / len);
    const QPointF n(-u.y(), u.x());
    const QPointF base = tip - u * headLen;
    const QPointF p1 = base + n * (headLen * 0.42);
    const QPointF p2 = base - n * (headLen * 0.42);
    QPolygonF tri;
    tri << tip << p1 << p2;
    p.save();
    p.setPen(Qt::NoPen);
    p.setBrush(fillCol);
    p.drawPolygon(tri);
    p.restore();
}

void drawNumberBadge(QPainter &p, const QPointF &center, int number, const QColor &bgColor, double radius, bool highlighted)
{
    p.save();
    if (highlighted) {
        p.setPen(Qt::NoPen);
        QColor halo = bgColor;
        halo.setAlpha(75);
        p.setBrush(halo);
        p.drawEllipse(center, radius * 1.48, radius * 1.48);
    }
    p.setPen(QPen(Qt::white, qMax(0.01, radius * 0.17)));
    p.setBrush(bgColor);
    p.drawEllipse(center, radius, radius);

    // Draw crisp vector text using local transform so tiny image-space radii at 100x zoom stay razor-sharp!
    constexpr double kBaseFontPx = 28.0;
    const double scale = (radius * 1.12) / kBaseFontPx;
    if (scale > 1e-6) {
        p.translate(center);
        p.scale(scale, scale);
        QFont f = p.font();
        f.setBold(true);
        f.setPixelSize(int(kBaseFontPx));
        p.setFont(f);
        p.setPen(Qt::white);
        const QRectF textBox(-kBaseFontPx * 1.2, -kBaseFontPx * 1.2, kBaseFontPx * 2.4, kBaseFontPx * 2.4);
        p.drawText(textBox, Qt::AlignCenter, QString::number(number));
    }
    p.restore();
}

void drawScaledPillText(QPainter &p,
                        const QPointF &topLeft,
                        const QString &text,
                        double targetTextHeightImg,
                        const QColor &borderColor,
                        const QColor &textColor,
                        double strokeW)
{
    if (text.isEmpty() || targetTextHeightImg <= 1e-6) return;
    constexpr double kBasePx = 24.0;
    const double s = targetTextHeightImg / kBasePx;
    p.save();
    p.translate(topLeft);
    p.scale(s, s);
    QFont f = p.font();
    f.setBold(true);
    f.setPixelSize(int(kBasePx));
    p.setFont(f);
    const QFontMetricsF fm(f);
    const QRectF tr = fm.boundingRect(text);
    const QRectF pill(0.0, 0.0, tr.width() + 22.0, tr.height() + 12.0);
    p.setPen(QPen(borderColor, qMax(1.0, strokeW / qMax(1e-6, s))));
    p.setBrush(QColor(255, 255, 255, 240));
    p.drawRoundedRect(pill, 7.0, 7.0);
    p.setPen(textColor);
    p.drawText(pill, Qt::AlignCenter, text);
    p.restore();
}

} // namespace

// ---------------------------------------------------------------------------
// AiDrawingSnapPoint
// ---------------------------------------------------------------------------

QString AiDrawingSnapPoint::kindCode() const
{
    switch (kind) {
    case Kind::Endpoint: return QStringLiteral("E");
    case Kind::Midpoint: return QStringLiteral("M");
    case Kind::Center:   return QStringLiteral("C");
    case Kind::Insert:   return QStringLiteral("I");
    }
    return QStringLiteral("E");
}

QString AiDrawingSnapPoint::kindNameRu() const
{
    switch (kind) {
    case Kind::Endpoint: return QStringLiteral("Кон.точка");
    case Kind::Midpoint: return QStringLiteral("Середина");
    case Kind::Center:   return QStringLiteral("Центр");
    case Kind::Insert:   return QStringLiteral("Вставка");
    }
    return QStringLiteral("Точка");
}

static AiDrawingSnapPoint::Kind parseSnapKind(const QString &code)
{
    const QString norm = code.trimmed().toUpper();
    if (norm == QLatin1String("M") || norm == QLatin1String("MIDPOINT")) return AiDrawingSnapPoint::Kind::Midpoint;
    if (norm == QLatin1String("C") || norm == QLatin1String("CENTER")) return AiDrawingSnapPoint::Kind::Center;
    if (norm == QLatin1String("I") || norm == QLatin1String("INSERT")) return AiDrawingSnapPoint::Kind::Insert;
    return AiDrawingSnapPoint::Kind::Endpoint;
}

static QString normalizeSnapSpace(const QString &rawSpace, bool sceneIsPaperSpace)
{
    const QString s = rawSpace.trimmed().toUpper();
    if (s == QLatin1String("P") || s == QLatin1String("M")) return s;
    return sceneIsPaperSpace ? QStringLiteral("P") : QStringLiteral("M");
}

static QString formatInsertPathArray(const QJsonArray &arr)
{
    QStringList parts;
    parts.reserve(arr.size());
    for (const QJsonValue &step : arr) {
        if (step.isObject()) {
            const QJsonObject so = step.toObject();
            const QString h = so.value(QStringLiteral("handle")).toString(so.value(QStringLiteral("h")).toString()).trimmed().toUpper();
            const int row = so.value(QStringLiteral("row")).toInt(0);
            const int col = so.value(QStringLiteral("col")).toInt(0);
            parts << QStringLiteral("%1[%2,%3]").arg(h).arg(row).arg(col);
        } else {
            parts << step.toString().trimmed();
        }
    }
    return parts.join(QLatin1Char('/'));
}

static void parseSnapMetadataObject(const QJsonObject &meta, AiDrawingSnapPoint &sp)
{
    if (sp.sourceRevision.isEmpty()) {
        sp.sourceRevision = meta.value(QStringLiteral("rev")).toString(
            meta.value(QStringLiteral("revision")).toString()).trimmed();
        if (sp.sourceRevision.isEmpty() && meta.value(QStringLiteral("document_ref")).isObject()) {
            const QJsonObject dref = meta.value(QStringLiteral("document_ref")).toObject();
            sp.sourceRevision = dref.value(QStringLiteral("revision")).toString(
                dref.value(QStringLiteral("sha256")).toString()).trimmed();
        }
    }
    if (sp.entityHandle.isEmpty()) {
        sp.entityHandle = meta.value(QStringLiteral("h")).toString(
            meta.value(QStringLiteral("handle")).toString(
                meta.value(QStringLiteral("entity_handle")).toString())).trimmed().toUpper();
    }
    if (sp.insertPath.isEmpty()) {
        const QJsonValue ipVal = meta.contains(QStringLiteral("insert_path"))
            ? meta.value(QStringLiteral("insert_path"))
            : meta.value(QStringLiteral("path"));
        if (ipVal.isArray()) {
            sp.insertPath = formatInsertPathArray(ipVal.toArray());
        } else {
            sp.insertPath = ipVal.toString().trimmed();
        }
    }
    if (sp.segmentIndex < 0) {
        if (meta.contains(QStringLiteral("seg"))) {
            sp.segmentIndex = meta.value(QStringLiteral("seg")).toInt(-1);
        } else if (meta.contains(QStringLiteral("segment_index"))) {
            sp.segmentIndex = meta.value(QStringLiteral("segment_index")).toInt(-1);
        }
    }
}

static bool parseSnapPointEntry(const QJsonValue &entryVal,
                                bool sceneIsPaperSpace,
                                double pxOriginX,
                                double pxOriginY,
                                double scaleX,
                                double scaleY,
                                AiDrawingSnapPoint &out)
{
    auto finitePoint = [](const QPointF &p) {
        return std::isfinite(p.x()) && std::isfinite(p.y());
    };

    if (entryVal.isArray()) {
        const QJsonArray sa = entryVal.toArray();
        if (sa.size() < 5) return false;
        const QPointF px(pxOriginX + sa.at(0).toDouble() * scaleX,
                         pxOriginY + sa.at(1).toDouble() * scaleY);
        const QPointF w(sa.at(2).toDouble(), sa.at(3).toDouble());
        if (!finitePoint(px) || !finitePoint(w)) return false;

        out.pixelPos = px;
        out.worldPos = w;
        out.kind = parseSnapKind(sa.at(4).toString());
        out.space = normalizeSnapSpace(sa.size() >= 6 ? sa.at(5).toString() : QString(), sceneIsPaperSpace);
        out.viewportHandle = sa.size() >= 7 ? sa.at(6).toString().trimmed() : QString();
        if (sa.size() >= 8 && sa.at(7).isObject()) {
            parseSnapMetadataObject(sa.at(7).toObject(), out);
        }
        return true;
    }

    if (entryVal.isObject()) {
        const QJsonObject so = entryVal.toObject();
        const QPointF px(pxOriginX + so.value(QStringLiteral("px_x")).toDouble() * scaleX,
                         pxOriginY + so.value(QStringLiteral("px_y")).toDouble() * scaleY);
        const QPointF w(so.value(QStringLiteral("x")).toDouble(so.value(QStringLiteral("world_x")).toDouble()),
                        so.value(QStringLiteral("y")).toDouble(so.value(QStringLiteral("world_y")).toDouble()));
        if (!finitePoint(px) || !finitePoint(w)) return false;

        out.pixelPos = px;
        out.worldPos = w;
        out.kind = parseSnapKind(so.value(QStringLiteral("kind")).toString());
        out.space = normalizeSnapSpace(so.value(QStringLiteral("space")).toString(), sceneIsPaperSpace);
        out.viewportHandle = so.value(QStringLiteral("viewport_handle")).toString(
            so.value(QStringLiteral("vp")).toString()).trimmed();
        parseSnapMetadataObject(so, out);
        return true;
    }

    return false;
}

// ---------------------------------------------------------------------------
// AiDrawingPickable
// ---------------------------------------------------------------------------

QString AiDrawingPickable::shortTitle() const
{
    QString base;
    if (!blockName.isEmpty()) {
        base = QStringLiteral("Блок «%1»").arg(blockName);
    } else if (!text.isEmpty() && (type == QLatin1String("TEXT") || type == QLatin1String("MTEXT") ||
                                   type == QLatin1String("DIMENSION") || type == QLatin1String("MLEADER"))) {
        QString t = text;
        if (t.size() > 36) t = t.left(33) + QStringLiteral("…");
        base = QStringLiteral("%1 «%2»").arg(type, t);
    } else {
        base = type;
    }
    if (!xrefName.isEmpty()) {
        base += QStringLiteral(" [XRef:%1]").arg(xrefName);
    }
    return QStringLiteral("%1 · #%2").arg(base, handle);
}

QString AiDrawingPickable::detailTooltip(const QString &unitsLabel) const
{
    QStringList parts;
    if (!blockName.isEmpty()) {
        parts << QStringLiteral("%1 «%2»").arg(type, blockName);
    } else {
        parts << type;
    }
    if (!layer.isEmpty()) parts << QStringLiteral("слой %1").arg(layer);
    parts << QStringLiteral("#%1").arg(handle);
    if (worldBounds.width() > 1e-4 || worldBounds.height() > 1e-4) {
        const double sp = qMax(worldBounds.width(), worldBounds.height());
        parts << QStringLiteral("%1×%2 %3")
                     .arg(fmtNum(worldBounds.width(), sp),
                          fmtNum(worldBounds.height(), sp),
                          unitsLabel);
    }
    QString line = parts.join(QStringLiteral(" · "));
    if (!text.isEmpty()) {
        QString t = text;
        if (t.size() > 64) t = t.left(61) + QStringLiteral("…");
        line += QStringLiteral("\n«%1»").arg(t);
    }
    if (!xrefName.isEmpty()) {
        line += QStringLiteral("\n(подложка XRef: %1 — только чтение)").arg(xrefName);
    }
    return line;
}

// ---------------------------------------------------------------------------
// AiDrawingViewportInfo
// ---------------------------------------------------------------------------

QPointF AiDrawingViewportInfo::mapPaperToModel(const QPointF &paperPt) const
{
    return applyMat(paperToModel, paperPt);
}

QRectF AiDrawingViewportInfo::mapPaperRectToModel(const QRectF &paperRect) const
{
    const QPointF c1 = mapPaperToModel(QPointF(paperRect.left(), paperRect.top()));
    const QPointF c2 = mapPaperToModel(QPointF(paperRect.right(), paperRect.top()));
    const QPointF c3 = mapPaperToModel(QPointF(paperRect.right(), paperRect.bottom()));
    const QPointF c4 = mapPaperToModel(QPointF(paperRect.left(), paperRect.bottom()));
    const double minX = qMin(qMin(c1.x(), c2.x()), qMin(c3.x(), c4.x()));
    const double maxX = qMax(qMax(c1.x(), c2.x()), qMax(c3.x(), c4.x()));
    const double minY = qMin(qMin(c1.y(), c2.y()), qMin(c3.y(), c4.y()));
    const double maxY = qMax(qMax(c1.y(), c2.y()), qMax(c3.y(), c4.y()));
    return QRectF(minX, minY, maxX - minX, maxY - minY);
}

QPointF AiDrawingViewportInfo::mapModelToPaper(const QPointF &modelPt) const
{
    return applyMat(modelToPaper, modelPt);
}

// ---------------------------------------------------------------------------
// AiDrawingScene
// ---------------------------------------------------------------------------

AiDrawingScene AiDrawingScene::fromJson(const QJsonObject &resultObj,
                                        const QString &srcFilePath,
                                        int srcPlotId,
                                        const QString &title)
{
    AiDrawingScene s;
    s.sourceFilePath = !srcFilePath.isEmpty()
        ? srcFilePath
        : resultObj.value(QStringLiteral("resolved_file_path")).toString();
    s.sourcePlotId = srcPlotId > 0 ? srcPlotId : resultObj.value(QStringLiteral("plot_id")).toInt(0);
    s.displayTitle = !title.isEmpty() ? title : resultObj.value(QStringLiteral("title")).toString();
    if (s.displayTitle.isEmpty() && !s.sourceFilePath.isEmpty()) {
        s.displayTitle = QFileInfo(s.sourceFilePath).fileName();
    }
    s.dwgVersion = resultObj.value(QStringLiteral("dwg_version")).toString();
    s.documentSha256 = resultObj.value(QStringLiteral("document_sha256")).toString();
    s.layoutName = resultObj.value(QStringLiteral("layout")).toString();
    s.isPaperSpace = resultObj.value(QStringLiteral("is_paper_space")).toBool(false);
    s.unitsCode = resultObj.value(QStringLiteral("units")).toString(QStringLiteral("mm"));
    s.unitsLabel = resultObj.value(QStringLiteral("units_label")).toString(QStringLiteral("мм"));
    s.hasProxies = resultObj.value(QStringLiteral("has_proxies")).toBool(false);
    s.proxyCount = resultObj.value(QStringLiteral("proxy_count")).toInt(0);

    s.imagePath = resultObj.value(QStringLiteral("image_path")).toString();
    s.imageWidth = resultObj.value(QStringLiteral("width")).toInt(0);
    s.imageHeight = resultObj.value(QStringLiteral("height")).toInt(0);
    s.entitiesDrawn = resultObj.value(QStringLiteral("entities_drawn")).toInt(0);

    const QJsonObject tr = resultObj.value(QStringLiteral("transform")).toObject();
    s.worldBounds = parseBoxArray(tr.value(QStringLiteral("world_bbox")).toArray());
    s.scale = tr.value(QStringLiteral("scale")).toDouble(1.0);
    if (s.scale <= 1e-12) s.scale = 1.0;
    s.offsetX = tr.value(QStringLiteral("offset_x")).toDouble(0.0);
    s.offsetY = tr.value(QStringLiteral("offset_y")).toDouble(0.0);
    s.marginPx = tr.value(QStringLiteral("margin_px")).toInt(24);
    s.unitsPerMm = tr.value(QStringLiteral("units_per_mm")).toDouble(1.0);
    if (s.unitsPerMm <= 1e-6) s.unitsPerMm = 1.0;
    s.boundsTrimmed = tr.value(QStringLiteral("bounds_trimmed")).toBool(false);
    s.trimmedOutliersCount = tr.value(QStringLiteral("trimmed_outliers_count")).toInt(0);

    s.pickablesTotal = resultObj.value(QStringLiteral("pickables_total")).toInt(0);
    s.pickablesTruncated = resultObj.value(QStringLiteral("pickables_truncated")).toBool(false);

    for (const QJsonValue &lv : resultObj.value(QStringLiteral("available_layouts")).toArray()) {
        const QJsonObject lo = lv.toObject();
        s.availableLayouts.append(AiDrawingLayoutInfo{
            lo.value(QStringLiteral("name")).toString(),
            lo.value(QStringLiteral("is_paper_space")).toBool(false),
            lo.value(QStringLiteral("entity_count")).toInt(0)
        });
    }

    for (const QJsonValue &lyv : resultObj.value(QStringLiteral("layers")).toArray()) {
        const QJsonObject lyo = lyv.toObject();
        s.layers.append(AiDrawingLayerInfo{
            lyo.value(QStringLiteral("name")).toString(),
            lyo.value(QStringLiteral("color")).toString(QStringLiteral("#181B21")),
            lyo.value(QStringLiteral("count")).toInt(0)
        });
    }

    for (const QJsonValue &vv : resultObj.value(QStringLiteral("viewports")).toArray()) {
        const QJsonObject vo = vv.toObject();
        AiDrawingViewportInfo vp;
        vp.handle = vo.value(QStringLiteral("handle")).toString();
        vp.scaleLabel = vo.value(QStringLiteral("scale_label")).toString(QStringLiteral("1:1"));
        vp.modelToPaperScale = vo.value(QStringLiteral("model_to_paper_scale")).toDouble(1.0);
        vp.paperBounds = parseBoxArray(vo.value(QStringLiteral("paper_bbox")).toArray());
        vp.pixelBounds = parseBoxArray(vo.value(QStringLiteral("pixel_bbox")).toArray());
        vp.modelBounds = parseBoxArray(vo.value(QStringLiteral("model_bbox")).toArray());
        parseMatrix6(vo.value(QStringLiteral("model_to_paper")).toArray(), vp.modelToPaper);
        parseMatrix6(vo.value(QStringLiteral("paper_to_model")).toArray(), vp.paperToModel);
        s.viewports.append(vp);
    }

    const QJsonArray pArr = resultObj.value(QStringLiteral("pickables")).toArray();
    s.pickables.reserve(pArr.size());
    for (const QJsonValue &pv : pArr) {
        const QJsonObject po = pv.toObject();
        AiDrawingPickable pk;
        pk.handle = po.value(QStringLiteral("h")).toString();
        pk.type = po.value(QStringLiteral("t")).toString();
        pk.layer = po.value(QStringLiteral("l")).toString();
        pk.blockName = po.value(QStringLiteral("b")).toString();
        pk.text = po.value(QStringLiteral("txt")).toString();
        pk.space = po.value(QStringLiteral("sp")).toString(s.isPaperSpace ? QStringLiteral("P") : QStringLiteral("M"));
        pk.viewportHandle = po.value(QStringLiteral("vp")).toString();
        pk.xrefName = po.value(QStringLiteral("xr")).toString();
        pk.worldBounds = parseBoxArray(po.value(QStringLiteral("wb")).toArray());
        pk.pixelBounds = parseBoxArray(po.value(QStringLiteral("px")).toArray());
        s.pickables.append(pk);
    }

    const QJsonArray spArr = resultObj.value(QStringLiteral("snap_points")).toArray();
    s.snapPointsTotal = resultObj.value(QStringLiteral("snap_points_total")).toInt(spArr.size());
    s.snapPointsTruncated = resultObj.value(QStringLiteral("snap_points_truncated")).toBool(
        resultObj.value(QStringLiteral("osnap_incomplete")).toBool(false));
    s.snapIncompletenessReason = resultObj.value(QStringLiteral("snap_incompleteness_reason")).toString(
        resultObj.value(QStringLiteral("osnap_incomplete_reason")).toString());

    s.snapPoints.reserve(spArr.size());
    for (const QJsonValue &sv : spArr) {
        AiDrawingSnapPoint sp;
        if (parseSnapPointEntry(sv, s.isPaperSpace, 0.0, 0.0, 1.0, 1.0, sp)) {
            s.snapPoints.append(sp);
        }
    }

    s.valid = !s.imagePath.isEmpty() && s.imageWidth > 0 && s.imageHeight > 0 && s.scale > 0.0;
    return s;
}

QPointF AiDrawingScene::pixelToCanvasWorld(const QPointF &px) const
{
    const double wx = worldBounds.left() + (px.x() - offsetX) / scale;
    const double wy = worldBounds.bottom() - (px.y() - offsetY) / scale;
    return QPointF(wx, wy);
}

QPointF AiDrawingScene::canvasWorldToPixel(const QPointF &w) const
{
    const double sx = offsetX + (w.x() - worldBounds.left()) * scale;
    const double sy = offsetY + (worldBounds.bottom() - w.y()) * scale;
    return QPointF(sx, sy);
}

QRectF AiDrawingScene::pixelRectToCanvasWorld(const QRectF &pxRect) const
{
    const QRectF nr = pxRect.normalized();
    const QPointF tl = pixelToCanvasWorld(nr.topLeft());
    const QPointF br = pixelToCanvasWorld(nr.bottomRight());
    const double minX = qMin(tl.x(), br.x());
    const double maxX = qMax(tl.x(), br.x());
    const double minY = qMin(tl.y(), br.y());
    const double maxY = qMax(tl.y(), br.y());
    return QRectF(minX, minY, maxX - minX, maxY - minY);
}

int AiDrawingScene::findViewportAtPixel(const QPointF &px) const
{
    if (!isPaperSpace || viewports.isEmpty()) return -1;
    // If nested/overlapping viewports exist, pick the smallest viewport containing `px`.
    int best = -1;
    double bestArea = 1e30;
    for (int i = 0; i < viewports.size(); ++i) {
        if (viewports.at(i).pixelBounds.contains(px)) {
            const double a = rectAreaSafe(viewports.at(i).pixelBounds);
            if (a < bestArea) {
                bestArea = a;
                best = i;
            }
        }
    }
    return best;
}

bool AiDrawingScene::mapPixelPointToNativeWorld(const QPointF &px,
                                                QPointF &worldOut,
                                                QString &spaceOut,
                                                QString &vpHandleOut,
                                                QString &vpScaleOut) const
{
    if (!valid) return false;
    const QPointF canvasW = pixelToCanvasWorld(px);
    if (isPaperSpace) {
        const int vpIdx = findViewportAtPixel(px);
        if (vpIdx >= 0) {
            const auto &vp = viewports.at(vpIdx);
            worldOut = vp.mapPaperToModel(canvasW);
            spaceOut = QStringLiteral("M");
            vpHandleOut = vp.handle;
            vpScaleOut = vp.scaleLabel;
            return true;
        }
        worldOut = canvasW;
        spaceOut = QStringLiteral("P");
        vpHandleOut.clear();
        vpScaleOut.clear();
        return true;
    }
    worldOut = canvasW;
    spaceOut = QStringLiteral("M");
    vpHandleOut.clear();
    vpScaleOut.clear();
    return true;
}

bool AiDrawingScene::mapPixelRectToNativeWorld(const QRectF &pxRect,
                                               QRectF &worldOut,
                                               QString &spaceOut,
                                               QString &vpHandleOut,
                                               QString &vpScaleOut) const
{
    if (!valid) return false;
    const QRectF nr = pxRect.normalized();
    const QRectF canvasW = pixelRectToCanvasWorld(nr);
    if (isPaperSpace && !viewports.isEmpty()) {
        // Check if center lies inside a viewport AND at least 50% of selection overlaps that viewport
        const int vpIdx = findViewportAtPixel(nr.center());
        if (vpIdx >= 0) {
            const auto &vp = viewports.at(vpIdx);
            const QRectF inter = nr.intersected(vp.pixelBounds);
            const double ratio = rectAreaSafe(inter) / rectAreaSafe(nr);
            if (ratio >= 0.45 || (nr.width() < 4.0 && nr.height() < 4.0)) {
                const QRectF clippedCanvas = pixelRectToCanvasWorld(inter.isEmpty() ? nr : inter);
                worldOut = vp.mapPaperRectToModel(clippedCanvas);
                spaceOut = QStringLiteral("M");
                vpHandleOut = vp.handle;
                vpScaleOut = vp.scaleLabel;
                return true;
            }
        }
        worldOut = canvasW;
        spaceOut = QStringLiteral("P");
        vpHandleOut.clear();
        vpScaleOut.clear();
        return true;
    }
    worldOut = canvasW;
    spaceOut = QStringLiteral("M");
    vpHandleOut.clear();
    vpScaleOut.clear();
    return true;
}

bool AiDrawingScene::mapPixelPolygonToNativeWorld(const QPolygonF &pxPoly,
                                                  QPolygonF &worldPolyOut,
                                                  QRectF &worldBoundsOut,
                                                  double &areaOut,
                                                  double &perimeterOut,
                                                  QString &spaceOut,
                                                  QString &vpHandleOut,
                                                  QString &vpScaleOut) const
{
    worldPolyOut.clear();
    worldBoundsOut = QRectF();
    areaOut = 0.0;
    perimeterOut = 0.0;
    if (!valid || pxPoly.size() < 2) return false;

    int primaryVp = -1;
    if (isPaperSpace && !viewports.isEmpty()) {
        QHash<int, int> vpVotes;
        int bestVote = 0;
        for (const QPointF &pt : pxPoly) {
            const int vi = findViewportAtPixel(pt);
            if (vi >= 0) {
                const int cnt = vpVotes.value(vi, 0) + 1;
                vpVotes.insert(vi, cnt);
                if (cnt > bestVote) {
                    bestVote = cnt;
                    primaryVp = vi;
                }
            }
        }
        if (bestVote * 2 < pxPoly.size()) {
            const QRectF br = pxPoly.boundingRect().normalized();
            const int centerVp = findViewportAtPixel(br.center());
            if (centerVp >= 0) {
                const QRectF inter = br.intersected(viewports.at(centerVp).pixelBounds);
                if (rectAreaSafe(inter) / rectAreaSafe(br) >= 0.45) {
                    primaryVp = centerVp;
                } else {
                    primaryVp = -1;
                }
            } else {
                primaryVp = -1;
            }
        }
    }

    worldPolyOut.reserve(pxPoly.size());
    double minX = 1e30, maxX = -1e30, minY = 1e30, maxY = -1e30;
    if (primaryVp >= 0) {
        const auto &vp = viewports.at(primaryVp);
        for (const QPointF &pt : pxPoly) {
            const QPointF wp = vp.mapPaperToModel(pixelToCanvasWorld(pt));
            worldPolyOut.append(wp);
            if (wp.x() < minX) minX = wp.x();
            if (wp.x() > maxX) maxX = wp.x();
            if (wp.y() < minY) minY = wp.y();
            if (wp.y() > maxY) maxY = wp.y();
        }
        spaceOut = QStringLiteral("M");
        vpHandleOut = vp.handle;
        vpScaleOut = vp.scaleLabel;
    } else {
        for (const QPointF &pt : pxPoly) {
            const QPointF wp = pixelToCanvasWorld(pt);
            worldPolyOut.append(wp);
            if (wp.x() < minX) minX = wp.x();
            if (wp.x() > maxX) maxX = wp.x();
            if (wp.y() < minY) minY = wp.y();
            if (wp.y() > maxY) maxY = wp.y();
        }
        spaceOut = isPaperSpace ? QStringLiteral("P") : QStringLiteral("M");
        vpHandleOut.clear();
        vpScaleOut.clear();
    }

    worldBoundsOut = QRectF(minX, minY, qMax(0.0, maxX - minX), qMax(0.0, maxY - minY));

    const int n = worldPolyOut.size();
    if (n >= 2) {
        double perim = 0.0;
        double shoelace2 = 0.0;
        const int edgeCount = (n >= 3) ? n : (n - 1);
        for (int i = 0; i < edgeCount; ++i) {
            const QPointF &a = worldPolyOut.at(i);
            const QPointF &b = worldPolyOut.at((i + 1) % n);
            perim += std::hypot(b.x() - a.x(), b.y() - a.y());
            if (n >= 3) {
                shoelace2 += (a.x() * b.y() - b.x() * a.y());
            }
        }
        perimeterOut = perim;
        areaOut = (n >= 3) ? (std::abs(shoelace2) * 0.5) : 0.0;
    }
    return true;
}

bool AiDrawingScene::mapNativeModelPointToPixel(const QPointF &modelPt, QPointF &pxOut) const
{
    if (!valid) return false;
    if (!isPaperSpace || viewports.isEmpty()) {
        pxOut = canvasWorldToPixel(modelPt);
        return true;
    }

    int bestIdx = -1;
    double bestMetric = 1e30;
    for (int i = 0; i < viewports.size(); ++i) {
        const auto &vp = viewports.at(i);
        if (vp.modelBounds.isValid() && vp.modelBounds.contains(modelPt)) {
            const double area = rectAreaSafe(vp.modelBounds);
            if (area < bestMetric) {
                bestMetric = area;
                bestIdx = i;
            }
        }
    }
    if (bestIdx < 0) {
        for (int i = 0; i < viewports.size(); ++i) {
            const auto &vp = viewports.at(i);
            const double d = std::hypot(modelPt.x() - vp.modelBounds.center().x(),
                                        modelPt.y() - vp.modelBounds.center().y());
            if (d < bestMetric) {
                bestMetric = d;
                bestIdx = i;
            }
        }
    }
    if (bestIdx < 0) {
        pxOut = canvasWorldToPixel(modelPt);
        return true;
    }
    pxOut = canvasWorldToPixel(viewports.at(bestIdx).mapModelToPaper(modelPt));
    return true;
}

bool AiDrawingScene::mapNativeModelRectToPixel(const QRectF &modelRect, QRectF &pxOut) const
{
    if (!valid || modelRect.isNull()) return false;
    const QRectF nr = modelRect.normalized();
    const QPointF corners[4] = {
        nr.topLeft(), nr.topRight(), nr.bottomRight(), nr.bottomLeft()
    };

    int forcedVpIdx = -1;
    if (isPaperSpace && !viewports.isEmpty()) {
        const QPointF centerPt = nr.center();
        double bestMetric = 1e30;
        for (int i = 0; i < viewports.size(); ++i) {
            const auto &vp = viewports.at(i);
            if (vp.modelBounds.isValid() && vp.modelBounds.contains(centerPt)) {
                const double area = rectAreaSafe(vp.modelBounds);
                if (area < bestMetric) {
                    bestMetric = area;
                    forcedVpIdx = i;
                }
            }
        }
        if (forcedVpIdx < 0) {
            for (int i = 0; i < viewports.size(); ++i) {
                const auto &vp = viewports.at(i);
                const double d = std::hypot(centerPt.x() - vp.modelBounds.center().x(),
                                            centerPt.y() - vp.modelBounds.center().y());
                if (d < bestMetric) {
                    bestMetric = d;
                    forcedVpIdx = i;
                }
            }
        }
    }

    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    bool first = true;
    for (const QPointF &c : corners) {
        QPointF px;
        if (forcedVpIdx >= 0) {
            px = canvasWorldToPixel(viewports.at(forcedVpIdx).mapModelToPaper(c));
        } else if (!mapNativeModelPointToPixel(c, px)) {
            return false;
        }
        if (first) {
            minX = maxX = px.x();
            minY = maxY = px.y();
            first = false;
        } else {
            minX = qMin(minX, px.x());
            maxX = qMax(maxX, px.x());
            minY = qMin(minY, px.y());
            maxY = qMax(maxY, px.y());
        }
    }
    pxOut = QRectF(minX, minY, maxX - minX, maxY - minY);
    return true;
}

QString AiDrawingMeasurement::formattedSummary() const
{
    if (!valid) return QString();
    const QString u = unitsLabel.trimmed().isEmpty() ? QStringLiteral("мм") : unitsLabel.trimmed();
    QString mPart;
    if ((u == QStringLiteral("мм") || u.compare(QLatin1String("mm"), Qt::CaseInsensitive) == 0) &&
        distanceWorld >= 100.0) {
        mPart = QStringLiteral(" (%1 м)").arg(QString::number(distanceWorld / 1000.0, 'f', 3));
    }
    double ang = std::fmod(angleDeg, 360.0);
    if (ang < 0.0) ang += 360.0;
    if (ang >= 359.95 || ang < 0.05) ang = 0.0;
    return QStringLiteral("L = %1 %2%3, ΔX = %4, ΔY = %5, ∠%6°")
        .arg(fmtNum(distanceWorld, distanceWorld),
             u,
             mPart,
             fmtNum(dxWorld, distanceWorld),
             fmtNum(dyWorld, distanceWorld),
             QString::number(ang, 'f', 1));
}

QString AiDrawingDiffOverlay::summaryText() const
{
    if (!valid) return QString();
    if (identical || totalChanges <= 0) {
        return QStringLiteral("Идентичны");
    }
    const int modTotal = movedCount + modifiedCount;
    return QStringLiteral("+%1 добавлено, -%2 удалено, ~%3 изменено (зон: %4)")
        .arg(addedCount)
        .arg(deletedCount)
        .arg(modTotal)
        .arg(zones.size());
}

AiDrawingDiffOverlay AiDrawingDiffOverlay::fromDiffJson(const QJsonObject &diffResultObj,
                                                        const AiDrawingScene &scene,
                                                        const QString &baseFile,
                                                        const QString &compareFile)
{
    AiDrawingDiffOverlay ov;
    if (diffResultObj.isEmpty() ||
        (!diffResultObj.contains(QStringLiteral("identical")) &&
         !diffResultObj.contains(QStringLiteral("total_changes")))) {
        return ov;
    }

    ov.valid = true;
    ov.baseFilePath = baseFile.isEmpty()
        ? diffResultObj.value(QStringLiteral("file_old")).toString()
        : baseFile;
    ov.compareFilePath = compareFile.isEmpty()
        ? diffResultObj.value(QStringLiteral("file_new")).toString()
        : compareFile;
    ov.layoutName = diffResultObj.value(QStringLiteral("layout_new")).toString();
    if (ov.layoutName.isEmpty()) ov.layoutName = scene.layoutName;
    ov.diffImagePath = diffResultObj.value(QStringLiteral("diff_image_path")).toString();
    ov.identical = diffResultObj.contains(QStringLiteral("identical"))
        ? diffResultObj.value(QStringLiteral("identical")).toBool(false)
        : diffResultObj.value(QStringLiteral("total_changes")).toInt(1) == 0;
    ov.addedCount = diffResultObj.value(QStringLiteral("added_count")).toInt(0);
    ov.deletedCount = diffResultObj.value(QStringLiteral("deleted_count")).toInt(0);
    ov.movedCount = diffResultObj.value(QStringLiteral("moved_count")).toInt(0);
    ov.modifiedCount = diffResultObj.value(QStringLiteral("modified_geometry_count")).toInt(0) +
                       diffResultObj.value(QStringLiteral("modified_text_or_attr_count")).toInt(0) +
                       diffResultObj.value(QStringLiteral("modified_layer_count")).toInt(0);
    ov.totalChanges = diffResultObj.value(QStringLiteral("total_changes")).toInt(0);

    const QJsonArray zArr = diffResultObj.value(QStringLiteral("change_zones")).toArray();
    for (const QJsonValue &zv : zArr) {
        const QJsonObject zo = zv.toObject();
        AiDrawingDiffZone z;
        z.zoneId = zo.value(QStringLiteral("zone_id")).toInt(ov.zones.size() + 1);
        z.addedCount = zo.value(QStringLiteral("added")).toInt(0);
        z.deletedCount = zo.value(QStringLiteral("deleted")).toInt(0);
        z.modifiedCount = zo.value(QStringLiteral("modified")).toInt(0);
        z.summary = zo.value(QStringLiteral("summary")).toString();
        const QJsonArray bboxArr = zo.value(QStringLiteral("bbox")).toArray();
        if (bboxArr.size() >= 4) {
            z.worldBounds = parseBoxArray(bboxArr);
            scene.mapNativeModelRectToPixel(z.worldBounds, z.pixelBounds);
        }
        const QJsonArray detArr = zo.value(QStringLiteral("sample_details")).toArray();
        for (const QJsonValue &dv : detArr) {
            const QString ds = dv.toString().trimmed();
            if (!ds.isEmpty()) z.sampleDetails.append(ds);
        }
        ov.zones.append(z);
    }

    return ov;
}

// ---------------------------------------------------------------------------
// Uniform 64x64 Spatial Grid for O(1)-amortized hover & box picking on 24k+ CAD entities
// ---------------------------------------------------------------------------
struct AiDrawingPickableGrid {
    static constexpr int kDim = 64;
    int indexedCount = 0;
    int imgW = 0;
    int imgH = 0;
    double invCellW = 1.0;
    double invCellH = 1.0;
    QVector<QVector<int>> cells;
    QVector<int> oversized;
    mutable QVector<quint32> seenStamp;
    mutable quint32 curStamp = 0;

    void build(const QList<AiDrawingPickable> &pickables, int width, int height)
    {
        indexedCount = pickables.size();
        imgW = qMax(1, width);
        imgH = qMax(1, height);
        invCellW = double(kDim) / double(imgW);
        invCellH = double(kDim) / double(imgH);
        cells.clear();
        cells.resize(kDim * kDim);
        oversized.clear();
        seenStamp.fill(0, indexedCount);
        curStamp = 0;

        for (int i = 0; i < indexedCount; ++i) {
            const QRectF r = pickables.at(i).pixelBounds.normalized();
            const int x0 = qBound(0, int(std::floor(r.left() * invCellW)), kDim - 1);
            const int x1 = qBound(0, int(std::floor(r.right() * invCellW)), kDim - 1);
            const int y0 = qBound(0, int(std::floor(r.top() * invCellH)), kDim - 1);
            const int y1 = qBound(0, int(std::floor(r.bottom() * invCellH)), kDim - 1);
            const int spanCells = (x1 - x0 + 1) * (y1 - y0 + 1);
            if (spanCells > 36) {
                oversized.append(i);
            } else {
                for (int cy = y0; cy <= y1; ++cy) {
                    const int rowOff = cy * kDim;
                    for (int cx = x0; cx <= x1; ++cx) {
                        cells[rowOff + cx].append(i);
                    }
                }
            }
        }
    }

    template <typename Fn>
    void queryRect(const QRectF &queryPx, Fn &&visitor) const
    {
        if (indexedCount <= 0) return;
        if (++curStamp == 0) {
            seenStamp.fill(0);
            curStamp = 1;
        }
        const quint32 stamp = curStamp;

        const QRectF nr = queryPx.normalized();
        const int x0 = qBound(0, int(std::floor(nr.left() * invCellW)), kDim - 1);
        const int x1 = qBound(0, int(std::floor(nr.right() * invCellW)), kDim - 1);
        const int y0 = qBound(0, int(std::floor(nr.top() * invCellH)), kDim - 1);
        const int y1 = qBound(0, int(std::floor(nr.bottom() * invCellH)), kDim - 1);

        for (int cy = y0; cy <= y1; ++cy) {
            const int rowOff = cy * kDim;
            for (int cx = x0; cx <= x1; ++cx) {
                const auto &bucket = cells.at(rowOff + cx);
                for (int idx : bucket) {
                    if (seenStamp[idx] == stamp) continue;
                    seenStamp[idx] = stamp;
                    if (!visitor(idx)) return;
                }
            }
        }
        for (int idx : oversized) {
            if (seenStamp[idx] == stamp) continue;
            seenStamp[idx] = stamp;
            if (!visitor(idx)) return;
        }
    }
};

static const AiDrawingPickableGrid *ensureSceneSpatialGrid(const AiDrawingScene &scene)
{
    if (scene.pickables.size() < 96) return nullptr; // Tiny scenes don't need grid overhead
    const int effW = qMax(1, scene.imageWidth);
    const int effH = qMax(1, scene.imageHeight);
    if (!scene.spatialGrid ||
        scene.spatialGrid->indexedCount != scene.pickables.size() ||
        scene.spatialGrid->imgW != effW ||
        scene.spatialGrid->imgH != effH) {
        auto g = std::make_shared<AiDrawingPickableGrid>();
        g->build(scene.pickables, effW, effH);
        scene.spatialGrid = std::move(g);
    }
    return scene.spatialGrid.get();
}

int AiDrawingScene::hitTestPickableAtPixel(const QPointF &px, double tolerancePx) const
{
    if (pickables.isEmpty()) return -1;
    const double tol = qMax(2.0, tolerancePx);

    int bestIdx = -1;
    double bestScore = 1e30;
    const double bigDiagLimit = qMax(imageWidth, imageHeight) * 0.72;

    auto evalIdx = [&](int i) -> bool {
        const auto &pk = pickables.at(i);
        const QRectF &r = pk.pixelBounds;
        if (px.x() < r.left() - tol || px.x() > r.right() + tol ||
            px.y() < r.top() - tol || px.y() > r.bottom() + tol) {
            return true;
        }

        const double dist = distPointToRect(px, r);
        const double area = rectAreaSafe(r);
        const double diag = std::hypot(r.width(), r.height());
        const int bias = entityTypePickBias(pk.type);

        // Strongly prefer non-XRef entities over background XRefs, and smaller/closer entities
        // (e.g. a door block or text inside a big room polyline) over huge enclosing shapes.
        double score = std::log10(area + 10.0) * 18.0 + dist * 6.0 + bias * 5.0;
        if (pk.isXref()) score += 80.0;
        if (diag > bigDiagLimit) score += 60.0; // sheet border penalty

        if (score < bestScore) {
            bestScore = score;
            bestIdx = i;
        }
        return true;
    };

    if (const auto *grid = ensureSceneSpatialGrid(*this)) {
        grid->queryRect(QRectF(px.x() - tol, px.y() - tol, tol * 2.0, tol * 2.0), evalIdx);
    } else {
        for (int i = 0; i < pickables.size(); ++i) evalIdx(i);
    }
    return bestIdx;
}

QList<int> AiDrawingScene::findPickablesInPixelRect(const QRectF &pxRect) const
{
    QList<int> out;
    if (pickables.isEmpty()) return out;
    const QRectF sel = pxRect.normalized();
    if (sel.width() < 2.0 && sel.height() < 2.0) {
        const int hit = hitTestPickableAtPixel(sel.center(), 10.0);
        if (hit >= 0) out.append(hit);
        return out;
    }

    QList<QPair<double, int>> scored;
    auto evalIdx = [&](int i) -> bool {
        const auto &pk = pickables.at(i);
        const QRectF &r = pk.pixelBounds;
        if (!sel.intersects(r)) return true;
        if (isGiganticEnclosingFrame(r, sel)) return true;

        const QRectF inter = sel.intersected(r);
        const double overlapRatio = rectAreaSafe(inter) / rectAreaSafe(r);
        const bool centerInside = sel.contains(r.center());
        // Include if entity center is inside box OR >= 25% of entity overlaps box OR it's a thin line crossing the box
        const bool isThinLine = (r.width() < 4.0 || r.height() < 4.0);
        if (!centerInside && overlapRatio < 0.25 && !isThinLine) return true;

        double prio = (pk.isXref() ? 1000.0 : 0.0) + entityTypePickBias(pk.type) * 10.0 - overlapRatio * 5.0;
        scored.append(qMakePair(prio, i));
        return true;
    };

    if (const auto *grid = ensureSceneSpatialGrid(*this)) {
        grid->queryRect(sel, evalIdx);
    } else {
        for (int i = 0; i < pickables.size(); ++i) evalIdx(i);
    }

    std::sort(scored.begin(), scored.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    out.reserve(qMin(scored.size(), 80));
    for (int i = 0; i < scored.size() && i < 80; ++i) {
        out.append(scored.at(i).second);
    }
    return out;
}

int AiDrawingScene::countPickablesInPixelRect(const QRectF &pxRect) const
{
    if (pickables.isEmpty()) return 0;
    const QRectF sel = pxRect.normalized();
    if (sel.width() < 2.0 && sel.height() < 2.0) {
        return hitTestPickableAtPixel(sel.center(), 10.0) >= 0 ? 1 : 0;
    }

    int count = 0;
    auto evalIdx = [&](int i) -> bool {
        const QRectF &r = pickables.at(i).pixelBounds;
        if (!sel.intersects(r)) return true;
        if (isGiganticEnclosingFrame(r, sel)) return true;
        const bool centerInside = sel.contains(r.center());
        if (!centerInside) {
            const bool isThinLine = (r.width() < 4.0 || r.height() < 4.0);
            if (!isThinLine) {
                const QRectF inter = sel.intersected(r);
                if (rectAreaSafe(inter) < rectAreaSafe(r) * 0.25) return true;
            }
        }
        return (++count < 80);
    };

    if (const auto *grid = ensureSceneSpatialGrid(*this)) {
        grid->queryRect(sel, evalIdx);
    } else {
        for (int i = 0; i < pickables.size(); ++i) {
            if (!evalIdx(i)) break;
        }
    }
    return count;
}

QList<int> AiDrawingScene::findPickablesInPixelPolygon(const QPolygonF &pxPoly) const
{
    QList<int> out;
    if (pickables.isEmpty() || pxPoly.size() < 3) return out;
    const QRectF polyBox = pxPoly.boundingRect();

    QList<QPair<double, int>> scored;
    auto evalIdx = [&](int i) -> bool {
        const auto &pk = pickables.at(i);
        const QRectF &r = pk.pixelBounds;
        if (!polyBox.intersects(r)) return true;
        if (isGiganticEnclosingFrame(r, polyBox)) return true;

        const bool hitCenter = pxPoly.containsPoint(r.center(), Qt::OddEvenFill);
        int cornersInside = 0;
        if (pxPoly.containsPoint(r.topLeft(), Qt::OddEvenFill)) ++cornersInside;
        if (pxPoly.containsPoint(r.topRight(), Qt::OddEvenFill)) ++cornersInside;
        if (pxPoly.containsPoint(r.bottomRight(), Qt::OddEvenFill)) ++cornersInside;
        if (pxPoly.containsPoint(r.bottomLeft(), Qt::OddEvenFill)) ++cornersInside;

        if (!hitCenter && cornersInside == 0) {
            bool polyVertexInEnt = false;
            if (r.width() <= polyBox.width() * 1.5 && r.height() <= polyBox.height() * 1.5) {
                for (const QPointF &pt : pxPoly) {
                    if (r.contains(pt)) { polyVertexInEnt = true; break; }
                }
            }
            if (!polyVertexInEnt) return true;
        }

        double prio = (pk.isXref() ? 1000.0 : 0.0) + entityTypePickBias(pk.type) * 10.0 - (hitCenter ? 5.0 : 0.0) - cornersInside;
        scored.append(qMakePair(prio, i));
        return true;
    };

    if (const auto *grid = ensureSceneSpatialGrid(*this)) {
        grid->queryRect(polyBox, evalIdx);
    } else {
        for (int i = 0; i < pickables.size(); ++i) evalIdx(i);
    }

    std::sort(scored.begin(), scored.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    out.reserve(qMin(scored.size(), 80));
    for (int i = 0; i < scored.size() && i < 80; ++i) {
        out.append(scored.at(i).second);
    }
    return out;
}

QString AiDrawingScene::formatCoord(double v) const
{
    const double span = qMax(worldBounds.width(), worldBounds.height());
    return fmtNum(v, span);
}

int AiDrawingScene::mergeTilePickables(const QList<AiDrawingPickable> &tilePickables, int maxTotalPickables)
{
    if (tilePickables.isEmpty()) return 0;

    QHash<QString, int> existingIdx;
    existingIdx.reserve(pickables.size() + tilePickables.size());
    auto makeKey = [](const AiDrawingPickable &pk) {
        return pk.space + QChar('|') + pk.viewportHandle + QChar('|') + pk.xrefName + QChar('|') + pk.handle;
    };
    for (int i = 0; i < pickables.size(); ++i) {
        existingIdx.insert(makeKey(pickables.at(i)), i);
    }

    int added = 0;
    for (const auto &tp : tilePickables) {
        if (tp.handle.isEmpty()) continue;
        const QString key = makeKey(tp);
        auto it = existingIdx.constFind(key);
        if (it != existingIdx.constEnd()) {
            // Keep existing entry; refine its overview pixel rect if it had degenerate bounds
            auto &ex = pickables[it.value()];
            if (ex.pixelBounds.width() < 0.5 && tp.pixelBounds.width() > 0.5) ex.pixelBounds = tp.pixelBounds;
            continue;
        }
        if (pickables.size() >= maxTotalPickables) break;
        existingIdx.insert(key, pickables.size());
        pickables.append(tp);
        ++added;
    }
    if (added > 0) {
        spatialGrid.reset(); // Rebuild lazily on next hover/box query with newly merged pickables
    }
    return added;
}

// ---------------------------------------------------------------------------
// Uniform 64x64 Spatial Grid for O(1) CAD OSNAP lookup on 24k+ snap points
// ---------------------------------------------------------------------------
struct AiDrawingSnapGrid {
    static constexpr int kDim = 64;
    int indexedCount = 0;
    int imgW = 0;
    int imgH = 0;
    double invCellW = 1.0;
    double invCellH = 1.0;
    QVector<QVector<int>> cells;

    void build(const QList<AiDrawingSnapPoint> &pts, int width, int height)
    {
        indexedCount = pts.size();
        imgW = qMax(1, width);
        imgH = qMax(1, height);
        invCellW = double(kDim) / double(imgW);
        invCellH = double(kDim) / double(imgH);
        cells.clear();
        cells.resize(kDim * kDim);
        for (int i = 0; i < indexedCount; ++i) {
            const QPointF &pt = pts.at(i).pixelPos;
            const int cx = qBound(0, int(std::floor(pt.x() * invCellW)), kDim - 1);
            const int cy = qBound(0, int(std::floor(pt.y() * invCellH)), kDim - 1);
            cells[cy * kDim + cx].append(i);
        }
    }
};

static const AiDrawingSnapGrid *ensureSceneSnapGrid(const AiDrawingScene &scene)
{
    if (scene.snapPoints.size() < 96) return nullptr;
    const int effW = qMax(1, scene.imageWidth);
    const int effH = qMax(1, scene.imageHeight);
    if (!scene.snapGrid ||
        scene.snapGrid->indexedCount != scene.snapPoints.size() ||
        scene.snapGrid->imgW != effW ||
        scene.snapGrid->imgH != effH) {
        auto g = std::make_shared<AiDrawingSnapGrid>();
        g->build(scene.snapPoints, effW, effH);
        scene.snapGrid = std::move(g);
    }
    return scene.snapGrid.get();
}

namespace {

struct SnapIdentityKey {
    int kind = 0;
    QString space;
    QString viewportHandle;
    qint64 worldQx = 0;
    qint64 worldQy = 0;
    QString sourceRevision;
    QString entityHandle;
    QString insertPath;
    int segmentIndex = -1;

    static SnapIdentityKey fromPoint(const AiDrawingSnapPoint &sp, bool sceneIsPaperSpace)
    {
        SnapIdentityKey k;
        k.kind = int(sp.kind);
        k.space = normalizeSnapSpace(sp.space, sceneIsPaperSpace);
        k.viewportHandle = sp.viewportHandle.trimmed().toUpper();
        // Native CAD world coordinates in JSON are emitted at 1e-4 precision; preserving
        // distinct world coordinates/viewports/spaces prevents overview-pixel collapse.
        k.worldQx = qint64(std::llround(sp.worldPos.x() * 10000.0));
        k.worldQy = qint64(std::llround(sp.worldPos.y() * 10000.0));
        k.sourceRevision = sp.sourceRevision.trimmed();
        k.entityHandle = sp.entityHandle.trimmed().toUpper();
        k.insertPath = sp.insertPath.trimmed();
        k.segmentIndex = sp.segmentIndex >= 0 ? sp.segmentIndex : -1;
        return k;
    }

    friend bool operator==(const SnapIdentityKey &a, const SnapIdentityKey &b) noexcept
    {
        return a.kind == b.kind &&
               a.segmentIndex == b.segmentIndex &&
               a.worldQx == b.worldQx &&
               a.worldQy == b.worldQy &&
               a.space == b.space &&
               a.viewportHandle == b.viewportHandle &&
               a.sourceRevision == b.sourceRevision &&
               a.entityHandle == b.entityHandle &&
               a.insertPath == b.insertPath;
    }

    friend size_t qHash(const SnapIdentityKey &k, size_t seed = 0) noexcept
    {
        return qHashMulti(seed, k.kind, k.space, k.viewportHandle, k.worldQx, k.worldQy,
                          k.sourceRevision, k.entityHandle, k.insertPath, k.segmentIndex);
    }
};

struct ScoredSnapCandidate {
    int idx = -1;
    double dist = 0.0;
    double score = 0.0;
};

} // namespace

AiDrawingSnapQueryResult AiDrawingScene::queryNearestSnapPoints(const QPointF &imgPos,
                                                                double maxRadiusImgPx,
                                                                const AiDrawingSnapQuery &query) const
{
    AiDrawingSnapQueryResult result;
    if (snapPoints.isEmpty() || maxRadiusImgPx <= 0.0 ||
        !std::isfinite(imgPos.x()) || !std::isfinite(imgPos.y())) {
        return result;
    }

    const double r2Max = maxRadiusImgPx * maxRadiusImgPx;
    const double tieTol = qMax(0.0, query.tieToleranceImgPx);
    const QString reqVp = query.viewportHandle.trimmed().toUpper();
    const QString reqRev = query.requiredDocumentRevision.trimmed();
    const QString nativeSpace = isPaperSpace ? QStringLiteral("P") : QStringLiteral("M");

    auto matchesQuery = [&](const AiDrawingSnapPoint &sp) -> bool {
        if (!std::isfinite(sp.pixelPos.x()) || !std::isfinite(sp.pixelPos.y())) {
            return false;
        }
        const QString effSpace = normalizeSnapSpace(sp.space, isPaperSpace);
        if (query.spaceFilter == AiDrawingSnapSpaceFilter::PaperSpace && effSpace != QLatin1String("P")) {
            return false;
        }
        if (query.spaceFilter == AiDrawingSnapSpaceFilter::ModelSpace && effSpace != QLatin1String("M")) {
            return false;
        }
        if (!reqVp.isEmpty() && sp.viewportHandle.trimmed().toUpper() != reqVp) {
            return false;
        }
        if (!reqRev.isEmpty()) {
            const QString spRev = sp.sourceRevision.trimmed();
            if (!spRev.isEmpty() && spRev != reqRev) {
                return false;
            }
        }
        return true;
    };

    double bestScoreFound = 1e30;
    QList<ScoredSnapCandidate> candidates;

    auto eval = [&](int idx) {
        const auto &sp = snapPoints.at(idx);
        if (!matchesQuery(sp)) return;

        const double dx = sp.pixelPos.x() - imgPos.x();
        const double dy = sp.pixelPos.y() - imgPos.y();
        const double d2 = dx * dx + dy * dy;
        if (d2 > r2Max) return;

        const double dist = std::sqrt(d2);
        // Slight priority bias: Endpoint/Center > Insert > Midpoint when distances are nearly tied
        const double kindPenalty = (sp.kind == AiDrawingSnapPoint::Kind::Midpoint)
            ? (maxRadiusImgPx * 0.22)
            : (sp.kind == AiDrawingSnapPoint::Kind::Insert ? (maxRadiusImgPx * 0.08) : 0.0);
        const double score = dist + kindPenalty;

        if (score + tieTol < bestScoreFound) {
            bestScoreFound = score;
            candidates.removeIf([&](const ScoredSnapCandidate &c) {
                return c.score > bestScoreFound + tieTol;
            });
            candidates.append({idx, dist, score});
        } else if (score <= bestScoreFound + tieTol) {
            if (score < bestScoreFound) {
                bestScoreFound = score;
                candidates.removeIf([&](const ScoredSnapCandidate &c) {
                    return c.score > bestScoreFound + tieTol;
                });
            }
            candidates.append({idx, dist, score});
        }
    };

    if (const auto *grid = ensureSceneSnapGrid(*this)) {
        const int x0 = qBound(0, int(std::floor((imgPos.x() - maxRadiusImgPx) * grid->invCellW)), AiDrawingSnapGrid::kDim - 1);
        const int x1 = qBound(0, int(std::floor((imgPos.x() + maxRadiusImgPx) * grid->invCellW)), AiDrawingSnapGrid::kDim - 1);
        const int y0 = qBound(0, int(std::floor((imgPos.y() - maxRadiusImgPx) * grid->invCellH)), AiDrawingSnapGrid::kDim - 1);
        const int y1 = qBound(0, int(std::floor((imgPos.y() + maxRadiusImgPx) * grid->invCellH)), AiDrawingSnapGrid::kDim - 1);
        for (int cy = y0; cy <= y1; ++cy) {
            const int rowOff = cy * AiDrawingSnapGrid::kDim;
            for (int cx = x0; cx <= x1; ++cx) {
                for (int idx : grid->cells.at(rowOff + cx)) {
                    eval(idx);
                }
            }
        }
    } else {
        for (int i = 0; i < snapPoints.size(); ++i) eval(i);
    }

    if (candidates.isEmpty()) {
        return result;
    }

    // Prune any earlier near-ties that slipped outside [minScore, minScore + tieTol]
    const double strictCutoff = bestScoreFound + tieTol;
    candidates.removeIf([&](const ScoredSnapCandidate &c) {
        return c.score > strictCutoff;
    });

    std::sort(candidates.begin(), candidates.end(), [&](const ScoredSnapCandidate &a, const ScoredSnapCandidate &b) {
        if (std::abs(a.score - b.score) > tieTol) {
            return a.score < b.score;
        }
        const AiDrawingSnapPoint &pa = snapPoints.at(a.idx);
        const AiDrawingSnapPoint &pb = snapPoints.at(b.idx);
        if (int(pa.kind) != int(pb.kind)) {
            return int(pa.kind) < int(pb.kind);
        }
        const QString sa = normalizeSnapSpace(pa.space, isPaperSpace);
        const QString sb = normalizeSnapSpace(pb.space, isPaperSpace);
        const bool aNative = (sa == nativeSpace);
        const bool bNative = (sb == nativeSpace);
        if (aNative != bNative) {
            return aNative;
        }
        if (sa != sb) {
            return sa < sb;
        }
        const QString va = pa.viewportHandle.trimmed().toUpper();
        const QString vb = pb.viewportHandle.trimmed().toUpper();
        if (va != vb) {
            return va < vb;
        }
        const qint64 wxa = qint64(std::llround(pa.worldPos.x() * 10000.0));
        const qint64 wxb = qint64(std::llround(pb.worldPos.x() * 10000.0));
        if (wxa != wxb) {
            return wxa < wxb;
        }
        const qint64 wya = qint64(std::llround(pa.worldPos.y() * 10000.0));
        const qint64 wyb = qint64(std::llround(pb.worldPos.y() * 10000.0));
        if (wya != wyb) {
            return wya < wyb;
        }
        if (pa.sourceRevision != pb.sourceRevision) {
            return pa.sourceRevision < pb.sourceRevision;
        }
        const QString ha = pa.entityHandle.trimmed().toUpper();
        const QString hb = pb.entityHandle.trimmed().toUpper();
        if (ha != hb) {
            return ha < hb;
        }
        if (pa.insertPath != pb.insertPath) {
            return pa.insertPath < pb.insertPath;
        }
        if (pa.segmentIndex != pb.segmentIndex) {
            return pa.segmentIndex < pb.segmentIndex;
        }
        if (std::abs(pa.pixelPos.x() - pb.pixelPos.x()) > 1e-4) {
            return pa.pixelPos.x() < pb.pixelPos.x();
        }
        if (std::abs(pa.pixelPos.y() - pb.pixelPos.y()) > 1e-4) {
            return pa.pixelPos.y() < pb.pixelPos.y();
        }
        return a.idx < b.idx;
    });

    result.bestIndex = candidates.first().idx;
    result.bestDistanceImgPx = candidates.first().dist;
    result.bestScore = candidates.first().score;
    result.candidateIndices.reserve(candidates.size());
    for (const ScoredSnapCandidate &c : candidates) {
        result.candidateIndices.append(c.idx);
    }
    result.ambiguous = (result.candidateIndices.size() > 1);
    return result;
}

int AiDrawingScene::findNearestSnapPoint(const QPointF &imgPos, double maxRadiusImgPx) const
{
    return queryNearestSnapPoints(imgPos, maxRadiusImgPx, AiDrawingSnapQuery{}).bestIndex;
}

int AiDrawingScene::findNearestSnapPoint(const QPointF &imgPos,
                                         double maxRadiusImgPx,
                                         const AiDrawingSnapQuery &query,
                                         QList<int> *ambiguousCandidatesOut) const
{
    const AiDrawingSnapQueryResult res = queryNearestSnapPoints(imgPos, maxRadiusImgPx, query);
    if (ambiguousCandidatesOut) {
        *ambiguousCandidatesOut = res.candidateIndices;
    }
    return res.bestIndex;
}

int AiDrawingScene::mergeTileSnapPoints(const QList<AiDrawingSnapPoint> &tileSnaps, int maxTotalSnaps)
{
    if (tileSnaps.isEmpty()) return 0;

    QHash<SnapIdentityKey, int> existingIdx;
    existingIdx.reserve(snapPoints.size() + tileSnaps.size());
    for (int i = 0; i < snapPoints.size(); ++i) {
        existingIdx.insert(SnapIdentityKey::fromPoint(snapPoints.at(i), isPaperSpace), i);
    }

    int added = 0;
    bool refined = false;
    for (AiDrawingSnapPoint sp : tileSnaps) {
        if (!std::isfinite(sp.pixelPos.x()) || !std::isfinite(sp.pixelPos.y()) ||
            !std::isfinite(sp.worldPos.x()) || !std::isfinite(sp.worldPos.y())) {
            continue;
        }
        sp.space = normalizeSnapSpace(sp.space, isPaperSpace);
        sp.viewportHandle = sp.viewportHandle.trimmed();
        sp.sourceRevision = sp.sourceRevision.trimmed();
        sp.entityHandle = sp.entityHandle.trimmed().toUpper();
        sp.insertPath = sp.insertPath.trimmed();

        const SnapIdentityKey key = SnapIdentityKey::fromPoint(sp, isPaperSpace);
        auto it = existingIdx.constFind(key);
        if (it != existingIdx.constEnd()) {
            // Refine overview pixel position only within sub-pixel/rounding jitter window.
            auto &ex = snapPoints[it.value()];
            const double shift = std::hypot(sp.pixelPos.x() - ex.pixelPos.x(),
                                            sp.pixelPos.y() - ex.pixelPos.y());
            if (shift > 1e-4 && shift < 2.0) {
                ex.pixelPos = sp.pixelPos;
                refined = true;
            }
            continue;
        }

        if (maxTotalSnaps <= 0 || snapPoints.size() >= maxTotalSnaps) {
            snapPointsTruncated = true;
            if (snapIncompletenessReason.isEmpty()) {
                snapIncompletenessReason = QStringLiteral("max_total_snaps_reached");
            }
            break;
        }

        existingIdx.insert(key, snapPoints.size());
        snapPoints.append(sp);
        ++added;
    }

    if (added > 0 || refined) {
        snapGrid.reset();
    }
    snapPointsTotal = qMax(snapPointsTotal, int(snapPoints.size()));
    return added;
}

int AiDrawingScene::mergeTileSnapPoints(const AiDrawingSceneTile &tile, int maxTotalSnaps)
{
    const int added = mergeTileSnapPoints(tile.snapPoints, maxTotalSnaps);
    if (tile.snapPointsTruncated) {
        snapPointsTruncated = true;
        if (!tile.snapIncompletenessReason.isEmpty()) {
            if (snapIncompletenessReason.isEmpty()) {
                snapIncompletenessReason = tile.snapIncompletenessReason;
            } else if (!snapIncompletenessReason.contains(tile.snapIncompletenessReason)) {
                snapIncompletenessReason += QStringLiteral("; ") + tile.snapIncompletenessReason;
            }
        }
    }
    snapPointsTotal = qMax(snapPointsTotal, qMax(tile.snapPointsTotal, int(snapPoints.size())));
    return added;
}

AiDrawingSceneTile AiDrawingSceneTile::fromJson(const QJsonObject &resultObj, const AiDrawingScene &scene)
{
    AiDrawingSceneTile tile;
    if (!scene.valid) return tile;

    tile.imagePath = resultObj.value(QStringLiteral("image_path")).toString();
    tile.width = resultObj.value(QStringLiteral("width")).toInt(0);
    tile.height = resultObj.value(QStringLiteral("height")).toInt(0);
    tile.actualWorldBounds = parseBoxArray(resultObj.value(QStringLiteral("actual_world_bbox")).toArray());
    if (tile.imagePath.isEmpty() || tile.width <= 0 || tile.height <= 0 ||
        tile.actualWorldBounds.width() <= 1e-9 || tile.actualWorldBounds.height() <= 1e-9) {
        return tile;
    }

    const QPointF ovTL = scene.canvasWorldToPixel(QPointF(tile.actualWorldBounds.left(), tile.actualWorldBounds.bottom()));
    const QPointF ovBR = scene.canvasWorldToPixel(QPointF(tile.actualWorldBounds.right(), tile.actualWorldBounds.top()));
    tile.overviewPixelRect = QRectF(ovTL, ovBR).normalized();
    if (tile.overviewPixelRect.width() <= 1e-4 || tile.overviewPixelRect.height() <= 1e-4) {
        return tile;
    }

    tile.pixelsPerOverviewPx = qMin(double(tile.width) / tile.overviewPixelRect.width(),
                                    double(tile.height) / tile.overviewPixelRect.height());

    // Map tile pixel coordinates linearly into overview image pixel coordinates (exact even across PaperSpace Viewports!)
    const double kx = tile.overviewPixelRect.width() / double(tile.width);
    const double ky = tile.overviewPixelRect.height() / double(tile.height);
    const QJsonArray pArr = resultObj.value(QStringLiteral("pickables")).toArray();
    tile.pickables.reserve(pArr.size());
    for (const QJsonValue &pv : pArr) {
        const QJsonObject po = pv.toObject();
        AiDrawingPickable pk;
        pk.handle = po.value(QStringLiteral("h")).toString();
        pk.type = po.value(QStringLiteral("t")).toString();
        pk.layer = po.value(QStringLiteral("l")).toString();
        pk.blockName = po.value(QStringLiteral("b")).toString();
        pk.text = po.value(QStringLiteral("txt")).toString();
        pk.space = po.value(QStringLiteral("sp")).toString(scene.isPaperSpace ? QStringLiteral("P") : QStringLiteral("M"));
        pk.viewportHandle = po.value(QStringLiteral("vp")).toString();
        pk.xrefName = po.value(QStringLiteral("xr")).toString();
        pk.worldBounds = parseBoxArray(po.value(QStringLiteral("wb")).toArray());
        const QRectF tpx = parseBoxArray(po.value(QStringLiteral("px")).toArray());
        pk.pixelBounds = QRectF(
            tile.overviewPixelRect.left() + tpx.left() * kx,
            tile.overviewPixelRect.top() + tpx.top() * ky,
            tpx.width() * kx,
            tpx.height() * ky);
        tile.pickables.append(pk);
    }

    const QJsonArray spArr = resultObj.value(QStringLiteral("snap_points")).toArray();
    tile.snapPointsTotal = resultObj.value(QStringLiteral("snap_points_total")).toInt(spArr.size());
    tile.snapPointsTruncated = resultObj.value(QStringLiteral("snap_points_truncated")).toBool(
        resultObj.value(QStringLiteral("osnap_incomplete")).toBool(false));
    tile.snapIncompletenessReason = resultObj.value(QStringLiteral("snap_incompleteness_reason")).toString(
        resultObj.value(QStringLiteral("osnap_incomplete_reason")).toString());

    tile.snapPoints.reserve(spArr.size());
    for (const QJsonValue &sv : spArr) {
        AiDrawingSnapPoint sp;
        if (parseSnapPointEntry(sv, scene.isPaperSpace,
                                tile.overviewPixelRect.left(), tile.overviewPixelRect.top(),
                                kx, ky, sp)) {
            tile.snapPoints.append(sp);
        }
    }

    tile.valid = true;
    return tile;
}

AiDrawingDynamicSnapResult AiDrawingDynamicSnapResult::fromJson(const QJsonObject &resultObj)
{
    AiDrawingDynamicSnapResult out;
    out.complete = resultObj.value(QStringLiteral("complete")).toBool(false);
    out.truncated = resultObj.value(QStringLiteral("truncated")).toBool(false);
    out.unsupportedCount = resultObj.value(QStringLiteral("unsupported_count")).toInt(0);
    out.testedPieces = resultObj.value(QStringLiteral("tested_pieces")).toInt(0);
    out.testedPairs = resultObj.value(QStringLiteral("tested_pairs")).toInt(0);
    out.closestCount = resultObj.value(QStringLiteral("closest_count")).toInt(0);
    out.ambiguousClosest = resultObj.value(QStringLiteral("ambiguous_closest")).toBool(false);
    out.layout = resultObj.value(QStringLiteral("layout")).toString();
    out.space = resultObj.value(QStringLiteral("space")).toString();
    out.documentSha256 = resultObj.value(QStringLiteral("document_sha256")).toString();

    for (const QJsonValue &v : resultObj.value(QStringLiteral("candidates")).toArray()) {
        const QJsonObject co = v.toObject();
        AiDrawingDynamicSnapCandidate c;
        c.kind = co.value(QStringLiteral("kind")).toString();
        c.distance = co.value(QStringLiteral("distance")).toDouble(0.0);
        c.continuousLocus = co.value(QStringLiteral("continuous_locus")).toBool(false);
        c.tangent = co.value(QStringLiteral("tangent")).toBool(false);
        const QJsonArray ptArr = co.value(QStringLiteral("point")).toArray();
        if (ptArr.size() >= 2) {
            c.hasPoint = true;
            c.point = QPointF(ptArr.at(0).toDouble(), ptArr.at(1).toDouble());
        }
        const QJsonArray spArr = co.value(QStringLiteral("source_point")).toArray();
        if (spArr.size() >= 2) {
            c.sourcePoint = QPointF(spArr.at(0).toDouble(), spArr.at(1).toDouble());
        }
        const QJsonObject loc = co.value(QStringLiteral("locator")).toObject();
        c.documentSha256 = loc.value(QStringLiteral("document_ref")).toObject().value(QStringLiteral("sha256")).toString();
        const QJsonObject addr = loc.value(QStringLiteral("address")).toObject();
        c.space = addr.value(QStringLiteral("space")).toString();
        c.layout = addr.value(QStringLiteral("layout")).toString();
        c.handle = addr.value(QStringLiteral("handle")).toString();
        c.viewportHandle = addr.value(QStringLiteral("viewport_handle")).toString();
        c.segment = addr.value(QStringLiteral("segment")).toInt(-1);
        c.insertPath = formatInsertPathArray(addr.value(QStringLiteral("insert_path")).toArray());
        const QJsonObject locB = co.value(QStringLiteral("locator_b")).toObject();
        if (!locB.isEmpty()) {
            const QJsonObject addrB = locB.value(QStringLiteral("address")).toObject();
            c.peerHandle = addrB.value(QStringLiteral("handle")).toString();
            c.peerSegment = addrB.value(QStringLiteral("segment")).toInt(-1);
            c.peerInsertPath = formatInsertPathArray(addrB.value(QStringLiteral("insert_path")).toArray());
        }
        out.candidates.append(c);
    }
    return out;
}

bool AiDrawingDynamicSnapResult::validateAgainstScene(const AiDrawingScene &scene, QString *errOut) const
{
    if (!scene.documentSha256.isEmpty() && !documentSha256.isEmpty() &&
        documentSha256.compare(scene.documentSha256, Qt::CaseInsensitive) != 0) {
        if (errOut) {
            *errOut = QStringLiteral("stale_revision: ревизия результата привязок (%1) не совпадает со сценой (%2).")
                          .arg(documentSha256, scene.documentSha256);
        }
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// AiDrawingMarkupItem
// ---------------------------------------------------------------------------

QColor AiDrawingMarkupItem::categoryColor(Category c)
{
    switch (c) {
    case Category::Modify:  return QColor(QStringLiteral("#e11d48")); // Vivid crimson-rose
    case Category::Add:     return QColor(QStringLiteral("#2563eb")); // Crisp engineering blue
    case Category::Move:    return QColor(QStringLiteral("#d97706")); // High-contrast amber
    case Category::Delete:  return QColor(QStringLiteral("#475569")); // Slate/charcoal strike
    case Category::TextDim: return QColor(QStringLiteral("#7c3aed")); // Violet
    }
    return QColor(QStringLiteral("#e11d48"));
}

QString AiDrawingMarkupItem::categoryNameRu(Category c)
{
    switch (c) {
    case Category::Modify:  return QStringLiteral("Изменить / перечертить");
    case Category::Add:     return QStringLiteral("Добавить");
    case Category::Move:    return QStringLiteral("Перенести / повернуть");
    case Category::Delete:  return QStringLiteral("Удалить");
    case Category::TextDim: return QStringLiteral("Текст / размер / штамп");
    }
    return QStringLiteral("Изменить");
}

QString AiDrawingMarkupItem::categoryCode(Category c)
{
    switch (c) {
    case Category::Modify:  return QStringLiteral("MODIFY");
    case Category::Add:     return QStringLiteral("ADD");
    case Category::Move:    return QStringLiteral("MOVE");
    case Category::Delete:  return QStringLiteral("DELETE");
    case Category::TextDim: return QStringLiteral("TEXT_DIM");
    }
    return QStringLiteral("MODIFY");
}

QString AiDrawingMarkupItem::shapeNameRu(ShapeKind s)
{
    switch (s) {
    case ShapeKind::EntityPick:    return QStringLiteral("Объект CAD");
    case ShapeKind::RectBox:       return QStringLiteral("Область (рамка)");
    case ShapeKind::Polygon:       return QStringLiteral("Полигон (точный контур)");
    case ShapeKind::FreehandLasso: return QStringLiteral("Обводка (облако)");
    case ShapeKind::CalloutArrow:  return QStringLiteral("Выноска");
    case ShapeKind::MoveVector:    return QStringLiteral("Вектор переноса");
    }
    return QStringLiteral("Область");
}

int AiDrawingMarkupItem::includedEntityCount() const
{
    int n = 0;
    for (const auto &m : matchedEntities) {
        if (m.included) ++n;
    }
    return n;
}

QPointF AiDrawingMarkupItem::badgePixelPos() const
{
    switch (shape) {
    case ShapeKind::CalloutArrow:
        return pixelTarget;
    case ShapeKind::MoveVector:
        return QPointF((pixelAnchor.x() + pixelTarget.x()) * 0.5,
                       (pixelAnchor.y() + pixelTarget.y()) * 0.5);
    case ShapeKind::Polygon:
        return !pixelPolygon.isEmpty() ? pixelPolygon.first() : pixelRect.topLeft();
    case ShapeKind::FreehandLasso: {
        const QRectF b = pixelPolygon.boundingRect();
        return b.isEmpty() ? pixelRect.topLeft() : b.topLeft();
    }
    case ShapeKind::EntityPick:
    case ShapeKind::RectBox:
    default:
        return pixelRect.normalized().topLeft();
    }
}

QRectF AiDrawingMarkupItem::visualPixelBounds() const
{
    QRectF r;
    switch (shape) {
    case ShapeKind::Polygon:
    case ShapeKind::FreehandLasso:
        r = pixelPolygon.boundingRect();
        break;
    case ShapeKind::CalloutArrow:
    case ShapeKind::MoveVector:
        r = QRectF(pixelAnchor, pixelTarget).normalized();
        break;
    case ShapeKind::EntityPick:
    case ShapeKind::RectBox:
    default:
        r = pixelRect.normalized();
        break;
    }
    for (const auto &me : matchedEntities) {
        if (me.included && !me.entity.pixelBounds.isNull()) {
            r = r.isNull() ? me.entity.pixelBounds : r.united(me.entity.pixelBounds);
        }
    }
    return r;
}

// ---------------------------------------------------------------------------
// AiDrawingMarkupExporter
// ---------------------------------------------------------------------------

void AiDrawingMarkupExporter::resolveCadContext(const AiDrawingScene &scene,
                                                AiDrawingMarkupItem &item,
                                                bool preserveExistingEntities)
{
    if (!scene.valid) return;

    auto appendIndices = [&](const QList<int> &idxs) {
        if (preserveExistingEntities) return;
        item.matchedEntities.clear();
        for (int idx : idxs) {
            if (idx >= 0 && idx < scene.pickables.size()) {
                item.matchedEntities.append(AiDrawingMatchedEntity{scene.pickables.at(idx), true});
            }
        }
    };

    switch (item.shape) {
    case AiDrawingMarkupItem::ShapeKind::EntityPick: {
        if (!preserveExistingEntities && item.matchedEntities.isEmpty()) {
            const int hit = scene.hitTestPickableAtPixel(item.pixelRect.center(), 10.0);
            if (hit >= 0) {
                item.matchedEntities.append(AiDrawingMatchedEntity{scene.pickables.at(hit), true});
            }
        }
        // Compute tight pixel & world bounds from the included picked entities
        QRectF unionPx;
        QRectF unionW;
        bool hasW = false;
        for (const auto &me : item.matchedEntities) {
            if (!me.included) continue;
            unionPx = unionPx.isNull() ? me.entity.pixelBounds : unionPx.united(me.entity.pixelBounds);
            if (!hasW) {
                unionW = me.entity.worldBounds;
                item.space = me.entity.space;
                item.viewportHandle = me.entity.viewportHandle;
                hasW = true;
            } else {
                unionW = unionW.united(me.entity.worldBounds);
            }
        }
        if (!unionPx.isNull()) item.pixelRect = unionPx;
        if (hasW) {
            item.worldBounds = unionW;
            item.worldAnchor = unionW.center();
            if (!item.viewportHandle.isEmpty()) {
                for (const auto &vp : scene.viewports) {
                    if (vp.handle == item.viewportHandle) {
                        item.viewportScale = vp.scaleLabel;
                        break;
                    }
                }
            }
        } else {
            scene.mapPixelRectToNativeWorld(item.pixelRect, item.worldBounds, item.space, item.viewportHandle, item.viewportScale);
            item.worldAnchor = item.worldBounds.center();
        }
        break;
    }

    case AiDrawingMarkupItem::ShapeKind::RectBox: {
        item.pixelRect = item.pixelRect.normalized();
        scene.mapPixelRectToNativeWorld(item.pixelRect, item.worldBounds, item.space, item.viewportHandle, item.viewportScale);
        item.worldAnchor = item.worldBounds.center();
        appendIndices(scene.findPickablesInPixelRect(item.pixelRect));
        break;
    }

    case AiDrawingMarkupItem::ShapeKind::Polygon: {
        item.pixelRect = item.pixelPolygon.boundingRect().normalized();
        scene.mapPixelPolygonToNativeWorld(item.pixelPolygon,
                                           item.worldPolygon,
                                           item.worldBounds,
                                           item.worldArea,
                                           item.worldPerimeter,
                                           item.space,
                                           item.viewportHandle,
                                           item.viewportScale);
        item.worldAnchor = item.worldBounds.center();
        appendIndices(scene.findPickablesInPixelPolygon(item.pixelPolygon));
        break;
    }

    case AiDrawingMarkupItem::ShapeKind::FreehandLasso: {
        item.pixelRect = item.pixelPolygon.boundingRect().normalized();
        scene.mapPixelRectToNativeWorld(item.pixelRect, item.worldBounds, item.space, item.viewportHandle, item.viewportScale);
        item.worldAnchor = item.worldBounds.center();
        appendIndices(scene.findPickablesInPixelPolygon(item.pixelPolygon));
        break;
    }

    case AiDrawingMarkupItem::ShapeKind::CalloutArrow: {
        scene.mapPixelPointToNativeWorld(item.pixelAnchor, item.worldAnchor, item.space, item.viewportHandle, item.viewportScale);
        QString dummySp, dummyVp, dummySc;
        scene.mapPixelPointToNativeWorld(item.pixelTarget, item.worldTarget, dummySp, dummyVp, dummySc);
        item.worldBounds = QRectF(item.worldAnchor.x(), item.worldAnchor.y(), 0.0, 0.0);
        item.pixelRect = QRectF(item.pixelAnchor, item.pixelTarget).normalized();
        if (!preserveExistingEntities) {
            item.matchedEntities.clear();
            const int hit = scene.hitTestPickableAtPixel(item.pixelAnchor, 12.0);
            if (hit >= 0) {
                item.matchedEntities.append(AiDrawingMatchedEntity{scene.pickables.at(hit), true});
                item.worldBounds = scene.pickables.at(hit).worldBounds;
            }
        }
        break;
    }

    case AiDrawingMarkupItem::ShapeKind::MoveVector: {
        scene.mapPixelPointToNativeWorld(item.pixelAnchor, item.worldAnchor, item.space, item.viewportHandle, item.viewportScale);
        QString dstSp, dstVp, dstSc;
        scene.mapPixelPointToNativeWorld(item.pixelTarget, item.worldTarget, dstSp, dstVp, dstSc);
        // If both start & end are in the same PaperSpace viewport (or both in ModelSpace), worldDelta is exact!
        if (item.space == dstSp && item.viewportHandle == dstVp) {
            item.worldDelta = item.worldTarget - item.worldAnchor;
        } else if (!item.viewportHandle.isEmpty()) {
            // Project target through the SAME source viewport so delta stays in consistent ModelSpace units
            for (const auto &vp : scene.viewports) {
                if (vp.handle == item.viewportHandle) {
                    const QPointF tPaper = scene.pixelToCanvasWorld(item.pixelTarget);
                    item.worldTarget = vp.mapPaperToModel(tPaper);
                    item.worldDelta = item.worldTarget - item.worldAnchor;
                    break;
                }
            }
        } else {
            item.worldDelta = item.worldTarget - item.worldAnchor;
        }
        item.pixelRect = QRectF(item.pixelAnchor, item.pixelTarget).normalized();
        if (!preserveExistingEntities) {
            item.matchedEntities.clear();
            const int hit = scene.hitTestPickableAtPixel(item.pixelAnchor, 14.0);
            if (hit >= 0) {
                item.matchedEntities.append(AiDrawingMatchedEntity{scene.pickables.at(hit), true});
                item.worldBounds = scene.pickables.at(hit).worldBounds;
            } else {
                item.worldBounds = QRectF(qMin(item.worldAnchor.x(), item.worldTarget.x()),
                                          qMin(item.worldAnchor.y(), item.worldTarget.y()),
                                          std::abs(item.worldDelta.x()),
                                          std::abs(item.worldDelta.y()));
            }
        }
        break;
    }
    }
}

void AiDrawingMarkupExporter::paintAnnotation(QPainter &p,
                                              const AiDrawingMarkupItem &item,
                                              int displayNumber,
                                              const QString &unitsLabel,
                                              double invScale,
                                              bool isSelected,
                                              bool isHovered,
                                              bool drawCompactLabel)
{
    const QColor col = AiDrawingMarkupItem::categoryColor(item.category);
    // Keep crisp screen-relative geometry even at extreme 100x+ deep zoom (no artificial 1.8px image floor!)
    const double strokeW = qBound(0.008, 2.6 * invScale, 9.0) * (isSelected ? 1.35 : 1.0);
    const double badgeR = qBound(0.04, 14.0 * invScale, 34.0);

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);

    QColor fill = col;
    fill.setAlpha(isSelected ? 46 : (isHovered ? 38 : 26));

    // Highlight individual picked entity outlines ONLY for direct EntityPick / MoveVector
    // (never spray 10-80 overlapping sub-entity boxes across a clean RectBox / FreehandLasso region!).
    if (item.shape == AiDrawingMarkupItem::ShapeKind::EntityPick ||
        item.shape == AiDrawingMarkupItem::ShapeKind::MoveVector) {
        QPen entPen(col, qMax(0.005, strokeW * 0.65), Qt::DashLine);
        p.setPen(entPen);
        QColor entFill = col;
        entFill.setAlpha(item.shape == AiDrawingMarkupItem::ShapeKind::EntityPick ? 42 : 20);
        p.setBrush(entFill);
        for (const auto &me : item.matchedEntities) {
            if (!me.included) continue;
            QRectF er = me.entity.pixelBounds.normalized();
            const double minBox = 6.0 * invScale;
            if (er.width() < minBox) er.adjust(-minBox * 0.5, 0, minBox * 0.5, 0);
            if (er.height() < minBox) er.adjust(0, -minBox * 0.5, 0, minBox * 0.5);
            p.drawRect(er);
        }
    }

    switch (item.shape) {
    case AiDrawingMarkupItem::ShapeKind::EntityPick: {
        QRectF r = item.pixelRect.normalized().adjusted(-3.0 * invScale, -3.0 * invScale, 3.0 * invScale, 3.0 * invScale);
        p.setPen(QPen(col, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(fill);
        p.drawRoundedRect(r, 4.0 * invScale, 4.0 * invScale);
        drawNumberBadge(p, r.topLeft(), displayNumber, col, badgeR, isSelected || isHovered);
        break;
    }

    case AiDrawingMarkupItem::ShapeKind::RectBox: {
        const QRectF r = item.pixelRect.normalized();
        p.setPen(QPen(col, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(fill);
        p.drawRect(r);
        if (item.category == AiDrawingMarkupItem::Category::Delete) {
            p.setPen(QPen(col, qMax(0.005, strokeW * 0.7), Qt::DashLine));
            p.drawLine(r.topLeft(), r.bottomRight());
            p.drawLine(r.topRight(), r.bottomLeft());
        }
        drawNumberBadge(p, r.topLeft(), displayNumber, col, badgeR, isSelected || isHovered);
        break;
    }

    case AiDrawingMarkupItem::ShapeKind::Polygon: {
        if (item.pixelPolygon.size() >= 2) {
            QPainterPath path;
            path.moveTo(item.pixelPolygon.first());
            for (int i = 1; i < item.pixelPolygon.size(); ++i) {
                path.lineTo(item.pixelPolygon.at(i));
            }
            if (item.pixelPolygon.size() >= 3) path.closeSubpath();
            p.setPen(QPen(col, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(fill);
            p.drawPath(path);

            // Crisp vertex corner dots so both engineer and Vision LLM recognize an exact user-clicked boundary
            const double vR = qBound(0.02, 3.8 * invScale, 9.0);
            p.setPen(QPen(Qt::white, qMax(0.008, vR * 0.42)));
            p.setBrush(col);
            for (int i = 0; i < item.pixelPolygon.size(); ++i) {
                p.drawEllipse(item.pixelPolygon.at(i), vR, vR);
            }
            drawNumberBadge(p, item.badgePixelPos(), displayNumber, col, badgeR, isSelected || isHovered);
        }
        break;
    }

    case AiDrawingMarkupItem::ShapeKind::FreehandLasso: {
        if (item.pixelPolygon.size() >= 2) {
            QPainterPath path;
            path.moveTo(item.pixelPolygon.first());
            for (int i = 1; i < item.pixelPolygon.size(); ++i) {
                path.lineTo(item.pixelPolygon.at(i));
            }
            if (item.pixelPolygon.size() >= 3) path.closeSubpath();
            p.setPen(QPen(col, strokeW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(fill);
            p.drawPath(path);
            drawNumberBadge(p, item.pixelPolygon.boundingRect().topLeft(), displayNumber, col, badgeR, isSelected || isHovered);
        }
        break;
    }

    case AiDrawingMarkupItem::ShapeKind::CalloutArrow: {
        p.setPen(QPen(QColor(255, 255, 255, 210), strokeW + 2.4 * invScale, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(item.pixelTarget, item.pixelAnchor);
        p.setPen(QPen(col, strokeW, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(item.pixelTarget, item.pixelAnchor);
        drawArrowHeadPainter(p, item.pixelTarget, item.pixelAnchor, qBound(0.04, 14.0 * invScale, 32.0), col);
        p.setPen(QPen(col, qMax(0.005, strokeW * 0.7)));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(item.pixelAnchor, 5.0 * invScale, 5.0 * invScale);
        drawNumberBadge(p, item.pixelTarget, displayNumber, col, badgeR, isSelected || isHovered);
        break;
    }

    case AiDrawingMarkupItem::ShapeKind::MoveVector: {
        p.setPen(QPen(QColor(255, 255, 255, 220), strokeW + 2.8 * invScale, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(item.pixelAnchor, item.pixelTarget);
        p.setPen(QPen(col, strokeW, Qt::DashLine, Qt::RoundCap));
        p.drawLine(item.pixelAnchor, item.pixelTarget);
        drawArrowHeadPainter(p, item.pixelAnchor, item.pixelTarget, qBound(0.04, 16.0 * invScale, 36.0), col);

        p.setPen(QPen(Qt::white, qMax(0.005, strokeW * 0.6)));
        p.setBrush(col);
        p.drawEllipse(item.pixelAnchor, 5.5 * invScale, 5.5 * invScale);

        const double ch = 8.0 * invScale;
        p.setPen(QPen(col, qMax(0.005, strokeW * 0.75)));
        p.drawLine(QPointF(item.pixelTarget.x() - ch, item.pixelTarget.y()),
                   QPointF(item.pixelTarget.x() + ch, item.pixelTarget.y()));
        p.drawLine(QPointF(item.pixelTarget.x(), item.pixelTarget.y() - ch),
                   QPointF(item.pixelTarget.x(), item.pixelTarget.y() + ch));

        const QPointF mid((item.pixelAnchor.x() + item.pixelTarget.x()) * 0.5,
                          (item.pixelAnchor.y() + item.pixelTarget.y()) * 0.5);
        drawNumberBadge(p, mid, displayNumber, col, badgeR, isSelected || isHovered);

        const double distW = std::hypot(item.worldDelta.x(), item.worldDelta.y());
        if (distW > 1e-4) {
            const QString dText = QStringLiteral("ΔX=%1%2, ΔY=%3%4 %5")
                                      .arg(item.worldDelta.x() >= 0 ? QStringLiteral("+") : QString(),
                                           fmtNum(item.worldDelta.x(), distW),
                                           item.worldDelta.y() >= 0 ? QStringLiteral("+") : QString(),
                                           fmtNum(item.worldDelta.y(), distW),
                                           unitsLabel);
            const double textH = qBound(0.04, 11.5 * invScale, 30.0);
            const double pillY = drawCompactLabel
                ? (mid.y() - textH * 1.9)
                : (mid.y() - textH * 0.85);
            drawScaledPillText(p, QPointF(mid.x() + badgeR * 1.25, pillY),
                               dText, textH, col, col.darker(130), qMax(0.005, 1.3 * invScale));
        }
        break;
    }
    }

    // Optional compact comment callout tag (used on exported PNGs for crisp Vision readability)
    if (drawCompactLabel && !item.comment.trimmed().isEmpty()) {
        QString shortTxt = item.comment.trimmed().simplified();
        if (shortTxt.size() > 42) shortTxt = shortTxt.left(39) + QStringLiteral("…");
        const QString tag = QStringLiteral("#%1 %2").arg(displayNumber).arg(shortTxt);
        const double textH = qBound(0.04, 13.0 * invScale, 34.0);
        const QPointF bp = item.badgePixelPos();
        const double tagY = (item.shape == AiDrawingMarkupItem::ShapeKind::MoveVector)
            ? (bp.y() + 4.0 * invScale)
            : (bp.y() - textH * 0.85);
        drawScaledPillText(p, QPointF(bp.x() + badgeR * 1.25, tagY),
                           tag, textH, col, QColor(QStringLiteral("#0f172a")), qMax(0.005, 1.6 * invScale));
    }

    p.restore();
}

QImage AiDrawingMarkupExporter::renderAnnotatedOverview(const QImage &baseImage,
                                                        const AiDrawingScene &scene,
                                                        const QList<AiDrawingMarkupItem> &items,
                                                        bool drawLegendStrip)
{
    if (baseImage.isNull()) return {};

    // Compute scale factor so annotations remain cleanly readable on high-res (e.g. 3000px) renders
    const double baseDim = qMax(baseImage.width(), baseImage.height());
    const double invScale = qBound(1.0, baseDim / 1500.0, 2.8);

    const int legendRowH = int(std::round(28.0 * invScale));
    const int legendPad = int(std::round(14.0 * invScale));
    const int legendH = (drawLegendStrip && !items.isEmpty())
        ? (legendPad * 2 + qMin(items.size(), 12) * legendRowH + int(std::round(24.0 * invScale)))
        : 0;

    QImage out(baseImage.width(), baseImage.height() + legendH, QImage::Format_RGB32);
    out.fill(Qt::white);

    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.drawImage(0, 0, baseImage);

    for (int i = 0; i < items.size(); ++i) {
        paintAnnotation(p, items.at(i), i + 1, scene.unitsLabel, invScale, false, false, true);
    }

    if (legendH > 0) {
        const QRect legendRect(0, baseImage.height(), out.width(), legendH);
        p.fillRect(legendRect, QColor(QStringLiteral("#f8fafc")));
        p.setPen(QPen(QColor(QStringLiteral("#cbd5e1")), qMax(1.0, 1.5 * invScale)));
        p.drawLine(0, baseImage.height(), out.width(), baseImage.height());

        QFont hf = p.font();
        hf.setBold(true);
        hf.setPixelSize(int(std::round(15.0 * invScale)));
        p.setFont(hf);
        p.setPen(QColor(QStringLiteral("#0f172a")));
        int y = baseImage.height() + legendPad;
        p.drawText(QRect(legendPad, y, out.width() - 2 * legendPad, int(std::round(22.0 * invScale))),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   QStringLiteral("Карта правок чертежа «%1» (лист: %2 · правок: %3)")
                       .arg(scene.displayTitle, scene.layoutName)
                       .arg(items.size()));
        y += int(std::round(26.0 * invScale));

        QFont rf = p.font();
        rf.setBold(false);
        rf.setPixelSize(int(std::round(13.5 * invScale)));
        p.setFont(rf);
        const int shown = qMin(items.size(), 12);
        for (int i = 0; i < shown; ++i) {
            const auto &it = items.at(i);
            const QColor col = AiDrawingMarkupItem::categoryColor(it.category);
            const QPointF dotCenter(legendPad + 11.0 * invScale, y + legendRowH * 0.5);
            drawNumberBadge(p, dotCenter, i + 1, col, 10.0 * invScale, false);

            QString txt = it.comment.trimmed().simplified();
            if (txt.isEmpty()) txt = QStringLiteral("(без текстового комментария)");
            const QString line = QStringLiteral("[%1] %2")
                                     .arg(AiDrawingMarkupItem::categoryNameRu(it.category), txt);
            p.setPen(QColor(QStringLiteral("#1e293b")));
            p.drawText(QRect(int(legendPad + 28.0 * invScale), y,
                             out.width() - int(legendPad * 2 + 28.0 * invScale), legendRowH),
                       Qt::AlignVCenter | Qt::AlignLeft,
                       p.fontMetrics().elidedText(line, Qt::ElideRight,
                                                  out.width() - int(legendPad * 2 + 32.0 * invScale)));
            y += legendRowH;
        }
    }

    p.end();
    return out;
}

QList<QPair<QImage, QString>> AiDrawingMarkupExporter::renderZoomCrops(const QImage &baseImage,
                                                                       const AiDrawingScene &scene,
                                                                       const QList<AiDrawingMarkupItem> &items,
                                                                       int maxCrops,
                                                                       const QString &plotStyle,
                                                                       const QJsonObject &extraRenderArgs)
{
    QList<QPair<QImage, QString>> crops;
    if (baseImage.isNull() || items.isEmpty() || maxCrops <= 0) return crops;

    const double imgW = baseImage.width();
    const double imgH = baseImage.height();
    const bool canVectorRerender = !scene.sourceFilePath.isEmpty() && QFileInfo::exists(scene.sourceFilePath) &&
                                   !AiDwgEngine::findDwgCoreExe().isEmpty();

    for (int i = 0; i < items.size() && crops.size() < maxCrops; ++i) {
        const auto &it = items.at(i);
        const QRectF vb = it.visualPixelBounds();
        if (vb.isNull()) continue;

        // Generate an HD detail crop when the marked area is small relative to the whole sheet
        if (vb.width() > imgW * 0.42 && vb.height() > imgH * 0.42) continue;

        QRectF cropF;
        if (canVectorRerender) {
            // Vector HD crop: frame tightly around the marked object itself (e.g. a 3m tree on a 2km masterplan!)
            // instead of forcing a huge overview-pixel floor that would zoom all the way back out to the entire site.
            const double objMax = qMax(vb.width(), vb.height());
            const double baseSpan = (objMax >= 0.05) ? objMax : qMin(imgW, imgH) * 0.04;
            const double padX = qMax(vb.width() * 1.45, baseSpan * 1.35);
            const double padY = qMax(vb.height() * 1.45, baseSpan * 1.35);
            cropF = vb.adjusted(-padX, -padY, padX, padY);

            // Keep balanced readable framing (no razor-thin 1:5 vertical strips!)
            const double maxAspect = 2.0;
            if (cropF.height() > cropF.width() * maxAspect) {
                const double grow = (cropF.height() / maxAspect - cropF.width()) * 0.5;
                cropF.adjust(-grow, 0, grow, 0);
            } else if (cropF.width() > cropF.height() * maxAspect) {
                const double grow = (cropF.width() / maxAspect - cropF.height()) * 0.5;
                cropF.adjust(0, -grow, 0, grow);
            }
            cropF = cropF.intersected(QRectF(baseImage.rect()));
            if (cropF.width() < 0.05 || cropF.height() < 0.05) continue;
        } else {
            const double padX = qMax(vb.width() * 0.65, qMin(140.0, imgW * 0.04));
            const double padY = qMax(vb.height() * 0.65, qMin(140.0, imgH * 0.04));
            cropF = vb.adjusted(-padX, -padY, padX, padY);
            const double minSpan = qMax(24.0, qMin(vb.width(), vb.height()) * 2.5);
            if (cropF.width() < minSpan) {
                const double grow = (minSpan - cropF.width()) * 0.5;
                cropF.adjust(-grow, 0, grow, 0);
            }
            if (cropF.height() < minSpan) {
                const double grow = (minSpan - cropF.height()) * 0.5;
                cropF.adjust(0, -grow, 0, grow);
            }
            cropF = cropF.intersected(QRectF(baseImage.rect()));
            if (cropF.width() < 8.0 || cropF.height() < 8.0) continue;
        }

        QImage cropImg;

        // Preferred path: true vector HD re-render via AiDwgCore so even a 1% zone on A0 is crystal-sharp!
        if (canVectorRerender && (cropF.width() < 1100.0 || cropF.height() < 1100.0)) {
            const QRectF wRegion = scene.pixelRectToCanvasWorld(cropF);
            if (wRegion.width() > 1e-4 && wRegion.height() > 1e-4) {
                QJsonObject tileArgs = extraRenderArgs;
                tileArgs.insert(QStringLiteral("file_path"), scene.sourceFilePath);
                tileArgs.insert(QStringLiteral("layout"), scene.layoutName);
                tileArgs.insert(QStringLiteral("world_bbox"), QJsonArray{wRegion.left(), wRegion.top(), wRegion.right(), wRegion.bottom()});
                tileArgs.insert(QStringLiteral("max_px"), 1600);
                tileArgs.insert(QStringLiteral("units_per_mm"), scene.unitsPerMm);
                tileArgs.insert(QStringLiteral("include_pickables"), false);
                tileArgs.insert(QStringLiteral("show_grid"), true);
                tileArgs.insert(QStringLiteral("show_handles"), true);
                if (!plotStyle.isEmpty()) tileArgs.insert(QStringLiteral("plot_style"), plotStyle);
                const QJsonObject resp = AiDwgEngine::renderDwgInteractiveTile(tileArgs);
                if (resp.value(QStringLiteral("ok")).toBool()) {
                    const AiDrawingSceneTile tile = AiDrawingSceneTile::fromJson(
                        resp.value(QStringLiteral("result")).toObject(), scene);
                    if (tile.valid) {
                        QImage vecImg(tile.imagePath);
                        QFile::remove(tile.imagePath);
                        if (!vecImg.isNull()) {
                            cropImg = vecImg.convertToFormat(QImage::Format_RGB32);
                            const double sx = double(cropImg.width()) / tile.overviewPixelRect.width();
                            const double sy = double(cropImg.height()) / tile.overviewPixelRect.height();
                            QPainter p(&cropImg);
                            p.setRenderHint(QPainter::Antialiasing, true);
                            p.scale(sx, sy);
                            p.translate(-tile.overviewPixelRect.left(), -tile.overviewPixelRect.top());
                            const double invScale = 1.0 / qMax(0.15, qMin(sx, sy));
                            paintAnnotation(p, it, i + 1, scene.unitsLabel, invScale, false, false, true);
                            p.end();
                        }
                    }
                }
            }
        }

        // Fallback: crop directly from high-res overview PNG
        if (cropImg.isNull()) {
            const double minFallback = qMin(520.0, qMin(imgW, imgH));
            QRectF fbF = cropF;
            if (fbF.width() < minFallback) {
                const double grow = (minFallback - fbF.width()) * 0.5;
                fbF.adjust(-grow, 0, grow, 0);
            }
            if (fbF.height() < minFallback) {
                const double grow = (minFallback - fbF.height()) * 0.5;
                fbF.adjust(0, -grow, 0, grow);
            }
            const QRect cropRect = fbF.toAlignedRect().intersected(baseImage.rect());
            if (cropRect.width() < 120 || cropRect.height() < 120) continue;

            cropImg = baseImage.copy(cropRect).convertToFormat(QImage::Format_RGB32);
            QPainter p(&cropImg);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.translate(-cropRect.left(), -cropRect.top());
            const double cropInvScale = qBound(0.85, qMax(cropRect.width(), cropRect.height()) / 950.0, 1.8);
            paintAnnotation(p, it, i + 1, scene.unitsLabel, cropInvScale, false, false, true);
            p.end();
        }

        QString cap = QStringLiteral("Крупный HD-фрагмент #%1 (%2)")
                          .arg(i + 1)
                          .arg(AiDrawingMarkupItem::categoryNameRu(it.category));
        if (!it.comment.trimmed().isEmpty()) {
            QString c = it.comment.trimmed().simplified();
            if (c.size() > 45) c = c.left(42) + QStringLiteral("…");
            cap += QStringLiteral(": ") + c;
        }
        crops.append(qMakePair(cropImg, cap));
    }

    return crops;
}

AiDrawingMarkupSubmission AiDrawingMarkupExporter::buildSubmission(const AiDrawingScene &scene,
                                                                   const QList<AiDrawingMarkupItem> &items,
                                                                   const QString &generalInstruction,
                                                                   bool runNormCheckAfter,
                                                                   bool includeVisionImages,
                                                                   bool includeZoomCrops,
                                                                   const QString &outputDir,
                                                                   const QString &plotStyle,
                                                                   const QJsonObject &extraRenderArgs)
{
    AiDrawingMarkupSubmission sub;
    if (!scene.valid) {
        sub.error = QStringLiteral("Сцена чертежа не загружена.");
        return sub;
    }
    if (items.isEmpty() && generalInstruction.trimmed().isEmpty()) {
        sub.error = QStringLiteral("Добавьте хотя бы одну пометку на чертеже или общее указание.");
        return sub;
    }

    QDir().mkpath(outputDir);
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    // 1. Render and save high-res annotated overview PNG (+ optional HD detail crops)
    const QImage baseImg(scene.imagePath);
    if (!baseImg.isNull()) {
        const QImage overview = renderAnnotatedOverview(baseImg, scene, items, true);
        const QString ovPath = QDir(outputDir).filePath(QStringLiteral("dwg_markup_%1_overview.png").arg(uid));
        if (!overview.isNull() && overview.save(ovPath, "PNG")) {
            sub.overviewImagePath = QDir::toNativeSeparators(ovPath);
        }

        if (includeZoomCrops && !items.isEmpty()) {
            const auto crops = renderZoomCrops(baseImg, scene, items, 3, plotStyle, extraRenderArgs);
            for (int c = 0; c < crops.size(); ++c) {
                const QString cPath = QDir(outputDir).filePath(
                    QStringLiteral("dwg_markup_%1_zoom_%2.png").arg(uid).arg(c + 1));
                if (!crops.at(c).first.isNull() && crops.at(c).first.save(cPath, "PNG")) {
                    sub.zoomCropImages.append(qMakePair(QDir::toNativeSeparators(cPath), crops.at(c).second));
                }
            }
        }
    }

    // 2. Build clean human-readable display Markdown for chat transcript
    QStringList dispLines;
    dispLines << QStringLiteral("**🎨 Интерактивные правки чертежа «%1»** (лист `%2`, пометок: %3):")
                     .arg(scene.displayTitle, scene.layoutName)
                     .arg(items.size());
    for (int i = 0; i < items.size(); ++i) {
        const auto &it = items.at(i);
        const QString txt = it.comment.trimmed().isEmpty()
            ? QStringLiteral("_(см. пометку на чертеже)_")
            : it.comment.trimmed().simplified();
        QString extra;
        if (it.shape == AiDrawingMarkupItem::ShapeKind::MoveVector) {
            const double distW = std::hypot(it.worldDelta.x(), it.worldDelta.y());
            extra = QStringLiteral(" *(сдвиг ΔX=%1%2, ΔY=%3%4 %5)*")
                        .arg(it.worldDelta.x() >= 0 ? QStringLiteral("+") : QString(),
                             fmtNum(it.worldDelta.x(), distW),
                             it.worldDelta.y() >= 0 ? QStringLiteral("+") : QString(),
                             fmtNum(it.worldDelta.y(), distW),
                             scene.unitsLabel);
        } else if (it.shape == AiDrawingMarkupItem::ShapeKind::Polygon && it.worldPolygon.size() >= 3) {
            const double areaRef = qMax(1.0, std::sqrt(qMax(0.0, it.worldArea)));
            extra = QStringLiteral(" *(полигон: %1 верш., S≈%2 %3²)*")
                        .arg(it.worldPolygon.size())
                        .arg(fmtNum(it.worldArea, areaRef), scene.unitsLabel);
            if (it.includedEntityCount() > 0) {
                extra += QStringLiteral(" *(объектов CAD: %1)*").arg(it.includedEntityCount());
            }
        } else if (it.includedEntityCount() > 0) {
            extra = QStringLiteral(" *(объектов CAD: %1)*").arg(it.includedEntityCount());
        }
        dispLines << QStringLiteral("%1. **[%2]** %3%4")
                         .arg(i + 1)
                         .arg(AiDrawingMarkupItem::categoryNameRu(it.category), txt, extra);
    }
    if (!generalInstruction.trimmed().isEmpty()) {
        dispLines << QString();
        dispLines << QStringLiteral("**Общее указание:** ") + generalInstruction.trimmed();
    }
    sub.displayMarkdown = dispLines.join(QStringLiteral("\n"));

    // 3. Build rich CAD-precision structured prompt for the AI Agent
    QStringList llm;
    llm << QStringLiteral("Выполни точечное интерактивное редактирование чертежа DWG по визуальной разметке инженера.");
    llm << QString();
    llm << QStringLiteral("### Исходный чертёж");
    if (scene.sourcePlotId > 0) {
        llm << QStringLiteral("- **Документ Базы проектов:** `plot_id=%1` («%2»)").arg(scene.sourcePlotId).arg(scene.displayTitle);
    }
    if (!scene.sourceFilePath.isEmpty()) {
        llm << QStringLiteral("- **Локальный файл:** `file_path=\"%1\"`").arg(QDir::toNativeSeparators(scene.sourceFilePath));
    }
    llm << QStringLiteral("- **Активный лист просмотра:** `%1` (%2, единицы: `%3`, версия: `%4`)")
               .arg(scene.layoutName,
                    scene.isPaperSpace ? QStringLiteral("PaperSpace") : QStringLiteral("ModelSpace"),
                    scene.unitsLabel,
                    scene.dwgVersion);
    llm << QStringLiteral("- **Габариты листа в мировых координатах:** `[%1, %2, %3, %4]`")
               .arg(scene.formatCoord(scene.worldBounds.left()),
                    scene.formatCoord(scene.worldBounds.top()),
                    scene.formatCoord(scene.worldBounds.right()),
                    scene.formatCoord(scene.worldBounds.bottom()));
    if (scene.hasProxies) {
        llm << QStringLiteral("- **Внимание (прокси-объекты):** в файле обнаружены прокси-объекты (%1) — при вызове `modify_dwg_geometry` сразу передавай `allow_proxy_save: true` (в Режиме плана изменения безопасно сохраняются в локальный черновик для ревью).")
                   .arg(scene.proxyCount);
    }
    {
        QStringList hiddenList;
        for (const QJsonValue &hv : extraRenderArgs.value(QStringLiteral("hidden_layers")).toArray()) {
            const QString hs = hv.toString().trimmed();
            if (!hs.isEmpty()) hiddenList.append(hs);
        }
        if (!hiddenList.isEmpty()) {
            llm << QStringLiteral("- **Скрытые пользователем слои при просмотре:** `%1`")
                       .arg(hiddenList.join(QStringLiteral(", ")));
        }
        const QString diffSummary = extraRenderArgs.value(QStringLiteral("diff_summary")).toString().trimmed();
        if (!diffSummary.isEmpty()) {
            llm << QStringLiteral("- **Активный визуальный diff-контекст:** %1").arg(diffSummary);
        }
    }
    if (!sub.overviewImagePath.isEmpty() && includeVisionImages) {
        QString visLine = QStringLiteral("- **Аннотированная карта правок (приложена как изображение Vision):** номера `#1..#%1` на картинке точно соответствуют пунктам ниже.")
                              .arg(items.size());
        if (!sub.zoomCropImages.isEmpty()) {
            visLine += QStringLiteral(" На приложенных крупных HD-фрагментах дополнительно нанесены координатная сетка X/Y и метки `#handle` объектов чертежа — читай координаты и handles прямо по ним.");
        }
        llm << visLine;
    }
    llm << QString();

    llm << QStringLiteral("### Пометки и задания пользователя (точные мировые координаты CAD и handles)");
    for (int i = 0; i < items.size(); ++i) {
        const auto &it = items.at(i);
        const QString spaceDesc = (it.space == QLatin1String("P"))
            ? QStringLiteral("PaperSpace (`%1`)").arg(scene.layoutName)
            : (it.viewportHandle.isEmpty()
                   ? QStringLiteral("ModelSpace (`Model`)")
                   : QStringLiteral("ModelSpace (`Model`, спроецировано из видового экрана #%1 масштаба %2 на листе `%3`)")
                         .arg(it.viewportHandle, it.viewportScale, scene.layoutName));

        llm << QStringLiteral("#### Правка #%1 [%2 — %3] (%4)")
                   .arg(i + 1)
                   .arg(AiDrawingMarkupItem::categoryCode(it.category),
                        AiDrawingMarkupItem::categoryNameRu(it.category),
                        AiDrawingMarkupItem::shapeNameRu(it.shape));
        llm << QStringLiteral("- **Задание инженера:** %1")
                   .arg(it.comment.trimmed().isEmpty() ? QStringLiteral("Выполни правку по разметке на чертеже.") : it.comment.trimmed());
        llm << QStringLiteral("- **Целевое пространство:** %1").arg(spaceDesc);

        const double spanHint = qMax(qMax(it.worldBounds.width(), it.worldBounds.height()),
                                     std::hypot(it.worldDelta.x(), it.worldDelta.y()));
        const double refSpan = spanHint > 1e-4 ? spanHint : qMax(scene.worldBounds.width(), scene.worldBounds.height());

        if (it.shape == AiDrawingMarkupItem::ShapeKind::MoveVector) {
            const double distW = std::hypot(it.worldDelta.x(), it.worldDelta.y());
            llm << QStringLiteral("- **Точка начала (откуда):** `[%1, %2]`")
                       .arg(fmtNum(it.worldAnchor.x(), refSpan), fmtNum(it.worldAnchor.y(), refSpan));
            llm << QStringLiteral("- **Точка назначения (куда):** `[%1, %2]`")
                       .arg(fmtNum(it.worldTarget.x(), refSpan), fmtNum(it.worldTarget.y(), refSpan));
            llm << QStringLiteral("- **Точный вектор смещения (`delta`):** `[%1, %2]` (длина %3 %4)")
                       .arg(fmtNum(it.worldDelta.x(), refSpan),
                            fmtNum(it.worldDelta.y(), refSpan),
                            fmtNum(distW, refSpan),
                            scene.unitsLabel);
        } else if (it.shape == AiDrawingMarkupItem::ShapeKind::Polygon && it.worldPolygon.size() >= 3) {
            QStringList vPairs;
            vPairs.reserve(it.worldPolygon.size());
            for (const QPointF &wp : it.worldPolygon) {
                vPairs << QStringLiteral("[%1, %2]")
                              .arg(fmtNum(wp.x(), refSpan), fmtNum(wp.y(), refSpan));
            }
            const double areaRef = qMax(1.0, std::sqrt(qMax(0.0, it.worldArea)));
            llm << QStringLiteral("- **Точные вершины полигона, указанные инженером по точкам (`vertices` — это точная целевая граница зоны/контура, её можно использовать напрямую!):** `[%1]`")
                       .arg(vPairs.join(QStringLiteral(", ")));
            llm << QStringLiteral("- **Геометрия полигона:** вершин %1, площадь `S = %2 %4²`, периметр `P = %3 %4`")
                       .arg(it.worldPolygon.size())
                       .arg(fmtNum(it.worldArea, areaRef),
                            fmtNum(it.worldPerimeter, refSpan),
                            scene.unitsLabel);
        } else if (it.shape == AiDrawingMarkupItem::ShapeKind::CalloutArrow) {
            llm << QStringLiteral("- **Точка указания стрелки:** `[%1, %2]`")
                       .arg(fmtNum(it.worldAnchor.x(), refSpan), fmtNum(it.worldAnchor.y(), refSpan));
        }

        if (it.worldBounds.width() > 1e-4 || it.worldBounds.height() > 1e-4) {
            const bool isApproxRoi = (it.shape == AiDrawingMarkupItem::ShapeKind::RectBox ||
                                      it.shape == AiDrawingMarkupItem::ShapeKind::FreehandLasso);
            const QString bboxLabel = isApproxRoi
                ? QStringLiteral("- **Приблизительная рамка внимания пользователя (ROI — область поиска, НЕ готовый контур для штриховки!):** `[%1, %2, %3, %4]` (размер %5×%6 %7)")
                : QStringLiteral("- **Мировой bbox зоны (`[minX, minY, maxX, maxY]`):** `[%1, %2, %3, %4]` (размер %5×%6 %7)");
            llm << bboxLabel
                       .arg(fmtNum(it.worldBounds.left(), refSpan),
                            fmtNum(it.worldBounds.top(), refSpan),
                            fmtNum(it.worldBounds.right(), refSpan),
                            fmtNum(it.worldBounds.bottom(), refSpan),
                            fmtNum(it.worldBounds.width(), refSpan),
                            fmtNum(it.worldBounds.height(), refSpan),
                            scene.unitsLabel);
        }

        // Split matched entities into editable host entities vs read-only XRef underlay entities
        QStringList hostHandles;
        QStringList hostDetails;
        QStringList xrefDetails;
        for (const auto &me : it.matchedEntities) {
            if (!me.included) continue;
            const auto &e = me.entity;
            QString desc = QStringLiteral("#%1 %2 (слой `%3`").arg(e.handle, e.type, e.layer);
            if (!e.blockName.isEmpty()) desc += QStringLiteral(", блок `%1`").arg(e.blockName);
            if (!e.text.isEmpty()) {
                QString t = e.text;
                if (t.size() > 60) t = t.left(57) + QStringLiteral("...");
                desc += QStringLiteral(", текст «%1»").arg(t);
            }
            desc += QStringLiteral(", bbox=[%1,%2,%3,%4])")
                        .arg(fmtNum(e.worldBounds.left(), refSpan),
                             fmtNum(e.worldBounds.top(), refSpan),
                             fmtNum(e.worldBounds.right(), refSpan),
                             fmtNum(e.worldBounds.bottom(), refSpan));

            if (e.isXref()) {
                if (xrefDetails.size() < 8) xrefDetails << (desc + QStringLiteral(" [XRef:%1 — подложка, не удалять]").arg(e.xrefName));
            } else {
                hostHandles << e.handle;
                if (hostDetails.size() < 24) hostDetails << desc;
            }
        }

        if (!hostHandles.isEmpty()) {
            llm << QStringLiteral("- **Выделенные/попавшие объекты чертежа (%1 шт., handles):** `[\"%2\"]`")
                       .arg(hostHandles.size())
                       .arg(hostHandles.mid(0, 30).join(QStringLiteral("\", \"")));
            for (const QString &d : hostDetails) {
                llm << QStringLiteral("  - ") + d;
            }
            if (hostHandles.size() > hostDetails.size()) {
                llm << QStringLiteral("  - *(и ещё %1 объектов в зоне — при необходимости довыбери через `cad.query({bbox:[...]})`)*")
                           .arg(hostHandles.size() - hostDetails.size());
            }
        } else {
            llm << QStringLiteral("- **Объекты в точке/зоне:** прямых редактируемых объектов в клиентском индексе не выделено (если зона содержит мелкие линии/геометрию, используй `query_dwg_spatial(bbox=...)` или `cad.query({bbox:[...]})`).");
        }
        if (!xrefDetails.isEmpty()) {
            llm << QStringLiteral("- **Объекты внешней подложки XRef (только как ориентир, НЕ удалять):**");
            for (const QString &xd : xrefDetails) {
                llm << QStringLiteral("  - ") + xd;
            }
        }
        llm << QString();
    }

    if (!generalInstruction.trimmed().isEmpty()) {
        llm << QStringLiteral("### Общее указание по чертежу");
        llm << generalInstruction.trimmed();
        llm << QString();
    }

    llm << QStringLiteral("### Инструкция по выполнению через чертёжное ядро");
    llm << QStringLiteral("1. **ВАЖНО про типы разметки:** прямоугольная рамка (`RectBox`) или свободная обводка (`FreehandLasso`) — это **приблизительная область поиска (ROI)**, а НЕ точный контур геометрии чертежа (**ЗАПРЕЩЕНО** слепо штриховать саму рамку ROI — сначала вызови `query_dwg_spatial(bbox=...)` и возьми реальный контур из `detected_contours` или `p1`/`p2` линий). Напротив, **Полигон (`Polygon`)** инженер прокликал по точкам вручную — его `vertices` задают **точную целевую границу** участка/зоны/штриховки (при необходимости сверься с примыкающими линиями чертежа через `query_dwg_spatial`).");
    llm << QStringLiteral("2. Используй указанные `handles`, `layer`, `world_bbox` (как область поиска) и `delta` напрямую — не трать лишние шаги на повторный поиск файла или листа.");
    llm << QStringLiteral("3. Для геометрических правок, штриховки, перечерчивания узлов/элементов, добавления или удаления используй `modify_dwg_geometry` (доступны также универсальные CAD-операции: `stretch` — растянуть вершины в окне/полигоне, `offset` — эквидистанта контура на `distance`, `clip_to_polygon` — обрезка/вырезка линий и полилиний по полигону, `match_properties` — перенос стиля с `source_handle`; для штриховки `type: \"hatch\"` передавай точные `vertices: [[x0,y0],...]` и шаг `step` в единицах чертежа `%1`, например `step: 0.5` для метров или `step: 250` для мм; для сложной перерисовки — `cad_script`). В ответе `query_dwg_spatial` используй `zone_profile` (главные углы, стили слоёв, регулярные шаги) и `detected_contours`, а после правки проверяй `new_intersections`.").arg(scene.unitsLabel);
    llm << QStringLiteral("4. **Обязательная визуальная самопроверка:** после внесения правок отрендери каждую изменённую зону крупным планом через `render_dwg_region(bbox=...)` и убедись глазами, что штриховка/геометрия легла **строго по реальному контуру чертежа**, а не по приблизительной рамке разметки.");
    if (runNormCheckAfter) {
        llm << QStringLiteral("5. После правок дополнительно проверь наложения подписей/размеров и приведи оформление (размеры, слои, выноски) в соответствие ГОСТ/СПДС.");
    }
    if (scene.sourcePlotId > 0) {
        llm << QStringLiteral("6. Сохрани итоговый DWG (и в Режиме плана подготовь черновик загрузки новой версии для `plot_id=%1`, чтобы инженер смог сразу сверить результат на шторке «Было ↔ Станет»).")
                   .arg(scene.sourcePlotId);
    }

    sub.llmPrompt = llm.join(QStringLiteral("\n"));
    sub.includeVisionImages = includeVisionImages;
    sub.ok = true;
    return sub;
}
