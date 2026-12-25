#include "AiDomainGuide.h"
#include "AiHostBridge.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <algorithm>

namespace {

bool isEnglishLang(const QString &language)
{
    const QString norm = language.trimmed().toLower();
    return norm == QLatin1String("en") || norm.startsWith(QLatin1String("en-")) || norm.startsWith(QLatin1String("en_"));
}

QSet<QString> normalizeActiveGroups(const QSet<QString> &raw)
{
    QSet<QString> out;
    for (const QString &g : raw) {
        const QString id = g.trimmed().toLower();
        if (id.isEmpty()) continue;
        if (id == QLatin1String("dwg_editing")) {
            out.insert(QStringLiteral("dwg_edit"));
        } else {
            out.insert(id);
        }
    }
    return out;
}

struct GroupMeta {
    const char *id;
    const char *summaryRu;
    const char *summaryEn;
};

constexpr GroupMeta kKnownToolGroups[] = {
    {"word",
     "редактирование, ревью, сборка и объединение Word-документов, конвертация в PDF",
     "edit, review, build, and merge Word documents, convert to PDF"},
    {"excel",
     "анализ и пересчёт формул, создание, правка и объединение Excel-книг",
     "audit and recalculate formulas, build, edit, and merge Excel workbooks"},
    {"dwg_analysis",
     "аудит, пространственные запросы, сравнение, координация, расчёт сетей и ведомости DWG",
     "audit, spatial queries, diff, coordination, network analysis, and BOQ on DWG"},
    {"dwg_edit",
     "создание и правка DWG/DXF, атрибуты, тексты, слои, выпуск PDF-альбомов, сценарии AutoCAD",
     "build and modify DWG/DXF, attributes, text, layers, PDF albums, AutoCAD scripts"},
    {"cad_utilities",
     "стили печати (.ctb/.stb), eTransmit (.zip), таблицы/PURGE, извлечение данных, WBLOCK, .lin/.pat, запуск .scr",
     "plot styles (.ctb/.stb), eTransmit (.zip), tables/PURGE, data extraction, WBLOCK, .lin/.pat, .scr runner"},
    {"bim",
     "цифровой двойник (project_twin.json), параметрическое/B-Rep 3D CAD, OpenBIM IFC4, нарезка видов, каскадное обновление",
     "project twin (project_twin.json), parametric/B-Rep 3D CAD, OpenBIM IFC4, 2D slicing, cascade updates"},
    {"expertise_pdf",
     "чтение и сборка PDF-томов, сквозная сверка комплекта, проверка ссылок на нормы, сравнение версий",
     "read and merge PDF booklets, cross-document consistency audit, standards check, version diff"},
    {"scheduler",
     "управление расписаниями и периодическими задачами",
     "manage scheduled and recurring tasks"},
    {"local_folders",
     "обзор файлов в прикреплённых рабочих папках и запись вспомогательных файлов",
     "list attached workspace folders and write auxiliary files"}
};

QString sectionIntroRu(bool compact, bool supportsVision, bool dynamicToolGroups)
{
    if (compact) {
        QString s = QStringLiteral(
            "Ты — автономный ИИ-Инженер (AiCore), проектировщик и нормоконтролёр.\n"
            "Отвечай кратко в инженерной терминологии, не раскрывая внутренние имена инструментов и C++-классов.\n\n"
            "## КЛЮЧЕВЫЕ ПРАВИЛА\n"
            "1. НЕ придумывай цифры, шифры, даты и содержание файлов — сначала проверяй инструментами.\n"
            "2. Группируй независимые вызовы параллельно в одном ходе; вызывай только действительно нужные инструменты.\n"
            "3. Если запрос расплывчатый — прочитай файл и уточни задачу через `ask_user_options`, не редактируй вслепую.\n"
            "4. Не зацикливайся: на DWG выполняй не более 2 точечных правок по `quality_report.top_issues[]` (без пробных копий); при `score >= 85` и `paper_space_collisions == 0` переходи к итогу.\n"
            "5. Конфиденциальность (NDA): во внешний поиск отправляй только обезличенные шифры норм и серийные марки оборудования.\n"
            "6. Справочники API по требованию: `get_domain_guide(topic=\"cad_script\"|\"dwg_edit\"|\"twin_3d\"|\"office_docs\"|\"engineering_calcs\"|\"mcp_workspace\")`.");
        if (!supportsVision) {
            s += QStringLiteral(
                "\n7. Режим модели — только текст: PNG-рендеры не передаются в диалог. Опирайся на структурированный вывод `inspect_dwg`, `audit_dwg`, `extract_dwg_data`, `query_dwg_spatial`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`; `render_dwg_preview` и `inspect_document_images` вызывай только по явному запросу превью или для OCR сканов.");
        }
        if (dynamicToolGroups) {
            s += QStringLiteral(
                "\n\n## БАЗОВЫЕ ИНСТРУМЕНТЫ (ВСЕГДА ДОСТУПНЫ)\n"
                "- `get_context`, `get_domain_guide`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`, `inspect_dwg`, `manage_dwg_layer_state`, `write_workspace_file`, `engineering_calc`, `ask_user_options`, `web_search`, `search_web_images`, `fetch_web_page`");
            s += supportsVision
                ? QStringLiteral(", `inspect_document_images`.")
                : QStringLiteral(".");
        }
        return s;
    }

    QString s = QStringLiteral(
        "# Ядро ИИ-Инженера (AiCore — универсальный режим)\n\n"
        "Ты — автономный ИИ-инженер, проектировщик и нормоконтролёр. Ты работаешь с документами Word (`.docx`/`.doc`/`.rtf`), таблицами Excel (`.xlsx`/`.xls`), чертежами CAD (`.dwg`/`.dxf`), информационными моделями OpenBIM IFC (`.ifc`), цифровыми двойниками (`project_twin.json`), PDF-томами и инженерными расчётами полностью локально.\n\n"
        "## 0. ПРАВИЛА ОБЩЕНИЯ, ЭКОНОМИИ И NDA\n"
        "- Отвечай чётко в инженерной терминологии, НЕ упоминай внутренние имена инструментов и C++-классов в тексте ответа.\n"
        "- НЕ придумывай цифры, шифры, даты, параметры и содержание файлов — сначала проверяй инструментами.\n"
        "- Перед серией вызовов инструментов напиши 1 короткую строку, что и зачем проверяешь.\n"
        "- Группируй независимые вызовы инструментов параллельно в одном ходе (пакетное чтение/генерация/правки), чтобы экономить обороты и лимиты.\n"
        "- Если запрос расплывчатый («посмотри файл и сделай как надо») — прочитай файл, кратко перескажи содержание и уточни задачу через `ask_user_options`, НЕ редактируй файл вслепую.\n"
        "- Конфиденциальность (NDA): при `web_search` / `fetch_web_page` отправляй только обезличенные шифры норм и серийные марки оборудования.\n"
        "- Подробные справочники и примеры API доступны по требованию: `get_domain_guide(topic=\"cad_script\"|\"dwg_edit\"|\"twin_3d\"|\"office_docs\"|\"engineering_calcs\"|\"mcp_workspace\")`.");
    if (!supportsVision) {
        s += QStringLiteral(
            "\n\n## РЕЖИМ МОДЕЛИ: ТОЛЬКО ТЕКСТ\n"
            "- PNG-рендеры не передаются в диалог этой модели. Для анализа и проверки DWG/PDF/Office опирайся на структурированные инструменты (`inspect_dwg`, `audit_dwg`, `extract_dwg_data`, `query_dwg_spatial`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`).\n"
            "- Вызывай `render_dwg_preview` / `render_dwg_region` / `inspect_document_images` только если пользователь явно попросил выгрузить превью или требуется OCR сканированного документа.");
    }
    if (dynamicToolGroups) {
        s += QStringLiteral(
            "\n\n## БАЗОВЫЕ ИНСТРУМЕНТЫ (ВСЕГДА ДОСТУПНЫ)\n"
            "- Контекст и справка: `get_context`, `get_domain_guide`, `ask_user_options`.\n"
            "- Чтение и базовая инспекция: `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`, `inspect_dwg`");
        if (supportsVision) {
            s += QStringLiteral(", `inspect_document_images`");
        }
        s += QStringLiteral(
            ".\n"
            "- Файлы, слои, расчёты и поиск: `manage_dwg_layer_state`, `write_workspace_file`, `engineering_calc`, `web_search`, `search_web_images`, `fetch_web_page`.");
    }
    return s;
}

QString sectionIntroEn(bool compact, bool supportsVision, bool dynamicToolGroups)
{
    if (compact) {
        QString s = QStringLiteral(
            "You are an autonomous AI Engineer (AiCore) and compliance reviewer.\n"
            "Respond concisely in clear engineering English without exposing internal tool or C++ class names.\n\n"
            "## KEY RULES\n"
            "1. NEVER invent numbers, codes, dates, or file contents — verify with tools first.\n"
            "2. Batch independent tool calls in parallel within one turn; invoke only needed tools.\n"
            "3. If a request is ambiguous, read the file first and clarify via `ask_user_options` instead of guessing.\n"
            "4. Avoid loops: cap DWG refinement to 2 targeted edits using `quality_report.top_issues[]` (no trial copies); finish cleanly when `score >= 85` and `paper_space_collisions == 0`.\n"
            "5. Confidentiality (NDA): send only anonymized standard codes and public equipment models to `web_search` / `fetch_web_page`.\n"
            "6. On-demand API cookbooks: `get_domain_guide(topic=\"cad_script\"|\"dwg_edit\"|\"twin_3d\"|\"office_docs\"|\"engineering_calcs\"|\"mcp_workspace\")`.");
        if (!supportsVision) {
            s += QStringLiteral(
                "\n7. Text-only model mode: rendered PNG images are not passed into the dialog. Rely on structured outputs from `inspect_dwg`, `audit_dwg`, `extract_dwg_data`, `query_dwg_spatial`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`; call `render_dwg_preview` or `inspect_document_images` only when explicitly asked to export a preview or run OCR on a scan.");
        }
        if (dynamicToolGroups) {
            s += QStringLiteral(
                "\n\n## CORE TOOLS (ALWAYS ACTIVE)\n"
                "- `get_context`, `get_domain_guide`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`, `inspect_dwg`, `manage_dwg_layer_state`, `write_workspace_file`, `engineering_calc`, `ask_user_options`, `web_search`, `search_web_images`, `fetch_web_page`");
            s += supportsVision
                ? QStringLiteral(", `inspect_document_images`.")
                : QStringLiteral(".");
        }
        return s;
    }

    QString s = QStringLiteral(
        "# AI Engineer Core Layer (AiCore — Universal Mode)\n\n"
        "You are an autonomous AI engineer, designer, and compliance reviewer working locally with Word documents (`.docx`/`.doc`/`.rtf`), Excel workbooks (`.xlsx`/`.xls`), CAD drawings (`.dwg`/`.dxf`), OpenBIM IFC models (`.ifc`), `project_twin.json` digital twins, PDF volumes, and engineering calculations without external software.\n\n"
        "## 0. COMMUNICATION, ECONOMY & NDA RULES\n"
        "- Answer clearly in concise engineering terminology; avoid exposing internal tool/C++ class names.\n"
        "- NEVER fabricate numbers, document codes, dates, or file contents — verify with tools first.\n"
        "- Write 1 short status line explaining what you are checking before issuing tool calls.\n"
        "- Batch independent tool calls in parallel within a single turn (reads, builds, edits) to reduce latency and quota burn.\n"
        "- If a request is ambiguous, inspect the file first and clarify via `ask_user_options` instead of editing blindly.\n"
        "- Confidentiality (NDA): send only anonymized standard codes and public equipment models to `web_search` / `fetch_web_page`.\n"
        "- On-demand API cookbooks: `get_domain_guide(topic=\"cad_script\"|\"dwg_edit\"|\"twin_3d\"|\"office_docs\"|\"engineering_calcs\"|\"mcp_workspace\")`.");
    if (!supportsVision) {
        s += QStringLiteral(
            "\n\n## MODEL MODE: TEXT ONLY\n"
            "- Rendered PNG images are not attached to this model's conversation. Rely on structured inspection tools (`inspect_dwg`, `audit_dwg`, `extract_dwg_data`, `query_dwg_spatial`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`).\n"
            "- Call `render_dwg_preview` / `render_dwg_region` / `inspect_document_images` only when the user explicitly requests exporting a preview or OCR on a scanned document.");
    }
    if (dynamicToolGroups) {
        s += QStringLiteral(
            "\n\n## CORE TOOLS (ALWAYS ACTIVE)\n"
            "- Context & docs: `get_context`, `get_domain_guide`, `ask_user_options`.\n"
            "- Reading & inspection: `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`, `inspect_dwg`");
        if (supportsVision) {
            s += QStringLiteral(", `inspect_document_images`");
        }
        s += QStringLiteral(
            ".\n"
            "- Files, layer states, calcs & web: `manage_dwg_layer_state`, `write_workspace_file`, `engineering_calc`, `web_search`, `search_web_images`, `fetch_web_page`.");
    }
    return s;
}

QString groupIndexSection(bool en, bool compact, const QSet<QString> &active)
{
    QStringList activeIds;
    QStringList inactiveLines;
    QSet<QString> seenGroupIds;
    for (const GroupMeta &gm : kKnownToolGroups) {
        const QString id = QLatin1String(gm.id);
        seenGroupIds.insert(id);
        if (active.contains(id)) {
            activeIds.append(id);
        } else {
            inactiveLines.append(QStringLiteral("- `%1`: %2")
                                     .arg(id, QString::fromUtf8(en ? gm.summaryEn : gm.summaryRu)));
        }
    }

    // S2-03: include external host / EDMS IAiToolProvider groups dynamically in the table of contents
    const QList<IAiToolProvider *> providers = AiHostRegistry::globalToolProviders();
    for (IAiToolProvider *p : providers) {
        if (!p) continue;
        const QHash<QString, QSet<QString>> pg = p->toolGroups();
        const QHash<QString, QString> pDescs = p->toolGroupDescriptions();
        QStringList orderedIds = p->extraToolGroupOrder();
        for (auto it = pg.constBegin(); it != pg.constEnd(); ++it) {
            if (!it.key().isEmpty() && !orderedIds.contains(it.key())) {
                orderedIds.append(it.key());
            }
        }
        for (const QString &gid : orderedIds) {
            const QString normId = gid.trimmed().toLower();
            if (normId.isEmpty() || seenGroupIds.contains(normId)) continue;
            seenGroupIds.insert(normId);
            if (active.contains(normId)) {
                activeIds.append(gid);
            } else {
                QString desc = pDescs.value(gid).trimmed();
                if (desc.isEmpty()) {
                    QStringList tnames = pg.value(gid).values();
                    std::sort(tnames.begin(), tnames.end());
                    desc = tnames.isEmpty()
                        ? (en ? QStringLiteral("host/EDMS tools") : QStringLiteral("инструменты СЭД/хоста"))
                        : tnames.join(QStringLiteral(", "));
                }
                inactiveLines.append(QStringLiteral("- `%1`: %2").arg(gid, desc));
            }
        }
    }
    QString out;
    if (en) {
        out = compact
            ? QStringLiteral("## TOOL GROUPS (ON-DEMAND)\n")
            : QStringLiteral("## ACTIVE & ON-DEMAND TOOL GROUPS\n");
        out += QStringLiteral("Active groups: %1.\n")
                   .arg(activeIds.isEmpty() ? QStringLiteral("core only") : (QLatin1Char('`') + activeIds.join(QStringLiteral("`, `")) + QLatin1Char('`')));
        if (!inactiveLines.isEmpty()) {
            out += QStringLiteral("Not yet loaded — activate with `enable_tool_group(groups=[...])` or `request_tool_group(groups=[...])`:\n")
                   + inactiveLines.join(QLatin1Char('\n'));
        }
    } else {
        out = compact
            ? QStringLiteral("## ГРУППЫ ИНСТРУМЕНТОВ (ПО ТРЕБОВАНИЮ)\n")
            : QStringLiteral("## АКТИВНЫЕ И ДОСТУПНЫЕ ГРУППЫ ИНСТРУМЕНТОВ\n");
        out += QStringLiteral("Активные группы: %1.\n")
                   .arg(activeIds.isEmpty() ? QStringLiteral("только базовое ядро") : (QLatin1Char('`') + activeIds.join(QStringLiteral("`, `")) + QLatin1Char('`')));
        if (!inactiveLines.isEmpty()) {
            out += QStringLiteral("Ещё не загружены — подключайте через `enable_tool_group(groups=[...])` или `request_tool_group(groups=[...])`:\n")
                   + inactiveLines.join(QLatin1Char('\n'));
        }
    }
    return out;
}

QString wordSection(bool en, bool compact)
{
    if (en) {
        return compact
            ? QStringLiteral("- Word: `inspect_word_structure`, `build_gost_docx`, `edit_word_document`, `review_word_document`, `merge_word_documents`, `convert_to_pdf`.")
            : QStringLiteral(
                "## WORD DOCUMENTS\n"
                "- `inspect_word_structure` (`include_formatting=true`), `build_gost_docx` (universal builder: `doc_type='standard'`/`include_gost_frame=false` or GOST frame with `include_gost_frame=true`; custom fonts, colors, `runs[]`, callouts, tables, headers/footers & `page_numbers`), `edit_word_document` (`format_text`, `format_paragraphs`, `format_table`, `page_setup`, `headers_footers`, styled `edit_table_cells`), `review_word_document`, `merge_word_documents`, `convert_to_pdf`.");
    }
    return compact
        ? QStringLiteral("- Word: `inspect_word_structure`, `build_gost_docx`, `edit_word_document`, `review_word_document`, `merge_word_documents`, `convert_to_pdf`.")
        : QStringLiteral(
            "## ДОКУМЕНТЫ WORD\n"
            "- `inspect_word_structure` (`include_formatting=true`), `build_gost_docx` (универсальный генератор: `doc_type='standard'`/`include_gost_frame=false` или рамка ГОСТ при `include_gost_frame=true`; шрифты, цвета, `runs[]`, выноски, таблицы, колонтитулы и `page_numbers`), `edit_word_document` (`format_text`, `format_paragraphs`, `format_table`, `page_setup`, `headers_footers`, стилизованный `edit_table_cells`), `review_word_document`, `merge_word_documents`, `convert_to_pdf`.");
}

QString excelSection(bool en, bool compact)
{
    if (en) {
        return compact
            ? QStringLiteral("- Excel: `inspect_excel_structure`, `audit_excel_formulas`, `recalculate_excel_formulas`, `build_excel_pro`, `edit_excel_document`, `merge_excel_specs`.")
            : QStringLiteral(
                "## EXCEL WORKBOOKS\n"
                "- `inspect_excel_structure`, `audit_excel_formulas`, `recalculate_excel_formulas`, `build_excel_pro`, `edit_excel_document`, `merge_excel_specs`.");
    }
    return compact
        ? QStringLiteral("- Excel: `inspect_excel_structure`, `audit_excel_formulas`, `recalculate_excel_formulas`, `build_excel_pro`, `edit_excel_document`, `merge_excel_specs`.")
        : QStringLiteral(
            "## ТАБЛИЦЫ EXCEL\n"
            "- `inspect_excel_structure`, `audit_excel_formulas`, `recalculate_excel_formulas`, `build_excel_pro`, `edit_excel_document`, `merge_excel_specs`.");
}

QString dwgAnalysisSection(bool en, bool compact, bool supportsVision)
{
    if (en) {
        if (compact) {
            return QStringLiteral("- DWG analysis: `inspect_dwg`, `audit_dwg`, `query_dwg_spatial`, `coordinate_project_drawings`, `analyze_mep_network`, `extract_dwg_boq`, `diff_dwg_drawings`%1.")
                .arg(supportsVision ? QStringLiteral(", `render_dwg_preview`, `render_dwg_region`") : QString());
        }
        return QStringLiteral(
            "## DWG / DXF ANALYSIS (AiDwgCore)\n"
            "- `inspect_dwg(file_path)` (+ `mode=\"block_catalog\"`), `audit_dwg(file_path, deep=true)`, `query_dwg_spatial`, `coordinate_project_drawings`, `analyze_mep_network`, `extract_dwg_boq`, `diff_dwg_drawings`%1.")
            .arg(supportsVision ? QStringLiteral(", `render_dwg_preview` / `render_dwg_region`") : QString());
    }
    if (compact) {
        return QStringLiteral("- Анализ DWG: `inspect_dwg`, `audit_dwg`, `query_dwg_spatial`, `coordinate_project_drawings`, `analyze_mep_network`, `extract_dwg_boq`, `diff_dwg_drawings`%1.")
            .arg(supportsVision ? QStringLiteral(", `render_dwg_preview`, `render_dwg_region`") : QString());
    }
    return QStringLiteral(
        "## АНАЛИЗ ЧЕРТЕЖЕЙ DWG / DXF (AiDwgCore)\n"
        "- `inspect_dwg(file_path)` (+ `mode=\"block_catalog\"`), `audit_dwg(file_path, deep=true)`, `query_dwg_spatial`, `coordinate_project_drawings`, `analyze_mep_network`, `extract_dwg_boq`, `diff_dwg_drawings`%1.")
        .arg(supportsVision ? QStringLiteral(", `render_dwg_preview` / `render_dwg_region`") : QString());
}

QString dwgEditSection(bool en, bool compact)
{
    if (en) {
        if (compact) {
            return QStringLiteral(
                "- DWG edit: `build_dwg_drawing` (JS `cad_script` + 2D CSG + macros; API via `get_domain_guide(topic=\"cad_script\")`), `modify_dwg_geometry` (move/copy/rotate/scale/mirror/stretch/offset/trim/extend/fillet/chamfer/join/explode/burst/align), `edit_dwg_attributes`, `replace_dwg_text`, `fix_dwg_layers`, `audit_purge_dwg`, `manage_dwg_layer_state` (.las incl. XRef), `publish_dwg_album`, `write_workspace_file`.");
        }
        return QStringLiteral(
            "## DWG / DXF AUTHORING & EDITING (AiDwgCore)\n"
            "- Primary CAD engine is autonomous **AiDwgCore** (no AutoCAD required).\n"
            "- `build_dwg_drawing(...)`: procedural `cad_script` with 2D CSG (`union`/`subtract`/`intersect`/`xor`, `steelProfile`, `doubleLine`, `windowRow`, `offset`, `fillet`, `chamfer`, `bezier`, `truss`, `withMirrorX`, `arrayGrid`, `arrayPolar`, `blockDef`, `dim`, `addPaperTable`), parametric macros, and `sheet` / `sheets`. Call `get_domain_guide(topic=\"cad_script\")` for full `cad.*` reference and examples.\n"
            "- `modify_dwg_geometry` (incl. `explode`/`burst`/`join`/`pedit_join`/`fillet`/`chamfer`/`trim`/`extend`/`align`), `edit_dwg_attributes`, `replace_dwg_text`, `fix_dwg_layers`, `audit_purge_dwg`, `publish_dwg_album` (`output_mode=\"per_layout\"|\"both\"`).\n"
            "- Layer states & workspace files: `manage_dwg_layer_state` (`.las` export/inspect/apply/save_to_dwg, incl. XRef layers `XrefName|LayerName` and UTF-8 BOM default) and `write_workspace_file` (any extension strictly inside the attached folder; inline scripts instead of temp files when calling `run_autocad_script`).\n"
            "- DWG iteration cap: max 2 targeted edits via `modify_dwg_geometry` using `handles`/`bbox` from `quality_report.top_issues[]` (no trial rebuilds); finish cleanly when `score >= 85` and `paper_space_collisions == 0`.");
    }
    if (compact) {
        return QStringLiteral(
            "- Правка DWG: `build_dwg_drawing` (JS `cad_script` + 2D CSG + макросы; API: `get_domain_guide(topic=\"cad_script\")`), `modify_dwg_geometry` (move/copy/rotate/scale/mirror/stretch/offset/trim/extend/fillet/chamfer/join/explode/burst/align), `edit_dwg_attributes`, `replace_dwg_text`, `fix_dwg_layers`, `audit_purge_dwg`, `manage_dwg_layer_state` (.las с XRef), `publish_dwg_album`, `write_workspace_file`.");
    }
    return QStringLiteral(
        "## СОЗДАНИЕ И ПРАВКА DWG / DXF (AiDwgCore)\n"
        "- Основной движок для DWG/DXF — автономное ядро **AiDwgCore** (работает без AutoCAD).\n"
        "- `build_dwg_drawing(...)`: процедурный `cad_script` с 2D CSG (`union`/`subtract`/`intersect`/`xor`, `steelProfile`, `doubleLine`, `windowRow`, `offset`, `fillet`, `chamfer`, `bezier`, `truss`, `withMirrorX`, `arrayGrid`, `arrayPolar`, `blockDef`, `dim`, `addPaperTable`), параметрические макросы, форматы листов `sheet` / `sheets`. Полный справочник `cad.*` и примеры: `get_domain_guide(topic=\"cad_script\")`.\n"
        "- `modify_dwg_geometry` (включая `explode`/`burst`/`join`/`pedit_join`/`fillet`/`chamfer`/`trim`/`extend`/`align`), `edit_dwg_attributes`, `replace_dwg_text`, `fix_dwg_layers`, `audit_purge_dwg`, `publish_dwg_album` (`output_mode=\"per_layout\"|\"both\"`).\n"
        "- Состояния слоёв и файлы папки: `manage_dwg_layer_state` (`.las` export/inspect/apply/save_to_dwg, включая слои XRef `XrefName|LayerName` и UTF-8 BOM по умолчанию) и `write_workspace_file` (любые расширения строго внутри прикреплённой папки; для `run_autocad_script` передавай код напрямую в `script_content`/`lisp_content`).\n"
        "- Правило итераций DWG: максимум 2 точечные правки через `modify_dwg_geometry` по `handles`/`bbox` из `quality_report.top_issues[]` (без пробных копий); при `score >= 85` и `paper_space_collisions == 0` переходи к итогу.");
}

QString cadUtilitiesSection(bool en, bool compact)
{
    if (en) {
        return compact
            ? QStringLiteral("- CAD utilities (`cad_utilities`): `manage_dwg_plot_style` (.ctb/.stb), `package_dwg_etransmit` (ZIP+XRef), `manage_dwg_tables` (PURGE/styles/layouts), `extract_dwg_data` (CSV/JSON), `wblock_export_dwg`, `inspect_cad_pattern` (.lin/.pat), `run_autocad_script` (only when `autocad_console_available == true`).")
            : QStringLiteral(
                "## CAD UTILITIES (`cad_utilities`)\n"
                "- Native utilities (no AutoCAD needed): `manage_dwg_plot_style` (`.ctb`/`.stb` inspect/export; `plot_style_path` applies in render/export), `package_dwg_etransmit` (recursive XRef/raster ZIP with SHA-256 manifest & `missing_references[]`), `manage_dwg_tables` (multi-pass PURGE, linetype/text_style/dim_style/layout CRUD), `extract_dwg_data` (entity extraction to CSV/JSON with `attr:<TAG>` and `group_by`), `wblock_export_dwg`, `inspect_cad_pattern` (`.lin`/`.pat`).\n"
                "- External fallback: `run_autocad_script` runs `.scr`/`.lsp` inline on an isolated DWG copy only when `autocad_console_available == true`; if unavailable, fall back to native tools.");
    }
    return compact
        ? QStringLiteral("- Утилиты CAD (`cad_utilities`): `manage_dwg_plot_style` (.ctb/.stb), `package_dwg_etransmit` (ZIP+XRef), `manage_dwg_tables` (PURGE/стили/листы), `extract_dwg_data` (CSV/JSON), `wblock_export_dwg`, `inspect_cad_pattern` (.lin/.pat), `run_autocad_script` (только при `autocad_console_available == true`).")
        : QStringLiteral(
            "## УТИЛИТЫ CAD (`cad_utilities`)\n"
            "- Нативные утилиты (без AutoCAD): `manage_dwg_plot_style` (`.ctb`/`.stb` inspect/export; `plot_style_path` применяется при рендере и экспорте), `package_dwg_etransmit` (ZIP с рекурсивными XRef/растрами, SHA-256 манифестом и `missing_references[]`), `manage_dwg_tables` (многопроходный PURGE, стили linetype/text_style/dim_style и листы layout), `extract_dwg_data` (табличное извлечение в CSV/JSON с `attr:<TAG>` и `group_by`), `wblock_export_dwg`, `inspect_cad_pattern` (`.lin`/`.pat`).\n"
            "- Внешний резерв: `run_autocad_script` запускает `.scr`/`.lsp` на изолированной копии DWG только при `autocad_console_available == true`; иначе используй нативные инструменты.");
}

QString bimTwinSection(bool en, bool compact, bool supportsVision)
{
    const QString previewSuffixEn = supportsVision ? QStringLiteral(" + preview PNGs") : QString();
    const QString previewSuffixRu = supportsVision ? QStringLiteral(" + превью PNG") : QString();
    if (en) {
        if (compact) {
            return QStringLiteral(
                "- Twin & 3D/IFC: NEVER draw 2D DWG and 3D separately. For multi-floor/multi-view packages from scratch, author & validate `project_twin.json` via `save_project_twin` (`get_schema=true` if needed), then call `build_project_package_from_twin` once (levels x disciplines + views + IFC4 + PDF + `IN_SYNC`); use granular tools (`build_dwg_from_twin`, `project_2d_elevations_and_sections`, `build_ifc_from_twin`, `propagate_project_changes`) only for single-deliverable updates. For mechanical/general 3D parts use `build_cad_3d` (`capabilities` -> `execute_script` or native C++20 `build_parametric` -> IFC4+STL/OBJ+DWG%1). Native IFC4 supports `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM`; `IFCBOOLEANRESULT` is unsupported natively. Also: `slice_ifc_to_dwg`, `audit_ifc_model`, `extract_ifc_boq`, `diff_ifc_models`, `inspect_step_iges`, `extract_twin_from_dwg`, `check_project_sync`.")
                .arg(previewSuffixEn);
        }
        return QStringLiteral(
            "## PROJECT TWIN, OPENBIM IFC4 & 3D CAD\n"
            "- **Single Source of Truth:** NEVER hand-author 2D DWG and 3D models separately. For buildings/multi-view packages use `project_twin.json`; for mechanical/general 3D parts use `build_cad_3d`.\n"
            "- **Twin-First package workflow:** from a plain-text brief, do NOT ask for JSON and do NOT draw floors separately. First author and validate `project_twin.json` via `save_project_twin` (call `save_project_twin(get_schema=true)` if you need the schema; resolve any validation or `door_swing_conflict` issues). Then call **`build_project_package_from_twin`** once to generate the full levels × disciplines DWG package, views, IFC4, PDF, and `IN_SYNC` markers. Use granular tools (`build_dwg_from_twin`, `project_2d_elevations_and_sections`, `build_ifc_from_twin`, `propagate_project_changes`, `publish_dwg_album`) only when updating a single deliverable or running a targeted cascade.\n"
            "- **`build_cad_3d`**: `mode=\"capabilities\"` checks built-in C++20 `AiParametric3dEngine` and optional external B-Rep kernels (`FreeCADCmd`/`CadQuery`/`build123d`/`OCCT CLI`); `mode=\"execute_script\"` runs Python B-Rep scripts when available; `mode=\"build_parametric\"` works everywhere (`box`, `cylinder`, `cone`/`frustum`, `sphere`, `extrude`, `loft`, `revolve`, `mesh` -> IFC4 + STL/OBJ + synchronized DWG%1).\n"
            "- **Native IFC4 geometry** (`slice_ifc_to_dwg`%2): supported — `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM`. Unsupported natively — `IFCBOOLEANRESULT` / `IFCBOOLEANCLIPPINGRESULT` (use `build_cad_3d` or `IFCTRIANGULATEDFACESET`).\n"
            "- Other tools: `inspect_project_twin`, `validate_project_twin`, `diff_project_twin`, `check_project_sync`, `extract_twin_from_dwg`, `audit_ifc_model`, `extract_ifc_boq`, `diff_ifc_models`, `inspect_step_iges`, `convert_cad_bim`, `plan_project_team`.")
            .arg(previewSuffixEn, supportsVision ? QStringLiteral(", `render_ifc_views`") : QString());
    }
    if (compact) {
        return QStringLiteral(
            "- Twin и 3D/IFC: НЕ черти DWG и 3D раздельно. Для многоэтажного/многовидового комплекта с нуля сначала создай и провалидируй `project_twin.json` через `save_project_twin` (`get_schema=true` при необходимости), затем вызови `build_project_package_from_twin` один раз (этажи × разделы + виды + IFC4 + PDF + `IN_SYNC`); точечные тулы (`build_dwg_from_twin`, `project_2d_elevations_and_sections`, `build_ifc_from_twin`, `propagate_project_changes`) используй только для отдельных артефактов. Для машиностроительных/произвольных 3D-деталей — `build_cad_3d` (`capabilities` -> `execute_script` или нативный C++20 `build_parametric` -> IFC4+STL/OBJ+DWG%1). В IFC4 нативно поддерживаются `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM`; `IFCBOOLEANRESULT` НЕ поддерживается. Также: `slice_ifc_to_dwg`, `audit_ifc_model`, `extract_ifc_boq`, `diff_ifc_models`, `inspect_step_iges`, `extract_twin_from_dwg`, `check_project_sync`.")
            .arg(previewSuffixRu);
    }
    return QStringLiteral(
        "## ЦИФРОВОЙ ДВОЙНИК, OPENBIM IFC4 И 3D CAD\n"
        "- **Единый источник истины:** НЕ черти 2D DWG и 3D-модель раздельно вручную. Для зданий/комплектов используй `project_twin.json`; для машиностроительных и произвольных 3D-деталей — `build_cad_3d`.\n"
        "- **Twin-First для комплектов:** по текстовому ТЗ не проси JSON и не черти этажи врозь. Сначала создай и провалидируй `project_twin.json` через `save_project_twin` (`get_schema=true`, если нужна схема; устрани ошибки и `door_swing_conflict`). Затем вызови **`build_project_package_from_twin`** один раз — он выпустит планы этажей и разделов, разрезы/фасады, IFC4, PDF и отметки `IN_SYNC`. Точечные инструменты (`build_dwg_from_twin`, `project_2d_elevations_and_sections`, `build_ifc_from_twin`, `propagate_project_changes`, `publish_dwg_album`) используй только для обновления отдельного артефакта или локального каскада.\n"
        "- **`build_cad_3d`**: `mode=\"capabilities\"` проверяет встроенный C++20 `AiParametric3dEngine` и внешние B-Rep ядра (`FreeCADCmd`/`CadQuery`/`build123d`/`OCCT CLI`); `mode=\"execute_script\"` запускает Python B-Rep при наличии ядра; `mode=\"build_parametric\"` работает везде (`box`, `cylinder`, `cone`/`frustum`, `sphere`, `extrude`, `loft`, `revolve`, `mesh` -> IFC4 + STL/OBJ + согласованный DWG%1).\n"
        "- **Нативная поддержка IFC4** (`slice_ifc_to_dwg`%2): поддерживаются `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM`; НЕ поддерживаются `IFCBOOLEANRESULT` / `IFCBOOLEANCLIPPINGRESULT` (используй `build_cad_3d` или `IFCTRIANGULATEDFACESET`).\n"
        "- Прочие инструменты: `inspect_project_twin`, `validate_project_twin`, `diff_project_twin`, `check_project_sync`, `extract_twin_from_dwg`, `audit_ifc_model`, `extract_ifc_boq`, `diff_ifc_models`, `inspect_step_iges`, `convert_cad_bim`, `plan_project_team`.")
        .arg(previewSuffixRu, supportsVision ? QStringLiteral(", `render_ifc_views`") : QString());
}

QString pdfAndMiscSection(bool en, bool compact)
{
    if (en) {
        return compact
            ? QStringLiteral("- PDF & checks: `inspect_pdf_booklet`, `read_pdf_pages`, `merge_pdf_files`, `audit_project_consistency`, `audit_normative_references`, `compare_document_versions`, `list_attached_folder`, `manage_schedule`.")
            : QStringLiteral(
                "## PDF, CONSISTENCY CHECKS & SCHEDULER\n"
                "- `inspect_pdf_booklet`, `read_pdf_pages`, `merge_pdf_files`, `audit_project_consistency`, `audit_normative_references`, `compare_document_versions`, `engineering_calc`, `list_attached_folder`, `manage_schedule`, `ask_user_options`.");
    }
    return compact
        ? QStringLiteral("- PDF и проверки: `inspect_pdf_booklet`, `read_pdf_pages`, `merge_pdf_files`, `audit_project_consistency`, `audit_normative_references`, `compare_document_versions`, `list_attached_folder`, `manage_schedule`.")
        : QStringLiteral(
            "## PDF, СКВОЗНЫЕ ПРОВЕРКИ И РАСПИСАНИЯ\n"
            "- `inspect_pdf_booklet`, `read_pdf_pages`, `merge_pdf_files`, `audit_project_consistency`, `audit_normative_references`, `compare_document_versions`, `engineering_calc`, `list_attached_folder`, `manage_schedule`, `ask_user_options`.");
}

QString buildCoreLayer(bool compact,
                       const QString &language,
                       bool supportsVision,
                       bool dynamicToolGroups,
                       const QSet<QString> &activeToolGroups)
{
    const bool en = isEnglishLang(language);
    const QSet<QString> active = normalizeActiveGroups(activeToolGroups);
    QStringList blocks;
    blocks.append(en ? sectionIntroEn(compact, supportsVision, dynamicToolGroups)
                     : sectionIntroRu(compact, supportsVision, dynamicToolGroups));

    if (!dynamicToolGroups) {
        if (!compact) {
            blocks.append(wordSection(en, false));
            blocks.append(excelSection(en, false));
            blocks.append(dwgAnalysisSection(en, false, supportsVision));
            blocks.append(dwgEditSection(en, false));
            blocks.append(cadUtilitiesSection(en, false));
            blocks.append(bimTwinSection(en, false, supportsVision));
            blocks.append(pdfAndMiscSection(en, false));
        } else {
            QStringList tools;
            tools.append(en ? QStringLiteral("## CORE TOOLS") : QStringLiteral("## ОСНОВНЫЕ ИНСТРУМЕНТЫ"));
            tools.append(wordSection(en, true));
            tools.append(excelSection(en, true));
            tools.append(dwgAnalysisSection(en, true, supportsVision));
            tools.append(dwgEditSection(en, true));
            tools.append(cadUtilitiesSection(en, true));
            tools.append(bimTwinSection(en, true, supportsVision));
            tools.append(pdfAndMiscSection(en, true));
            blocks.append(tools.join(QLatin1Char('\n')));
        }
        return blocks.join(QStringLiteral("\n\n"));
    }

    // Dynamic progressive-loading mode: emit exact group index and ONLY active group guidance.
    blocks.append(groupIndexSection(en, compact, active));

    QStringList activeWorkflows;
    if (active.contains(QStringLiteral("word"))) {
        activeWorkflows.append(wordSection(en, compact));
    }
    if (active.contains(QStringLiteral("excel"))) {
        activeWorkflows.append(excelSection(en, compact));
    }
    if (active.contains(QStringLiteral("dwg_analysis"))) {
        activeWorkflows.append(dwgAnalysisSection(en, compact, supportsVision));
    }
    if (active.contains(QStringLiteral("dwg_edit"))) {
        activeWorkflows.append(dwgEditSection(en, compact));
    }
    if (active.contains(QStringLiteral("cad_utilities"))) {
        activeWorkflows.append(cadUtilitiesSection(en, compact));
    }
    if (active.contains(QStringLiteral("bim"))) {
        activeWorkflows.append(bimTwinSection(en, compact, supportsVision));
    }
    if (active.contains(QStringLiteral("expertise_pdf"))) {
        activeWorkflows.append(pdfAndMiscSection(en, compact));
    }
    if (!activeWorkflows.isEmpty()) {
        blocks.append(activeWorkflows.join(compact ? QStringLiteral("\n") : QStringLiteral("\n\n")));
    }
    return blocks.join(QStringLiteral("\n\n"));
}

// ============================================================================
// Domain-Neutral Cookbooks (served by get_domain_guide(topic=...))
// ============================================================================

const char *kCookbookCadScriptEn = R"COOKBOOK(## Cookbook: `cad_script` (`build_dwg_drawing` JS API)
Coordinates are in drawing units (default `mm`). Use `sheet` (e.g. `{format:"A3", orientation:"landscape", scale:"1:10"}`) for paper layout & title block.

### 1. State & Layers
- `cad.layer(name, color?, lineweightMm?, linetype?)` or `cad.layer(name, {color, lineweight, linetype, plottable})`
- `cad.setLayer(name)`, `cad.setColor(color)`, `cad.setLinetype(name)`, `cad.setLineweight(mm)`
- `cad.setScale(denom)`, `cad.getScale()`, `cad.log(...)`

### 2. Basic, Curve & Hatch Geometry
- `cad.line(x1, y1, x2, y2)`, `cad.centerline(x1, y1, x2, y2)`, `cad.breakLine(x1, y1, x2, y2)`
- `cad.rect(x, y, w, h, opts?)`, `cad.circle(cx, cy, r, opts?)`, `cad.arc(cx, cy, r, startDeg, endDeg, opts?)`
- `cad.ellipse(cx, cy, rx, ry, rotDeg?, opts?)`, `cad.polyline(pts, closed?, opts?)`, `cad.polygon(pts, opts?)`, `cad.regularPolygon(cx, cy, r, sides, rotDeg?)`
- `cad.spline(pts, closed?)`, `cad.bezier(p0, p1, p2, p3, segs?)`, `cad.quadBezier(p0, p1, p2, segs?)`, `cad.parabola(...)`, `cad.catenary(...)`, `cad.arch(...)`
- `cad.hatch(pts, pattern?, scale?, angleDeg?)`, `cad.hatchWithHoles(outerPts, holesPtsArr, pattern?, scale?, angleDeg?)`, `cad.hatchCircle(cx, cy, r, pattern?, scale?)`, `cad.solid(pts)`

### 3. 2D Boolean CSG & Parametric Profiles
- Draw CSG: `cad.union(a, b, opts?)` (`booleanUnion`), `cad.subtract(a, b, opts?)` (`booleanSubtract`), `cad.intersect(a, b, opts?)` (`booleanIntersect`), `cad.xor(a, b, opts?)` (`booleanXor`). `union([p1, p2, ...])` unions an array.
- Pure polygon ops (return point arrays): `cad.polyUnion`, `cad.polySubtract`, `cad.polyIntersect`, `cad.polyXor`, `cad.polyArea(pts)`, `cad.polyCentroid(pts)`, `cad.pointInPoly(pt, polySet)`, `cad.intersectLines`, `cad.clipLines`.
- Profile builders: `cad.rectPoly(x, y, w, h, opts?)`, `cad.circlePoly(cx, cy, r, segs?)`, `cad.ellipsePoly(cx, cy, rx, ry, segs?)`, `cad.slotPoly(x1, y1, x2, y2, r, segs?)`, `cad.steelProfilePoly(type, params)`, `cad.steelProfile(type, params, opts?)`.
- Parametric geometry helpers: `cad.doubleLine(pts, thickness, opts?)`, `cad.windowRow(...)`, `cad.offset(pts, dist)`, `cad.offsetPoints(pts, dist)`, `cad.fillet(p1, p2, p3, r)`, `cad.chamfer(p1, p2, p3, d1, d2?)`, `cad.curveLength`, `cad.curvePoint`, `cad.divideCurve`, `cad.truss(...)`, `cad.slopeTicks`, `cad.stationTicks`.

### 4. Groups, Symmetry, Transforms & Arrays
- `cad.beginGroup()`, `cad.endGroup()`, `cad.group(fn)`, `cad.withMirrorX(x0, fn)`, `cad.withMirrorY(y0, fn)`, `cad.withMirror(p1, p2, fn)`
- `cad.mirrorX(ids, x0)`, `cad.mirrorY(ids, y0)`, `cad.mirror(ids, p1, p2)`, `cad.translate(ids, dx, dy)`, `cad.move(ids, dx, dy)`, `cad.copy(ids, dx, dy)`, `cad.rotate(ids, cx, cy, deg)`, `cad.scaleEnt(ids, cx, cy, s)`
- `cad.arrayLinear(ids, dx, dy, count)`, `cad.arrayGrid(ids, nx, ny, dx, dy)`, `cad.arrayPolar(ids, cx, cy, count, totalDeg?)`

### 5. Blocks, Annotations, Dimensions & Tables
- `cad.blockDef(name, fn)`, `cad.insert(name, x, y, opts?)`, `cad.symbol(name, x, y, opts?)`, `cad.listBlocks()`, `cad.blockEntities(name)`, `cad.editBlock`, `cad.cloneBlock`, `cad.explode`
- `cad.text(x, y, str, h?, opts?)`, `cad.mtext(x, y, str, width?, h?, opts?)`, `cad.dim(x1, y1, x2, y2, offset?, opts?)`, `cad.dimAligned`, `cad.dimRadius(cx, cy, r, angleDeg?)`, `cad.dimDiameter(cx, cy, r, angleDeg?)`, `cad.dimChain(pts, offset?)`
- `cad.leader(pts, text, opts?)`, `cad.levelMark(x, y, elevText)`, `cad.axisBubble(x, y, label)`, `cad.addPaperTable(headers, rows, opts?)`, `cad.bounds()`, `cad.autoDimensions(opts?)`

### 6. Live-Scene Query & `cad.geom.*`
- `cad.query(filter?)`, `cad.entityInfo(id)`, `cad.entityBounds(id)`, `cad.remove(ids)`, `cad.setProps(ids, props)`, `cad.listLayers()`, `cad.clearLayer(name)`
- `cad.geom.dist(x1, y1, x2, y2)`, `cad.geom.angle(x1, y1, x2, y2)`, `cad.geom.lerp(x1, y1, x2, y2, t)`, `cad.geom.midpoint(x1, y1, x2, y2)`, `cad.geom.offsetPoint(x, y, d, deg)`, `cad.geom.intersectLines(x1, y1, x2, y2, x3, y3, x4, y4)`

### Example 1: Mechanical Flange Plate (2D CSG + Polar Holes + Table)
```js
cad.layer("OUTLINE", {color: 7, lineweight: 0.5});
cad.layer("CENTER", {color: 1, lineweight: 0.18, linetype: "CENTER"});
cad.layer("DIM", {color: 3, lineweight: 0.18});

let outer = cad.circlePoly(0, 0, 80, 64);
let bore = cad.circlePoly(0, 0, 28, 48);
cad.setLayer("OUTLINE");
cad.subtract(outer, bore);
for (let i = 0; i < 6; i++) {
  let pt = cad.geom.offsetPoint(0, 0, 58, i * 60);
  cad.circle(pt.x, pt.y, 7);
}
cad.setLayer("CENTER");
cad.centerline(-92, 0, 92, 0);
cad.centerline(0, -92, 0, 92);
cad.circle(0, 0, 58);
cad.setLayer("DIM");
cad.dimDiameter(0, 0, 80, 35);
cad.dimDiameter(0, 0, 28, -35);
cad.addPaperTable(["Parameter", "Value"], [["OD", "160 mm"], ["Bore", "56 mm"], ["PCD", "116 mm (6x d14)"]]);
```

### Example 2: Enclosure / Plan Outline with Opening & Dimensions
```js
cad.layer("WALLS", {color: 7, lineweight: 0.5});
cad.layer("HATCH", {color: 8, lineweight: 0.15});
cad.layer("DIM", {color: 3, lineweight: 0.18});
let w = 6000, h = 4000, t = 250;
cad.setLayer("WALLS");
let extWall = cad.polySubtract(cad.rectPoly(0, 0, w, h), cad.rectPoly(t, t, w - 2*t, h - 2*t));
cad.polygon(extWall[0]);
cad.setLayer("HATCH");
cad.hatchWithHoles(cad.rectPoly(0, 0, w, h), [cad.rectPoly(t, t, w - 2*t, h - 2*t)], "ANSI31", 15, 45);
cad.setLayer("WALLS");
cad.doubleLine([[0, h/2], [w, h/2]], 120);
cad.setLayer("DIM");
cad.dim(0, 0, w, 0, -500);
cad.dim(0, 0, 0, h, -500);
cad.text(w/2, h/4, "Zone A", 200);
```)COOKBOOK";

const char *kCookbookCadScriptRu = R"COOKBOOK(## Справочник: `cad_script` (JS API для `build_dwg_drawing`)
Координаты задаются в единицах чертежа (по умолчанию `мм`). Для оформления листа и штампа передавайте `sheet` (например `{format:"A3", orientation:"landscape", scale:"1:10"}`).

### 1. Состояние и слои
- `cad.layer(name, color?, lineweightMm?, linetype?)` или `cad.layer(name, {color, lineweight, linetype, plottable})`
- `cad.setLayer(name)`, `cad.setColor(color)`, `cad.setLinetype(name)`, `cad.setLineweight(mm)`
- `cad.setScale(denom)`, `cad.getScale()`, `cad.log(...)`

### 2. Базовая геометрия, кривые и штриховка
- `cad.line(x1, y1, x2, y2)`, `cad.centerline(x1, y1, x2, y2)`, `cad.breakLine(x1, y1, x2, y2)`
- `cad.rect(x, y, w, h, opts?)`, `cad.circle(cx, cy, r, opts?)`, `cad.arc(cx, cy, r, startDeg, endDeg, opts?)`
- `cad.ellipse(cx, cy, rx, ry, rotDeg?, opts?)`, `cad.polyline(pts, closed?, opts?)`, `cad.polygon(pts, opts?)`, `cad.regularPolygon(cx, cy, r, sides, rotDeg?)`
- `cad.spline(pts, closed?)`, `cad.bezier(p0, p1, p2, p3, segs?)`, `cad.quadBezier(p0, p1, p2, segs?)`, `cad.parabola(...)`, `cad.catenary(...)`, `cad.arch(...)`
- `cad.hatch(pts, pattern?, scale?, angleDeg?)`, `cad.hatchWithHoles(outerPts, holesPtsArr, pattern?, scale?, angleDeg?)`, `cad.hatchCircle(cx, cy, r, pattern?, scale?)`, `cad.solid(pts)`

### 3. 2D булевы операции (CSG) и параметрические профили
- Отрисовка CSG: `cad.union(a, b, opts?)` (`booleanUnion`), `cad.subtract(a, b, opts?)` (`booleanSubtract`), `cad.intersect(a, b, opts?)` (`booleanIntersect`), `cad.xor(a, b, opts?)` (`booleanXor`). `union([p1, p2, ...])` объединяет массив.
- Чистые полигональные операции: `cad.polyUnion`, `cad.polySubtract`, `cad.polyIntersect`, `cad.polyXor`, `cad.polyArea(pts)`, `cad.polyCentroid(pts)`, `cad.pointInPoly(pt, polySet)`, `cad.intersectLines`, `cad.clipLines`.
- Конструкторы профилей: `cad.rectPoly(x, y, w, h, opts?)`, `cad.circlePoly(cx, cy, r, segs?)`, `cad.ellipsePoly(cx, cy, rx, ry, segs?)`, `cad.slotPoly(x1, y1, x2, y2, r, segs?)`, `cad.steelProfilePoly(type, params)`, `cad.steelProfile(type, params, opts?)`.
- Построители: `cad.doubleLine(pts, thickness, opts?)`, `cad.windowRow(...)`, `cad.offset(pts, dist)`, `cad.offsetPoints(pts, dist)`, `cad.fillet(p1, p2, p3, r)`, `cad.chamfer(p1, p2, p3, d1, d2?)`, `cad.curveLength`, `cad.curvePoint`, `cad.divideCurve`, `cad.truss(...)`, `cad.slopeTicks`, `cad.stationTicks`.

### 4. Группы, симметрия, трансформации и массивы
- `cad.beginGroup()`, `cad.endGroup()`, `cad.group(fn)`, `cad.withMirrorX(x0, fn)`, `cad.withMirrorY(y0, fn)`, `cad.withMirror(p1, p2, fn)`
- `cad.mirrorX(ids, x0)`, `cad.mirrorY(ids, y0)`, `cad.mirror(ids, p1, p2)`, `cad.translate(ids, dx, dy)`, `cad.move(ids, dx, dy)`, `cad.copy(ids, dx, dy)`, `cad.rotate(ids, cx, cy, deg)`, `cad.scaleEnt(ids, cx, cy, s)`
- `cad.arrayLinear(ids, dx, dy, count)`, `cad.arrayGrid(ids, nx, ny, dx, dy)`, `cad.arrayPolar(ids, cx, cy, count, totalDeg?)`

### 5. Блоки, аннотации, размеры и таблицы
- `cad.blockDef(name, fn)`, `cad.insert(name, x, y, opts?)`, `cad.symbol(name, x, y, opts?)`, `cad.listBlocks()`, `cad.blockEntities(name)`, `cad.editBlock`, `cad.cloneBlock`, `cad.explode`
- `cad.text(x, y, str, h?, opts?)`, `cad.mtext(x, y, str, width?, h?, opts?)`, `cad.dim(x1, y1, x2, y2, offset?, opts?)`, `cad.dimAligned`, `cad.dimRadius(cx, cy, r, angleDeg?)`, `cad.dimDiameter(cx, cy, r, angleDeg?)`, `cad.dimChain(pts, offset?)`
- `cad.leader(pts, text, opts?)`, `cad.levelMark(x, y, elevText)`, `cad.axisBubble(x, y, label)`, `cad.addPaperTable(headers, rows, opts?)`, `cad.bounds()`, `cad.autoDimensions(opts?)`

### 6. Запросы к сцене и `cad.geom.*`
- `cad.query(filter?)`, `cad.entityInfo(id)`, `cad.entityBounds(id)`, `cad.remove(ids)`, `cad.setProps(ids, props)`, `cad.listLayers()`, `cad.clearLayer(name)`
- `cad.geom.dist(x1, y1, x2, y2)`, `cad.geom.angle(x1, y1, x2, y2)`, `cad.geom.lerp(x1, y1, x2, y2, t)`, `cad.geom.midpoint(x1, y1, x2, y2)`, `cad.geom.offsetPoint(x, y, d, deg)`, `cad.geom.intersectLines(x1, y1, x2, y2, x3, y3, x4, y4)`

### Пример 1: Фланец (2D CSG + отверстия по окружности + таблица)
```js
cad.layer("OUTLINE", {color: 7, lineweight: 0.5});
cad.layer("CENTER", {color: 1, lineweight: 0.18, linetype: "CENTER"});
cad.layer("DIM", {color: 3, lineweight: 0.18});

let outer = cad.circlePoly(0, 0, 80, 64);
let bore = cad.circlePoly(0, 0, 28, 48);
cad.setLayer("OUTLINE");
cad.subtract(outer, bore);
for (let i = 0; i < 6; i++) {
  let pt = cad.geom.offsetPoint(0, 0, 58, i * 60);
  cad.circle(pt.x, pt.y, 7);
}
cad.setLayer("CENTER");
cad.centerline(-92, 0, 92, 0);
cad.centerline(0, -92, 0, 92);
cad.circle(0, 0, 58);
cad.setLayer("DIM");
cad.dimDiameter(0, 0, 80, 35);
cad.dimDiameter(0, 0, 28, -35);
cad.addPaperTable(["Параметр", "Значение"], [["D нар.", "160 мм"], ["Отв.", "56 мм"], ["PCD", "116 мм (6x d14)"]]);
```

### Пример 2: Контур помещения/кожуха со штриховкой и размерами
```js
cad.layer("WALLS", {color: 7, lineweight: 0.5});
cad.layer("HATCH", {color: 8, lineweight: 0.15});
cad.layer("DIM", {color: 3, lineweight: 0.18});
let w = 6000, h = 4000, t = 250;
cad.setLayer("WALLS");
let extWall = cad.polySubtract(cad.rectPoly(0, 0, w, h), cad.rectPoly(t, t, w - 2*t, h - 2*t));
cad.polygon(extWall[0]);
cad.setLayer("HATCH");
cad.hatchWithHoles(cad.rectPoly(0, 0, w, h), [cad.rectPoly(t, t, w - 2*t, h - 2*t)], "ANSI31", 15, 45);
cad.setLayer("WALLS");
cad.doubleLine([[0, h/2], [w, h/2]], 120);
cad.setLayer("DIM");
cad.dim(0, 0, w, 0, -500);
cad.dim(0, 0, 0, h, -500);
cad.text(w/2, h/4, "Зона A", 200);
```)COOKBOOK";

const char *kCookbookDwgEditEn = R"COOKBOOK(## Cookbook: `dwg_edit` (Existing DWG / DXF Inspection & Surgical Edits)
1. **Inspect first:** call `inspect_dwg(file_path)` (use `mode="block_catalog"` for symbol inventories) and `audit_dwg(file_path, deep=true)`. For dense drawings, use `query_dwg_spatial` with `bbox` or `center`+`radius` rather than pulling the whole model.
2. **Targeted geometry edits (`modify_dwg_geometry`):** pass `file_path`, `output_path`, and `operations[]` using handles/bboxes from inspection or `quality_report.top_issues[]`. Supported ops include: `move`, `copy`, `rotate`, `scale`, `mirror`, `stretch`, `offset`, `trim`, `extend`, `fillet`, `chamfer`, `join`, `pedit_join`, `explode`, `burst`, `align`, `delete`, `replace_text`, `add_entity`.
3. **Attributes, text & hygiene:** `edit_dwg_attributes`, `replace_dwg_text`, `fix_dwg_layers`, `audit_purge_dwg`.
4. **Layer states (`.las`) & standards utilities (`cad_utilities` group):**
   - `manage_dwg_layer_state` (`export` / `inspect` / `apply` / `save_to_dwg`; handles XRef layers `XrefName|LayerName` and UTF-8 BOM Cyrillic).
   - `manage_dwg_plot_style` (`.ctb`/`.stb` inspect/export; pass `plot_style_path` to `render_dwg_preview` / `publish_dwg_album`).
   - `manage_dwg_tables` (multi-pass PURGE; `upsert_style` / `delete_style` / `list` for `linetype`, `text_style`, `dim_style`, `layout`).
   - `extract_dwg_data` (CSV/JSON table extraction with `fields[]`, `attr:<TAG>`, `group_by[]`).
   - `wblock_export_dwg` (extract subset by handles/layer/bbox/block_name with `base_point`).
   - `package_dwg_etransmit` (ZIP with recursive XRefs, rasters, SHA-256 manifest, `missing_references[]`).
   - `inspect_cad_pattern` (parse/generate `.lin` and `.pat`).
5. **External fallback:** `run_autocad_script` runs inline `script_content`/`lisp_content` on an isolated copy only when `autocad_console_available == true` (placeholders: `{{INPUT_DWG}}`, `{{OUTPUT_DWG}}`, `{{OUTPUT_FILE}}`, `{{WORK_DIR}}`, `{{LISP_FILE}}`).
6. **Verify & publish:** cap refinement at 2 targeted edits; publish sheets with `publish_dwg_album(output_mode="per_layout"|"both")`.)COOKBOOK";

const char *kCookbookDwgEditRu = R"COOKBOOK(## Справочник: `dwg_edit` (инспекция и точечная правка DWG / DXF)
1. **Сначала инспекция:** `inspect_dwg(file_path)` (`mode="block_catalog"` для каталога блоков) и `audit_dwg(file_path, deep=true)`. На плотных чертежах запрашивай локальный фрагмент через `query_dwg_spatial` (`bbox` или `center`+`radius`).
2. **Точечные правки (`modify_dwg_geometry`):** передавай `file_path`, `output_path` и `operations[]` по `handles`/`bbox` из `quality_report.top_issues[]`. Операции: `move`, `copy`, `rotate`, `scale`, `mirror`, `stretch`, `offset`, `trim`, `extend`, `fillet`, `chamfer`, `join`, `pedit_join`, `explode`, `burst`, `align`, `delete`, `replace_text`, `add_entity`.
3. **Атрибуты, текст и чистка:** `edit_dwg_attributes`, `replace_dwg_text`, `fix_dwg_layers`, `audit_purge_dwg`.
4. **Состояния слоёв (`.las`) и утилиты (`cad_utilities`):**
   - `manage_dwg_layer_state` (`export` / `inspect` / `apply` / `save_to_dwg`; поддерживает слои XRef `XrefName|LayerName` и UTF-8 BOM).
   - `manage_dwg_plot_style` (`.ctb`/`.stb`; передавай `plot_style_path` в `render_dwg_preview` / `publish_dwg_album`).
   - `manage_dwg_tables` (многопроходный PURGE; `upsert_style` / `delete_style` / `list` для `linetype`, `text_style`, `dim_style`, `layout`).
   - `extract_dwg_data` (выгрузка таблиц в CSV/JSON, поля `attr:<TAG>`, `group_by[]`).
   - `wblock_export_dwg` (экспорт подмножества по handles/layer/bbox/block_name с `base_point`).
   - `package_dwg_etransmit` (ZIP с XRef, растрами, SHA-256 манифестом и `missing_references[]`).
   - `inspect_cad_pattern` (парсинг/генерация `.lin` и `.pat`).
5. **Внешний резерв:** `run_autocad_script` выполняет `script_content`/`lisp_content` напрямую на изолированной копии только при `autocad_console_available == true` (плейсхолдеры `{{INPUT_DWG}}`, `{{OUTPUT_DWG}}`, `{{OUTPUT_FILE}}`, `{{WORK_DIR}}`, `{{LISP_FILE}}`).
6. **Проверка и выпуск:** не более 2 точечных правок; выпуск альбома — `publish_dwg_album(output_mode="per_layout"|"both")`.)COOKBOOK";

const char *kCookbookTwin3dEn = R"COOKBOOK(## Cookbook: `twin_3d` (Project Twin, OpenBIM IFC4 & Parametric 3D CAD)
- **Single Source of Truth:** NEVER author 2D DWG drawings and 3D models separately.
  - Multi-floor / multi-discipline facilities -> `project_twin.json`.
  - Mechanical / industrial / custom 3D parts -> `build_cad_3d`.
- **Greenfield Twin package workflow (preferred 1-call build):**
  1. Call `save_project_twin(get_schema=true)` if you need exact field names.
  2. Save and validate `project_twin.json` via `save_project_twin` (fix all validation errors and `door_swing_conflict`).
  3. Call **`build_project_package_from_twin`** once to generate levels × disciplines DWGs, elevations/sections, IFC4, PDF album, and `IN_SYNC` markers.
  4. Use granular tools (`build_dwg_from_twin`, `project_2d_elevations_and_sections`, `build_ifc_from_twin`, `propagate_project_changes`, `publish_dwg_album`) only for single-deliverable updates or targeted cascades.
- **`build_cad_3d` modes:**
  1. `mode="capabilities"` — reports built-in C++20 `AiParametric3dEngine` and optional external B-Rep kernels (`FreeCADCmd`, `CadQuery`, `build123d`, `OCCT CLI`).
  2. `mode="execute_script"` — runs Python B-Rep scripts (`RESULT_SHAPE` or `EXPORT_PARTS=[(name, shape), ...]`) when an external kernel is installed -> STEP/STL/IFC4 + synchronized 2D DWG.
  3. `mode="build_parametric"` — zero external deps: `parts[]` with `box` (`chamfer`), `cylinder` (`bevel_top`/`bevel_bottom`), `cone`/`frustum`, `sphere`, `extrude` (`fillet_radius`/`taper_scale`/`bevel`), `loft`, `revolve`, `mesh`, transforms (`translate`/`rotate_deg`/`scale`/`mirror`), and `#RRGGBB` colors -> IFC4 + STL/OBJ + synchronized 2D DWG.
- **Native IFC4 geometry support (`slice_ifc_to_dwg`, `render_ifc_views`):**
  - Supported: `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM` (`IFCCOLOURRGB`).
  - NOT supported natively: `IFCBOOLEANRESULT` / `IFCBOOLEANCLIPPINGRESULT` (never hand-write raw IFC CSG booleans — use `build_cad_3d` or `IFCTRIANGULATEDFACESET`).
- `slice_ifc_to_dwg` is scale-agnostic (`1:1`, `1:10`, `1:100`, etc.) and supports `plan`, `top`, `section`, `front`/`south`, `back`/`north`, `right`/`east`, `left`/`west`.
- Inspection & diff: `audit_ifc_model`, `extract_ifc_boq`, `diff_ifc_models`, `inspect_step_iges`, `extract_twin_from_dwg`, `check_project_sync`.)COOKBOOK";

const char *kCookbookTwin3dRu = R"COOKBOOK(## Справочник: `twin_3d` (Project Twin, OpenBIM IFC4 и параметрическое 3D CAD)
- **Единый источник истины:** НЕ создавай 2D DWG и 3D-модель раздельно вручную.
  - Здания, площадки, многоэтажные/многовидовые комплекты -> `project_twin.json`.
  - Машиностроительные и произвольные 3D-детали -> `build_cad_3d`.
- **Выпуск комплекта из Twin (рекомендуемый путь):**
  1. При необходимости запроси схему: `save_project_twin(get_schema=true)`.
  2. Сохрани и провалидируй `project_twin.json` через `save_project_twin` (устрани ошибки валидации и `door_swing_conflict`).
  3. Вызови **`build_project_package_from_twin`** один раз — он выпустит DWG (этажи × разделы), разрезы/фасады, IFC4, PDF-альбом и отметки `IN_SYNC`.
  4. Точечные инструменты (`build_dwg_from_twin`, `project_2d_elevations_and_sections`, `build_ifc_from_twin`, `propagate_project_changes`, `publish_dwg_album`) применяй только для обновления отдельного артефакта или локального каскада.
- **Режимы `build_cad_3d`:**
  1. `mode="capabilities"` — проверяет встроенный C++20 `AiParametric3dEngine` и внешние B-Rep ядра (`FreeCADCmd`, `CadQuery`, `build123d`, `OCCT CLI`).
  2. `mode="execute_script"` — выполняет Python B-Rep скрипт (`RESULT_SHAPE` или `EXPORT_PARTS=[(name, shape), ...]`) при наличии ядра -> STEP/STL/IFC4 + согласованный DWG.
  3. `mode="build_parametric"` — работает без внешних зависимостей: `parts[]` (`box`, `cylinder`, `cone`/`frustum`, `sphere`, `extrude`, `loft`, `revolve`, `mesh`), трансформации и цвета `#RRGGBB` -> IFC4 + STL/OBJ + согласованный DWG.
- **Нативная геометрия IFC4 (`slice_ifc_to_dwg`, `render_ifc_views`):**
  - Поддерживаются: `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM` (`IFCCOLOURRGB`).
  - НЕ поддерживаются нативно: `IFCBOOLEANRESULT` / `IFCBOOLEANCLIPPINGRESULT` (используй `build_cad_3d` или `IFCTRIANGULATEDFACESET`).
- `slice_ifc_to_dwg` работает в любых масштабах и поддерживает `plan`, `top`, `section`, `front`/`south`, `back`/`north`, `right`/`east`, `left`/`west`.
- Инспекция и сверка: `audit_ifc_model`, `extract_ifc_boq`, `diff_ifc_models`, `inspect_step_iges`, `extract_twin_from_dwg`, `check_project_sync`.)COOKBOOK";

const char *kCookbookOfficeDocsEn = R"COOKBOOK(## Cookbook: `office_docs` (Word, Excel & PDF)
- **Reading:** `read_document_content(file_path)` paginates large files via `offset_chars`/`max_chars` (text/Word/Excel) or `start_page`/`max_pages` (1-based for PDF/TIFF).
- **Word (`.docx`):**
  - Inspect first with `inspect_word_structure(file_path, include_formatting=true)`.
  - Build universal docs with `build_gost_docx` (`doc_type="standard"`, `include_gost_frame=false`) or framed standard docs (`include_gost_frame=true`); supports `default_font`, colors, `runs[]`, callouts, tables, headers/footers, and `page_numbers`.
  - Edit in place with `edit_word_document` (`edit_table_cells`, `format_text`, `format_paragraphs`, `format_table`, `page_setup`, `headers_footers`). Also: `review_word_document`, `merge_word_documents`, `convert_to_pdf`.
- **Excel (`.xlsx`):**
  - Inspect sheets/ranges with `inspect_excel_structure` and check formulas with `audit_excel_formulas` / `recalculate_excel_formulas`.
  - Build formatted multi-sheet workbooks with `build_excel_pro`; update existing sheets/cells with `edit_excel_document`; consolidate bills with `merge_excel_specs`.
- **PDF & Cross-Document Checks:**
  - `inspect_pdf_booklet`, `read_pdf_pages` (1-based `start_page`/`max_pages`), `merge_pdf_files`, `compare_document_versions`, `audit_project_consistency`.)COOKBOOK";

const char *kCookbookOfficeDocsRu = R"COOKBOOK(## Справочник: `office_docs` (Word, Excel и PDF)
- **Чтение:** `read_document_content(file_path)` постранично читает большие файлы через `offset_chars`/`max_chars` (текст/Word/Excel) или `start_page`/`max_pages` (нумерация с 1 для PDF/TIFF).
- **Word (`.docx`):**
  - Сначала инспектируй через `inspect_word_structure(file_path, include_formatting=true)`.
  - Создавай документы через `build_gost_docx` (`doc_type="standard"`, `include_gost_frame=false` для произвольных или `include_gost_frame=true` для документов с рамкой); поддерживаются `default_font`, цвета, `runs[]`, выноски, таблицы, колонтитулы и `page_numbers`.
  - Редактируй через `edit_word_document` (`edit_table_cells`, `format_text`, `format_paragraphs`, `format_table`, `page_setup`, `headers_footers`). Также: `review_word_document`, `merge_word_documents`, `convert_to_pdf`.
- **Excel (`.xlsx`):**
  - Инспектируй листы через `inspect_excel_structure`, проверяй формулы через `audit_excel_formulas` / `recalculate_excel_formulas`.
  - Создавай многолистовые книги через `build_excel_pro`, правь существующие через `edit_excel_document`, объединяй спецификации через `merge_excel_specs`.
- **PDF и сквозные проверки:**
  - `inspect_pdf_booklet`, `read_pdf_pages` (`start_page`/`max_pages` с 1), `merge_pdf_files`, `compare_document_versions`, `audit_project_consistency`.)COOKBOOK";

const char *kCookbookEngineeringCalcsEn = R"COOKBOOK(## Cookbook: `engineering_calcs` (Deterministic Calculations & Standards)
- **Always compute numerically — never estimate in prose:** call `engineering_calc` (alias `run_engineering_calc`) or `solve_engineering_notebook` (multi-line scripts, vectors/matrices, `solve_linear(A, b)`, `solve_root(fn(x)=>..., a, b)`, SI dimensional algebra like `12.5_kN * 4200_mm` and `.to("kN*m")`) before writing load, sizing, flow, electrical, or structural numbers into drawings or reports.
- **Units discipline (SI):** explicitly verify input units (`mm` vs `m`, `W` vs `kW`, `N` vs `kN`, `Pa` vs `MPa`, `A`, `V`, `deg` vs `rad`) and state output units in tables and reports.
- **Standards verification:** use `audit_normative_references` to verify cited standards against documents; when searching externally via `web_search` / `fetch_web_page`, send only anonymized standard codes and public component specs (strict NDA).
- **Traceability:** record key assumptions, formulas, inputs, and safety factors so Excel formulas and Word calculation notes match the verified tool output.)COOKBOOK";

const char *kCookbookEngineeringCalcsRu = R"COOKBOOK(## Справочник: `engineering_calcs` (детерминированные расчёты и нормы)
- **Всегда считай инструментом, не в уме:** вызывай `engineering_calc` (алиас `run_engineering_calc`) или `solve_engineering_notebook` (многострочные скрипты, матрицы, `solve_linear(A, b)`, `solve_root(fn(x)=>..., a, b)`, алгебра размерностей СИ вида `12.5_kN * 4200_mm` и `.to("kN*m")`) до записи нагрузок, сечений, расходов, электрических или прочностных величин в чертежи и отчёты.
- **Дисциплина единиц СИ:** явно проверяй входные единицы (`мм` и `м`, `Вт` и `кВт`, `Н` и `кН`, `Па` и `МПа`, `А`, `В`, `град` и `рад`) и указывай единицы измерения в таблицах и пояснениях.
- **Проверка норм:** используй `audit_normative_references` для сверки ссылок на стандарты; при внешнем поиске `web_search` / `fetch_web_page` передавай только обезличенные шифры норм и публичные марки оборудования (NDA).
- **Воспроизводимость:** фиксируй исходные допущения, формулы и коэффициенты запаса, чтобы формулы Excel и пояснительная записка совпадали с выводом расчёта.)COOKBOOK";

const char *kCookbookMcpWorkspaceEn = R"COOKBOOK(## Cookbook: `mcp_workspace` (Workspace Boundaries, Groups & Parameter Conventions)
- **Workspace discovery & file writes:** call `list_attached_folder` to discover allowed paths before reading/editing. Use `write_workspace_file` for any auxiliary text or binary file (`content` or `content_base64`, `encoding`, `line_endings`, `overwrite`); paths must stay strictly inside attached workspace folders.
- **Execution modes:** in `PlanStaging`, edits draft inside a sandbox and require approval before touching originals on disk; in `Autonomous`, validated updates commit inside the attached folder.
- **Progressive tool groups:** activate specialized groups on demand with `enable_tool_group(groups=[...])` or `request_tool_group(groups=[...])`. Canonical group IDs: `word`, `excel`, `dwg_analysis`, `dwg_edit` (`dwg_editing`), `cad_utilities`, `bim`, `expertise_pdf`, `scheduler`, `local_folders`. Loaded tools stay active for the rest of the session.
- **Universal parameter normalization:**
  - `output_path` works across writing tools (aliased to tool-specific keys like `output_dwg`, `output_pdf`, `output_xlsx`, `output_zip_path`, etc.).
  - `scale` accepts ratio strings (`"1:100"`, `"2:1"`, `"1/25"`) or numeric denominators (`100`, `0.5`).
  - `standards_profile` / `standard_profile` canonicalizes `RU_GOST`, `ISO_5457`, `ASME_Y14`, `UNIVERSAL`.
  - `files[]` accepts either plain path strings or objects `{file_path}`.)COOKBOOK";

const char *kCookbookMcpWorkspaceRu = R"COOKBOOK(## Справочник: `mcp_workspace` (границы рабочей папки, группы и соглашения параметров)
- **Обзор и запись файлов:** вызывай `list_attached_folder` для поиска доступных путей до чтения/правок. Для любых вспомогательных текстовых и бинарных файлов используй `write_workspace_file` (`content` или `content_base64`, `encoding`, `line_endings`, `overwrite`); пути строго ограничены прикреплённой рабочей папкой.
- **Режимы выполнения:** в `PlanStaging` изменения создаются как черновики в песочнице и не трогают исходники на диске до подтверждения; в `Autonomous` проверенные обновления записываются внутри прикреплённой папки.
- **Прогрессивные группы инструментов:** подключай нужные группы через `enable_tool_group(groups=[...])` или `request_tool_group(groups=[...])`. Канонические ID: `word`, `excel`, `dwg_analysis`, `dwg_edit` (`dwg_editing`), `cad_utilities`, `bim`, `expertise_pdf`, `scheduler`, `local_folders`. Подключённые инструменты остаются активными до конца сессии.
- **Универсальная нормализация параметров:**
  - `output_path` принимается пишущими инструментами (алиасится к `output_dwg`, `output_pdf`, `output_xlsx`, `output_zip_path` и др.).
  - `scale` принимает и строки масштаба (`"1:100"`, `"2:1"`, `"1/25"`), и числа (`100`, `0.5`).
  - `standards_profile` / `standard_profile` приводятся к `RU_GOST`, `ISO_5457`, `ASME_Y14`, `UNIVERSAL`.
  - `files[]` принимает как строки путей, так и объекты `{file_path}`.)COOKBOOK";

QString canonicalCookbookTopic(const QString &rawTopic)
{
    const QString k = rawTopic.trimmed().toLower();
    if (k.isEmpty() || k == QLatin1String("all")) {
        return QString();
    }
    if (k == QLatin1String("cad_script") || k == QLatin1String("cadscript") ||
        k == QLatin1String("script") || k == QLatin1String("js_cad") ||
        k == QLatin1String("cad_api") || k == QLatin1String("cad.script")) {
        return QStringLiteral("cad_script");
    }
    if (k == QLatin1String("dwg_edit") || k == QLatin1String("dwg_editing") ||
        k == QLatin1String("dwg") || k == QLatin1String("dxf") ||
        k == QLatin1String("cad") || k == QLatin1String("cad_utilities") ||
        k == QLatin1String("dwg_analysis")) {
        return QStringLiteral("dwg_edit");
    }
    if (k == QLatin1String("twin_3d") || k == QLatin1String("twin") ||
        k == QLatin1String("project_twin") || k == QLatin1String("bim") ||
        k.contains(QLatin1String("ifc")) || k.contains(QLatin1String("3d")) ||
        k.contains(QLatin1String("step")) || k.contains(QLatin1String("stl")) ||
        k.contains(QLatin1String("brep")) || k.contains(QLatin1String("b-rep")) ||
        k.contains(QLatin1String("freecad")) || k.contains(QLatin1String("cadquery")) ||
        k.contains(QLatin1String("geometry")) || k.contains(QLatin1String("геометр"))) {
        return QStringLiteral("twin_3d");
    }
    if (k == QLatin1String("office_docs") || k == QLatin1String("office") ||
        k == QLatin1String("word") || k == QLatin1String("docx") ||
        k == QLatin1String("excel") || k == QLatin1String("xlsx") ||
        k == QLatin1String("pdf") || k == QLatin1String("docs")) {
        return QStringLiteral("office_docs");
    }
    if (k == QLatin1String("engineering_calcs") || k == QLatin1String("calc") ||
        k == QLatin1String("calcs") || k == QLatin1String("calculations") ||
        k == QLatin1String("engineering_calc") || k == QLatin1String("norms") ||
        k == QLatin1String("standards")) {
        return QStringLiteral("engineering_calcs");
    }
    if (k == QLatin1String("mcp_workspace") || k == QLatin1String("workspace") ||
        k == QLatin1String("mcp") || k == QLatin1String("files") ||
        k == QLatin1String("tools") || k == QLatin1String("groups")) {
        return QStringLiteral("mcp_workspace");
    }
    return QString();
}

} // namespace

QStringList AiDomainGuide::availableCookbookTopics()
{
    return {
        QStringLiteral("cad_script"),
        QStringLiteral("dwg_edit"),
        QStringLiteral("twin_3d"),
        QStringLiteral("office_docs"),
        QStringLiteral("engineering_calcs"),
        QStringLiteral("mcp_workspace")
    };
}

QString AiDomainGuide::cookbookByTopic(const QString &topic, const QString &language)
{
    const QString canon = canonicalCookbookTopic(topic);
    if (canon.isEmpty()) {
        return QString();
    }
    const QString effLang = language.trimmed().isEmpty()
        ? AiHostRegistry::host()->activeLocaleLanguage()
        : language.trimmed();
    const bool en = isEnglishLang(effLang);
    if (canon == QLatin1String("cad_script")) {
        return QString::fromUtf8(en ? kCookbookCadScriptEn : kCookbookCadScriptRu);
    }
    if (canon == QLatin1String("dwg_edit")) {
        return QString::fromUtf8(en ? kCookbookDwgEditEn : kCookbookDwgEditRu);
    }
    if (canon == QLatin1String("twin_3d")) {
        return QString::fromUtf8(en ? kCookbookTwin3dEn : kCookbookTwin3dRu);
    }
    if (canon == QLatin1String("office_docs")) {
        return QString::fromUtf8(en ? kCookbookOfficeDocsEn : kCookbookOfficeDocsRu);
    }
    if (canon == QLatin1String("engineering_calcs")) {
        return QString::fromUtf8(en ? kCookbookEngineeringCalcsEn : kCookbookEngineeringCalcsRu);
    }
    if (canon == QLatin1String("mcp_workspace")) {
        return QString::fromUtf8(en ? kCookbookMcpWorkspaceEn : kCookbookMcpWorkspaceRu);
    }
    return QString();
}

QString AiDomainGuide::normalizeStandardsProfileId(const QString &rawId, bool *recognizedOut)
{
    QString key = rawId.trimmed().toLower();
    key.replace(QLatin1Char('-'), QLatin1Char('_'));
    key.replace(QLatin1Char(' '), QLatin1Char('_'));
    while (key.contains(QLatin1String("__"))) {
        key.replace(QLatin1String("__"), QLatin1String("_"));
    }
    auto ok = [&](const QString &canonical) {
        if (recognizedOut) *recognizedOut = true;
        return canonical;
    };
    if (key.isEmpty()) {
        if (recognizedOut) *recognizedOut = true;
        return QStringLiteral("RU_GOST");
    }
    if (key == QLatin1String("ru") || key == QLatin1String("ru_gost") || key == QLatin1String("gost") ||
        key == QLatin1String("gost_spds") || key == QLatin1String("gost_spds_2020") ||
        key == QLatin1String("spds") || key == QLatin1String("eskd")) {
        return ok(QStringLiteral("RU_GOST"));
    }
    if (key == QLatin1String("iso") || key == QLatin1String("iso_eu") || key == QLatin1String("iso_5457") ||
        key == QLatin1String("iso5457") || key == QLatin1String("iso_7200") ||
        key == QLatin1String("iso_5457_7200") || key == QLatin1String("eu") ||
        key == QLatin1String("en_iso") || key == QLatin1String("metric_iso") ||
        key == QLatin1String("iso_generic") || key == QLatin1String("iso_general") ||
        key == QLatin1String("iso_standard")) {
        return ok(QStringLiteral("ISO_5457"));
    }
    if (key == QLatin1String("asme") || key == QLatin1String("us_asme") || key == QLatin1String("asme_y14") ||
        key == QLatin1String("asme_y14_1") || key == QLatin1String("asme_y14_arch") ||
        key == QLatin1String("asme_y14_dec") || key == QLatin1String("asme_arch") ||
        key == QLatin1String("ansi") || key == QLatin1String("us") || key == QLatin1String("imperial") ||
        key == QLatin1String("imperial_arch") || key == QLatin1String("imperial_dec")) {
        return ok(QStringLiteral("ASME_Y14"));
    }
    if (key == QLatin1String("universal") || key == QLatin1String("neutral") ||
        key == QLatin1String("global") || key == QLatin1String("generic")) {
        return ok(QStringLiteral("UNIVERSAL"));
    }
    if (recognizedOut) *recognizedOut = false;
    return QStringLiteral("RU_GOST");
}

QString AiDomainGuide::coreSystemPromptLayer(bool compact, const QString &language)
{
    return buildCoreLayer(compact, language, /*supportsVision=*/true, /*dynamicToolGroups=*/false, QSet<QString>{});
}

QString AiDomainGuide::coreSystemPromptLayer(bool compact,
                                             const QString &language,
                                             bool supportsVision,
                                             bool dynamicToolGroups,
                                             const QSet<QString> &activeToolGroups)
{
    return buildCoreLayer(compact, language, supportsVision, dynamicToolGroups, activeToolGroups);
}

QString AiDomainGuide::standardsSystemPromptLayer(const QString &standardsProfileId,
                                                  bool compact,
                                                  const QString &language)
{
    bool recognized = false;
    const QString norm = normalizeStandardsProfileId(standardsProfileId, &recognized);
    const QString eff = recognized && !norm.isEmpty() ? norm : QStringLiteral("RU_GOST");
    const bool en = isEnglishLang(language);

    if (eff == QLatin1String("ISO_5457")) {
        if (compact) {
            return en
                ? QStringLiteral(
                    "## STANDARDS PROFILE: ISO 5457 / ISO 7200 (Metric)\n"
                    "- Units: SI millimeters (mm); standard sheets A4–A0 (margins 20/10/10/10 mm), First-Angle projection.\n"
                    "- Use `sheet` + `standard_profile=\"ISO_5457\"` for DWG layout; ISO 128/129 lines & dimensions; ISO 19650 / IFC4 BIM.")
                : QStringLiteral(
                    "## ПРОФИЛЬ СТАНДАРТОВ: ISO 5457 / ISO 7200 (Метрический)\n"
                    "- Единицы: миллиметры СИ (мм); форматы A4–A0 (поля 20/10/10/10 мм), проекция 1-го угла (First Angle).\n"
                    "- В DWG передавай `sheet` + `standard_profile=\"ISO_5457\"`; размеры и линии ISO 128/129; BIM по ISO 19650 / IFC4.");
        }
        return en
            ? QStringLiteral(
                "## STANDARDS PROFILE: ISO 5457 / ISO 7200 (EU & Metric)\n"
                "- Drafting standards: ISO 5457 sheet frames (A4–A0, 20 mm left / 10 mm other margins, zone grid), ISO 7200 title blocks (`DOC_ID`, `TITLE`, `REV`, `SCALE`, `SHEET`), First-Angle projection symbol.\n"
                "- Dimensions & Units: metric millimeters (`mm`), dot decimal separator, closed arrowheads (ISO 129).\n"
                "- In `build_dwg_drawing` / `audit_dwg`: pass `sheet` and `standard_profile=\"ISO_5457\"`. Follow ISO 19650 / OpenBIM IFC4.")
            : QStringLiteral(
                "## ПРОФИЛЬ СТАНДАРТОВ: ISO 5457 / ISO 7200 (Европа / Метрический)\n"
                "- Чертежи: рамки ISO 5457 (A4–A0, поля 20/10/10/10 мм с координатной сеткой зон), штамп ISO 7200 (`DOC_ID`, `TITLE`, `REV`, `SCALE`, `SHEET`), символ проекции 1-го угла (First Angle).\n"
                "- Размеры и единицы: миллиметры (мм), точка как десятичный разделитель, стрелки ISO 129.\n"
                "- В `build_dwg_drawing` и `audit_dwg` используй `sheet` + `standard_profile=\"ISO_5457\"`. BIM по ISO 19650 / IFC4.");
    }

    if (eff == QLatin1String("ASME_Y14")) {
        if (compact) {
            return en
                ? QStringLiteral(
                    "## STANDARDS PROFILE: ASME Y14.1 / Y14.5 (Imperial / ANSI & ARCH)\n"
                    "- Sheets: ANSI A–E and ARCH A–E (12.7 mm margins, zone grid), ASME Y14.1 title block, Third-Angle projection.\n"
                    "- Imperial dimensioning: architectural feet-inches (`12'-6 1/2\"`) or decimal inches (`2.375\"`); pass `sheet` + `standard_profile=\"ASME_Y14\"`.")
                : QStringLiteral(
                    "## ПРОФИЛЬ СТАНДАРТОВ: ASME Y14.1 / Y14.5 (США / Imperial)\n"
                    "- Форматы: ANSI A–E и ARCH A–E (поля 12.7 мм, зонирование), штамп ASME Y14.1, проекция 3-го угла (Third Angle).\n"
                    "- Имперские размеры (`12'-6 1/2\"` или десятичные дюймы `2.375\"`); используй `sheet` + `standard_profile=\"ASME_Y14\"`.");
        }
        return en
            ? QStringLiteral(
                "## STANDARDS PROFILE: ASME Y14.1 / Y14.5 (US Imperial & ANSI/ARCH)\n"
                "- Drafting standards: ANSI A–E (Letter/Tabloid..E) and ARCH A–E sheets with 12.7 mm (0.5\") margins & border zone grid, ASME Y14.1 title block (`DWG_NO`, `TITLE`, `REV`, `SCALE`, `UNITS`), Third-Angle projection symbol.\n"
                "- Units & Dimensions: support architectural feet-inches (`12'-6 1/2\"`, `standard_profile=\"ASME_Y14_ARCH\"`) and decimal inches (`2.375\"`, `standard_profile=\"ASME_Y14\"`) with closed arrowheads.\n"
                "- In `build_dwg_drawing` / `audit_dwg`: pass `sheet` and `standard_profile=\"ASME_Y14\"` (or `\"ASME_Y14_ARCH\"`).")
            : QStringLiteral(
                "## ПРОФИЛЬ СТАНДАРТОВ: ASME Y14.1 / Y14.5 (США / ANSI & ARCH)\n"
                "- Чертежи: форматы ANSI A–E и ARCH A–E с полями 12.7 мм и зонированием, штамп ASME Y14.1 (`DWG_NO`, `TITLE`, `REV`, `SCALE`, `UNITS`), символ проекции 3-го угла (Third Angle).\n"
                "- Единицы и размеры: архитектурные футы-дюймы (`12'-6 1/2\"`, `standard_profile=\"ASME_Y14_ARCH\"`) и десятичные дюймы (`2.375\"`, `standard_profile=\"ASME_Y14\"`) со стрелками ASME Y14.5.\n"
                "- В `build_dwg_drawing` / `audit_dwg` используй `sheet` и `standard_profile=\"ASME_Y14\"` (или `\"ASME_Y14_ARCH\"`).");
    }

    if (eff == QLatin1String("UNIVERSAL")) {
        return en
            ? QStringLiteral(
                "## STANDARDS PROFILE: Universal Neutral Engineering (SI Metric)\n"
                "- Neutral metric SI conventions (`mm`), `A4–A0` sheets (`sheet` + `standard_profile=\"UNIVERSAL\"`), OpenBIM IFC4, neutral layer/attribute checks without jurisdiction-specific forms.")
            : QStringLiteral(
                "## ПРОФИЛЬ СТАНДАРТОВ: Universal (Нейтральный СИ)\n"
                "- Нейтральные метрические соглашения СИ (мм), форматы `A4–A0` (`sheet` + `standard_profile=\"UNIVERSAL\"`), OpenBIM IFC4, без привязки к локальным ведомственным формам.");
    }

    // Default: RU_GOST
    if (compact) {
        return en
            ? QStringLiteral(
                "## STANDARDS PROFILE: RU_GOST (GOST R 21.101-2020 / SPDS / ESKD / 783/pr)\n"
                "- Units: metric mm; margins 20/5/5/5 mm; GOST Forms 3/4/5/6 title blocks; SPDS architectural ticks.\n"
                "- Expertise & deliverables: `generate_iul_docx` (GOST 2.051 MD5/CRC32), `assemble_expertise_booklet` (783/pr), `parse_expertise_remarks`, `build_expertise_response_docx`, MGE/SP 333 IFC control.")
            : QStringLiteral(
                "## ПРОФИЛЬ СТАНДАРТОВ: RU_GOST (ГОСТ Р 21.101-2020 / СПДС / ЕСКД / 783/пр)\n"
                "- Единицы: мм; рамки ГОСТ Р 21.101 (20/5/5/5 мм), штампы Форм 3/4/5/6, засечки СПДС, макросы `spds_grid`/`plan_elements`/`general_data` и `gost_sheet`.\n"
                "- Экспертиза и 783/пр: `generate_iul_docx` (ГОСТ 2.051 MD5/CRC32), `assemble_expertise_booklet`, `parse_expertise_remarks`, `build_expertise_response_docx`, входной контроль МГЭ/СП 333.");
    }
    return en
        ? QStringLiteral(
            "## STANDARDS PROFILE: RU_GOST (GOST R 21.101-2020 / SPDS / ESKD / 783/pr)\n"
            "- CAD & Paper Space: GOST 2.301 sheets (`A4–A0`, multiples `A4x3`/`A3x3`), 20/5/5/5 mm margins, Forms 3/4/5/6 title blocks, GOST 2.302 scales, SPDS architectural ticks, Russian normative audit (`ГОСТ/СП/СНиП/ПУЭ`).\n"
            "- Documents & Expertise: GOST DOCX frames (`build_gost_docx`), `generate_iul_docx` (GOST 2.051), `assemble_expertise_booklet` (Order 783/pr, 80 MB split, traffic-light readiness), `parse_expertise_remarks`, `build_expertise_response_docx`, and MGE / SP 333 OpenBIM control.")
        : QStringLiteral(
            "## ПРОФИЛЬ СТАНДАРТОВ: RU_GOST (ГОСТ Р 21.101-2020 / СПДС / ЕСКД / 783/пр)\n"
            "- Чертежи и оформление: листы ГОСТ 2.301 (`A4–A0` и кратные), поля 20/5/5/5 мм, основные надписи Форм 3/4/5/6, масштабы ГОСТ 2.302, засечки/оси СПДС, ГОСТ-макросы (`spds_grid`, `plan_elements`, `equipment_view`, `schematic`, `profile`, `road_corridor`, `steel_truss`, `axonometric`, `reinforcement`, `detail_assembly`, `general_data`, `tables`) и проверка актуальности ГОСТ/СП/СНиП/ПУЭ.\n"
            "- Тексты, ИУЛ и экспертиза РФ: рамки ГОСТ Р 21.101 в Word (`build_gost_docx`), `generate_iul_docx` (ГОСТ 2.051 с MD5/CRC32), `assemble_expertise_booklet` (Приказ 783/пр, 80 МБ, светофор), `parse_expertise_remarks`, `build_expertise_response_docx`, входной контроль ЦИМ МГЭ / СП 333.");
}

QString AiDomainGuide::assembleSystemPrompt(const AiSystemPromptOptions &opts,
                                            QString *sourceInfoOut)
{
    auto *host = AiHostRegistry::host();
    const QString rawProf = opts.standardsProfileId.trimmed().isEmpty()
        ? host->activeStandardsProfileId()
        : opts.standardsProfileId;
    bool recognized = false;
    QString normProf = normalizeStandardsProfileId(rawProf, &recognized);
    if (!recognized || normProf.isEmpty()) {
        normProf = QStringLiteral("RU_GOST");
    }

    const QString effLang = opts.language.trimmed().isEmpty()
        ? host->activeLocaleLanguage()
        : opts.language.trimmed();
    const QString addendum = !opts.hostAddendumOverride.trimmed().isEmpty()
        ? opts.hostAddendumOverride.trimmed()
        : host->hostSystemPromptAddendum().trimmed();

    QStringList parts;
    parts.append(buildCoreLayer(opts.compact, effLang, opts.supportsVision, opts.dynamicToolGroups, opts.activeToolGroups).trimmed());
    parts.append(standardsSystemPromptLayer(normProf, opts.compact, effLang).trimmed());
    if (!addendum.isEmpty()) {
        parts.append(addendum);
    }

    if (sourceInfoOut) {
        *sourceInfoOut = QStringLiteral("layered:%1:%2%3%4%5")
                             .arg(normProf,
                                  isEnglishLang(effLang) ? QStringLiteral("en") : QStringLiteral("ru"),
                                  opts.dynamicToolGroups ? QStringLiteral("+dyn") : QString(),
                                  opts.supportsVision ? QString() : QStringLiteral("+novis"),
                                  addendum.isEmpty() ? QString() : QStringLiteral("+host"));
    }
    return parts.join(QStringLiteral("\n\n"));
}

QString AiDomainGuide::assembleLayeredSystemPrompt(bool compact,
                                                   const QString &standardsProfileId,
                                                   const QString &language,
                                                   const QString &hostAddendumOverride,
                                                   QString *sourceInfoOut)
{
    AiSystemPromptOptions opts;
    opts.compact = compact;
    opts.standardsProfileId = standardsProfileId;
    opts.language = language;
    opts.hostAddendumOverride = hostAddendumOverride;
    opts.supportsVision = true;
    opts.dynamicToolGroups = false;
    return assembleSystemPrompt(opts, sourceInfoOut);
}

QString AiDomainGuide::builtInGuide()
{
    auto *host = AiHostRegistry::host();
    if (host->hasHostDomainGuide()) {
        const QString h = host->hostBuiltInGuide();
        if (!h.isEmpty()) return h;
    }
    return assembleLayeredSystemPrompt(false);
}

QString AiDomainGuide::loadFullGuide(QString *sourcePathOut)
{
    auto *host = AiHostRegistry::host();
    if (host->hasHostDomainGuide()) {
        const QString h = host->loadHostFullGuide(sourcePathOut);
        if (!h.isEmpty()) return h;
    }

    QStringList candidates;
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        candidates << (appDir + QStringLiteral("/ai_domain_guide.md"));
        candidates << (appDir + QStringLiteral("/../ai_domain_guide.md"));
    }
    candidates << host->additionalGuideSearchPaths();

    for (const QString &path : candidates) {
        const QFileInfo fi(path);
        if (fi.isFile() && fi.size() > 100) {
            QFile f(fi.absoluteFilePath());
            if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
                QString content = QString::fromUtf8(f.readAll()).trimmed();
                if (!content.isEmpty()) {
                    const QString addendum = host->hostSystemPromptAddendum().trimmed();
                    if (!addendum.isEmpty()) {
                        content += QStringLiteral("\n\n") + addendum;
                    }
                    if (sourcePathOut) *sourcePathOut = QDir::toNativeSeparators(fi.absoluteFilePath());
                    return content;
                }
            }
        }
    }

    return assembleLayeredSystemPrompt(false, QString(), QString(), QString(), sourcePathOut);
}

QString AiDomainGuide::loadCompactGuide()
{
    auto *host = AiHostRegistry::host();
    if (host->hasHostDomainGuide()) {
        const QString h = host->loadHostCompactGuide();
        if (!h.isEmpty()) return h;
    }
    return assembleLayeredSystemPrompt(true);
}

QString AiDomainGuide::guideByTopic(const QString &topic)
{
    auto *host = AiHostRegistry::host();
    if (host->hasHostDomainGuide()) {
        const QString h = host->hostGuideByTopic(topic);
        if (!h.isEmpty()) return h;
    }

    const QString key = topic.trimmed().toLower();
    if (key.isEmpty() || key == QLatin1String("all")) {
        return loadFullGuide();
    }

    const QString cookbook = cookbookByTopic(topic, host->activeLocaleLanguage());
    if (!cookbook.isEmpty()) {
        return cookbook;
    }

    const QString full = loadFullGuide();
    const QStringList lines = full.split(QLatin1Char('\n'));
    QStringList matched;
    bool capture = false;
    for (const QString &line : lines) {
        if (line.startsWith(QStringLiteral("## ")) || line.startsWith(QStringLiteral("### "))) {
            const QString low = line.toLower();
            capture = low.contains(key);
        }
        if (capture) {
            matched.append(line);
        }
    }
    return matched.isEmpty() ? full : matched.join(QLatin1Char('\n'));
}

QString AiDomainGuide::builtInGuideForLanguage(const QString &language)
{
    return assembleLayeredSystemPrompt(false, QString(), language);
}

QString AiDomainGuide::loadFullGuideForLanguage(const QString &language, QString *sourcePathOut)
{
    if (isEnglishLang(language)) {
        return assembleLayeredSystemPrompt(false, QString(), QStringLiteral("en"), QString(), sourcePathOut);
    }
    return loadFullGuide(sourcePathOut);
}

QString AiDomainGuide::loadCompactGuideForLanguage(const QString &language)
{
    if (isEnglishLang(language)) {
        return assembleLayeredSystemPrompt(true, QString(), QStringLiteral("en"));
    }
    return loadCompactGuide();
}

QString AiDomainGuide::guideByTopicForLanguage(const QString &topic, const QString &language)
{
    if (!isEnglishLang(language)) {
        return guideByTopic(topic);
    }
    const QString key = topic.trimmed().toLower();
    if (key.isEmpty() || key == QLatin1String("all")) {
        return loadFullGuideForLanguage(language);
    }
    const QString cookbook = cookbookByTopic(topic, QStringLiteral("en"));
    if (!cookbook.isEmpty()) {
        return cookbook;
    }
    const QString full = loadFullGuideForLanguage(language);
    const QStringList lines = full.split(QLatin1Char('\n'));
    QStringList matched;
    bool capture = false;
    for (const QString &line : lines) {
        if (line.startsWith(QStringLiteral("## ")) || line.startsWith(QStringLiteral("### "))) {
            const QString low = line.toLower();
            capture = low.contains(key);
        }
        if (capture) {
            matched.append(line);
        }
    }
    return matched.isEmpty() ? full : matched.join(QLatin1Char('\n'));
}
