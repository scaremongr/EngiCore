#ifndef AIEXCELCELLTEXT_H
#define AIEXCELCELLTEXT_H

#include "AiCore_global.h"

#include <QString>
#include <QStringList>

class QDomDocument;

/// How text supplied by a person or a model becomes a cell value or a formula. One set of rules for
/// building, editing and reading, so a quantity is never changed or lost on the way.
namespace AiExcelCellText {

/// Text without the characters XML 1.0 forbids: one of them makes the whole workbook unreadable.
AICORE_EXPORT QString cleanXml(const QString &text, bool *changedOut = nullptr);

/// The shortest text that reads back as the same number.
AICORE_EXPORT QString numberText(double value);

/// True when the text is exactly how the number prints ("12.5"; not "1.10", "007", "12E3" or 20 digits).
AICORE_EXPORT bool isPlainNumber(const QString &text, double *valueOut = nullptr);

enum class Reading { NotNumber, Exact, Ambiguous };
/// Reads "12,5", "1 250", "1 250,75", "1,250.75". One comma before exactly three digits ("1,250")
/// is Ambiguous: valueOut holds the decimal reading, 1.25.
AICORE_EXPORT Reading readNumber(const QString &text, double *valueOut);

/// What a comma means in a column, judged by its unambiguous numbers: '.' = decimal sign,
/// ',' = thousands separator, null = the column does not tell.
AICORE_EXPORT QChar commaMeaning(const QStringList &columnTexts);

/// What the place already holds: decides how number-like text is stored.
enum class Place { Unknown, Numbers, Text };

struct Value
{
    enum class Kind { Number, Text, Rejected };
    Kind kind = Kind::Text;
    double number = 0.0;
    QString text;
    QString note; // for the user: what was ambiguous, or why the value is rejected
};
AICORE_EXPORT Value interpret(const QString &text, Place place);

/// A formula in the form files store: no "=", English names, commas, _xlfn. for newer functions.
/// Fails with an explanation when Excel would not be able to read the result.
AICORE_EXPORT bool storageFormula(const QString &input, QString &out, QString *errOut);

/// Sets fullCalcOnLoad in <calcPr>, creating the element where the schema expects it.
AICORE_EXPORT void requireCalcOnLoad(QDomDocument &workbook);

} // namespace AiExcelCellText

#endif // AIEXCELCELLTEXT_H
