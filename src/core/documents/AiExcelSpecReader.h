#ifndef AIEXCELSPECREADER_H
#define AIEXCELSPECREADER_H

#include "AiCore_global.h"

#include <QString>

/// Meaning of table headers and row labels in specifications and bills of quantities.
namespace AiExcelSpecReader {

/// Role of a column by its header: "pos", "name", "mark", "code", "designation", "unit", "qty",
/// "mass", "cost_unit", "cost_total", "supplier", "note"; empty when the header says nothing.
AICORE_EXPORT QString headerRole(const QString &headerText);

/// Unit given in the header: "Кол-во, м" -> "м". Empty when there is none.
AICORE_EXPORT QString headerUnit(const QString &headerText);

/// "Итого по разделу", "Всего", "Total". A word inside of a name or a remark is not a label.
AICORE_EXPORT bool isTotalLabel(const QString &cellText);

} // namespace AiExcelSpecReader

#endif // AIEXCELSPECREADER_H
