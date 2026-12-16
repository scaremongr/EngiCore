#ifndef AICORE_GLOBAL_H
#define AICORE_GLOBAL_H

#include <QtCore/qglobal.h>

#if defined(AICORE_STATIC)
#  define AICORE_EXPORT
#elif defined(AICORE_LIBRARY)
#  define AICORE_EXPORT Q_DECL_EXPORT
#else
#  define AICORE_EXPORT Q_DECL_IMPORT
#endif

#endif // AICORE_GLOBAL_H
