#ifndef AIPDFPREFLIGHT_H
#define AIPDFPREFLIGHT_H

#include "../AiCore_global.h"

#include <QString>
#include <QStringList>

/// Looks through a PDF before the Qt reader opens it: the reader has no limits of its own and does not report damage.
struct AICORE_EXPORT AiPdfPreflight
{
    QString fatal;        // why the file must not be opened; empty when it may be
    QStringList warnings; // what will be missing in the text and in the picture

    /// The last results are kept, so repeated calls for the same file are cheap.
    static AiPdfPreflight check(const QString &path);
};

#endif // AIPDFPREFLIGHT_H
