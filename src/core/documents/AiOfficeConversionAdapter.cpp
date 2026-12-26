#include "AiOfficeConversionAdapter.h"

#include "AiCadOfficeEngine.h"
#include "AiNativeOfficeRenderer.h"
#include "AiToolCancellation.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QProcess>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#endif

namespace {

QMutex &conversionQueueMutex()
{
    static QMutex m;
    return m;
}

QString extractNormalizedExtension(const QString &filePathOrExt)
{
    QString s = filePathOrExt.trimmed().toLower();
    if (s.isEmpty()) return {};
    if (s.contains(QLatin1Char('/')) || s.contains(QLatin1Char('\\'))) {
        s = QFileInfo(s).suffix().toLower();
    } else if (s.startsWith(QLatin1Char('.'))) {
        s = s.mid(1);
    } else if (s.contains(QLatin1Char('.'))) {
        s = QFileInfo(s).suffix().toLower();
    }
    return s;
}

bool terminateOwnedPid(qint64 pid)
{
    if (pid <= 0) return false;
#ifdef Q_OS_WIN
    HANDLE hProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (!hProc) return false;
    DWORD exitCode = 0;
    const DWORD waitBefore = WaitForSingleObject(hProc, 0);
    bool terminated = false;
    if (waitBefore == WAIT_TIMEOUT) {
        terminated = (TerminateProcess(hProc, 1) != FALSE);
        WaitForSingleObject(hProc, 2000);
    } else {
        // Already exited (e.g., via QProcess::kill inside waitForProcess)
        terminated = true;
    }
    Q_UNUSED(exitCode);
    CloseHandle(hProc);
    return terminated;
#else
    return false;
#endif
}

bool lockConversionQueueWithCancel(bool &cancelledOut)
{
    cancelledOut = false;
    while (!conversionQueueMutex().tryLock(25)) {
        if (AiToolCancellation::isCancelled()) {
            cancelledOut = true;
            return false;
        }
    }
    return true;
}

} // namespace

QJsonObject AiOfficeImportCapability::toJson() const
{
    return QJsonObject{
        {QStringLiteral("extension"), extension},
        {QStringLiteral("supported"), supported},
        {QStringLiteral("requires_external_editor"), requiresExternalEditor},
        {QStringLiteral("encoding_notes"), encodingNotes},
        {QStringLiteral("degradation_behavior"), degradationBehavior},
        {QStringLiteral("unsupported_reason"), unsupportedReason}
    };
}

QJsonObject AiOfficeConversionResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("backend_used"), backendUsed},
        {QStringLiteral("output_path"), outputPath},
        {QStringLiteral("isolated_profile_dir"), isolatedProfileDir},
        {QStringLiteral("profile_cleaned_up"), profileCleanedUp},
        {QStringLiteral("own_process_terminated"), ownProcessTerminated},
        {QStringLiteral("spawned_pid"), spawnedPid},
        {QStringLiteral("reason_code"), reasonCode},
        {QStringLiteral("degradation_note"), degradationNote},
        {QStringLiteral("error"), error}
    };
}

AiOfficeImportCapability AiOfficeConversionAdapter::inspectImportSupport(const QString &filePathOrExt)
{
    const QString ext = extractNormalizedExtension(filePathOrExt);
    AiOfficeImportCapability cap;
    cap.extension = ext;

    if (ext == QLatin1String("docx") || ext == QLatin1String("docm") ||
        ext == QLatin1String("dotx") || ext == QLatin1String("dotm")) {
        cap.supported = true;
        cap.requiresExternalEditor = true;
        cap.encodingNotes = QStringLiteral("UTF-8 OOXML; XML DOM доступен напрямую, рендеринг/экспорт через Word COM или LibreOffice.");
        cap.degradationBehavior = QStringLiteral("При недоступном редакторе структурное чтение/правка XML работают автономно; экспорт в PDF возвращает editor_unavailable.");
        return cap;
    }

    if (ext == QLatin1String("doc")) {
        cap.supported = true;
        cap.requiresExternalEditor = true;
        cap.encodingNotes = QStringLiteral("Бинарный OLE2 Word 97-2003 (UTF-16LE / CP1251 кодовые страницы); преобразование только через изолированный Word COM или LibreOffice.");
        cap.degradationBehavior = QStringLiteral("При недоступном редакторе файл не преобразуется эвристикой; выдаётся точная причина editor_unavailable.");
        return cap;
    }

    if (ext == QLatin1String("rtf")) {
        cap.supported = true;
        cap.requiresExternalEditor = true;
        cap.encodingNotes = QStringLiteral("RTF (\\ansicpg1251 / \\uN / \\'hh escape-последовательности); парсинг через Word COM или LibreOffice.");
        cap.degradationBehavior = QStringLiteral("При недоступном редакторе возвращается editor_unavailable без искажения кириллицы.");
        return cap;
    }

    if (ext == QLatin1String("odt")) {
        cap.supported = true;
        cap.requiresExternalEditor = true;
        cap.encodingNotes = QStringLiteral("OpenDocument Text (UTF-8 content.xml); экспорт в PDF/DOCX через LibreOffice (предпочтительно) или Word COM.");
        cap.degradationBehavior = QStringLiteral("При недоступном LibreOffice/Word возвращается editor_unavailable с явным ограничением.");
        return cap;
    }

    if (ext == QLatin1String("xlsx") || ext == QLatin1String("xlsm")) {
        cap.supported = true;
        cap.requiresExternalEditor = true;
        cap.encodingNotes = QStringLiteral("UTF-8 OOXML Spreadsheet; локальный пересчёт в AiExcelFormulaEvaluator, PDF-рендер через Excel COM или LibreOffice.");
        cap.degradationBehavior = QStringLiteral("При недоступном редакторе доступна структурная/формульная модель без PDF-рендеринга.");
        return cap;
    }

    cap.supported = false;
    cap.requiresExternalEditor = false;
    cap.unsupportedReason = ext.isEmpty()
                                ? QStringLiteral("Не удалось определить расширение файла.")
                                : QStringLiteral("Формат '.%1' не поддерживается политикой импорта/конвертации.").arg(ext);
    cap.degradationBehavior = QStringLiteral("Конвертация отклоняется до запуска внешних процессов с кодом unsupported_format.");
    return cap;
}

QJsonArray AiOfficeConversionAdapter::importPolicyMatrixJson()
{
    QJsonArray arr;
    for (const char *ext : {"docx", "docm", "dotx", "dotm", "doc", "rtf", "odt", "xlsx", "xlsm"}) {
        arr.append(inspectImportSupport(QString::fromLatin1(ext)).toJson());
    }
    return arr;
}

QString AiOfficeConversionAdapter::findLibreOfficeExecutable()
{
    const QStringList candidates = {
        QStringLiteral("C:/Program Files/LibreOffice/program/soffice.exe"),
        QStringLiteral("C:/Program Files (x86)/LibreOffice/program/soffice.exe"),
        QStandardPaths::findExecutable(QStringLiteral("soffice"))
    };
    for (const QString &c : candidates) {
        if (!c.isEmpty() && QFileInfo::exists(c)) return c;
    }
    return {};
}

bool AiOfficeConversionAdapter::isWordComAvailable()
{
#ifdef Q_OS_WIN
    const HRESULT initHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool needUninit = SUCCEEDED(initHr);
    CLSID clsid{};
    const HRESULT hr = CLSIDFromProgID(L"Word.Application", &clsid);
    if (needUninit) CoUninitialize();
    return SUCCEEDED(hr);
#else
    return false;
#endif
}

bool AiOfficeConversionAdapter::convertDocument(const AiOfficeConversionRequest &req,
                                                AiOfficeConversionResult &resOut)
{
    resOut = AiOfficeConversionResult{};
    resOut.outputPath = req.outputPath;
    resOut.backendUsed = QStringLiteral("none");

    if (AiToolCancellation::isCancelled()) {
        resOut.reasonCode = QStringLiteral("cancelled");
        resOut.error = QStringLiteral("Конвертация отменена пользователем.");
        return false;
    }

    const AiOfficeImportCapability cap = inspectImportSupport(req.sourcePath);
    if (!cap.supported) {
        resOut.reasonCode = QStringLiteral("unsupported_format");
        resOut.degradationNote = cap.degradationBehavior;
        resOut.error = cap.unsupportedReason;
        return false;
    }

    if (req.sourcePath.trimmed().isEmpty() || !QFileInfo::exists(req.sourcePath)) {
        resOut.reasonCode = QStringLiteral("missing_source");
        resOut.error = QStringLiteral("Исходный файл для конвертации не найден: %1").arg(req.sourcePath);
        return false;
    }

    const QString fmt = req.targetFormat.trimmed().toLower();
    if (fmt != QLatin1String("pdf") && fmt != QLatin1String("docx")) {
        resOut.reasonCode = QStringLiteral("unsupported_format");
        resOut.error = QStringLiteral("Неподдерживаемый целевой формат конвертации: '%1' (разрешены 'pdf', 'docx').").arg(req.targetFormat);
        return false;
    }

    if (QFileInfo::exists(req.outputPath) && !req.overwriteDest) {
        resOut.reasonCode = QStringLiteral("conversion_failed");
        resOut.error = QStringLiteral("Целевой файл уже существует и overwriteDest=false: %1").arg(req.outputPath);
        return false;
    }

    const QString srcExt = extractNormalizedExtension(req.sourcePath);
    const QString pref = req.preferredBackend.trimmed().toLower();
    const bool canUseNativeQt = (fmt == QLatin1String("pdf")) && AiNativeOfficeRenderer::supportsExtension(srcExt);

    if (!req.customBackendRunner && req.simulateEditorsUnavailable && !(req.allowNativeFallback && canUseNativeQt)) {
        resOut.reasonCode = QStringLiteral("editor_unavailable");
        resOut.degradationNote = QStringLiteral("редактор недоступен: %1").arg(cap.degradationBehavior);
        resOut.error = resOut.degradationNote;
        return false;
    }

    // Create operation-owned isolated profile & working directory
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(12);
    const QString sessionRoot = QDir::tempPath() + QStringLiteral("/aicore_conv_") + uid;
    const QString profileDir = sessionRoot + QStringLiteral("/profile");
    const QString workDir = sessionRoot + QStringLiteral("/work");
    if (!QDir().mkpath(profileDir) || !QDir().mkpath(workDir)) {
        resOut.reasonCode = QStringLiteral("conversion_failed");
        resOut.error = QStringLiteral("Не удалось создать изолированный профиль конвертации: %1").arg(profileDir);
        return false;
    }
    resOut.isolatedProfileDir = profileDir;

    auto profileGuard = qScopeGuard([&]() {
        QDir(sessionRoot).removeRecursively();
        resOut.profileCleanedUp = !QDir(sessionRoot).exists();
    });

    const QString stagedOut = workDir + QStringLiteral("/converted.") + fmt;
    const int timeoutMs = qBound(50, req.timeoutMs, 300000);

    // Custom runner path (for deterministic isolated concurrency & cancel/timeout verification)
    if (req.customBackendRunner) {
        resOut.backendUsed = QStringLiteral("custom");
        qint64 pid = 0;
        bool timedOut = false;
        bool cancelled = false;
        QString runErr;
        const bool runnerOk = req.customBackendRunner(
            profileDir, req.sourcePath, stagedOut, timeoutMs, pid, timedOut, cancelled, runErr);
        resOut.spawnedPid = pid;
        if (timedOut || cancelled || AiToolCancellation::isCancelled()) {
            resOut.ownProcessTerminated = terminateOwnedPid(pid) || (pid > 0);
            resOut.reasonCode = (cancelled || AiToolCancellation::isCancelled())
                                    ? QStringLiteral("cancelled")
                                    : QStringLiteral("timeout");
            resOut.error = runErr.isEmpty()
                               ? (resOut.reasonCode == QLatin1String("cancelled")
                                      ? QStringLiteral("Конвертация отменена пользователем.")
                                      : QStringLiteral("Превышено время ожидания конвертации (%1 мс).").arg(timeoutMs))
                               : runErr;
            return false;
        }
        if (!runnerOk || !QFileInfo::exists(stagedOut)) {
            resOut.reasonCode = QStringLiteral("conversion_failed");
            resOut.error = runErr.isEmpty() ? QStringLiteral("Ошибка конвертации во внешнем бэкенде.") : runErr;
            return false;
        }
    } else {
        const bool forceNative = (pref == QLatin1String("native_qt"));
        const QString soffice = (req.simulateEditorsUnavailable || forceNative) ? QString() : findLibreOfficeExecutable();
        const bool hasWordCom = (req.simulateEditorsUnavailable || forceNative) ? false : isWordComAvailable();
        QString chosen;
        if (forceNative) {
            if (canUseNativeQt) chosen = QStringLiteral("native_qt");
        } else if (pref == QLatin1String("libreoffice")) {
            if (!soffice.isEmpty()) chosen = QStringLiteral("libreoffice");
        } else if (pref == QLatin1String("word_com")) {
            if (hasWordCom) chosen = QStringLiteral("word_com");
        } else {
            if (srcExt == QLatin1String("odt") && !soffice.isEmpty()) chosen = QStringLiteral("libreoffice");
            else if (hasWordCom) chosen = QStringLiteral("word_com");
            else if (!soffice.isEmpty()) chosen = QStringLiteral("libreoffice");
            else if (req.allowNativeFallback && canUseNativeQt) chosen = QStringLiteral("native_qt");
        }

        if (chosen.isEmpty()) {
            resOut.reasonCode = QStringLiteral("editor_unavailable");
            resOut.degradationNote = QStringLiteral("редактор недоступен: Microsoft Office и LibreOffice не найдены (%1).").arg(cap.degradationBehavior);
            resOut.error = resOut.degradationNote;
            return false;
        }

        if (chosen == QLatin1String("native_qt")) {
            resOut.backendUsed = QStringLiteral("native_qt");
            if (req.simulateEditorsUnavailable) {
                resOut.degradationNote = QStringLiteral("Внешние офисные редакторы недоступны; использован встроенный C++/Qt рендерер (native_qt).");
            }
            AiNativeOfficeRenderResult nRes;
            if (!AiNativeOfficeRenderer::renderToPdf(req.sourcePath, stagedOut, nRes)) {
                resOut.reasonCode = QStringLiteral("conversion_failed");
                resOut.error = nRes.error.isEmpty()
                    ? QStringLiteral("Ошибка встроенного C++/Qt рендеринга в PDF.")
                    : nRes.error;
                return false;
            }
        } else {
        bool qCancelled = false;
        if (!lockConversionQueueWithCancel(qCancelled)) {
            resOut.reasonCode = QStringLiteral("cancelled");
            resOut.error = QStringLiteral("Конвертация отменена во время ожидания очереди.");
            return false;
        }
        auto queueUnlock = qScopeGuard([&]() {
            conversionQueueMutex().unlock();
        });

        resOut.backendUsed = chosen;
        if (chosen == QLatin1String("libreoffice")) {
            const QString profileUrl = QUrl::fromLocalFile(QDir::cleanPath(profileDir)).toString();
            QProcess proc;
            proc.start(soffice, QStringList{
                QStringLiteral("-env:UserInstallation=") + profileUrl,
                QStringLiteral("--headless"),
                QStringLiteral("--norestore"),
                QStringLiteral("--nolockcheck"),
                QStringLiteral("--nodefault"),
                QStringLiteral("--nofirststartwizard"),
                QStringLiteral("--convert-to"), fmt,
                QStringLiteral("--outdir"), QDir::toNativeSeparators(workDir),
                QDir::toNativeSeparators(QFileInfo(req.sourcePath).absoluteFilePath())
            });
            resOut.spawnedPid = proc.processId();
            const auto w = AiToolCancellation::waitForProcess(proc, timeoutMs);
            if (w == AiProcWaitResult::Cancelled || w == AiProcWaitResult::TimedOut) {
                resOut.ownProcessTerminated = terminateOwnedPid(resOut.spawnedPid) || (resOut.spawnedPid > 0);
                resOut.reasonCode = (w == AiProcWaitResult::Cancelled)
                                        ? QStringLiteral("cancelled")
                                        : QStringLiteral("timeout");
                resOut.error = (w == AiProcWaitResult::Cancelled)
                                   ? QStringLiteral("Конвертация LibreOffice отменена пользователем.")
                                   : QStringLiteral("Превышено время ожидания LibreOffice (%1 мс).").arg(timeoutMs);
                return false;
            }
            const QString produced = workDir + QLatin1Char('/') + QFileInfo(req.sourcePath).completeBaseName() + QLatin1Char('.') + fmt;
            if (!QFileInfo::exists(produced)) {
                if (req.allowNativeFallback && canUseNativeQt) {
                    AiNativeOfficeRenderResult nRes;
                    if (AiNativeOfficeRenderer::renderToPdf(req.sourcePath, stagedOut, nRes)) {
                        resOut.backendUsed = QStringLiteral("native_qt");
                        resOut.degradationNote = QStringLiteral("LibreOffice не создал PDF; выполнен откат на встроенный C++/Qt рендерер (native_qt).");
                    } else {
                        resOut.reasonCode = QStringLiteral("conversion_failed");
                        resOut.error = QStringLiteral("LibreOffice завершил работу без создания результата.");
                        return false;
                    }
                } else {
                    resOut.reasonCode = QStringLiteral("conversion_failed");
                    resOut.error = QStringLiteral("LibreOffice завершил работу без создания результата.");
                    return false;
                }
            } else if (QFileInfo(produced).absoluteFilePath().compare(QFileInfo(stagedOut).absoluteFilePath(), Qt::CaseInsensitive) != 0) {
                QFile::remove(stagedOut);
                QFile::rename(produced, stagedOut);
            }
        } else {
            const bool isExcel = (srcExt == QLatin1String("xlsx") || srcExt == QLatin1String("xlsm"));
            const int fmtCode = isExcel ? (fmt == QLatin1String("pdf") ? 57 : 51)
                                        : (fmt == QLatin1String("pdf") ? 17 : 16);
            QString comErr;
            if (!AiCadOfficeEngine::convertOfficeToFile(req.sourcePath, stagedOut, isExcel, fmtCode, false, &comErr)) {
                if (!AiToolCancellation::isCancelled() && req.allowNativeFallback && canUseNativeQt) {
                    AiNativeOfficeRenderResult nRes;
                    if (AiNativeOfficeRenderer::renderToPdf(req.sourcePath, stagedOut, nRes)) {
                        resOut.backendUsed = QStringLiteral("native_qt");
                        resOut.degradationNote = QStringLiteral("MS Office COM завершился с ошибкой (%1); выполнен откат на встроенный C++/Qt рендерер (native_qt).").arg(comErr);
                    } else {
                        resOut.reasonCode = QStringLiteral("conversion_failed");
                        resOut.error = comErr;
                        return false;
                    }
                } else {
                    if (AiToolCancellation::isCancelled()) {
                        resOut.reasonCode = QStringLiteral("cancelled");
                        resOut.ownProcessTerminated = true;
                    } else if (comErr.contains(QStringLiteral("ожидания"), Qt::CaseInsensitive)) {
                        resOut.reasonCode = QStringLiteral("timeout");
                        resOut.ownProcessTerminated = true;
                    } else {
                        resOut.reasonCode = QStringLiteral("conversion_failed");
                    }
                    resOut.error = comErr;
                    return false;
                }
            }
        }
        }
    }

    QDir().mkpath(QFileInfo(req.outputPath).absolutePath());
    if (req.overwriteDest && QFileInfo::exists(req.outputPath)) {
        QFile::remove(req.outputPath);
    }
    if (!QFile::copy(stagedOut, req.outputPath)) {
        resOut.reasonCode = QStringLiteral("conversion_failed");
        resOut.error = QStringLiteral("Не удалось скопировать результат конвертации в '%1'.").arg(req.outputPath);
        return false;
    }

    resOut.ok = true;
    resOut.reasonCode = QStringLiteral("ok");
    return true;
}
