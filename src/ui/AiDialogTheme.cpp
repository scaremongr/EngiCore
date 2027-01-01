#include "AiDialogTheme.h"
#include "AiHostBridge.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHeaderView>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QPushButton>
#include <QPolygonF>
#include <QRectF>
#include <QStyle>
#include <QTabBar>
#include <QTableWidget>
#include <QTabWidget>
#include <QToolButton>
#include <QWidget>
#include <cmath>
#include <mutex>

namespace {

void paintVectorGlyph(QPainter &p, AiIcon id, const QColor &col, qreal s)
{
    const qreal lw = qMax<qreal>(1.3, s * 0.105);
    QPen pen(col, lw, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    auto pt = [s](qreal x, qreal y) { return QPointF(x * s, y * s); };
    auto rect = [s](qreal x, qreal y, qreal w, qreal h) { return QRectF(x * s, y * s, w * s, h * s); };

    switch (id) {
    case AiIcon::Models: {
        // Layered diamond stack (AI models)
        QPainterPath top;
        top.moveTo(pt(0.50, 0.14));
        top.lineTo(pt(0.88, 0.34));
        top.lineTo(pt(0.50, 0.54));
        top.lineTo(pt(0.12, 0.34));
        top.closeSubpath();
        p.drawPath(top);
        QPainterPath mid;
        mid.moveTo(pt(0.12, 0.52));
        mid.lineTo(pt(0.50, 0.72));
        mid.lineTo(pt(0.88, 0.52));
        p.drawPath(mid);
        QPainterPath bot;
        bot.moveTo(pt(0.12, 0.69));
        bot.lineTo(pt(0.50, 0.89));
        bot.lineTo(pt(0.88, 0.69));
        p.drawPath(bot);
        break;
    }
    case AiIcon::Shield: {
        QPainterPath sh;
        sh.moveTo(pt(0.50, 0.10));
        sh.lineTo(pt(0.84, 0.24));
        sh.lineTo(pt(0.84, 0.50));
        sh.quadTo(pt(0.84, 0.76), pt(0.50, 0.91));
        sh.quadTo(pt(0.16, 0.76), pt(0.16, 0.50));
        sh.lineTo(pt(0.16, 0.24));
        sh.closeSubpath();
        p.drawPath(sh);
        p.drawLine(pt(0.36, 0.50), pt(0.46, 0.60));
        p.drawLine(pt(0.46, 0.60), pt(0.66, 0.40));
        break;
    }
    case AiIcon::ChatAgent: {
        QPainterPath bub;
        bub.addRoundedRect(rect(0.12, 0.16, 0.76, 0.52), s * 0.12, s * 0.12);
        p.drawPath(bub);
        p.drawLine(pt(0.30, 0.68), pt(0.24, 0.86));
        p.drawLine(pt(0.24, 0.86), pt(0.46, 0.68));
        p.drawLine(pt(0.30, 0.36), pt(0.70, 0.36));
        p.drawLine(pt(0.30, 0.50), pt(0.56, 0.50));
        break;
    }
    case AiIcon::Globe: {
        p.drawEllipse(rect(0.12, 0.12, 0.76, 0.76));
        p.drawEllipse(rect(0.32, 0.12, 0.36, 0.76));
        p.drawLine(pt(0.14, 0.38), pt(0.86, 0.38));
        p.drawLine(pt(0.14, 0.62), pt(0.86, 0.62));
        break;
    }
    case AiIcon::FolderBan: {
        QPainterPath fld;
        fld.moveTo(pt(0.12, 0.26));
        fld.lineTo(pt(0.40, 0.26));
        fld.lineTo(pt(0.48, 0.35));
        fld.lineTo(pt(0.88, 0.35));
        fld.lineTo(pt(0.88, 0.82));
        fld.lineTo(pt(0.12, 0.82));
        fld.closeSubpath();
        p.drawPath(fld);
        p.drawLine(pt(0.38, 0.52), pt(0.62, 0.72));
        p.drawLine(pt(0.62, 0.52), pt(0.38, 0.72));
        break;
    }
    case AiIcon::Server: {
        p.drawRoundedRect(rect(0.14, 0.14, 0.72, 0.28), s * 0.08, s * 0.08);
        p.drawRoundedRect(rect(0.14, 0.56, 0.72, 0.28), s * 0.08, s * 0.08);
        p.setBrush(col);
        p.drawEllipse(rect(0.26, 0.24, 0.08, 0.08));
        p.drawEllipse(rect(0.26, 0.66, 0.08, 0.08));
        p.setBrush(Qt::NoBrush);
        p.drawLine(pt(0.46, 0.28), pt(0.74, 0.28));
        p.drawLine(pt(0.46, 0.70), pt(0.74, 0.70));
        break;
    }
    case AiIcon::Activity: {
        QPainterPath wave;
        wave.moveTo(pt(0.10, 0.54));
        wave.lineTo(pt(0.28, 0.54));
        wave.lineTo(pt(0.40, 0.20));
        wave.lineTo(pt(0.58, 0.82));
        wave.lineTo(pt(0.70, 0.44));
        wave.lineTo(pt(0.78, 0.54));
        wave.lineTo(pt(0.90, 0.54));
        p.drawPath(wave);
        break;
    }
    case AiIcon::Book: {
        QPainterPath bk;
        bk.addRoundedRect(rect(0.18, 0.12, 0.64, 0.76), s * 0.08, s * 0.08);
        p.drawPath(bk);
        p.drawLine(pt(0.32, 0.12), pt(0.32, 0.88));
        p.drawLine(pt(0.44, 0.34), pt(0.70, 0.34));
        p.drawLine(pt(0.44, 0.50), pt(0.68, 0.50));
        break;
    }
    case AiIcon::Clock: {
        p.drawEllipse(rect(0.12, 0.12, 0.76, 0.76));
        p.drawLine(pt(0.50, 0.28), pt(0.50, 0.52));
        p.drawLine(pt(0.50, 0.52), pt(0.68, 0.62));
        break;
    }
    case AiIcon::Plus: {
        p.drawLine(pt(0.50, 0.20), pt(0.50, 0.80));
        p.drawLine(pt(0.20, 0.50), pt(0.80, 0.50));
        break;
    }
    case AiIcon::Copy: {
        p.drawRoundedRect(rect(0.34, 0.34, 0.50, 0.52), s * 0.08, s * 0.08);
        QPainterPath back;
        back.moveTo(pt(0.26, 0.66));
        back.lineTo(pt(0.18, 0.66));
        back.lineTo(pt(0.18, 0.16));
        back.lineTo(pt(0.66, 0.16));
        back.lineTo(pt(0.66, 0.26));
        p.drawPath(back);
        break;
    }
    case AiIcon::Trash: {
        p.drawLine(pt(0.18, 0.28), pt(0.82, 0.28));
        p.drawLine(pt(0.38, 0.28), pt(0.38, 0.16));
        p.drawLine(pt(0.38, 0.16), pt(0.62, 0.16));
        p.drawLine(pt(0.62, 0.16), pt(0.62, 0.28));
        QPainterPath bin;
        bin.moveTo(pt(0.26, 0.28));
        bin.lineTo(pt(0.30, 0.84));
        bin.lineTo(pt(0.70, 0.84));
        bin.lineTo(pt(0.74, 0.28));
        p.drawPath(bin);
        p.drawLine(pt(0.43, 0.44), pt(0.43, 0.70));
        p.drawLine(pt(0.57, 0.44), pt(0.57, 0.70));
        break;
    }
    case AiIcon::Star: {
        QPolygonF star;
        const qreal cx = 0.50 * s, cy = 0.52 * s;
        const qreal ro = 0.38 * s, ri = 0.17 * s;
        for (int i = 0; i < 10; ++i) {
            const qreal ang = (-90.0 + i * 36.0) * 3.14159265358979323846 / 180.0;
            const qreal r = (i % 2 == 0) ? ro : ri;
            star << QPointF(cx + r * std::cos(ang), cy + r * std::sin(ang));
        }
        p.drawPolygon(star);
        break;
    }
    case AiIcon::ArrowUp: {
        p.drawLine(pt(0.50, 0.80), pt(0.50, 0.22));
        p.drawLine(pt(0.26, 0.46), pt(0.50, 0.22));
        p.drawLine(pt(0.74, 0.46), pt(0.50, 0.22));
        break;
    }
    case AiIcon::ArrowDown: {
        p.drawLine(pt(0.50, 0.20), pt(0.50, 0.78));
        p.drawLine(pt(0.26, 0.54), pt(0.50, 0.78));
        p.drawLine(pt(0.74, 0.54), pt(0.50, 0.78));
        break;
    }
    case AiIcon::Refresh: {
        p.drawArc(rect(0.16, 0.16, 0.68, 0.68), 40 * 16, 285 * 16);
        p.drawLine(pt(0.78, 0.16), pt(0.78, 0.38));
        p.drawLine(pt(0.56, 0.38), pt(0.78, 0.38));
        break;
    }
    case AiIcon::Check: {
        p.drawLine(pt(0.18, 0.52), pt(0.40, 0.74));
        p.drawLine(pt(0.40, 0.74), pt(0.84, 0.28));
        break;
    }
    case AiIcon::Eye: {
        QPainterPath eye;
        eye.moveTo(pt(0.10, 0.50));
        eye.quadTo(pt(0.50, 0.14), pt(0.90, 0.50));
        eye.quadTo(pt(0.50, 0.86), pt(0.10, 0.50));
        p.drawPath(eye);
        p.drawEllipse(rect(0.38, 0.38, 0.24, 0.24));
        break;
    }
    case AiIcon::EyeOff: {
        QPainterPath eye;
        eye.moveTo(pt(0.10, 0.50));
        eye.quadTo(pt(0.50, 0.16), pt(0.90, 0.50));
        eye.quadTo(pt(0.50, 0.84), pt(0.10, 0.50));
        p.drawPath(eye);
        p.drawLine(pt(0.16, 0.18), pt(0.84, 0.82));
        break;
    }
    case AiIcon::Search: {
        p.drawEllipse(rect(0.14, 0.14, 0.52, 0.52));
        p.drawLine(pt(0.58, 0.58), pt(0.86, 0.86));
        break;
    }
    case AiIcon::Download: {
        p.drawLine(pt(0.50, 0.16), pt(0.50, 0.64));
        p.drawLine(pt(0.30, 0.44), pt(0.50, 0.64));
        p.drawLine(pt(0.70, 0.44), pt(0.50, 0.64));
        p.drawLine(pt(0.18, 0.80), pt(0.82, 0.80));
        break;
    }
    case AiIcon::Play: {
        QPolygonF tri;
        tri << pt(0.28, 0.18) << pt(0.82, 0.50) << pt(0.28, 0.82);
        p.setBrush(col);
        p.drawPolygon(tri);
        break;
    }
    case AiIcon::Beaker: {
        QPainterPath fl;
        fl.moveTo(pt(0.36, 0.16));
        fl.lineTo(pt(0.64, 0.16));
        fl.moveTo(pt(0.41, 0.16));
        fl.lineTo(pt(0.41, 0.42));
        fl.lineTo(pt(0.18, 0.82));
        fl.lineTo(pt(0.82, 0.82));
        fl.lineTo(pt(0.59, 0.42));
        fl.lineTo(pt(0.59, 0.16));
        p.drawPath(fl);
        p.drawLine(pt(0.30, 0.62), pt(0.70, 0.62));
        break;
    }
    case AiIcon::Lock: {
        p.drawRoundedRect(rect(0.20, 0.44, 0.60, 0.42), s * 0.08, s * 0.08);
        p.drawArc(rect(0.31, 0.14, 0.38, 0.46), 0, 180 * 16);
        break;
    }
    case AiIcon::Building: {
        p.drawRect(rect(0.18, 0.14, 0.46, 0.72));
        p.drawLine(pt(0.64, 0.42), pt(0.84, 0.42));
        p.drawLine(pt(0.84, 0.42), pt(0.84, 0.86));
        p.drawLine(pt(0.12, 0.86), pt(0.88, 0.86));
        p.drawLine(pt(0.30, 0.30), pt(0.36, 0.30));
        p.drawLine(pt(0.46, 0.30), pt(0.52, 0.30));
        p.drawLine(pt(0.30, 0.48), pt(0.36, 0.48));
        p.drawLine(pt(0.46, 0.48), pt(0.52, 0.48));
        p.drawLine(pt(0.36, 0.86), pt(0.36, 0.68));
        p.drawLine(pt(0.46, 0.86), pt(0.46, 0.68));
        break;
    }
    case AiIcon::Home: {
        QPainterPath roof;
        roof.moveTo(pt(0.12, 0.48));
        roof.lineTo(pt(0.50, 0.16));
        roof.lineTo(pt(0.88, 0.48));
        p.drawPath(roof);
        QPainterPath body;
        body.moveTo(pt(0.22, 0.44));
        body.lineTo(pt(0.22, 0.84));
        body.lineTo(pt(0.78, 0.84));
        body.lineTo(pt(0.78, 0.44));
        p.drawPath(body);
        p.drawRect(rect(0.42, 0.60, 0.16, 0.24));
        break;
    }
    case AiIcon::Cloud: {
        QPainterPath cl;
        cl.moveTo(pt(0.26, 0.72));
        cl.quadTo(pt(0.08, 0.72), pt(0.12, 0.52));
        cl.quadTo(pt(0.14, 0.38), pt(0.28, 0.40));
        cl.quadTo(pt(0.36, 0.18), pt(0.58, 0.22));
        cl.quadTo(pt(0.74, 0.26), pt(0.76, 0.44));
        cl.quadTo(pt(0.92, 0.46), pt(0.88, 0.64));
        cl.quadTo(pt(0.86, 0.72), pt(0.72, 0.72));
        cl.closeSubpath();
        p.drawPath(cl);
        break;
    }
    case AiIcon::Terminal: {
        p.drawRoundedRect(rect(0.12, 0.18, 0.76, 0.64), s * 0.10, s * 0.10);
        p.drawLine(pt(0.28, 0.38), pt(0.44, 0.50));
        p.drawLine(pt(0.44, 0.50), pt(0.28, 0.62));
        p.drawLine(pt(0.52, 0.62), pt(0.72, 0.62));
        break;
    }
    case AiIcon::Sliders: {
        p.drawLine(pt(0.14, 0.28), pt(0.86, 0.28));
        p.drawLine(pt(0.14, 0.50), pt(0.86, 0.50));
        p.drawLine(pt(0.14, 0.72), pt(0.86, 0.72));
        p.setBrush(col);
        p.drawEllipse(rect(0.28, 0.20, 0.16, 0.16));
        p.drawEllipse(rect(0.56, 0.42, 0.16, 0.16));
        p.drawEllipse(rect(0.34, 0.64, 0.16, 0.16));
        break;
    }
    case AiIcon::Close: {
        p.drawLine(pt(0.24, 0.24), pt(0.76, 0.76));
        p.drawLine(pt(0.76, 0.24), pt(0.24, 0.76));
        break;
    }
    case AiIcon::Edit: {
        QPainterPath pn;
        pn.moveTo(pt(0.20, 0.80));
        pn.lineTo(pt(0.26, 0.58));
        pn.lineTo(pt(0.68, 0.16));
        pn.lineTo(pt(0.84, 0.32));
        pn.lineTo(pt(0.42, 0.74));
        pn.closeSubpath();
        p.drawPath(pn);
        break;
    }
    case AiIcon::FileText: {
        QPainterPath doc;
        doc.moveTo(pt(0.22, 0.12));
        doc.lineTo(pt(0.60, 0.12));
        doc.lineTo(pt(0.78, 0.30));
        doc.lineTo(pt(0.78, 0.88));
        doc.lineTo(pt(0.22, 0.88));
        doc.closeSubpath();
        p.drawPath(doc);
        p.drawLine(pt(0.34, 0.46), pt(0.66, 0.46));
        p.drawLine(pt(0.34, 0.60), pt(0.66, 0.60));
        p.drawLine(pt(0.34, 0.74), pt(0.54, 0.74));
        break;
    }
    case AiIcon::Folder: {
        QPainterPath fld;
        fld.moveTo(pt(0.12, 0.26));
        fld.lineTo(pt(0.40, 0.26));
        fld.lineTo(pt(0.48, 0.36));
        fld.lineTo(pt(0.88, 0.36));
        fld.lineTo(pt(0.88, 0.82));
        fld.lineTo(pt(0.12, 0.82));
        fld.closeSubpath();
        p.drawPath(fld);
        break;
    }
    case AiIcon::Pause: {
        p.setBrush(col);
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(rect(0.24, 0.18, 0.19, 0.64), s * 0.05, s * 0.05);
        p.drawRoundedRect(rect(0.57, 0.18, 0.19, 0.64), s * 0.05, s * 0.05);
        break;
    }
    case AiIcon::Stop: {
        p.setBrush(col);
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(rect(0.22, 0.22, 0.56, 0.56), s * 0.09, s * 0.09);
        break;
    }
    case AiIcon::Bolt: {
        QPolygonF z;
        z << pt(0.56, 0.10) << pt(0.20, 0.55) << pt(0.48, 0.55)
          << pt(0.42, 0.90) << pt(0.80, 0.44) << pt(0.52, 0.44);
        p.setBrush(col);
        p.setPen(Qt::NoPen);
        p.drawPolygon(z);
        break;
    }
    case AiIcon::Pin: {
        // Diagonal thumbtack
        p.drawLine(pt(0.18, 0.82), pt(0.42, 0.58));
        QPolygonF head;
        head << pt(0.32, 0.48) << pt(0.52, 0.68) << pt(0.68, 0.46)
             << pt(0.80, 0.36) << pt(0.64, 0.20) << pt(0.54, 0.32);
        p.setBrush(col);
        p.drawPolygon(head);
        break;
    }
    case AiIcon::Broom: {
        // Clean angled broom silhouette
        p.drawLine(pt(0.76, 0.16), pt(0.50, 0.46));
        QPainterPath br;
        br.moveTo(pt(0.42, 0.40));
        br.lineTo(pt(0.62, 0.56));
        br.lineTo(pt(0.40, 0.86));
        br.lineTo(pt(0.16, 0.68));
        br.closeSubpath();
        p.drawPath(br);
        p.drawLine(pt(0.30, 0.58), pt(0.22, 0.72));
        p.drawLine(pt(0.42, 0.66), pt(0.34, 0.80));
        break;
    }
    case AiIcon::Undo: {
        p.drawArc(rect(0.22, 0.30, 0.60, 0.52), -90 * 16, 180 * 16);
        p.drawLine(pt(0.52, 0.30), pt(0.22, 0.30));
        p.drawLine(pt(0.36, 0.15), pt(0.20, 0.30));
        p.drawLine(pt(0.36, 0.45), pt(0.20, 0.30));
        break;
    }
    case AiIcon::ExternalLink: {
        QPainterPath box;
        box.moveTo(pt(0.44, 0.20));
        box.lineTo(pt(0.16, 0.20));
        box.lineTo(pt(0.16, 0.84));
        box.lineTo(pt(0.80, 0.84));
        box.lineTo(pt(0.80, 0.56));
        p.drawPath(box);
        p.drawLine(pt(0.48, 0.52), pt(0.84, 0.16));
        p.drawLine(pt(0.58, 0.16), pt(0.84, 0.16));
        p.drawLine(pt(0.84, 0.16), pt(0.84, 0.42));
        break;
    }
    case AiIcon::ChevronLeft: {
        p.drawLine(pt(0.64, 0.20), pt(0.34, 0.50));
        p.drawLine(pt(0.34, 0.50), pt(0.64, 0.80));
        break;
    }
    case AiIcon::ChevronRight: {
        p.drawLine(pt(0.36, 0.20), pt(0.66, 0.50));
        p.drawLine(pt(0.66, 0.50), pt(0.36, 0.80));
        break;
    }
    case AiIcon::Minus: {
        p.drawLine(pt(0.22, 0.50), pt(0.78, 0.50));
        break;
    }
    case AiIcon::Cube: {
        QPolygonF outer;
        outer << pt(0.50, 0.12) << pt(0.86, 0.31) << pt(0.86, 0.69)
              << pt(0.50, 0.88) << pt(0.14, 0.69) << pt(0.14, 0.31);
        p.drawPolygon(outer);
        p.drawLine(pt(0.14, 0.31), pt(0.50, 0.50));
        p.drawLine(pt(0.86, 0.31), pt(0.50, 0.50));
        p.drawLine(pt(0.50, 0.50), pt(0.50, 0.88));
        break;
    }
    case AiIcon::Columns: {
        p.drawRoundedRect(rect(0.14, 0.18, 0.72, 0.64), s * 0.08, s * 0.08);
        p.drawLine(pt(0.50, 0.18), pt(0.50, 0.82));
        break;
    }
    case AiIcon::Diff: {
        p.drawLine(pt(0.18, 0.34), pt(0.80, 0.34));
        p.drawLine(pt(0.64, 0.19), pt(0.80, 0.34));
        p.drawLine(pt(0.64, 0.49), pt(0.80, 0.34));
        p.drawLine(pt(0.82, 0.66), pt(0.20, 0.66));
        p.drawLine(pt(0.36, 0.51), pt(0.20, 0.66));
        p.drawLine(pt(0.36, 0.81), pt(0.20, 0.66));
        break;
    }
    case AiIcon::MoreHorizontal: {
        p.setBrush(col);
        p.setPen(Qt::NoPen);
        const qreal r = s * 0.075;
        p.drawEllipse(pt(0.24, 0.50), r, r);
        p.drawEllipse(pt(0.50, 0.50), r, r);
        p.drawEllipse(pt(0.76, 0.50), r, r);
        break;
    }
    case AiIcon::Settings: {
        const QPointF c = pt(0.50, 0.50);
        const qreal outerR = s * 0.30;
        const qreal toothR = s * 0.41;
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(c, s * 0.14, s * 0.14);
        p.drawEllipse(c, outerR, outerR);
        constexpr int kTeeth = 8;
        for (int i = 0; i < kTeeth; ++i) {
            const qreal ang = (i * (360.0 / kTeeth)) * 3.14159265358979323846 / 180.0;
            const QPointF p1(c.x() + outerR * std::cos(ang), c.y() + outerR * std::sin(ang));
            const QPointF p2(c.x() + toothR * std::cos(ang), c.y() + toothR * std::sin(ang));
            p.drawLine(p1, p2);
        }
        break;
    }
    case AiIcon::Paperclip: {
        QPainterPath clip;
        clip.moveTo(pt(0.74, 0.44));
        clip.lineTo(pt(0.42, 0.76));
        clip.arcTo(rect(0.18, 0.52, 0.30, 0.30), -135.0, -180.0);
        clip.lineTo(pt(0.68, 0.24));
        clip.arcTo(rect(0.52, 0.14, 0.24, 0.24), 45.0, 180.0);
        clip.lineTo(pt(0.32, 0.62));
        clip.arcTo(rect(0.28, 0.56, 0.16, 0.16), -135.0, 180.0);
        clip.lineTo(pt(0.64, 0.36));
        p.drawPath(clip);
        break;
    }
    }
}

QPixmap renderIconPixmap(AiIcon id, const QColor &col, int logicalSize, qreal dpr)
{
    QPixmap pm(qRound(logicalSize * dpr), qRound(logicalSize * dpr));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    paintVectorGlyph(p, id, col, static_cast<qreal>(logicalSize));
    p.end();
    return pm;
}

struct QssIconAssets {
    QString checkWhite;
    QString chevronLight;
    QString chevronDark;
    QString chevronUpLight;
    QString chevronUpDark;
};

const QssIconAssets &ensureQssIconAssets()
{
    static QssIconAssets sAssets;
    static std::once_flag sOnce;
    std::call_once(sOnce, []() {
        const QString dir = QDir(QDir::tempPath()).filePath(QStringLiteral("aicore_ui_theme_v2"));
        QDir().mkpath(dir);

        auto saveCheck = [&](const QString &path) {
            if (QFileInfo::exists(path)) return path;
            QPixmap pm(24, 24);
            pm.fill(Qt::transparent);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing, true);
            QPen pen(QColor(QStringLiteral("#ffffff")), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            p.drawLine(QPointF(5.0, 12.5), QPointF(10.0, 17.5));
            p.drawLine(QPointF(10.0, 17.5), QPointF(19.0, 7.0));
            p.end();
            pm.save(path, "PNG");
            return path;
        };

        auto saveChevron = [&](const QString &path, const QColor &col, bool up) {
            if (QFileInfo::exists(path)) return path;
            QPixmap pm(20, 20);
            pm.fill(Qt::transparent);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing, true);
            QPen pen(col, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            if (up) {
                p.drawLine(QPointF(5.0, 13.0), QPointF(10.0, 7.5));
                p.drawLine(QPointF(10.0, 7.5), QPointF(15.0, 13.0));
            } else {
                p.drawLine(QPointF(5.0, 7.5), QPointF(10.0, 13.0));
                p.drawLine(QPointF(10.0, 13.0), QPointF(15.0, 7.5));
            }
            p.end();
            pm.save(path, "PNG");
            return path;
        };

        const QColor lightCol(QStringLiteral("#64748b"));
        const QColor darkCol(QStringLiteral("#94a3b8"));
        sAssets.checkWhite = QDir::fromNativeSeparators(saveCheck(dir + QStringLiteral("/check_white.png")));
        sAssets.chevronLight = QDir::fromNativeSeparators(saveChevron(dir + QStringLiteral("/chevron_down_light.png"), lightCol, false));
        sAssets.chevronDark = QDir::fromNativeSeparators(saveChevron(dir + QStringLiteral("/chevron_down_dark.png"), darkCol, false));
        sAssets.chevronUpLight = QDir::fromNativeSeparators(saveChevron(dir + QStringLiteral("/chevron_up_light.png"), lightCol, true));
        sAssets.chevronUpDark = QDir::fromNativeSeparators(saveChevron(dir + QStringLiteral("/chevron_up_dark.png"), darkCol, true));
    });
    return sAssets;
}

} // namespace

bool AiDialogTheme::confirm(QWidget *parent, const QString &title, const QString &whatHappens, const QString &question,
                            const QString &yesText, const QString &noText)
{
    QMessageBox box(QMessageBox::Warning, title, whatHappens, QMessageBox::Yes | QMessageBox::No, parent);
    box.setTextFormat(Qt::PlainText);
    box.setInformativeText(question);
    box.button(QMessageBox::Yes)->setText(yesText);
    box.button(QMessageBox::No)->setText(noText);
    box.setDefaultButton(QMessageBox::No);
    box.setEscapeButton(QMessageBox::No);
    return box.exec() == QMessageBox::Yes;
}

bool AiDialogTheme::isDark(const QWidget *widget)
{
    const auto *h = AiHostRegistry::host();
    if (h && h->themeOverride() == 2) return true;
    if (h && h->themeOverride() == 1) return false;
    return widget && widget->palette().color(QPalette::Window).lightness() < 128;
}

AiDialogPalette AiDialogTheme::palette(bool dark)
{
    if (dark) {
        return AiDialogPalette{
            QColor(QStringLiteral("#0f172a")), // window
            QColor(QStringLiteral("#0b1120")), // sidebar
            QColor(QStringLiteral("#151f32")), // card
            QColor(QStringLiteral("#293548")), // cardBorder
            QColor(QStringLiteral("#0f172a")), // inputBg
            QColor(QStringLiteral("#334155")), // inputBorder
            QColor(QStringLiteral("#2563eb")), // accent
            QColor(QStringLiteral("#3b82f6")), // accentHover
            QColor(QStringLiteral("#1e3a8a")), // accentSoft
            QColor(QStringLiteral("#dbeafe")), // accentText
            QColor(QStringLiteral("#f1f5f9")), // textPrimary
            QColor(QStringLiteral("#cbd5e1")), // textSecondary
            QColor(QStringLiteral("#94a3b8")), // textMuted
            QColor(QStringLiteral("#1e293b")), // divider
            QColor(QStringLiteral("#f87171")), // danger
            QColor(QStringLiteral("#3b1518")), // dangerSoft
            QColor(QStringLiteral("#22c55e")), // success
            QColor(QStringLiteral("#f59e0b")), // warn
            QColor(QStringLiteral("#332208"))  // warnSoft
        };
    }
    return AiDialogPalette{
        QColor(QStringLiteral("#f8fafc")), // window
        QColor(QStringLiteral("#f1f5f9")), // sidebar
        QColor(QStringLiteral("#ffffff")), // card
        QColor(QStringLiteral("#e2e8f0")), // cardBorder
        QColor(QStringLiteral("#ffffff")), // inputBg
        QColor(QStringLiteral("#cbd5e1")), // inputBorder
        QColor(QStringLiteral("#2563eb")), // accent
        QColor(QStringLiteral("#1d4ed8")), // accentHover
        QColor(QStringLiteral("#eff6ff")), // accentSoft
        QColor(QStringLiteral("#1d4ed8")), // accentText
        QColor(QStringLiteral("#0f172a")), // textPrimary
        QColor(QStringLiteral("#334155")), // textSecondary
        QColor(QStringLiteral("#596880")), // textMuted
        QColor(QStringLiteral("#e2e8f0")), // divider
        QColor(QStringLiteral("#b91c1c")), // danger
        QColor(QStringLiteral("#fef2f2")), // dangerSoft
        QColor(QStringLiteral("#15803d")), // success
        QColor(QStringLiteral("#b45309")), // warn
        QColor(QStringLiteral("#fffbeb"))  // warnSoft
    };
}

void AiDialogTheme::ensureFontFallbacks()
{
    static std::once_flag sOnce;
    std::call_once(sOnce, []() {
        QFont::insertSubstitutions(
            QStringLiteral("Segoe UI"),
            {QStringLiteral("Segoe UI Emoji"), QStringLiteral("Segoe UI Symbol")});
        QFont::insertSubstitutions(
            QStringLiteral("monospace"),
            {QStringLiteral("Consolas"), QStringLiteral("Courier New"), QStringLiteral("Segoe UI")});
        QFont::insertSubstitutions(
            QStringLiteral("Courier"),
            {QStringLiteral("Consolas"), QStringLiteral("Courier New")});
#ifdef Q_OS_WIN
        if (QGuiApplication::platformName().compare(QLatin1String("offscreen"), Qt::CaseInsensitive) == 0) {
            auto hasFamily = [](const QString &name) -> bool {
                for (const QString &f : QFontDatabase::families()) {
                    if (f.compare(name, Qt::CaseInsensitive) == 0) return true;
                }
                return false;
            };
            if (!hasFamily(QStringLiteral("Segoe UI")) || !hasFamily(QStringLiteral("Consolas"))) {
                const QString winDir = qEnvironmentVariable("WINDIR", QStringLiteral("C:\\Windows"));
                const QString fontsDir = QDir(winDir).filePath(QStringLiteral("Fonts"));
                const QStringList candidates = {
                    QStringLiteral("segoeui.ttf"),
                    QStringLiteral("segoeuib.ttf"),
                    QStringLiteral("segoeuii.ttf"),
                    QStringLiteral("segoeuiz.ttf"),
                    QStringLiteral("consola.ttf"),
                    QStringLiteral("consolab.ttf"),
                };
                for (const QString &ttf : candidates) {
                    const QString fullPath = QDir(fontsDir).filePath(ttf);
                    if (QFileInfo::exists(fullPath)) {
                        QFontDatabase::addApplicationFont(fullPath);
                    }
                }
            }
            if (hasFamily(QStringLiteral("Segoe UI")) &&
                QApplication::font().family().compare(QLatin1String("Segoe UI"), Qt::CaseInsensitive) != 0) {
                QApplication::setFont(QFont(QStringLiteral("Segoe UI"), 9));
            }
        }
#endif
    });
}

QIcon AiDialogTheme::icon(AiIcon id, const QColor &color, int logicalSize)
{
    QIcon ic;
    ic.addPixmap(renderIconPixmap(id, color, logicalSize, 1.0), QIcon::Normal, QIcon::Off);
    ic.addPixmap(renderIconPixmap(id, color, logicalSize, 2.0), QIcon::Normal, QIcon::Off);
    return ic;
}

QIcon AiDialogTheme::navIcon(AiIcon id, bool dark, int logicalSize)
{
    const AiDialogPalette pal = palette(dark);
    const QColor normalCol = pal.textMuted;
    const QColor selCol = dark ? QColor(QStringLiteral("#93c5fd")) : pal.accent;

    QIcon ic;
    ic.addPixmap(renderIconPixmap(id, normalCol, logicalSize, 1.0), QIcon::Normal, QIcon::Off);
    ic.addPixmap(renderIconPixmap(id, normalCol, logicalSize, 2.0), QIcon::Normal, QIcon::Off);
    ic.addPixmap(renderIconPixmap(id, selCol, logicalSize, 1.0), QIcon::Selected, QIcon::Off);
    ic.addPixmap(renderIconPixmap(id, selCol, logicalSize, 2.0), QIcon::Selected, QIcon::Off);
    return ic;
}

QIcon AiDialogTheme::buttonIcon(AiIcon id, bool dark, bool primary, int logicalSize)
{
    const QColor col = primary
        ? QColor(QStringLiteral("#ffffff"))
        : (dark ? QColor(QStringLiteral("#cbd5e1")) : QColor(QStringLiteral("#475569")));
    return icon(id, col, logicalSize);
}

void AiDialogTheme::applyIconToolButton(QToolButton *btn,
                                        AiIcon id,
                                        bool dark,
                                        bool dangerHover,
                                        int boxSize,
                                        int iconSize,
                                        const QColor &normalOverride,
                                        const QColor &hoverOverride)
{
    if (!btn) return;
    btn->setText(QString());
    btn->setToolButtonStyle(Qt::ToolButtonIconOnly);
    btn->setFixedSize(boxSize, boxSize);
    btn->setIconSize(QSize(iconSize, iconSize));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFocusPolicy(Qt::NoFocus);

    const QColor normCol = normalOverride.isValid()
        ? normalOverride
        : (dangerHover
               ? (dark ? QColor(QStringLiteral("#f87171")) : QColor(QStringLiteral("#dc2626")))
               : (dark ? QColor(QStringLiteral("#cbd5e1")) : QColor(QStringLiteral("#475569"))));
    const QColor hovCol = hoverOverride.isValid()
        ? hoverOverride
        : (dangerHover
               ? QColor(QStringLiteral("#ffffff"))
               : (dark ? QColor(QStringLiteral("#f8fafc")) : QColor(QStringLiteral("#0f172a"))));
    const QColor disCol = dark ? QColor(QStringLiteral("#475569")) : QColor(QStringLiteral("#94a3b8"));

    QIcon ic;
    ic.addPixmap(renderIconPixmap(id, normCol, iconSize, 1.0), QIcon::Normal, QIcon::Off);
    ic.addPixmap(renderIconPixmap(id, normCol, iconSize, 2.0), QIcon::Normal, QIcon::Off);
    ic.addPixmap(renderIconPixmap(id, hovCol, iconSize, 1.0), QIcon::Active, QIcon::Off);
    ic.addPixmap(renderIconPixmap(id, hovCol, iconSize, 2.0), QIcon::Active, QIcon::Off);
    ic.addPixmap(renderIconPixmap(id, disCol, iconSize, 1.0), QIcon::Disabled, QIcon::Off);
    ic.addPixmap(renderIconPixmap(id, disCol, iconSize, 2.0), QIcon::Disabled, QIcon::Off);
    btn->setIcon(ic);
}

QString AiDialogTheme::placeholderStyle(bool dark)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // Without it a styled field shows its hint in the text colour at half strength, which is too pale to read.
    return QStringLiteral("QLineEdit, QPlainTextEdit, QTextEdit { placeholder-text-color: %1; }").arg(palette(dark).textMuted.name());
#else
    Q_UNUSED(dark);
    return QString();
#endif
}

QString AiDialogTheme::iconToolButtonStyle(bool dark, bool dangerHover)
{
    if (dangerHover) {
        return dark
            ? QStringLiteral(
                  "QToolButton { background-color: #1e293b; border: 1px solid #334155; border-radius: 5px; padding: 0px; margin: 0px; }"
                  "QToolButton:hover { background-color: #dc2626; border-color: #ef4444; }"
                  "QToolButton:pressed { background-color: #991b1b; }")
            : QStringLiteral(
                  "QToolButton { background-color: #ffffff; border: 1px solid #e2e8f0; border-radius: 5px; padding: 0px; margin: 0px; }"
                  "QToolButton:hover { background-color: #dc2626; border-color: #b91c1c; }"
                  "QToolButton:pressed { background-color: #991b1b; }");
    } else {
        return dark
            ? QStringLiteral(
                  "QToolButton { background-color: #1e293b; border: 1px solid #334155; border-radius: 5px; padding: 0px; margin: 0px; }"
                  "QToolButton:hover { background-color: #334155; border-color: #475569; }"
                  "QToolButton:pressed { background-color: #475569; }"
                  "QToolButton:disabled { background-color: #131c2e; border-color: #1e293b; }")
            : QStringLiteral(
                  "QToolButton { background-color: #ffffff; border: 1px solid #cbd5e1; border-radius: 5px; padding: 0px; margin: 0px; }"
                  "QToolButton:hover { background-color: #e2e8f0; border-color: #94a3b8; }"
                  "QToolButton:pressed { background-color: #cbd5e1; }"
                  "QToolButton:disabled { background-color: #f1f5f9; border-color: #e2e8f0; }");
    }
}

QToolButton *AiDialogTheme::makeIconToolButton(AiIcon id,
                                               bool dark,
                                               const QString &tooltip,
                                               bool dangerHover,
                                               int boxSize,
                                               int iconSize,
                                               QWidget *parent)
{
    auto *btn = new QToolButton(parent);
    btn->setToolTip(tooltip);
    btn->setAutoRaise(false);
    applyIconToolButton(btn, id, dark, dangerHover, boxSize, iconSize);

    btn->setStyleSheet(iconToolButtonStyle(dark, dangerHover));
    return btn;
}

void AiDialogTheme::apply(QWidget *dialog, bool dark)
{
    if (!dialog) return;
    ensureFontFallbacks();
    const AiDialogPalette pal = palette(dark);

    QPalette qp = dialog->palette();
    qp.setColor(QPalette::Window, pal.window);
    qp.setColor(QPalette::WindowText, pal.textPrimary);
    qp.setColor(QPalette::Base, pal.card);
    qp.setColor(QPalette::AlternateBase, dark ? QColor(QStringLiteral("#1a253a")) : QColor(QStringLiteral("#f8fafc")));
    qp.setColor(QPalette::Text, pal.textPrimary);
    qp.setColor(QPalette::Button, pal.card);
    qp.setColor(QPalette::ButtonText, pal.textPrimary);
    qp.setColor(QPalette::Highlight, pal.accent);
    qp.setColor(QPalette::HighlightedText, QColor(QStringLiteral("#ffffff")));
    qp.setColor(QPalette::Mid, pal.inputBorder);
    qp.setColor(QPalette::Dark, pal.cardBorder);
    qp.setColor(QPalette::PlaceholderText, pal.textMuted);
    dialog->setPalette(qp);
    dialog->setAutoFillBackground(true);
    dialog->setAttribute(Qt::WA_StyledBackground, true);

    const QString btnBg = dark ? QStringLiteral("#1e293b") : QStringLiteral("#ffffff");
    const QString btnHover = dark ? QStringLiteral("#293548") : QStringLiteral("#f1f5f9");
    const QString btnPressed = dark ? QStringLiteral("#334155") : QStringLiteral("#e2e8f0");
    const QString btnDisBg = dark ? QStringLiteral("#131c2e") : QStringLiteral("#f1f5f9");
    const QString btnDisFg = dark ? QStringLiteral("#475569") : QStringLiteral("#94a3b8");
    const QString altRow = dark ? QStringLiteral("#192438") : QStringLiteral("#f8fafc");
    const QString hdrBg = dark ? QStringLiteral("#1e293b") : QStringLiteral("#f1f5f9");
    const QString sbHandle = dark ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
    const QString disInputBg = dark ? QStringLiteral("#111a2b") : QStringLiteral("#f1f5f9");
    const QString checkBorder = dark ? QStringLiteral("#475569") : QStringLiteral("#94a3b8");
    const QString navHover = dark ? QStringLiteral("#162033") : QStringLiteral("#e2e8f0");
    const QString navSelBg = dark ? QStringLiteral("#1e3a8a") : QStringLiteral("#dbeafe");
    const QString navSelFg = dark ? QStringLiteral("#eff6ff") : QStringLiteral("#1d4ed8");
    const QString dangerHoverBg = dark ? QStringLiteral("#7f1d1d") : QStringLiteral("#fee2e2");
    const QString dangerHoverFg = dark ? QStringLiteral("#fecaca") : QStringLiteral("#991b1b");

    const QssIconAssets &assets = ensureQssIconAssets();
    const QString chevronUrl = dark ? assets.chevronDark : assets.chevronLight;
    const QString chevronUpUrl = dark ? assets.chevronUpDark : assets.chevronUpLight;

    const QString qss = QStringLiteral(
        "QDialog, QWidget#aiIfc3dViewerWidget, QWidget#aiArtifactPreviewPane { background-color: %1; color: %2; }"
        "QWidget { color: %2; }"
        "QLabel { color: %2; background: transparent; border: none; }"
        "QScrollArea { border: none; background: transparent; }"
        "QScrollArea > QWidget > QWidget { background: transparent; }"
        "QAbstractScrollArea::corner { background: transparent; border: none; }"
        "QGroupBox { background-color: %3; border: 1px solid %4; border-radius: 8px; margin-top: 4px; padding: 32px 11px 10px 11px; color: %2; font-size: 9pt; }"
        "QGroupBox::title { subcontrol-origin: padding; subcontrol-position: top left; left: 11px; top: 7px; padding: 0px 2px; color: %2; font-weight: 600; font-size: 8.8pt; background: transparent; }"
        "QGroupBox::indicator { width: 15px; height: 15px; border: 1px solid %14; border-radius: 4px; background-color: %5; margin-right: 4px; }"
        "QGroupBox::indicator:checked { background-color: %7; border: 1px solid %7; image: url(%26); }"
        "QGroupBox::indicator:focus { border: 2px solid %2; }"
        "QFrame[aiRole=\"card\"] { background-color: %3; border: 1px solid %4; border-radius: 8px; }"
        "QListWidget { background-color: %3; color: %2; border: 1px solid %4; border-radius: 8px; padding: 3px; outline: none; }"
        "QListWidget::item { border-radius: 6px; padding: 5px 7px; margin-bottom: 1px; }"
        "QListWidget::item:hover:!selected { background-color: %11; }"
        "QListWidget::item:selected { background-color: %16; color: %17; }"
        "QListWidget#aiDialogSidebarNav { background: transparent; border: none; padding: 2px 4px; outline: none; }"
        "QListWidget#aiDialogSidebarNav::item { border-radius: 6px; padding: 8px 8px; margin-bottom: 2px; color: %10; font-size: 8.8pt; font-weight: 500; }"
        "QListWidget#aiDialogSidebarNav::item:hover:!selected { background-color: %15; color: %2; }"
        "QListWidget#aiDialogSidebarNav::item:selected { background-color: %16; color: %17; font-weight: 600; }"
        "QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, QDateEdit, QDateTimeEdit, QPlainTextEdit, QTextEdit, QTextBrowser { background-color: %5; color: %2; border: 1px solid %6; border-radius: 6px; padding: 4px 8px; selection-background-color: %7; selection-color: #ffffff; }"
        "QComboBox { padding-right: 22px; }"
        "QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus, QDateEdit:focus, QDateTimeEdit:focus, QPlainTextEdit:focus, QTextEdit:focus { border: 1px solid %7; }"
        "QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, QDateEdit:disabled, QDateTimeEdit:disabled, QPlainTextEdit:disabled, QTextEdit:disabled, QLineEdit:read-only, QPlainTextEdit:read-only, QTextEdit:read-only { background-color: %13; color: %9; border-color: %4; }"
        "QTextBrowser:read-only { background-color: %3; color: %2; border-color: %4; }"
        "QComboBox::drop-down, QDateEdit::drop-down, QDateTimeEdit::drop-down { subcontrol-origin: padding; subcontrol-position: top right; width: 20px; border: none; background: transparent; }"
        "QComboBox::down-arrow, QDateEdit::down-arrow, QDateTimeEdit::down-arrow { image: url(%27); width: 10px; height: 10px; }"
        "QSpinBox, QDoubleSpinBox { padding-right: 18px; }"
        "QSpinBox::up-button, QDoubleSpinBox::up-button { subcontrol-origin: padding; subcontrol-position: top right; width: 18px; border: none; background: transparent; }"
        "QSpinBox::down-button, QDoubleSpinBox::down-button { subcontrol-origin: padding; subcontrol-position: bottom right; width: 18px; border: none; background: transparent; }"
        "QSpinBox::up-arrow, QDoubleSpinBox::up-arrow { image: url(%28); width: 9px; height: 9px; }"
        "QSpinBox::down-arrow, QDoubleSpinBox::down-arrow { image: url(%27); width: 9px; height: 9px; }"
        "QComboBox QAbstractItemView { background-color: %3; color: %2; border: 1px solid %4; selection-background-color: %7; selection-color: #ffffff; outline: none; padding: 2px; }"
        "QPushButton { background-color: %18; color: %2; border: 1px solid %6; border-radius: 6px; padding: 4px 9px; font-weight: 500; }"
        "QPushButton:hover { background-color: %11; border-color: %14; }"
        "QPushButton:pressed { background-color: %19; }"
        "QPushButton:disabled { background-color: %20; color: %21; border-color: %4; }"
        "QPushButton[aiRole=\"primary\"] { background-color: %7; color: #ffffff; border: 1px solid %7; font-weight: 600; }"
        "QPushButton[aiRole=\"primary\"]:hover { background-color: %8; border-color: %8; }"
        "QPushButton[aiRole=\"primary\"]:disabled { background-color: %20; color: %21; border-color: %4; }"
        "QPushButton:focus, QToolButton:focus { border: 1px solid %7; }"
        "QPushButton[aiRole=\"primary\"]:focus { border: 1px solid %2; }"
        "QPushButton[aiRole=\"danger\"]:hover { background-color: %22; color: %23; border-color: %23; }"
        "QPushButton[aiRole=\"segment\"] { padding: 5px 13px; font-weight: 600; }"
        "QPushButton[aiRole=\"segment\"]:checked { background-color: %16; color: %17; border-color: %7; font-weight: 600; }"
        "QTreeWidget, QTreeView { background-color: %3; alternate-background-color: %12; color: %2; border: 1px solid %4; border-radius: 8px; outline: none; }"
        "QTreeWidget::item, QTreeView::item { padding: 2px 4px; }"
        "QTreeWidget::item:selected, QTreeView::item:selected { background-color: %16; color: %17; }"
        "QProgressBar { background-color: %24; color: %2; border: 1px solid %4; border-radius: 5px; text-align: center; font-size: 8pt; }"
        "QProgressBar::chunk { background-color: %7; border-radius: 4px; }"
        "QToolButton { background-color: %18; color: %2; border: 1px solid %6; border-radius: 6px; padding: 3px 5px; }"
        "QToolButton:hover { background-color: %11; }"
        "QToolButton:checked { background-color: %16; border-color: %7; color: %17; }"
        "QToolButton:disabled { background-color: %20; color: %21; border-color: %4; }"
        "QCheckBox, QRadioButton { color: %2; background: transparent; min-height: 22px; spacing: 6px; }"
        "QCheckBox:disabled, QRadioButton:disabled { color: %9; }"
        "QCheckBox::indicator { width: 15px; height: 15px; border: 1px solid %14; border-radius: 4px; background-color: %5; }"
        "QCheckBox::indicator:hover { border-color: %7; }"
        "QCheckBox::indicator:checked { background-color: %7; border: 1px solid %7; image: url(%26); }"
        "QCheckBox::indicator:disabled { background-color: %13; border-color: %4; }"
        "QCheckBox::indicator:checked:disabled { background-color: %14; border-color: %14; image: url(%26); }"
        "QRadioButton::indicator { width: 15px; height: 15px; border: 1px solid %14; border-radius: 8px; background-color: %5; }"
        "QRadioButton::indicator:checked { background-color: %7; border: 3px solid %5; }"
        "QCheckBox::indicator:focus, QCheckBox::indicator:checked:focus, QRadioButton::indicator:focus { border: 2px solid %2; }"
        "QTableWidget { background-color: %3; alternate-background-color: %12; color: %2; border: 1px solid %4; border-radius: 8px; gridline-color: %4; selection-background-color: %16; selection-color: %2; outline: none; }"
        "QHeaderView { background-color: %24; border: none; }"
        "QHeaderView::section { background-color: %24; color: %10; border: none; border-bottom: 1px solid %4; border-right: 1px solid %4; min-height: 26px; padding: 4px 8px; font-weight: 600; font-size: 8.5pt; }"
        "QTableCornerButton::section { background-color: %24; border: none; border-bottom: 1px solid %4; }"
        "QSplitter::handle { background: transparent; }"
        "QSplitter::handle:horizontal { width: 8px; }"
        "QMenu { background-color: %3; color: %2; border: 1px solid %4; border-radius: 6px; padding: 4px; }"
        "QMenu::item { padding: 5px 12px; border-radius: 4px; }"
        "QMenu::item:selected { background-color: %16; color: %17; }"
        "QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px; }"
        "QScrollBar::handle:vertical { background: %25; border-radius: 3px; min-height: 26px; }"
        "QScrollBar::handle:vertical:hover { background: %7; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
        "QScrollBar:horizontal { background: transparent; height: 7px; margin: 1px 2px; }"
        "QScrollBar::handle:horizontal { background: %25; border-radius: 3px; min-width: 26px; }"
        "QScrollBar::handle:horizontal:hover { background: %7; }"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; }"
        "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"
    ).arg(pal.window.name(), pal.textPrimary.name(), pal.card.name(), pal.cardBorder.name(),
          pal.inputBg.name(), pal.inputBorder.name(), pal.accent.name(), pal.accentHover.name(),
          pal.textMuted.name(), pal.textSecondary.name(), btnHover, altRow,
          disInputBg, checkBorder, navHover, navSelBg, navSelFg,
          btnBg, btnPressed, btnDisBg, btnDisFg, dangerHoverBg, dangerHoverFg, hdrBg, sbHandle,
          assets.checkWhite, chevronUrl, chevronUpUrl) + placeholderStyle(dark);

    const QString tabRailBorder = pal.inputBorder.name();
    const QString tabIdleBg = dark ? QStringLiteral("#18243a") : QStringLiteral("#e9eef5");
    const QString tabIdleFg = pal.textSecondary.name();
    const QString tabIdleBorder = dark ? QStringLiteral("#334560") : QStringLiteral("#cbd5e1");
    const QString tabHoverBg = dark ? QStringLiteral("#223250") : QStringLiteral("#dce5f2");
    const QString tabHoverFg = dark ? QStringLiteral("#f8fafc") : QStringLiteral("#0f172a");
    const QString tabHoverBorder = dark ? QStringLiteral("#4b648a") : QStringLiteral("#94a3b8");
    const QString tabSelBg = dark ? QStringLiteral("#1e3a8a") : QStringLiteral("#dbeafe");
    const QString tabSelFg = dark ? QStringLiteral("#ffffff") : QStringLiteral("#1e40af");
    const QString tabSelBorder = QStringLiteral("#3b82f6");
    const QString tabSelBottom = dark ? QStringLiteral("#60a5fa") : QStringLiteral("#2563eb");

    const QString tabQss = QStringLiteral(
        "QTabWidget::pane { border: none; border-top: 1px solid %1; background: transparent; top: -1px; margin: 0px; padding: 0px; }"
        "QTabWidget[aiSidebarTabs=\"true\"]::pane { border-top: none; top: 0px; }"
        "QTabBar { background: transparent; border: none; qproperty-drawBase: 0; }"
        "QTabBar::tab { background-color: %2; color: %3; border: 1px solid %4; border-bottom: 1px solid %1; "
        "padding: 5px 12px; margin-right: 4px; font-weight: 600; font-size: 8.7pt; "
        "border-top-left-radius: 7px; border-top-right-radius: 7px; }"
        "QTabBar::tab:hover:!selected { background-color: %5; color: %6; border-color: %7; border-bottom-color: %1; }"
        "QTabBar::tab:selected { background-color: %8; color: %9; border: 1px solid %10; border-bottom: 2px solid %11; font-weight: 600; }"
        "QTabBar#aiPreviewLayoutTabs::tab { border-top-left-radius: 0px; border-top-right-radius: 0px; "
        "border-bottom-left-radius: 6px; border-bottom-right-radius: 6px; border-top: 1px solid %1; border-bottom: 1px solid %4; }"
        "QTabBar#aiPreviewLayoutTabs::tab:selected { border: 1px solid %10; border-top: 2px solid %11; }"
    ).arg(tabRailBorder, tabIdleBg, tabIdleFg, tabIdleBorder,
          tabHoverBg, tabHoverFg, tabHoverBorder,
          tabSelBg, tabSelFg, tabSelBorder, tabSelBottom);

    dialog->setStyleSheet(qss + tabQss);
}

QListWidget *AiDialogTheme::createBoundSidebar(QTabWidget *tabs,
                                               const QList<AiSidebarNavItem> &items,
                                               bool dark,
                                               int sidebarWidth,
                                               QWidget *parent)
{
    auto *nav = new QListWidget(parent);
    nav->setObjectName(QStringLiteral("aiDialogSidebarNav"));
    nav->setFixedWidth(sidebarWidth);
    nav->setIconSize(QSize(16, 16));
    nav->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    nav->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    nav->setUniformItemSizes(true);
    nav->setSpacing(2);

    for (const auto &it : items) {
        auto *item = new QListWidgetItem(navIcon(it.icon, dark, 16), it.label, nav);
        item->setSizeHint(QSize(sidebarWidth - 10, 34));
        nav->addItem(item);
    }

    if (tabs) {
        tabs->setProperty("aiSidebarTabs", true);
        tabs->setDocumentMode(true);
        if (QTabBar *tb = tabs->tabBar()) {
            tb->hide();
        }
        if (QStyle *st = tabs->style()) {
            st->unpolish(tabs);
            st->polish(tabs);
        }
        const int initIdx = (tabs->currentIndex() >= 0 && tabs->currentIndex() < nav->count())
            ? tabs->currentIndex() : 0;
        nav->setCurrentRow(initIdx);

        QObject::connect(nav, &QListWidget::currentRowChanged, tabs, [tabs](int row) {
            if (row >= 0 && row < tabs->count() && tabs->currentIndex() != row) {
                tabs->setCurrentIndex(row);
            }
        });
        QObject::connect(tabs, &QTabWidget::currentChanged, nav, [nav](int idx) {
            if (idx >= 0 && idx < nav->count() && nav->currentRow() != idx) {
                nav->blockSignals(true);
                nav->setCurrentRow(idx);
                nav->blockSignals(false);
            }
        });
    }
    return nav;
}

void AiDialogTheme::styleDataTable(QTableWidget *table, int rowHeight)
{
    if (!table) return;
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table->verticalHeader()->setDefaultSectionSize(rowHeight);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->setShowGrid(false);
    table->setWordWrap(false);
    table->setTextElideMode(Qt::ElideRight);
}

QString AiDialogTheme::calloutStyle(AiCalloutKind kind, bool dark, int padV, int padH)
{
    QString bg, bd, fg;
    switch (kind) {
    case AiCalloutKind::Info:
        bg = dark ? QStringLiteral("#172554") : QStringLiteral("#eff6ff");
        bd = dark ? QStringLiteral("#2563eb") : QStringLiteral("#bfdbfe");
        fg = dark ? QStringLiteral("#bfdbfe") : QStringLiteral("#1e3a8a");
        break;
    case AiCalloutKind::Warn:
        bg = dark ? QStringLiteral("#2d1f06") : QStringLiteral("#fffbeb");
        bd = dark ? QStringLiteral("#b45309") : QStringLiteral("#fcd34d");
        fg = dark ? QStringLiteral("#fde68a") : QStringLiteral("#92400e");
        break;
    case AiCalloutKind::Danger:
        bg = dark ? QStringLiteral("#3b1518") : QStringLiteral("#fef2f2");
        bd = dark ? QStringLiteral("#b91c1c") : QStringLiteral("#fecaca");
        fg = dark ? QStringLiteral("#fecaca") : QStringLiteral("#991b1b");
        break;
    case AiCalloutKind::Success:
        bg = dark ? QStringLiteral("#0f2e1f") : QStringLiteral("#f0fdf4");
        bd = dark ? QStringLiteral("#15803d") : QStringLiteral("#bbf7d0");
        fg = dark ? QStringLiteral("#86efac") : QStringLiteral("#166534");
        break;
    }
    return QStringLiteral(
        "QLabel { background-color: %1; border: 1px solid %2; border-radius: 7px; "
        "color: %3; padding: %4px %5px; font-size: 8.5pt; }")
        .arg(bg, bd, fg).arg(padV).arg(padH);
}

QString AiDialogTheme::footerBarStyle(bool dark)
{
    const AiDialogPalette pal = palette(dark);
    return QStringLiteral(
        "QFrame#aiDialogFooterBar { background-color: %1; border-top: 1px solid %2; }")
        .arg(pal.card.name(), pal.cardBorder.name());
}

QString AiDialogTheme::sidebarFrameStyle(bool dark)
{
    const AiDialogPalette pal = palette(dark);
    return QStringLiteral(
        "QFrame#aiDialogSidebarFrame { background-color: %1; border-right: 1px solid %2; }")
        .arg(pal.sidebar.name(), pal.cardBorder.name());
}

QString AiDialogTheme::cardFrameStyle(bool dark)
{
    const AiDialogPalette pal = palette(dark);
    return QStringLiteral(
        "QFrame { background-color: %1; border: 1px solid %2; border-radius: 8px; }")
        .arg(pal.card.name(), pal.cardBorder.name());
}

QString AiDialogTheme::dividerStyle(bool dark)
{
    const AiDialogPalette pal = palette(dark);
    return QStringLiteral("background-color: %1; border: none;").arg(pal.cardBorder.name());
}
