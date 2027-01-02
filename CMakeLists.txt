cmake_minimum_required(VERSION 3.21)

project(AiCore
    VERSION 1.0.0
    DESCRIPTION "Reusable C++/Qt6 & .NET CAD/Office/BIM/AI Engineering Toolkit"
    LANGUAGES CXX
)

option(AICORE_BUILD_UI "Build QtWidgets UI library (AiCoreUi)" ON)
option(AICORE_BUILD_APP "Build standalone desktop application (AiEngineer)" ON)
option(AICORE_BUILD_CLI "Build headless CLI verification tool (AiCoreCheck)" ON)
option(AICORE_BUILD_TESTS "Build standalone AiCore QTest suite" ON)
option(AICORE_BUILD_SHARED "Build AiCore and AiCoreUi as shared libraries (DLL/.so)" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Sql Xml Pdf)
if(AICORE_BUILD_UI)
    find_package(Qt6 REQUIRED COMPONENTS Widgets)
endif()
if(AICORE_BUILD_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    if(NOT AICORE_BUILD_UI)
        find_package(Qt6 QUIET COMPONENTS Widgets)
    endif()
endif()

set(_AICORE_LIB_TYPE SHARED)
if(NOT AICORE_BUILD_SHARED)
    set(_AICORE_LIB_TYPE STATIC)
endif()

set(AICORE_BUILD_REVISION "unknown")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_CURRENT_SOURCE_DIR}" rev-parse --short HEAD
        OUTPUT_VARIABLE _AICORE_GIT_REV
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(_AICORE_GIT_REV MATCHES "^[0-9a-fA-F]+$")
        set(AICORE_BUILD_REVISION "${_AICORE_GIT_REV}")
    endif()
endif()
message(STATUS "AiCore build revision: ${AICORE_BUILD_REVISION}")

# =============================================================================
# Target 1: AiCore (Headless Engineering, Office, CAD, BIM, PDF, LLM, DLP Core)
# =============================================================================
set(AICORE_CORE_HEADERS
    src/core/AiCore_global.h
    src/core/AiCoreSdk.h
    src/core/AiHostBridge.h
    src/core/AiHostRevisionCoordinator.h
    src/core/AiAgentService.h
    src/core/AiArchiveIndex.h
    src/core/AiBimEngine.h
    src/core/AiBridgeServer.h
    src/core/AiCadOfficeEngine.h
    src/core/AiChangeRegisterService.h
    src/core/AiCliSubscriptionBackend.h
    src/core/AiContextCompactor.h
    src/core/AiCronSchedule.h
    src/core/AiDeliverableEngine.h
    src/core/AiDomainGuide.h
    src/core/AiDwgEngine.h
    src/core/AiEngineeringTools.h
    src/core/AiEvalBenchmark.h
    src/core/AiEvalEngine.h
    src/core/AiEvalStore.h
    src/core/AiExcelProEngine.h
    src/core/AiFileBoundaryPolicy.h
    src/core/artifacts/AiDraftTransaction.h
    src/core/artifacts/AiWorkspaceOverlay.h
    src/core/AiLlmClient.h
    src/core/AiMessageDialect.h
    src/core/contracts/AiContractValidator.h
    src/core/contracts/AiCoreContracts.h
    src/core/documents/AiNativeOfficeRenderer.h
    src/core/documents/AiOoxmlPackage.h
    src/core/documents/AiOfficeConversionAdapter.h
    src/core/documents/AiVolumeReleaseAssembler.h
    src/core/documents/AiExcelCellText.h
    src/core/documents/AiExcelFormulaEvaluator.h
    src/core/documents/AiExcelSpecReader.h
    src/core/documents/AiExcelWorkbookModel.h
    src/core/documents/AiPdfDocumentReader.h
    src/core/documents/AiPdfMerger.h
    src/core/documents/AiPdfPreflight.h
    src/core/documents/AiPdfObjects.h
    src/core/documents/AiPdfVectorExtractor.h
    src/core/documents/AiPdfVisualDiffEngine.h
    src/core/documents/AiRasterToCadVectorizer.h
    src/core/documents/AiWordDocumentModel.h
    src/core/documents/AiWordDiffRedlineEngine.h
    src/core/documents/AiWordEditEngine.h
    src/core/documents/AiWordPackageMerger.h
    src/core/documents/AiWordReviewEngine.h
    src/core/documents/AiWordSchemaAndIds.h
    src/core/documents/AiWordReadableText.h
    src/core/documents/AiWordTextOps.h
    src/core/documents/AiWordXmlTools.h
    src/core/documents/AiWordStructureEditor.h
    src/core/documents/AiWordTemplateGenerator.h
    src/core/documents/AiWordVisualPreviewEngine.h
    src/core/engineering/AiBcfIssueExporter.h
    src/core/engineering/AiCalcInputReader.h
    src/core/engineering/AiCalcRegistry.h
    src/core/engineering/AiEngineeringTables.h
    src/core/engineering/AiIso286.h
    src/core/engineering/AiEngineeringSolver.h
    src/core/engineering/AiCrossSourceLinker.h
    src/core/engineering/AiIfc2dSlicer.h
    src/core/engineering/AiIfc3dSceneRenderer.h
    src/core/engineering/AiIfcBuilder.h
    src/core/engineering/AiIfcGeometryProvider.h
    src/core/engineering/AiIfcModelIndex.h
    src/core/engineering/AiIfcStepFile.h
    src/core/engineering/AiIfcShapeReader.h
    src/core/engineering/AiSolidMesh.h
    src/core/engineering/AiPlanOutline.h
    src/core/engineering/AiMaterialCatalog.h
    src/core/engineering/AiParametric3dEngine.h
    src/core/engineering/AiStepExchange.h
    src/core/engineering/AiSolidMeshKernel.h
    src/core/engineering/AiIfcRevisionDiffer.h
    src/core/engineering/AiIncrementalDisciplineRegister.h
    src/core/engineering/AiMepGraphCalcVerifier.h
    src/core/engineering/AiMepGraphExtractor.h
    src/core/engineering/AiPointCloudSlicer.h
    src/core/engineering/AiComponentLibraryRegistry.h
    src/core/engineering/AiSpatial3dRouter.h
    src/core/engineering/AiSpatialClashEngine.h
    src/core/engineering/AiSystemSolvers.h
    src/core/intl/AiComplexScriptEngine.h
    src/core/intl/AiDrawingProfile.h
    src/core/intl/AiLocalizationCatalog.h
    src/core/intl/AiOrgTemplateExtractor.h
    src/core/intl/AiPilotProfileKit.h
    src/core/intl/AiProfileSdkKit.h
    src/core/intl/AiProfileSeparationGuard.h
    src/core/intl/AiRegionalRuleProvider.h
    src/core/intl/AiStandardsPackManager.h
    src/core/intl/AiSymbolTemplateCatalog.h
    src/core/intl/AiUnitCatalog.h
    src/core/runtime/AiAciRecoveryAdvisor.h
    src/core/runtime/AiAgentRunner.h
    src/core/runtime/AiContextBudgetManager.h
    src/core/runtime/AiDependencyPlan.h
    src/core/runtime/AiEditSelfVerificationGate.h
    src/core/runtime/AiIncrementalCheckRunner.h
    src/core/runtime/AiModelTransport.h
    src/core/runtime/AiMultiTurnEvalBank.h
    src/core/runtime/AiParallelReadScheduler.h
    src/core/runtime/AiPlanStagingService.h
    src/core/runtime/AiProjectKnowledgeIndex.h
    src/core/runtime/AiProjectSemanticGraph.h
    src/core/runtime/AiRunCheckpointStore.h
    src/core/runtime/AiRunContext.h
    src/core/runtime/AiArtifactVisualReviewer.h
    src/core/runtime/AiSpecialistDelegator.h
    src/core/runtime/AiToolCatalog.h
    src/core/security/AiChannelAuthzGuard.h
    src/core/security/AiClassifiedStorageManager.h
    src/core/security/AiDataResidencyAndNerEvaluator.h
    src/core/security/AiHostDbBoundaryGuard.h
    src/core/security/AiOutboundEgressGate.h
    src/core/security/AiPortableSecretAndSiemAdapter.h
    src/core/security/AiProviderQualificationController.h
    src/core/security/AiScopedDlpReleaseVault.h
    src/core/security/AiSecurityAuditCenter.h
    src/core/security/AiSecurityDecisionJournal.h
    src/core/security/AiUnifiedPolicyEngine.h
    src/core/security/AiVisionPrivacyGate.h
    src/core/twin/AiBuildingIr.h
    src/core/twin/AiAnnotationDeconflictor.h
    src/core/twin/AiLayout2dEngine.h
    src/core/twin/AiTwinDomainPack.h
    src/core/twin/AiTwinGeometryChecks.h
    src/core/twin/AiTwinDwgProjector.h
    src/core/twin/AiTwinDwgExtractor.h
    src/core/twin/AiProjectTwinSync.h
    src/core/AiOoxmlArchive.h
    src/core/AiPackageSnapshot.h
    src/core/AiPrivacyShield.h
    src/core/AiReconciliationEngine.h
    src/core/AiSchedulerManager.h
    src/core/AiQualityReportUtils.h
    src/core/AiRuntimeTelemetry.h
    src/core/AiSessionDeliverables.h
    src/core/AiSessionStore.h
    src/core/AiToolAccessPolicy.h
    src/core/AiToolCancellation.h
    src/core/AiWebTools.h
    src/core/AiWindowsOcr.h
    src/core/AiWordProEngine.h
)

set(AICORE_CORE_SOURCES
    src/core/AiCoreSdk.cpp
    src/core/AiHostBridge.cpp
    src/core/AiHostRevisionCoordinator.cpp
    src/core/AiAgentService.cpp
    src/core/AiAgentToolSchemas.cpp
    src/core/AiArchiveIndex.cpp
    src/core/AiBimEngine.cpp
    src/core/AiBridgeServer.cpp
    src/core/AiCadOfficeEngine.cpp
    src/core/AiCadOfficePdfBooklet.cpp
    src/core/AiChangeRegisterService.cpp
    src/core/AiCliSubscriptionBackend.cpp
    src/core/AiContextCompactor.cpp
    src/core/AiCronSchedule.cpp
    src/core/AiDeliverableEngine.cpp
    src/core/AiDomainGuide.cpp
    src/core/AiDwgEngine.cpp
    src/core/AiEngineeringTools.cpp
    src/core/AiEvalBenchmark.cpp
    src/core/AiEvalEngine.cpp
    src/core/AiEvalStore.cpp
    src/core/AiExcelProEngine.cpp
    src/core/AiFileBoundaryPolicy.cpp
    src/core/artifacts/AiDraftTransaction.cpp
    src/core/artifacts/AiWorkspaceOverlay.cpp
    src/core/AiLlmClient.cpp
    src/core/AiMessageDialect.cpp
    src/core/contracts/AiContractValidator.cpp
    src/core/contracts/AiCoreContracts.cpp
    src/core/documents/AiNativeOfficeRenderer.cpp
    src/core/documents/AiOoxmlPackage.cpp
    src/core/documents/AiOfficeConversionAdapter.cpp
    src/core/documents/AiVolumeReleaseAssembler.cpp
    src/core/documents/AiExcelCellText.cpp
    src/core/documents/AiExcelFormulaEvaluator.cpp
    src/core/documents/AiExcelSpecReader.cpp
    src/core/documents/AiExcelWorkbookModel.cpp
    src/core/documents/AiPdfDocumentReader.cpp
    src/core/documents/AiPdfMerger.cpp
    src/core/documents/AiPdfPreflight.cpp
    src/core/documents/AiPdfVectorExtractor.cpp
    src/core/documents/AiPdfVisualDiffEngine.cpp
    src/core/documents/AiRasterToCadVectorizer.cpp
    src/core/documents/AiWordDocumentModel.cpp
    src/core/documents/AiWordDiffRedlineEngine.cpp
    src/core/documents/AiWordEditEngine.cpp
    src/core/documents/AiWordPackageMerger.cpp
    src/core/documents/AiWordReviewEngine.cpp
    src/core/documents/AiWordSchemaAndIds.cpp
    src/core/documents/AiWordStructureEditor.cpp
    src/core/documents/AiWordTemplateGenerator.cpp
    src/core/documents/AiWordVisualPreviewEngine.cpp
    src/core/engineering/AiBcfIssueExporter.cpp
    src/core/engineering/AiCalcInputReader.cpp
    src/core/engineering/AiCalcRegistry.cpp
    src/core/engineering/AiIso286.cpp
    src/core/engineering/AiEngineeringSolver.cpp
    src/core/engineering/AiCrossSourceLinker.cpp
    src/core/engineering/AiIfc2dSlicer.cpp
    src/core/engineering/AiIfc3dSceneRenderer.cpp
    src/core/engineering/AiIfcBuilder.cpp
    src/core/engineering/AiIfcGeometryProvider.cpp
    src/core/engineering/AiIfcModelIndex.cpp
    src/core/engineering/AiIfcStepFile.cpp
    src/core/engineering/AiIfcShapeReader.cpp
    src/core/engineering/AiSolidMesh.cpp
    src/core/engineering/AiPlanOutline.cpp
    src/core/engineering/AiIfcSchemaTable.cpp
    src/core/engineering/AiMaterialCatalog.cpp
    src/core/engineering/AiParametric3dEngine.cpp
    src/core/engineering/AiStepExchange.cpp
    src/core/engineering/AiSolidMeshKernel.cpp
    src/core/engineering/AiStepReader.cpp
    src/core/engineering/AiIfcRevisionDiffer.cpp
    src/core/engineering/AiIncrementalDisciplineRegister.cpp
    src/core/engineering/AiMepGraphCalcVerifier.cpp
    src/core/engineering/AiMepGraphExtractor.cpp
    src/core/engineering/AiPointCloudSlicer.cpp
    src/core/engineering/AiComponentLibraryRegistry.cpp
    src/core/engineering/AiSpatial3dRouter.cpp
    src/core/engineering/AiSpatialClashEngine.cpp
    src/core/engineering/AiSystemSolvers.cpp
    src/core/intl/AiComplexScriptEngine.cpp
    src/core/intl/AiDrawingProfile.cpp
    src/core/intl/AiLocalizationCatalog.cpp
    src/core/intl/AiOrgTemplateExtractor.cpp
    src/core/intl/AiPilotProfileKit.cpp
    src/core/intl/AiProfileSdkKit.cpp
    src/core/intl/AiProfileSeparationGuard.cpp
    src/core/intl/AiRegionalRuleProvider.cpp
    src/core/intl/AiStandardsPackManager.cpp
    src/core/intl/AiSymbolTemplateCatalog.cpp
    src/core/intl/AiUnitCatalog.cpp
    src/core/runtime/AiAciRecoveryAdvisor.cpp
    src/core/runtime/AiAgentRunner.cpp
    src/core/runtime/AiContextBudgetManager.cpp
    src/core/runtime/AiDependencyPlan.cpp
    src/core/runtime/AiEditSelfVerificationGate.cpp
    src/core/runtime/AiIncrementalCheckRunner.cpp
    src/core/runtime/AiModelTransport.cpp
    src/core/runtime/AiMultiTurnEvalBank.cpp
    src/core/runtime/AiParallelReadScheduler.cpp
    src/core/runtime/AiPlanStagingService.cpp
    src/core/runtime/AiProjectKnowledgeIndex.cpp
    src/core/runtime/AiProjectSemanticGraph.cpp
    src/core/runtime/AiRunCheckpointStore.cpp
    src/core/runtime/AiRunContext.cpp
    src/core/runtime/AiArtifactVisualReviewer.cpp
    src/core/runtime/AiSpecialistDelegator.cpp
    src/core/runtime/AiToolCatalog.cpp
    src/core/security/AiChannelAuthzGuard.cpp
    src/core/security/AiClassifiedStorageManager.cpp
    src/core/security/AiDataResidencyAndNerEvaluator.cpp
    src/core/security/AiHostDbBoundaryGuard.cpp
    src/core/security/AiOutboundEgressGate.cpp
    src/core/security/AiPortableSecretAndSiemAdapter.cpp
    src/core/security/AiProviderQualificationController.cpp
    src/core/security/AiScopedDlpReleaseVault.cpp
    src/core/security/AiSecurityAuditCenter.cpp
    src/core/security/AiSecurityDecisionJournal.cpp
    src/core/security/AiUnifiedPolicyEngine.cpp
    src/core/security/AiVisionPrivacyGate.cpp
    src/core/twin/AiBuildingIr.cpp
    src/core/twin/AiAnnotationDeconflictor.cpp
    src/core/twin/AiLayout2dEngine.cpp
    src/core/twin/AiTwinDomainPack.cpp
    src/core/twin/AiTwinGeometryChecks.cpp
    src/core/twin/AiTwinDwgProjector.cpp
    src/core/twin/AiTwinDwgExtractor.cpp
    src/core/twin/AiProjectTwinSync.cpp
    src/core/AiOoxmlArchive.cpp
    src/core/AiPackageSnapshot.cpp
    src/core/AiPrivacyShield.cpp
    src/core/AiReconciliationEngine.cpp
    src/core/AiSchedulerManager.cpp
    src/core/AiQualityReportUtils.cpp
    src/core/AiRuntimeTelemetry.cpp
    src/core/AiSessionDeliverables.cpp
    src/core/AiSessionStore.cpp
    src/core/AiToolAccessPolicy.cpp
    src/core/AiToolCancellation.cpp
    src/core/AiWebTools.cpp
    src/core/AiWindowsOcr.cpp
    src/core/AiWordProEngine.cpp
)

add_library(AiCore ${_AICORE_LIB_TYPE}
    ${AICORE_CORE_HEADERS}
    ${AICORE_CORE_SOURCES}
)
add_library(AiCore::Core ALIAS AiCore)

target_include_directories(AiCore
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/core>
        $<INSTALL_INTERFACE:include/AiCore>
)

target_link_libraries(AiCore
    PUBLIC
        Qt6::Core
        Qt6::Gui
        Qt6::Network
        Qt6::Sql
        Qt6::Xml
        Qt6::Pdf
)

target_compile_definitions(AiCore PRIVATE AICORE_BUILD_REVISION=${AICORE_BUILD_REVISION})
if(AICORE_BUILD_SHARED)
    target_compile_definitions(AiCore PRIVATE AICORE_LIBRARY)
else()
    target_compile_definitions(AiCore PUBLIC AICORE_STATIC)
endif()

if(MSVC)
    target_compile_options(AiCore PRIVATE /Zc:__cplusplus /MP /utf-8 /bigobj)
endif()

if(WIN32)
    target_link_libraries(AiCore PRIVATE user32 winhttp crypt32 ole32 oleaut32 runtimeobject)
    if(MSVC AND AICORE_BUILD_SHARED)
        target_link_libraries(AiCore PRIVATE delayimp)
        target_link_options(AiCore PRIVATE
            $<$<CONFIG:Debug>:/DELAYLOAD:Qt6Pdfd.dll>
            $<$<NOT:$<CONFIG:Debug>>:/DELAYLOAD:Qt6Pdf.dll>
        )
    endif()
endif()

# =============================================================================
# Target 2: AiCoreUi (Reusable QtWidgets Chat, Markup Studio, Plan Review UI)
# =============================================================================
if(AICORE_BUILD_UI)
    set(AICORE_UI_HEADERS
        src/ui/AiCoreUi_global.h
        src/ui/AiAgentTelemetryBar.h
        src/ui/AiQualityBar.h
        src/ui/AiStageProgressPanel.h
        src/ui/AiQualityObserver.h
        src/ui/AiQualityTrendChartWidget.h
        src/ui/AiArtifactPreviewPane.h
        src/ui/AiChangeRegisterWidget.h
        src/ui/AiChatDockWidget.h
        src/ui/AiChatSessionPane.h
        src/ui/AiChatSessionPaneInternal.h
        src/ui/AiDialogTheme.h
        src/ui/AiDrawingMarkupCanvas.h
        src/ui/AiDrawingMarkupDialog.h
        src/ui/AiDrawingMarkupModel.h
        src/ui/AiEvalDialog.h
        src/ui/AiIfc3dViewerWidget.h
        src/ui/AiImageViewerDialog.h
        src/ui/AiKnowledgeBrowserWidget.h
        src/ui/AiMarkdownViewer.h
        src/ui/AiOfficeStudioWidget.h
        src/ui/AiPlanReviewDialog.h
        src/ui/AiPromptLibraryDialog.h
        src/ui/AiSchedulesUi.h
        src/ui/AiSecurityAuditWidget.h
        src/ui/AiSessionsSidebar.h
        src/ui/AiSettingsDialog.h
        src/ui/AiTranscriptRenderer.h
    )

    set(AICORE_UI_SOURCES
        src/ui/AiAgentTelemetryBar.cpp
        src/ui/AiQualityBar.cpp
        src/ui/AiStageProgressPanel.cpp
        src/ui/AiQualityObserver.cpp
        src/ui/AiQualityTrendChartWidget.cpp
        src/ui/AiArtifactPreviewPane.cpp
        src/ui/AiChangeRegisterWidget.cpp
        src/ui/AiChatDockWidget.cpp
        src/ui/AiChatSessionPane.cpp
        src/ui/AiChatSessionPaneArtifacts.cpp
        src/ui/AiChatSessionPaneRunner.cpp
        src/ui/AiChatSessionPaneStaging.cpp
        src/ui/AiDialogTheme.cpp
        src/ui/AiDrawingMarkupCanvas.cpp
        src/ui/AiDrawingMarkupDialog.cpp
        src/ui/AiDrawingMarkupModel.cpp
        src/ui/AiEvalDialog.cpp
        src/ui/AiIfc3dViewerWidget.cpp
        src/ui/AiImageViewerDialog.cpp
        src/ui/AiKnowledgeBrowserWidget.cpp
        src/ui/AiMarkdownViewer.cpp
        src/ui/AiOfficeStudioWidget.cpp
        src/ui/AiPlanReviewDialog.cpp
        src/ui/AiPromptLibraryDialog.cpp
        src/ui/AiSchedulesUi.cpp
        src/ui/AiSecurityAuditWidget.cpp
        src/ui/AiSessionsSidebar.cpp
        src/ui/AiSettingsDialog.cpp
        src/ui/AiTranscriptRenderer.cpp
    )

    add_library(AiCoreUi ${_AICORE_LIB_TYPE}
        ${AICORE_UI_HEADERS}
        ${AICORE_UI_SOURCES}
    )
    add_library(AiCore::Ui ALIAS AiCoreUi)

    target_include_directories(AiCoreUi
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/ui>
            $<INSTALL_INTERFACE:include/AiCoreUi>
    )

    target_link_libraries(AiCoreUi
        PUBLIC
            AiCore::Core
            Qt6::Core
            Qt6::Gui
            Qt6::Widgets
            Qt6::Pdf
    )

    target_compile_definitions(AiCoreUi PRIVATE AICORE_BUILD_REVISION=${AICORE_BUILD_REVISION})
    if(AICORE_BUILD_SHARED)
        target_compile_definitions(AiCoreUi PRIVATE AICOREUI_LIBRARY)
    else()
        target_compile_definitions(AiCoreUi PUBLIC AICOREUI_STATIC)
    endif()

    if(MSVC)
        target_compile_options(AiCoreUi PRIVATE /Zc:__cplusplus /MP /utf-8 /bigobj)
    endif()

    if(WIN32)
        target_link_libraries(AiCoreUi PRIVATE user32 ole32)
        if(MSVC AND AICORE_BUILD_SHARED)
            target_link_libraries(AiCoreUi PRIVATE delayimp)
            target_link_options(AiCoreUi PRIVATE
                $<$<CONFIG:Debug>:/DELAYLOAD:Qt6Pdfd.dll>
                $<$<NOT:$<CONFIG:Debug>>:/DELAYLOAD:Qt6Pdf.dll>
            )
        endif()
    endif()
endif()

# =============================================================================
# Target 3: AiEngineer (Standalone Desktop Engineering AI Frontend)
# =============================================================================
if(AICORE_BUILD_UI AND AICORE_BUILD_APP)
    add_executable(AiEngineer WIN32
        app/AiStandaloneHostBridge.h
        app/AiStandaloneHostBridge.cpp
        app/AiWorkspaceExplorer.h
        app/AiWorkspaceExplorer.cpp
        app/AiFirstRunWizard.h
        app/AiFirstRunWizard.cpp
        app/AiStandaloneQualityMonitor.h
        app/AiStandaloneQualityMonitor.cpp
        app/AiStandaloneQualityWidget.h
        app/AiStandaloneQualityWidget.cpp
        app/AiStandaloneMainWindow.h
        app/AiStandaloneMainWindow.cpp
        app/main.cpp
    )
    target_link_libraries(AiEngineer PRIVATE
        AiCore::Core
        AiCore::Ui
        Qt6::Widgets
        Qt6::Pdf
    )
    if(MSVC)
        target_compile_options(AiEngineer PRIVATE /Zc:__cplusplus /MP /utf-8)
        # Same policy as AiCore/AiCoreUi: the app must start without the optional Qt6Pdf.dll.
        target_link_libraries(AiEngineer PRIVATE delayimp advapi32)
        target_link_options(AiEngineer PRIVATE
            $<$<CONFIG:Debug>:/DELAYLOAD:Qt6Pdfd.dll>
            $<$<NOT:$<CONFIG:Debug>>:/DELAYLOAD:Qt6Pdf.dll>
        )
    endif()
endif()

# =============================================================================
# Target 3b: AiCoreCheck (Headless CLI Verification Tool - ZERO QtWidgets)
# =============================================================================
if(AICORE_BUILD_CLI)
    add_executable(AiCoreCheck
        cli/main.cpp
    )
    target_link_libraries(AiCoreCheck PRIVATE
        AiCore::Core
        Qt6::Core
        Qt6::Gui
    )
    if(MSVC)
        target_compile_options(AiCoreCheck PRIVATE /Zc:__cplusplus /MP /utf-8)
    endif()
endif()

# =============================================================================
# Target 4: Standalone QTest Suite (ZERO host/VProject dependencies)
# =============================================================================
if(AICORE_BUILD_TESTS)
    enable_testing()
    add_executable(AiCoreTests
        tests/tst_AiCore.h
        tests/tst_AiCore.cpp
        tests/tst_AiCorePart2.cpp
        tests/tst_AiCorePart3.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml)
    if(AICORE_BUILD_UI)
        target_link_libraries(AiCoreTests PRIVATE AiCore::Ui Qt6::Widgets)
        target_compile_definitions(AiCoreTests PRIVATE AICORE_HAS_UI=1)
    endif()
    if(MSVC)
        target_compile_options(AiCoreTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj /Od)
    endif()
    add_test(NAME AiCoreStandaloneTests COMMAND AiCoreTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_executable(AiCoreContractTests
        tests/tst_AiTestFixtures.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreContractTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml)
    if(MSVC)
        target_compile_options(AiCoreContractTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreContractTests COMMAND AiCoreContractTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_executable(AiCoreAgentTests
        tests/tst_AiAgentRuntime.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreAgentTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Sql)
    if(MSVC)
        target_compile_options(AiCoreAgentTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreAgentTests COMMAND AiCoreAgentTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_executable(AiCoreLlmTransportTests
        tests/tst_AiLlmTransport.cpp
    )
    target_link_libraries(AiCoreLlmTransportTests PRIVATE AiCore::Core Qt6::Test Qt6::Network)
    if(MSVC)
        target_compile_options(AiCoreLlmTransportTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreLlmTransportTests COMMAND AiCoreLlmTransportTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_executable(AiCoreSecurityTests
        tests/tst_AiSecurity.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreSecurityTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Sql Qt6::Network)
    if(AICORE_BUILD_UI)
        target_link_libraries(AiCoreSecurityTests PRIVATE AiCore::Ui Qt6::Widgets)
        target_compile_definitions(AiCoreSecurityTests PRIVATE AICORE_HAS_UI=1)
    endif()
    if(MSVC)
        target_compile_options(AiCoreSecurityTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreSecurityTests COMMAND AiCoreSecurityTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_executable(AiCoreIntlTests
        tests/tst_AiIntl.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreIntlTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Sql Qt6::Network)
    if(MSVC)
        target_compile_options(AiCoreIntlTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreIntlTests COMMAND AiCoreIntlTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_executable(AiCoreEngTests
        tests/tst_AiEng.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreEngTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Sql Qt6::Network)
    if(MSVC)
        target_compile_options(AiCoreEngTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreEngTests COMMAND AiCoreEngTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_executable(AiCoreTwinTests
        tests/tst_AiTwin.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreTwinTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml)
    if(MSVC)
        target_compile_options(AiCoreTwinTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreTwinTests COMMAND AiCoreTwinTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/tst_W1Office.cpp")
        add_executable(AiCoreW1OfficeTests
            tests/tst_W1Office.cpp
        )
        target_link_libraries(AiCoreW1OfficeTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Gui Qt6::Pdf)
        if(MSVC)
            target_compile_options(AiCoreW1OfficeTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
        endif()
        if(WIN32 AND MSVC AND AICORE_BUILD_SHARED)
            target_link_libraries(AiCoreW1OfficeTests PRIVATE delayimp)
            target_link_options(AiCoreW1OfficeTests PRIVATE
                $<$<CONFIG:Debug>:/DELAYLOAD:Qt6Pdfd.dll>
                $<$<NOT:$<CONFIG:Debug>>:/DELAYLOAD:Qt6Pdf.dll>
            )
        endif()
        add_test(NAME AiCoreW1OfficeTests COMMAND AiCoreW1OfficeTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    endif()

    add_executable(AiCorePdfExcelTests
        tests/tst_AiPdfExcelPro.cpp
    )
    target_link_libraries(AiCorePdfExcelTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Gui Qt6::Pdf)
    if(MSVC)
        target_compile_options(AiCorePdfExcelTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    if(WIN32 AND MSVC AND AICORE_BUILD_SHARED)
        target_link_libraries(AiCorePdfExcelTests PRIVATE delayimp)
        target_link_options(AiCorePdfExcelTests PRIVATE
            $<$<CONFIG:Debug>:/DELAYLOAD:Qt6Pdfd.dll>
            $<$<NOT:$<CONFIG:Debug>>:/DELAYLOAD:Qt6Pdf.dll>
        )
    endif()
    add_test(NAME AiCorePdfExcelTests COMMAND AiCorePdfExcelTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_executable(AiCoreScanCadTests
        tests/tst_AiScanAndPointCloud.cpp
    )
    target_link_libraries(AiCoreScanCadTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Gui Qt6::Pdf)
    if(MSVC)
        target_compile_options(AiCoreScanCadTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    if(WIN32 AND MSVC AND AICORE_BUILD_SHARED)
        target_link_libraries(AiCoreScanCadTests PRIVATE delayimp)
        target_link_options(AiCoreScanCadTests PRIVATE
            $<$<CONFIG:Debug>:/DELAYLOAD:Qt6Pdfd.dll>
            $<$<NOT:$<CONFIG:Debug>>:/DELAYLOAD:Qt6Pdf.dll>
        )
    endif()
    add_test(NAME AiCoreScanCadTests COMMAND AiCoreScanCadTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_executable(AiCoreSystemSolversTests
        tests/tst_AiSystemSolversAndSchematics.cpp
    )
    target_link_libraries(AiCoreSystemSolversTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Gui Qt6::Pdf)
    if(MSVC)
        target_compile_options(AiCoreSystemSolversTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    if(WIN32 AND MSVC AND AICORE_BUILD_SHARED)
        target_link_libraries(AiCoreSystemSolversTests PRIVATE delayimp)
        target_link_options(AiCoreSystemSolversTests PRIVATE
            $<$<CONFIG:Debug>:/DELAYLOAD:Qt6Pdfd.dll>
            $<$<NOT:$<CONFIG:Debug>>:/DELAYLOAD:Qt6Pdf.dll>
        )
    endif()
    add_test(NAME AiCoreSystemSolversTests COMMAND AiCoreSystemSolversTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    add_executable(AiCoreWave3Tests
        tests/tst_AiWave3Aci.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreWave3Tests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Sql Qt6::Network Qt6::Pdf)
    if(AICORE_BUILD_UI)
        target_link_libraries(AiCoreWave3Tests PRIVATE AiCore::Ui Qt6::Widgets)
        target_compile_definitions(AiCoreWave3Tests PRIVATE AICORE_HAS_UI=1)
    endif()
    if(MSVC)
        target_compile_options(AiCoreWave3Tests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreWave3Tests COMMAND AiCoreWave3Tests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    if(TARGET AiCoreCheck)
        add_dependencies(AiCoreWave3Tests AiCoreCheck)
    endif()

    add_executable(AiCoreWave4Tests
        tests/tst_AiWave4Product.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreWave4Tests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Sql Qt6::Network Qt6::Pdf)
    if(AICORE_BUILD_UI)
        target_link_libraries(AiCoreWave4Tests PRIVATE AiCore::Ui Qt6::Widgets)
        target_compile_definitions(AiCoreWave4Tests PRIVATE AICORE_HAS_UI=1)
    endif()
    if(MSVC)
        target_compile_options(AiCoreWave4Tests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreWave4Tests COMMAND AiCoreWave4Tests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    if(TARGET AiCoreCheck)
        add_dependencies(AiCoreWave4Tests AiCoreCheck)
    endif()

    add_executable(AiCoreV101Tests
        tests/tst_AiStabilization101.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreV101Tests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Sql Qt6::Network Qt6::Pdf)
    if(AICORE_BUILD_UI)
        target_link_libraries(AiCoreV101Tests PRIVATE AiCore::Ui Qt6::Widgets)
        target_compile_definitions(AiCoreV101Tests PRIVATE AICORE_HAS_UI=1)
    endif()
    if(MSVC)
        target_compile_options(AiCoreV101Tests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreV101Tests COMMAND AiCoreV101Tests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    if(TARGET AiCoreCheck)
        add_dependencies(AiCoreV101Tests AiCoreCheck)
    endif()

    add_executable(AiCoreProjectGraphTests
        tests/tst_AiProjectGraphAndCi.cpp
        tests/AiTestFixtures.h
        tests/AiTestFixtures.cpp
    )
    target_link_libraries(AiCoreProjectGraphTests PRIVATE AiCore::Core Qt6::Test Qt6::Xml Qt6::Sql Qt6::Network Qt6::Pdf)
    if(AICORE_BUILD_UI)
        target_link_libraries(AiCoreProjectGraphTests PRIVATE AiCore::Ui Qt6::Widgets)
        target_compile_definitions(AiCoreProjectGraphTests PRIVATE AICORE_HAS_UI=1)
    endif()
    if(MSVC)
        target_compile_options(AiCoreProjectGraphTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreProjectGraphTests COMMAND AiCoreProjectGraphTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    if(TARGET AiCoreCheck)
        add_dependencies(AiCoreProjectGraphTests AiCoreCheck)
    endif()

    if(AICORE_BUILD_UI)
        add_executable(AiCoreUiTests
            tests/tst_AiDrawingUi.cpp
            tests/AiTestFixtures.h
            tests/AiTestFixtures.cpp
            app/AiStandaloneHostBridge.h
            app/AiStandaloneHostBridge.cpp
            app/AiWorkspaceExplorer.h
            app/AiWorkspaceExplorer.cpp
            app/AiFirstRunWizard.h
            app/AiFirstRunWizard.cpp
            app/AiStandaloneQualityMonitor.h
            app/AiStandaloneQualityMonitor.cpp
            app/AiStandaloneQualityWidget.h
            app/AiStandaloneQualityWidget.cpp
            app/AiStandaloneMainWindow.h
            app/AiStandaloneMainWindow.cpp
        )
        target_include_directories(AiCoreUiTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app")
        target_link_libraries(AiCoreUiTests PRIVATE AiCore::Core AiCore::Ui Qt6::Test Qt6::Widgets Qt6::Xml Qt6::Sql Qt6::Network Qt6::Pdf)
        target_compile_definitions(AiCoreUiTests PRIVATE AICORE_HAS_UI=1)
        if(MSVC)
            target_compile_options(AiCoreUiTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
        endif()
        add_test(NAME AiCoreUiTests COMMAND AiCoreUiTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

        add_executable(AiCoreWorkbenchTests
            tests/tst_AiWorkbenchUi.cpp
            tests/AiTestFixtures.h
            tests/AiTestFixtures.cpp
            app/AiStandaloneHostBridge.h
            app/AiStandaloneHostBridge.cpp
            app/AiWorkspaceExplorer.h
            app/AiWorkspaceExplorer.cpp
            app/AiFirstRunWizard.h
            app/AiFirstRunWizard.cpp
            app/AiStandaloneQualityMonitor.h
            app/AiStandaloneQualityMonitor.cpp
            app/AiStandaloneQualityWidget.h
            app/AiStandaloneQualityWidget.cpp
            app/AiStandaloneMainWindow.h
            app/AiStandaloneMainWindow.cpp
        )
        target_include_directories(AiCoreWorkbenchTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app")
        target_link_libraries(AiCoreWorkbenchTests PRIVATE AiCore::Core AiCore::Ui Qt6::Test Qt6::Widgets Qt6::Xml Qt6::Sql Qt6::Network Qt6::Pdf)
        target_compile_definitions(AiCoreWorkbenchTests PRIVATE AICORE_HAS_UI=1)
        if(MSVC)
            target_compile_options(AiCoreWorkbenchTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
        endif()
        add_test(NAME AiCoreWorkbenchTests COMMAND AiCoreWorkbenchTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    endif()

    add_executable(AiCoreSdkTests
        tests/tst_AiSdkIsolation.cpp
    )
    target_link_libraries(AiCoreSdkTests PRIVATE AiCore::Core Qt6::Test Qt6::Sql Qt6::Network Qt6::Gui)
    target_compile_definitions(AiCoreSdkTests PRIVATE AICORE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    if(AICORE_BUILD_UI)
        target_link_libraries(AiCoreSdkTests PRIVATE AiCore::Ui Qt6::Widgets)
        target_compile_definitions(AiCoreSdkTests PRIVATE AICORE_HAS_UI=1)
    endif()
    if(MSVC)
        target_compile_options(AiCoreSdkTests PRIVATE /Zc:__cplusplus /utf-8 /bigobj)
    endif()
    add_test(NAME AiCoreSdkTests COMMAND AiCoreSdkTests -v1 -o -,txt WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

    # Tests never read or change the settings of the person who runs them.
    get_property(_test_tgts DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    list(FILTER _test_tgts INCLUDE REGEX "^AiCore.*Tests$")
    foreach(_test_tgt IN LISTS _test_tgts)
        target_sources(${_test_tgt} PRIVATE tests/AiTestIsolation.cpp)
        if(WIN32)
            target_link_libraries(${_test_tgt} PRIVATE advapi32)
        endif()
    endforeach()
endif()

# =============================================================================
# SDK Install, MSVC Release PDBs & CMake Package Config Export
# =============================================================================
if(MSVC)
    foreach(_sdk_tgt IN ITEMS AiCore AiCoreUi)
        if(TARGET ${_sdk_tgt})
            target_compile_options(${_sdk_tgt} PRIVATE $<$<CONFIG:Release>:/Zi /FS>)
            target_link_options(${_sdk_tgt} PRIVATE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF>)
        endif()
    endforeach()
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set_target_properties(AiCore PROPERTIES EXPORT_NAME Core)
set(_AICORE_INSTALL_TARGETS AiCore)
set(_AICORE_CONFIG_HAS_UI OFF)
if(TARGET AiCoreUi)
    set_target_properties(AiCoreUi PROPERTIES EXPORT_NAME Ui)
    list(APPEND _AICORE_INSTALL_TARGETS AiCoreUi)
    set(_AICORE_CONFIG_HAS_UI ON)
endif()

install(TARGETS ${_AICORE_INSTALL_TARGETS}
    EXPORT AiCoreTargets
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
)

if(MSVC AND AICORE_BUILD_SHARED)
    foreach(_sdk_tgt IN ITEMS ${_AICORE_INSTALL_TARGETS})
        install(FILES "$<TARGET_PDB_FILE:${_sdk_tgt}>"
            DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            OPTIONAL
        )
    endforeach()
endif()

foreach(_hdr IN LISTS AICORE_CORE_HEADERS)
    set(_hdr_abs "${CMAKE_CURRENT_SOURCE_DIR}/${_hdr}")
    cmake_path(RELATIVE_PATH _hdr_abs BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/src/core" OUTPUT_VARIABLE _rel_hdr)
    cmake_path(GET _rel_hdr PARENT_PATH _rel_dir)
    install(FILES "${_hdr_abs}"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/AiCore/${_rel_dir}"
    )
endforeach()

if(TARGET AiCoreUi)
    foreach(_hdr IN LISTS AICORE_UI_HEADERS)
        set(_hdr_abs "${CMAKE_CURRENT_SOURCE_DIR}/${_hdr}")
        cmake_path(RELATIVE_PATH _hdr_abs BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/src/ui" OUTPUT_VARIABLE _rel_hdr)
        cmake_path(GET _rel_hdr PARENT_PATH _rel_dir)
        install(FILES "${_hdr_abs}"
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/AiCoreUi/${_rel_dir}"
        )
    endforeach()
endif()

install(EXPORT AiCoreTargets
    FILE AiCoreTargets.cmake
    NAMESPACE AiCore::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/AiCore"
)

set(_AICORE_CONFIG_UI_DEP "")
if(_AICORE_CONFIG_HAS_UI)
    set(_AICORE_CONFIG_UI_DEP "find_dependency(Qt6 REQUIRED COMPONENTS Widgets)\n")
endif()

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/cmake")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/cmake/AiCoreConfig.cmake"
"include(CMakeFindDependencyMacro)
find_dependency(Qt6 REQUIRED COMPONENTS Core Gui Network Sql Xml Pdf)
${_AICORE_CONFIG_UI_DEP}include(\"\${CMAKE_CURRENT_LIST_DIR}/AiCoreTargets.cmake\")
")

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/cmake/AiCoreConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/cmake/AiCoreConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/cmake/AiCoreConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/AiCore"
)
