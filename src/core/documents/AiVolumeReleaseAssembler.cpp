#include "AiVolumeReleaseAssembler.h"

#include "AiOfficeConversionAdapter.h"
#include "AiDomainGuide.h"
#include "AiFileBoundaryPolicy.h"
#include "AiOoxmlPackage.h"
#include "AiPdfDocumentReader.h"
#include "AiPdfMerger.h"
#include "AiPdfVectorExtractor.h"
#include "AiToolCancellation.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QTemporaryDir>
#include <QTextOption>
#include <QUuid>
#include <QtMath>
#include <algorithm>

namespace {

QString computeFileSha256Hex(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromLatin1(QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
}

QImage compositePdfWhite(const QImage &src)
{
    if (src.isNull()) return {};
    QImage out(src.size(), QImage::Format_RGB32);
    out.fill(Qt::white);
    QPainter p(&out);
    p.drawImage(0, 0, src);
    p.end();
    return out;
}

QPageLayout makeExactPageLayoutPt(const QSizeF &ptSize)
{
    const double w = qMax(72.0, ptSize.width());
    const double h = qMax(72.0, ptSize.height());
    if (w > h + 0.5) {
        QPageSize ps(QSizeF(h, w), QPageSize::Point, QString(), QPageSize::ExactMatch);
        return QPageLayout(ps, QPageLayout::Landscape, QMarginsF(0, 0, 0, 0), QPageLayout::Point);
    }
    QPageSize ps(QSizeF(w, h), QPageSize::Point, QString(), QPageSize::ExactMatch);
    return QPageLayout(ps, QPageLayout::Portrait, QMarginsF(0, 0, 0, 0), QPageLayout::Point);
}

// ── Title page and contents ─────────────────────────────────────────────────
struct FrontMatterStyle
{
    QSizeF pageMm{210.0, 297.0};
    QMarginsF marginsMm{20.0, 5.0, 5.0, 5.0}; // Drawing frame, GOST 2.301
    bool frame = true;
    QString corner = QStringLiteral("top_right"); // GOST R 21.101: running volume page numbers
    double insetXmm = 8.0;
    double insetYmm = 7.0;
    QString contents = QStringLiteral("СОДЕРЖАНИЕ ТОМА");
    QStringList columns = {QStringLiteral("№"), QStringLiteral("Обозначение"), QStringLiteral("Наименование"),
                           QStringLiteral("Страницы"), QStringLiteral("Кол-во страниц"), QStringLiteral("SHA-256 исходного файла")};
    QString total = QStringLiteral("Всего страниц в томе: %1");
    QString stage = QStringLiteral("Стадия: %1");
    QString code = QStringLiteral("Шифр: %1");
    QString chief = QStringLiteral("Главный инженер проекта: %1");
};

FrontMatterStyle frontMatterStyle(const QString &profile)
{
    FrontMatterStyle s;
    if (profile == QLatin1String("RU_GOST")) return s;
    s.marginsMm = QMarginsF(20.0, 10.0, 10.0, 10.0); // ISO 5457: 20 mm filing margin
    s.corner = QStringLiteral("bottom_right");
    s.insetXmm = 12.0;
    s.insetYmm = 4.0;
    if (profile == QLatin1String("UNIVERSAL")) {
        s.frame = false;
        s.contents = QStringLiteral("СОДЕРЖАНИЕ / CONTENTS");
        s.columns = {QStringLiteral("№ / No."), QStringLiteral("Обозначение / Code"), QStringLiteral("Наименование / Title"),
                     QStringLiteral("Страницы / Pages"), QStringLiteral("Кол-во стр. / Page count"), QStringLiteral("SHA-256")};
        s.total = QStringLiteral("Всего страниц / Total pages: %1");
        s.stage = QStringLiteral("Стадия / Stage: %1");
        s.code = QStringLiteral("Шифр / Document No.: %1");
        s.chief = QStringLiteral("ГИП / Chief engineer: %1");
        return s;
    }
    s.contents = QStringLiteral("TABLE OF CONTENTS");
    s.columns = {QStringLiteral("No."), QStringLiteral("Document No."), QStringLiteral("Title"),
                 QStringLiteral("Pages"), QStringLiteral("Page count"), QStringLiteral("Source file SHA-256")};
    s.total = QStringLiteral("Total pages in volume: %1");
    s.stage = QStringLiteral("Stage: %1");
    s.code = QStringLiteral("Document No.: %1");
    s.chief = QStringLiteral("Chief engineer: %1");
    if (profile == QLatin1String("ASME_Y14")) s.pageMm = QSizeF(215.9, 279.4); // ANSI A
    return s;
}

/// Draws in millimetres from the top left corner of the sheet.
class SheetPainter
{
public:
    SheetPainter(const QString &path, const QString &title, const FrontMatterStyle &style)
        : mStyle(style), mWriter(path)
    {
        mWriter.setResolution(300);
        mWriter.setTitle(title);
        mWriter.setPageLayout(makeExactPageLayoutPt(style.pageMm * 72.0 / 25.4));
        mOk = mPainter.begin(&mWriter);
    }
    ~SheetPainter()
    {
        if (mOk) mPainter.end();
    }
    bool ok() const { return mOk; }
    void nextPage()
    {
        if (mPages++ > 0) mOk = mWriter.newPage() && mOk;
        if (mStyle.frame) {
            const QMarginsF m = mStyle.marginsMm;
            rect(QRectF(m.left(), m.top(), mStyle.pageMm.width() - m.left() - m.right(),
                        mStyle.pageMm.height() - m.top() - m.bottom()), 0.5);
        }
    }
    /// 64 hash digits as two equal lines
    static QString hashLines(const QString &sha) { return sha.left(32) + QLatin1Char('\n') + sha.mid(32); }
    double textHeight(double widthMm, const QString &text, double sizeMm, bool mono = false)
    {
        mPainter.setFont(font(sizeMm, false, mono));
        return mPainter.boundingRect(QRectF(0, 0, widthMm * kPx, 1e6), text, option(Qt::AlignLeft)).height() / kPx;
    }
    void text(const QRectF &mm, const QString &s, double sizeMm, Qt::Alignment align, bool bold = false, bool mono = false)
    {
        mPainter.setPen(Qt::black);
        mPainter.setFont(font(sizeMm, bold, mono));
        mPainter.drawText(px(mm), s, option(align));
    }
    void rect(const QRectF &mm, double penMm)
    {
        mPainter.setPen(QPen(Qt::black, penMm * kPx));
        mPainter.setBrush(Qt::NoBrush);
        mPainter.drawRect(px(mm));
    }

private:
    static constexpr double kPx = 300.0 / 25.4;
    static QRectF px(const QRectF &mm) { return QRectF(mm.topLeft() * kPx, mm.size() * kPx); }
    static QTextOption option(Qt::Alignment align)
    {
        QTextOption o(align);
        o.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        return o;
    }
    static QFont font(double sizeMm, bool bold, bool mono)
    {
        QFont f(mono ? QStringList{QStringLiteral("Courier New"), QStringLiteral("Liberation Mono"), QStringLiteral("DejaVu Sans Mono")}
                     : QStringList{QStringLiteral("Arial"), QStringLiteral("Liberation Sans"), QStringLiteral("DejaVu Sans")});
        f.setPixelSize(qMax(1, qRound(sizeMm * kPx)));
        f.setBold(bold);
        return f;
    }

    FrontMatterStyle mStyle;
    QPdfWriter mWriter;
    QPainter mPainter;
    int mPages = 0;
    bool mOk = false;
};

/// The merged page must look like its source page: guards against fonts or resources lost in merging.
bool samePage(QPdfDocument &a, int pageA, QPdfDocument &b, int pageB)
{
    const QSizeF sa = a.pagePointSize(pageA), sb = b.pagePointSize(pageB);
    if (qAbs(sa.width() - sb.width()) > 1.0 || qAbs(sa.height() - sb.height()) > 1.0) return false;
    const QSize px = sa.scaled(480.0, 480.0, Qt::KeepAspectRatio).toSize().expandedTo(QSize(8, 8));
    const QImage ia = compositePdfWhite(a.render(pageA, px)).convertToFormat(QImage::Format_Grayscale8);
    const QImage ib = compositePdfWhite(b.render(pageB, px)).convertToFormat(QImage::Format_Grayscale8);
    if (ia.isNull() || ib.isNull() || ia.size() != ib.size()) return false;
    int differing = 0;
    for (int y = 0; y < ia.height(); ++y) {
        const uchar *la = ia.constScanLine(y), *lb = ib.constScanLine(y);
        for (int x = 0; x < ia.width(); ++x) differing += qAbs(int(la[x]) - int(lb[x])) > 48;
    }
    return differing <= qMax(4, ia.width() * ia.height() / 5000);
}

struct VolumePiece
{
    QString pdfPath;
    QString label;
    int pageCount = 0;
    QString artifactId;
};

/// Copies PDF pages without rasterizing them and checks that every page still looks like its source.
bool mergePiecesAsVector(const QList<VolumePiece> &pieces, const QString &title, const QString &outPdf, QString &why,
                         QStringList &warnings)
{
    QJsonArray sources;
    for (const VolumePiece &p : pieces) {
        sources.append(QJsonObject{{QStringLiteral("file_path"), p.pdfPath}, {QStringLiteral("label"), p.label}});
    }
    const QJsonObject res = AiPdfMerger::merge(QJsonObject{
        {QStringLiteral("sources"), sources}, {QStringLiteral("title"), title},
        {QStringLiteral("add_bookmarks"), true}, {QStringLiteral("output_path"), outPdf}});
    if (!res.value(QStringLiteral("ok")).toBool()) {
        why = res.value(QStringLiteral("error")).toString(QStringLiteral("том не собран"));
        return false;
    }
    for (const QJsonValue &w : res.value(QStringLiteral("result")).toObject().value(QStringLiteral("warnings")).toArray()) {
        warnings.append(w.toString());
    }
    QPdfDocument merged;
    if (merged.load(outPdf) != QPdfDocument::Error::None) {
        why = QStringLiteral("собранный файл не открывается");
        return false;
    }
    int page = 0;
    for (const VolumePiece &p : pieces) {
        QPdfDocument src;
        if (src.load(p.pdfPath) != QPdfDocument::Error::None) {
            why = QStringLiteral("не удалось повторно открыть «%1»").arg(p.label);
            return false;
        }
        for (int i = 0; i < p.pageCount; ++i, ++page) {
            if (AiToolCancellation::isCancelled()) return false;
            if (page >= merged.pageCount() || !samePage(src, i, merged, page)) {
                why = QStringLiteral("после векторной сборки изменилась страница %1 документа «%2»").arg(i + 1).arg(p.label);
                return false;
            }
        }
    }
    return page == merged.pageCount();
}

} // namespace

bool AiVolumeFrontMatterOptions::normalize(QString *errOut)
{
    bool known = false;
    const QString id = AiDomainGuide::normalizeStandardsProfileId(standardsProfile, &known);
    if (!known) {
        if (errOut) {
            *errOut = QStringLiteral("Неизвестный профиль оформления тома «%1»: допустимы RU_GOST, ISO_5457, ASME_Y14, UNIVERSAL.")
                          .arg(standardsProfile);
        }
        return false;
    }
    standardsProfile = id;
    pageNumberCorner = pageNumberCorner.trimmed().toLower();
    if (pageNumberCorner.isEmpty()) pageNumberCorner = frontMatterStyle(id).corner;
    if (!AiPdfVectorExtractor::isPageNumberCorner(pageNumberCorner)) {
        if (errOut) {
            *errOut = QStringLiteral("Неизвестный угол нумерации «%1»: допустимы top_left, top_right, bottom_left, bottom_right.")
                          .arg(pageNumberCorner);
        }
        return false;
    }
    return true;
}

bool AiVolumeReleaseAssembler::renderFrontMatter(const AiVolumeFrontMatterOptions &options,
                                                 const QString &volumeCode,
                                                 const QString &projectName,
                                                 QList<AiVolumeSheetIndexEntry> &index,
                                                 const QString &outPdf,
                                                 int &titlePagesOut,
                                                 int &tocPagesOut,
                                                 QString *errOut)
{
    titlePagesOut = tocPagesOut = 0;
    if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance())) { // Qt aborts when fonts are used without it
        if (errOut) *errOut = QStringLiteral("Для вывода текста нужно графическое приложение Qt (QGuiApplication). В консоли проверьте, что рядом с программой есть platforms/qoffscreen.");
        return false;
    }
    const FrontMatterStyle st = frontMatterStyle(options.standardsProfile);
    const QRectF area(st.marginsMm.left(), st.marginsMm.top(),
                      st.pageMm.width() - st.marginsMm.left() - st.marginsMm.right(),
                      st.pageMm.height() - st.marginsMm.top() - st.marginsMm.bottom());
    SheetPainter p(outPdf, (volumeCode + QLatin1Char(' ') + projectName).trimmed(), st);
    if (!p.ok()) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать PDF титула и оглавления тома.");
        return false;
    }

    // Row heights do not depend on the page numbers, so the number of contents pages is known
    // before the numbers are filled in.
    const double pad = 1.2, body = 3.0, shaSize = 2.4;
    QList<double> widths = {12, 34, 0, 22, 19, 50};
    widths[2] = area.width() - 12 - 34 - 22 - 19 - 50;
    const auto rowHeight = [&](const QStringList &cells) {
        double h = 8.0;
        for (int c = 0; c < cells.size(); ++c) {
            const bool mono = c == 5 && !cells.at(c).contains(QLatin1Char(' '));
            h = qMax(h, p.textHeight(widths.at(c) - 2 * pad, cells.at(c), mono ? shaSize : body, mono) + 2 * pad);
        }
        return h;
    };
    const double tableTop = area.top() + 24.0, tableBottom = area.bottom() - 16.0;
    const double headHeight = rowHeight(st.columns);
    QList<QList<int>> tocPages;
    QList<double> heights;
    if (options.tableOfContents) {
        tocPages.append(QList<int>());
        double y = tableTop + headHeight;
        for (int i = 0; i < index.size(); ++i) {
            const AiVolumeSheetIndexEntry &e = index.at(i);
            heights.append(rowHeight({QString::number(i + 1), e.sectionCode, e.title, QString(), QString::number(e.pageCount), p.hashLines(e.sourceSha256)}));
            if (tableTop + headHeight + heights.last() > tableBottom) {
                if (errOut) *errOut = QStringLiteral("Наименование документа «%1…» не помещается на странице оглавления.").arg(e.title.left(60));
                return false;
            }
            if (y + heights.last() > tableBottom) {
                tocPages.append(QList<int>());
                y = tableTop + headHeight;
            }
            y += heights.last();
            tocPages.last().append(i);
        }
    }

    titlePagesOut = options.titlePage ? 1 : 0;
    tocPagesOut = int(tocPages.size());
    int total = titlePagesOut + tocPagesOut;
    for (AiVolumeSheetIndexEntry &e : index) {
        e.startPage += titlePagesOut + tocPagesOut;
        e.endPage += titlePagesOut + tocPagesOut;
        total = qMax(total, e.endPage);
    }

    if (options.titlePage) {
        p.nextPage();
        const QRectF in = area.adjusted(10, 10, -10, -10);
        const auto band = [&](double from, double to) {
            return QRectF(in.left(), in.top() + from * in.height(), in.width(), (to - from) * in.height());
        };
        p.text(band(0.0, 0.12), options.organization, 5.0, Qt::AlignHCenter | Qt::AlignTop);
        p.text(band(0.18, 0.36), projectName, 6.0, Qt::AlignHCenter | Qt::AlignVCenter);
        p.text(band(0.38, 0.62), options.volumeTitle, 8.0, Qt::AlignHCenter | Qt::AlignVCenter, true);
        if (!volumeCode.isEmpty()) p.text(band(0.63, 0.71), st.code.arg(volumeCode), 5.5, Qt::AlignHCenter | Qt::AlignVCenter);
        if (!options.stage.isEmpty()) p.text(band(0.71, 0.77), st.stage.arg(options.stage), 4.5, Qt::AlignHCenter | Qt::AlignVCenter);
        if (!options.chiefEngineer.isEmpty()) p.text(band(0.82, 0.90), st.chief.arg(options.chiefEngineer), 4.5, Qt::AlignLeft | Qt::AlignVCenter);
        p.text(band(0.94, 1.0), options.releaseYear, 5.0, Qt::AlignHCenter | Qt::AlignBottom);
    }
    for (int page = 0; page < tocPages.size(); ++page) {
        p.nextPage();
        p.text(QRectF(area.left() + 25, area.top() + 8, area.width() - 50, 7), st.contents, 5.0, Qt::AlignCenter, true);
        p.text(QRectF(area.left() + 4, area.top() + 16, area.width() - 8, 6), volumeCode, 3.5, Qt::AlignCenter);
        double y = tableTop;
        const auto drawRow = [&](const QStringList &cells, double h, bool head) {
            double x = area.left();
            for (int c = 0; c < cells.size(); ++c) {
                const QRectF cell(x, y, widths.at(c), h);
                p.rect(cell, 0.25);
                const bool mono = !head && c == 5;
                const Qt::Alignment align = head || c == 0 || c == 3 || c == 4 ? Qt::AlignCenter : Qt::AlignLeft | Qt::AlignVCenter;
                p.text(cell.adjusted(pad, pad, -pad, -pad), cells.at(c), mono ? shaSize : body, align, false, mono);
                x += widths.at(c);
            }
            y += h;
        };
        drawRow(st.columns, headHeight, true);
        for (int i : tocPages.at(page)) {
            const AiVolumeSheetIndexEntry &e = index.at(i);
            const QString pages = e.startPage == e.endPage ? QString::number(e.startPage)
                                                           : QStringLiteral("%1–%2").arg(e.startPage).arg(e.endPage);
            drawRow({QString::number(i + 1), e.sectionCode, e.title, pages, QString::number(e.pageCount), p.hashLines(e.sourceSha256)},
                    heights.at(i), false);
        }
        if (page + 1 == tocPages.size()) {
            p.text(QRectF(area.left() + 4, y + 3, area.width() - 8, 6), st.total.arg(total), 3.5, Qt::AlignLeft | Qt::AlignVCenter);
        }
    }
    if (!p.ok() && errOut) *errOut = QStringLiteral("Не удалось записать страницы титула и оглавления тома.");
    return p.ok();
}

bool AiVolumeReleaseAssembler::stampVolumePages(const AiVolumeFrontMatterOptions &options,
                                                int titlePages,
                                                const QString &inPdf,
                                                const QString &outPdf,
                                                QString *errOut)
{
    const FrontMatterStyle st = frontMatterStyle(options.standardsProfile);
    AiPdfPageNumberOptions num;
    num.corner = options.pageNumberCorner.isEmpty() ? st.corner : options.pageNumberCorner;
    num.firstNumberedPage = titlePages + 1;
    num.insetXmm = st.insetXmm;
    num.insetYmm = st.insetYmm;
    return AiPdfVectorExtractor::stampPageNumbers(inPdf, outPdf, num, errOut);
}

QJsonObject AiVolumeMappedRemark::toJson() const
{
    return QJsonObject{
        {QStringLiteral("remark_id"), remarkId},
        {QStringLiteral("source_artifact_id"), sourceArtifactId},
        {QStringLiteral("source_part_path"), sourcePartPath},
        {QStringLiteral("source_block_path"), sourceBlockPath},
        {QStringLiteral("source_page_number"), sourcePageNumber},
        {QStringLiteral("output_pdf_page_number"), outputPdfPageNumber},
        {QStringLiteral("normalized_rect"), QJsonObject{
            {QStringLiteral("x"), normalizedRect.x()},
            {QStringLiteral("y"), normalizedRect.y()},
            {QStringLiteral("width"), normalizedRect.width()},
            {QStringLiteral("height"), normalizedRect.height()}
        }},
        {QStringLiteral("summary"), summary}
    };
}

QJsonObject AiVolumeSheetIndexEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("artifact_id"), artifactId},
        {QStringLiteral("section_code"), sectionCode},
        {QStringLiteral("title"), title},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("start_page"), startPage},
        {QStringLiteral("end_page"), endPage},
        {QStringLiteral("page_count"), pageCount},
        {QStringLiteral("source_sha256"), sourceSha256}
    };
}

QJsonObject AiVolumeBookmarkEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("title"), title},
        {QStringLiteral("section_code"), sectionCode},
        {QStringLiteral("artifact_id"), artifactId},
        {QStringLiteral("target_page_number"), targetPageNumber}
    };
}

QJsonObject AiVolumeUntouchedPartRecord::toJson() const
{
    return QJsonObject{
        {QStringLiteral("artifact_id"), artifactId},
        {QStringLiteral("part_path"), partPath},
        {QStringLiteral("sha256"), sha256}
    };
}

QJsonObject AiVolumeReleaseResult::toJson() const
{
    QJsonArray siArr, bmArr, rmArr, upArr;
    for (const AiVolumeSheetIndexEntry &s : sheetIndex) siArr.append(s.toJson());
    for (const AiVolumeBookmarkEntry &b : bookmarks) bmArr.append(b.toJson());
    for (const AiVolumeMappedRemark &r : mappedRemarks) rmArr.append(r.toJson());
    for (const AiVolumeUntouchedPartRecord &u : untouchedPartsProtocol) upArr.append(u.toJson());

    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("complete"), complete},
        {QStringLiteral("published"), published},
        {QStringLiteral("volume_pdf_path"), volumePdfPath},
        {QStringLiteral("manifest_json_path"), manifestJsonPath},
        {QStringLiteral("structure_fingerprint_sha256"), structureFingerprintSha256},
        {QStringLiteral("total_pages"), totalPages},
        {QStringLiteral("sheet_index"), siArr},
        {QStringLiteral("bookmarks"), bmArr},
        {QStringLiteral("mapped_remarks"), rmArr},
        {QStringLiteral("untouched_parts_protocol"), upArr},
        {QStringLiteral("missing_or_corrupt_items"), QJsonArray::fromStringList(missingOrCorruptItems)}
    };
    if (!frontMatter.isEmpty()) obj.insert(QStringLiteral("front_matter"), frontMatter);
    if (!warnings.isEmpty()) obj.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(warnings));
    if (!error.isEmpty()) obj.insert(QStringLiteral("error"), error);
    return obj;
}

bool AiVolumeReleaseAssembler::assembleVolume(const AiVolumeReleaseRequest &req,
                                              AiVolumeReleaseResult &resOut)
{
    resOut = AiVolumeReleaseResult{};

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Сборка выпуска тома отменена пользователем.");
        return false;
    }

    if (req.outputDir.trimmed().isEmpty() || req.volumeBaseName.trimmed().isEmpty()) {
        resOut.error = QStringLiteral("Не указан outputDir или volumeBaseName.");
        return false;
    }
    if (req.entries.isEmpty()) {
        resOut.error = QStringLiteral("Список вложений тома пуст.");
        return false;
    }
    AiVolumeFrontMatterOptions front = req.frontMatter;
    if (front.any() && !front.normalize(&resOut.error)) return false;

    const QString cleanDir = QDir::cleanPath(req.outputDir);
    const QString finalPdfPath = cleanDir + QLatin1Char('/') + req.volumeBaseName.trimmed() + QStringLiteral(".pdf");
    const QString finalManifestPath = cleanDir + QLatin1Char('/') + req.volumeBaseName.trimmed() + QStringLiteral("_manifest.json");
    resOut.volumePdfPath = finalPdfPath;
    resOut.manifestJsonPath = finalManifestPath;

    if (!req.overwriteDest && (QFileInfo::exists(finalPdfPath) || QFileInfo::exists(finalManifestPath))) {
        resOut.error = QStringLiteral("Выходные файлы тома уже существуют и overwriteDest=false.");
        return false;
    }

    if (!AiPdfDocumentReader::ensurePdfRuntime(&resOut.error)) {
        return false;
    }

    QTemporaryDir stageDir;
    if (!stageDir.isValid()) {
        resOut.error = QStringLiteral("Не удалось создать временный каталог сборки тома.");
        return false;
    }

    struct ResolvedEntry {
        AiVolumeArtifactEntry entry;
        QString pdfPath;
        int pageCount = 0;
        QString sourceSha256;
    };
    QList<ResolvedEntry> resolved;
    QHash<QString, AiVolumeSheetIndexEntry> indexByArtifactId;

    int runningPage1 = 1;

    // 1. Strict integrity validation of every attachment + OOXML untouched-parts protocol
    for (int i = 0; i < req.entries.size(); ++i) {
        if (AiToolCancellation::isCancelled()) {
            resOut.error = QStringLiteral("Сборка выпуска тома отменена пользователем.");
            return false;
        }
        const AiVolumeArtifactEntry &e = req.entries.at(i);
        const QString kind = e.kind.trimmed().toLower();
        if (e.sourcePath.trimmed().isEmpty() || !QFileInfo::exists(e.sourcePath)) {
            resOut.missingOrCorruptItems.append(QStringLiteral("%1: missing_file (%2)").arg(e.artifactId, e.sourcePath));
            resOut.error = QStringLiteral("Отсутствует вложение '%1': %2").arg(e.artifactId, e.sourcePath);
            return false;
        }

        const QString srcSha = computeFileSha256Hex(e.sourcePath);
        if (kind == QLatin1String("docx") || kind == QLatin1String("xlsx")) {
            AiOoxmlPackage pkg;
            QString openErr;
            if (!pkg.open(e.sourcePath, AiOoxmlArchive::effectiveDefaultLimits(), &openErr) || !pkg.audit().ok) {
                const QString msg = QStringLiteral("%1: corrupt_ooxml (%2)").arg(e.artifactId, openErr);
                resOut.missingOrCorruptItems.append(msg);
                resOut.error = QStringLiteral("Повреждён OOXML-пакет '%1': %2").arg(e.artifactId, openErr);
                return false;
            }
            QStringList sortedParts = pkg.partPaths();
            std::sort(sortedParts.begin(), sortedParts.end());
            for (const QString &pp : sortedParts) {
                AiVolumeUntouchedPartRecord rec;
                rec.artifactId = e.artifactId;
                rec.partPath = pp;
                rec.sha256 = QString::fromLatin1(pkg.partSha256(pp).toHex());
                resOut.untouchedPartsProtocol.append(rec);
            }
        } else if (kind != QLatin1String("pdf")) {
            resOut.missingOrCorruptItems.append(QStringLiteral("%1: unsupported_kind (%2)").arg(e.artifactId, e.kind));
            resOut.error = QStringLiteral("Неподдерживаемый тип вложения '%1': %2").arg(e.artifactId, e.kind);
            return false;
        }

        QString entryPdfPath = e.sourcePath;
        if (kind != QLatin1String("pdf")) {
            entryPdfPath = stageDir.filePath(QStringLiteral("entry_%1.pdf").arg(i));
            if (req.customDocumentToPdf) {
                QString convErr;
                if (!req.customDocumentToPdf(e, entryPdfPath, convErr) || !QFileInfo::exists(entryPdfPath)) {
                    const QString msg = QStringLiteral("%1: conversion_failed (%2)").arg(e.artifactId, convErr);
                    resOut.missingOrCorruptItems.append(msg);
                    resOut.error = msg;
                    return false;
                }
            } else {
                AiOfficeConversionRequest creq;
                creq.sourcePath = e.sourcePath;
                creq.outputPath = entryPdfPath;
                creq.targetFormat = QStringLiteral("pdf");
                creq.overwriteDest = true;
                AiOfficeConversionResult cres;
                if (!AiOfficeConversionAdapter::convertDocument(creq, cres)) {
                    const QString msg = QStringLiteral("%1: conversion_failed (%2)").arg(e.artifactId, cres.error);
                    resOut.missingOrCorruptItems.append(msg);
                    resOut.error = msg;
                    return false;
                }
            }
        }

        QPdfDocument pdf;
        if (pdf.load(entryPdfPath) != QPdfDocument::Error::None || pdf.pageCount() <= 0) {
            const QString msg = QStringLiteral("%1: corrupt_or_empty_pdf (%2)").arg(e.artifactId, entryPdfPath);
            resOut.missingOrCorruptItems.append(msg);
            resOut.error = QStringLiteral("Повреждён или пуст PDF-компонент '%1'.").arg(e.artifactId);
            return false;
        }
        const int actualPages = pdf.pageCount();
        if (e.expectedPageCount > 0 && actualPages != e.expectedPageCount) {
            const QString msg = QStringLiteral("%1: page_count_mismatch expected=%2 actual=%3")
                                    .arg(e.artifactId).arg(e.expectedPageCount).arg(actualPages);
            resOut.missingOrCorruptItems.append(msg);
            resOut.error = QStringLiteral("Несовпадение числа страниц во вложении '%1': ожидалось %2, фактически %3.")
                               .arg(e.artifactId).arg(e.expectedPageCount).arg(actualPages);
            return false;
        }

        AiVolumeSheetIndexEntry sie;
        sie.artifactId = e.artifactId;
        sie.sectionCode = e.sectionCode;
        sie.title = e.title;
        sie.kind = kind;
        sie.startPage = runningPage1;
        sie.endPage = runningPage1 + actualPages - 1;
        sie.pageCount = actualPages;
        sie.sourceSha256 = srcSha;
        resOut.sheetIndex.append(sie);
        indexByArtifactId.insert(e.artifactId, sie);

        AiVolumeBookmarkEntry bm;
        bm.title = e.title;
        bm.sectionCode = e.sectionCode;
        bm.artifactId = e.artifactId;
        bm.targetPageNumber = runningPage1;
        resOut.bookmarks.append(bm);

        resolved.append(ResolvedEntry{e, entryPdfPath, actualPages, srcSha});
        runningPage1 += actualPages;
    }

    resOut.totalPages = runningPage1 - 1;

    // 1b. Title page and contents go first; every page number below already includes them.
    QList<VolumePiece> pieces;
    if (front.titlePage || front.tableOfContents) {
        const QString frontPdf = stageDir.filePath(QStringLiteral("front_matter.pdf"));
        if (!renderFrontMatter(front, req.volumeCode, req.projectName, resOut.sheetIndex, frontPdf,
                               resOut.titlePages, resOut.tocPages, &resOut.error)) {
            return false;
        }
        const int added = resOut.titlePages + resOut.tocPages;
        for (const AiVolumeSheetIndexEntry &s : resOut.sheetIndex) indexByArtifactId.insert(s.artifactId, s);
        for (AiVolumeBookmarkEntry &b : resOut.bookmarks) b.targetPageNumber += added;
        resOut.totalPages += added;
        pieces.append(VolumePiece{frontPdf, frontMatterStyle(front.standardsProfile).contents, added, QStringLiteral("front_matter")});
    }
    for (const ResolvedEntry &re : resolved) pieces.append(VolumePiece{re.pdfPath, re.entry.title, re.pageCount, re.entry.artifactId});

    // 2. Map source remarks -> output volume PDF pages keeping canonical locators intact
    for (const AiVolumeRemarkInput &rm : req.remarks) {
        if (!indexByArtifactId.contains(rm.sourceArtifactId)) {
            const QString msg = QStringLiteral("remark '%1' targets unknown artifact '%2'")
                                    .arg(rm.remarkId, rm.sourceArtifactId);
            resOut.missingOrCorruptItems.append(msg);
            resOut.error = msg;
            return false;
        }
        const AiVolumeSheetIndexEntry &sie = indexByArtifactId.value(rm.sourceArtifactId);
        if (rm.sourcePageNumber < 1 || rm.sourcePageNumber > sie.pageCount) {
            const QString msg = QStringLiteral("remark '%1' sourcePage=%2 exceeds artifact '%3' pageCount=%4")
                                    .arg(rm.remarkId).arg(rm.sourcePageNumber).arg(rm.sourceArtifactId).arg(sie.pageCount);
            resOut.missingOrCorruptItems.append(msg);
            resOut.error = msg;
            return false;
        }
        AiVolumeMappedRemark mapped;
        mapped.remarkId = rm.remarkId;
        mapped.sourceArtifactId = rm.sourceArtifactId;
        mapped.sourcePartPath = rm.sourcePartPath;
        mapped.sourceBlockPath = rm.sourceBlockPath;
        mapped.sourcePageNumber = rm.sourcePageNumber;
        mapped.outputPdfPageNumber = sie.startPage + (rm.sourcePageNumber - 1);
        mapped.normalizedRect = rm.normalizedRect;
        mapped.summary = rm.summary;
        resOut.mappedRemarks.append(mapped);
    }

    // 3. Render merged volume PDF into staging file first
    QString stagedPdf = stageDir.filePath(QStringLiteral("volume_staged.pdf"));
    bool vectorPages = false;
    {
        QString why;
        vectorPages = mergePiecesAsVector(pieces, (req.volumeCode + QLatin1Char(' ') + req.projectName).trimmed(), stagedPdf, why,
                                          resOut.warnings);
        if (AiToolCancellation::isCancelled()) {
            resOut.error = QStringLiteral("Сборка PDF-тома отменена пользователем.");
            return false;
        }
        if (!vectorPages) {
            resOut.warnings.append(QStringLiteral("Страницы тома сохранены растром 150 dpi без текстового слоя, закладок и ссылок: %1.").arg(why));
        }
    }
    if (!vectorPages) {
        QPdfWriter writer(stagedPdf);
        writer.setResolution(150);
        writer.setTitle(req.volumeCode + QStringLiteral(" ") + req.projectName);
        QPainter painter;
        bool painterActive = false;

        for (const VolumePiece &re : pieces) {
            QPdfDocument srcPdf;
            if (srcPdf.load(re.pdfPath) != QPdfDocument::Error::None) {
                resOut.missingOrCorruptItems.append(QStringLiteral("%1: reopen_pdf_failed").arg(re.artifactId));
                resOut.error = QStringLiteral("Не удалось повторно открыть PDF для сборки: %1").arg(re.pdfPath);
                return false;
            }
            for (int p = 0; p < re.pageCount; ++p) {
                if (AiToolCancellation::isCancelled()) {
                    if (painterActive) painter.end();
                    resOut.error = QStringLiteral("Сборка PDF-тома отменена пользователем.");
                    return false;
                }
                const QSizeF ptSize = srcPdf.pagePointSize(p);
                writer.setPageLayout(makeExactPageLayoutPt(ptSize));
                if (!painterActive) {
                    if (!painter.begin(&writer)) {
                        resOut.error = QStringLiteral("Не удалось инициализировать QPdfWriter для сборки тома.");
                        return false;
                    }
                    painterActive = true;
                } else {
                    if (!writer.newPage()) {
                        painter.end();
                        resOut.error = QStringLiteral("Не удалось добавить страницу в собираемый PDF-том.");
                        return false;
                    }
                }
                const QSize renderPx(qMax(16, qRound(ptSize.width() * 150.0 / 72.0)),
                                     qMax(16, qRound(ptSize.height() * 150.0 / 72.0)));
                const QImage pageImg = compositePdfWhite(srcPdf.render(p, renderPx));
                const QRect pagePaintRect = writer.pageLayout().paintRectPixels(writer.resolution());
                painter.drawImage(pagePaintRect, pageImg);
            }
        }
        if (painterActive) painter.end();
    }

    if (front.stampPageNumbers) {
        const QString numbered = stageDir.filePath(QStringLiteral("volume_numbered.pdf"));
        if (!stampVolumePages(front, resOut.titlePages, stagedPdf, numbered, &resOut.error)) return false;
        stagedPdf = numbered;
    }
    if (front.any()) {
        resOut.frontMatter = QJsonObject{
            {QStringLiteral("standards_profile"), front.standardsProfile},
            {QStringLiteral("title_pages"), resOut.titlePages},
            {QStringLiteral("toc_pages"), resOut.tocPages},
            {QStringLiteral("page_numbers"), front.stampPageNumbers},
            {QStringLiteral("page_content"), vectorPages ? QStringLiteral("vector") : QStringLiteral("raster")}
        };
        if (front.stampPageNumbers) {
            resOut.frontMatter.insert(QStringLiteral("page_number_corner"), front.pageNumberCorner);
            resOut.frontMatter.insert(QStringLiteral("first_numbered_page"), resOut.titlePages + 1);
        }
    }

    // 4. Post-merge verification on staged PDF before publishing
    {
        QPdfDocument verifyPdf;
        if (verifyPdf.load(stagedPdf) != QPdfDocument::Error::None ||
            verifyPdf.pageCount() != resOut.totalPages) {
            resOut.missingOrCorruptItems.append(
                QStringLiteral("merged_pdf_page_count_mismatch expected=%1 actual=%2")
                    .arg(resOut.totalPages).arg(verifyPdf.pageCount()));
            resOut.error = QStringLiteral("Итоговый PDF тома неполный: ожидалось %1 стр., получено %2.")
                               .arg(resOut.totalPages).arg(verifyPdf.pageCount());
            return false;
        }
    }

    // 5. Compute deterministic structure fingerprint SHA-256 (zero timestamps/output paths!)
    {
        QJsonArray siArr, bmArr, rmArr, upArr;
        for (const AiVolumeSheetIndexEntry &s : resOut.sheetIndex) siArr.append(s.toJson());
        for (const AiVolumeBookmarkEntry &b : resOut.bookmarks) bmArr.append(b.toJson());
        for (const AiVolumeMappedRemark &r : resOut.mappedRemarks) rmArr.append(r.toJson());
        for (const AiVolumeUntouchedPartRecord &u : resOut.untouchedPartsProtocol) upArr.append(u.toJson());
        QJsonObject canonical{
            {QStringLiteral("volume_code"), req.volumeCode},
            {QStringLiteral("project_name"), req.projectName},
            {QStringLiteral("total_pages"), resOut.totalPages},
            {QStringLiteral("sheet_index"), siArr},
            {QStringLiteral("bookmarks"), bmArr},
            {QStringLiteral("mapped_remarks"), rmArr},
            {QStringLiteral("untouched_parts_protocol"), upArr}
        };
        if (front.any()) {
            // The merge engine is an environment detail, the requested layout is not.
            QJsonObject fm = resOut.frontMatter;
            fm.remove(QStringLiteral("page_content"));
            canonical.insert(QStringLiteral("front_matter"), fm);
        }
        const QByteArray bytes = QJsonDocument(canonical).toJson(QJsonDocument::Compact);
        resOut.structureFingerprintSha256 = QString::fromLatin1(
            QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    }

    // 6. Publish PDF and manifest atomically into outputDir
    QDir().mkpath(cleanDir);
    // Both files are written next to their final place first: a failure leaves the previous release as it was.
    const QString uid = QUuid::createUuid().toString(QUuid::Id128);
    const QString newPdf = QDir(cleanDir).filePath(QStringLiteral(".aivolume_%1.pdf").arg(uid));
    const QString newManifest = QDir(cleanDir).filePath(QStringLiteral(".aivolume_%1.json").arg(uid));
    const auto abandon = [&](const QString &message) {
        QFile::remove(newPdf);
        QFile::remove(newManifest);
        resOut.complete = resOut.published = resOut.ok = false;
        resOut.error = message;
        return false;
    };
    if (!QFile::copy(stagedPdf, newPdf) || QFileInfo(newPdf).size() != QFileInfo(stagedPdf).size()) {
        return abandon(QStringLiteral("Не удалось опубликовать PDF-том: %1").arg(finalPdfPath));
    }
    resOut.complete = true;
    resOut.published = true;
    resOut.ok = true;
    {
        const QByteArray manifest = QJsonDocument(resOut.toJson()).toJson(QJsonDocument::Indented);
        QFile mf(newManifest);
        if (!mf.open(QIODevice::WriteOnly | QIODevice::Truncate) || mf.write(manifest) != manifest.size() || !mf.flush()) {
            mf.close();
            return abandon(QStringLiteral("Не удалось записать манифест тома: %1").arg(finalManifestPath));
        }
    }
    QString moveErr;
    if (!AiFileBoundaryPolicy::atomicReplaceFile(newPdf, finalPdfPath, req.overwriteDest, &moveErr)) {
        return abandon(QStringLiteral("Не удалось опубликовать PDF-том: %1").arg(moveErr));
    }
    if (!AiFileBoundaryPolicy::atomicReplaceFile(newManifest, finalManifestPath, req.overwriteDest, &moveErr)) {
        return abandon(QStringLiteral("PDF тома записан, но манифест не заменён: %1").arg(moveErr));
    }
    return true;
}
