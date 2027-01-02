#include "AiTranscriptRenderer.h"
#include "AiHostBridge.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextList>
#include <QTextTable>
#include <QUrl>
#include <QUrlQuery>

namespace {

QString stripInlineMarkdownForPlainCell(QString s)
{
    static const QRegularExpression linkRe(R"(\[([^\]]+)\]\([^\)]+\))");
    s.replace(linkRe, QStringLiteral("\\1"));
    static const QRegularExpression boldRe(R"(\*\*([^*]+)\*\*)");
    s.replace(boldRe, QStringLiteral("\\1"));
    static const QRegularExpression codeRe(R"(`([^`]+)`)");
    s.replace(codeRe, QStringLiteral("\\1"));
    s.replace('\t', ' ');
    s.replace('\r', ' ');
    s.replace('\n', ' ');
    return s.trimmed();
}

bool isAbsoluteArtifactPath(const QString &raw)
{
    const QString p = raw.trimmed();
    if (p.isEmpty() || p.size() > 512) return false;
    if (p.contains(QLatin1String("://"))) return false;
    for (const QChar &ch : p) {
        if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n') ||
            ch == QLatin1Char('"') || ch == QLatin1Char('\'') ||
            ch == QLatin1Char('<') || ch == QLatin1Char('>') ||
            ch == QLatin1Char('|') || ch == QLatin1Char(';')) {
            return false;
        }
    }
    static const QRegularExpression absRe(
        QStringLiteral(R"(^(?:[A-Za-z]:[\\/]|\\\\[^\\]|/[^/\s]))"));
    if (!absRe.match(p).hasMatch()) return false;
    return AiTranscriptRenderer::isContextualArtifactExtension(QFileInfo(p).suffix().toLower());
}

QString extractLocalPathFromFileUrl(const QString &target)
{
    const QUrl u(target);
    QString local = u.toLocalFile();
    if (local.isEmpty() && target.startsWith(QLatin1String("file://"), Qt::CaseInsensitive)) {
        QString rest = target.mid(7);
        if (rest.startsWith(QLatin1Char('/'))) {
            rest = rest.mid(1);
        }
        local = QUrl::fromPercentEncoding(rest.toUtf8());
        if (!local.isEmpty() && !local.startsWith(QLatin1Char('/')) &&
            !(local.size() >= 3 && local.at(0).isLetter() && local.at(1) == QLatin1Char(':'))) {
            local.prepend(QLatin1Char('/'));
        }
    }
    if (local.size() >= 4 && local.at(0) == QLatin1Char('/') &&
        local.at(1).isLetter() && local.at(2) == QLatin1Char(':') &&
        (local.at(3) == QLatin1Char('/') || local.at(3) == QLatin1Char('\\'))) {
        local.remove(0, 1);
    }
    return local;
}

QString iconForArtifactExt(const QString &ext)
{
    const QString lower = ext.trimmed().toLower();
    if (lower == QLatin1String("dwg") || lower == QLatin1String("dxf") || lower == QLatin1String("svg")) {
        return QStringLiteral("📐");
    }
    if (lower == QLatin1String("ifc")) return QStringLiteral("🧊");
    if (lower == QLatin1String("pdf")) return QStringLiteral("📕");
    if (lower == QLatin1String("docx") || lower == QLatin1String("doc") || lower == QLatin1String("rtf")) {
        return QStringLiteral("📄");
    }
    if (lower == QLatin1String("xlsx") || lower == QLatin1String("xls")) return QStringLiteral("📊");
    if (lower == QLatin1String("md") || lower == QLatin1String("txt")) return QStringLiteral("📝");
    return QStringLiteral("📎");
}

QString contextualTipForExt(const QString &ext)
{
    const QString lower = ext.trimmed().toLower();
    if (lower == QLatin1String("dwg") || lower == QLatin1String("dxf")) {
        return QStringLiteral("Открыть в CAD-студии разметки (AiDrawingMarkupDialog)");
    }
    if (lower == QLatin1String("ifc")) {
        return QStringLiteral("Открыть во встроенном 3D-просмотрщике IFC (этажи, изометрия, сечение)");
    }
    if (lower == QLatin1String("pdf")) {
        return QStringLiteral("Открыть встроенный просмотр PDF");
    }
    if (lower == QLatin1String("docx") || lower == QLatin1String("doc") || lower == QLatin1String("rtf")) {
        return QStringLiteral("Открыть просмотр / приложение Word");
    }
    if (lower == QLatin1String("xlsx") || lower == QLatin1String("xls")) {
        return QStringLiteral("Открыть просмотр / приложение Excel");
    }
    return QStringLiteral("Открыть файл");
}

} // namespace

QString AiCapturedTable::toTsv() const
{
    QStringList lines;
    auto joinRow = [](const QStringList &cells) {
        QStringList clean;
        clean.reserve(cells.size());
        for (const QString &c : cells) {
            clean.append(stripInlineMarkdownForPlainCell(c));
        }
        return clean.join('\t');
    };
    if (!headers.isEmpty()) {
        lines.append(joinRow(headers));
    }
    for (const QStringList &r : rows) {
        lines.append(joinRow(r));
    }
    return lines.join(QStringLiteral("\r\n"));
}

QString AiCapturedTable::toHtml() const
{
    QString out = QStringLiteral(
        "<table border=\"1\" cellspacing=\"0\" cellpadding=\"4\" style=\"border-collapse:collapse;\">");
    if (!headers.isEmpty()) {
        out += QStringLiteral("<thead><tr>");
        for (const QString &h : headers) {
            out += QStringLiteral("<th style=\"background:#e8ecf0;font-weight:bold;text-align:left;\">%1</th>")
                       .arg(stripInlineMarkdownForPlainCell(h).toHtmlEscaped());
        }
        out += QStringLiteral("</tr></thead>");
    }
    out += QStringLiteral("<tbody>");
    for (const QStringList &r : rows) {
        out += QStringLiteral("<tr>");
        for (int c = 0; c < qMax(headers.size(), r.size()); ++c) {
            const QString val = (c < r.size()) ? stripInlineMarkdownForPlainCell(r[c]) : QString();
            out += QStringLiteral("<td>%1</td>").arg(val.toHtmlEscaped());
        }
        out += QStringLiteral("</tr>");
    }
    out += QStringLiteral("</tbody></table>");
    return out;
}

QString AiTranscriptRenderer::friendlyToolName(const QString &name)
{
    static const QHash<QString, QString> kNames = {
        {"get_context", "Чтение контекста сессии"},
        {"get_domain_guide", "Чтение инженерного регламента"},
        {"get_db_schema_overview", "Анализ структуры данных"},
        {"list_document_tree_types", "Чтение дерева типов документов"},
        {"list_projects", "Поиск проектов"},
        {"get_project_details", "Чтение реквизитов проекта"},
        {"get_project_environment", "Чтение окружения проекта"},
        {"get_project_health_summary", "Формирование сводки ГИПа по проекту"},
        {"list_project_timesheet", "Чтение табеля и трудозатрат"},
        {"get_plot_activity_and_locks", "Проверка блокировок, истории и ЭЦП документов"},
        {"get_project_card", "Чтение карточки проекта"},
        {"update_project_card", "Заполнение / обновление карточки проекта"},
        {"list_project_consist", "Чтение состава проекта"},
        {"create_project_consist", "Генерация состава проекта"},
        {"create_consist_volume", "Добавление тома в состав проекта"},
        {"update_consist_volume", "Обновление тома состава проекта"},
        {"delete_consist_volume", "Удаление тома состава проекта"},
        {"generate_consist_front_pages", "Генерация титульного листа тома"},
        {"list_plots", "Чтение списка чертежей и документов"},
        {"get_plot_details", "Чтение карточки и штампов документа"},
        {"search_documents", "Поиск документов по архиву"},
        {"index_project_archive", "Индексация содержимого архива проекта"},
        {"search_archive_content", "Поиск по содержимому архива (RAG)"},
        {"audit_project_title_blocks", "Нормоконтроль комплекта"},
        {"list_tasks", "Чтение заданий и планирования"},
        {"create_task", "Создание задания / задачи планирования"},
        {"update_task", "Обновление задания / добавление комментария"},
        {"list_planning_deadlines", "Чтение вех и связей планирования"},
        {"manage_planning_deadline", "Изменение вехи планирования"},
        {"list_approvals", "Чтение реестра согласований"},
        {"create_approval", "Создание записи в реестре согласований"},
        {"update_approval", "Обновление записи реестра согласований"},
        {"delete_approval", "Удаление записи реестра согласований"},
        {"list_technical_specs", "Чтение ТУ и согласований"},
        {"create_technical_spec", "Создание записи ТУ и согласований"},
        {"update_technical_spec", "Обновление записи ТУ и согласований"},
        {"add_technical_spec_history", "Добавление записи в историю ТУ и согласований"},
        {"delete_technical_spec", "Удаление записи ТУ и согласований"},
        {"list_project_emails", "Чтение переписки Outlook"},
        {"list_correspondence", "Чтение входящей и исходящей корреспонденции"},
        {"list_correspondence_dictionaries", "Чтение справочников корреспонденции"},
        {"create_correspondence", "Регистрация письма в корреспонденции"},
        {"update_correspondence", "Обновление записи корреспонденции"},
        {"list_contracts", "Чтение договоров"},
        {"get_contract_details", "Чтение карточки, этапов и актов договора"},
        {"create_contract", "Создание договора"},
        {"update_contract", "Обновление договора"},
        {"manage_contract_stage", "Управление этапами/актами договора"},
        {"parse_expertise_remarks", "Разбор замечаний экспертизы (МГЭ/ГГЭ)"},
        {"batch_create_remark_tasks", "Массовое создание заданий по замечаниям"},
        {"build_expertise_response_docx", "Формирование таблицы ответов экспертизе (Word)"},
        {"list_users", "Поиск сотрудников"},
        {"list_customers", "Поиск организаций"},
        {"run_readonly_sql", "Аналитический запрос"},
        {"read_document_content", "Чтение содержимого документа"},
        {"inspect_document_images", "Визуальный просмотр страниц / сканов"},
        {"edit_word_document", "Редактирование документа Word"},
        {"edit_excel_document", "Редактирование таблицы Excel"},
        {"create_dwg_drawing", "Создание чертежа AutoCAD (DWG)"},
        {"build_dwg_drawing", "Построение чертежа DWG по ГОСТ/СПДС"},
        {"build_dwg_from_twin", "Проекция DWG из цифрового двойника"},
        {"build_project_package_from_twin", "Пакетная генерация комплекта из цифрового двойника"},
        {"request_tool_group", "Запрос специализированной группы инструментов"},
        {"project_2d_elevations_and_sections", "Генерация 2D разреза и 4 фасадов (Project Twin)"},
        {"extract_twin_from_dwg", "Извлечение цифрового двойника из DWG"},
        {"propagate_project_changes", "Каскадное обновление проекта (Project Twin)"},
        {"apply_twin_patch", "Точечный патч модели проекта (owner_scope)"},
        {"route_3d_connections", "3D-трассировка связей с обходом препятствий"},
        {"modify_dwg_geometry", "Геометрическая правка чертежа DWG"},
        {"extract_dwg_spec_data", "Извлечение спецификации из DWG"},
        {"inspect_dwg", "Анализ структуры чертежа DWG"},
        {"audit_dwg", "Ревизия чертежа DWG"},
        {"render_dwg_preview", "Визуальный рендер чертежа DWG"},
        {"render_dwg_region", "Детальный осмотр узла / экспорт PDF-вектора DWG"},
        {"query_dwg_spatial", "Пространственный анализ / топология / коллизии DWG"},
        {"diff_dwg_drawings", "Геометрическое сравнение DWG и облака изменений"},
        {"convert_cad_bim", "Конвертация PDF / OpenBIM IFC / GeoJSON-CSV в DWG"},
        {"coordinate_project_drawings", "Сводный план и междисциплинарная координация DWG"},
        {"analyze_mep_network", "Инженерный расчёт сетей (ЭОМ / ОВ / ВК) по геометрии DWG"},
        {"publish_dwg_album", "Публикация альбома чертежей DWG в векторный PDF + ведомость ГОСТ"},
        {"extract_dwg_boq", "Извлечение ВОР и спецификации ГОСТ 21.110-2013 из геометрии DWG"},
        {"edit_dwg_attributes", "Правка штампа / атрибутов DWG"},
        {"replace_dwg_text", "Замена текста в чертеже DWG"},
        {"fix_dwg_layers", "Приведение слоёв чертежа DWG"},
        {"audit_purge_dwg", "Очистка и лечение чертежа DWG"},
        {"manage_dwg_layer_state", "Состояния слоёв AutoCAD (.las): экспорт / разбор / применение"},
        {"write_workspace_file", "Запись файла в прикреплённую рабочую папку"},
        {"run_autocad_script", "Универсальный скрипт AutoCAD Core Console"},
        {"manage_dwg_plot_style", "Таблицы стилей печати AutoCAD (.ctb/.stb)"},
        {"package_dwg_etransmit", "Упаковка комплекта DWG (ETRANSMIT)"},
        {"manage_dwg_tables", "PURGE и управление таблицами DWG"},
        {"extract_dwg_data", "Извлечение табличных данных из DWG (DATAEXTRACTION)"},
        {"wblock_export_dwg", "Экспорт объектов в новый DWG (WBLOCK)"},
        {"inspect_cad_pattern", "Типы линий .lin и шаблоны штриховок .pat"},
        {"build_gost_docx", "Формирование ГОСТ-документа Word"},
        {"build_gost_xlsx", "Формирование ГОСТ-таблицы Excel"},
        {"generate_word_from_template", "Генерация Word по шаблону"},
        {"generate_excel_from_template", "Генерация Excel по шаблону"},
        {"export_plot_file", "Выгрузка файла документа"},
        {"list_plot_add_files", "Список доп. файлов документа"},
        {"extract_plot_add_file", "Извлечение доп. файла документа"},
        {"attach_plot_add_file", "Прикрепление доп. файла к документу"},
        {"update_plot_add_file", "Обновление доп. файла документа"},
        {"delete_plot_add_file", "Удаление доп. файла документа"},
        {"open_plot_in_editor", "Открытие документа в редакторе"},
        {"open_ui_view", "Открытие раздела интерфейса"},
        {"update_plot_metadata", "Обновление карточки документа"},
        {"batch_update_plots_metadata", "Пакетное обновление карточек"},
        {"add_plot_comment", "Добавление комментария к документу"},
        {"load_document_file", "Сохранение документа в проекте"},
        {"create_document_version", "Создание новой версии документа"},
        {"send_user_message", "Отправка внутреннего сообщения сотрудникам"},
        {"get_project_knowledge", "Чтение базы знаний проекта"},
        {"update_project_knowledge", "Обновление базы знаний проекта"},
        {"web_search", "Поиск в Интернете (нормативы / каталоги)"},
        {"search_web_images", "Поиск изображений в Интернете"},
        {"fetch_web_page", "Чтение веб-страницы / изображения"},
        {"engineering_calc", "Инженерный калькулятор и сверка расчётов"},
        {"audit_normative_references", "Аудит ссылок на ГОСТ / СП / СНиП"},
        {"compare_document_versions", "Сравнение версий документа / чертежа"},
        {"inspect_pdf_booklet", "Проверка PDF-тома (форматы и качество)"},
        {"merge_pdf_files", "Сшивка PDF-тома из документов и сканов"},
        {"inspect_word_structure", "Анализ структуры документа Word"},
        {"review_word_document", "Рецензирование Word (замечания и исправления)"},
        {"convert_to_pdf", "Конвертация Word / Excel в PDF"},
        {"merge_word_documents", "Склейка документов Word в единый том"},
        {"inspect_excel_structure", "Анализ структуры и печати Excel"},
        {"audit_excel_formulas", "Аудит формул, ошибок и итогов Excel"},
        {"build_excel_pro", "Формирование ГОСТ-таблицы Excel (формулы и печать)"},
        {"merge_excel_specs", "Сводка и объединение спецификаций / ВОР (Excel)"},
        {"generate_iul_docx", "Формирование ИУЛ (MD5 / CRC32, ГОСТ 2.051)"},
        {"assemble_expertise_booklet", "Сборка тома на экспертизу МГЭ/ГГЭ (783/пр + ИУЛ)"},
        {"audit_project_consistency", "Сквозной нормоконтроль ГИПа (DWG ↔ Excel ↔ Word)"},
        {"list_staff_availability", "Отпуска, праздники и загрузка сотрудников"},
        {"draft_correspondence_reply", "Подготовка ответного письма по корреспонденции"},
        {"list_bim_models", "Чтение реестра BIM / ТИМ моделей"},
        {"get_bim_details", "Чтение деталей и справок BIM / ТИМ"},
        {"audit_ifc_model", "Входной контроль ЦИМ (IFC) для МГЭ / СП 333"},
        {"extract_ifc_boq", "Извлечение ВОР и экспликации помещений из IFC"},
        {"diff_ifc_models", "Сравнение версий ЦИМ (IFC) по GlobalId"},
        {"build_ifc_from_twin", "Экспорт цифрового двойника в OpenBIM IFC4"},
        {"slice_ifc_to_dwg", "2D-нарезка планов, разреза и фасадов из IFC в DWG"},
        {"render_ifc_views", "3D-рендеринг ракурсов IFC для Vision-проверки"},
        {"audit_bim_registry", "Сверка реестра ТИМ с составом проекта и архивом"},
        {"create_bim_model", "Регистрация модели в реестре ТИМ"},
        {"update_bim_model", "Обновление карточки модели в реестре ТИМ"},
        {"update_bim_help", "Заполнение / обновление Справки ТИМ для МГЭ"},
        {"ask_user_options", "Выбор варианта пользователем"},
        {"manage_schedule", "Управление расписанием (cron)"},
        {"list_attached_folder", "Просмотр прикреплённой папки"}
    };
    return kNames.value(name, name);
}

QString AiTranscriptRenderer::documentStyleSheet(bool dark, int fontPointSize)
{
    const QString linkCol = dark ? QStringLiteral("#64b5f6") : QStringLiteral("#1565c0");
    const QString textCol = dark ? QStringLiteral("#e5e7eb") : QStringLiteral("#1f2937");
    return QStringLiteral(
        "body, div, p, li { color:%1; font-size:%3pt; text-align:left; } "
        "ul, ol { margin-top:2px; margin-bottom:4px; margin-left:0px; padding-left:0px; } "
        "li { margin-top:1px; margin-bottom:1px; } "
        "td, th { color:%1; font-size:%3pt; } "
        "a { color:%2; text-decoration:underline; }")
        .arg(textCol, linkCol)
        .arg(fontPointSize);
}

QString AiTranscriptRenderer::formatMarkdownToHtml(const QString &plainOrMarkdown,
                                                   bool dark,
                                                   QList<AiCapturedTable> *capturedTables,
                                                   QList<AiCapturedCodeBlock> *capturedCode)
{
    const QString codeBg = dark ? "#262b33" : "#f2f4f7";
    const QString codeFg = dark ? "#e6edf3" : "#1f2937";
    const QString codeBorder = dark ? "#444c56" : "#d0d7de";
    const QString thBg = dark ? "#2f3640" : "#e8ecf0";
    const QString thFg = dark ? "#f1f5f9" : "#111827";
    const QString tdBg = dark ? "#1f242c" : "#ffffff";
    const QString tdFg = dark ? "#e5e7eb" : "#1f2937";
    const QString tblBorder = dark ? "#4b5563" : "#bdbdbd";
    const QString mutedActionCol = dark ? "#93c5fd" : "#1d4ed8";
    const QString mutedCol = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");

    auto formatInline = [&](const QString &raw) -> QString {
        QStringList tokens;
        auto stash = [&tokens](const QString &html) -> QString {
            const int idx = tokens.size();
            tokens.append(html);
            return QStringLiteral("\uE000TOK_%1\uE001").arg(idx);
        };
        auto buildArtifactInlineHtml = [&](const QString &localPath,
                                           const QString &labelHtml,
                                           bool isCodeChip) -> QString {
            const QString ext = QFileInfo(localPath).suffix().toLower();
            const QString icon = iconForArtifactExt(ext);
            const QString tip = contextualTipForExt(ext);
            const QString openUrl = makeArtifactActionUrl(QStringLiteral("open-artifact"), localPath);
            const QString revealUrl = makeArtifactActionUrl(QStringLiteral("reveal-artifact"), localPath);
            if (isCodeChip) {
                return QStringLiteral(
                    "<a href=\"%1\" title=\"%2\" style=\"text-decoration:none;\">"
                    "<code style='background-color:%3; color:%4; padding:1px 3px; text-decoration:underline;'>%5 %6</code>"
                    "</a>&nbsp;"
                    "<a href=\"%7\" title=\"Показать в папке\" style=\"color:%8; text-decoration:none; font-size:86%;\">📁 Показать в папке</a>")
                    .arg(openUrl.toHtmlEscaped(),
                         tip.toHtmlEscaped(),
                         codeBg,
                         mutedActionCol,
                         icon,
                         labelHtml,
                         revealUrl.toHtmlEscaped(),
                         mutedCol);
            }
            return QStringLiteral(
                "<a href=\"%1\" title=\"%2\">%3 %4</a>&nbsp;"
                "<a href=\"%5\" title=\"Показать в папке\" style=\"color:%6; text-decoration:none; font-size:86%;\">📁 Показать в папке</a>")
                .arg(openUrl.toHtmlEscaped(),
                     tip.toHtmlEscaped(),
                     icon,
                     labelHtml,
                     revealUrl.toHtmlEscaped(),
                     mutedCol);
        };

        // Step A: Markdown links [label](target)
        static const QRegularExpression linkRe(QStringLiteral(R"(\[([^\]]+)\]\(([^\)\r\n]+)\))"));
        QString stepA;
        stepA.reserve(raw.size());
        int lastA = 0;
        auto itA = linkRe.globalMatch(raw);
        while (itA.hasNext()) {
            const QRegularExpressionMatch m = itA.next();
            stepA.append(raw.mid(lastA, m.capturedStart() - lastA));
            lastA = m.capturedEnd();

            const QString label = m.captured(1);
            const QString target = m.captured(2).trimmed();
            static const QRegularExpression unsafeCharsRe(QStringLiteral(R"([\s"'<>])"));

            if ((target.startsWith(QLatin1String("vproject://"), Qt::CaseInsensitive) ||
                 target.startsWith(QLatin1String("vproject-ai://"), Qt::CaseInsensitive)) &&
                !unsafeCharsRe.match(target).hasMatch()) {
                stepA.append(stash(QStringLiteral("<a href=\"%1\">%2</a>")
                                       .arg(target.toHtmlEscaped(), label.toHtmlEscaped())));
            } else if (target.startsWith(QLatin1String("file://"), Qt::CaseInsensitive)) {
                const QString localPath = extractLocalPathFromFileUrl(target);
                const QString ext = QFileInfo(localPath).suffix().toLower();
                if (!localPath.isEmpty() && isContextualArtifactExtension(ext)) {
                    stepA.append(stash(buildArtifactInlineHtml(localPath, label.toHtmlEscaped(), false)));
                } else if (!unsafeCharsRe.match(target).hasMatch()) {
                    stepA.append(stash(QStringLiteral("<a href=\"%1\">%2</a>")
                                           .arg(target.toHtmlEscaped(), label.toHtmlEscaped())));
                } else {
                    stepA.append(m.captured(0));
                }
            } else if (isAbsoluteArtifactPath(target)) {
                stepA.append(stash(buildArtifactInlineHtml(target, label.toHtmlEscaped(), false)));
            } else {
                stepA.append(m.captured(0));
            }
        }
        stepA.append(raw.mid(lastA));

        // Step B: Inline code spans `...` (turn local artifact paths into clickable links + reveal button)
        static const QRegularExpression codeRe(QStringLiteral(R"(`([^`\r\n]+)`)"));
        QString stepB;
        stepB.reserve(stepA.size());
        int lastB = 0;
        auto itB = codeRe.globalMatch(stepA);
        while (itB.hasNext()) {
            const QRegularExpressionMatch m = itB.next();
            stepB.append(stepA.mid(lastB, m.capturedStart() - lastB));
            lastB = m.capturedEnd();

            const QString inner = m.captured(1);
            const QString trimmed = inner.trimmed();
            if (isAbsoluteArtifactPath(trimmed)) {
                stepB.append(stash(buildArtifactInlineHtml(trimmed, trimmed.toHtmlEscaped(), true)));
            } else {
                stepB.append(stash(QStringLiteral("<code style='background-color:%1; color:%2; padding:1px 3px;'>%3</code>")
                                       .arg(codeBg, codeFg, inner.toHtmlEscaped())));
            }
        }
        stepB.append(stepA.mid(lastB));

        // Step C: HTML-escape remaining plain text, apply bold/italic, restore stashed HTML tokens
        QString s = stepB.toHtmlEscaped();
        static const QRegularExpression boldRe(R"(\*\*([^*]+)\*\*)");
        s.replace(boldRe, R"(<b>\1</b>)");
        static const QRegularExpression italicRe(R"((^|[^*])\*([^*\n]+)\*([^*]|$))");
        s.replace(italicRe, R"(\1<i>\2</i>\3)");

        for (int ti = 0; ti < tokens.size(); ++ti) {
            s.replace(QStringLiteral("\uE000TOK_%1\uE001").arg(ti), tokens.at(ti));
        }
        return s;
    };

    auto splitTableRow = [](const QString &line) -> QStringList {
        QString t = line.trimmed();
        if (t.startsWith('|')) t.remove(0, 1);
        if (t.endsWith('|')) t.chop(1);
        QStringList cells = t.split('|');
        for (QString &c : cells) c = c.trimmed();
        return cells;
    };

    auto isTableSeparator = [](const QString &line) -> bool {
        const QString t = line.trimmed();
        if (!t.contains('|') || !t.contains('-')) return false;
        static const QRegularExpression sepRe(R"(^\|?(\s*:?-{2,}:?\s*\|)+\s*:?-{2,}:?\s*\|?$)");
        return sepRe.match(t).hasMatch();
    };

    const QStringList lines = plainOrMarkdown.split('\n');
    QString out;
    bool inCodeBlock = false;
    QString codeLang;
    QStringList codeLines;
    bool inUl = false;
    bool inOl = false;
    bool pendingParaGap = false;

    auto closeLists = [&]() {
        if (inUl) { out += "</ul>"; inUl = false; }
        if (inOl) { out += "</ol>"; inOl = false; }
    };

    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines[i];
        const QString trimmed = line.trimmed();

        if (trimmed.startsWith("```")) {
            closeLists();
            pendingParaGap = false;
            if (!inCodeBlock) {
                inCodeBlock = true;
                codeLang = trimmed.mid(3).trimmed();
                codeLines.clear();
            } else {
                inCodeBlock = false;
                const QString codeText = codeLines.join("\n");
                out += QString("<pre style='background-color:%1; color:%2; padding:6px; border:1px solid %3; font-family:Consolas,monospace; font-size:92%; margin-top:4px; margin-bottom:2px;'>%4</pre>")
                           .arg(codeBg, codeFg, codeBorder, codeText.toHtmlEscaped());
                if (capturedCode && !codeText.trimmed().isEmpty()) {
                    const int codeIdx = capturedCode->size();
                    capturedCode->append(AiCapturedCodeBlock{codeLang, codeText});
                    out += QString("<p style='margin-top:1px; margin-bottom:4px; font-size:84%; text-align:left;'>"
                                   "<a style='color:%1;' href='vproject-ai://copy-code/%2'>📋 Копировать код</a></p>")
                               .arg(mutedActionCol)
                               .arg(codeIdx);
                }
            }
            continue;
        }
        if (inCodeBlock) {
            codeLines.append(line);
            continue;
        }

        if (trimmed.contains('|') && (i + 1 < lines.size()) && isTableSeparator(lines[i + 1])) {
            closeLists();
            pendingParaGap = false;
            const QStringList headers = splitTableRow(line);
            AiCapturedTable capTbl;
            capTbl.headers = headers;

            out += QString("<table width='100%' border='1' cellspacing='0' cellpadding='4' "
                           "style='border-collapse:collapse; border-color:%1; margin-top:5px; margin-bottom:2px; font-size:94%;'>"
                           "<thead><tr style='background-color:%2; color:%3;'>")
                       .arg(tblBorder, thBg, thFg);
            for (const QString &h : headers) {
                out += QString("<th style='background-color:%1; color:%2; padding:4px 6px; text-align:left;'>%3</th>")
                           .arg(thBg, thFg, formatInline(h));
            }
            out += "</tr></thead><tbody>";
            i += 2;
            while (i < lines.size() && lines[i].trimmed().contains('|') && !lines[i].trimmed().isEmpty()) {
                const QStringList cells = splitTableRow(lines[i]);
                capTbl.rows.append(cells);
                out += "<tr>";
                for (int c = 0; c < qMax(headers.size(), cells.size()); ++c) {
                    const QString val = c < cells.size() ? cells[c] : QString();
                    out += QString("<td style='background-color:%1; color:%2; padding:3px 6px;'>%3</td>")
                               .arg(tdBg, tdFg, formatInline(val));
                }
                out += "</tr>";
                ++i;
            }
            out += "</tbody></table>";
            if (capturedTables) {
                const int tblIdx = capturedTables->size();
                capturedTables->append(capTbl);
                out += QString("<p style='margin-top:2px; margin-bottom:5px; font-size:84%; text-align:left;'>"
                               "<a style='color:%1;' href='vproject-ai://copy-table/%2'>📋 Копировать таблицу (Excel / Word)</a></p>")
                           .arg(mutedActionCol)
                           .arg(tblIdx);
            } else {
                out += QStringLiteral("<p style='margin-top:0px; margin-bottom:2px; font-size:1pt; text-align:left;'>&nbsp;</p>");
            }
            if (i < lines.size() && lines[i].trimmed().isEmpty()) {
                continue;
            }
            --i;
            continue;
        }

        if (trimmed == "---" || trimmed == "***" || trimmed == "___") {
            closeLists();
            pendingParaGap = false;
            out += "<hr>";
            continue;
        }

        static const QRegularExpression headingRe(R"(^(#{1,4})\s+(.+)$)");
        const auto hMatch = headingRe.match(trimmed);
        if (hMatch.hasMatch()) {
            closeLists();
            pendingParaGap = false;
            const int lvl = hMatch.captured(1).size();
            const QString sz = lvl == 1 ? "116%" : (lvl == 2 ? "110%" : "104%");
            out += QString("<p style='font-weight:bold; font-size:%1; margin-top:7px; margin-bottom:3px; text-align:left;'>%2</p>")
                       .arg(sz, formatInline(hMatch.captured(2)));
            continue;
        }

        // "> 100 мм" at the start of a line is a condition, not a quotation.
        static const QRegularExpression quoteRe(R"(^>\s*(?![\d=]|\s)(.+)$)");
        const auto quoteMatch = quoteRe.match(trimmed);
        if (quoteMatch.hasMatch()) {
            closeLists();
            pendingParaGap = false;
            out += QString("<p style='margin-top:2px; margin-bottom:2px; margin-left:14px; font-style:italic; text-align:left;'>%1</p>")
                       .arg(formatInline(quoteMatch.captured(1)));
            continue;
        }

        static const QRegularExpression ulRe(R"(^[-*•]\s+(.+)$)");
        const auto ulMatch = ulRe.match(trimmed);
        if (ulMatch.hasMatch()) {
            if (inOl) { out += "</ol>"; inOl = false; }
            if (!inUl) { out += "<ul style='margin-top:2px; margin-bottom:4px; margin-left:0px; padding-left:0px;'>"; inUl = true; }
            pendingParaGap = false;
            out += "<li>" + formatInline(ulMatch.captured(1)) + "</li>";
            continue;
        }

        static const QRegularExpression olRe(R"(^\d+\.\s+(.+)$)");
        const auto olMatch = olRe.match(trimmed);
        if (olMatch.hasMatch()) {
            if (inUl) { out += "</ul>"; inUl = false; }
            if (!inOl) { out += "<ol style='margin-top:2px; margin-bottom:4px; margin-left:0px; padding-left:0px;'>"; inOl = true; }
            pendingParaGap = false;
            out += "<li>" + formatInline(olMatch.captured(1)) + "</li>";
            continue;
        }

        closeLists();
        if (trimmed.isEmpty()) {
            if (!out.isEmpty()) {
                pendingParaGap = true;
            }
        } else {
            const int mt = pendingParaGap ? 6 : 0;
            pendingParaGap = false;
            out += QString("<p style='margin-top:%1px; margin-bottom:2px; text-align:left;'>%2</p>")
                       .arg(mt)
                       .arg(formatInline(line));
        }
    }

    if (inCodeBlock) {
        out += QString("<pre style='background-color:%1; color:%2; padding:6px;'>%3</pre>")
                   .arg(codeBg, codeFg, codeLines.join("\n").toHtmlEscaped());
    }
    closeLists();
    return out;
}

QString AiTranscriptRenderer::makeThumbnailDataUri(const QString &filePath, int maxW, int maxH)
{
    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) return QString();

    static QMutex sMutex;
    static QHash<QString, QString> sCache;
    const QString key = QStringLiteral("%1|%2|%3|%4x%5")
                            .arg(fi.absoluteFilePath())
                            .arg(fi.size())
                            .arg(fi.lastModified().toMSecsSinceEpoch())
                            .arg(maxW)
                            .arg(maxH);
    {
        QMutexLocker lock(&sMutex);
        const auto it = sCache.constFind(key);
        if (it != sCache.cend()) {
            return it.value();
        }
    }

    QImage img(filePath);
    if (img.isNull()) return QString();

    if (img.width() > maxW || img.height() > maxH) {
        img = img.scaled(maxW, maxH, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    QByteArray ba;
    QBuffer buf(&ba);
    buf.open(QIODevice::WriteOnly);
    // Crisp lossless PNG preserves razor-sharp 1px CAD lines & Cyrillic text; quality=80 maps to fast zlib level 1
    const bool saved = img.save(&buf, "PNG", 80);
    if (!saved || ba.isEmpty()) return QString();

    const QString uri = QStringLiteral("data:image/png;base64,") + QString::fromLatin1(ba.toBase64());
    {
        QMutexLocker lock(&sMutex);
        if (sCache.size() > 240) sCache.clear();
        sCache.insert(key, uri);
    }
    return uri;
}

QString AiTranscriptRenderer::renderImageStripHtml(const QList<AiChatImageItem> &images,
                                                   const QString &linkPrefix,
                                                   bool dark)
{
    if (images.isEmpty()) return QString();
    const QString borderCol = dark ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
    const QString cardBg = dark ? QStringLiteral("#1e293b") : QStringLiteral("#f8fafc");
    const QString capCol = dark ? QStringLiteral("#cbd5e1") : QStringLiteral("#334155");
    const QString accentCol = dark ? QStringLiteral("#60a5fa") : QStringLiteral("#2563eb");
    const QString moreBg = dark ? QStringLiteral("#172554") : QStringLiteral("#eff6ff");
    const QString moreBd = dark ? QStringLiteral("#3b82f6") : QStringLiteral("#60a5fa");
    const QString mutedCol = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");

    struct ValidImg {
        int origIndex = 0;
        AiChatImageItem item;
    };
    QList<ValidImg> valid;
    valid.reserve(images.size());
    for (int i = 0; i < images.size(); ++i) {
        const QFileInfo fi(images.at(i).filePath);
        if (fi.exists() && fi.isFile()) {
            valid.append(ValidImg{i, images.at(i)});
        }
    }
    if (valid.isEmpty()) return QString();

    auto buildCardCell = [&](const ValidImg &vi, int maxW, int maxH, int maxCapChars, bool showNumBadge, int displayNum) -> QString {
        const QString uri = makeThumbnailDataUri(vi.item.filePath, maxW, maxH);
        if (uri.isEmpty()) return QString();

        QString fullCap = vi.item.caption.trimmed();
        if (fullCap.isEmpty()) fullCap = QFileInfo(vi.item.filePath).fileName();
        QString cap = fullCap;
        if (cap.size() > maxCapChars) cap = cap.left(qMax(6, maxCapChars - 1)) + QStringLiteral("…");

        int cardW = maxW + 8;
        QImageReader dimReader(vi.item.filePath);
        const QSize dimSz = dimReader.size();
        if (dimSz.isValid() && dimSz.width() > 0 && dimSz.height() > 0) {
            const QSize scaled = dimSz.scaled(qMin(dimSz.width(), maxW),
                                              qMin(dimSz.height(), maxH),
                                              Qt::KeepAspectRatio);
            cardW = qMax(maxW > 100 ? 110 : 68, scaled.width() + 8);
        }

        const QString href = QStringLiteral("%1/%2").arg(linkPrefix).arg(vi.origIndex);
        const QString prefix = showNumBadge
            ? QStringLiteral("<b style='color:%1;'>#%2</b> ").arg(accentCol).arg(displayNum)
            : QStringLiteral("🔍 ");
        const QString fontPct = (maxW <= 90) ? QStringLiteral("74%") : QStringLiteral("80%");
        return QStringLiteral(
            "<td width='%7' style='border:1px solid %1; background-color:%2; padding:3px; vertical-align:top; text-align:center;'>"
            "<a href='%3' title='%8' style='text-decoration:none;'>"
            "<img src='%4'/><br>"
            "<span style='font-size:%9; color:%5;'>%10%6</span>"
            "</a></td>")
            .arg(borderCol, cardBg, href, uri, capCol, cap.toHtmlEscaped())
            .arg(cardW)
            .arg(fullCap.toHtmlEscaped(), fontPct, prefix);
    };

    QString out;
    const int total = valid.size();

    // ── Mode 1: Single Hero Card (1 image) ──
    if (total == 1) {
        const QString cell = buildCardCell(valid.at(0), 330, 215, 42, false, 1);
        if (cell.isEmpty()) return QString();
        out += QStringLiteral("<table width='100%' cellspacing='4' cellpadding='0' style='margin:4px 0; border-collapse:separate; border:none;'><tr>");
        out += cell;
        out += QStringLiteral("<td style='border:none; background-color:transparent;'></td></tr></table>");
        out += QStringLiteral("<div style='margin:0; padding:0; font-size:1pt; text-align:left;'>&nbsp;</div>");
        return out;
    }

    // ── Mode 2: 2..4 images — balanced 2-column grid (fits ~350px dock width with zero horizontal overflow) ──
    if (total <= 4) {
        QStringList cells;
        for (int i = 0; i < total; ++i) {
            const QString c = buildCardCell(valid.at(i), 160, 112, 24, total > 2, i + 1);
            if (!c.isEmpty()) cells.append(c);
        }
        if (cells.isEmpty()) return QString();
        out += QStringLiteral("<table width='100%' cellspacing='4' cellpadding='0' style='margin:4px 0; border-collapse:separate; border:none;'>");
        for (int i = 0; i < cells.size(); i += 2) {
            out += QStringLiteral("<tr>");
            out += cells.at(i);
            if (i + 1 < cells.size()) out += cells.at(i + 1);
            out += QStringLiteral("<td style='border:none; background-color:transparent;'></td></tr>");
        }
        out += QStringLiteral("</table><div style='margin:0; padding:0; font-size:1pt; text-align:left;'>&nbsp;</div>");
        return out;
    }

    // ── Mode 3: 5..64+ images — Collage (2 Featured Hero Cards + 4-column Mini Contact Sheet + "+N more" tile) ──
    out += QStringLiteral(
        "<div style='margin:4px 0 2px 0; font-size:83%; color:%1; text-align:left;'>"
        "🖼 <b>Превью листов (%2)</b> · <a href='%3/%4' style='color:%5; text-decoration:none;'>🔍 Открыть всю галерею</a>"
        "</div>")
        .arg(mutedCol)
        .arg(total)
        .arg(linkPrefix)
        .arg(valid.at(0).origIndex)
        .arg(accentCol);

    // Top row: first 2 featured Hero previews
    QStringList heroCells;
    for (int i = 0; i < 2 && i < total; ++i) {
        const QString c = buildCardCell(valid.at(i), 160, 110, 23, true, i + 1);
        if (!c.isEmpty()) heroCells.append(c);
    }
    if (!heroCells.isEmpty()) {
        out += QStringLiteral("<table width='100%' cellspacing='4' cellpadding='0' style='margin:2px 0 2px 0; border-collapse:separate; border:none;'><tr>");
        for (const QString &hc : heroCells) out += hc;
        out += QStringLiteral("<td style='border:none; background-color:transparent;'></td></tr></table>");
    }

    // Bottom mosaic: 4 columns of compact clickable mini-thumbnails (up to 12 tiles = 3 compact rows)
    constexpr int kMiniCols = 4;
    constexpr int kMaxMiniSlots = 12; // Total visible = 2 Hero + up to 12 mini tiles (14 total)
    const int remaining = total - 2;
    const bool hasOverflow = (remaining > kMaxMiniSlots);
    const int miniThumbsToShow = hasOverflow ? (kMaxMiniSlots - 1) : remaining;

    QStringList miniCells;
    for (int m = 0; m < miniThumbsToShow; ++m) {
        const int vIdx = 2 + m;
        const QString c = buildCardCell(valid.at(vIdx), 74, 52, 11, true, vIdx + 1);
        if (!c.isEmpty()) miniCells.append(c);
    }
    if (hasOverflow) {
        const int firstHiddenIdx = 2 + miniThumbsToShow;
        const int hiddenCount = total - firstHiddenIdx;
        const QString moreHref = QStringLiteral("%1/%2").arg(linkPrefix).arg(valid.at(firstHiddenIdx).origIndex);
        miniCells.append(QStringLiteral(
            "<td width='82' style='border:1px solid %1; background-color:%2; padding:6px 3px; vertical-align:middle; text-align:center;'>"
            "<a href='%3' style='text-decoration:none;'>"
            "<span style='font-size:105%; font-weight:bold; color:%4;'>+%5 ещё</span><br>"
            "<span style='font-size:74%; color:%6;'>все %7 →</span>"
            "</a></td>")
            .arg(moreBd, moreBg, moreHref, accentCol)
            .arg(hiddenCount)
            .arg(capCol)
            .arg(total));
    }

    if (!miniCells.isEmpty()) {
        out += QStringLiteral("<table width='100%' cellspacing='3' cellpadding='0' style='margin:0 0 4px 0; border-collapse:separate; border:none;'>");
        for (int i = 0; i < miniCells.size(); i += kMiniCols) {
            out += QStringLiteral("<tr>");
            for (int c = 0; c < kMiniCols && (i + c) < miniCells.size(); ++c) {
                out += miniCells.at(i + c);
            }
            out += QStringLiteral("<td style='border:none; background-color:transparent;'></td></tr>");
        }
        out += QStringLiteral("</table>");
    }
    out += QStringLiteral("<div style='margin:0; padding:0; font-size:1pt; text-align:left;'>&nbsp;</div>");
    return out;
}

bool AiTranscriptRenderer::isContextualArtifactExtension(const QString &ext)
{
    const QString lower = ext.trimmed().toLower();
    return lower == QLatin1String("dwg") || lower == QLatin1String("dxf") ||
           lower == QLatin1String("ifc") ||
           lower == QLatin1String("pdf") || lower == QLatin1String("docx") ||
           lower == QLatin1String("doc") || lower == QLatin1String("rtf") ||
           lower == QLatin1String("xlsx") || lower == QLatin1String("xls");
}

QString AiTranscriptRenderer::makeArtifactActionUrl(const QString &host, const QString &localPath)
{
    const QByteArray encoded = QUrl::toPercentEncoding(localPath);
    return QStringLiteral("vproject-ai://%1?path=%2").arg(host, QString::fromLatin1(encoded));
}

QString AiTranscriptRenderer::renderFileCardsHtml(const QList<AiChatFileCard> &files,
                                                  const QString &openPrefix,
                                                  const QString &revealPrefix,
                                                  bool dark,
                                                  const QString &previewPrefix,
                                                  const QString &editDwgPrefix)
{
    if (files.isEmpty()) return QString();
    const QString borderCol = dark ? QStringLiteral("#374151") : QStringLiteral("#cbd5e1");
    const QString bgCol = dark ? QStringLiteral("#1e293b") : QStringLiteral("#f1f5f9");
    const QString textCol = dark ? QStringLiteral("#e2e8f0") : QStringLiteral("#1e293b");
    const QString mutedCol = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#596880");

    QString out;
    for (int i = 0; i < files.size(); ++i) {
        const auto &fc = files.at(i);
        const QFileInfo fi(fc.filePath);
        if (!fi.exists()) continue;

        const QString ext = fi.suffix().toLower();
        const QString icon = iconForArtifactExt(ext);
        const bool isCad = (ext == QLatin1String("dwg") || ext == QLatin1String("dxf"));
        const bool isIfc = (ext == QLatin1String("ifc"));
        const bool isPdf = (ext == QLatin1String("pdf"));
        const bool isOffice = (ext == QLatin1String("docx") || ext == QLatin1String("doc") ||
                               ext == QLatin1String("rtf") || ext == QLatin1String("xlsx") ||
                               ext == QLatin1String("xls"));
        const bool isImg = (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
                            ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
                            ext == QLatin1String("webp"));

        QString primaryHref = QStringLiteral("%1/%2").arg(openPrefix).arg(i);
        if (isCad && !editDwgPrefix.isEmpty()) {
            primaryHref = QStringLiteral("%1/%2").arg(editDwgPrefix).arg(i);
        } else if (isPdf) {
            primaryHref = QStringLiteral("%1/%2").arg(openPrefix).arg(i);
        } else if ((isCad || isOffice || isImg || isIfc) && !previewPrefix.isEmpty()) {
            primaryHref = QStringLiteral("%1/%2").arg(previewPrefix).arg(i);
        }
        const QString primaryTip = isPdf
            ? QStringLiteral("Открыть PDF в системном просмотрщике")
            : contextualTipForExt(ext);

        QStringList actionsParts;
        if (isPdf) {
            actionsParts << QStringLiteral("<a href='%1/%2' style='font-weight:bold;'>↗ Открыть PDF</a>")
                                .arg(openPrefix).arg(i);
            if (!previewPrefix.isEmpty()) {
                actionsParts << QStringLiteral("<a href='%1/%2'>Просмотр</a>")
                                    .arg(previewPrefix).arg(i);
            }
        } else if (isCad) {
            if (!editDwgPrefix.isEmpty()) {
                actionsParts << QStringLiteral("<a href='%1/%2' style='font-weight:bold;'>🎨 В CAD-студии</a>")
                                    .arg(editDwgPrefix).arg(i);
            }
            if (!previewPrefix.isEmpty()) {
                actionsParts << QStringLiteral("<a href='%1/%2'>Превью</a>")
                                    .arg(previewPrefix).arg(i);
            }
            actionsParts << QStringLiteral("<a href='%1/%2'>↗ Открыть %3</a>")
                                .arg(openPrefix).arg(i).arg(ext.toUpper());
        } else if (isIfc) {
            if (!previewPrefix.isEmpty()) {
                actionsParts << QStringLiteral("<a href='%1/%2' style='font-weight:bold;'>🧊 3D-просмотр</a>")
                                    .arg(previewPrefix).arg(i);
            }
            actionsParts << QStringLiteral("<a href='%1/%2'>↗ Открыть IFC</a>")
                                .arg(openPrefix).arg(i);
        } else if (isOffice) {
            if (!previewPrefix.isEmpty()) {
                actionsParts << QStringLiteral("<a href='%1/%2' style='font-weight:bold;'>Просмотр</a>")
                                    .arg(previewPrefix).arg(i);
            }
            const QString appName = (ext == QLatin1String("xlsx") || ext == QLatin1String("xls"))
                ? QStringLiteral("Excel")
                : QStringLiteral("Word");
            actionsParts << QStringLiteral("<a href='%1/%2'>↗ Открыть %3</a>")
                                .arg(openPrefix).arg(i).arg(appName);
        } else if (isImg && !previewPrefix.isEmpty()) {
            actionsParts << QStringLiteral("<a href='%1/%2'>Превью</a>")
                                .arg(previewPrefix).arg(i);
            actionsParts << QStringLiteral("<a href='%1/%2'>Открыть</a>").arg(openPrefix).arg(i);
        } else {
            actionsParts << QStringLiteral("<a href='%1/%2'>Открыть</a>").arg(openPrefix).arg(i);
        }
        actionsParts << QStringLiteral("<a href='%1/%2'>📁 Показать в папке</a>").arg(revealPrefix).arg(i);

        const qint64 sz = fc.sizeBytes > 0 ? fc.sizeBytes : fi.size();
        const QString sizeStr = sz >= 1024 * 1024
            ? QStringLiteral("%1 МБ").arg(sz / (1024.0 * 1024.0), 0, 'f', 1)
            : QStringLiteral("%1 КБ").arg(qMax<qint64>(1, sz / 1024));
        const QString dispName = fc.label.isEmpty() ? fi.fileName() : fc.label;

        QString versionBadge;
        QString cardStyle;
        QString linkColor = textCol;
        if (fc.superseded) {
            const int v = fc.versionNum > 0 ? fc.versionNum : 1;
            versionBadge = QStringLiteral(" <span style='color:%1; font-size:84%; border:1px solid %1; padding:0 4px;'>v%2 · устарела</span>")
                               .arg(mutedCol).arg(v);
            linkColor = mutedCol;
            cardStyle = QStringLiteral("margin:2px 0; padding:3px 8px; border:1px dashed %1; background:%2; color:%3; font-size:84%;")
                            .arg(borderCol, dark ? QStringLiteral("#141923") : QStringLiteral("#f8fafc"), mutedCol);
            // Keep superseded history cards quiet and muted so only the final version draws attention.
            actionsParts.clear();
            actionsParts << QStringLiteral("<a href='%1/%2' style='color:%3; text-decoration:none;'>Открыть</a>")
                                .arg(openPrefix).arg(i).arg(mutedCol);
            actionsParts << QStringLiteral("<a href='%1/%2' style='color:%3; text-decoration:none;'>В папке</a>")
                                .arg(revealPrefix).arg(i).arg(mutedCol);
        } else if (fc.versionNum >= 2) {
            const QString okBg = dark ? QStringLiteral("#052e16") : QStringLiteral("#dcfce7");
            const QString okFg = dark ? QStringLiteral("#4ade80") : QStringLiteral("#15803d");
            const QString okBd = dark ? QStringLiteral("#22c55e") : QStringLiteral("#16a34a");
            versionBadge = QStringLiteral(" <span style='background:%1; color:%2; font-weight:bold; font-size:86%; padding:0 4px;'>✓ v%3 · актуальная</span>")
                               .arg(okBg, okFg).arg(fc.versionNum);
            cardStyle = QStringLiteral("margin:3px 0; padding:4px 8px; border:1px solid %1; border-left:3px solid %2; background:%3; color:%4; font-size:88%;")
                            .arg(borderCol, okBd, bgCol, textCol);
        } else if (fc.versionNum == 1) {
            const QString okBd = dark ? QStringLiteral("#22c55e") : QStringLiteral("#16a34a");
            cardStyle = QStringLiteral("margin:3px 0; padding:4px 8px; border:1px solid %1; border-left:3px solid %2; background:%3; color:%4; font-size:88%;")
                            .arg(borderCol, okBd, bgCol, textCol);
        } else {
            cardStyle = QStringLiteral("margin:3px 0; padding:4px 8px; border:1px solid %1; background:%2; color:%3; font-size:88%;")
                            .arg(borderCol, bgCol, textCol);
        }

        const QString titleLinkHtml = QStringLiteral(
            "<a href='%1' title='%2' style='color:%3; text-decoration:underline;'>%4 <b>%5</b></a>")
            .arg(primaryHref.toHtmlEscaped(),
                 primaryTip.toHtmlEscaped(),
                 linkColor,
                 icon,
                 dispName.toHtmlEscaped());

        out += QStringLiteral(
            "<div style='%1'>"
            "%2%3 <span style='color:%4;'>(%5)</span> · %6"
            "</div>")
            .arg(cardStyle, titleLinkHtml, versionBadge, mutedCol, sizeStr,
                 actionsParts.join(QStringLiteral(" · ")));
    }
    return out;
}

QJsonArray AiTranscriptRenderer::markdownToDocxBlocks(const QString &markdown)
{
    QJsonArray blocks;
    const QStringList lines = markdown.split(QChar('\n'));

    auto isTableRow = [](const QString &ln) {
        const QString t = ln.trimmed();
        return t.startsWith(QChar('|')) && t.contains(QChar('|')) && t.count(QChar('|')) >= 2;
    };
    auto isTableSep = [](const QString &ln) {
        const QString t = ln.trimmed();
        if (!t.startsWith(QChar('|'))) return false;
        static const QRegularExpression sepRe(QStringLiteral(R"(^[\|\s:\-]+$)"));
        return sepRe.match(t).hasMatch() && t.contains(QChar('-'));
    };
    auto splitCells = [](const QString &ln) -> QJsonArray {
        QString t = ln.trimmed();
        if (t.startsWith(QChar('|'))) t.remove(0, 1);
        if (t.endsWith(QChar('|'))) t.chop(1);
        QJsonArray arr;
        for (const QString &c : t.split(QChar('|'))) {
            arr.append(stripInlineMarkdownForPlainCell(c));
        }
        return arr;
    };

    bool inCode = false;
    QStringList codeBuf;
    QStringList paraBuf;

    auto flushPara = [&]() {
        if (!paraBuf.isEmpty()) {
            blocks.append(QJsonObject{
                {"type", QStringLiteral("paragraph")},
                {"text", paraBuf.join(QStringLiteral("\n"))}
            });
            paraBuf.clear();
        }
    };

    for (int i = 0; i < lines.size(); ++i) {
        const QString &raw = lines.at(i);
        const QString trimmed = raw.trimmed();

        if (trimmed.startsWith(QStringLiteral("```"))) {
            flushPara();
            if (!inCode) {
                inCode = true;
                codeBuf.clear();
            } else {
                inCode = false;
                if (!codeBuf.isEmpty()) {
                    blocks.append(QJsonObject{
                        {"type", QStringLiteral("paragraph")},
                        {"text", codeBuf.join(QStringLiteral("\n"))}
                    });
                }
                codeBuf.clear();
            }
            continue;
        }
        if (inCode) {
            codeBuf.append(raw);
            continue;
        }

        // Markdown table
        if (isTableRow(raw) && i + 1 < lines.size() && isTableSep(lines.at(i + 1))) {
            flushPara();
            const QJsonArray headers = splitCells(raw);
            i += 2; // skip header & separator
            QJsonArray rows;
            while (i < lines.size() && isTableRow(lines.at(i))) {
                rows.append(splitCells(lines.at(i)));
                ++i;
            }
            --i;
            blocks.append(QJsonObject{
                {"type", QStringLiteral("table")},
                {"headers", headers},
                {"rows", rows}
            });
            continue;
        }

        // Headings
        static const QRegularExpression hdrRe(QStringLiteral(R"(^(#{1,4})\s+(.+)$)"));
        const QRegularExpressionMatch hm = hdrRe.match(trimmed);
        if (hm.hasMatch()) {
            flushPara();
            blocks.append(QJsonObject{
                {"type", QStringLiteral("heading")},
                {"level", qBound(1, int(hm.captured(1).size()), 3)},
                {"text", stripInlineMarkdownForPlainCell(hm.captured(2))}
            });
            continue;
        }

        // Horizontal rule
        if (trimmed == QLatin1String("---") || trimmed == QLatin1String("***")) {
            flushPara();
            continue;
        }

        // Blank line flushes paragraph
        if (trimmed.isEmpty()) {
            flushPara();
            continue;
        }

        // Bullet or numbered list items become clean individual lines/paragraphs
        static const QRegularExpression bulletRe(QStringLiteral(R"(^[-*•]\s+(.+)$)"));
        const QRegularExpressionMatch bm = bulletRe.match(trimmed);
        if (bm.hasMatch()) {
            flushPara();
            blocks.append(QJsonObject{
                {"type", QStringLiteral("paragraph")},
                {"text", QStringLiteral("• ") + bm.captured(1)}
            });
            continue;
        }

        paraBuf.append(trimmed);
    }
    flushPara();
    if (inCode && !codeBuf.isEmpty()) {
        blocks.append(QJsonObject{
            {"type", QStringLiteral("paragraph")},
            {"text", codeBuf.join(QStringLiteral("\n"))}
        });
    }
    return blocks;
}

QString AiTranscriptRenderer::renderEntryHtml(const AiTranscriptEntry &entry,
                                              const QList<AiToolLogEntry> &toolLogs,
                                              bool dark,
                                              QList<AiCapturedTable> *capturedTables,
                                              QList<AiCapturedCodeBlock> *capturedCode,
                                              int entryIndex)
{
    if (entry.kind == AiTranscriptEntry::Kind::Message) {
        const QString textColor = entry.isUser
            ? (dark ? "#f1f5f9" : "#0f172a")
            : (dark ? "#e5e7eb" : "#1f2937");

        QString extrasHtml;
        if (!entry.images.isEmpty() && entryIndex >= 0) {
            extrasHtml += renderImageStripHtml(
                entry.images, QStringLiteral("vproject-ai://msg-image/%1").arg(entryIndex), dark);
        }
        if (!entry.files.isEmpty() && entryIndex >= 0) {
            extrasHtml += renderFileCardsHtml(
                entry.files,
                QStringLiteral("vproject-ai://msg-open-file/%1").arg(entryIndex),
                QStringLiteral("vproject-ai://msg-reveal-file/%1").arg(entryIndex),
                dark,
                QStringLiteral("vproject-ai://msg-preview-file/%1").arg(entryIndex),
                QStringLiteral("vproject-ai://msg-edit-dwg/%1").arg(entryIndex));
        }

        const QString bodyHtml = entry.rawText.trimmed().isEmpty()
            ? QString()
            : QString("<div style='margin-top:0px; margin-bottom:2px; color:%1; text-align:left;'>%2</div>")
                  .arg(textColor, formatMarkdownToHtml(entry.rawText, dark, capturedTables, capturedCode));

        if (entry.isUser) {
            // Distinct blue-accented card for Engineer's prompts so user turns stand out immediately when scrolling
            const QString accentCol = dark ? QStringLiteral("#3b82f6") : QStringLiteral("#2563eb");
            const QString cardBg = dark ? QStringLiteral("#172844") : QStringLiteral("#e8f1fd");
            const QString cardBorder = dark ? QStringLiteral("#2c4775") : QStringLiteral("#bfdbfe");
            const QString roleColor = dark ? QStringLiteral("#93c5fd") : QStringLiteral("#1d4ed8");
            return QString(
                "<table width='100%' cellspacing='0' cellpadding='0' style='margin-top:10px; margin-bottom:6px; border:1px solid %1; border-collapse:collapse;'>"
                "<tr>"
                "<td width='4' style='background-color:%2; padding:0;'></td>"
                "<td style='background-color:%3; padding:6px 10px; text-align:left;'>"
                "<div style='margin:0 0 3px 0; font-weight:bold; color:%4; text-align:left;'>👤 %5</div>"
                "%6%7"
                "</td>"
                "</tr></table>")
                .arg(cardBorder, accentCol, cardBg, roleColor,
                     entry.roleTitle.toHtmlEscaped(),
                     bodyHtml,
                     extrasHtml);
        }

        bool allSupersededFilesOnly = !entry.files.isEmpty() && entry.rawText.trimmed().isEmpty();
        if (allSupersededFilesOnly) {
            for (const auto &fc : entry.files) {
                if (!fc.superseded) { allSupersededFilesOnly = false; break; }
            }
        }
        if (allSupersededFilesOnly) {
            const QString roleColor = dark ? QStringLiteral("#64748b") : QStringLiteral("#64748b");
            return QString(
                "<p style='margin-top:4px; margin-bottom:1px; font-size:83%; color:%1; text-align:left;'>🗂 %2</p>%3%4")
                .arg(roleColor,
                     entry.roleTitle.toHtmlEscaped(),
                     bodyHtml,
                     extrasHtml);
        }
        // Distinct emerald-accented card for AI Engineer replies so they stand out clearly from tool/service rows
        const QString accentCol = dark ? QStringLiteral("#22c55e") : QStringLiteral("#16a34a");
        const QString cardBg = dark ? QStringLiteral("#17222b") : QStringLiteral("#f5fbf7");
        const QString cardBorder = dark ? QStringLiteral("#243e36") : QStringLiteral("#bfe8cd");
        const QString roleColor = dark ? QStringLiteral("#4ade80") : QStringLiteral("#15803d");
        return QString(
            "<table width='100%' cellspacing='0' cellpadding='0' style='margin-top:8px; margin-bottom:6px; border:1px solid %1; border-collapse:collapse;'>"
            "<tr>"
            "<td width='4' style='background-color:%2; padding:0;'></td>"
            "<td style='background-color:%3; padding:7px 10px; text-align:left;'>"
            "<div style='margin:0 0 4px 0; font-weight:bold; color:%4; text-align:left;'>🤖 %5</div>"
            "%6%7"
            "</td>"
            "</tr></table>")
            .arg(cardBorder, accentCol, cardBg, roleColor,
                 entry.roleTitle.toHtmlEscaped(),
                 bodyHtml,
                 extrasHtml);
    }

    if (entry.kind == AiTranscriptEntry::Kind::Thinking) {
        const QString txt = entry.rawText.trimmed();
        if (txt.isEmpty()) return QString();
        // Distinct muted lavender/violet palette (clearly separated from Engineer's blue card & AI's emerald answer)
        const QString bgCol = dark ? QStringLiteral("#262033") : QStringLiteral("#f6f2fb");
        const QString mutedCol = dark ? QStringLiteral("#a1a1aa") : QStringLiteral("#6b7280");
        const QString titleCol = dark ? QStringLiteral("#c4b5fd") : QStringLiteral("#7c3aed");

        const QString flat = txt.simplified();
        if (flat.size() <= 190) {
            return QString(
                "<p style='margin-top:3px; margin-bottom:3px; margin-left:8px; background-color:%1; color:%2; font-size:84%; text-align:left;'>"
                "<span style='color:%3; font-weight:bold;'>💭 Размышления:</span> <i>%4</i>"
                "</p>")
                .arg(bgCol, mutedCol, titleCol, flat.toHtmlEscaped());
        }
        const QString preview = flat.left(180).toHtmlEscaped() + QStringLiteral("…");
        const QString linkHtml = (entry.thinkingIndex >= 0)
            ? QStringLiteral(" · <a href=\"vproject-ai://thinking/%1\">развернуть полностью (%2 симв.)</a>")
                  .arg(entry.thinkingIndex)
                  .arg(txt.size())
            : QString();
        return QString(
            "<p style='margin-top:3px; margin-bottom:3px; margin-left:8px; background-color:%1; color:%2; font-size:84%; text-align:left;'>"
            "<span style='color:%3; font-weight:bold;'>💭 Размышления:</span> <i>%4</i>%5"
            "</p>")
            .arg(bgCol, mutedCol, titleCol, preview, linkHtml);
    }

    if (entry.kind == AiTranscriptEntry::Kind::ToolLog) {
        if (entry.toolLogIndex < 0 || entry.toolLogIndex >= toolLogs.size()) return QString();
        const auto &log = toolLogs[entry.toolLogIndex];
        const QString mutedColor = dark ? QStringLiteral("#8b95a5") : QStringLiteral("#64748b");
        const QString targetColor = dark ? QStringLiteral("#9ca3af") : QStringLiteral("#475569");
        const QString okColor = dark ? QStringLiteral("#81c784") : QStringLiteral("#2e7d32");
        const QString warnColor = dark ? QStringLiteral("#ffb74d") : QStringLiteral("#e65100");
        const QString errColor = dark ? QStringLiteral("#ef9a9a") : QStringLiteral("#c62828");

        QString badge;
        if (log.staged) {
            badge = QString("<span style='color:%1;'>В план (ждёт ревью)</span>").arg(warnColor);
        } else if (log.ok) {
            const QString outPart = log.outcomeSummary.isEmpty()
                ? QString()
                : QString(" (%1)").arg(log.outcomeSummary.toHtmlEscaped());
            badge = QString("<span style='color:%1;'>Готово%2</span>").arg(okColor, outPart);
        } else {
            badge = QString("<span style='color:%1;'>Ошибка%2</span>")
                        .arg(errColor,
                             log.shortError.isEmpty() ? "" : QString(" (%1)").arg(log.shortError.toHtmlEscaped()));
        }

        const QString targetPart = log.targetSummary.isEmpty()
            ? QString()
            : QString(": <span style='color:%1;'>%2</span>").arg(targetColor, log.targetSummary.toHtmlEscaped());

        // Keep intermediate tool log rows compact (never spam draft thumbnails mid-iteration;
        // full final thumbnails & file cards are shown cleanly once on the final assistant response!)
        QString mediaLinks;
        if (!log.images.isEmpty()) {
            const QString imgLbl = log.images.size() > 1
                ? QStringLiteral("🖼 виды (%1)").arg(log.images.size())
                : QStringLiteral("🖼 вид");
            mediaLinks += QStringLiteral(" · <a href=\"vproject-ai://tool-image/%1/0\">%2</a>")
                              .arg(entry.toolLogIndex)
                              .arg(imgLbl);
        }
        if (!log.files.isEmpty()) {
            const int maxInlineFiles = qMin(log.files.size(), 6);
            for (int fIdx = 0; fIdx < maxInlineFiles; ++fIdx) {
                const auto &fc = log.files.at(fIdx);
                const QFileInfo ffi(fc.filePath);
                const QString ext = ffi.suffix().toLower();
                const QString fname = fc.label.isEmpty() ? ffi.fileName() : fc.label;
                const QString icon = iconForArtifactExt(ext);
                const QString tip = contextualTipForExt(ext);
                const bool isCad = (ext == QLatin1String("dwg") || ext == QLatin1String("dxf"));
                const bool isOfficeOrPdfOrIfc = (ext == QLatin1String("pdf") ||
                                                 ext == QLatin1String("ifc") ||
                                                 ext == QLatin1String("docx") || ext == QLatin1String("doc") ||
                                                 ext == QLatin1String("rtf") ||
                                                 ext == QLatin1String("xlsx") || ext == QLatin1String("xls"));
                if (isCad) {
                    mediaLinks += QStringLiteral(" · <a href=\"vproject-ai://tool-edit-dwg/%1/%2\" title=\"%3\">%4 %5</a>")
                                      .arg(entry.toolLogIndex)
                                      .arg(fIdx)
                                      .arg(tip.toHtmlEscaped(), icon, fname.toHtmlEscaped());
                    mediaLinks += QStringLiteral(" · <a href=\"vproject-ai://tool-preview-file/%1/%2\" title=\"Быстрое превью чертежа\">Превью</a>")
                                      .arg(entry.toolLogIndex)
                                      .arg(fIdx);
                } else if (isOfficeOrPdfOrIfc) {
                    mediaLinks += QStringLiteral(" · <a href=\"vproject-ai://tool-preview-file/%1/%2\" title=\"%3\">%4 %5</a>")
                                      .arg(entry.toolLogIndex)
                                      .arg(fIdx)
                                      .arg(tip.toHtmlEscaped(), icon, fname.toHtmlEscaped());
                } else {
                    mediaLinks += QStringLiteral(" · <a href=\"vproject-ai://tool-open-file/%1/%2\">%3 %4</a>")
                                      .arg(entry.toolLogIndex)
                                      .arg(fIdx)
                                      .arg(icon, fname.toHtmlEscaped());
                }
                mediaLinks += QStringLiteral(" <a href=\"vproject-ai://tool-reveal-file/%1/%2\" title=\"Показать в папке\" style=\"text-decoration:none;\">📁</a>")
                                  .arg(entry.toolLogIndex)
                                  .arg(fIdx);
            }
            if (log.files.size() > maxInlineFiles) {
                mediaLinks += QStringLiteral(" (+%1)").arg(log.files.size() - maxInlineFiles);
            }
        }

        return QString("<p style='margin-top:1px; margin-bottom:1px; margin-left:8px; color:%1; font-size:84%; text-align:left;'>"
                       "⚙ <i>%2</i>%3 → %4 · <a href=\"vproject-ai://tool/%5\">%6</a>%7"
                       "</p>")
            .arg(mutedColor,
                 log.friendlyName.toHtmlEscaped(),
                 targetPart,
                 badge)
            .arg(entry.toolLogIndex)
            .arg(log.ok ? QStringLiteral("детали") : QStringLiteral("подробнее"),
                 mediaLinks);
    }

    if (entry.isError) {
        const QString errColor = dark ? QStringLiteral("#ef9a9a") : QStringLiteral("#c62828");
        return QString("<p style='margin-top:5px; margin-bottom:5px; color:%1; font-size:90%; text-align:left;'>%2</p>")
            .arg(errColor, entry.rawText);
    }
    const QString noteColor = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");
    return QString("<p style='margin-top:2px; margin-bottom:2px; margin-left:8px; color:%1; font-size:84%; text-align:left;'>%2</p>")
        .arg(noteColor, entry.rawText);
}

QString AiTranscriptRenderer::renderStreamingPreviewHtml(const QString &roleTitle,
                                                         const QString &partialMarkdown,
                                                         bool dark,
                                                         const QString &partialReasoning)
{
    const QString roleColor = dark ? QStringLiteral("#4ade80") : QStringLiteral("#15803d");
    const QString textColor = dark ? QStringLiteral("#e5e7eb") : QStringLiteral("#1f2937");
    const QString cursorHtml = QStringLiteral(" <span style='color:%1;'>▌</span>").arg(roleColor);

    QString out;
    const QString trimmedR = partialReasoning.trimmed();
    if (!trimmedR.isEmpty()) {
        const QString borderCol = dark ? QStringLiteral("#8b5cf6") : QStringLiteral("#a78bfa");
        const QString bgCol = dark ? QStringLiteral("#262033") : QStringLiteral("#f6f2fb");
        const QString mutedCol = dark ? QStringLiteral("#a1a1aa") : QStringLiteral("#6b7280");
        const QString titleCol = dark ? QStringLiteral("#c4b5fd") : QStringLiteral("#7c3aed");
        // Single-line live tail (no <br>) showing the latest thought fragment without vertical height bouncing
        const QString flat = trimmedR.simplified();
        const QString preview = flat.size() > 110
            ? (QStringLiteral("…") + flat.right(110).toHtmlEscaped())
            : flat.toHtmlEscaped();
        out += QString(
            "<div style='margin:3px 0; padding:4px 8px; border-left:2px solid %1; background-color:%2; color:%3; font-size:88%; text-align:left;'>"
            "<span style='color:%4; font-weight:bold;'>💭 Размышления ИИ (%5 симв.):</span> <i>%6</i>%7"
            "</div>")
            .arg(borderCol, bgCol, mutedCol, titleCol)
            .arg(trimmedR.size())
            .arg(preview, partialMarkdown.trimmed().isEmpty() ? cursorHtml : QString());
    }

    if (!partialMarkdown.trimmed().isEmpty() || trimmedR.isEmpty()) {
        out += QString(
            "<div style='margin:5px 0; padding:5px 8px; border-left:3px solid %1; color:%2; text-align:left;'>"
            "<div style='font-weight:bold; color:%1; margin-bottom:2px; text-align:left;'>🤖 %3</div>"
            "<div style='text-align:left;'>%4%5</div>"
            "</div>")
            .arg(roleColor,
                 textColor,
                 roleTitle.toHtmlEscaped(),
                 formatMarkdownToHtml(partialMarkdown, dark, nullptr, nullptr),
                 cursorHtml);
    }
    return out;
}

int AiTranscriptRenderer::findSafeMarkdownCommitEnd(const QString &markdown, int fromOffset)
{
    const int len = markdown.size();
    if (fromOffset < 0 || fromOffset >= len) {
        return qBound(0, fromOffset, len);
    }

    bool inCodeBlock = false;
    bool hasContent = false;
    int safeEnd = fromOffset;
    int pos = fromOffset;

    while (pos < len) {
        const int nl = markdown.indexOf(QChar('\n'), pos);
        if (nl < 0) {
            break; // Never commit an unterminated line
        }
        const QStringView lineView = QStringView(markdown).mid(pos, nl - pos).trimmed();
        if (lineView.startsWith(u"```")) {
            inCodeBlock = !inCodeBlock;
            hasContent = true;
        } else if (!inCodeBlock && lineView.isEmpty()) {
            if (hasContent) {
                safeEnd = nl + 1;
            }
        } else if (!lineView.isEmpty()) {
            hasContent = true;
        }
        pos = nl + 1;
    }

    if (safeEnd > fromOffset) {
        int p = safeEnd;
        while (p < len) {
            const int nl = markdown.indexOf(QChar('\n'), p);
            if (nl < 0) break;
            if (QStringView(markdown).mid(p, nl - p).trimmed().isEmpty()) {
                p = nl + 1;
                safeEnd = p;
            } else {
                break;
            }
        }
    }
    return safeEnd;
}

QString AiTranscriptRenderer::renderStreamingHeaderHtml(const QString &roleTitle,
                                                        bool dark,
                                                        const QString &partialReasoning)
{
    const QString roleColor = dark ? "#81c784" : "#2e7d32";
    QString out;
    const QString trimmedR = partialReasoning.trimmed();
    if (!trimmedR.isEmpty()) {
        const QString bgCol = dark ? "#262033" : "#f6f2fb";
        const QString mutedCol = dark ? "#c4b5fd" : "#6b5b84";
        const QString titleCol = dark ? "#d8b4fe" : "#7c3aed";
        const QString flat = trimmedR.simplified();
        const QString preview = flat.size() > 240
            ? (flat.left(240).toHtmlEscaped() + QStringLiteral("…"))
            : flat.toHtmlEscaped();
        out += QString(
            "<p style='margin-top:6px; margin-bottom:4px; background-color:%1; color:%2; font-size:88%; text-align:left;'>"
            "<span style='color:%3; font-weight:bold;'>💭 Размышления (%4 симв.):</span> <i>%5</i>"
            "</p>")
            .arg(bgCol, mutedCol, titleCol)
            .arg(trimmedR.size())
            .arg(preview);
    }
    // Exact same header markup as final renderEntryHtml(Kind::Message) -> seamless transition!
    out += QString(
        "<p style='margin-top:9px; margin-bottom:3px; font-weight:bold; color:%1; text-align:left;'>🤖 %2</p>")
        .arg(roleColor, roleTitle.toHtmlEscaped());
    return out;
}

QString AiTranscriptRenderer::renderStreamingChunkHtml(const QString &markdownChunk,
                                                       bool dark,
                                                       bool withCursor)
{
    const QString roleColor = dark ? "#81c784" : "#2e7d32";
    const QString textColor = dark ? "#e5e7eb" : "#1f2937";
    QString bodyHtml = markdownChunk.isEmpty()
        ? QString()
        : formatMarkdownToHtml(markdownChunk, dark, nullptr, nullptr);

    if (withCursor) {
        const QString cursorSpan = QStringLiteral(" <span style='color:%1;'>▌</span>").arg(roleColor);
        // Embed cursor inline inside last </p> if present so it never jumps onto an extra blank line
        if (bodyHtml.endsWith(QStringLiteral("</p>"))) {
            bodyHtml.insert(bodyHtml.size() - 4, cursorSpan);
        } else {
            bodyHtml += cursorSpan;
        }
    }

    return QString(
        "<div style='margin-top:0px; margin-bottom:2px; color:%1; text-align:left;'>%2</div>")
        .arg(textColor, bodyHtml);
}

void AiTranscriptRenderer::sanitizeDocumentBlocks(QTextDocument *doc, int fromBlockNumber)
{
    if (!doc) return;
    QTextBlock blk = doc->findBlockByNumber(qMax(0, fromBlockNumber));
    while (blk.isValid()) {
        QTextCursor bc(blk);
        if (!bc.currentTable()) {
            QTextBlockFormat bf = blk.blockFormat();
            bool modified = false;
            const Qt::Alignment align = bf.alignment();
            if ((align & Qt::AlignHCenter) || (align & Qt::AlignRight) || (align & Qt::AlignJustify)) {
                bf.setAlignment(Qt::AlignLeft);
                modified = true;
            }
            if (!bc.currentList() && bf.indent() > 0) {
                bf.setIndent(0);
                modified = true;
            }
            if (!bc.currentList() && bf.leftMargin() > 16.0) {
                bf.setLeftMargin(0);
                modified = true;
            }
            if (bc.currentList() && bf.leftMargin() > 0.0) {
                bf.setLeftMargin(0);
                modified = true;
            }
            if (modified) {
                bc.setBlockFormat(bf);
            }
            // Prevent anchor/link focus formatting from leaking into empty trailing or plain blocks
            QTextCharFormat bcf = blk.charFormat();
            if (bcf.isAnchor() || !bcf.anchorHref().isEmpty()) {
                bcf.setAnchor(false);
                bcf.setAnchorHref(QString());
                bc.setBlockCharFormat(bcf);
            }
        }
        blk = blk.next();
    }
}

void AiTranscriptRenderer::appendCleanHtml(QTextDocument *doc, const QString &html)
{
    if (!doc || html.isEmpty()) return;

    const bool wasEmpty = doc->isEmpty();
    QTextCursor cur = doc->rootFrame()->lastCursorPosition();
    cur.beginEditBlock();

    QTextBlockFormat cleanBf;
    cleanBf.setAlignment(Qt::AlignLeft);
    cleanBf.setLeftMargin(0);
    cleanBf.setRightMargin(0);
    cleanBf.setIndent(0);
    cleanBf.setTextIndent(0);
    QTextCharFormat cleanCf;
    cleanCf.setAnchor(false);
    cleanCf.setAnchorHref(QString());

    if (!wasEmpty) {
        cur.insertBlock(cleanBf, cleanCf);
    } else {
        cur.setBlockFormat(cleanBf);
        cur.setCharFormat(cleanCf);
    }
    if (QTextList *lst = cur.currentList()) {
        lst->remove(cur.block());
    }

    const int startBlockNum = cur.blockNumber();
    cur.insertHtml(html);

    // Sanitize every newly appended block outside of table cells: Qt's QTextHtmlImporter can otherwise
    // leak text-align:center (e.g. from image-strip <td>) or stale indent into trailing/root blocks!
    sanitizeDocumentBlocks(doc, startBlockNum);

    cur.endEditBlock();
}

int AiTranscriptRenderer::stagedUploadSupersedeIndex(const QList<AiStagedAction> &existing,
                                                     const AiStagedAction &incoming,
                                                     const QString &sourceDraftPath,
                                                     const QSet<QString> &currentTurnActionIds)
{
    const bool isUploadOrVersion = (incoming.toolName == QLatin1String("load_document_file") ||
                                    incoming.toolName == QLatin1String("create_document_version"));
    if (!isUploadOrVersion) {
        return -1;
    }

    const QString normSrc = sourceDraftPath.trimmed().isEmpty()
        ? QString()
        : QDir::cleanPath(QFileInfo(sourceDraftPath).absoluteFilePath()).toLower();

    const int inPlotId = incoming.arguments.value("plot_id").toInt(0);
    const int inProjId = incoming.arguments.value("project_id").toInt(0);
    const QString inExt = QFileInfo(incoming.previewFilePath.isEmpty()
                                        ? incoming.arguments.value("file_path").toString()
                                        : incoming.previewFilePath).suffix().toLower();
    const QString inCode = incoming.arguments.value("code").toString().trimmed().toLower();
    const QString inSheet = incoming.arguments.value("sheet").toString().trimmed().toLower();

    for (int i = existing.size() - 1; i >= 0; --i) {
        const auto &ex = existing.at(i);
        const bool exIsUploadOrVersion = (ex.toolName == QLatin1String("load_document_file") ||
                                          ex.toolName == QLatin1String("create_document_version"));
        if (!exIsUploadOrVersion) continue;

        // 1. Direct draft modification chain: incoming edited the local draft file staged by existing[i]
        if (!normSrc.isEmpty() && !ex.previewFilePath.isEmpty()) {
            const QString exPath = QDir::cleanPath(QFileInfo(ex.previewFilePath).absoluteFilePath()).toLower();
            if (exPath == normSrc) {
                return i;
            }
        }

        // 2. Updating the exact same existing VProject plot_id
        const int exPlotId = ex.arguments.value("plot_id").toInt(0);
        if (inPlotId > 0 && exPlotId == inPlotId) {
            return i;
        }

        // 3. Uploading a new document into the same project with the same file type
        const int exProjId = ex.arguments.value("project_id").toInt(0);
        if (inPlotId <= 0 && exPlotId <= 0 && inProjId > 0 && exProjId == inProjId) {
            const QString exExt = QFileInfo(ex.previewFilePath.isEmpty()
                                                ? ex.arguments.value("file_path").toString()
                                                : ex.previewFilePath).suffix().toLower();
            if (!inExt.isEmpty() && !exExt.isEmpty() && inExt != exExt) {
                continue;
            }
            const QString exCode = ex.arguments.value("code").toString().trimmed().toLower();
            const QString exSheet = ex.arguments.value("sheet").toString().trimmed().toLower();

            // Exact same code + sheet (including both empty) always supersedes
            if (inCode == exCode && inSheet == exSheet) {
                return i;
            }

            // Within the same agent turn, iterative regeneration of the same single deliverable supersedes
            // unless the agent explicitly created two different non-empty sheets or two different non-empty codes.
            if (currentTurnActionIds.contains(ex.id)) {
                const bool distinctSheets = !inSheet.isEmpty() && !exSheet.isEmpty() && inSheet != exSheet;
                const bool distinctCodes = !inCode.isEmpty() && !exCode.isEmpty() && inCode != exCode;
                if (!distinctSheets && !distinctCodes) {
                    return i;
                }
            }
        }
    }
    return -1;
}

QString AiTranscriptRenderer::formatPlanExecutionContextNote(const QList<AiExecutedPlanOutcome> &outcomes,
                                                             const QList<AiStagedAction> &remainingStaged)
{
    if (outcomes.isEmpty()) return QString();

    int okCount = 0;
    int failCount = 0;
    QStringList lines;
    for (const auto &o : outcomes) {
        if (o.ok) {
            ++okCount;
            QStringList facts;
            const QJsonObject &r = o.resultObj;
            const int newPlotId = r.value(QStringLiteral("new_plot_id")).toInt(0);
            const int updPlotId = r.value(QStringLiteral("updated_plot_id")).toInt(0);
            const int plotId = r.value(QStringLiteral("plot_id")).toInt(0);
            const int effPlotId = newPlotId > 0 ? newPlotId : (updPlotId > 0 ? updPlotId : plotId);
            if (effPlotId > 0) facts << QStringLiteral("plot_id=%1").arg(effPlotId);
            if (r.value(QStringLiteral("old_plot_id")).toInt(0) > 0 && newPlotId > 0) {
                facts << QStringLiteral("предыдущий plot_id=%1").arg(r.value(QStringLiteral("old_plot_id")).toInt(0));
            }
            const int projId = r.value(QStringLiteral("project_id")).toInt(0);
            if (projId > 0) facts << QStringLiteral("project_id=%1").arg(projId);
            const int treeId = r.value(QStringLiteral("tree_id")).toInt(r.value(QStringLiteral("new_type_id")).toInt(0));
            const QString treePath = !r.value(QStringLiteral("tree_path")).toString().trimmed().isEmpty()
                ? r.value(QStringLiteral("tree_path")).toString().trimmed()
                : r.value(QStringLiteral("new_tree_path")).toString().trimmed();
            if (treeId > 0 || !treePath.isEmpty()) {
                facts << (!treePath.isEmpty()
                              ? QStringLiteral("ветка=«%1» (type_id=%2)").arg(treePath).arg(treeId)
                              : QStringLiteral("type_id=%1").arg(treeId));
            }
            const QString oldVer = r.value(QStringLiteral("old_version_int")).toString().trimmed();
            const QString newVer = r.value(QStringLiteral("new_version_int")).toString().trimmed();
            if (!oldVer.isEmpty() && !newVer.isEmpty()) {
                facts << QStringLiteral("версия=%1→%2").arg(oldVer, newVer);
            } else if (!r.value(QStringLiteral("version_int")).toString().trimmed().isEmpty()) {
                facts << QStringLiteral("версия=%1").arg(r.value(QStringLiteral("version_int")).toString().trimmed());
            }
            for (const QString &idKey : {QStringLiteral("task_id"), QStringLiteral("letter_id"),
                                         QStringLiteral("techspec_id"), QStringLiteral("approval_id"),
                                         QStringLiteral("contract_id"), QStringLiteral("volume_id")}) {
                const int v = r.value(idKey).toInt(0);
                if (v > 0) facts << QStringLiteral("%1=%2").arg(idKey).arg(v);
            }
            const QString mode = r.value(QStringLiteral("mode")).toString().trimmed();
            if (!mode.isEmpty()) facts << QStringLiteral("mode=%1").arg(mode);

            const QString factsStr = facts.isEmpty() ? QString() : (QStringLiteral(" [") + facts.join(QStringLiteral(", ")) + QStringLiteral("]"));
            lines << QStringLiteral("- ✅ ВЫПОЛНЕНО И СОХРАНЕНО %1 (staged_id=%2, %3): %4%5")
                         .arg(AiHostRegistry::identity().storageLabelLoc.toUpper(),
                              o.stagedId, o.toolName, o.summary, factsStr);
        } else {
            ++failCount;
            lines << QStringLiteral("- ❌ ОШИБКА ПРИ СОХРАНЕНИИ (staged_id=%1, %2): %3 → %4")
                         .arg(o.stagedId, o.toolName, o.summary, o.error);
        }
    }

    QString remLine;
    if (remainingStaged.isEmpty()) {
        remLine = QStringLiteral("Очередь черновика плана сейчас ПУСТА (все утверждённые действия уже выполнены).");
    } else {
        QStringList remItems;
        for (const auto &r : remainingStaged) {
            remItems << QStringLiteral("%1 (%2)").arg(r.summary, r.id);
        }
        remLine = QStringLiteral("В очереди черновика плана ещё осталось действий: %1 — %2.")
                      .arg(remainingStaged.size())
                      .arg(remItems.join(QStringLiteral("; ")));
    }

    const auto hostId = AiHostRegistry::identity();
    return QStringLiteral(
        "[Событие интерфейса — пользователь УТВЕРДИЛ И ПРИМЕНИЛ план изменений %1 (успешно: %2, ошибок: %3):\n"
        "%4\n"
        "%5\n"
        "ВАЖНО: Успешно выполненные пункты УЖЕ реально записаны %6! НЕ утверждай, что документ ещё «не записан» или «висит черновиком». "
        "Если пользователь просит сменить ветку дерева или поправить реквизиты уже загруженного документа — используй update_plot_metadata(plot_id=<реальный plot_id из итога выше>, type_id=...) "
        "вместо повторной загрузки дубликата!]")
        .arg(hostId.storageLabelLoc)
        .arg(okCount)
        .arg(failCount)
        .arg(lines.join(QLatin1Char('\n')), remLine, hostId.storageLabelAcc);
}

QString AiTranscriptRenderer::formatPlanDiscardContextNote(const QStringList &discardedSummaries,
                                                           const QList<AiStagedAction> &remainingStaged,
                                                           bool discardedAll)
{
    if (discardedAll) {
        const QString listStr = discardedSummaries.isEmpty()
            ? QStringLiteral("(список был пуст)")
            : discardedSummaries.join(QStringLiteral("; "));
        return QStringLiteral(
            "[Событие интерфейса — пользователь ОТКЛОНИЛ и очистил черновик плана (%1 действий: %2). "
            "Изменения %3 НЕ сохранялись; очередь плана сейчас пуста.]")
            .arg(discardedSummaries.size())
            .arg(listStr, AiHostRegistry::identity().storageLabelAcc);
    }

    QString remLine;
    if (remainingStaged.isEmpty()) {
        remLine = QStringLiteral("Очередь черновика плана теперь пуста.");
    } else {
        QStringList remItems;
        for (const auto &r : remainingStaged) {
            remItems << QStringLiteral("%1 (%2)").arg(r.summary, r.id);
        }
        remLine = QStringLiteral("В очереди плана осталось действий: %1 — %2.")
                      .arg(remainingStaged.size())
                      .arg(remItems.join(QStringLiteral("; ")));
    }
    return QStringLiteral(
        "[Событие интерфейса — пользователь изменил очередь плана в окне ревью (удалено пунктов: %1%2). %3]")
        .arg(discardedSummaries.size())
        .arg(discardedSummaries.isEmpty() ? QString() : (QStringLiteral(": ") + discardedSummaries.join(QStringLiteral("; "))))
        .arg(remLine);
}
