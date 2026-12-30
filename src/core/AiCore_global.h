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

#define AICORE_SDK_VERSION_MAJOR 1
#define AICORE_SDK_VERSION_MINOR 0
#define AICORE_SDK_VERSION_PATCH 0
#define AICORE_SDK_VERSION_STR "1.0.0"
#define AICORE_ABI_VERSION 2

class QString;

AICORE_EXPORT int aiCoreAbiVersion();
AICORE_EXPORT const char *aiCoreSdkVersion();
AICORE_EXPORT const char *aiCoreBuildRevision();
AICORE_EXPORT bool aiCoreVerifyHostAbi(int compiledAbiVersion, QString *errOut = nullptr);

#endif // AICORE_GLOBAL_H
