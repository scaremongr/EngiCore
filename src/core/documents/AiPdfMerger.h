#ifndef AIPDFMERGER_H
#define AIPDFMERGER_H

#include <QJsonObject>
#include <QList>
#include <QString>

/// Joins PDF files and scans into one PDF by copying PDF objects: vectors, fonts, layer states, links,
/// comments, form fields and nested bookmarks stay as they are in the sources.
class AiPdfMerger
{
public:
    /// args: sources ([path | {file_path, page_range?, label?}]), output_path, title, add_bookmarks (true).
    /// Returns {ok, result{output_path, total_pages, pages, sources, warnings, ...}} or {ok:false, error}.
    /// The output file is replaced only after the new one was written and read back.
    static QJsonObject merge(const QJsonObject &args);

    /// "3,1-2; 5-4" -> zero-based pages in the given order; an empty range means every page.
    static bool parsePageRange(const QString &range, int totalPages, int sourceIndex1, QList<int> &zeroBased,
                               QString *errOut);
};

#endif // AIPDFMERGER_H
