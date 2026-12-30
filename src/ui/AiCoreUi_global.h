#ifndef AICOREUI_GLOBAL_H
#define AICOREUI_GLOBAL_H

#include <QtCore/qglobal.h>

#include "AiCore_global.h"

#if defined(AICOREUI_STATIC)
#  define AICOREUI_EXPORT
#elif defined(AICOREUI_LIBRARY)
#  define AICOREUI_EXPORT Q_DECL_EXPORT
#else
#  define AICOREUI_EXPORT Q_DECL_IMPORT
#endif

#define AICOREUI_ABI_VERSION AICORE_ABI_VERSION
#define AICOREUI_SDK_VERSION_STR AICORE_SDK_VERSION_STR

AICOREUI_EXPORT int aiCoreUiAbiVersion();
AICOREUI_EXPORT const char *aiCoreUiBuildRevision();

#endif // AICOREUI_GLOBAL_H
