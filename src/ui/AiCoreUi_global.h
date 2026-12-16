#ifndef AICOREUI_GLOBAL_H
#define AICOREUI_GLOBAL_H

#include <QtCore/qglobal.h>

#if defined(AICOREUI_STATIC)
#  define AICOREUI_EXPORT
#elif defined(AICOREUI_LIBRARY)
#  define AICOREUI_EXPORT Q_DECL_EXPORT
#else
#  define AICOREUI_EXPORT Q_DECL_IMPORT
#endif

#endif // AICOREUI_GLOBAL_H
