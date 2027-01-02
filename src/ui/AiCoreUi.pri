# =============================================================================
# AiCoreUi Widget Library Source & Dependency Definition (embeddable .pri)
# Universal QtWidgets UI components built on top of AiCore (zero QtSql).
# =============================================================================

QT += core gui widgets pdf

DEFINES += AICOREUI_LIBRARY

isEmpty(AICORE_BUILD_REVISION) {
    AICORE_BUILD_REVISION = $$system(git -C $$shell_quote($$PWD/../..) rev-parse --short HEAD)
    isEmpty(AICORE_BUILD_REVISION): AICORE_BUILD_REVISION = unknown
}
DEFINES += AICORE_BUILD_REVISION=$$AICORE_BUILD_REVISION

INCLUDEPATH += $$PWD $$PWD/../core

HEADERS += \
    $$PWD/AiCoreUi_global.h \
    $$PWD/AiAgentTelemetryBar.h \
    $$PWD/AiQualityBar.h \
    $$PWD/AiStageProgressPanel.h \
    $$PWD/AiQualityObserver.h \
    $$PWD/AiQualityTrendChartWidget.h \
    $$PWD/AiArtifactPreviewPane.h \
    $$PWD/AiChangeRegisterWidget.h \
    $$PWD/AiChatDockWidget.h \
    $$PWD/AiChatSessionPane.h \
    $$PWD/AiChatSessionPaneInternal.h \
    $$PWD/AiDialogTheme.h \
    $$PWD/AiDrawingMarkupCanvas.h \
    $$PWD/AiDrawingMarkupDialog.h \
    $$PWD/AiDrawingMarkupModel.h \
    $$PWD/AiEvalDialog.h \
    $$PWD/AiIfc3dViewerWidget.h \
    $$PWD/AiImageViewerDialog.h \
    $$PWD/AiKnowledgeBrowserWidget.h \
    $$PWD/AiMarkdownViewer.h \
    $$PWD/AiOfficeStudioWidget.h \
    $$PWD/AiPlanReviewDialog.h \
    $$PWD/AiPromptLibraryDialog.h \
    $$PWD/AiSchedulesUi.h \
    $$PWD/AiSecurityAuditWidget.h \
    $$PWD/AiSessionsSidebar.h \
    $$PWD/AiSettingsDialog.h \
    $$PWD/AiTranscriptRenderer.h

SOURCES += \
    $$PWD/AiAgentTelemetryBar.cpp \
    $$PWD/AiQualityBar.cpp \
    $$PWD/AiStageProgressPanel.cpp \
    $$PWD/AiQualityObserver.cpp \
    $$PWD/AiQualityTrendChartWidget.cpp \
    $$PWD/AiArtifactPreviewPane.cpp \
    $$PWD/AiChangeRegisterWidget.cpp \
    $$PWD/AiChatDockWidget.cpp \
    $$PWD/AiChatSessionPane.cpp \
    $$PWD/AiChatSessionPaneArtifacts.cpp \
    $$PWD/AiChatSessionPaneRunner.cpp \
    $$PWD/AiChatSessionPaneStaging.cpp \
    $$PWD/AiDialogTheme.cpp \
    $$PWD/AiDrawingMarkupCanvas.cpp \
    $$PWD/AiDrawingMarkupDialog.cpp \
    $$PWD/AiDrawingMarkupModel.cpp \
    $$PWD/AiEvalDialog.cpp \
    $$PWD/AiIfc3dViewerWidget.cpp \
    $$PWD/AiImageViewerDialog.cpp \
    $$PWD/AiKnowledgeBrowserWidget.cpp \
    $$PWD/AiMarkdownViewer.cpp \
    $$PWD/AiOfficeStudioWidget.cpp \
    $$PWD/AiPlanReviewDialog.cpp \
    $$PWD/AiPromptLibraryDialog.cpp \
    $$PWD/AiSchedulesUi.cpp \
    $$PWD/AiSecurityAuditWidget.cpp \
    $$PWD/AiSessionsSidebar.cpp \
    $$PWD/AiSettingsDialog.cpp \
    $$PWD/AiTranscriptRenderer.cpp

win32 {
    LIBS += -luser32 -lole32
    msvc {
        LIBS += -ldelayimp
        CONFIG(debug, debug|release) {
            QMAKE_LFLAGS += /DELAYLOAD:Qt6Pdfd.dll
        } else {
            QMAKE_LFLAGS += /DELAYLOAD:Qt6Pdf.dll
        }
    }
}
