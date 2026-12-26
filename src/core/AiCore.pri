# =============================================================================
# AiCore Core Library Source & Dependency Definition (embeddable .pri)
# Zero dependency on QtWidgets or any host application database/types.
# =============================================================================

QT += core gui network sql xml pdf
QT -= widgets

DEFINES += AICORE_LIBRARY

INCLUDEPATH += $$PWD

HEADERS += \
    $$PWD/AiCore_global.h \
    $$PWD/AiCoreSdk.h \
    $$PWD/AiHostBridge.h \
    $$PWD/AiHostRevisionCoordinator.h \
    $$PWD/AiAgentService.h \
    $$PWD/AiArchiveIndex.h \
    $$PWD/AiBimEngine.h \
    $$PWD/AiBridgeServer.h \
    $$PWD/AiCadOfficeEngine.h \
    $$PWD/AiChangeRegisterService.h \
    $$PWD/AiCliSubscriptionBackend.h \
    $$PWD/AiContextCompactor.h \
    $$PWD/AiCronSchedule.h \
    $$PWD/AiDeliverableEngine.h \
    $$PWD/AiDomainGuide.h \
    $$PWD/AiDwgEngine.h \
    $$PWD/AiEngineeringTools.h \
    $$PWD/AiEvalBenchmark.h \
    $$PWD/AiEvalEngine.h \
    $$PWD/AiEvalStore.h \
    $$PWD/AiExcelProEngine.h \
    $$PWD/AiFileBoundaryPolicy.h \
    $$PWD/artifacts/AiDraftTransaction.h \
    $$PWD/artifacts/AiWorkspaceOverlay.h \
    $$PWD/AiLlmClient.h \
    $$PWD/contracts/AiContractValidator.h \
    $$PWD/contracts/AiCoreContracts.h \
    $$PWD/documents/AiNativeOfficeRenderer.h \
    $$PWD/documents/AiOoxmlPackage.h \
    $$PWD/documents/AiOfficeConversionAdapter.h \
    $$PWD/documents/AiVolumeReleaseAssembler.h \
    $$PWD/documents/AiExcelFormulaEvaluator.h \
    $$PWD/documents/AiExcelWorkbookModel.h \
    $$PWD/documents/AiPdfDocumentReader.h \
    $$PWD/documents/AiPdfVectorExtractor.h \
    $$PWD/documents/AiPdfVisualDiffEngine.h \
    $$PWD/documents/AiRasterToCadVectorizer.h \
    $$PWD/documents/AiWordDocumentModel.h \
    $$PWD/documents/AiWordDiffRedlineEngine.h \
    $$PWD/documents/AiWordEditEngine.h \
    $$PWD/documents/AiWordPackageMerger.h \
    $$PWD/documents/AiWordReviewEngine.h \
    $$PWD/documents/AiWordSchemaAndIds.h \
    $$PWD/documents/AiWordStructureEditor.h \
    $$PWD/documents/AiWordTemplateGenerator.h \
    $$PWD/documents/AiWordVisualPreviewEngine.h \
    $$PWD/engineering/AiBcfIssueExporter.h \
    $$PWD/engineering/AiCalcRegistry.h \
    $$PWD/engineering/AiEngineeringSolver.h \
    $$PWD/engineering/AiCrossSourceLinker.h \
    $$PWD/engineering/AiIfc2dSlicer.h \
    $$PWD/engineering/AiIfc3dSceneRenderer.h \
    $$PWD/engineering/AiIfcBuilder.h \
    $$PWD/engineering/AiIfcGeometryProvider.h \
    $$PWD/engineering/AiIfcModelIndex.h \
    $$PWD/engineering/AiMaterialCatalog.h \
    $$PWD/engineering/AiParametric3dEngine.h \
    $$PWD/engineering/AiStepExchange.h \
    $$PWD/engineering/AiIfcRevisionDiffer.h \
    $$PWD/engineering/AiIncrementalDisciplineRegister.h \
    $$PWD/engineering/AiMepGraphCalcVerifier.h \
    $$PWD/engineering/AiMepGraphExtractor.h \
    $$PWD/engineering/AiSpatialClashEngine.h \
    $$PWD/intl/AiComplexScriptEngine.h \
    $$PWD/intl/AiDrawingProfile.h \
    $$PWD/intl/AiLocalizationCatalog.h \
    $$PWD/intl/AiPilotProfileKit.h \
    $$PWD/intl/AiProfileSdkKit.h \
    $$PWD/intl/AiProfileSeparationGuard.h \
    $$PWD/intl/AiRegionalRuleProvider.h \
    $$PWD/intl/AiStandardsPackManager.h \
    $$PWD/intl/AiSymbolTemplateCatalog.h \
    $$PWD/intl/AiUnitCatalog.h \
    $$PWD/runtime/AiAgentRunner.h \
    $$PWD/runtime/AiContextBudgetManager.h \
    $$PWD/runtime/AiDependencyPlan.h \
    $$PWD/runtime/AiEditSelfVerificationGate.h \
    $$PWD/runtime/AiModelTransport.h \
    $$PWD/runtime/AiMultiTurnEvalBank.h \
    $$PWD/runtime/AiParallelReadScheduler.h \
    $$PWD/runtime/AiPlanStagingService.h \
    $$PWD/runtime/AiProjectKnowledgeIndex.h \
    $$PWD/runtime/AiRunCheckpointStore.h \
    $$PWD/runtime/AiRunContext.h \
    $$PWD/runtime/AiSpecialistDelegator.h \
    $$PWD/runtime/AiToolCatalog.h \
    $$PWD/security/AiChannelAuthzGuard.h \
    $$PWD/security/AiClassifiedStorageManager.h \
    $$PWD/security/AiDataResidencyAndNerEvaluator.h \
    $$PWD/security/AiHostDbBoundaryGuard.h \
    $$PWD/security/AiOutboundEgressGate.h \
    $$PWD/security/AiPortableSecretAndSiemAdapter.h \
    $$PWD/security/AiProviderQualificationController.h \
    $$PWD/security/AiScopedDlpReleaseVault.h \
    $$PWD/security/AiSecurityAuditCenter.h \
    $$PWD/security/AiSecurityDecisionJournal.h \
    $$PWD/security/AiUnifiedPolicyEngine.h \
    $$PWD/security/AiVisionPrivacyGate.h \
    $$PWD/twin/AiBuildingIr.h \
    $$PWD/twin/AiLayout2dEngine.h \
    $$PWD/twin/AiTwinDomainPack.h \
    $$PWD/twin/AiTwinDwgProjector.h \
    $$PWD/twin/AiTwinDwgExtractor.h \
    $$PWD/twin/AiProjectTwinSync.h \
    $$PWD/AiOoxmlArchive.h \
    $$PWD/AiPackageSnapshot.h \
    $$PWD/AiPrivacyShield.h \
    $$PWD/AiReconciliationEngine.h \
    $$PWD/AiSchedulerManager.h \
    $$PWD/AiSessionStore.h \
    $$PWD/AiToolAccessPolicy.h \
    $$PWD/AiToolCancellation.h \
    $$PWD/AiWebTools.h \
    $$PWD/AiWindowsOcr.h \
    $$PWD/AiWordProEngine.h

SOURCES += \
    $$PWD/AiCoreSdk.cpp \
    $$PWD/AiHostBridge.cpp \
    $$PWD/AiHostRevisionCoordinator.cpp \
    $$PWD/AiAgentService.cpp \
    $$PWD/AiAgentToolSchemas.cpp \
    $$PWD/AiArchiveIndex.cpp \
    $$PWD/AiBimEngine.cpp \
    $$PWD/AiBridgeServer.cpp \
    $$PWD/AiCadOfficeEngine.cpp \
    $$PWD/AiCadOfficePdfBooklet.cpp \
    $$PWD/AiChangeRegisterService.cpp \
    $$PWD/AiCliSubscriptionBackend.cpp \
    $$PWD/AiContextCompactor.cpp \
    $$PWD/AiCronSchedule.cpp \
    $$PWD/AiDeliverableEngine.cpp \
    $$PWD/AiDomainGuide.cpp \
    $$PWD/AiDwgEngine.cpp \
    $$PWD/AiEngineeringTools.cpp \
    $$PWD/AiEvalBenchmark.cpp \
    $$PWD/AiEvalEngine.cpp \
    $$PWD/AiEvalStore.cpp \
    $$PWD/AiExcelProEngine.cpp \
    $$PWD/AiFileBoundaryPolicy.cpp \
    $$PWD/artifacts/AiDraftTransaction.cpp \
    $$PWD/artifacts/AiWorkspaceOverlay.cpp \
    $$PWD/AiLlmClient.cpp \
    $$PWD/contracts/AiContractValidator.cpp \
    $$PWD/contracts/AiCoreContracts.cpp \
    $$PWD/documents/AiNativeOfficeRenderer.cpp \
    $$PWD/documents/AiOoxmlPackage.cpp \
    $$PWD/documents/AiOfficeConversionAdapter.cpp \
    $$PWD/documents/AiVolumeReleaseAssembler.cpp \
    $$PWD/documents/AiExcelFormulaEvaluator.cpp \
    $$PWD/documents/AiExcelWorkbookModel.cpp \
    $$PWD/documents/AiPdfDocumentReader.cpp \
    $$PWD/documents/AiPdfVectorExtractor.cpp \
    $$PWD/documents/AiPdfVisualDiffEngine.cpp \
    $$PWD/documents/AiRasterToCadVectorizer.cpp \
    $$PWD/documents/AiWordDocumentModel.cpp \
    $$PWD/documents/AiWordDiffRedlineEngine.cpp \
    $$PWD/documents/AiWordEditEngine.cpp \
    $$PWD/documents/AiWordPackageMerger.cpp \
    $$PWD/documents/AiWordReviewEngine.cpp \
    $$PWD/documents/AiWordSchemaAndIds.cpp \
    $$PWD/documents/AiWordStructureEditor.cpp \
    $$PWD/documents/AiWordTemplateGenerator.cpp \
    $$PWD/documents/AiWordVisualPreviewEngine.cpp \
    $$PWD/engineering/AiBcfIssueExporter.cpp \
    $$PWD/engineering/AiCalcRegistry.cpp \
    $$PWD/engineering/AiEngineeringSolver.cpp \
    $$PWD/engineering/AiCrossSourceLinker.cpp \
    $$PWD/engineering/AiIfc2dSlicer.cpp \
    $$PWD/engineering/AiIfc3dSceneRenderer.cpp \
    $$PWD/engineering/AiIfcBuilder.cpp \
    $$PWD/engineering/AiIfcGeometryProvider.cpp \
    $$PWD/engineering/AiIfcModelIndex.cpp \
    $$PWD/engineering/AiMaterialCatalog.cpp \
    $$PWD/engineering/AiParametric3dEngine.cpp \
    $$PWD/engineering/AiStepExchange.cpp \
    $$PWD/engineering/AiIfcRevisionDiffer.cpp \
    $$PWD/engineering/AiIncrementalDisciplineRegister.cpp \
    $$PWD/engineering/AiMepGraphCalcVerifier.cpp \
    $$PWD/engineering/AiMepGraphExtractor.cpp \
    $$PWD/engineering/AiSpatialClashEngine.cpp \
    $$PWD/intl/AiComplexScriptEngine.cpp \
    $$PWD/intl/AiDrawingProfile.cpp \
    $$PWD/intl/AiLocalizationCatalog.cpp \
    $$PWD/intl/AiPilotProfileKit.cpp \
    $$PWD/intl/AiProfileSdkKit.cpp \
    $$PWD/intl/AiProfileSeparationGuard.cpp \
    $$PWD/intl/AiRegionalRuleProvider.cpp \
    $$PWD/intl/AiStandardsPackManager.cpp \
    $$PWD/intl/AiSymbolTemplateCatalog.cpp \
    $$PWD/intl/AiUnitCatalog.cpp \
    $$PWD/runtime/AiAgentRunner.cpp \
    $$PWD/runtime/AiContextBudgetManager.cpp \
    $$PWD/runtime/AiDependencyPlan.cpp \
    $$PWD/runtime/AiEditSelfVerificationGate.cpp \
    $$PWD/runtime/AiModelTransport.cpp \
    $$PWD/runtime/AiMultiTurnEvalBank.cpp \
    $$PWD/runtime/AiParallelReadScheduler.cpp \
    $$PWD/runtime/AiPlanStagingService.cpp \
    $$PWD/runtime/AiProjectKnowledgeIndex.cpp \
    $$PWD/runtime/AiRunCheckpointStore.cpp \
    $$PWD/runtime/AiRunContext.cpp \
    $$PWD/runtime/AiSpecialistDelegator.cpp \
    $$PWD/runtime/AiToolCatalog.cpp \
    $$PWD/security/AiChannelAuthzGuard.cpp \
    $$PWD/security/AiClassifiedStorageManager.cpp \
    $$PWD/security/AiDataResidencyAndNerEvaluator.cpp \
    $$PWD/security/AiHostDbBoundaryGuard.cpp \
    $$PWD/security/AiOutboundEgressGate.cpp \
    $$PWD/security/AiPortableSecretAndSiemAdapter.cpp \
    $$PWD/security/AiProviderQualificationController.cpp \
    $$PWD/security/AiScopedDlpReleaseVault.cpp \
    $$PWD/security/AiSecurityAuditCenter.cpp \
    $$PWD/security/AiSecurityDecisionJournal.cpp \
    $$PWD/security/AiUnifiedPolicyEngine.cpp \
    $$PWD/security/AiVisionPrivacyGate.cpp \
    $$PWD/twin/AiBuildingIr.cpp \
    $$PWD/twin/AiLayout2dEngine.cpp \
    $$PWD/twin/AiTwinDomainPack.cpp \
    $$PWD/twin/AiTwinDwgProjector.cpp \
    $$PWD/twin/AiTwinDwgExtractor.cpp \
    $$PWD/twin/AiProjectTwinSync.cpp \
    $$PWD/AiOoxmlArchive.cpp \
    $$PWD/AiPackageSnapshot.cpp \
    $$PWD/AiPrivacyShield.cpp \
    $$PWD/AiReconciliationEngine.cpp \
    $$PWD/AiSchedulerManager.cpp \
    $$PWD/AiSessionStore.cpp \
    $$PWD/AiToolAccessPolicy.cpp \
    $$PWD/AiToolCancellation.cpp \
    $$PWD/AiWebTools.cpp \
    $$PWD/AiWindowsOcr.cpp \
    $$PWD/AiWordProEngine.cpp

win32 {
    LIBS += -luser32 -lwinhttp -lcrypt32 -lole32 -loleaut32 -lruntimeobject
    msvc {
        LIBS += -ldelayimp
        CONFIG(debug, debug|release) {
            QMAKE_LFLAGS += /DELAYLOAD:Qt6Pdfd.dll
        } else {
            QMAKE_LFLAGS += /DELAYLOAD:Qt6Pdf.dll
        }
    }
}
