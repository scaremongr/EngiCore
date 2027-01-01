#include "AiQualityReportUtils.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace {

QString esc(const QString &s)
{
    return s.toHtmlEscaped();
}

QString fmtPctDelta(double afterPct, double beforePct, bool lowerIsBetter, int *scoreOut)
{
    const double d = afterPct - beforePct;
    const QString sign = d > 0.05 ? QStringLiteral("+") : QString();
    if (scoreOut) {
        if (std::fabs(d) >= 5.0) {
            const bool better = lowerIsBetter ? (d < 0.0) : (d > 0.0);
            *scoreOut += better ? 1 : -1;
        }
    }
    return QStringLiteral("%1%2 п.п.").arg(sign).arg(d, 0, 'f', 1);
}

QString fmtDurationSec(qint64 ms)
{
    if (ms <= 0) return QStringLiteral("—");
    if (ms < 1000) return QStringLiteral("%1 мс").arg(ms);
    return QStringLiteral("%1 с").arg(static_cast<double>(ms) / 1000.0, 0, 'f', 1);
}

QString buildInlineSvgTrend(const QList<AiQualityDailyPoint> &points)
{
    if (points.isEmpty()) {
        return QStringLiteral("<p class='muted'>Нет ежедневных данных для графика.</p>");
    }
    qint64 maxSum = 1;
    for (const auto &pt : points) {
        const qint64 s = pt.positive + pt.unrated + pt.negativeAfterSuccess + pt.negativeOther;
        if (s > maxSum) maxSum = s;
    }
    const int svgW = 720;
    const int svgH = 120;
    const int padL = 10;
    const int padR = 10;
    const int padT = 16;
    const int padB = 22;
    const int plotW = svgW - padL - padR;
    const int plotH = svgH - padT - padB;
    const int n = points.size();
    const double slotW = static_cast<double>(plotW) / std::max(1, n);
    const double barW = std::max(4.0, std::min(32.0, slotW * 0.72));

    QString svg;
    svg += QStringLiteral("<svg viewBox='0 0 %1 %2' class='trend-svg' role='img' aria-label='Тренд по дням'>")
               .arg(svgW).arg(svgH);
    svg += QStringLiteral("<line x1='%1' y1='%2' x2='%3' y2='%2' stroke='#cbd5e1' stroke-width='1'/>")
               .arg(padL).arg(padT + plotH).arg(svgW - padR);

    for (int i = 0; i < n; ++i) {
        const auto &pt = points.at(i);
        const double cx = padL + i * slotW + slotW * 0.5;
        const double x = cx - barW * 0.5;
        double yBottom = padT + plotH;

        auto drawSeg = [&](qint64 val, const char *color, const char *label) {
            if (val <= 0) return;
            const double h = std::max(2.0, static_cast<double>(val) / static_cast<double>(maxSum) * plotH);
            const double y = yBottom - h;
            svg += QStringLiteral("<rect x='%1' y='%2' width='%3' height='%4' fill='%5' rx='1'>"
                                  "<title>%6: %7 — %8</title></rect>")
                       .arg(x, 0, 'f', 1).arg(y, 0, 'f', 1).arg(barW, 0, 'f', 1).arg(h, 0, 'f', 1)
                       .arg(QLatin1String(color), esc(pt.dayUtc), QString::fromUtf8(label))
                       .arg(val);
            yBottom = y;
        };
        drawSeg(pt.positive, "#22c55e", "Полезно");
        drawSeg(pt.unrated, "#94a3b8", "Без оценки");
        drawSeg(pt.negativeOther, "#f59e0b", "Сбой/прочее");
        drawSeg(pt.negativeAfterSuccess, "#ef4444", "Жалоба после успеха");

        if (pt.guiStalls > 0) {
            svg += QStringLiteral("<circle cx='%1' cy='%2' r='3' fill='#a855f7'>"
                                  "<title>%3: зависаний GUI — %4</title></circle>")
                       .arg(cx, 0, 'f', 1).arg(std::max(5.0, yBottom - 5.0), 0, 'f', 1)
                       .arg(esc(pt.dayUtc)).arg(pt.guiStalls);
        }
    }
    svg += QStringLiteral("<text x='%1' y='%2' font-size='10' fill='#64748b'>%3</text>")
               .arg(padL).arg(svgH - 5).arg(esc(points.first().dayUtc));
    if (n > 1) {
        svg += QStringLiteral("<text x='%1' y='%2' font-size='10' text-anchor='end' fill='#64748b'>%3</text>")
                   .arg(svgW - padR).arg(svgH - 5).arg(esc(points.last().dayUtc));
    }
    svg += QStringLiteral("</svg>");
    return svg;
}

} // namespace

QString AiQualityReportUtils::sanitizeModelTag(const QString &rawModelId)
{
    QString s = rawModelId.trimmed();
    if (s.isEmpty()) return QStringLiteral("unknown");
    // Strip URL query/credentials if someone pasted an endpoint into model name
    const int qIdx = s.indexOf(QLatin1Char('?'));
    if (qIdx >= 0) s = s.left(qIdx);
    const int atIdx = s.lastIndexOf(QLatin1Char('@'));
    if (atIdx >= 0) s = s.mid(atIdx + 1);

    QString out;
    out.reserve(qMin<int>(64, s.size()));
    bool lastSep = false;
    for (const QChar ch : std::as_const(s)) {
        const ushort u = ch.unicode();
        const bool isAsciiAlnum = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9');
        if (isAsciiAlnum) {
            out.append(ch);
            lastSep = false;
        } else if (u == '.' || u == '_' || u == '-') {
            if (!out.isEmpty() && !lastSep) {
                out.append(ch);
                lastSep = (u == '-');
            }
        } else if (!out.isEmpty() && !lastSep) {
            out.append(QLatin1Char('-'));
            lastSep = true;
        }
        if (out.size() >= 64) break;
    }
    while (out.endsWith(QLatin1Char('-')) || out.endsWith(QLatin1Char('.')) || out.endsWith(QLatin1Char('_'))) {
        out.chop(1);
    }
    static const QRegularExpression kDimRe(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$"));
    if (out.isEmpty() || !kDimRe.match(out).hasMatch()) {
        return QStringLiteral("unknown");
    }
    return out;
}

QString AiQualityReportUtils::reasonLabelRu(const QString &reasonCode)
{
    if (reasonCode == QLatin1String("incorrect")) return QStringLiteral("Неверный результат");
    if (reasonCode == QLatin1String("incomplete")) return QStringLiteral("Неполный ответ");
    if (reasonCode == QLatin1String("missing_files")) return QStringLiteral("Не хватает файлов");
    if (reasonCode == QLatin1String("slow")) return QStringLiteral("Медленно");
    if (reasonCode == QLatin1String("freeze")) return QStringLiteral("Зависание");
    if (reasonCode == QLatin1String("misunderstood")) return QStringLiteral("Не понял задачу");
    if (reasonCode == QLatin1String("other")) return QStringLiteral("Другое");
    if (reasonCode == QLatin1String("none")) return QStringLiteral("—");
    return reasonCode;
}

QString AiQualityReportUtils::deliveryBadgeRu(const QString &delivery, const QString &verificationStatus)
{
    if (delivery == QLatin1String("verified_delivery")) {
        return QStringLiteral("Файл · проверен ✓");
    }
    if (delivery == QLatin1String("error")) {
        return QStringLiteral("Сбой ✕");
    }
    if (delivery == QLatin1String("draft")) {
        return QStringLiteral("Черновик");
    }
    if (delivery == QLatin1String("partial_result")) {
        return QStringLiteral("Частично");
    }
    if (delivery == QLatin1String("answer")) {
        if (verificationStatus == QLatin1String("verified")) return QStringLiteral("Ответ · проверен ✓");
        if (verificationStatus == QLatin1String("unverified")) return QStringLiteral("Ответ · не пров.");
        if (verificationStatus == QLatin1String("failed")) return QStringLiteral("Ответ · сбой пров.");
        return QStringLiteral("Ответ");
    }
    return verificationStatus.isEmpty() ? delivery : QStringLiteral("%1 / %2").arg(delivery, verificationStatus);
}

QString AiQualityReportUtils::operationLabelRu(const QString &opClass)
{
    if (opClass == QLatin1String("chat_only") || opClass.isEmpty()) return QStringLiteral("Чат");
    if (opClass == QLatin1String("dwg")) return QStringLiteral("DWG/DXF");
    if (opClass == QLatin1String("pdf")) return QStringLiteral("PDF");
    if (opClass == QLatin1String("word")) return QStringLiteral("Word");
    if (opClass == QLatin1String("excel")) return QStringLiteral("Excel");
    if (opClass == QLatin1String("file")) return QStringLiteral("Файл");
    if (opClass == QLatin1String("host_db")) return QStringLiteral("БД хоста");
    return opClass;
}

QString AiQualityReportUtils::outcomeSignalLabelRu(const QString &outcomeCode)
{
    if (outcomeCode == QLatin1String("plan_staged")) return QStringLiteral("План ожидает");
    if (outcomeCode == QLatin1String("plan_approved")) return QStringLiteral("План применён ✓");
    if (outcomeCode == QLatin1String("plan_discarded")) return QStringLiteral("План отклонён ✕");
    if (outcomeCode == QLatin1String("plan_abandoned")) return QStringLiteral("План брошен");
    if (outcomeCode == QLatin1String("artifact_opened")) return QStringLiteral("Файл открыт ✓");
    if (outcomeCode == QLatin1String("turn_undone")) return QStringLiteral("Ход отменён ↶");
    return QStringLiteral("—");
}

QString AiQualityReportUtils::formatBuildComparison(const AiQualityBuildSummary &a,
                                                    const AiQualityBuildSummary &b,
                                                    bool includeRuntime,
                                                    int *calloutKindOut)
{
    const QString labelA = a.buildId.isEmpty() ? QStringLiteral("Все сборки (A)") : a.buildId;
    const QString labelB = b.buildId.isEmpty() ? QStringLiteral("Сборка B") : b.buildId;
    const bool smallSample = (a.ratedAnswers < 10 || b.ratedAnswers < 10);

    if (a.ratedAnswers <= 0 && b.ratedAnswers <= 0) {
        if (calloutKindOut) *calloutKindOut = 2; // Warn
        return QStringLiteral("Сравнение %1 vs %2: недостаточно оценок (н/д, 0 оценок).")
            .arg(labelA, labelB);
    }

    int score = 0;
    QStringList parts;
    parts << QStringLiteral("Сравнение %1 vs %2:").arg(labelA, labelB);

    if (a.ratedAnswers > 0 && b.ratedAnswers > 0) {
        const double compPctA = 100.0 * static_cast<double>(a.negativeAfterSuccess) / static_cast<double>(a.ratedAnswers);
        const double compPctB = 100.0 * static_cast<double>(b.negativeAfterSuccess) / static_cast<double>(b.ratedAnswers);
        parts << QStringLiteral("жалоб после успеха %1% → %2% (%3)")
                     .arg(compPctB, 0, 'f', 1).arg(compPctA, 0, 'f', 1)
                     .arg(fmtPctDelta(compPctA, compPctB, true, &score));
    } else {
        parts << QStringLiteral("оценок %1 vs %2 (для Δ% недостаточно данных)")
                     .arg(b.ratedAnswers).arg(a.ratedAnswers);
    }

    if (a.fileDeliveries > 0 && b.fileDeliveries > 0) {
        const double verPctA = 100.0 * static_cast<double>(a.verifiedDeliveries) / static_cast<double>(a.fileDeliveries);
        const double verPctB = 100.0 * static_cast<double>(b.verifiedDeliveries) / static_cast<double>(b.fileDeliveries);
        parts << QStringLiteral("проверено выдач %1% → %2% (%3)")
                     .arg(verPctB, 0, 'f', 1).arg(verPctA, 0, 'f', 1)
                     .arg(fmtPctDelta(verPctA, verPctB, false, &score));
    }

    parts << QStringLiteral("оценок %1 (%2) vs %3 (%4)")
                 .arg(a.ratedAnswers).arg(labelA)
                 .arg(b.ratedAnswers).arg(labelB);

    if (includeRuntime) {
        const qint64 dStall = a.guiStalls - b.guiStalls;
        const qint64 dErr = a.technicalErrors - b.technicalErrors;
        parts << QStringLiteral("зависания GUI %1%2 · тех. ошибки %3%4")
                     .arg(dStall > 0 ? QStringLiteral("+") : QString()).arg(dStall)
                     .arg(dErr > 0 ? QStringLiteral("+") : QString()).arg(dErr);
    }
    if (smallSample) {
        parts << QStringLiteral("малая выборка (<10 оц.)");
    }

    if (calloutKindOut) {
        if (smallSample) *calloutKindOut = 2; // Warn
        else if (score > 0) *calloutKindOut = 1; // Success
        else if (score < 0) *calloutKindOut = 3; // Danger
        else *calloutKindOut = 0; // Info
    }
    return parts.join(QStringLiteral(" · "));
}

QString AiQualityReportUtils::formatIncidentDetailHtml(const AiQualityIncidentItem &item, bool dark)
{
    const QString bg = dark ? QStringLiteral("#0f172a") : QStringLiteral("#ffffff");
    const QString fg = dark ? QStringLiteral("#e2e8f0") : QStringLiteral("#0f172a");
    const QString muted = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#475569");
    const QString codeBg = dark ? QStringLiteral("#1e293b") : QStringLiteral("#f8fafc");
    const QString bd = dark ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
    const QString warnBg = dark ? QStringLiteral("#451a03") : QStringLiteral("#fffbeb");
    const QString warnBd = dark ? QStringLiteral("#d97706") : QStringLiteral("#f59e0b");
    const QString warnFg = dark ? QStringLiteral("#fde68a") : QStringLiteral("#92400e");
    const QString okFg = dark ? QStringLiteral("#4ade80") : QStringLiteral("#15803d");
    const QString errFg = dark ? QStringLiteral("#f87171") : QStringLiteral("#b91c1c");
    const QString pillBg = dark ? QStringLiteral("#1e3a8a") : QStringLiteral("#dbeafe");
    const QString pillFg = dark ? QStringLiteral("#bfdbfe") : QStringLiteral("#1e40af");

    QString html = QStringLiteral("<div style='background:%1;color:%2;font-size:8.8pt;line-height:1.4;'>")
                       .arg(bg, fg);

    QStringList meta;
    if (!item.receivedAtUtc.isEmpty()) meta << QStringLiteral("<b>%1</b>").arg(esc(item.receivedAtUtc));
    else if (!item.dayUtc.isEmpty()) meta << QStringLiteral("<b>%1</b>").arg(esc(item.dayUtc));
    if (!item.buildId.isEmpty()) meta << esc(item.buildId);
    if (!item.userLogin.isEmpty()) meta << QStringLiteral("польз.: <b>%1</b>").arg(esc(item.userLogin));
    const QString effModel = !item.modelId.isEmpty() ? item.modelId : item.modelTag;
    if (!effModel.isEmpty() && effModel != QLatin1String("unknown")) {
        meta << QStringLiteral("модель: <b>%1</b>").arg(esc(effModel));
    }
    if (!item.executionMode.isEmpty() && item.executionMode != QLatin1String("unknown")) {
        meta << esc(item.executionMode);
    }
    if (!item.reasoningEffort.isEmpty() && item.reasoningEffort != QLatin1String("unknown")) {
        meta << QStringLiteral("рассужд.: %1").arg(esc(item.reasoningEffort));
    }
    html += QStringLiteral("<div style='margin-bottom:4px;'>%1</div>").arg(meta.join(QStringLiteral(" · ")));

    QStringList ctx;
    const QString reasonDisp = (item.rating == QLatin1String("unrated") &&
                                (item.reason.isEmpty() || item.reason == QLatin1String("none")))
        ? QStringLiteral("Авто: сбой / аномалия")
        : reasonLabelRu(item.reason);
    ctx << QStringLiteral("Причина: <b style='color:%1;'>%2</b>").arg(errFg, esc(reasonDisp));
    ctx << QStringLiteral("Выдача: %1").arg(esc(deliveryBadgeRu(item.delivery, item.verificationStatus)));
    ctx << QStringLiteral("Операция: %1").arg(esc(operationLabelRu(item.operationClass)));
    if (!item.outcomeSignal.isEmpty() && item.outcomeSignal != QLatin1String("none")) {
        ctx << QStringLiteral("Действие: <b>%1</b>").arg(esc(outcomeSignalLabelRu(item.outcomeSignal)));
    }
    if (item.projectId > 0) ctx << QStringLiteral("Проект: <b>#%1</b>").arg(item.projectId);
    if (item.plotId > 0) ctx << QStringLiteral("Документ: <b>#%1</b>").arg(item.plotId);
    if (!item.fileName.isEmpty()) ctx << QStringLiteral("Файл: <b>%1</b>").arg(esc(item.fileName));
    if (item.dlpRedacted) {
        ctx << QStringLiteral("<span style='background:%1;color:%2;padding:1px 5px;border-radius:3px;'>DLP-маскировано</span>")
                   .arg(pillBg, pillFg);
    }
    html += QStringLiteral("<div style='color:%1;font-size:8.4pt;margin-bottom:4px;'>%2</div>")
                .arg(muted, ctx.join(QStringLiteral(" · ")));

    // W7 Runtime correlation strip (run_id, turn_ms, ttft_ms, tokens, compactions, max GUI stall)
    QStringList w7Parts;
    if (!item.w7RunId.isEmpty()) w7Parts << QStringLiteral("W7 run: <code>%1</code>").arg(esc(item.w7RunId));
    if (item.turnMs > 0) w7Parts << QStringLiteral("ход: <b>%1</b>").arg(esc(fmtDurationSec(item.turnMs)));
    if (item.ttftMs > 0) w7Parts << QStringLiteral("TTFT: <b>%1</b>").arg(esc(fmtDurationSec(item.ttftMs)));
    if (item.promptTokens > 0 || item.completionTokens > 0) {
        w7Parts << QStringLiteral("токены: %1 / %2").arg(item.promptTokens).arg(item.completionTokens);
    }
    if (item.compactionCount > 0) {
        w7Parts << QStringLiteral("сжатий контекста: %1").arg(item.compactionCount);
    }
    if (item.maxGuiStallMs > 0) {
        const QString stCol = item.maxGuiStallMs >= 350 ? errFg : muted;
        w7Parts << QStringLiteral("пик GUI: <b style='color:%1;'>%2 мс</b>").arg(stCol).arg(item.maxGuiStallMs);
    }
    if (!w7Parts.isEmpty()) {
        html += QStringLiteral("<div style='color:%1;font-size:8.2pt;margin-bottom:6px;'>Телеметрия хода (W7): %2</div>")
                    .arg(muted, w7Parts.join(QStringLiteral(" · ")));
    }

    if (!item.userComment.trimmed().isEmpty()) {
        html += QStringLiteral("<div style='background:%1;border-left:3px solid %2;color:%3;padding:5px 8px;margin:4px 0 6px 0;'>"
                               "<b>Комментарий / причина захвата:</b> %4</div>")
                    .arg(warnBg, warnBd, warnFg, esc(item.userComment.trimmed()));
    }

    const QString termErr = item.diagnosticJson.value(QStringLiteral("terminal_error")).toString().trimmed();
    const QString termState = item.diagnosticJson.value(QStringLiteral("terminal_state")).toString().trimmed();
    const QString capTrig = item.diagnosticJson.value(QStringLiteral("capture_trigger")).toString().trimmed();
    if (!termErr.isEmpty() || (!termState.isEmpty() && termState != QLatin1String("completed"))) {
        const QString errBoxBg = dark ? QStringLiteral("#3b0d0d") : QStringLiteral("#fef2f2");
        html += QStringLiteral("<div style='background:%1;border-left:3px solid %2;color:%2;padding:6px 8px;margin:4px 0 6px 0;'>"
                               "<b>Аварийное состояние раннера (%3%4):</b><br>%5</div>")
                    .arg(errBoxBg, errFg,
                         esc(termState.isEmpty() ? QStringLiteral("failed") : termState),
                         capTrig.isEmpty() ? QString() : QStringLiteral(" · ") + esc(capTrig),
                         esc(termErr.isEmpty() ? QStringLiteral("Ход не завершился штатно.") : termErr));
    }

    if (!item.toolTrace.isEmpty()) {
        html += QStringLiteral("<div style='margin-top:6px;font-weight:bold;'>Трасса инструментов с входным и выходным JSON (%1):</div>")
                    .arg(item.toolTrace.size());
        for (int ti = 0; ti < item.toolTrace.size(); ++ti) {
            const QJsonObject to = item.toolTrace.at(ti).toObject();
            const QString tName = to.value(QStringLiteral("tool")).toString();
            const bool tOk = to.value(QStringLiteral("ok")).toBool(true);
            const qint64 tMs = to.value(QStringLiteral("ms")).toInteger(0);
            const QString tErrCode = to.value(QStringLiteral("error_code")).toString();
            const QString tErrFull = to.value(QStringLiteral("error")).toString();
            const QString stepId = to.value(QStringLiteral("step_id")).toString();

            html += QStringLiteral("<div style='border:1px solid %1;border-radius:4px;padding:5px 7px;margin:4px 0;background:%2;'>"
                                   "<div><b>#%3</b> <code>%4</code>%5 · <b style='color:%6;'>%7</b> · %8 мс%9</div>")
                        .arg(tOk ? bd : errFg, codeBg)
                        .arg(ti + 1)
                        .arg(esc(tName),
                             stepId.isEmpty() ? QString() : QStringLiteral(" <span style='color:%1;'>(%2)</span>").arg(muted, esc(stepId)),
                             tOk ? okFg : errFg,
                             tOk ? QStringLiteral("OK") : QStringLiteral("ОШИБКА"),
                             QString::number(tMs),
                             tErrCode.isEmpty() ? QString() : QStringLiteral(" · <span style='color:%1;'>%2</span>").arg(errFg, esc(tErrCode)));

            if (!tErrFull.trimmed().isEmpty() && tErrFull.trimmed() != tErrCode.trimmed()) {
                html += QStringLiteral("<div style='color:%1;font-size:8.1pt;margin-top:2px;'><b>Ошибка:</b> %2</div>")
                            .arg(errFg, esc(tErrFull.trimmed()));
            }
            if (to.contains(QStringLiteral("input_args"))) {
                const QString inJson = QString::fromUtf8(
                    QJsonDocument(to.value(QStringLiteral("input_args")).toObject()).toJson(QJsonDocument::Indented)).trimmed();
                if (!inJson.isEmpty()) {
                    html += QStringLiteral("<div style='color:%1;font-size:7.9pt;margin-top:3px;'>Входные параметры (input JSON):</div>"
                                           "<pre style='white-space:pre-wrap;margin:1px 0 3px 0;font-size:7.9pt;'>%2</pre>")
                                .arg(muted, esc(inJson));
                }
            }
            if (to.contains(QStringLiteral("raw_args"))) {
                const QString rawJson = QString::fromUtf8(
                    QJsonDocument(to.value(QStringLiteral("raw_args")).toObject()).toJson(QJsonDocument::Compact)).trimmed();
                if (!rawJson.isEmpty()) {
                    html += QStringLiteral("<div style='color:%1;font-size:7.8pt;'>Сырые аргументы модели (до нормализации): <code>%2</code></div>")
                                .arg(muted, esc(rawJson));
                }
            }
            if (to.contains(QStringLiteral("output_result"))) {
                const QString outJson = QString::fromUtf8(
                    QJsonDocument(to.value(QStringLiteral("output_result")).toObject()).toJson(QJsonDocument::Indented)).trimmed();
                if (!outJson.isEmpty()) {
                    html += QStringLiteral("<div style='color:%1;font-size:7.9pt;margin-top:3px;'>Выходной результат (output JSON):</div>"
                                           "<pre style='white-space:pre-wrap;margin:1px 0 1px 0;font-size:7.9pt;'>%2</pre>")
                                .arg(muted, esc(outJson));
                }
            }
            html += QStringLiteral("</div>");
        }
    }

    const QJsonObject ledgerObj = item.diagnosticJson.value(QStringLiteral("verification_ledger")).toObject();
    const QJsonArray ledgerRecs = ledgerObj.value(QStringLiteral("records")).toArray();
    if (!ledgerRecs.isEmpty()) {
        html += QStringLiteral("<div style='margin-top:6px;font-weight:bold;'>Реестр проверки файлов (%1):</div>"
                               "<pre style='white-space:pre-wrap;background:%2;border:1px solid %3;"
                               "padding:5px 7px;margin:2px 0 6px 0;font-size:8pt;'>")
                    .arg(ledgerRecs.size()).arg(codeBg, bd);
        QStringList lLines;
        for (const QJsonValue &rv : ledgerRecs) {
            const QJsonObject ro = rv.toObject();
            const QString tk = ro.value(QStringLiteral("target_key")).toString();
            const QJsonObject outO = ro.value(QStringLiteral("outcome")).toObject();
            const bool passed = outO.value(QStringLiteral("passed")).toBool(false);
            const bool stale = ro.value(QStringLiteral("stale")).toBool(false);
            const QString stReason = ro.value(QStringLiteral("stale_reason")).toString();
            const QString st = stale
                ? QStringLiteral("STALE (%1)").arg(stReason)
                : (passed ? QStringLiteral("VERIFIED") : outO.value(QStringLiteral("status")).toString());
            lLines << QStringLiteral("• %1 [%2] → %3").arg(tk, ro.value(QStringLiteral("tool_name")).toString(), st);
        }
        html += esc(lLines.join(QLatin1Char('\n'))) + QStringLiteral("</pre>");
    }

    const QJsonArray stallArr = item.diagnosticJson.value(QStringLiteral("gui_stalls")).toArray();
    if (!stallArr.isEmpty()) {
        QStringList sLines;
        for (const QJsonValue &sv : stallArr) {
            const QJsonObject so = sv.toObject();
            sLines << QStringLiteral("• %1 мс — %2 (%3)")
                          .arg(so.value(QStringLiteral("stall_ms")).toInteger())
                          .arg(so.value(QStringLiteral("active_operation")).toString(),
                               so.value(QStringLiteral("ts")).toString());
        }
        html += QStringLiteral("<div style='margin-top:6px;font-weight:bold;'>Зависания GUI за ход (%1):</div>"
                               "<pre style='white-space:pre-wrap;background:%2;border:1px solid %3;"
                               "padding:5px 7px;margin:2px 0 6px 0;font-size:8pt;'>%4</pre>")
                    .arg(stallArr.size()).arg(codeBg, bd, esc(sLines.join(QLatin1Char('\n'))));
    }

    const QJsonArray fullMsgs = item.diagnosticJson.value(QStringLiteral("messages")).toArray();
    if (!fullMsgs.isEmpty()) {
        html += QStringLiteral("<div style='margin-top:6px;font-weight:bold;'>Полный ход диалога (%1 шагов):</div>")
                    .arg(fullMsgs.size());
        for (int mi = 0; mi < fullMsgs.size(); ++mi) {
            const QJsonObject mo = fullMsgs.at(mi).toObject();
            const QString role = mo.value(QStringLiteral("role")).toString();
            const QString contentTxt = mo.value(QStringLiteral("content")).isString()
                ? mo.value(QStringLiteral("content")).toString().trimmed()
                : QString::fromUtf8(QJsonDocument(mo.value(QStringLiteral("content")).toObject()).toJson(QJsonDocument::Compact)).trimmed();
            const QString reasTxt = mo.value(QStringLiteral("reasoning")).toString().trimmed();
            const QJsonArray tcs = mo.value(QStringLiteral("tool_calls")).toArray();
            QString body;
            if (!reasTxt.isEmpty()) body += QStringLiteral("[Рассуждение] ") + reasTxt + QLatin1Char('\n');
            if (!contentTxt.isEmpty()) body += contentTxt + QLatin1Char('\n');
            if (!tcs.isEmpty()) {
                body += QStringLiteral("[Вызовы инструментов] ")
                      + QString::fromUtf8(QJsonDocument(tcs).toJson(QJsonDocument::Compact));
            }
            body = body.trimmed();
            if (body.isEmpty()) continue;
            html += QStringLiteral("<div style='margin:3px 0;'><span style='color:%1;font-weight:bold;font-size:8pt;'>"
                                   "[%2] %3:</span>"
                                   "<pre style='white-space:pre-wrap;background:%4;border:1px solid %5;"
                                   "padding:4px 6px;margin:1px 0 3px 0;font-size:8pt;'>%6</pre></div>")
                        .arg(muted).arg(mi + 1).arg(esc(role.toUpper()), codeBg, bd, esc(body));
        }
    } else {
        if (!item.promptExcerpt.trimmed().isEmpty()) {
            html += QStringLiteral("<div style='margin-top:6px;font-weight:bold;'>Запрос пользователя (фрагмент):</div>"
                                   "<pre style='white-space:pre-wrap;background:%1;border:1px solid %2;"
                                   "padding:5px 7px;margin:2px 0 6px 0;font-size:8.3pt;'>%3</pre>")
                        .arg(codeBg, bd, esc(item.promptExcerpt.trimmed()));
        }

        if (!item.answerExcerpt.trimmed().isEmpty()) {
            html += QStringLiteral("<div style='margin-top:6px;font-weight:bold;'>Ответ ИИ (фрагмент):</div>"
                                   "<pre style='white-space:pre-wrap;background:%1;border:1px solid %2;"
                                   "padding:5px 7px;margin:2px 0 4px 0;font-size:8.3pt;'>%3</pre>")
                        .arg(codeBg, bd, esc(item.answerExcerpt.trimmed()));
        }
    }

    if (item.userComment.trimmed().isEmpty() && item.toolTrace.isEmpty()
        && item.promptExcerpt.trimmed().isEmpty() && item.answerExcerpt.trimmed().isEmpty()
        && item.diagnosticJson.isEmpty() && w7Parts.isEmpty()) {
        html += QStringLiteral("<div style='color:%1;font-style:italic;'>Дополнительный контекст не приложен.</div>")
                    .arg(muted);
    }
    html += QStringLiteral("</div>");
    return html;
}

QJsonObject AiQualityReportUtils::buildFullDiagnosticPackageJson(const AiQualityIncidentItem &item)
{
    return QJsonObject{
        {QStringLiteral("schema"), QStringLiteral("ai_incident_diagnostic_package_v1")},
        {QStringLiteral("package_type"), QStringLiteral("aicore_w8_diagnostic_blackbox")},
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("answer_id"), item.answerId},
        {QStringLiteral("day_utc"), item.dayUtc},
        {QStringLiteral("received_at_utc"), item.receivedAtUtc},
        {QStringLiteral("revision"), item.revision},
        {QStringLiteral("build_id"), item.buildId},
        {QStringLiteral("aicore_build_id"), item.aicoreBuildId},
        {QStringLiteral("operation_class"), item.operationClass},
        {QStringLiteral("provider_type"), item.providerType},
        {QStringLiteral("runner_type"), item.runnerType},
        {QStringLiteral("delivery"), item.delivery},
        {QStringLiteral("verification_status"), item.verificationStatus},
        {QStringLiteral("rating"), item.rating},
        {QStringLiteral("reason"), item.reason},
        {QStringLiteral("outcome_signal"), item.outcomeSignal},
        {QStringLiteral("user_login"), item.userLogin},
        {QStringLiteral("model_tag"), item.modelTag},
        {QStringLiteral("model_id"), item.modelId},
        {QStringLiteral("execution_mode"), item.executionMode},
        {QStringLiteral("reasoning_effort"), item.reasoningEffort},
        {QStringLiteral("project_id"), item.projectId},
        {QStringLiteral("plot_id"), item.plotId},
        {QStringLiteral("file_name"), item.fileName},
        {QStringLiteral("session_id"), item.sessionId},
        {QStringLiteral("dlp_redacted"), item.dlpRedacted},
        {QStringLiteral("comment"), item.userComment},
        {QStringLiteral("w7_run_id"), item.w7RunId},
        {QStringLiteral("turn_ms"), item.turnMs},
        {QStringLiteral("ttft_ms"), item.ttftMs},
        {QStringLiteral("prompt_tokens"), item.promptTokens},
        {QStringLiteral("completion_tokens"), item.completionTokens},
        {QStringLiteral("compaction_count"), item.compactionCount},
        {QStringLiteral("max_gui_stall_ms"), item.maxGuiStallMs},
        {QStringLiteral("prompt_excerpt"), item.promptExcerpt},
        {QStringLiteral("answer_excerpt"), item.answerExcerpt},
        {QStringLiteral("tool_trace"), item.toolTrace},
        {QStringLiteral("diagnostic_blackbox"), item.diagnosticJson}
    };
}

QJsonObject AiQualityReportUtils::buildEvalCaseJsonFromIncident(const AiQualityIncidentItem &item)
{
    const QString dayCompact = QString(item.dayUtc).remove(QLatin1Char('-')).trimmed();
    const QString idTail = !item.answerId.isEmpty() ? item.answerId.left(8) : QStringLiteral("case");
    const QString caseId = QStringLiteral("w8_inc_%1_%2")
                               .arg(dayCompact.isEmpty() ? QStringLiteral("local") : dayCompact, idTail);

    QString category = QStringLiteral("Пользовательский");
    bool expectDwg = false;
    bool expectDocx = false;
    bool expectXlsx = false;
    bool expectPdf = false;
    const QString fnLower = item.fileName.trimmed().toLower();
    if (item.operationClass == QLatin1String("dwg") || fnLower.endsWith(QLatin1String(".dwg")) || fnLower.endsWith(QLatin1String(".dxf"))) {
        category = QStringLiteral("DWG");
        expectDwg = true;
    } else if (item.operationClass == QLatin1String("word") || fnLower.endsWith(QLatin1String(".docx")) || fnLower.endsWith(QLatin1String(".doc"))) {
        category = QStringLiteral("Word");
        expectDocx = true;
    } else if (item.operationClass == QLatin1String("excel") || fnLower.endsWith(QLatin1String(".xlsx")) || fnLower.endsWith(QLatin1String(".xls"))) {
        category = QStringLiteral("Excel");
        expectXlsx = true;
    } else if (item.operationClass == QLatin1String("pdf") || fnLower.endsWith(QLatin1String(".pdf"))) {
        category = QStringLiteral("PDF/ИУЛ");
        expectPdf = true;
    }

    const QString effModel = !item.modelId.isEmpty() ? item.modelId : item.modelTag;
    const QString title = QStringLiteral("W8 · %1 · %2%3")
                              .arg(operationLabelRu(item.operationClass),
                                   reasonLabelRu(item.reason),
                                   effModel.isEmpty() || effModel == QLatin1String("unknown")
                                       ? QString()
                                       : QStringLiteral(" (%1)").arg(effModel));

    QStringList descParts;
    descParts << QStringLiteral("Регрессионный кейс из инцидента W8 (%1, выдача: %2).")
                     .arg(reasonLabelRu(item.reason), deliveryBadgeRu(item.delivery, item.verificationStatus));
    if (!item.userComment.trimmed().isEmpty()) {
        descParts << QStringLiteral("Комментарий инженера: %1").arg(item.userComment.trimmed());
    }
    if (!item.w7RunId.isEmpty()) {
        descParts << QStringLiteral("W7 run_id: %1").arg(item.w7RunId);
    }

    const QString promptText = item.promptExcerpt.trimmed().isEmpty()
        ? QStringLiteral("Воспроизведите задачу инженера (текст запроса не был приложен к карточке).")
        : item.promptExcerpt.trimmed();

    QStringList reqTools;
    QSet<QString> seenTools;
    for (const QJsonValue &tv : item.toolTrace) {
        const QJsonObject to = tv.toObject();
        const QString tn = to.value(QStringLiteral("tool")).toString().trimmed();
        if (!tn.isEmpty() && to.value(QStringLiteral("ok")).toBool(false) && !seenTools.contains(tn)) {
            seenTools.insert(tn);
            reqTools.append(tn);
        }
    }

    const qint64 maxElapsedMs = (item.reason == QLatin1String("slow") || item.reason == QLatin1String("freeze"))
        ? 60000
        : 0;

    return QJsonObject{
        {QStringLiteral("id"), caseId},
        {QStringLiteral("title"), title},
        {QStringLiteral("category"), category},
        {QStringLiteral("description"), descParts.join(QLatin1Char(' '))},
        {QStringLiteral("prompts"), QJsonArray{promptText}},
        {QStringLiteral("attach_files"), QJsonArray{}},
        {QStringLiteral("max_steps"), qMax<int>(10, item.toolTrace.size() + 4)},
        {QStringLiteral("expect_dwg"), expectDwg},
        {QStringLiteral("expect_docx"), expectDocx},
        {QStringLiteral("expect_xlsx"), expectXlsx},
        {QStringLiteral("expect_pdf"), expectPdf},
        {QStringLiteral("min_dwg_quality_score"), expectDwg ? 70 : 0},
        {QStringLiteral("max_dwg_rebuilds"), 0},
        {QStringLiteral("max_elapsed_ms"), static_cast<double>(maxElapsedMs)},
        {QStringLiteral("required_answer_substrings"), QJsonArray{}},
        {QStringLiteral("forbidden_answer_substrings"), QJsonArray{}},
        {QStringLiteral("required_tools"), QJsonArray::fromStringList(reqTools)}
    };
}

QString AiQualityReportUtils::buildSelfContainedHtmlReport(const AiQualityHtmlReportInput &in)
{
    const double complaintPct = in.ratedAnswers > 0
        ? (100.0 * static_cast<double>(in.negativeAnswers) / static_cast<double>(in.ratedAnswers))
        : 0.0;
    QString html = QStringLiteral(
        "<!doctype html><html lang='ru'><head><meta charset='utf-8'>"
        "<title>%1</title>"
        "<style>"
        "body{font-family:Segoe UI,Arial,sans-serif;max-width:1080px;margin:24px auto;padding:0 16px;color:#0f172a;background:#f8fafc;}"
        "h1{font-size:20px;margin:0 0 4px 0;} h2{font-size:15px;margin:20px 0 8px 0;}"
        ".muted{color:#64748b;font-size:12px;} .badge{display:inline-block;padding:2px 8px;border-radius:4px;font-size:11px;font-weight:600;}"
        ".b-red{background:#fee2e2;color:#991b1b;} .b-amber{background:#fef3c7;color:#92400e;} .b-green{background:#dcfce7;color:#166534;}"
        ".card{background:#fff;border:1px solid #cbd5e1;border-radius:8px;padding:12px 14px;margin:10px 0;}"
        ".kpis{display:flex;flex-wrap:wrap;gap:10px;} .kpi{flex:1 1 130px;background:#fff;border:1px solid #cbd5e1;border-radius:8px;padding:10px 12px;}"
        ".kpi .v{font-size:20px;font-weight:700;} .kpi .l{font-size:11px;color:#64748b;}"
        "table{width:100%;border-collapse:collapse;background:#fff;font-size:12px;}"
        "th,td{padding:6px 8px;border-bottom:1px solid #e2e8f0;text-align:left;vertical-align:top;}"
        "th{background:#f1f5f9;font-weight:600;} .trend-svg{width:100%;height:auto;display:block;}"
        "pre{white-space:pre-wrap;font-size:11px;}"
        "</style></head><body>")
                       .arg(esc(in.title.isEmpty() ? QStringLiteral("Отчёт качества ИИ (W7/W8)") : in.title));

    html += QStringLiteral("<h1>%1</h1>").arg(esc(in.title.isEmpty() ? QStringLiteral("Отчёт качества ИИ (W7/W8)") : in.title));
    html += QStringLiteral("<div class='muted'>%1 · Окно: %2 дн. UTC · Сформировано: %3 · Режим: %4</div>")
                .arg(esc(in.subtitle))
                .arg(in.periodDays)
                .arg(esc(in.generatedUtc))
                .arg(in.includeIncidents
                         ? QStringLiteral("<span class='badge b-amber'>Полный отчёт с деталями</span>")
                         : QStringLiteral("<span class='badge b-green'>Обезличенные агрегаты</span>"));

    html += QStringLiteral("<div class='kpis' style='margin-top:12px;'>"
                           "<div class='kpi'><div class='v'>%1</div><div class='l'>Ответов</div></div>"
                           "<div class='kpi'><div class='v' style='color:#15803d;'>%2</div><div class='l'>Полезно</div></div>"
                           "<div class='kpi'><div class='v' style='color:#b91c1c;'>%3</div><div class='l'>Жалоб (%4% от %5)</div></div>"
                           "<div class='kpi'><div class='v'>%6</div><div class='l'>Без оценки</div></div>"
                           "<div class='kpi'><div class='v' style='color:#dc2626;'>%7</div><div class='l'>После успеха</div></div>")
                .arg(in.totalAnswers)
                .arg(in.positiveAnswers)
                .arg(in.negativeAnswers)
                .arg(in.ratedAnswers > 0 ? QString::number(complaintPct, 'f', 1) : QStringLiteral("н/д"))
                .arg(in.ratedAnswers)
                .arg(in.unratedAnswers)
                .arg(in.negativeAfterSuccess);
    if (in.includeRuntime) {
        html += QStringLiteral("<div class='kpi'><div class='v' style='color:#7e22ce;'>%1</div><div class='l'>Зависаний GUI</div></div>"
                               "<div class='kpi'><div class='v' style='color:#c2410c;'>%2</div><div class='l'>Тех. ошибок</div></div>")
                    .arg(in.guiStalls).arg(in.technicalFailed);
    }
    html += QStringLiteral("</div>");
    if (in.smallSample) {
        html += QStringLiteral("<div class='card' style='background:#fffbeb;border-color:#f59e0b;color:#92400e;'>"
                               "Малая выборка (&lt;10 оценок) — статистические выводы предварительные.</div>");
    }
    if (!in.comparisonText.trimmed().isEmpty()) {
        html += QStringLiteral("<div class='card'><b>Сравнение сборок:</b> %1</div>").arg(esc(in.comparisonText));
    }

    html += QStringLiteral("<h2>Тренд по дням</h2><div class='card'>%1"
                           "<div class='muted' style='margin-top:4px;'>"
                           "■ <span style='color:#22c55e;'>Полезно</span> · "
                           "■ <span style='color:#94a3b8;'>Без оценки</span> · "
                           "■ <span style='color:#f59e0b;'>Сбой/прочее</span> · "
                           "■ <span style='color:#ef4444;'>Жалоба после успеха</span> · "
                           "● <span style='color:#a855f7;'>Зависание GUI</span></div></div>")
                .arg(buildInlineSvgTrend(in.dailyPoints));

    if (!in.models.isEmpty()) {
        html += QStringLiteral("<h2>Сравнение моделей (W8)</h2>"
                               "<table><thead><tr><th>Модель</th><th>Ответов</th><th>Оценки (+ / −)</th>"
                               "<th>Планы (✓ / ✕ / брош.)</th><th>Ср. время / TTFT</th><th>Инструменты</th></tr></thead><tbody>");
        for (const auto &m : in.models) {
            const QString rateStr = m.ratedAnswers > 0
                ? QStringLiteral("+%1 / −%2").arg(m.positiveAnswers).arg(m.negativeAnswers)
                : QStringLiteral("нет оц.");
            const QString planStr = m.plansStaged > 0
                ? QStringLiteral("✓ %1 / ✕ %2 / бр. %3").arg(m.plansApproved).arg(m.plansDiscarded).arg(m.plansAbandoned)
                : QStringLiteral("—");
            const QString speedStr = m.avgTurnMs() > 0
                ? (m.avgTtftMs() > 0
                       ? QStringLiteral("%1 (TTFT %2)").arg(fmtDurationSec(m.avgTurnMs()), fmtDurationSec(m.avgTtftMs()))
                       : fmtDurationSec(m.avgTurnMs()))
                : QStringLiteral("—");
            const QString toolStr = m.toolCalls > 0
                ? QStringLiteral("%1 выз. · %2 ош.").arg(m.toolCalls).arg(m.toolErrors)
                : QStringLiteral("—");
            html += QStringLiteral("<tr><td><b>%1</b></td><td>%2</td><td>%3</td><td>%4</td><td>%5</td><td>%6</td></tr>")
                        .arg(esc(m.modelTag))
                        .arg(m.totalAnswers)
                        .arg(esc(rateStr), esc(planStr), esc(speedStr), esc(toolStr));
        }
        html += QStringLiteral("</tbody></table>");
    }

    html += QStringLiteral("<h2>Жалобы и проблемные выдачи (W8)</h2>");
    if (in.complaints.isEmpty()) {
        html += QStringLiteral("<div class='card muted'>Жалоб за выбранный период не зафиксировано.</div>");
    } else {
        html += QStringLiteral("<table><thead><tr><th>День UTC</th><th>Сборка</th><th>Операция</th>"
                               "<th>Выдача</th><th>Причина</th><th>Ответов</th></tr></thead><tbody>");
        for (const auto &c : in.complaints) {
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>%5</td><td><b>%6</b></td></tr>")
                        .arg(esc(c.dayUtc), esc(c.buildId), esc(operationLabelRu(c.operationClass)),
                             esc(deliveryBadgeRu(c.delivery, c.verificationStatus)),
                             esc(reasonLabelRu(c.reason)))
                        .arg(c.count);
        }
        html += QStringLiteral("</tbody></table>");
    }

    if (in.includeIncidents) {
        html += QStringLiteral("<h2>Детальные карточки инцидентов (%1)</h2>").arg(in.incidents.size());
        if (in.incidents.isEmpty()) {
            html += QStringLiteral("<div class='card muted'>Детальных карточек за выбранный период нет.</div>");
        } else {
            for (const auto &item : in.incidents) {
                html += QStringLiteral("<div class='card'>%1</div>").arg(formatIncidentDetailHtml(item, false));
            }
        }
    }

    html += QStringLiteral("</body></html>");
    return html;
}
