# Windows PowerShell 5.1+ / VS 2022 x64. Runs entirely from this checkout.
[CmdletBinding()]
param(
    [ValidateSet('All', 'Desktop', 'Headless', 'Cad')]
    [string]$Mode = 'All',
    [string]$QtRoot = 'C:\Qt\6.10.1\msvc2022_64',
    [string]$PackageSource,
    [string]$MSBuildPath,
    [string]$SummaryPath,
    [string]$CMakeGenerator = '',
    [switch]$CleanBuild
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$logs = Join-Path $root 'artifacts\verify'
if (-not $SummaryPath) {
    $SummaryPath = Join-Path $logs 'summary.json'
}
$oldEnv = @{}
foreach ($key in 'PATH','QT_PLUGIN_PATH','QT_QPA_PLATFORM','QT_QPA_FONTDIR','QT_ASSUME_STDERR_HAS_CONSOLE','AICORE_DWG_CORE','AICORE_VERIFY_DWG_DIR','AICORE_REQUIRE_DWG_FIXTURES','AICORE_TEST_FIXTURES_DIR','AICORE_CONTRACTS_DIR') {
    $oldEnv[$key] = [Environment]::GetEnvironmentVariable($key)
}

$runTimer = [System.Diagnostics.Stopwatch]::StartNew()
$startedAtUtc = [DateTime]::UtcNow.ToString('o')
$stepsList = New-Object 'System.Collections.Generic.List[object]'
$errorsList = New-Object 'System.Collections.Generic.List[string]'
$runOk = $false

$totals = [ordered]@{
    cad_groups_passed = 0
    qtest_passed = 0
    qtest_failed = 0
    qtest_skipped = 0
    qtest_blacklisted = 0
    mandatory_checked = 0
    mandatory_missing = 0
}

$versions = [ordered]@{
    git_commit = ''
    git_short = ''
    git_branch = ''
    git_dirty = $false
    os = [Environment]::OSVersion.VersionString
    powershell = $PSVersionTable.PSVersion.ToString()
    dotnet = ''
    cad_tfm = ''
    msbuild = ''
    cmake = ''
    qt_root = $QtRoot
    qt_version = ''
}

function Get-SafeCommandLine {
    param([string]$Program, [string[]]$Arguments)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $out = & $Program @Arguments 2>$null
        if ($LASTEXITCODE -eq 0 -and $out) {
            return (($out | Out-String).Trim())
        }
    } catch {
    } finally {
        $ErrorActionPreference = $prev
    }
    return ''
}

function Collect-ToolchainVersions {
    $versions.git_commit = Get-SafeCommandLine 'git' @('rev-parse', 'HEAD')
    $versions.git_short = Get-SafeCommandLine 'git' @('rev-parse', '--short', 'HEAD')
    $versions.git_branch = Get-SafeCommandLine 'git' @('rev-parse', '--abbrev-ref', 'HEAD')
    $st = Get-SafeCommandLine 'git' @('status', '--short')
    $versions.git_dirty = (-not [string]::IsNullOrWhiteSpace($st))

    $cmVerRaw = Get-SafeCommandLine 'cmake' @('--version')
    if ($cmVerRaw) {
        $firstLine = ($cmVerRaw -split "`r?`n")[0].Trim()
        $versions.cmake = $firstLine
    }
    if ($script:ResolvedDotNetExe -and (Test-Path -LiteralPath $script:ResolvedDotNetExe)) {
        $dnVer = Get-SafeCommandLine $script:ResolvedDotNetExe @('--version')
        if ($dnVer) {
            $versions.dotnet = $dnVer
        }
    }
    if ($MSBuildPath -and (Test-Path -LiteralPath $MSBuildPath)) {
        $msvRaw = Get-SafeCommandLine $MSBuildPath @('-version', '-nologo')
        if ($msvRaw) {
            $versions.msbuild = (($msvRaw -split "`r?`n")[0]).Trim()
        }
    }
    $qmakePath = Join-Path $QtRoot 'bin\qmake.exe'
    if (Test-Path -LiteralPath $qmakePath) {
        $qtVer = Get-SafeCommandLine $qmakePath @('-query', 'QT_VERSION')
        if ($qtVer) {
            $versions.qt_version = $qtVer
        }
    }
}

function Add-VerifyStep {
    param(
        [string]$Name,
        [bool]$Ok,
        [double]$DurationSec,
        [int]$Passed = 0,
        [int]$Failed = 0,
        [int]$Skipped = 0,
        [int]$Blacklisted = 0,
        [string]$LogPath = '',
        [string]$ErrorMessage = ''
    )
    $stepObj = [ordered]@{
        name = $Name
        ok = $Ok
        duration_sec = [Math]::Round($DurationSec, 3)
        passed = $Passed
        failed = $Failed
        skipped = $Skipped
        blacklisted = $Blacklisted
        log_path = $LogPath
        error = $ErrorMessage
    }
    $stepsList.Add($stepObj) | Out-Null
}

function Invoke-TimedStep {
    param(
        [string]$StepName,
        [string]$LogPath,
        [scriptblock]$Action
    )
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    try {
        & $Action
        $sw.Stop()
        Add-VerifyStep -Name $StepName -Ok $true -DurationSec $sw.Elapsed.TotalSeconds -LogPath $LogPath
    } catch {
        $sw.Stop()
        $msg = $_.Exception.Message
        Add-VerifyStep -Name $StepName -Ok $false -DurationSec $sw.Elapsed.TotalSeconds -LogPath $LogPath -ErrorMessage $msg
        $errorsList.Add("${StepName}: $msg") | Out-Null
        throw
    }
}

function Invoke-AiCoreCheck {
    param([string]$Program, [string[]]$Arguments)
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}

function Parse-QTestLog {
    param([string]$LogPath)
    $res = [ordered]@{
        passed = 0
        failed = 0
        skipped = 0
        blacklisted = 0
        duration_ms = 0
        passed_slots = New-Object 'System.Collections.Generic.HashSet[string]'
        has_totals = $false
        has_fail_lines = $false
        has_skip_lines = $false
    }
    if (!(Test-Path -LiteralPath $LogPath)) {
        return $res
    }
    $lines = Get-Content -LiteralPath $LogPath -Encoding UTF8
    foreach ($line in $lines) {
        if ($line -match '^PASS\s+:\s+[^:]+::([A-Za-z0-9_]+)\(') {
            [void]$res.passed_slots.Add($Matches[1])
        }
        if ($line -match '^(FAIL!|BFAIL|XFAIL)\s*:') {
            $res.has_fail_lines = $true
        }
        if ($line -match '^SKIP\s*:') {
            $res.has_skip_lines = $true
        }
        if ($line -match '^Totals:\s+(\d+)\s+passed,\s+(\d+)\s+failed,\s+(\d+)\s+skipped,\s+(\d+)\s+blacklisted,\s+(\d+)ms') {
            $res.has_totals = $true
            $res.passed = [int]$Matches[1]
            $res.failed = [int]$Matches[2]
            $res.skipped = [int]$Matches[3]
            $res.blacklisted = [int]$Matches[4]
            $res.duration_ms = [int]$Matches[5]
        }
    }
    return $res
}

function Run-MandatoryQTest {
    param(
        [string]$StepName,
        [string]$Executable,
        [string]$LogPath,
        [string[]]$RequiredSlots
    )
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $execErr = ''
    try {
        try {
            Invoke-AiCoreCheck $Executable @('-o', "$LogPath,txt")
        } finally {
            if (Test-Path -LiteralPath $LogPath) { Get-Content -LiteralPath $LogPath -Encoding UTF8 }
        }

        $parsed = Parse-QTestLog -LogPath $LogPath
        $totals.qtest_passed += $parsed.passed
        $totals.qtest_failed += $parsed.failed
        $totals.qtest_skipped += $parsed.skipped
        $totals.qtest_blacklisted += $parsed.blacklisted

        if (-not $parsed.has_totals) {
            throw "Missing QTest Totals summary in $LogPath"
        }
        if ($parsed.failed -gt 0 -or $parsed.has_fail_lines) {
            throw "QTest failures detected in $LogPath ($($parsed.failed) failed)"
        }
        if ($parsed.skipped -gt 0 -or $parsed.has_skip_lines) {
            throw "Skipped QTest cases detected in $LogPath ($($parsed.skipped) skipped)"
        }

        $missing = New-Object 'System.Collections.Generic.List[string]'
        foreach ($slot in $RequiredSlots) {
            $totals.mandatory_checked += 1
            if (-not $parsed.passed_slots.Contains($slot)) {
                $missing.Add($slot) | Out-Null
                $totals.mandatory_missing += 1
            }
        }
        if ($missing.Count -gt 0) {
            throw "Missing mandatory QTest case(s) in ${StepName}: $($missing -join ', ')"
        }

        $sw.Stop()
        Add-VerifyStep -Name $StepName -Ok $true -DurationSec $sw.Elapsed.TotalSeconds `
            -Passed $parsed.passed -Failed $parsed.failed -Skipped $parsed.skipped `
            -Blacklisted $parsed.blacklisted -LogPath $LogPath
    } catch {
        $sw.Stop()
        $execErr = $_.Exception.Message
        $parsedFail = Parse-QTestLog -LogPath $LogPath
        if ($parsedFail.has_totals -and $execErr -notmatch 'QTest failures detected|Skipped QTest cases|Missing mandatory') {
            $totals.qtest_passed += $parsedFail.passed
            $totals.qtest_failed += $parsedFail.failed
            $totals.qtest_skipped += $parsedFail.skipped
            $totals.qtest_blacklisted += $parsedFail.blacklisted
        }
        Add-VerifyStep -Name $StepName -Ok $false -DurationSec $sw.Elapsed.TotalSeconds `
            -Passed $parsedFail.passed -Failed $parsedFail.failed -Skipped $parsedFail.skipped `
            -Blacklisted $parsedFail.blacklisted -LogPath $LogPath -ErrorMessage $execErr
        $errorsList.Add("${StepName}: $execErr") | Out-Null
        throw
    }
}

function Test-AiCoreConfiguration {
    param([string]$BuildDir, [string]$Ui)
    $build = Join-Path $root $BuildDir
    $prefix = if ($Ui -eq 'ON') { 'desktop' } else { 'headless' }

    if ($CleanBuild -and (Test-Path -LiteralPath $build)) {
        Remove-Item -LiteralPath $build -Recurse -Force
    }

    Invoke-TimedStep -StepName "${prefix}_configure" -LogPath '' -Action {
        $cmakeArgs = @(
            '-S', $root, '-B', $build, '-G', $script:ResolvedCMakeGenerator, '-A', 'x64'
        )
        if ($script:ResolvedCMakeGenerator -like 'Visual Studio*') {
            $cmakeArgs += @('-T', 'host=x64')
        }
        $cmakeArgs += @(
            "-DCMAKE_PREFIX_PATH=$QtRoot", "-DAICORE_BUILD_UI=$Ui", "-DAICORE_BUILD_APP=$Ui",
            '-DAICORE_BUILD_TESTS=ON', '-DAICORE_BUILD_SHARED=ON'
        )
        Invoke-AiCoreCheck 'cmake' $cmakeArgs
    }

    Invoke-TimedStep -StepName "${prefix}_build" -LogPath '' -Action {
        Invoke-AiCoreCheck 'cmake' @('--build', $build, '--config', 'Release', '--parallel', '2')
    }

    $coreSlots = @(
        'testStandaloneIdentityAndUniversalTools',
        'testCustomHostBridgeAndToolProviderPlugin',
        'testWordProStandaloneRoundtrip',
        'testExcelProStandaloneRoundtrip',
        'testDwgCoreStandaloneRoundtrip',
        'testDwgOutputSafetyR01ToR03',
        'testDwgOutputSafetyMocksCancelAndAcadFallback',
        'testCompareDocumentVersionsR04ToR09AndR15',
        'testCrossDocumentAuditR10ToR13AndR16',
        'testIfcBimAndDeliverablesStandalone',
        'testEngineeringCalcNormsAndSqlGuard',
        'testArchiveIndexFts5Standalone',
        'testDlpPrivacyShieldStandalone',
        'testCronScheduleStandalone',
        'testLoopGuardAndNormalization',
        'testToolAccessPolicyMatrixAndR17',
        'testFileBoundaryPolicyAndOwnedCleanup',
        'testA07OoxmlDocxXlsxReadingAndSafety',
        'testA08LocalPilotProfileZeroOutboundAndRestore',
        'testB01DwgStructuredBlockInsertsContractAndPagination',
        'testB02ExcelFullSpecReaderFormulasAndTemplates',
        'testB03ProvableTwoWayReconciliationR14AndDeterminism',
        'testB04PackageSnapshotRevisionPairingAndStaleness',
        'testB05ChangeRegisterRecheckAndFormulaInjectionGuard',
        'testB06HeadlessCliCheckExitCodesOutputsAndCancel',
        'testC01HostBoundaryVersionConflictAndR18',
        'testC02EvalBenchmarkReproducibilityAndHoldoutSplit',
        'testC03PilotGateScoringAndStopCriteria',
        'testOff02WordUnifiedDocumentModelAndCompleteness',
        'testOff03StampFieldsCellSchemaAndIdAllocator',
        'testOff04WordRangeReplacementsAndAtomicBatch',
        'testOff05WordStructuralTableAndBlockEdits',
        'testOff06WordTrackChangesAndComments',
        'testOff07WordStructuralDiffAndRedlineDocx',
        'testOff08WordTemplateGeneratorAndComplexCoverage',
        'testOff09WordPartGraphMergeAndPackageTypes',
        'testOff10PdfPaginationCoordinatesAndOcrDedup',
        'testOff11OfficeConversionAdapterIsolationAndCancel',
        'testOff12WordVisualPreviewEngineAndShift',
        'testOff13ExcelWorkbookModelAndDependencyGraph',
        'testOff14ExcelLocalRecalculationAndTargetedEdits',
        'testOff15ReproducibleVolumeAssemblyAndIntegrityGate',
        'testF01PilotBaselineOfflineR12AndR10',
        'testF02UnifiedContractsLocatorsCoverageAndB05B06',
        'testF03RunContextIsolationChannelsAndWorkerThread',
        'testF04DraftTransactionDwgXlsxAndCrashRecovery',
        'testF05CppCSharpProtocolNegotiationAndRefClient',
        'testAg02CoreAgentRunnerAcrossCliEvalAndUi',
        'testAg03PerRunToolCatalogValidationAndLocalProviders',
        'testCad01BoundaryConflictAuditPurgeFlagsAndPreviewLayout',
        'testCadx01Universal2dQualityInvariants',
        'testBench01To03CadHardMultiviewSurgicalEditAndPresets',
        'testOrch03BenchHouseVerticalSliceEvalAndScoring',
        'testW1DeliveryCoreAndEvalTruthfulness',
        'testCodexCliUsageNormalizationAndCompactPrompt',
        'testCompactorPinsOriginalUserBriefAcrossRepeatedCompactions',
        'testDirtyKeyNormalizationAndEmptyOfficeRefusal'
    )
    if ($Ui -eq 'ON') {
        $coreSlots += 'testAiCoreUiWidgetsStandalone'
        $coreSlots += 'testB07ChangeRegisterUiWorkflowWithoutChat'
        $coreSlots += 'testOff12PlanReviewAsyncWordVisualDiff'
        $coreSlots += 'testAg02ChatSessionPaneSafeDetachOnClose'
        $coreSlots += 'testW1DeliveryClientTruthfulnessAcrossUiCoreEval'
        $coreSlots += 'testSoftLoopBreakerAndPlanModeTwinPackageStaging'
    }

    $log = Join-Path $logs "$BuildDir.txt"
    $program = Join-Path $build 'bin\Release\AiCoreTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_core" -Executable $program -LogPath $log -RequiredSlots $coreSlots

    $contractSlots = @(
        'testDocxAndXlsxGeneratorsAndDeterminism',
        'testSha256AndCadFixtureCopy',
        'testJsonContractAndR16Fixtures',
        'testToolAccessDescriptorTableCompleteness',
        'testFileBoundaryPathExtractionAndCanonicalChecks',
        'testOoxmlArchiveLimitsSecurityAndCancellation',
        'testLocalPilotProfileAndOutboundBoundary',
        'testVerifySummaryJsonContract',
        'testB01DwgInsertContractSchema',
        'testOff01OoxmlPackageGraphAndCorpusMatrix',
        'testF02ContractAdapterRoundtripAndR15R16',
        'testF05ContractCompatibilitySchemasAndLegacyFixtures',
        'testAg01RecordedTransportAndReplayScenarios',
        'testApp05OfficeChatToolsRedlineExcelPdfAndVolume',
        'testApp06DynamicSnapsF02RevisionXclipAndEllipticIntervals',
        'testW1DeliveryFileBoundaryInputDirAndStylePaths'
    )
    $contractLog = Join-Path $logs "${BuildDir}_contracts.txt"
    $contractProgram = Join-Path $build 'bin\Release\AiCoreContractTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_contract" -Executable $contractProgram -LogPath $contractLog -RequiredSlots $contractSlots

    $agentSlots = @(
        'testAg04MeasuredSchemaBudgetAndLosslessCompaction',
        'testAg05CorePlanModePartialApproveR18AndQuickEditReapproval',
        'testAg06UnifiedRunnerSchedulerCheckpointsAndSessionMigration',
        'testAg07DependencyPlanSelectiveReplanAndAbabLoopBreaker',
        'testAg08BoundedParallelReadsWriterSerializationAndDeterministicOrder',
        'testAg09VersionedProjectKnowledgeIsolationRollbackAndFts5Metrics',
        'testAg10EditSelfVerificationGateDocxAndDwg',
        'testAg11SpecialistDelegationIsolationDepthLimitAndComparison',
        'testAg12MultiTurnEvalBankScoringAndModelComparison',
        'testApp02CoreRunnerTelemetryParallelReadsPlanReplanAndSpecialists',
        'testApp03SchedulerCheckpointRecoveryAndPlanStagingVerification',
        'testOrch02ProjectTeamGipOrchestratorIsolationAndAssembly'
    )
    $agentLog = Join-Path $logs "${BuildDir}_agent.txt"
    $agentProgram = Join-Path $build 'bin\Release\AiCoreAgentTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_agent" -Executable $agentProgram -LogPath $agentLog -RequiredSlots $agentSlots

    $securitySlots = @(
        'testSec01UnifiedPolicyMatrixConflictAndLinkFormulaGuards',
        'testSec02UnifiedOutboundEgressGateAndMockSinkZeroLeak',
        'testSec03ScopedDlpThreeStageUrlNestedAndControlledRelease',
        'testSec04ClassifiedSessionStorageResumableMigrationAndTtl',
        'testSec05BridgeSchedulerBackgroundAuthzAndUntrustedClientIsolation',
        'testSec06HostBridgeDbBoundaryParameterizedCapsAndSqlDefaultOff',
        'testSec07VisionRedactionRotationsMetadataThumbnailsAndFailClosed',
        'testSec08TamperEvidentDecisionJournalRotationDedupAndMandatorySink',
        'testSec09DataResidencyZonesLanguageDecouplingAndNerCorpusMetrics',
        'testSec10ProviderQualificationAdminGateRiskMatrixAndMidSessionRevocation',
        'testSec11SecondOsPortabilityDrillsFallbackAndSiemIntegration',
        'testApp01SecurityAuditCenterLiveDlpMappingsMarkdownAndSiemExport',
        'testApp04ClassifiedSessionStoreDpapiMigrationAndTtlPurge'
    )
    $securityLog = Join-Path $logs "${BuildDir}_security.txt"
    $securityProgram = Join-Path $build 'bin\Release\AiCoreSecurityTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_security" -Executable $securityProgram -LogPath $securityLog -RequiredSlots $securitySlots

    $intlSlots = @(
        'testInt01UnitCatalogParityAmbiguityTemperaturesAndFractionalFeet',
        'testInt02StandardsPackSchemaValidationSnapshotsAndNoExec',
        'testInt03LanguageStandardsNormSourcesAndSec01ChannelIsolation',
        'testInt04GostSpdsProfileAliasesDwgAndDocxOrgSwitching',
        'testInt05LocalizationQtCsharpCodesBilingualRoutingNumbersAndOcr',
        'testInt06NeutralRulesPluggableRussianProviderAndProfileIsolation',
        'testInt07SymbolTemplateProviderRoleSwapImportValidationAndNoSilentFallback',
        'testInt08TwoInternalProfilesDeliverableSetAndNonCertificationManifest',
        'testInt09ComplexScriptsBidiCjkLegacyEncodingsFontFallbackAndDocxRoundtrip',
        'testInt10ProfileSdkScaffoldConflictDiffRollbackAndReproducibility',
        'testGlob01To05LayeredPromptToolFilteringHostContractAndIsoAsmeBridge',
        'testCadx03ParametricSymbolCatalogGostIsoAsmeAndDwgBridge'
    )
    $intlLog = Join-Path $logs "${BuildDir}_intl.txt"
    $intlProgram = Join-Path $build 'bin\Release\AiCoreIntlTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_intl" -Executable $intlProgram -LogPath $intlLog -RequiredSlots $intlSlots

    $engSlots = @(
        'testEng01SyntheticIfc2x3Ifc4ParitySchemaGuardAndDefects',
        'testEng02IfcModelIndexTransformsCyclesCancellationAndResourceMetrics',
        'testEng03IfcRevisionDiffRenumberingMoveDuplicatesAndDualAddresses',
        'testEng04IfcGeometryExtrusionOpeningCutMappedReuseAndUnsupportedGuard',
        'testEng05CalcRegistryUnifiedProfilesProvenanceAndIncompleteInputGuard',
        'testEng06CrossSourceReconciliationProvenanceXrefDedupAndStaleCheck',
        'testEng07SpatialClash3DVsSeparatedZTouchUnknownElevationAndCoordMismatch',
        'testEng08MepGraphExtractionCrossingGuardDoubleLineAndLengthBreakdown',
        'testEng09MepGraphCalcVerificationToleranceNormFreshnessAndProtocol',
        'testEng10IncrementalRegisterMatchesFullRunAndPreservesRemarks',
        'testEng11InfoRequirementCheckerUnhandledRulesAndBcfZipRoundtrip',
        'testBim3d01IfcBuilderFromTwinAuditGeometryAndClashRoundtrip',
        'testBim3d02Ifc2dSlicingPlansSectionsFacadesToDwg',
        'testBim3d03Ifc3dHeadlessMultiViewVisionRenderer',
        'testBim3d04OptionalStepIgesCliAdapterMockAndMissingGuard',
        'testOrch01DeterministicCalculatorsThermalEomHydraulicAndPreliminaryStructural'
    )
    $engLog = Join-Path $logs "${BuildDir}_eng.txt"
    $engProgram = Join-Path $build 'bin\Release\AiCoreEngTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_eng" -Executable $engProgram -LogPath $engLog -RequiredSlots $engSlots

    $twinSlots = @(
        'testSync01LoadResolveAndValidatePilotExample',
        'testSync01ValidatorDefectsAllSixRules',
        'testSync01DoorSwingConflicts',
        'testSync02SemanticDiffAxisBShiftAndStaleArtifacts',
        'testSync02CheckProjectSyncAndCascadePlan',
        'testSync03And04SheetOverridesAndCompactDigest',
        'testSync05UniversalNonAecTwin',
        'testSync05CoreUniversalLayout2dEngine',
        'testSync05AecProjectorAndBuildDwgFromTwin',
        'testSync06ExtractTwinFromDwgAndCrossSheetSync',
        'testSync03ApplyPropagateChangesPreservesUserLayersAndTransactions',
        'testAgentServiceTwinToolsEndToEnd',
        'testCadx02Project2dElevationsAndSectionsFromTwin',
        'testPilotE2eHouse2fTwinDwgIfcRenderAuditAndSync',
        'testSync05MechAssemblyProjectorEskdIsoAsmeAndClearances'
    )
    $twinLog = Join-Path $logs "${BuildDir}_twin.txt"
    $twinProgram = Join-Path $build 'bin\Release\AiCoreTwinTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_twin" -Executable $twinProgram -LogPath $twinLog -RequiredSlots $twinSlots

    $w1OfficeSrc = Join-Path $root 'tests\tst_W1Office.cpp'
    if (Test-Path -LiteralPath $w1OfficeSrc) {
        $w1OfficeMatches = [regex]::Matches((Get-Content -LiteralPath $w1OfficeSrc -Raw -Encoding UTF8), '\bvoid\s+(test[A-Za-z0-9_]+)\s*\(\s*\)')
        $w1OfficeSlots = @($w1OfficeMatches | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
        if ($w1OfficeSlots.Count -eq 0) {
            throw "No QTest slots found in $w1OfficeSrc"
        }
        $w1OfficeLog = Join-Path $logs "${BuildDir}_w1_office.txt"
        $w1OfficeProgram = Join-Path $build 'bin\Release\AiCoreW1OfficeTests.exe'
        Run-MandatoryQTest -StepName "${prefix}_qtest_w1_office" -Executable $w1OfficeProgram -LogPath $w1OfficeLog -RequiredSlots $w1OfficeSlots
    }

    $llmTransportSrc = Join-Path $root 'tests\tst_AiLlmTransport.cpp'
    $llmTransportMatches = [regex]::Matches((Get-Content -LiteralPath $llmTransportSrc -Raw -Encoding UTF8), '\bvoid\s+(testS4[A-Za-z0-9_]+)\s*\(\s*\)')
    $llmTransportSlots = @($llmTransportMatches | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
    if ($llmTransportSlots.Count -eq 0) {
        throw "No QTest slots found in $llmTransportSrc"
    }
    $llmTransportLog = Join-Path $logs "${BuildDir}_llm_transport.txt"
    $llmTransportProgram = Join-Path $build 'bin\Release\AiCoreLlmTransportTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_llm_transport" -Executable $llmTransportProgram -LogPath $llmTransportLog -RequiredSlots $llmTransportSlots

    $pdfExcelSrc = Join-Path $root 'tests\tst_AiPdfExcelPro.cpp'
    $pdfExcelMatches = [regex]::Matches((Get-Content -LiteralPath $pdfExcelSrc -Raw -Encoding UTF8), '\bvoid\s+(test[A-Za-z0-9_]+)\s*\(\s*\)\s*;')
    $pdfExcelSlots = @($pdfExcelMatches | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
    if ($pdfExcelSlots.Count -eq 0) {
        throw "No QTest slots found in $pdfExcelSrc"
    }
    $pdfExcelLog = Join-Path $logs "${BuildDir}_pdf_excel.txt"
    $pdfExcelProgram = Join-Path $build 'bin\Release\AiCorePdfExcelTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_pdf_excel" -Executable $pdfExcelProgram -LogPath $pdfExcelLog -RequiredSlots $pdfExcelSlots

    $scanCadSrc = Join-Path $root 'tests\tst_AiScanAndPointCloud.cpp'
    $scanCadMatches = [regex]::Matches((Get-Content -LiteralPath $scanCadSrc -Raw -Encoding UTF8), '\bvoid\s+(test[A-Za-z0-9_]+)\s*\(\s*\)\s*;')
    $scanCadSlots = @($scanCadMatches | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
    if ($scanCadSlots.Count -eq 0) {
        throw "No QTest slots found in $scanCadSrc"
    }
    $scanCadLog = Join-Path $logs "${BuildDir}_scan_cad.txt"
    $scanCadProgram = Join-Path $build 'bin\Release\AiCoreScanCadTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_scan_cad" -Executable $scanCadProgram -LogPath $scanCadLog -RequiredSlots $scanCadSlots

    $v101Src = Join-Path $root 'tests\tst_AiStabilization101.cpp'
    $v101Text = Get-Content -LiteralPath $v101Src -Raw -Encoding UTF8
    if ($Ui -ne 'ON') {
        $v101Text = [regex]::Replace($v101Text, '(?s)#ifdef AICORE_HAS_UI.*?#endif', '')
    }
    $v101Matches = [regex]::Matches($v101Text, '\bvoid\s+(test[A-Za-z0-9_]+)\s*\(\s*\)\s*;')
    $v101Slots = @($v101Matches | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
    if ($v101Slots.Count -eq 0) {
        throw "No QTest slots found in $v101Src"
    }
    $v101Log = Join-Path $logs "${BuildDir}_v101.txt"
    $v101Program = Join-Path $build 'bin\Release\AiCoreV101Tests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_v101" -Executable $v101Program -LogPath $v101Log -RequiredSlots $v101Slots

    $sysSolversSrc = Join-Path $root 'tests\tst_AiSystemSolversAndSchematics.cpp'
    $sysSolversMatches = [regex]::Matches((Get-Content -LiteralPath $sysSolversSrc -Raw -Encoding UTF8), '\bvoid\s+(test[A-Za-z0-9_]+)\s*\(\s*\)\s*;')
    $sysSolversSlots = @($sysSolversMatches | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
    if ($sysSolversSlots.Count -eq 0) {
        throw "No QTest slots found in $sysSolversSrc"
    }
    $sysSolversLog = Join-Path $logs "${BuildDir}_system_solvers.txt"
    $sysSolversProgram = Join-Path $build 'bin\Release\AiCoreSystemSolversTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_system_solvers" -Executable $sysSolversProgram -LogPath $sysSolversLog -RequiredSlots $sysSolversSlots

    $projGraphSrc = Join-Path $root 'tests\tst_AiProjectGraphAndCi.cpp'
    $projGraphText = Get-Content -LiteralPath $projGraphSrc -Raw -Encoding UTF8
    if ($Ui -ne 'ON') {
        $projGraphText = [regex]::Replace($projGraphText, '(?s)#ifdef AICORE_HAS_UI.*?#endif', '')
    }
    $projGraphMatches = [regex]::Matches($projGraphText, '\bvoid\s+(test[A-Za-z0-9_]+)\s*\(\s*\)\s*;')
    $projGraphSlots = @($projGraphMatches | ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique)
    if ($projGraphSlots.Count -eq 0) {
        throw "No QTest slots found in $projGraphSrc"
    }
    $projGraphLog = Join-Path $logs "${BuildDir}_project_graph.txt"
    $projGraphProgram = Join-Path $build 'bin\Release\AiCoreProjectGraphTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_project_graph" -Executable $projGraphProgram -LogPath $projGraphLog -RequiredSlots $projGraphSlots

    $wave3Slots = @(
        'testW301BuildParityAndRepoListsValid',
        'testW301BuildParityDetectsMissingEntry',
        'testW301Wave3HarnessDwgCoreAndTempIsolation'
    )
    $wave3Log = Join-Path $logs "${BuildDir}_wave3.txt"
    $wave3Program = Join-Path $build 'bin\Release\AiCoreWave3Tests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_wave3" -Executable $wave3Program -LogPath $wave3Log -RequiredSlots $wave3Slots

    $sdkSlots = @(
        'testAbiVersionAndVerifyContract',
        'testSdkInitConfigIsolatedPathsAndValidation',
        'testDockWidgetPublicHeaderIsolation',
        'testRuntimeCapabilitiesProbe',
        'testHostRegistryDuplicateProviderAndValidation',
        'testHostScopeGuardLifecycleAndIoDrain',
        'testHostRegistryMultithreadedStress'
    )
    $sdkLog = Join-Path $logs "${BuildDir}_sdk.txt"
    $sdkProgram = Join-Path $build 'bin\Release\AiCoreSdkTests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_sdk" -Executable $sdkProgram -LogPath $sdkLog -RequiredSlots $sdkSlots

    $wave4Slots = @(
        'testS201RunnerVisionImagesCotRecoveryAndDeliveryReason',
        'testS202OverlayConsolidatedStagedChangesAndNoOpFilter',
        'testS203OrthogonalShowcaseSavingsAliasesAndLint',
        'testS203ExternalEdmsToolProviderAutoGroupNormalizationTypoAndGuide',
        'testS204NativeOfficeRendererDocxAndXlsxWithoutExternalEditors',
        'testS205WordIndustrialTableColumnsMergeImageAndOmml'
    )
    if ($Ui -eq 'ON') {
        $wave4Slots += 'testS201LiveChatDefaultCoreRunnerDelegateQuotaAndHonesty'
        $wave4Slots += 'testS202PlanStagingConsolidationLocalAndEdmsHostProvider'
        $wave4Slots += 'testS206PlanReviewVisualBeforeAfterTwinEdmsAndSchemaLint'
        $wave4Slots += 'testS206AutonomousTurnFileRollbackByteForByteAndModelContext'
    }
    $wave4Log = Join-Path $logs "${BuildDir}_wave4.txt"
    $wave4Program = Join-Path $build 'bin\Release\AiCoreWave4Tests.exe'
    Run-MandatoryQTest -StepName "${prefix}_qtest_wave4" -Executable $wave4Program -LogPath $wave4Log -RequiredSlots $wave4Slots

    $cliExe = Join-Path $build 'bin\Release\AiCoreCheck.exe'
    Invoke-TimedStep -StepName "${prefix}_cli_binary_check" -LogPath '' -Action {
        $totals.mandatory_checked += 1
        if (!(Test-Path -LiteralPath $cliExe)) {
            $totals.mandatory_missing += 1
            throw "AiCoreCheck.exe missing at $cliExe"
        }
    }

    if ($Ui -eq 'ON') {
        $uiSlots = @(
            'testCad03MergeTileSnapPointsViewportAndSpaceCoincidence',
            'testCad03FindNearestSnapPointSpaceFilterAndAmbiguousCandidates',
            'testCad03LegacyFiveSevenElementJsonF02ProvenanceAndTruncation',
            'testApp01SecurityAuditWidgetAndMarkdownReportUi',
            'testApp02ChatSessionPaneDefaultCoreRunnerAndTelemetryUi',
            'testApp03PlanReviewVerificationDraftRecoveryAndSchedulesUi',
            'testApp04KnowledgeBrowserFts5SearchHistoryAndRollbackUi',
            'testApp05OfficeStudioWordRedlineExcelPdfAndVolumeUi',
            'testApp06DrawingStudioSnapModesLayersAndDynamicSnapsUi',
            'testAttachedLocalFolderSaveResolutionAndExecution',
            'testChatPaneUxAttachCollapseStagingBusyAndFinalPreviewDedup',
            'testUi01AgentFirstMainWindowAndToolMenus',
            'testUi02ContextualChatArtifactLinksAndDispatch',
            'testUi03CliModelCachesTerminalLoginAndTimeoutDiagnostics',
            'testSync04FolderAttachProjectTwinAutoDigest',
            'testSync03ApplyPlanReviewSingleBatchStagingAndApproval',
            'testGlob01ChatSessionPaneLayeredPromptAndHostAddendum',
            'testCadx04DrawingStudioLayersMeasurementsDiffAndPinToAgent',
            'testBim3d03EmbeddedIfc3dViewerWidgetCameraStoreysSectionAndPickUi',
            'testUi04Ifc3dViewerTwinSyncUiAndEvalVisualAbComparison',
            'testOrch02ChatSessionPaneProjectTeamButtonAndScenarioUi',
            'testBench03EvalDialogCadHardPresetAndAbUi',
            'testW503OfficeStudioPdfRedlineVectorDxfAndTableExcelUi',
            'testW504PlanReviewPdfRedlineAnd3dModelBeforeAfterUi'
        )
        $uiLog = Join-Path $logs "${BuildDir}_ui.txt"
        $uiProgram = Join-Path $build 'bin\Release\AiCoreUiTests.exe'
        Run-MandatoryQTest -StepName "${prefix}_qtest_ui" -Executable $uiProgram -LogPath $uiLog -RequiredSlots $uiSlots

        $workbenchSlots = @(
            'testS601WizardNeverBlocksAutomation',
            'testS601WizardFindsOllamaAndTestsConnection',
            'testS601WizardPersistsProfileStandardAndFolder',
            'testS601DemoProjectCopyKeepsExistingWork',
            'testS602PaneIsLazyAndKeepsSplitterOrder',
            'testS602PdfLiveReloadPagesAndRegion',
            'testS602DwgLiveReloadLayoutsAndRegion',
            'testS602OfficeAndMarkdownPreview',
            'testS602FollowsSessionArtifacts',
            'testS603MeshImportObjStlJson',
            'testS603MeshImportRejectsDamagedFiles',
            'testS603ComponentTreeSoloAndDimensions',
            'testS603SectionPlaneAxesAndInversion',
            'testS603MeasureThreeD',
            'testS603ClashPipeThroughBeam',
            'testS603PreviewPaneStlLiveReload'
        )
        $workbenchLog = Join-Path $logs "${BuildDir}_workbench.txt"
        $workbenchProgram = Join-Path $build 'bin\Release\AiCoreWorkbenchTests.exe'
        Run-MandatoryQTest -StepName "${prefix}_qtest_workbench" -Executable $workbenchProgram -LogPath $workbenchLog -RequiredSlots $workbenchSlots

        $appExe = Join-Path $build 'bin\Release\AiEngineer.exe'
        Invoke-TimedStep -StepName "${prefix}_local_pilot_smoke" -LogPath '' -Action {
            $totals.mandatory_checked += 1
            if (!(Test-Path -LiteralPath $appExe)) {
                $totals.mandatory_missing += 1
                throw "AiEngineer.exe missing at $appExe"
            }
            $proc = Start-Process -FilePath $appExe -ArgumentList @('--local-pilot', '--smoke-test') -Wait -PassThru
            if ($proc.ExitCode -ne 0) {
                throw "AiEngineer --local-pilot --smoke-test failed with exit code $($proc.ExitCode)"
            }
        }
    }

    $ctestLastLog = Join-Path $logs "${prefix}_ctest_last.log"
    Invoke-TimedStep -StepName "${prefix}_ctest" -LogPath $ctestLastLog -Action {
        try {
            Invoke-AiCoreCheck 'ctest' @('--test-dir', $build, '-C', 'Release', '--no-tests=error', '--output-on-failure')
        } finally {
            $lastTestSrc = Join-Path $build 'Testing\Temporary\LastTest.log'
            if (Test-Path -LiteralPath $lastTestSrc) {
                Copy-Item -LiteralPath $lastTestSrc -Destination $ctestLastLog -Force
            }
        }
    }
}

function Resolve-VsWherePath {
    $candidates = @(
        (Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'),
        'C:\ProgramData\Chocolatey\bin\vswhere.exe'
    )
    $cmd = Get-Command 'vswhere.exe' -ErrorAction SilentlyContinue
    if ($cmd -and $cmd.Source) { $candidates += $cmd.Source }
    foreach ($c in $candidates) {
        if ($c -and (Test-Path -LiteralPath $c)) { return $c }
    }
    return ''
}

function Resolve-DotNet8Exe {
    $candidates = New-Object 'System.Collections.Generic.List[string]'
    foreach ($name in @('dotnet.exe', 'dotnet')) {
        $cmd = Get-Command $name -ErrorAction SilentlyContinue
        if ($cmd -and $cmd.Source -and -not $candidates.Contains($cmd.Source)) {
            $candidates.Add($cmd.Source) | Out-Null
        }
    }
    $progDotnet = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'dotnet\dotnet.exe'
    $localAppDotnet = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Microsoft\dotnet\dotnet.exe'
    $userDotnet = Join-Path ([Environment]::GetFolderPath('UserProfile')) '.dotnet\dotnet.exe'
    foreach ($extra in @($progDotnet, $localAppDotnet, $userDotnet)) {
        if ($extra -and (Test-Path -LiteralPath $extra) -and -not $candidates.Contains($extra)) {
            $candidates.Add($extra) | Out-Null
        }
    }
    foreach ($cand in $candidates) {
        if (-not $cand -or -not (Test-Path -LiteralPath $cand)) { continue }
        $sdks = Get-SafeCommandLine $cand @('--list-sdks')
        $runtimes = Get-SafeCommandLine $cand @('--list-runtimes')
        if (($sdks -match '(?m)^([89]|[1-9]\d)\.') -and ($runtimes -match '(?m)^Microsoft\.NETCore\.App\s+8\.')) {
            return $cand
        }
    }
    return ''
}

function Resolve-MSBuildExe {
    param([string]$ExplicitPath, [string]$VsWhere)
    if ($ExplicitPath -and (Test-Path -LiteralPath $ExplicitPath)) { return $ExplicitPath }
    if ($VsWhere) {
        foreach ($verRange in @('[17.0,18.0)', '[17.0,)')) {
            $found = & $VsWhere -latest -version $verRange -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\Current\Bin\MSBuild.exe' | Select-Object -First 1
            if ($found -and (Test-Path -LiteralPath $found)) { return $found }
        }
    }
    $cmd = Get-Command 'MSBuild.exe' -ErrorAction SilentlyContinue
    if ($cmd -and $cmd.Source -and (Test-Path -LiteralPath $cmd.Source)) { return $cmd.Source }
    return ''
}

function Resolve-CMakeGeneratorName {
    param([string]$ExplicitGenerator, [string]$VsWhere)
    if (-not [string]::IsNullOrWhiteSpace($ExplicitGenerator)) { return $ExplicitGenerator.Trim() }
    $major = 0
    if ($VsWhere) {
        foreach ($verRange in @('[17.0,18.0)', '[17.0,)')) {
            $instVer = & $VsWhere -latest -version $verRange -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion | Select-Object -First 1
            if ($instVer -and ($instVer.Trim() -match '^(\d+)')) {
                $major = [int]$Matches[1]
                break
            }
        }
    }
    if ($major -gt 0) {
        $helpText = Get-SafeCommandLine 'cmake' @('--help')
        if ($helpText) {
            foreach ($line in ($helpText -split "`r?`n")) {
                if ($line -match "^\s*\*?\s*(Visual Studio $major\s+\d{4})\b") {
                    return $Matches[1].Trim()
                }
            }
        }
        if ($major -eq 17) { return 'Visual Studio 17 2022' }
        if ($major -eq 18) { return 'Visual Studio 18 2026' }
    }
    return 'Visual Studio 17 2022'
}

$script:ResolvedCMakeGenerator = 'Visual Studio 17 2022'
$script:ResolvedDotNetExe = ''

Push-Location -LiteralPath $root
try {
    New-Item -Path $logs -ItemType Directory -Force | Out-Null
    $summaryDir = Split-Path -Parent $SummaryPath
    if ($summaryDir) {
        New-Item -Path $summaryDir -ItemType Directory -Force | Out-Null
    }

    $explicitMSBuildPath = $MSBuildPath
    $vsWherePath = Resolve-VsWherePath
    $MSBuildPath = Resolve-MSBuildExe -ExplicitPath $MSBuildPath -VsWhere $vsWherePath
    $script:ResolvedDotNetExe = Resolve-DotNet8Exe
    $useDotNet8 = (-not [string]::IsNullOrWhiteSpace($script:ResolvedDotNetExe)) -and [string]::IsNullOrWhiteSpace($explicitMSBuildPath)
    if (-not $useDotNet8 -and (!$MSBuildPath -or !(Test-Path -LiteralPath $MSBuildPath))) {
        throw 'Neither .NET 8 SDK/Runtime nor MSBuild.exe (.NET 4.8) found.'
    }
    $script:ResolvedCMakeGenerator = Resolve-CMakeGeneratorName -ExplicitGenerator $CMakeGenerator -VsWhere $vsWherePath

    Collect-ToolchainVersions

    Invoke-TimedStep -StepName 'build_parity_check' -LogPath '' -Action {
        $cmakePath = Join-Path $root 'CMakeLists.txt'
        $corePriPath = Join-Path $root 'src\core\AiCore.pri'
        $uiPriPath = Join-Path $root 'src\ui\AiCoreUi.pri'
        $cmakeText = Get-Content -LiteralPath $cmakePath -Raw -Encoding UTF8
        $corePriText = Get-Content -LiteralPath $corePriPath -Raw -Encoding UTF8
        $uiPriText = Get-Content -LiteralPath $uiPriPath -Raw -Encoding UTF8

        function Get-CmakeSourceSet([string]$Text, [string]$VarName) {
            $m = [regex]::Match($Text, "(?s)set\s*\(\s*$([regex]::Escape($VarName))\b([^)]*)\)")
            if (-not $m.Success) { throw "Could not find CMake variable '$VarName' in CMakeLists.txt" }
            $items = New-Object 'System.Collections.Generic.List[string]'
            foreach ($im in [regex]::Matches($m.Groups[1].Value, '\bsrc/[^\s#)]+')) {
                $items.Add($im.Value.Trim()) | Out-Null
            }
            return @($items | Sort-Object -Unique)
        }
        function Get-PriSourceSet([string]$Text, [string]$VarName, [string]$Prefix) {
            $m = [regex]::Match($Text, "(?s)\b$([regex]::Escape($VarName))\s*\+=\s*(.*?)(?:\r?\n\r?\n|\r?\n[A-Z_]+\s*\+=|\r?\nwin32|\z)")
            if (-not $m.Success) { throw "Could not find qmake variable '$VarName'" }
            $items = New-Object 'System.Collections.Generic.List[string]'
            foreach ($im in [regex]::Matches($m.Groups[1].Value, '\$\$PWD/([^\s\\]+)')) {
                $items.Add($Prefix + $im.Groups[1].Value.Trim()) | Out-Null
            }
            return @($items | Sort-Object -Unique)
        }

        $pairs = @(
            @{ Cm = 'AICORE_CORE_HEADERS'; PriText = $corePriText; Pri = 'HEADERS'; Prefix = 'src/core/' },
            @{ Cm = 'AICORE_CORE_SOURCES'; PriText = $corePriText; Pri = 'SOURCES'; Prefix = 'src/core/' },
            @{ Cm = 'AICORE_UI_HEADERS';   PriText = $uiPriText;   Pri = 'HEADERS'; Prefix = 'src/ui/' },
            @{ Cm = 'AICORE_UI_SOURCES';   PriText = $uiPriText;   Pri = 'SOURCES'; Prefix = 'src/ui/' }
        )
        $issues = New-Object 'System.Collections.Generic.List[string]'
        foreach ($p in $pairs) {
            $cmArr = @(Get-CmakeSourceSet -Text $cmakeText -VarName $p.Cm)
            $prArr = @(Get-PriSourceSet -Text $p.PriText -VarName $p.Pri -Prefix $p.Prefix)
            if ($cmArr.Count -eq 0 -or $prArr.Count -eq 0) {
                $issues.Add("$($p.Cm) empty parse (cmake=$($cmArr.Count), pri=$($prArr.Count))")
                continue
            }
            $missingInCm = @($prArr | Where-Object { $cmArr -notcontains $_ })
            $missingInPr = @($cmArr | Where-Object { $prArr -notcontains $_ })
            $all = @($cmArr + $prArr | Sort-Object -Unique)
            $missingDisk = @($all | Where-Object { -not (Test-Path -LiteralPath (Join-Path $root ($_ -replace '/', '\'))) })
            if ($missingInCm.Count -gt 0) { $issues.Add("$($p.Cm) missing from CMake: $($missingInCm -join ', ')") }
            if ($missingInPr.Count -gt 0) { $issues.Add("$($p.Cm) missing from .pri: $($missingInPr -join ', ')") }
            if ($missingDisk.Count -gt 0) { $issues.Add("$($p.Cm) missing on disk: $($missingDisk -join ', ')") }
        }
        if ($issues.Count -gt 0) {
            throw ("CMake/qmake parity check failed:`n" + ($issues -join "`n"))
        }
        Write-Host 'CMake/qmake source parity check passed.'
    }

    if ($useDotNet8) {
        $versions.cad_tfm = 'net8.0'
        Invoke-TimedStep -StepName 'cad_build' -LogPath '' -Action {
            if ($PackageSource) {
                Invoke-AiCoreCheck $script:ResolvedDotNetExe @(
                    'restore', 'dwg_core\AiDwgCore.csproj', '--source', $PackageSource, '--force',
                    '-p:Platform=x64', '-p:TargetFrameworks=net8.0'
                )
                Invoke-AiCoreCheck $script:ResolvedDotNetExe @(
                    'build', 'dwg_core\AiDwgCore.csproj', '-c', 'Release', '-f', 'net8.0',
                    '-p:Platform=x64', '-p:TargetFrameworks=net8.0', '-p:AiDwgCoreDeployDir=', '--no-restore', '-v', 'minimal', '--nologo'
                )
            } else {
                Invoke-AiCoreCheck $script:ResolvedDotNetExe @(
                    'build', 'dwg_core\AiDwgCore.csproj', '-c', 'Release', '-f', 'net8.0',
                    '-p:Platform=x64', '-p:TargetFrameworks=net8.0', '-p:AiDwgCoreDeployDir=', '-v', 'minimal', '--nologo'
                )
            }
        }
        $env:AICORE_DWG_CORE = Join-Path $root 'dwg_core\bin\Release\net8.0\AiDwgCore.exe'
    } else {
        $versions.cad_tfm = 'net48'
        Invoke-TimedStep -StepName 'cad_build' -LogPath '' -Action {
            $options = @('dwg_core\AiDwgCore.csproj', '/restore', '/t:Build', '/p:Configuration=Release',
                         '/p:Platform=x64', '/p:TargetFrameworks=net48', '/p:AiDwgCoreDeployDir=', '/verbosity:minimal')
            if ($PackageSource) { $options += "/p:RestoreSources=$PackageSource" }
            Invoke-AiCoreCheck $MSBuildPath $options
        }
        $env:AICORE_DWG_CORE = Join-Path $root 'dwg_core\bin\Release\net48\AiDwgCore.exe'
    }

    $cadLog = Join-Path $logs 'dwg.json'
    $samples = Join-Path $logs 'dwg'
    $env:AICORE_VERIFY_DWG_DIR = $samples
    $env:AICORE_REQUIRE_DWG_FIXTURES = '1'
    $env:AICORE_TEST_FIXTURES_DIR = Join-Path $root 'tests\fixtures'
    $env:AICORE_CONTRACTS_DIR = Join-Path $root 'contracts'

    Invoke-TimedStep -StepName 'cad_self_test' -LogPath $cadLog -Action {
        $totals.mandatory_checked += 1
        & $env:AICORE_DWG_CORE --self-test --out-dir $samples | Set-Content -LiteralPath $cadLog -Encoding UTF8
        if ($LASTEXITCODE -ne 0) {
            Get-Content -LiteralPath $cadLog -Encoding UTF8
            throw 'CAD self-test failed'
        }
        $report = Get-Content -LiteralPath $cadLog -Raw -Encoding UTF8 | ConvertFrom-Json
        if (!$report.ok -or !$report.result.all_passed -or $report.result.tests_passed_count -lt 32) {
            throw "Invalid CAD self-test result (expected >=32 groups). See $cadLog"
        }
        foreach ($reqCad in @('a06_file_boundaries', 'b01_structured_block_inserts', 'f05_contract_compatibility', 'sync05_core_universal_layout2d', 'cadx01_universal_2d_quality_invariants', 'sync06_extract_twin_from_dwg', 'sync03_ir_layer_merge_preserves_user_layers', 'glob03_glob04_iso_asme_sheets_imperial_dims_and_neutral_scorer', 'port01_crossplatform_skia_paths_encodings', 'sync05_mech_assembly_layout2d')) {
            if (@($report.result.tests) -notcontains $reqCad) {
                $totals.mandatory_missing += 1
                throw "Missing mandatory CAD test group '$reqCad' in $cadLog"
            }
        }
        $totals.cad_groups_passed = [int]$report.result.tests_passed_count
        Write-Host "CAD groups passed: $($report.result.tests_passed_count)"
    }

    if ($Mode -ne 'Cad') {
        $QtRoot = (Resolve-Path -LiteralPath $QtRoot).Path
        $versions.qt_root = $QtRoot
        if (!(Test-Path -LiteralPath "$QtRoot\bin\Qt6Pdf.dll")) { throw "Qt6 Pdf missing from $QtRoot" }
        $env:PATH = "$QtRoot\bin;$env:PATH"
        $env:QT_PLUGIN_PATH = Join-Path $QtRoot 'plugins'
        $env:QT_QPA_PLATFORM = 'offscreen'
        if (-not $env:QT_QPA_FONTDIR) {
            $winFonts = Join-Path $env:WINDIR 'Fonts'
            if (Test-Path -LiteralPath $winFonts) { $env:QT_QPA_FONTDIR = $winFonts }
        }
        $env:QT_ASSUME_STDERR_HAS_CONSOLE = '1'
        if ($Mode -in 'Desktop','All') { Test-AiCoreConfiguration 'build_cmake' 'ON' }
        if ($Mode -in 'Headless','All') { Test-AiCoreConfiguration 'build_headless' 'OFF' }
    }

    $runOk = ($errorsList.Count -eq 0 -and $totals.qtest_failed -eq 0 -and $totals.qtest_skipped -eq 0 -and $totals.mandatory_missing -eq 0)
    if (-not $runOk) {
        throw "Verification invariants violated (failed=$($totals.qtest_failed), skipped=$($totals.qtest_skipped), missing=$($totals.mandatory_missing))."
    }
    Write-Host "AiCore $Mode checks passed. Logs: $logs Summary: $SummaryPath"
} catch {
    if ($errorsList.Count -eq 0) {
        $errorsList.Add($_.Exception.Message) | Out-Null
    }
    throw
} finally {
    $runTimer.Stop()
    $finishedAtUtc = [DateTime]::UtcNow.ToString('o')
    $unavailableChecks = @(
        'Live VProject database host integration test (requires host VProject-side adaptation beyond AiCore)',
        'C03 two-engineer live field timing study (offline pilot protocol and scorer verified; field run performed externally)',
        'C04 clean second-machine deployment validation by independent reviewer',
        'LibreOffice headless soffice.exe conversion (not installed on verification host; graceful editor_unavailable degradation verified)',
        'External cloud LLM, cloud processing, and source-file overwrite publishing (excluded in LocalPilot profile)'
    )
    $summaryObj = [ordered]@{
        schema_version = 1
        ok = [bool]$runOk
        mode = $Mode
        clean_build = [bool]$CleanBuild
        started_at_utc = $startedAtUtc
        finished_at_utc = $finishedAtUtc
        duration_sec = [Math]::Round($runTimer.Elapsed.TotalSeconds, 3)
        versions = $versions
        totals = $totals
        steps = @($stepsList.ToArray())
        errors = @($errorsList.ToArray())
        unavailable_checks = $unavailableChecks
    }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($SummaryPath, ($summaryObj | ConvertTo-Json -Depth 8), $utf8NoBom)

    function Scrub-HostText([string]$text) {
        if ([string]::IsNullOrEmpty($text)) { return $text }
        $s = [regex]::Replace($text, '\\\\[A-Za-z0-9._-]+\\[^\s"''<>|]+', '<redacted-unc>')
        $s = [regex]::Replace($s, '[A-Za-z]:\\(?:Users|Temp|Work|[^\s"''<>|]+)[^\s"''<>|]*', '<redacted-path>', [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)
        $s = [regex]::Replace($s, '/(?:Users|home)/[^\s"''<>|]+', '<redacted-path>')
        return $s
    }

    $anonSteps = @()
    foreach ($st in $stepsList) {
        $stObj = [ordered]@{
            name = $st.name
            ok = $st.ok
            duration_sec = $st.duration_sec
            passed = $st.passed
            failed = $st.failed
            skipped = $st.skipped
            blacklisted = $st.blacklisted
        }
        if ($st.error) { $stObj.error = Scrub-HostText $st.error }
        $anonSteps += $stObj
    }
    $anonReport = [ordered]@{
        schema_version = 1
        anonymized = $true
        ok = [bool]$runOk
        mode = $Mode
        duration_sec = [Math]::Round($runTimer.Elapsed.TotalSeconds, 3)
        versions = [ordered]@{
            git_short = $versions.git_short
            git_branch = $versions.git_branch
            git_dirty = $versions.git_dirty
            os = $versions.os
            dotnet = $versions.dotnet
            cad_tfm = $versions.cad_tfm
            msbuild = $versions.msbuild
            cmake = $versions.cmake
            qt_version = $versions.qt_version
        }
        totals = $totals
        steps = $anonSteps
        errors = @($errorsList | ForEach-Object { Scrub-HostText $_ })
        exceptions = @($unavailableChecks | ForEach-Object { Scrub-HostText $_ })
    }
    $metricsPath = Join-Path $logs 'contract_metrics.json'
    [System.IO.File]::WriteAllText($metricsPath, ($anonReport | ConvertTo-Json -Depth 8), $utf8NoBom)

    foreach ($key in $oldEnv.Keys) { [Environment]::SetEnvironmentVariable($key, $oldEnv[$key], 'Process') }
    Pop-Location
}
