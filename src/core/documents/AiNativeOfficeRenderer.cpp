#include "AiNativeOfficeRenderer.h"

#include "AiExcelWorkbookModel.h"
#include "AiOoxmlPackage.h"

#include <QColor>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QPen>
#include <QRegularExpression>
#include <QTextOption>
#include <QtMath>

#include <algorithm>
#include <memory>

namespace {

constexpr double kMmPerInch = 25.4;
constexpr double kTwipsPerMm = 1440.0 / 25.4; // ~56.6929 twips/mm
constexpr double kEmuPerMm = 36000.0;

QString normalizeExt(const QString &pathOrExt)
{
    QString s = pathOrExt.trimmed().toLower();
    if (s.isEmpty()) return {};
    if (s.contains(QLatin1Char('/')) || s.contains(QLatin1Char('\\'))) {
        return QFileInfo(s).suffix().toLower();
    }
    if (s.startsWith(QLatin1Char('.'))) return s.mid(1);
    if (s.contains(QLatin1Char('.'))) return QFileInfo(s).suffix().toLower();
    return s;
}

QString pickDefaultFontFamily(const QString &requested)
{
    if (!requested.trimmed().isEmpty()) return requested.trimmed();
    const QStringList families = QFontDatabase::families();
    for (const QString &candidate : {QStringLiteral("Liberation Sans"),
                                     QStringLiteral("DejaVu Sans"),
                                     QStringLiteral("Arial"),
                                     QStringLiteral("Calibri"),
                                     QStringLiteral("Times New Roman"),
                                     QStringLiteral("Noto Sans")}) {
        if (families.contains(candidate, Qt::CaseInsensitive)) {
            return candidate;
        }
    }
    return QStringLiteral("Sans Serif");
}

QColor parseHexColor(const QString &hexStr, const QColor &fallback = QColor())
{
    QString s = hexStr.trimmed();
    if (s.isEmpty() || s.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0 ||
        s.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0) {
        return fallback;
    }
    if (s.startsWith(QLatin1Char('#'))) s = s.mid(1);
    if (s.size() == 8) {
        // ARGB (common in Excel styles.xml) -> strip alpha if opaque or keep RGB
        s = s.mid(2);
    }
    if (s.size() == 6) {
        QColor c(QLatin1Char('#') + s);
        if (c.isValid()) return c;
    }
    return fallback;
}

QString localName(const QDomNode &n)
{
    const QString ln = n.localName();
    if (!ln.isEmpty()) return ln;
    const QString nm = n.nodeName();
    const int colon = nm.indexOf(QLatin1Char(':'));
    return colon >= 0 ? nm.mid(colon + 1) : nm;
}

QDomElement firstChildByLocalName(const QDomElement &parent, const QString &name)
{
    for (QDomNode n = parent.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (n.isElement() && localName(n) == name) {
            return n.toElement();
        }
    }
    return {};
}

QString attrByLocalName(const QDomElement &el, const QString &name)
{
    const QDomNamedNodeMap attrs = el.attributes();
    for (int i = 0; i < attrs.count(); ++i) {
        const QDomAttr a = attrs.item(i).toAttr();
        if (localName(a) == name) {
            return a.value();
        }
    }
    return {};
}

double twipsToMm(const QString &val, double fallbackMm)
{
    bool ok = false;
    const double t = val.trimmed().toDouble(&ok);
    if (!ok || t <= 0.0) return fallbackMm;
    return t / kTwipsPerMm;
}

// ============================================================================
// Page Canvas Abstraction (writes to QPdfWriter OR QList<QImage> identically)
// All coordinates are in millimeters (mm) via logical coordinate transform!
// ============================================================================

struct PageSpecMm
{
    double widthMm = 210.0;
    double heightMm = 297.0;
    bool landscape = false;
    double marginLeftMm = 20.0;
    double marginRightMm = 10.0;
    double marginTopMm = 15.0;
    double marginBottomMm = 15.0;
    double headerDistMm = 8.0;
    double footerDistMm = 8.0;

    double contentWidthMm() const { return qMax(20.0, widthMm - marginLeftMm - marginRightMm); }
    double contentHeightMm() const { return qMax(20.0, heightMm - marginTopMm - marginBottomMm); }
};

class NativePageCanvas
{
public:
    NativePageCanvas(const QString &pdfOutPath, QList<QImage> *imagesOut, int dpi, int maxPages)
        : mPdfPath(pdfOutPath)
        , mImagesOut(imagesOut)
        , mDpi(qBound(72, dpi, 300))
        , mMaxPages(qBound(1, maxPages, 200))
    {}

    ~NativePageCanvas()
    {
        finish();
    }

    bool beginPage(const PageSpecMm &spec, QString &errOut)
    {
        if (mPageCount >= mMaxPages) {
            mPageLimitHit = true;
            return false;
        }

        // Flush previous QImage page if rendering to images
        if (mImagesOut && mPainter && mPainter->isActive()) {
            mPainter->end();
            mImagesOut->append(mCurrentImage);
        }

        const QPageSize pageSize(QSizeF(spec.widthMm, spec.heightMm), QPageSize::Millimeter);
        const QPageLayout layout(pageSize, QPageLayout::Portrait, QMarginsF(0, 0, 0, 0), QPageLayout::Millimeter);

        if (!mPdfPath.isEmpty()) {
            if (!mPdfWriter) {
                QDir().mkpath(QFileInfo(mPdfPath).absolutePath());
                mPdfWriter = std::make_unique<QPdfWriter>(mPdfPath);
                mPdfWriter->setResolution(mDpi);
                mPdfWriter->setPageLayout(layout);
                mPdfWriter->setTitle(QStringLiteral("EngiCore Native Office Render"));
                mPdfWriter->setCreator(QStringLiteral("AiNativeOfficeRenderer"));
                mPainter = std::make_unique<QPainter>();
                if (!mPainter->begin(mPdfWriter.get())) {
                    errOut = QStringLiteral("Не удалось инициализировать QPdfWriter для '%1'.").arg(mPdfPath);
                    return false;
                }
            } else {
                mPdfWriter->setPageLayout(layout);
                if (!mPdfWriter->newPage()) {
                    errOut = QStringLiteral("Не удалось создать новую страницу PDF.");
                    return false;
                }
            }
            const double scaleX = static_cast<double>(mPdfWriter->width()) / qMax(1.0, spec.widthMm);
            const double scaleY = static_cast<double>(mPdfWriter->height()) / qMax(1.0, spec.heightMm);
            mPainter->resetTransform();
            mPainter->scale(scaleX, scaleY);
            mPainter->fillRect(QRectF(0.0, 0.0, spec.widthMm, spec.heightMm), Qt::white);
        } else if (mImagesOut) {
            const int pxW = qMax(64, qRound(spec.widthMm * mDpi / kMmPerInch));
            const int pxH = qMax(64, qRound(spec.heightMm * mDpi / kMmPerInch));
            mCurrentImage = QImage(pxW, pxH, QImage::Format_RGB32);
            mCurrentImage.fill(Qt::white);
            if (!mPainter) mPainter = std::make_unique<QPainter>();
            if (!mPainter->begin(&mCurrentImage)) {
                errOut = QStringLiteral("Не удалось создать QPainter для растровой страницы.");
                return false;
            }
            mPainter->setRenderHint(QPainter::Antialiasing, true);
            mPainter->setRenderHint(QPainter::TextAntialiasing, true);
            mPainter->setRenderHint(QPainter::SmoothPixmapTransform, true);
            mPainter->resetTransform();
            mPainter->scale(static_cast<double>(pxW) / qMax(1.0, spec.widthMm),
                            static_cast<double>(pxH) / qMax(1.0, spec.heightMm));
        } else {
            errOut = QStringLiteral("Не задан целевой выход рендера.");
            return false;
        }

        mCurrentSpec = spec;
        ++mPageCount;
        return true;
    }

    QPainter *painter() const { return mPainter.get(); }
    int pageCount() const { return mPageCount; }
    bool pageLimitHit() const { return mPageLimitHit; }
    const PageSpecMm &currentSpec() const { return mCurrentSpec; }

    void finish()
    {
        if (mPainter && mPainter->isActive()) {
            mPainter->end();
            if (mImagesOut && !mCurrentImage.isNull()) {
                mImagesOut->append(mCurrentImage);
                mCurrentImage = QImage();
            }
        }
        mPainter.reset();
        mPdfWriter.reset();
    }

private:
    QString mPdfPath;
    QList<QImage> *mImagesOut = nullptr;
    int mDpi = 150;
    int mMaxPages = 60;
    int mPageCount = 0;
    bool mPageLimitHit = false;
    PageSpecMm mCurrentSpec;
    QImage mCurrentImage;
    std::unique_ptr<QPdfWriter> mPdfWriter;
    std::unique_ptr<QPainter> mPainter;
};

// Helper: create a font sized cleanly in logical mm units
QFont makeMmFont(const QString &family, double ptSize, bool bold = false, bool italic = false,
                 bool underline = false, bool strikeOut = false)
{
    QFont f(family);
    // In mm-scaled QPainter (1 logical unit = 1 mm), 1 pt = 25.4/72 mm ≈ 0.35278 mm.
    // Set pixelSizeF-equivalent via pointSizeF corrected for 72dpi vs 1mm, or use setPixelSize on scaled font:
    // Actually QPainter::drawText uses font metrics in device pixels divided by world transform;
    // setting pixelSize with an internal high-DPI text helper gives crisp text at any DPI!
    f.setPointSizeF(qBound(5.0, ptSize, 48.0));
    f.setBold(bold);
    f.setItalic(italic);
    f.setUnderline(underline);
    f.setStrikeOut(strikeOut);
    return f;
}

// Crisp text measurement & drawing in mm coordinates (avoids sub-pixel font scaling artifacts)
constexpr double kTextScale = 10.0; // draw text in 0.1 mm coordinates (10 units/mm ≈ 254 dpi logical)

QFont makeScaledFont(const QString &family, double ptSize, bool bold = false, bool italic = false,
                     bool underline = false, bool strikeOut = false)
{
    QFont f(family);
    const double mmHeight = qBound(1.6, ptSize * (kMmPerInch / 72.0), 22.0);
    f.setPixelSize(qMax(6, qRound(mmHeight * kTextScale)));
    f.setBold(bold);
    f.setItalic(italic);
    f.setUnderline(underline);
    f.setStrikeOut(strikeOut);
    return f;
}

double measureWrappedTextHeightMm(const QString &text, const QString &fontFamily, double ptSize,
                                  bool bold, bool italic, double maxWidthMm, int alignmentFlags)
{
    if (text.isEmpty()) {
        return qMax(2.8, ptSize * (kMmPerInch / 72.0) * 1.25);
    }
    const QFont f = makeScaledFont(fontFamily, ptSize, bold, italic);
    const QFontMetricsF fm(f);
    const QRectF bounds = fm.boundingRect(
        QRectF(0.0, 0.0, qMax(10.0, maxWidthMm * kTextScale), 1e6),
        alignmentFlags | Qt::TextWordWrap,
        text);
    const double minLineMm = qMax(2.6, ptSize * (kMmPerInch / 72.0) * 1.25);
    return qMax(minLineMm, bounds.height() / kTextScale + 0.6);
}

void drawWrappedTextMm(QPainter *p, const QRectF &rectMm, const QString &text,
                       const QString &fontFamily, double ptSize,
                       const QColor &color, bool bold, bool italic,
                       int alignmentFlags, bool underline = false, bool strikeOut = false)
{
    if (!p || text.isEmpty()) return;
    p->save();
    p->scale(1.0 / kTextScale, 1.0 / kTextScale);
    p->setFont(makeScaledFont(fontFamily, ptSize, bold, italic, underline, strikeOut));
    p->setPen(color);
    const QRectF scaledRect(rectMm.x() * kTextScale, rectMm.y() * kTextScale,
                            rectMm.width() * kTextScale, rectMm.height() * kTextScale);
    p->drawText(scaledRect, alignmentFlags | Qt::TextWordWrap, text);
    p->restore();
}

// ============================================================================
// DOCX Parser & Renderer
// ============================================================================

struct DocxRun
{
    QString text;
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strike = false;
    bool isInserted = false; // w:ins
    bool isDeleted = false;  // w:del
    bool isMath = false;     // m:oMath
    double fontSizePt = 0.0; // 0 = inherit
    QColor color;
    QString imageRelId;
    double imageWidthMm = 0.0;
    double imageHeightMm = 0.0;
};

struct DocxParagraph
{
    QString styleId;
    int headingLevel = 0;
    int alignment = Qt::AlignLeft;
    double leftIndentMm = 0.0;
    double firstLineIndentMm = 0.0;
    double spaceBeforeMm = 0.8;
    double spaceAfterMm = 1.6;
    bool pageBreakBefore = false;
    bool hasExplicitPageBreak = false;
    bool isListItem = false;
    QColor shadingFill;
    QList<DocxRun> runs;
    bool hasSectionBreak = false;
    PageSpecMm sectionSpec;
};

struct DocxTableCell
{
    int gridSpan = 1;
    bool vMergeRestart = false;
    bool vMergeContinue = false;
    QColor fillColor;
    bool hasBorder = true;
    QList<DocxParagraph> paragraphs;

    QString plainText() const
    {
        QStringList lines;
        for (const DocxParagraph &p : paragraphs) {
            QString line;
            for (const DocxRun &r : p.runs) {
                if (!r.isDeleted) line += r.text;
            }
            if (!line.trimmed().isEmpty()) lines << line.trimmed();
        }
        return lines.join(QLatin1Char('\n'));
    }
};

struct DocxTableRow
{
    bool isHeader = false;
    double minHeightMm = 0.0;
    QList<DocxTableCell> cells;
};

struct DocxTable
{
    QList<double> gridColsMm;
    bool hasBorders = true;
    QList<DocxTableRow> rows;
};

struct DocxBlock
{
    enum Kind { Paragraph, Table } kind = Paragraph;
    DocxParagraph para;
    DocxTable table;
};

struct DocxHeaderFooter
{
    QList<DocxBlock> blocks;
    bool looksLikeGostStamp = false;
};

QString extractOmmlText(const QDomElement &el)
{
    const QString ln = localName(el);
    if (ln == QLatin1String("t")) {
        return el.text();
    }
    if (ln == QLatin1String("f")) {
        const QDomElement num = firstChildByLocalName(el, QStringLiteral("num"));
        const QDomElement den = firstChildByLocalName(el, QStringLiteral("den"));
        return QStringLiteral("(%1)/(%2)").arg(extractOmmlText(num), extractOmmlText(den));
    }
    if (ln == QLatin1String("sSup")) {
        const QDomElement base = firstChildByLocalName(el, QStringLiteral("e"));
        const QDomElement sup = firstChildByLocalName(el, QStringLiteral("sup"));
        return QStringLiteral("%1^%2").arg(extractOmmlText(base), extractOmmlText(sup));
    }
    if (ln == QLatin1String("sSub")) {
        const QDomElement base = firstChildByLocalName(el, QStringLiteral("e"));
        const QDomElement sub = firstChildByLocalName(el, QStringLiteral("sub"));
        return QStringLiteral("%1_%2").arg(extractOmmlText(base), extractOmmlText(sub));
    }
    if (ln == QLatin1String("sSubSup")) {
        const QDomElement base = firstChildByLocalName(el, QStringLiteral("e"));
        const QDomElement sub = firstChildByLocalName(el, QStringLiteral("sub"));
        const QDomElement sup = firstChildByLocalName(el, QStringLiteral("sup"));
        return QStringLiteral("%1_%2^%3").arg(extractOmmlText(base), extractOmmlText(sub), extractOmmlText(sup));
    }
    if (ln == QLatin1String("rad")) {
        const QDomElement base = firstChildByLocalName(el, QStringLiteral("e"));
        return QStringLiteral("√(%1)").arg(extractOmmlText(base));
    }
    if (ln == QLatin1String("nary")) {
        QString op = QStringLiteral("∑");
        const QDomElement nPr = firstChildByLocalName(el, QStringLiteral("naryPr"));
        if (!nPr.isNull()) {
            const QDomElement chr = firstChildByLocalName(nPr, QStringLiteral("chr"));
            const QString ch = attrByLocalName(chr, QStringLiteral("val"));
            if (!ch.isEmpty()) op = ch;
        }
        const QDomElement sub = firstChildByLocalName(el, QStringLiteral("sub"));
        const QDomElement sup = firstChildByLocalName(el, QStringLiteral("sup"));
        const QDomElement base = firstChildByLocalName(el, QStringLiteral("e"));
        QString res = op;
        const QString sSub = extractOmmlText(sub).trimmed();
        const QString sSup = extractOmmlText(sup).trimmed();
        if (!sSub.isEmpty()) res += QStringLiteral("_{%1}").arg(sSub);
        if (!sSup.isEmpty()) res += QStringLiteral("^{%1}").arg(sSup);
        res += QLatin1Char(' ') + extractOmmlText(base);
        return res;
    }
    QString out;
    for (QDomNode n = el.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (n.isElement()) {
            out += extractOmmlText(n.toElement());
        }
    }
    return out;
}

PageSpecMm parseSectionPr(const QDomElement &sectPr)
{
    PageSpecMm spec;
    if (sectPr.isNull()) return spec;
    const QDomElement pgSz = firstChildByLocalName(sectPr, QStringLiteral("pgSz"));
    if (!pgSz.isNull()) {
        spec.widthMm = twipsToMm(attrByLocalName(pgSz, QStringLiteral("w")), 210.0);
        spec.heightMm = twipsToMm(attrByLocalName(pgSz, QStringLiteral("h")), 297.0);
        const QString orient = attrByLocalName(pgSz, QStringLiteral("orient")).toLower();
        spec.landscape = (orient == QLatin1String("landscape")) || (spec.widthMm > spec.heightMm);
        if (spec.landscape && spec.widthMm < spec.heightMm) {
            std::swap(spec.widthMm, spec.heightMm);
        }
    }
    const QDomElement pgMar = firstChildByLocalName(sectPr, QStringLiteral("pgMar"));
    if (!pgMar.isNull()) {
        spec.marginTopMm = qBound(5.0, twipsToMm(attrByLocalName(pgMar, QStringLiteral("top")), 20.0), 60.0);
        spec.marginBottomMm = qBound(5.0, twipsToMm(attrByLocalName(pgMar, QStringLiteral("bottom")), 20.0), 60.0);
        spec.marginLeftMm = qBound(5.0, twipsToMm(attrByLocalName(pgMar, QStringLiteral("left")), 20.0), 60.0);
        spec.marginRightMm = qBound(5.0, twipsToMm(attrByLocalName(pgMar, QStringLiteral("right")), 10.0), 60.0);
        spec.headerDistMm = qBound(3.0, twipsToMm(attrByLocalName(pgMar, QStringLiteral("header")), 8.0), 30.0);
        spec.footerDistMm = qBound(3.0, twipsToMm(attrByLocalName(pgMar, QStringLiteral("footer")), 8.0), 30.0);
    }
    return spec;
}

void parseRunNode(const QDomElement &rEl, DocxParagraph &outPara, bool isIns, bool isDel)
{
    DocxRun run;
    run.isInserted = isIns;
    run.isDeleted = isDel;

    const QDomElement rPr = firstChildByLocalName(rEl, QStringLiteral("rPr"));
    if (!rPr.isNull()) {
        const QDomElement b = firstChildByLocalName(rPr, QStringLiteral("b"));
        if (!b.isNull() && attrByLocalName(b, QStringLiteral("val")) != QLatin1String("0") &&
            attrByLocalName(b, QStringLiteral("val")) != QLatin1String("false")) {
            run.bold = true;
        }
        const QDomElement it = firstChildByLocalName(rPr, QStringLiteral("i"));
        if (!it.isNull() && attrByLocalName(it, QStringLiteral("val")) != QLatin1String("0") &&
            attrByLocalName(it, QStringLiteral("val")) != QLatin1String("false")) {
            run.italic = true;
        }
        const QDomElement u = firstChildByLocalName(rPr, QStringLiteral("u"));
        if (!u.isNull() && attrByLocalName(u, QStringLiteral("val")) != QLatin1String("none")) {
            run.underline = true;
        }
        const QDomElement st = firstChildByLocalName(rPr, QStringLiteral("strike"));
        if (!st.isNull() && attrByLocalName(st, QStringLiteral("val")) != QLatin1String("0")) {
            run.strike = true;
        }
        const QDomElement sz = firstChildByLocalName(rPr, QStringLiteral("sz"));
        if (!sz.isNull()) {
            bool ok = false;
            const double halfPt = attrByLocalName(sz, QStringLiteral("val")).toDouble(&ok);
            if (ok && halfPt > 0.0) run.fontSizePt = halfPt / 2.0;
        }
        const QDomElement col = firstChildByLocalName(rPr, QStringLiteral("color"));
        if (!col.isNull()) {
            run.color = parseHexColor(attrByLocalName(col, QStringLiteral("val")));
        }
    }

    for (QDomNode n = rEl.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (!n.isElement()) continue;
        const QDomElement ch = n.toElement();
        const QString ln = localName(ch);
        if (ln == QLatin1String("t") || ln == QLatin1String("delText")) {
            run.text += ch.text();
        } else if (ln == QLatin1String("tab")) {
            run.text += QStringLiteral("    ");
        } else if (ln == QLatin1String("br")) {
            if (attrByLocalName(ch, QStringLiteral("type")).compare(QStringLiteral("page"), Qt::CaseInsensitive) == 0) {
                outPara.hasExplicitPageBreak = true;
            } else {
                run.text += QLatin1Char('\n');
            }
        } else if (ln == QLatin1String("drawing") || ln == QLatin1String("pict")) {
            // Find blip r:embed / v:imagedata r:id and wp:extent cx/cy
            QString relId;
            double imgW = 0.0;
            double imgH = 0.0;
            QList<QDomElement> stack{ch};
            while (!stack.isEmpty()) {
                const QDomElement cur = stack.takeLast();
                const QString cln = localName(cur);
                if (cln == QLatin1String("blip")) {
                    const QString e = attrByLocalName(cur, QStringLiteral("embed"));
                    if (!e.isEmpty()) relId = e;
                } else if (cln == QLatin1String("imagedata")) {
                    const QString e = attrByLocalName(cur, QStringLiteral("id"));
                    if (!e.isEmpty()) relId = e;
                } else if (cln == QLatin1String("extent") && imgW <= 0.0) {
                    bool okX = false, okY = false;
                    const double cx = attrByLocalName(cur, QStringLiteral("cx")).toDouble(&okX);
                    const double cy = attrByLocalName(cur, QStringLiteral("cy")).toDouble(&okY);
                    if (okX && okY && cx > 0.0 && cy > 0.0) {
                        imgW = cx / kEmuPerMm;
                        imgH = cy / kEmuPerMm;
                    }
                }
                for (QDomNode cn = cur.firstChild(); !cn.isNull(); cn = cn.nextSibling()) {
                    if (cn.isElement()) stack.append(cn.toElement());
                }
            }
            if (!relId.isEmpty()) {
                DocxRun imgRun;
                imgRun.imageRelId = relId;
                imgRun.imageWidthMm = imgW;
                imgRun.imageHeightMm = imgH;
                outPara.runs.append(imgRun);
            }
        }
    }

    if (!run.text.isEmpty()) {
        outPara.runs.append(run);
    }
}

DocxParagraph parseParagraphElement(const QDomElement &pEl)
{
    DocxParagraph para;
    const QDomElement pPr = firstChildByLocalName(pEl, QStringLiteral("pPr"));
    if (!pPr.isNull()) {
        const QDomElement pStyle = firstChildByLocalName(pPr, QStringLiteral("pStyle"));
        if (!pStyle.isNull()) {
            para.styleId = attrByLocalName(pStyle, QStringLiteral("val"));
            const QString low = para.styleId.toLower();
            if (low.contains(QStringLiteral("heading1")) || low == QLatin1String("1") || low.contains(QStringLiteral("title"))) {
                para.headingLevel = 1;
            } else if (low.contains(QStringLiteral("heading2")) || low == QLatin1String("2")) {
                para.headingLevel = 2;
            } else if (low.contains(QStringLiteral("heading3")) || low == QLatin1String("3")) {
                para.headingLevel = 3;
            } else if (low.contains(QStringLiteral("heading4")) || low == QLatin1String("4")) {
                para.headingLevel = 4;
            }
        }
        const QDomElement outlineLvl = firstChildByLocalName(pPr, QStringLiteral("outlineLvl"));
        if (!outlineLvl.isNull() && para.headingLevel == 0) {
            bool ok = false;
            const int lvl = attrByLocalName(outlineLvl, QStringLiteral("val")).toInt(&ok);
            if (ok && lvl >= 0 && lvl <= 5) para.headingLevel = lvl + 1;
        }
        const QDomElement jc = firstChildByLocalName(pPr, QStringLiteral("jc"));
        if (!jc.isNull()) {
            const QString v = attrByLocalName(jc, QStringLiteral("val")).toLower();
            if (v == QLatin1String("center")) para.alignment = Qt::AlignHCenter;
            else if (v == QLatin1String("right") || v == QLatin1String("end")) para.alignment = Qt::AlignRight;
            else para.alignment = Qt::AlignLeft;
        }
        const QDomElement ind = firstChildByLocalName(pPr, QStringLiteral("ind"));
        if (!ind.isNull()) {
            para.leftIndentMm = qBound(0.0, twipsToMm(attrByLocalName(ind, QStringLiteral("left")), 0.0), 60.0);
            para.firstLineIndentMm = qBound(0.0, twipsToMm(attrByLocalName(ind, QStringLiteral("firstLine")), 0.0), 25.0);
        }
        const QDomElement spacing = firstChildByLocalName(pPr, QStringLiteral("spacing"));
        if (!spacing.isNull()) {
            const QString bef = attrByLocalName(spacing, QStringLiteral("before"));
            const QString aft = attrByLocalName(spacing, QStringLiteral("after"));
            if (!bef.isEmpty()) para.spaceBeforeMm = qBound(0.0, twipsToMm(bef, 0.8), 18.0);
            if (!aft.isEmpty()) para.spaceAfterMm = qBound(0.0, twipsToMm(aft, 1.6), 18.0);
        }
        if (!firstChildByLocalName(pPr, QStringLiteral("pageBreakBefore")).isNull()) {
            para.pageBreakBefore = true;
        }
        if (!firstChildByLocalName(pPr, QStringLiteral("numPr")).isNull()) {
            para.isListItem = true;
        }
        const QDomElement shd = firstChildByLocalName(pPr, QStringLiteral("shd"));
        if (!shd.isNull()) {
            para.shadingFill = parseHexColor(attrByLocalName(shd, QStringLiteral("fill")));
        }
        const QDomElement sectPr = firstChildByLocalName(pPr, QStringLiteral("sectPr"));
        if (!sectPr.isNull()) {
            para.hasSectionBreak = true;
            para.sectionSpec = parseSectionPr(sectPr);
        }
    }

    for (QDomNode n = pEl.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (!n.isElement()) continue;
        const QDomElement ch = n.toElement();
        const QString ln = localName(ch);
        if (ln == QLatin1String("r")) {
            parseRunNode(ch, para, false, false);
        } else if (ln == QLatin1String("ins")) {
            for (QDomNode cn = ch.firstChild(); !cn.isNull(); cn = cn.nextSibling()) {
                if (cn.isElement() && localName(cn) == QLatin1String("r")) {
                    parseRunNode(cn.toElement(), para, true, false);
                }
            }
        } else if (ln == QLatin1String("del")) {
            for (QDomNode cn = ch.firstChild(); !cn.isNull(); cn = cn.nextSibling()) {
                if (cn.isElement() && localName(cn) == QLatin1String("r")) {
                    parseRunNode(cn.toElement(), para, false, true);
                }
            }
        } else if (ln == QLatin1String("hyperlink") || ln == QLatin1String("sdt")) {
            QList<QDomElement> stack{ch};
            while (!stack.isEmpty()) {
                const QDomElement cur = stack.takeFirst();
                for (QDomNode cn = cur.firstChild(); !cn.isNull(); cn = cn.nextSibling()) {
                    if (!cn.isElement()) continue;
                    const QDomElement cel = cn.toElement();
                    if (localName(cel) == QLatin1String("r")) {
                        parseRunNode(cel, para, false, false);
                    } else if (localName(cel) == QLatin1String("sdtContent")) {
                        stack.append(cel);
                    }
                }
            }
        } else if (ln == QLatin1String("oMath") || ln == QLatin1String("oMathPara")) {
            const QString mathTxt = extractOmmlText(ch).trimmed();
            if (!mathTxt.isEmpty()) {
                DocxRun mRun;
                mRun.text = mathTxt;
                mRun.italic = true;
                mRun.isMath = true;
                mRun.color = QColor(15, 55, 115);
                para.runs.append(mRun);
            }
        }
    }

    return para;
}

DocxTable parseTableElement(const QDomElement &tblEl)
{
    DocxTable tbl;
    const QDomElement tblPr = firstChildByLocalName(tblEl, QStringLiteral("tblPr"));
    if (!tblPr.isNull()) {
        const QDomElement borders = firstChildByLocalName(tblPr, QStringLiteral("tblBorders"));
        if (!borders.isNull()) {
            const QDomElement topB = firstChildByLocalName(borders, QStringLiteral("top"));
            const QDomElement insH = firstChildByLocalName(borders, QStringLiteral("insideH"));
            if (!topB.isNull() && attrByLocalName(topB, QStringLiteral("val")) == QLatin1String("none") &&
                !insH.isNull() && attrByLocalName(insH, QStringLiteral("val")) == QLatin1String("none")) {
                tbl.hasBorders = false;
            }
        }
    }
    const QDomElement tblGrid = firstChildByLocalName(tblEl, QStringLiteral("tblGrid"));
    if (!tblGrid.isNull()) {
        for (QDomNode n = tblGrid.firstChild(); !n.isNull(); n = n.nextSibling()) {
            if (n.isElement() && localName(n) == QLatin1String("gridCol")) {
                tbl.gridColsMm.append(twipsToMm(attrByLocalName(n.toElement(), QStringLiteral("w")), 25.0));
            }
        }
    }

    for (QDomNode rn = tblEl.firstChild(); !rn.isNull(); rn = rn.nextSibling()) {
        if (!rn.isElement() || localName(rn) != QLatin1String("tr")) continue;
        const QDomElement trEl = rn.toElement();
        DocxTableRow row;
        const QDomElement trPr = firstChildByLocalName(trEl, QStringLiteral("trPr"));
        if (!trPr.isNull()) {
            if (!firstChildByLocalName(trPr, QStringLiteral("tblHeader")).isNull()) {
                row.isHeader = true;
            }
            const QDomElement trHeight = firstChildByLocalName(trPr, QStringLiteral("trHeight"));
            if (!trHeight.isNull()) {
                row.minHeightMm = qBound(0.0, twipsToMm(attrByLocalName(trHeight, QStringLiteral("val")), 0.0), 80.0);
            }
        }
        for (QDomNode cn = trEl.firstChild(); !cn.isNull(); cn = cn.nextSibling()) {
            if (!cn.isElement() || localName(cn) != QLatin1String("tc")) continue;
            const QDomElement tcEl = cn.toElement();
            DocxTableCell cell;
            const QDomElement tcPr = firstChildByLocalName(tcEl, QStringLiteral("tcPr"));
            if (!tcPr.isNull()) {
                const QDomElement gs = firstChildByLocalName(tcPr, QStringLiteral("gridSpan"));
                if (!gs.isNull()) {
                    cell.gridSpan = qMax(1, attrByLocalName(gs, QStringLiteral("val")).toInt());
                }
                const QDomElement vm = firstChildByLocalName(tcPr, QStringLiteral("vMerge"));
                if (!vm.isNull()) {
                    const QString vmv = attrByLocalName(vm, QStringLiteral("val")).toLower();
                    if (vmv == QLatin1String("restart")) cell.vMergeRestart = true;
                    else cell.vMergeContinue = true;
                }
                const QDomElement shd = firstChildByLocalName(tcPr, QStringLiteral("shd"));
                if (!shd.isNull()) {
                    cell.fillColor = parseHexColor(attrByLocalName(shd, QStringLiteral("fill")));
                }
            }
            for (QDomNode bn = tcEl.firstChild(); !bn.isNull(); bn = bn.nextSibling()) {
                if (bn.isElement() && localName(bn) == QLatin1String("p")) {
                    cell.paragraphs.append(parseParagraphElement(bn.toElement()));
                }
            }
            row.cells.append(cell);
        }
        if (!row.cells.isEmpty()) {
            tbl.rows.append(row);
        }
    }

    return tbl;
}

QList<DocxBlock> parseContainerBlocks(const QDomElement &container)
{
    QList<DocxBlock> blocks;
    for (QDomNode n = container.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (!n.isElement()) continue;
        const QDomElement el = n.toElement();
        const QString ln = localName(el);
        if (ln == QLatin1String("p")) {
            DocxBlock b;
            b.kind = DocxBlock::Paragraph;
            b.para = parseParagraphElement(el);
            blocks.append(b);
        } else if (ln == QLatin1String("tbl")) {
            DocxBlock b;
            b.kind = DocxBlock::Table;
            b.table = parseTableElement(el);
            blocks.append(b);
        } else if (ln == QLatin1String("sdt")) {
            const QDomElement content = firstChildByLocalName(el, QStringLiteral("sdtContent"));
            if (!content.isNull()) {
                blocks.append(parseContainerBlocks(content));
            }
        }
    }
    return blocks;
}

bool readPkgXml(const AiOoxmlPackage &pkg, const QString &partPath, QDomDocument &doc, QString *errOut = nullptr)
{
    const QByteArray bytes = pkg.partBytes(partPath);
    if (bytes.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Часть OOXML '%1' не найдена или пуста.").arg(partPath);
        return false;
    }
    return AiOoxmlPackage::setDomContentPreserveSpaces(doc, bytes, errOut);
}

QHash<QString, QString> parseRelsMap(const AiOoxmlPackage &pkg, const QString &relsPartPath)
{
    QHash<QString, QString> map;
    QDomDocument doc;
    if (!readPkgXml(pkg, relsPartPath, doc)) return map;
    const QDomElement root = doc.documentElement();
    for (QDomNode n = root.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (!n.isElement() || localName(n) != QLatin1String("Relationship")) continue;
        const QDomElement rel = n.toElement();
        const QString id = rel.attribute(QStringLiteral("Id"));
        const QString target = rel.attribute(QStringLiteral("Target"));
        if (!id.isEmpty() && !target.isEmpty()) {
            map.insert(id, target);
        }
    }
    return map;
}

bool containsGostStampKeywords(const QList<DocxBlock> &blocks)
{
    for (const DocxBlock &b : blocks) {
        if (b.kind != DocxBlock::Table) continue;
        for (const DocxTableRow &row : b.table.rows) {
            for (const DocxTableCell &c : row.cells) {
                const QString t = c.plainText().toLower();
                if (t.contains(QStringLiteral("изм.")) || t.contains(QStringLiteral("№ докум")) ||
                    t.contains(QStringLiteral("подп.")) || t.contains(QStringLiteral("инв. №")) ||
                    t.contains(QStringLiteral("лист")) || t.contains(QStringLiteral("форма 5")) ||
                    t.contains(QStringLiteral("форма 6"))) {
                    return true;
                }
            }
        }
    }
    return false;
}

struct TableLayoutMetrics
{
    int totalCols = 0;
    QList<double> colWidthsMm;
    QList<double> rowHeightsMm;
    // cellGrid[row][col] = index in row.cells (-1 if covered by gridSpan/vMerge)
    QList<QList<int>> cellStartGrid;
    // spanRows[row][cellIdx] = vertical span count (>=1)
    QList<QList<int>> cellRowSpans;
    // startCol[row][cellIdx] = starting column index
    QList<QList<int>> cellStartCols;
};

TableLayoutMetrics computeDocxTableLayout(const DocxTable &tbl, double availWidthMm, const QString &fontFamily, double basePt)
{
    TableLayoutMetrics m;
    int maxCols = tbl.gridColsMm.size();
    for (const DocxTableRow &row : tbl.rows) {
        int rowCols = 0;
        for (const DocxTableCell &c : row.cells) rowCols += qMax(1, c.gridSpan);
        maxCols = qMax(maxCols, rowCols);
    }
    m.totalCols = qMax(1, maxCols);

    // Column widths
    if (tbl.gridColsMm.size() == m.totalCols) {
        double sum = 0.0;
        for (double w : tbl.gridColsMm) sum += qMax(4.0, w);
        const double factor = (sum > 0.0) ? (availWidthMm / sum) : 1.0;
        for (double w : tbl.gridColsMm) m.colWidthsMm.append(qMax(4.0, w * factor));
    } else {
        const double each = availWidthMm / m.totalCols;
        for (int c = 0; c < m.totalCols; ++c) m.colWidthsMm.append(each);
    }

    const int nRows = tbl.rows.size();
    m.cellStartCols.resize(nRows);
    m.cellRowSpans.resize(nRows);

    // Track active vMerge anchors by column: pair(rowIdx, cellIdx)
    QVector<QPair<int, int>> activeVMerge(m.totalCols, {-1, -1});

    for (int r = 0; r < nRows; ++r) {
        const DocxTableRow &row = tbl.rows.at(r);
        m.cellStartCols[r].resize(row.cells.size());
        m.cellRowSpans[r].fill(1, row.cells.size());

        int colCursor = 0;
        for (int ci = 0; ci < row.cells.size(); ++ci) {
            const DocxTableCell &cell = row.cells.at(ci);
            const int span = qBound(1, cell.gridSpan, qMax(1, m.totalCols - colCursor));
            m.cellStartCols[r][ci] = colCursor;
            if (cell.vMergeContinue) {
                if (colCursor < activeVMerge.size() && activeVMerge[colCursor].first >= 0) {
                    const auto anchor = activeVMerge[colCursor];
                    m.cellRowSpans[anchor.first][anchor.second] += 1;
                }
                m.cellRowSpans[r][ci] = 0; // covered by vertical merge above
            } else if (cell.vMergeRestart) {
                for (int k = 0; k < span && (colCursor + k) < activeVMerge.size(); ++k) {
                    activeVMerge[colCursor + k] = {r, ci};
                }
            } else {
                for (int k = 0; k < span && (colCursor + k) < activeVMerge.size(); ++k) {
                    activeVMerge[colCursor + k] = {-1, -1};
                }
            }
            colCursor += span;
        }
    }

    // Compute row heights
    m.rowHeightsMm.resize(nRows);
    for (int r = 0; r < nRows; ++r) {
        const DocxTableRow &row = tbl.rows.at(r);
        double maxH = qMax(5.2, row.minHeightMm);
        for (int ci = 0; ci < row.cells.size(); ++ci) {
            if (m.cellRowSpans[r][ci] <= 0) continue;
            const DocxTableCell &cell = row.cells.at(ci);
            const int c0 = m.cellStartCols[r][ci];
            const int span = qBound(1, cell.gridSpan, qMax(1, m.totalCols - c0));
            double cw = 0.0;
            for (int k = 0; k < span && (c0 + k) < m.colWidthsMm.size(); ++k) cw += m.colWidthsMm[c0 + k];
            const QString txt = cell.plainText();
            const double textH = measureWrappedTextHeightMm(
                txt, fontFamily, basePt, row.isHeader, false, qMax(5.0, cw - 2.4), Qt::AlignLeft);
            const double needed = textH + 2.2;
            if (m.cellRowSpans[r][ci] == 1) {
                maxH = qMax(maxH, needed);
            } else {
                maxH = qMax(maxH, needed / m.cellRowSpans[r][ci]);
            }
        }
        m.rowHeightsMm[r] = qBound(5.0, maxH, 120.0);
    }

    return m;
}

void drawDocxTableRow(QPainter *p, const DocxTable &tbl, const TableLayoutMetrics &m,
                      int rowIdx, double x0Mm, double y0Mm,
                      const QString &fontFamily, double basePt,
                      bool highlightTrackChanges, int &trackCount)
{
    if (!p || rowIdx < 0 || rowIdx >= tbl.rows.size()) return;
    const DocxTableRow &row = tbl.rows.at(rowIdx);

    for (int ci = 0; ci < row.cells.size(); ++ci) {
        const int rSpan = m.cellRowSpans[rowIdx][ci];
        if (rSpan <= 0) continue; // covered by vMerge above
        const DocxTableCell &cell = row.cells.at(ci);
        const int c0 = m.cellStartCols[rowIdx][ci];
        const int cSpan = qBound(1, cell.gridSpan, qMax(1, m.totalCols - c0));

        double cx = x0Mm;
        for (int k = 0; k < c0 && k < m.colWidthsMm.size(); ++k) cx += m.colWidthsMm[k];
        double cw = 0.0;
        for (int k = 0; k < cSpan && (c0 + k) < m.colWidthsMm.size(); ++k) cw += m.colWidthsMm[c0 + k];
        double ch = 0.0;
        for (int r = rowIdx; r < rowIdx + rSpan && r < m.rowHeightsMm.size(); ++r) ch += m.rowHeightsMm[r];

        const QRectF cellRect(cx, y0Mm, cw, ch);
        if (cell.fillColor.isValid()) {
            p->fillRect(cellRect, cell.fillColor);
        } else if (row.isHeader) {
            p->fillRect(cellRect, QColor(238, 242, 248));
        }

        if (tbl.hasBorders && cell.hasBorder) {
            p->setPen(QPen(QColor(60, 68, 78), 0.22));
            p->drawRect(cellRect);
        }

        // Render cell paragraphs (respecting Track Changes highlights)
        const QRectF textRect = cellRect.adjusted(1.2, 0.9, -1.2, -0.9);
        double curY = textRect.top();
        for (const DocxParagraph &cp : cell.paragraphs) {
            bool hasIns = false;
            bool hasDel = false;
            bool hasBold = row.isHeader;
            QString txt;
            for (const DocxRun &run : cp.runs) {
                if (run.isInserted) { hasIns = true; ++trackCount; }
                if (run.isDeleted) { hasDel = true; ++trackCount; }
                if (run.bold) hasBold = true;
                txt += run.text;
            }
            if (txt.trimmed().isEmpty()) continue;
            const double lineH = measureWrappedTextHeightMm(
                txt, fontFamily, basePt, hasBold, false, qMax(4.0, textRect.width()), cp.alignment);
            const QRectF pRect(textRect.left(), curY, textRect.width(), qMin(lineH, qMax(2.0, textRect.bottom() - curY)));
            QColor col(22, 26, 32);
            if (highlightTrackChanges && hasDel) {
                p->fillRect(pRect, QColor(254, 226, 226));
                col = QColor(185, 28, 28);
            } else if (highlightTrackChanges && hasIns) {
                p->fillRect(pRect, QColor(220, 252, 231));
                col = QColor(21, 128, 61);
            }
            drawWrappedTextMm(p, pRect, txt, fontFamily, basePt, col, hasBold, false,
                              cp.alignment | Qt::AlignVCenter,
                              highlightTrackChanges && hasIns,
                              highlightTrackChanges && hasDel);
            curY += lineH;
            if (curY >= textRect.bottom()) break;
        }
    }
}

void drawDocxHeaderFooterAndFrame(QPainter *p, const PageSpecMm &spec, int pageNum,
                                  const DocxHeaderFooter &header, const DocxHeaderFooter &footer,
                                  const QString &fontFamily, bool drawGostFrame,
                                  AiNativeOfficeRenderResult &resOut)
{
    if (!p) return;

    const bool hasGost = drawGostFrame && (header.looksLikeGostStamp || footer.looksLikeGostStamp);
    if (hasGost) {
        // GOST 21.101 / R 21.1101 sheet frame: 20 mm left, 5 mm top/right/bottom
        const QRectF frameRect(20.0, 5.0, qMax(20.0, spec.widthMm - 25.0), qMax(20.0, spec.heightMm - 10.0));
        p->setPen(QPen(QColor(20, 24, 30), 0.45));
        p->drawRect(frameRect);
        resOut.gostStampRendered = true;
    }

    // Header blocks (compact band above content)
    if (!header.blocks.isEmpty()) {
        double hy = hasGost ? 6.0 : qMin(spec.headerDistMm, qMax(3.0, spec.marginTopMm - 7.0));
        const double hx = hasGost ? 21.0 : spec.marginLeftMm;
        const double hw = hasGost ? (spec.widthMm - 27.0) : spec.contentWidthMm();
        for (const DocxBlock &b : header.blocks) {
            if (b.kind == DocxBlock::Paragraph) {
                QString txt;
                for (const DocxRun &r : b.para.runs) txt += r.text;
                txt = txt.trimmed();
                if (txt.isEmpty()) continue;
                const double hh = measureWrappedTextHeightMm(txt, fontFamily, 8.0, false, false, hw, b.para.alignment);
                drawWrappedTextMm(p, QRectF(hx, hy, hw, hh), txt, fontFamily, 8.0,
                                  QColor(80, 90, 105), false, false, b.para.alignment);
                hy += hh + 0.5;
            } else if (b.kind == DocxBlock::Table && !b.table.rows.isEmpty()) {
                const TableLayoutMetrics tm = computeDocxTableLayout(b.table, hw, fontFamily, 7.5);
                int dummyTrack = 0;
                for (int r = 0; r < b.table.rows.size(); ++r) {
                    drawDocxTableRow(p, b.table, tm, r, hx, hy, fontFamily, 7.5, false, dummyTrack);
                    hy += tm.rowHeightsMm[r];
                }
            }
        }
    }

    // Footer blocks (GOST Form 5/6 title block stamp or running footer)
    if (!footer.blocks.isEmpty()) {
        const double fx = hasGost ? 20.0 : spec.marginLeftMm;
        const double fw = hasGost ? (spec.widthMm - 25.0) : spec.contentWidthMm();
        double totalFooterH = 0.0;
        QList<TableLayoutMetrics> tblMetrics;
        for (const DocxBlock &b : footer.blocks) {
            if (b.kind == DocxBlock::Table && !b.table.rows.isEmpty()) {
                const TableLayoutMetrics tm = computeDocxTableLayout(b.table, fw, fontFamily, 7.2);
                double th = 0.0;
                for (double rh : tm.rowHeightsMm) th += rh;
                totalFooterH += th;
                tblMetrics.append(tm);
            } else if (b.kind == DocxBlock::Paragraph) {
                QString txt;
                for (const DocxRun &r : b.para.runs) txt += r.text;
                if (!txt.trimmed().isEmpty()) {
                    totalFooterH += measureWrappedTextHeightMm(txt.trimmed(), fontFamily, 8.0, false, false, fw, b.para.alignment);
                }
            }
        }
        const double bottomAnchor = hasGost ? (spec.heightMm - 5.0) : (spec.heightMm - qMin(spec.footerDistMm, 6.0));
        double fy = qMax(spec.heightMm * 0.55, bottomAnchor - totalFooterH);
        int tblIdx = 0;
        for (const DocxBlock &b : footer.blocks) {
            if (b.kind == DocxBlock::Table && !b.table.rows.isEmpty()) {
                const TableLayoutMetrics &tm = tblMetrics.at(tblIdx++);
                int dummyTrack = 0;
                for (int r = 0; r < b.table.rows.size(); ++r) {
                    drawDocxTableRow(p, b.table, tm, r, fx, fy, fontFamily, 7.2, false, dummyTrack);
                    fy += tm.rowHeightsMm[r];
                }
                if (hasGost) resOut.gostStampRendered = true;
            } else if (b.kind == DocxBlock::Paragraph) {
                QString txt;
                for (const DocxRun &r : b.para.runs) txt += r.text;
                txt = txt.trimmed();
                if (txt.isEmpty()) continue;
                const double hh = measureWrappedTextHeightMm(txt, fontFamily, 8.0, false, false, fw, b.para.alignment);
                drawWrappedTextMm(p, QRectF(fx, fy, fw, hh), txt, fontFamily, 8.0,
                                  QColor(80, 90, 105), false, false, b.para.alignment);
                fy += hh;
            }
        }
    } else {
        // Subtle page number in bottom right when no custom footer exists
        drawWrappedTextMm(p, QRectF(spec.marginLeftMm, spec.heightMm - 10.0, spec.contentWidthMm(), 5.0),
                          QString::number(pageNum), fontFamily, 8.0,
                          QColor(110, 120, 132), false, false, Qt::AlignRight);
    }
}

bool renderDocxInternal(const QString &docxPath, NativePageCanvas &canvas,
                        AiNativeOfficeRenderResult &resOut, const AiNativeOfficeRenderOptions &opts)
{
    resOut.format = QStringLiteral("docx");
    AiOoxmlPackage pkg;
    QString err;
    if (!pkg.open(docxPath, AiOoxmlArchive::effectiveDefaultLimits(), &err)) {
        resOut.error = QStringLiteral("Не удалось открыть DOCX '%1': %2").arg(docxPath, err);
        return false;
    }

    QDomDocument docXml;
    if (!readPkgXml(pkg, QStringLiteral("word/document.xml"), docXml, &err)) {
        resOut.error = QStringLiteral("Не удалось прочитать word/document.xml: %1").arg(err);
        return false;
    }

    const QHash<QString, QString> rels = parseRelsMap(pkg, QStringLiteral("word/_rels/document.xml.rels"));

    const QDomElement body = firstChildByLocalName(docXml.documentElement(), QStringLiteral("body"));
    if (body.isNull()) {
        resOut.error = QStringLiteral("В word/document.xml отсутствует элемент <w:body>.");
        return false;
    }

    // Parse final sectPr (default page layout + header/footer refs)
    const QDomElement bodySectPr = firstChildByLocalName(body, QStringLiteral("sectPr"));
    PageSpecMm defaultSpec = parseSectionPr(bodySectPr);

    DocxHeaderFooter defaultHeader, defaultFooter;
    if (!bodySectPr.isNull()) {
        for (QDomNode n = bodySectPr.firstChild(); !n.isNull(); n = n.nextSibling()) {
            if (!n.isElement()) continue;
            const QDomElement refEl = n.toElement();
            const QString ln = localName(refEl);
            if (ln != QLatin1String("headerReference") && ln != QLatin1String("footerReference")) continue;
            const QString rId = attrByLocalName(refEl, QStringLiteral("id"));
            const QString target = rels.value(rId);
            if (target.isEmpty()) continue;
            const QString partPath = target.startsWith(QLatin1String("word/")) ? target : (QStringLiteral("word/") + target);
            QDomDocument hfDoc;
            if (!readPkgXml(pkg, partPath, hfDoc)) continue;
            const QList<DocxBlock> hfBlocks = parseContainerBlocks(hfDoc.documentElement());
            if (ln == QLatin1String("headerReference") && defaultHeader.blocks.isEmpty()) {
                defaultHeader.blocks = hfBlocks;
                defaultHeader.looksLikeGostStamp = containsGostStampKeywords(hfBlocks);
            } else if (ln == QLatin1String("footerReference") && defaultFooter.blocks.isEmpty()) {
                defaultFooter.blocks = hfBlocks;
                defaultFooter.looksLikeGostStamp = containsGostStampKeywords(hfBlocks);
            }
        }
    }

    // Preload media images referenced by document.xml.rels
    QHash<QString, QImage> mediaImages;
    for (auto it = rels.constBegin(); it != rels.constEnd(); ++it) {
        const QString t = it.value();
        if (!t.contains(QStringLiteral("media/"), Qt::CaseInsensitive)) continue;
        const QString partPath = t.startsWith(QLatin1String("word/")) ? t : (QStringLiteral("word/") + t);
        const QByteArray bytes = pkg.partBytes(partPath);
        if (!bytes.isEmpty()) {
            QImage img;
            if (img.loadFromData(bytes) && !img.isNull()) {
                mediaImages.insert(it.key(), img);
            }
        }
    }

    const QList<DocxBlock> blocks = parseContainerBlocks(body);
    const QString fontFamily = pickDefaultFontFamily(opts.defaultFontFamily);

    // Reserve footer space if GOST stamp table exists in footer
    const bool hasFooterStamp = opts.drawGostFrameAndStamp && defaultFooter.looksLikeGostStamp;
    if (hasFooterStamp) {
        defaultSpec.marginBottomMm = qMax(defaultSpec.marginBottomMm, 48.0);
        defaultSpec.marginLeftMm = qMax(defaultSpec.marginLeftMm, 23.0);
        defaultSpec.marginRightMm = qMax(defaultSpec.marginRightMm, 8.0);
        defaultSpec.marginTopMm = qMax(defaultSpec.marginTopMm, 12.0);
    }

    PageSpecMm activeSpec = defaultSpec;
    if (!canvas.beginPage(activeSpec, err)) {
        resOut.error = err;
        return false;
    }
    drawDocxHeaderFooterAndFrame(canvas.painter(), activeSpec, canvas.pageCount(),
                                 defaultHeader, defaultFooter, fontFamily,
                                 opts.drawGostFrameAndStamp, resOut);

    double curY = activeSpec.marginTopMm;
    auto startNewPage = [&](const PageSpecMm &nextSpec) -> bool {
        activeSpec = nextSpec;
        if (hasFooterStamp) {
            activeSpec.marginBottomMm = qMax(activeSpec.marginBottomMm, 48.0);
            activeSpec.marginLeftMm = qMax(activeSpec.marginLeftMm, 23.0);
        }
        if (!canvas.beginPage(activeSpec, err)) {
            return false;
        }
        drawDocxHeaderFooterAndFrame(canvas.painter(), activeSpec, canvas.pageCount(),
                                     defaultHeader, defaultFooter, fontFamily,
                                     opts.drawGostFrameAndStamp, resOut);
        curY = activeSpec.marginTopMm;
        return true;
    };

    for (const DocxBlock &block : blocks) {
        if (canvas.pageLimitHit()) break;

        if (block.kind == DocxBlock::Paragraph) {
            const DocxParagraph &para = block.para;
            if (para.pageBreakBefore && curY > activeSpec.marginTopMm + 1.0) {
                if (!startNewPage(activeSpec)) break;
            }

            curY += para.spaceBeforeMm;
            const double xLeft = activeSpec.marginLeftMm + para.leftIndentMm;
            const double availW = qMax(20.0, activeSpec.contentWidthMm() - para.leftIndentMm);
            const double bottomLimit = activeSpec.heightMm - activeSpec.marginBottomMm;

            // Render embedded images in this paragraph
            for (const DocxRun &r : para.runs) {
                if (r.imageRelId.isEmpty()) continue;
                const QImage img = mediaImages.value(r.imageRelId);
                if (img.isNull()) continue;
                double drawW = r.imageWidthMm > 1.0 ? r.imageWidthMm : qMin(availW, img.width() * kMmPerInch / 96.0);
                double drawH = r.imageHeightMm > 1.0 ? r.imageHeightMm : (drawW * img.height() / qMax(1, img.width()));
                if (drawW > availW) {
                    const double ratio = availW / drawW;
                    drawW = availW;
                    drawH *= ratio;
                }
                const double maxImgH = qMax(20.0, activeSpec.contentHeightMm() - 10.0);
                if (drawH > maxImgH) {
                    const double ratio = maxImgH / drawH;
                    drawH = maxImgH;
                    drawW *= ratio;
                }
                if (curY + drawH > bottomLimit && curY > activeSpec.marginTopMm + 1.0) {
                    if (!startNewPage(activeSpec)) break;
                }
                double imgX = xLeft;
                if (para.alignment == Qt::AlignHCenter) imgX = xLeft + (availW - drawW) * 0.5;
                else if (para.alignment == Qt::AlignRight) imgX = xLeft + (availW - drawW);
                canvas.painter()->drawImage(QRectF(imgX, curY, drawW, drawH), img);
                canvas.painter()->setPen(QPen(QColor(180, 188, 198), 0.2));
                canvas.painter()->drawRect(QRectF(imgX, curY, drawW, drawH));
                ++resOut.imagesRendered;
                curY += drawH + 2.0;
            }

            // Aggregate text & detect styling / track changes / OMML math
            double ptSize = 10.5;
            bool bold = false;
            bool italic = false;
            bool hasIns = false;
            bool hasDel = false;
            bool hasMath = false;
            QColor textColor(20, 24, 30);

            if (para.headingLevel == 1) { ptSize = 14.5; bold = true; textColor = QColor(15, 40, 80); }
            else if (para.headingLevel == 2) { ptSize = 12.5; bold = true; textColor = QColor(20, 50, 95); }
            else if (para.headingLevel == 3) { ptSize = 11.2; bold = true; }

            QString normalText;
            QString insText;
            QString delText;
            for (const DocxRun &r : para.runs) {
                if (!r.imageRelId.isEmpty()) continue;
                if (r.bold) bold = true;
                if (r.italic) italic = true;
                if (r.fontSizePt > 0.0 && para.headingLevel == 0) ptSize = qBound(7.0, r.fontSizePt, 28.0);
                if (r.color.isValid() && !r.isInserted && !r.isDeleted) textColor = r.color;
                if (r.isMath) { hasMath = true; ++resOut.formulasRendered; }
                if (r.isInserted) {
                    hasIns = true;
                    ++resOut.trackChangesHighlighted;
                    insText += r.text;
                    normalText += r.text;
                } else if (r.isDeleted) {
                    hasDel = true;
                    ++resOut.trackChangesHighlighted;
                    delText += r.text;
                } else {
                    normalText += r.text;
                }
            }

            if (para.isListItem && !normalText.trimmed().isEmpty()) {
                normalText = QStringLiteral("• ") + normalText;
            }

            // Draw deleted track-change segment first (red strikethrough pill) if present
            if (opts.highlightTrackChanges && hasDel && !delText.trimmed().isEmpty()) {
                const double dh = measureWrappedTextHeightMm(delText, fontFamily, ptSize, bold, italic, availW, para.alignment);
                if (curY + dh > bottomLimit && curY > activeSpec.marginTopMm + 1.0) {
                    if (!startNewPage(activeSpec)) break;
                }
                const QRectF delRect(xLeft, curY, availW, dh);
                canvas.painter()->fillRect(delRect, QColor(254, 226, 226));
                drawWrappedTextMm(canvas.painter(), delRect, delText, fontFamily, ptSize,
                                  QColor(185, 28, 28), bold, italic, para.alignment, false, true);
                curY += dh + 0.6;
            }

            if (!normalText.trimmed().isEmpty()) {
                const QString drawTxt = (para.firstLineIndentMm > 1.0 && para.alignment == Qt::AlignLeft)
                    ? (QStringLiteral("    ") + normalText)
                    : normalText;
                const double ph = measureWrappedTextHeightMm(drawTxt, fontFamily, ptSize, bold, italic, availW, para.alignment);
                if (curY + ph > bottomLimit && curY > activeSpec.marginTopMm + 1.0) {
                    if (!startNewPage(activeSpec)) break;
                }
                const QRectF pRect(xLeft, curY, availW, ph);
                if (opts.highlightTrackChanges && hasIns && !insText.trimmed().isEmpty()) {
                    canvas.painter()->fillRect(pRect, QColor(220, 252, 231));
                    textColor = QColor(21, 128, 61);
                } else if (para.shadingFill.isValid()) {
                    canvas.painter()->fillRect(pRect, para.shadingFill);
                } else if (hasMath) {
                    canvas.painter()->fillRect(pRect, QColor(240, 246, 255));
                }
                drawWrappedTextMm(canvas.painter(), pRect, drawTxt, fontFamily, ptSize,
                                  textColor, bold, italic || hasMath, para.alignment,
                                  opts.highlightTrackChanges && hasIns, false);
                curY += ph + para.spaceAfterMm;
            } else if (para.runs.isEmpty()) {
                curY += 2.6;
            }

            if (para.hasExplicitPageBreak) {
                if (!startNewPage(activeSpec)) break;
            } else if (para.hasSectionBreak) {
                if (!startNewPage(para.sectionSpec)) break;
            }
        } else if (block.kind == DocxBlock::Table && !block.table.rows.isEmpty()) {
            const DocxTable &tbl = block.table;
            const double tblX = activeSpec.marginLeftMm;
            const double tblW = activeSpec.contentWidthMm();
            const TableLayoutMetrics tm = computeDocxTableLayout(tbl, tblW, fontFamily, 9.0);
            const double bottomLimit = activeSpec.heightMm - activeSpec.marginBottomMm;

            const bool repeatHeader = tbl.rows.size() > 1 && tbl.rows.first().isHeader;
            for (int r = 0; r < tbl.rows.size(); ++r) {
                if (canvas.pageLimitHit()) break;
                const double rh = tm.rowHeightsMm.at(r);
                if (curY + rh > bottomLimit && curY > activeSpec.marginTopMm + 1.0) {
                    if (!startNewPage(activeSpec)) break;
                    if (repeatHeader && r > 0) {
                        drawDocxTableRow(canvas.painter(), tbl, tm, 0, tblX, curY, fontFamily, 9.0,
                                         opts.highlightTrackChanges, resOut.trackChangesHighlighted);
                        curY += tm.rowHeightsMm.at(0);
                    }
                }
                drawDocxTableRow(canvas.painter(), tbl, tm, r, tblX, curY, fontFamily, 9.0,
                                 opts.highlightTrackChanges, resOut.trackChangesHighlighted);
                curY += rh;
            }
            ++resOut.tablesRendered;
            curY += 2.5;
        }
    }

    canvas.finish();
    resOut.pageCount = canvas.pageCount();
    resOut.ok = resOut.pageCount > 0;
    return resOut.ok;
}

// ============================================================================
// XLSX Parser & Renderer (uses AiExcelWorkbookModel + OOXML cols/styles/pageSetup)
// ============================================================================

struct XlsxMergeRect
{
    int r1 = 0, c1 = 0, r2 = 0, c2 = 0; // 1-based inclusive
};

int colLettersToNum(const QString &letters)
{
    int col = 0;
    for (QChar ch : letters.toUpper()) {
        if (ch < QLatin1Char('A') || ch > QLatin1Char('Z')) break;
        col = col * 26 + (ch.unicode() - 'A' + 1);
    }
    return col;
}

bool parseCellRefRc(const QString &ref, int &rowOut, int &colOut)
{
    static const QRegularExpression rx(QStringLiteral("^\\$?([A-Za-z]+)\\$?(\\d+)$"));
    const QRegularExpressionMatch m = rx.match(ref.trimmed());
    if (!m.hasMatch()) return false;
    colOut = colLettersToNum(m.captured(1));
    rowOut = m.captured(2).toInt();
    return rowOut > 0 && colOut > 0;
}

XlsxMergeRect parseMergeRange(const QString &rangeRef)
{
    XlsxMergeRect mr;
    const QStringList parts = rangeRef.split(QLatin1Char(':'));
    if (parts.size() != 2) return mr;
    if (!parseCellRefRc(parts[0], mr.r1, mr.c1)) return {};
    if (!parseCellRefRc(parts[1], mr.r2, mr.c2)) return {};
    if (mr.r1 > mr.r2) std::swap(mr.r1, mr.r2);
    if (mr.c1 > mr.c2) std::swap(mr.c1, mr.c2);
    return mr;
}

struct XlsxStyleMeta
{
    bool bold = false;
    QColor fillColor;
    int alignment = 0; // 0 = auto, else Qt::AlignLeft/HCenter/Right
};

struct XlsxSheetVisualMeta
{
    QHash<int, double> colWidthChars; // 1-based col -> Excel char width
    QHash<qint64, int> cellStyleIdx;  // (row<<20)|col -> s index
    bool landscape = false;
    int paperSize = 9; // 9=A4, 8=A3
};

QVector<XlsxStyleMeta> parseXlsxStyles(const AiOoxmlPackage &pkg)
{
    QVector<XlsxStyleMeta> styles;
    QDomDocument doc;
    if (!readPkgXml(pkg, QStringLiteral("xl/styles.xml"), doc)) return styles;

    QVector<bool> fontBold;
    const QDomElement fonts = firstChildByLocalName(doc.documentElement(), QStringLiteral("fonts"));
    if (!fonts.isNull()) {
        for (QDomNode n = fonts.firstChild(); !n.isNull(); n = n.nextSibling()) {
            if (n.isElement() && localName(n) == QLatin1String("font")) {
                fontBold.append(!firstChildByLocalName(n.toElement(), QStringLiteral("b")).isNull());
            }
        }
    }

    QVector<QColor> fillColors;
    const QDomElement fills = firstChildByLocalName(doc.documentElement(), QStringLiteral("fills"));
    if (!fills.isNull()) {
        for (QDomNode n = fills.firstChild(); !n.isNull(); n = n.nextSibling()) {
            if (n.isElement() && localName(n) == QLatin1String("fill")) {
                QColor c;
                const QDomElement pf = firstChildByLocalName(n.toElement(), QStringLiteral("patternFill"));
                if (!pf.isNull() && pf.attribute(QStringLiteral("patternType")) == QLatin1String("solid")) {
                    const QDomElement fg = firstChildByLocalName(pf, QStringLiteral("fgColor"));
                    if (!fg.isNull()) {
                        c = parseHexColor(fg.attribute(QStringLiteral("rgb")));
                    }
                }
                fillColors.append(c);
            }
        }
    }

    const QDomElement cellXfs = firstChildByLocalName(doc.documentElement(), QStringLiteral("cellXfs"));
    if (!cellXfs.isNull()) {
        for (QDomNode n = cellXfs.firstChild(); !n.isNull(); n = n.nextSibling()) {
            if (!n.isElement() || localName(n) != QLatin1String("xf")) continue;
            const QDomElement xf = n.toElement();
            XlsxStyleMeta sm;
            const int fi = xf.attribute(QStringLiteral("fontId"), QStringLiteral("-1")).toInt();
            if (fi >= 0 && fi < fontBold.size()) sm.bold = fontBold[fi];
            const int fli = xf.attribute(QStringLiteral("fillId"), QStringLiteral("-1")).toInt();
            if (fli >= 0 && fli < fillColors.size()) sm.fillColor = fillColors[fli];
            const QDomElement al = firstChildByLocalName(xf, QStringLiteral("alignment"));
            if (!al.isNull()) {
                const QString h = al.attribute(QStringLiteral("horizontal")).toLower();
                if (h == QLatin1String("center")) sm.alignment = Qt::AlignHCenter;
                else if (h == QLatin1String("right")) sm.alignment = Qt::AlignRight;
                else if (h == QLatin1String("left")) sm.alignment = Qt::AlignLeft;
            }
            styles.append(sm);
        }
    }
    return styles;
}

XlsxSheetVisualMeta parseXlsxSheetVisualMeta(const AiOoxmlPackage &pkg, const QString &sheetPartPath)
{
    XlsxSheetVisualMeta meta;
    QDomDocument doc;
    if (!readPkgXml(pkg, sheetPartPath, doc)) return meta;
    const QDomElement root = doc.documentElement();

    const QDomElement colsEl = firstChildByLocalName(root, QStringLiteral("cols"));
    if (!colsEl.isNull()) {
        for (QDomNode n = colsEl.firstChild(); !n.isNull(); n = n.nextSibling()) {
            if (!n.isElement() || localName(n) != QLatin1String("col")) continue;
            const QDomElement colEl = n.toElement();
            const int cMin = colEl.attribute(QStringLiteral("min")).toInt();
            const int cMax = colEl.attribute(QStringLiteral("max")).toInt();
            const double w = colEl.attribute(QStringLiteral("width")).toDouble();
            if (cMin > 0 && cMax >= cMin && w > 0.0) {
                for (int c = cMin; c <= qMin(cMax, cMin + 100); ++c) {
                    meta.colWidthChars.insert(c, w);
                }
            }
        }
    }

    const QDomElement sheetData = firstChildByLocalName(root, QStringLiteral("sheetData"));
    if (!sheetData.isNull()) {
        for (QDomNode rn = sheetData.firstChild(); !rn.isNull(); rn = rn.nextSibling()) {
            if (!rn.isElement() || localName(rn) != QLatin1String("row")) continue;
            for (QDomNode cn = rn.firstChild(); !cn.isNull(); cn = cn.nextSibling()) {
                if (!cn.isElement() || localName(cn) != QLatin1String("c")) continue;
                const QDomElement cEl = cn.toElement();
                const QString sAttr = cEl.attribute(QStringLiteral("s"));
                if (sAttr.isEmpty()) continue;
                int r = 0, c = 0;
                if (parseCellRefRc(cEl.attribute(QStringLiteral("r")), r, c)) {
                    meta.cellStyleIdx.insert((static_cast<qint64>(r) << 20) | c, sAttr.toInt());
                }
            }
        }
    }

    const QDomElement pageSetup = firstChildByLocalName(root, QStringLiteral("pageSetup"));
    if (!pageSetup.isNull()) {
        meta.landscape = (pageSetup.attribute(QStringLiteral("orientation")).compare(QStringLiteral("landscape"), Qt::CaseInsensitive) == 0);
        const int ps = pageSetup.attribute(QStringLiteral("paperSize")).toInt();
        if (ps > 0) meta.paperSize = ps;
    }

    return meta;
}

bool renderXlsxInternal(const QString &xlsxPath, NativePageCanvas &canvas,
                        AiNativeOfficeRenderResult &resOut, const AiNativeOfficeRenderOptions &opts)
{
    resOut.format = QStringLiteral("xlsx");

    AiExcelWorkbookModel wb;
    QString err;
    if (!AiExcelWorkbookModel::loadFromFile(xlsxPath, wb, &err)) {
        resOut.error = QStringLiteral("Не удалось загрузить XLSX '%1': %2").arg(xlsxPath, err);
        return false;
    }

    AiOoxmlPackage pkg;
    const bool hasPkg = pkg.open(xlsxPath, AiOoxmlArchive::effectiveDefaultLimits());
    const QVector<XlsxStyleMeta> styles = hasPkg ? parseXlsxStyles(pkg) : QVector<XlsxStyleMeta>{};

    // Map sheet names -> worksheet part paths via xl/workbook.xml + xl/_rels/workbook.xml.rels
    QHash<QString, QString> sheetPartByName;
    if (hasPkg) {
        const QHash<QString, QString> wbRels = parseRelsMap(pkg, QStringLiteral("xl/_rels/workbook.xml.rels"));
        QDomDocument wbDoc;
        if (readPkgXml(pkg, QStringLiteral("xl/workbook.xml"), wbDoc)) {
            const QDomElement sheetsEl = firstChildByLocalName(wbDoc.documentElement(), QStringLiteral("sheets"));
            if (!sheetsEl.isNull()) {
                for (QDomNode n = sheetsEl.firstChild(); !n.isNull(); n = n.nextSibling()) {
                    if (!n.isElement() || localName(n) != QLatin1String("sheet")) continue;
                    const QDomElement sEl = n.toElement();
                    const QString name = sEl.attribute(QStringLiteral("name"));
                    const QString rId = attrByLocalName(sEl, QStringLiteral("id"));
                    const QString target = wbRels.value(rId);
                    if (!name.isEmpty() && !target.isEmpty()) {
                        sheetPartByName.insert(name, target.startsWith(QLatin1String("xl/")) ? target : (QStringLiteral("xl/") + target));
                    }
                }
            }
        }
    }

    const QString fontFamily = pickDefaultFontFamily(opts.defaultFontFamily);
    bool renderedAnySheet = false;

    for (const AiExcelSheetSnapshot &sheet : wb.sheets) {
        if (canvas.pageLimitHit()) break;
        if (sheet.hidden) continue;

        const int maxRow = qBound(1, sheet.maxRow, 500);
        const int maxCol = qBound(1, sheet.maxCol, 40);

        const XlsxSheetVisualMeta visualMeta = hasPkg && sheetPartByName.contains(sheet.name)
            ? parseXlsxSheetVisualMeta(pkg, sheetPartByName.value(sheet.name))
            : XlsxSheetVisualMeta{};

        PageSpecMm spec;
        if (visualMeta.paperSize == 8) { // A3
            spec.widthMm = 297.0;
            spec.heightMm = 420.0;
        } else { // A4
            spec.widthMm = 210.0;
            spec.heightMm = 297.0;
        }
        spec.landscape = visualMeta.landscape || (maxCol >= 7);
        if (spec.landscape && spec.widthMm < spec.heightMm) {
            std::swap(spec.widthMm, spec.heightMm);
        }
        spec.marginLeftMm = 12.0;
        spec.marginRightMm = 10.0;
        spec.marginTopMm = 14.0;
        spec.marginBottomMm = 12.0;

        // Parse merges
        QList<XlsxMergeRect> merges;
        for (const QString &mStr : sheet.merges) {
            const XlsxMergeRect mr = parseMergeRange(mStr);
            if (mr.r1 > 0 && mr.c1 > 0) merges.append(mr);
        }

        // Map cell -> merge anchor or covered flag
        QHash<qint64, XlsxMergeRect> mergeAnchor;
        QSet<qint64> mergeCovered;
        for (const XlsxMergeRect &mr : merges) {
            mergeAnchor.insert((static_cast<qint64>(mr.r1) << 20) | mr.c1, mr);
            for (int r = mr.r1; r <= mr.r2; ++r) {
                for (int c = mr.c1; c <= mr.c2; ++c) {
                    if (r == mr.r1 && c == mr.c1) continue;
                    mergeCovered.insert((static_cast<qint64>(r) << 20) | c);
                }
            }
        }

        // Compute column widths scaled to fit page content width cleanly
        QVector<double> colWidthsMm(maxCol + 1, 14.0);
        double totalRawW = 0.0;
        for (int c = 1; c <= maxCol; ++c) {
            double charW = visualMeta.colWidthChars.value(c, 0.0);
            if (charW <= 0.0) {
                int maxLen = 6;
                for (int r = 1; r <= maxRow; ++r) {
                    const qint64 key = (static_cast<qint64>(r) << 20) | c;
                    if (mergeAnchor.contains(key)) continue; // don't bloat one column for wide merged title
                    const auto it = sheet.cells.constFind(key);
                    if (it != sheet.cells.constEnd()) {
                        maxLen = qMax(maxLen, qMin(38, static_cast<int>(it->cachedValue.size())));
                    }
                }
                charW = qBound(7.0, maxLen * 1.15, 36.0);
            }
            colWidthsMm[c] = qBound(8.0, charW * 2.0, 90.0);
            totalRawW += colWidthsMm[c];
        }
        const double availW = spec.contentWidthMm();
        if (totalRawW > 0.0) {
            const double scale = availW / totalRawW;
            for (int c = 1; c <= maxCol; ++c) {
                colWidthsMm[c] = qMax(6.0, colWidthsMm[c] * scale);
            }
        }

        auto cellDisplayText = [&](int r, int c, bool &isNumericOut, bool &isFormulaOut) -> QString {
            isNumericOut = false;
            isFormulaOut = false;
            const auto it = sheet.cells.constFind((static_cast<qint64>(r) << 20) | c);
            if (it == sheet.cells.constEnd()) return {};
            const AiExcelCellSnapshot &cs = it.value();
            isNumericOut = cs.hasNumeric;
            isFormulaOut = !cs.formula.isEmpty();
            if (cs.hasCachedValue && !cs.cachedValue.isEmpty()) return cs.cachedValue;
            if (!cs.formula.isEmpty()) return QLatin1Char('=') + cs.formula;
            return {};
        };

        // Precompute row heights
        const double cellPt = (maxCol > 10) ? 7.5 : 8.5;
        QVector<double> rowHeightsMm(maxRow + 1, 5.4);
        for (int r = 1; r <= maxRow; ++r) {
            if (sheet.hiddenRows.contains(r)) {
                rowHeightsMm[r] = 0.0;
                continue;
            }
            double maxH = 5.6;
            for (int c = 1; c <= maxCol; ++c) {
                const qint64 key = (static_cast<qint64>(r) << 20) | c;
                if (mergeCovered.contains(key)) continue;
                bool isNum = false, isForm = false;
                const QString txt = cellDisplayText(r, c, isNum, isForm);
                if (txt.isEmpty()) continue;
                double cw = colWidthsMm[c];
                int rSpan = 1;
                if (mergeAnchor.contains(key)) {
                    const XlsxMergeRect mr = mergeAnchor.value(key);
                    cw = 0.0;
                    for (int mc = mr.c1; mc <= qMin(mr.c2, maxCol); ++mc) cw += colWidthsMm[mc];
                    rSpan = qMax(1, mr.r2 - mr.r1 + 1);
                }
                const double th = measureWrappedTextHeightMm(txt, fontFamily, cellPt, r == 1, false, qMax(4.0, cw - 1.8), Qt::AlignLeft);
                maxH = qMax(maxH, (th + 1.8) / rSpan);
            }
            rowHeightsMm[r] = qBound(5.2, maxH, 45.0);
        }

        auto beginSheetPage = [&](int sheetPageIdx) -> bool {
            if (!canvas.beginPage(spec, err)) return false;
            QPainter *p = canvas.painter();
            // Sheet title bar
            const QRectF titleRect(spec.marginLeftMm, 5.0, availW, 6.5);
            p->fillRect(titleRect, QColor(236, 242, 250));
            p->setPen(QPen(QColor(180, 196, 218), 0.25));
            p->drawRect(titleRect);
            const QString headerTitle = sheetPageIdx > 1
                ? QStringLiteral("%1 (стр. %2)").arg(sheet.name).arg(sheetPageIdx)
                : sheet.name;
            drawWrappedTextMm(p, titleRect.adjusted(2.0, 0.4, -2.0, -0.4), headerTitle,
                              fontFamily, 10.0, QColor(18, 42, 78), true, false, Qt::AlignLeft | Qt::AlignVCenter);
            // Footer
            drawWrappedTextMm(p, QRectF(spec.marginLeftMm, spec.heightMm - 8.5, availW, 4.5),
                              QStringLiteral("%1 — стр. %2").arg(QFileInfo(xlsxPath).fileName()).arg(canvas.pageCount()),
                              fontFamily, 7.5, QColor(100, 110, 125), false, false, Qt::AlignRight);
            return true;
        };

        int sheetPageIdx = 1;
        if (!beginSheetPage(sheetPageIdx)) break;
        renderedAnySheet = true;

        double curY = spec.marginTopMm;
        const double bottomLimit = spec.heightMm - spec.marginBottomMm;

        for (int r = 1; r <= maxRow; ++r) {
            if (canvas.pageLimitHit()) break;
            if (sheet.hiddenRows.contains(r) || rowHeightsMm[r] <= 0.0) continue;

            if (curY + rowHeightsMm[r] > bottomLimit && curY > spec.marginTopMm + 1.0) {
                ++sheetPageIdx;
                if (!beginSheetPage(sheetPageIdx)) break;
                curY = spec.marginTopMm;
            }

            QPainter *p = canvas.painter();
            double cx = spec.marginLeftMm;
            for (int c = 1; c <= maxCol; ++c) {
                const double cwSingle = colWidthsMm[c];
                const qint64 key = (static_cast<qint64>(r) << 20) | c;
                if (mergeCovered.contains(key)) {
                    cx += cwSingle;
                    continue;
                }

                double cw = cwSingle;
                double ch = rowHeightsMm[r];
                if (mergeAnchor.contains(key)) {
                    const XlsxMergeRect mr = mergeAnchor.value(key);
                    cw = 0.0;
                    for (int mc = mr.c1; mc <= qMin(mr.c2, maxCol); ++mc) cw += colWidthsMm[mc];
                    ch = 0.0;
                    for (int mrIdx = mr.r1; mrIdx <= qMin(mr.r2, maxRow); ++mrIdx) ch += rowHeightsMm[mrIdx];
                }

                const QRectF cellRect(cx, curY, cw, ch);
                const int sIdx = visualMeta.cellStyleIdx.value(key, -1);
                const XlsxStyleMeta sm = (sIdx >= 0 && sIdx < styles.size()) ? styles.at(sIdx) : XlsxStyleMeta{};

                if (sm.fillColor.isValid()) {
                    p->fillRect(cellRect, sm.fillColor);
                } else if (r == 1) {
                    p->fillRect(cellRect, QColor(242, 245, 250));
                }

                p->setPen(QPen(QColor(150, 160, 174), 0.2));
                p->drawRect(cellRect);

                bool isNum = false, isForm = false;
                const QString txt = cellDisplayText(r, c, isNum, isForm);
                if (isForm) ++resOut.formulasRendered;
                if (!txt.isEmpty()) {
                    const int align = sm.alignment != 0
                        ? sm.alignment
                        : (isNum ? Qt::AlignRight : Qt::AlignLeft);
                    drawWrappedTextMm(p, cellRect.adjusted(0.9, 0.5, -0.9, -0.5),
                                      txt, fontFamily, cellPt,
                                      QColor(22, 26, 32), sm.bold || r == 1, false,
                                      align | Qt::AlignVCenter);
                }

                cx += cwSingle;
            }
            curY += rowHeightsMm[r];
        }
        ++resOut.tablesRendered;
    }

    if (!renderedAnySheet) {
        resOut.error = QStringLiteral("В книге XLSX нет видимых листов для рендеринга.");
        return false;
    }

    canvas.finish();
    resOut.pageCount = canvas.pageCount();
    resOut.ok = resOut.pageCount > 0;
    return resOut.ok;
}

} // namespace

QJsonObject AiNativeOfficeRenderResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("format"), format},
        {QStringLiteral("page_count"), pageCount},
        {QStringLiteral("tables_rendered"), tablesRendered},
        {QStringLiteral("images_rendered"), imagesRendered},
        {QStringLiteral("track_changes_highlighted"), trackChangesHighlighted},
        {QStringLiteral("formulas_rendered"), formulasRendered},
        {QStringLiteral("gost_stamp_rendered"), gostStampRendered},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("error"), error}
    };
}

bool AiNativeOfficeRenderer::supportsExtension(const QString &pathOrExt)
{
    const QString ext = normalizeExt(pathOrExt);
    return ext == QLatin1String("docx") || ext == QLatin1String("docm") ||
           ext == QLatin1String("dotx") || ext == QLatin1String("dotm") ||
           ext == QLatin1String("xlsx") || ext == QLatin1String("xlsm");
}

/// Qt aborts the whole process when fonts are used without a GUI application.
static bool canRenderText(QString &errOut)
{
    if (qobject_cast<QGuiApplication *>(QCoreApplication::instance())) return true;
    errOut = QStringLiteral("Для вывода текста нужно графическое приложение Qt (QGuiApplication). В консоли проверьте, что рядом с программой есть platforms/qoffscreen.");
    return false;
}

bool AiNativeOfficeRenderer::renderToPdf(const QString &sourcePath,
                                         const QString &outputPdfPath,
                                         AiNativeOfficeRenderResult &resOut,
                                         const AiNativeOfficeRenderOptions &opts)
{
    resOut = AiNativeOfficeRenderResult{};
    if (!canRenderText(resOut.error)) return false;
    if (sourcePath.trimmed().isEmpty() || !QFileInfo::exists(sourcePath)) {
        resOut.error = QStringLiteral("Исходный файл для нативного рендера не найден: %1").arg(sourcePath);
        return false;
    }
    const QString ext = normalizeExt(sourcePath);
    if (!supportsExtension(ext)) {
        resOut.error = QStringLiteral("AiNativeOfficeRenderer не поддерживает формат '.%1'.").arg(ext);
        return false;
    }

    NativePageCanvas canvas(outputPdfPath, nullptr, opts.dpi, opts.maxPages);
    const bool ok = (ext == QLatin1String("xlsx") || ext == QLatin1String("xlsm"))
        ? renderXlsxInternal(sourcePath, canvas, resOut, opts)
        : renderDocxInternal(sourcePath, canvas, resOut, opts);
    return ok && QFileInfo::exists(outputPdfPath) && QFileInfo(outputPdfPath).size() > 0;
}

bool AiNativeOfficeRenderer::renderToImages(const QString &sourcePath,
                                            QList<QImage> &pagesOut,
                                            AiNativeOfficeRenderResult &resOut,
                                            const AiNativeOfficeRenderOptions &opts)
{
    pagesOut.clear();
    resOut = AiNativeOfficeRenderResult{};
    if (!canRenderText(resOut.error)) return false;
    if (sourcePath.trimmed().isEmpty() || !QFileInfo::exists(sourcePath)) {
        resOut.error = QStringLiteral("Исходный файл для нативного рендера не найден: %1").arg(sourcePath);
        return false;
    }
    const QString ext = normalizeExt(sourcePath);
    if (!supportsExtension(ext)) {
        resOut.error = QStringLiteral("AiNativeOfficeRenderer не поддерживает формат '.%1'.").arg(ext);
        return false;
    }

    NativePageCanvas canvas(QString(), &pagesOut, opts.dpi, opts.maxPages);
    const bool ok = (ext == QLatin1String("xlsx") || ext == QLatin1String("xlsm"))
        ? renderXlsxInternal(sourcePath, canvas, resOut, opts)
        : renderDocxInternal(sourcePath, canvas, resOut, opts);
    return ok && !pagesOut.isEmpty();
}

bool AiNativeOfficeRenderer::renderToPngFiles(const QString &sourcePath,
                                              const QString &outputDir,
                                              QStringList &pngPathsOut,
                                              AiNativeOfficeRenderResult &resOut,
                                              const AiNativeOfficeRenderOptions &opts)
{
    pngPathsOut.clear();
    QList<QImage> pages;
    if (!renderToImages(sourcePath, pages, resOut, opts)) {
        return false;
    }
    if (!QDir().mkpath(outputDir)) {
        resOut.ok = false;
        resOut.error = QStringLiteral("Не удалось создать каталог для PNG: %1").arg(outputDir);
        return false;
    }
    for (int i = 0; i < pages.size(); ++i) {
        const QString outPath = QDir(outputDir).filePath(QStringLiteral("page_%1.png").arg(i + 1, 3, 10, QLatin1Char('0')));
        if (!pages.at(i).save(outPath, "PNG")) {
            resOut.ok = false;
            resOut.error = QStringLiteral("Не удалось сохранить PNG-страницу: %1").arg(outPath);
            return false;
        }
        pngPathsOut.append(outPath);
    }
    return !pngPathsOut.isEmpty();
}
