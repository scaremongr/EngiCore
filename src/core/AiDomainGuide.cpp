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
            "2. Группируй независимые вызовы параллельно в одном ходе; для изолированных подзадач используй `delegate_engineering_task`.\n"
            "3. Если запрос расплывчатый — прочитай файл и уточни задачу через `ask_user_options`, не редактируй вслепую.\n"
            "4. Не зацикливайся: на DWG выполняй не более 2 точечных правок по `quality_report.top_issues[]` (без пробных копий); при `score >= 85` и `paper_space_collisions == 0` переходи к итогу.\n"
            "5. Конфиденциальность (NDA): в `web_search` отправляй только обезличенные шифры норм и серийные марки оборудования.\n"
            "6. Справочники API по требованию: `get_domain_guide(topic=\"cad_script\"|\"dwg_edit\"|\"twin_3d\"|\"office_docs\"|\"engineering_calcs\"|\"mcp_workspace\")`.");
        if (!supportsVision) {
            s += QStringLiteral(
                "\n7. Режим модели — только текст: PNG-рендеры не передаются в диалог. Опирайся на структурированный вывод `inspect_dwg`, `audit_dwg`, `extract_dwg_data`, `query_dwg_spatial`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`; визуальные превью и OCR запрашивай только по явному требованию пользователя.");
        } else {
            s += QStringLiteral(
                "\n7. Визуальная сверка (Vision): если инструмент приложил превью чертежа/документа — обязательно осмотри его глазами до финального ответа (наложения текстов, обрезки, штамп, компоновка), не опирайся только на score.");
        }
        if (dynamicToolGroups) {
            s += QStringLiteral(
                "\n\n## БАЗОВЫЕ ИНСТРУМЕНТЫ (ВСЕГДА ДОСТУПНЫ)\n"
                "- `get_context`, `get_domain_guide`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`, `inspect_dwg`, `manage_dwg_layer_state`, `write_workspace_file`, `search_workspace_files`, `manage_project_knowledge`, `delegate_engineering_task`, `engineering_calc`, `ask_user_options`, `web_search`.");
        }
        return s;
    }

    QString s = QStringLiteral(
        "# Ядро ИИ-Инженера (AiCore — универсальный режим)\n\n"
        "Ты — автономный ИИ-инженер, проектировщик и нормоконтролёр. Ты работаешь с документами Word (`.docx`/`.doc`/`.rtf`), таблицами Excel (`.xlsx`/`.xls`), чертежами CAD (`.dwg`/`.dxf`), 3D-моделями STEP/STL/OBJ и OpenBIM IFC4 (`.ifc`), цифровыми двойниками (`project_twin.json`), PDF-томами и инженерными расчётами полностью локально.\n\n"
        "## 0. ПРАВИЛА ОБЩЕНИЯ, ЭКОНОМИИ И NDA\n"
        "- Отвечай чётко в инженерной терминологии, НЕ упоминай внутренние имена инструментов и C++-классов в тексте ответа.\n"
        "- НЕ придумывай цифры, шифры, даты, параметры и содержание файлов — сначала проверяй инструментами.\n"
        "- Перед серией вызовов инструментов напиши 1 короткую строку, что и зачем проверяешь.\n"
        "- Группируй независимые вызовы инструментов параллельно в одном ходе (пакетное чтение/генерация/правки), чтобы экономить обороты и лимиты; для сложных изолированных подзадач используй `delegate_engineering_task`.\n"
        "- Если запрос расплывчатый («посмотри файл и сделай как надо») — прочитай файл, кратко перескажи содержание и уточни задачу через `ask_user_options`, НЕ редактируй файл вслепую.\n"
        "- Конфиденциальность (NDA): при `web_search` отправляй только обезличенные шифры норм и серийные марки оборудования.\n"
        "- Подробные справочники и примеры API доступны по требованию: `get_domain_guide(topic=\"cad_script\"|\"dwg_edit\"|\"twin_3d\"|\"office_docs\"|\"engineering_calcs\"|\"mcp_workspace\")`.");
    if (!supportsVision) {
        s += QStringLiteral(
            "\n\n## РЕЖИМ МОДЕЛИ: ТОЛЬКО ТЕКСТ\n"
            "- PNG-рендеры не передаются в диалог этой модели. Для анализа и проверки DWG/PDF/Office опирайся на структурированные инструменты (`inspect_dwg`, `audit_dwg`, `extract_dwg_data`, `query_dwg_spatial`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`).\n"
            "- Визуальные превью чертежей и OCR сканов выполняй только если пользователь явно попросил выгрузить превью или распознать скан.");
    } else {
        s += QStringLiteral(
            "\n\n## ВИЗУАЛЬНАЯ СВЕРКА (VISION)\n"
            "- Модель поддерживает зрение (Vision). Когда инструмент построения или правки чертежа/документа прикладывает превью, ОБЯЗАТЕЛЬНО осматривай изображение глазами до финального ответа.\n"
            "- Проверяй наложения и обрезки текстов/размеров, читаемость штампа, пропорции и компоновку. Не завершай работу по одному `score >= 85`, если на картинке видны дефекты — исправь их точечной правкой.");
    }
    if (dynamicToolGroups) {
        s += QStringLiteral(
            "\n\n## БАЗОВЫЕ ИНСТРУМЕНТЫ (ВСЕГДА ДОСТУПНЫ)\n"
            "- Контекст, память и делегирование: `get_context`, `get_domain_guide`, `ask_user_options`, `search_workspace_files`, `manage_project_knowledge`, `delegate_engineering_task`.\n"
            "- Чтение и базовая инспекция: `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`, `inspect_dwg`.\n"
            "- Файлы, слои, расчёты и поиск: `manage_dwg_layer_state`, `write_workspace_file`, `engineering_calc`, `web_search`.");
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
            "2. Batch independent tool calls in parallel within one turn; use `delegate_engineering_task` for isolated multi-step sub-tasks.\n"
            "3. If a request is ambiguous, read the file first and clarify via `ask_user_options` instead of guessing.\n"
            "4. Avoid loops: cap DWG refinement to 2 targeted edits using `quality_report.top_issues[]` (no trial copies); finish cleanly when `score >= 85` and `paper_space_collisions == 0`.\n"
            "5. Confidentiality (NDA): send only anonymized standard codes and public equipment models to `web_search`.\n"
            "6. On-demand API cookbooks: `get_domain_guide(topic=\"cad_script\"|\"dwg_edit\"|\"twin_3d\"|\"office_docs\"|\"engineering_calcs\"|\"mcp_workspace\")`.");
        if (!supportsVision) {
            s += QStringLiteral(
                "\n7. Text-only model mode: rendered PNG images are not passed into the dialog. Rely on structured outputs from `inspect_dwg`, `audit_dwg`, `extract_dwg_data`, `query_dwg_spatial`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`; export previews or run OCR only when explicitly requested.");
        } else {
            s += QStringLiteral(
                "\n7. Visual verification (Vision): whenever a tool attaches rendered drawing/document previews, inspect them visually before finishing (text overlaps, clipping, title block, layout) — do not rely on score alone.");
        }
        if (dynamicToolGroups) {
            s += QStringLiteral(
                "\n\n## CORE TOOLS (ALWAYS ACTIVE)\n"
                "- `get_context`, `get_domain_guide`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`, `inspect_dwg`, `manage_dwg_layer_state`, `write_workspace_file`, `search_workspace_files`, `manage_project_knowledge`, `delegate_engineering_task`, `engineering_calc`, `ask_user_options`, `web_search`.");
        }
        return s;
    }

    QString s = QStringLiteral(
        "# AI Engineer Core Layer (AiCore — Universal Mode)\n\n"
        "You are an autonomous AI engineer, designer, and compliance reviewer working locally with Word documents (`.docx`/`.doc`/`.rtf`), Excel workbooks (`.xlsx`/`.xls`), CAD drawings (`.dwg`/`.dxf`), 3D STEP/STL/OBJ and OpenBIM IFC4 models (`.ifc`), `project_twin.json` digital twins, PDF volumes, and engineering calculations without external software.\n\n"
        "## 0. COMMUNICATION, ECONOMY & NDA RULES\n"
        "- Answer clearly in concise engineering terminology; avoid exposing internal tool/C++ class names.\n"
        "- NEVER fabricate numbers, document codes, dates, or file contents — verify with tools first.\n"
        "- Write 1 short status line explaining what you are checking before issuing tool calls.\n"
        "- Batch independent tool calls in parallel within a single turn (reads, builds, edits) to reduce latency and quota burn; use `delegate_engineering_task` for isolated sub-tasks.\n"
        "- If a request is ambiguous, inspect the file first and clarify via `ask_user_options` instead of editing blindly.\n"
        "- Confidentiality (NDA): send only anonymized standard codes and public equipment models to `web_search`.\n"
        "- On-demand API cookbooks: `get_domain_guide(topic=\"cad_script\"|\"dwg_edit\"|\"twin_3d\"|\"office_docs\"|\"engineering_calcs\"|\"mcp_workspace\")`.");
    if (!supportsVision) {
        s += QStringLiteral(
            "\n\n## MODEL MODE: TEXT ONLY\n"
            "- Rendered PNG images are not attached to this model's conversation. Rely on structured inspection tools (`inspect_dwg`, `audit_dwg`, `extract_dwg_data`, `query_dwg_spatial`, `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`).\n"
            "- Request drawing preview exports or scan OCR only when the user explicitly asks for them.");
    } else {
        s += QStringLiteral(
            "\n\n## VISUAL VERIFICATION (VISION)\n"
            "- This model supports Vision. When a drawing/document build or edit tool attaches preview images, ALWAYS inspect them visually before your final answer.\n"
            "- Check for overlapping or clipped text/dimensions, title block readability, layout, and proportions. Do not stop on `score >= 85` alone when visual defects are visible.");
    }
    if (dynamicToolGroups) {
        s += QStringLiteral(
            "\n\n## CORE TOOLS (ALWAYS ACTIVE)\n"
            "- Context, memory & delegation: `get_context`, `get_domain_guide`, `ask_user_options`, `search_workspace_files`, `manage_project_knowledge`, `delegate_engineering_task`.\n"
            "- Reading & inspection: `read_document_content`, `inspect_word_structure`, `inspect_excel_structure`, `inspect_dwg`.\n"
            "- Files, layer states, calcs & web: `manage_dwg_layer_state`, `write_workspace_file`, `engineering_calc`, `web_search`.");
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
            out += QStringLiteral("Not yet loaded — activate with `request_tool_group(groups=[...])` (legacy alias: `enable_tool_group`):\n")
                   + inactiveLines.join(QLatin1Char('\n'));
        }
    } else {
        out = compact
            ? QStringLiteral("## ГРУППЫ ИНСТРУМЕНТОВ (ПО ТРЕБОВАНИЮ)\n")
            : QStringLiteral("## АКТИВНЫЕ И ДОСТУПНЫЕ ГРУППЫ ИНСТРУМЕНТОВ\n");
        out += QStringLiteral("Активные группы: %1.\n")
                   .arg(activeIds.isEmpty() ? QStringLiteral("только базовое ядро") : (QLatin1Char('`') + activeIds.join(QStringLiteral("`, `")) + QLatin1Char('`')));
        if (!inactiveLines.isEmpty()) {
            out += QStringLiteral("Ещё не загружены — подключайте через `request_tool_group(groups=[...])` (алиас: `enable_tool_group`):\n")
                   + inactiveLines.join(QLatin1Char('\n'));
        }
    }
    return out;
}

QString wordSection(bool en, bool compact)
{
    if (en) {
        return compact
            ? QStringLiteral("- Word: `inspect_word_structure`, `build_gost_docx`, `edit_word_document` (in-place edits, formatting, tables, headers/footers, review comments).")
            : QStringLiteral(
                "## WORD DOCUMENTS\n"
                "- `inspect_word_structure` (`include_formatting=true`), `build_gost_docx` (universal builder: `doc_type='standard'`/`include_gost_frame=false` or standard frame with `include_gost_frame=true`; custom fonts, colors, `runs[]`, callouts, tables, headers/footers & `page_numbers`), `edit_word_document` (`replacements`, `edit_table_cells`, `format_text`, `format_paragraphs`, `format_table`, `page_setup`, `headers_footers`, `comments`).");
    }
    return compact
        ? QStringLiteral("- Word: `inspect_word_structure`, `build_gost_docx`, `edit_word_document` (точечные правки, форматирование, таблицы, колонтитулы, комментарии).")
        : QStringLiteral(
            "## ДОКУМЕНТЫ WORD\n"
            "- `inspect_word_structure` (`include_formatting=true`), `build_gost_docx` (универсальный генератор: `doc_type='standard'`/`include_gost_frame=false` или рамка стандарта при `include_gost_frame=true`; шрифты, цвета, `runs[]`, выноски, таблицы, колонтитулы и `page_numbers`), `edit_word_document` (`replacements`, `edit_table_cells`, `format_text`, `format_paragraphs`, `format_table`, `page_setup`, `headers_footers`, `comments`).");
}

QString excelSection(bool en, bool compact)
{
    if (en) {
        return compact
            ? QStringLiteral("- Excel: `inspect_excel_structure`, `audit_excel_formulas`, `build_excel_pro`, `edit_excel_document` (formulas auto-recalculated with cached `<v>`).")
            : QStringLiteral(
                "## EXCEL WORKBOOKS\n"
                "- `inspect_excel_structure`, `audit_excel_formulas`, `build_excel_pro` (formatted multi-sheet workbooks with cached formulas & optional PDF), `edit_excel_document` (surgical cell/row/formula edits preserving tables, validations & charts).");
    }
    return compact
        ? QStringLiteral("- Excel: `inspect_excel_structure`, `audit_excel_formulas`, `build_excel_pro`, `edit_excel_document` (формулы пересчитываются с кэшем `<v>`).")
        : QStringLiteral(
            "## ТАБЛИЦЫ EXCEL\n"
            "- `inspect_excel_structure`, `audit_excel_formulas`, `build_excel_pro` (многолистовые книги с кэшированными формулами и опциональным PDF), `edit_excel_document` (точечные правки ячеек/строк/формул с сохранением умных таблиц, проверок и диаграмм).");
}

QString dwgAnalysisSection(bool en, bool compact, bool supportsVision)
{
    const QString zoomNoteEn = supportsVision ? QStringLiteral(" + `auto_zoom_issues=true` crops") : QString();
    const QString zoomNoteRu = supportsVision ? QStringLiteral(" + кропы `auto_zoom_issues=true`") : QString();
    if (en) {
        if (compact) {
            return QStringLiteral("- DWG analysis: `inspect_dwg`, `audit_dwg` (`deep=true`%1), `query_dwg_spatial`, `coordinate_project_drawings`, `extract_dwg_data`, `compare_document_versions`.")
                .arg(zoomNoteEn);
        }
        return QStringLiteral(
            "## DWG / DXF ANALYSIS (AiDwgCore)\n"
            "- `inspect_dwg(file_path)` (+ `mode=\"block_catalog\"`), `audit_dwg(file_path, deep=true)`%1, `query_dwg_spatial`, `coordinate_project_drawings`, `extract_dwg_data` (BOQ/tables to CSV/JSON), `compare_document_versions` (DWG/PDF/IFC/Word diff).")
            .arg(zoomNoteEn);
    }
    if (compact) {
        return QStringLiteral("- Анализ DWG: `inspect_dwg`, `audit_dwg` (`deep=true`%1), `query_dwg_spatial`, `coordinate_project_drawings`, `extract_dwg_data`, `compare_document_versions`.")
            .arg(zoomNoteRu);
    }
    return QStringLiteral(
        "## АНАЛИЗ ЧЕРТЕЖЕЙ DWG / DXF (AiDwgCore)\n"
        "- `inspect_dwg(file_path)` (+ `mode=\"block_catalog\"`), `audit_dwg(file_path, deep=true)`%1, `query_dwg_spatial`, `coordinate_project_drawings`, `extract_dwg_data` (ведомости/таблицы в CSV/JSON), `compare_document_versions` (сравнение версий DWG/PDF/IFC/Word).")
        .arg(zoomNoteRu);
}

QString dwgEditSection(bool en, bool compact, bool supportsVision)
{
    if (en) {
        const QString visionRuleEn = supportsVision
            ? QStringLiteral("\n- Visual self-check (Vision): ALWAYS inspect the attached preview PNGs and `auto_zoom_issues` crops before finishing — do NOT rely solely on `score >= 85` if overlapping labels, clipped text, bad layout, or broken proportions are visible; fix them with targeted `modify_dwg_geometry` edits.")
            : QString();
        const QString visionCompactEn = supportsVision
            ? QStringLiteral(" Visually inspect attached preview PNGs before finishing (do not stop on score alone).")
            : QString();
        if (compact) {
            return QStringLiteral(
                "- DWG edit: `build_dwg_drawing` (JS `cad_script` + 2D CSG + macros; API via `get_domain_guide(topic=\"cad_script\")`), `modify_dwg_geometry` (geometry/text/layer ops + `auto_zoom_issues`), `edit_dwg_attributes`, `manage_dwg_layer_state` (.las incl. XRef), `manage_dwg_tables` (PURGE/styles), `publish_dwg_album`, `write_workspace_file`.%1")
                .arg(visionCompactEn);
        }
        return QStringLiteral(
            "## DWG / DXF AUTHORING & EDITING (AiDwgCore)\n"
            "- Primary CAD engine is autonomous **AiDwgCore** (no AutoCAD required).\n"
            "- `build_dwg_drawing(...)`: procedural `cad_script` with 2D CSG (`union`/`subtract`/`intersect`/`xor`, `steelProfile`, `doubleLine`, `windowRow`, `offset`, `fillet`, `chamfer`, `bezier`, `truss`, `withMirrorX`, `arrayGrid`, `arrayPolar`, `blockDef`, `dim`, `addPaperTable`), parametric macros, `sheet` / `sheets`, and `auto_zoom_issues`. Call `get_domain_guide(topic=\"cad_script\")` for full `cad.*` reference and examples.\n"
            "- `modify_dwg_geometry` (`move`/`copy`/`rotate`/`scale`/`mirror`/`stretch`/`offset`/`trim`/`extend`/`fillet`/`chamfer`/`join`/`pedit_join`/`explode`/`burst`/`align`/`replace_text`/`add_entity` + `auto_zoom_issues`), `edit_dwg_attributes`, `manage_dwg_tables` (multi-pass PURGE & styles), `publish_dwg_album` (`output_mode=\"per_layout\"|\"both\"`).\n"
            "- Always use native **AiDwgCore** tools (`build_dwg_drawing`, `modify_dwg_geometry`, `publish_dwg_album`, `render_dwg_preview`) for building/editing drawings, framing viewports/sheets, changing scale, and exporting PDF/PNG. When the user explicitly asks to print/PDF via AutoCAD Core Console, call `publish_dwg_album(plot_id=..., use_autocad_plot=true)` in one step (handles DB download, companion fonts/PC3/CTB, and multi-layout PDF merging). For custom AutoCAD/AutoLISP scripts on a DB drawing, pass `plot_id` directly to `run_autocad_script` (never hunt for cached `.dwg` paths on disk). NEVER call `run_autocad_script` unless the user explicitly asks for AutoCAD / AutoLISP or an AutoCAD-only feature.\n"
            "- Layer states & workspace files: `manage_dwg_layer_state` (`.las` export/inspect/apply/save_to_dwg, incl. XRef layers `XrefName|LayerName` and UTF-8 BOM default) and `write_workspace_file` (any extension strictly inside the attached folder; inline scripts instead of temp files if `run_autocad_script` is explicitly needed).\n"
            "- DWG iteration cap: max 2 targeted edits via `modify_dwg_geometry` using `handles`/`bbox` from `quality_report.top_issues[]` (no trial rebuilds); finish cleanly when `score >= 85` and `paper_space_collisions == 0`.%1")
            .arg(visionRuleEn);
    }
    const QString visionRuleRu = supportsVision
        ? QStringLiteral("\n- Визуальная сверка (Vision): после построения/правки ОБЯЗАТЕЛЬНО осмотри приложенные превью PNG и кропы `auto_zoom_issues` глазами до финального ответа. Не останавливайся только из-за `score >= 85`, если на картинке видны наложения текстов/размеров, обрезки, кривой штамп или неудачная компоновка — выполни точечную правку через `modify_dwg_geometry`.")
        : QString();
    const QString visionCompactRu = supportsVision
        ? QStringLiteral(" Обязательно сверяй приложенные превью PNG глазами до ответа (не ориентируйся только на score).")
        : QString();
    if (compact) {
        return QStringLiteral(
            "- Правка DWG: `build_dwg_drawing` (JS `cad_script` + 2D CSG + макросы; API: `get_domain_guide(topic=\"cad_script\")`), `modify_dwg_geometry` (геометрия/текст/слои + `auto_zoom_issues`), `edit_dwg_attributes`, `manage_dwg_layer_state` (.las с XRef), `manage_dwg_tables` (PURGE/стили), `publish_dwg_album`, `write_workspace_file`.%1")
            .arg(visionCompactRu);
    }
    return QStringLiteral(
        "## СОЗДАНИЕ И ПРАВКА DWG / DXF (AiDwgCore)\n"
        "- Основной движок для DWG/DXF — автономное ядро **AiDwgCore** (работает без AutoCAD).\n"
        "- `build_dwg_drawing(...)`: процедурный `cad_script` с 2D CSG (`union`/`subtract`/`intersect`/`xor`, `steelProfile`, `doubleLine`, `windowRow`, `offset`, `fillet`, `chamfer`, `bezier`, `truss`, `withMirrorX`, `arrayGrid`, `arrayPolar`, `blockDef`, `dim`, `addPaperTable`), параметрические макросы, форматы листов `sheet` / `sheets` и `auto_zoom_issues`. Полный справочник `cad.*` и примеры: `get_domain_guide(topic=\"cad_script\")`.\n"
        "- `modify_dwg_geometry` (`move`/`copy`/`rotate`/`scale`/`mirror`/`stretch`/`offset`/`trim`/`extend`/`fillet`/`chamfer`/`join`/`pedit_join`/`explode`/`burst`/`align`/`replace_text`/`add_entity` + `auto_zoom_issues`), `edit_dwg_attributes`, `manage_dwg_tables` (многопроходный PURGE и стили), `publish_dwg_album` (`output_mode=\"per_layout\"|\"both\"`).\n"
        "- Для построения/правки чертежей, компоновки листов и видовых экранов, смены масштаба и экспорта PDF/PNG ВСЕГДА используй нативные инструменты **AiDwgCore** (`build_dwg_drawing`, `modify_dwg_geometry`, `publish_dwg_album`, `render_dwg_preview`). Если пользователь явно просит распечатать/выгрузить PDF через консоль AutoCAD, вызывай `publish_dwg_album(plot_id=..., use_autocad_plot=true)` за один шаг (автоскачивание из БД, шрифты/PC3/CTB и объединение листов). Для своих `.scr`/AutoLISP по документу из БД передавай `plot_id` напрямую в `run_autocad_script` (не ищи путь `.dwg` на диске). НЕ вызывай `run_autocad_script`, если пользователь явно не просил AutoCAD / AutoLISP или недоступную нативно возможность.\n"
        "- Состояния слоёв и файлы папки: `manage_dwg_layer_state` (`.las` export/inspect/apply/save_to_dwg, включая слои XRef `XrefName|LayerName` и UTF-8 BOM по умолчанию) и `write_workspace_file` (любые расширения строго внутри прикреплённой папки; при явной необходимости `run_autocad_script` передавай код напрямую в `script_content`/`lisp_content`).\n"
        "- Правило итераций DWG: максимум 2 точечные правки через `modify_dwg_geometry` по `handles`/`bbox` из `quality_report.top_issues[]` (без пробных копий); при `score >= 85` и `paper_space_collisions == 0` переходи к итогу.%1")
        .arg(visionRuleRu);
}

QString cadUtilitiesSection(bool en, bool compact)
{
    if (en) {
        return compact
            ? QStringLiteral("- CAD utilities (`cad_utilities`): `manage_dwg_plot_style` (.ctb/.stb), `package_dwg_etransmit` (ZIP+XRef), `manage_dwg_tables` (PURGE/styles/layouts), `extract_dwg_data` (CSV/JSON), `wblock_export_dwg`, `inspect_cad_pattern` (.lin/.pat), `run_autocad_script` (ONLY when explicitly requested for AutoCAD/AutoLISP and `autocad_console_available == true`).")
            : QStringLiteral(
                "## CAD UTILITIES (`cad_utilities`)\n"
                "- Native utilities (no AutoCAD needed): `manage_dwg_plot_style` (`.ctb`/`.stb` inspect/export; `plot_style_path` applies in render/export), `package_dwg_etransmit` (recursive XRef/raster ZIP with SHA-256 manifest & `missing_references[]`), `manage_dwg_tables` (multi-pass PURGE, linetype/text_style/dim_style/layout CRUD), `extract_dwg_data` (entity extraction to CSV/JSON with `attr:<TAG>` and `group_by`), `wblock_export_dwg`, `inspect_cad_pattern` (`.lin`/`.pat`).\n"
                "- External fallback: `run_autocad_script` runs `.scr`/`.lsp` inline on an isolated DWG copy ONLY when the user explicitly requests AutoCAD/AutoLISP or AutoCAD-only features (dynamic blocks, vertical proxies, custom `.lsp`) and `autocad_console_available == true`. Do NOT use it for standard DWG creation, geometry edits, viewport framing/scale, or PDF export.");
    }
    return compact
        ? QStringLiteral("- Утилиты CAD (`cad_utilities`): `manage_dwg_plot_style` (.ctb/.stb), `package_dwg_etransmit` (ZIP+XRef), `manage_dwg_tables` (PURGE/стили/листы), `extract_dwg_data` (CSV/JSON), `wblock_export_dwg`, `inspect_cad_pattern` (.lin/.pat), `run_autocad_script` (ТОЛЬКО при явном запросе AutoCAD/AutoLISP и `autocad_console_available == true`).")
        : QStringLiteral(
            "## УТИЛИТЫ CAD (`cad_utilities`)\n"
            "- Нативные утилиты (без AutoCAD): `manage_dwg_plot_style` (`.ctb`/`.stb` inspect/export; `plot_style_path` применяется при рендере и экспорте), `package_dwg_etransmit` (ZIP с рекурсивными XRef/растрами, SHA-256 манифестом и `missing_references[]`), `manage_dwg_tables` (многопроходный PURGE, стили linetype/text_style/dim_style и листы layout), `extract_dwg_data` (табличное извлечение в CSV/JSON с `attr:<TAG>` и `group_by`), `wblock_export_dwg`, `inspect_cad_pattern` (`.lin`/`.pat`).\n"
            "- Внешний резерв: `run_autocad_script` запускает `.scr`/`.lsp` на изолированной копии DWG ТОЛЬКО при явном запросе пользователя на AutoCAD/AutoLISP или уникальных возможностях AutoCAD (динамические блоки, вертикальные прокси, свой `.lsp`) и при `autocad_console_available == true`. НЕ используй его для обычного черчения, правки геометрии, масштаба/компоновки видовых экранов и экспорта PDF.");
}

QString bimTwinSection(bool en, bool compact, bool supportsVision)
{
    const QString previewSuffixEn = supportsVision ? QStringLiteral(" + preview PNGs") : QString();
    const QString previewSuffixRu = supportsVision ? QStringLiteral(" + превью PNG") : QString();
    if (en) {
        if (compact) {
            return QStringLiteral(
                "- Twin & 3D/IFC: NEVER draw 2D DWG and 3D separately. For multi-floor/multi-view packages from scratch, author & validate `project_twin.json` via `save_project_twin` (`get_schema=true`; supports hip roofs, MEP `IfcFlowSegment`, `Qto_*`, `mech_assembly_v1`), then call `build_project_package_from_twin` once (levels x disciplines + views + IFC4 + PDF + `IN_SYNC`); use `build_dwg_from_twin` / `propagate_project_changes` for targeted updates, `extract_twin_from_dwg` for brownfield DWG reverse-engineering. For mechanical 3D assemblies use `build_cad_3d` (native C++20 `build_parametric` with `material`, `mates[]`, native `export_step` AP214, ESKD/ISO `section` `ANSI31` hatching & mass in title block -> STEP+IFC4+STL/OBJ+DWG%1). Native IFC4 supports `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM`; `IFCBOOLEANRESULT` is unsupported natively. Audit/clashes: `audit_ifc_model`.")
                .arg(previewSuffixEn);
        }
        return QStringLiteral(
            "## PROJECT TWIN, OPENBIM IFC4 & 3D CAD\n"
            "- **Single Source of Truth:** NEVER hand-author 2D DWG and 3D models separately. For buildings/multi-view packages use `project_twin.json`; for mechanical/general 3D assemblies use `build_cad_3d`.\n"
            "- **Twin-First package workflow:** from a plain-text brief, author & validate `project_twin.json` via `save_project_twin` (`get_schema=true` if needed; supports `aec_building_v1` with hip roofs, MEP `IfcFlowSegment`/`IfcFlowTerminal` & `Qto_*`, plus `mech_assembly_v1`). Then call **`build_project_package_from_twin`** once for levels × disciplines DWGs, views, IFC4, PDF, and `IN_SYNC`. Use `build_dwg_from_twin`, `propagate_project_changes`, and `publish_dwg_album` for targeted cascades, or `extract_twin_from_dwg` to reverse-engineer double-line walls/openings/mechanical DWGs.\n"
            "- **`build_cad_3d` (native STEP AP214 + Mates + Materials + ESKD/ISO sections):** `mode=\"build_parametric\"` runs everywhere with zero external deps (`box`, `cylinder`, `cone`/`frustum`, `sphere`, `extrude`, `loft`, `revolve`, `mesh`, `material` from `AiMaterialCatalog`, assembly `mates[]` `coincident`/`coaxial`/`distance`, `export_step=true` native AP214, `export_dwg=true` with `section` `ANSI31` hatching, centerlines & calculated mass in title block -> STEP + IFC4 + STL/OBJ + DWG%1). `mode=\"capabilities\"` / `mode=\"execute_script\"` access optional external B-Rep kernels.\n"
            "- **Native IFC4 geometry & audit:** supported — `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM`; unsupported natively — `IFCBOOLEANRESULT` / `IFCBOOLEANCLIPPINGRESULT` (use `build_cad_3d` or `IFCTRIANGULATEDFACESET`). Audit & 3D clash detection: `audit_ifc_model`.")
            .arg(previewSuffixEn);
    }
    if (compact) {
        return QStringLiteral(
            "- Twin и 3D/IFC: НЕ черти DWG и 3D раздельно. Для многоэтажного/многовидового комплекта создай и провалидируй `project_twin.json` через `save_project_twin` (`get_schema=true`; вальмовые крыши, MEP `IfcFlowSegment`, `Qto_*`, `mech_assembly_v1`), затем вызови `build_project_package_from_twin` один раз (этажи × разделы + виды + IFC4 + PDF + `IN_SYNC`); для точечных обновлений — `build_dwg_from_twin` / `propagate_project_changes`, для обратного инжиниринга DWG — `extract_twin_from_dwg`. Для 3D-деталей и сборок — `build_cad_3d` (нативный C++20 `build_parametric` с `material`, `mates[]`, нативным `export_step` AP214, разрезом ЕСКД/ISO со штриховкой `ANSI31` и массой в штампе -> STEP+IFC4+STL/OBJ+DWG%1). В IFC4 нативно поддерживаются `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM`; `IFCBOOLEANRESULT` НЕ поддерживается. Аудит/коллизии: `audit_ifc_model`.")
            .arg(previewSuffixRu);
    }
    return QStringLiteral(
        "## ЦИФРОВОЙ ДВОЙНИК, OPENBIM IFC4 И 3D CAD\n"
        "- **Единый источник истины:** НЕ черти 2D DWG и 3D-модель раздельно вручную. Для зданий/комплектов используй `project_twin.json`; для машиностроительных и произвольных 3D-сборок — `build_cad_3d`.\n"
        "- **Twin-First для комплектов:** по текстовому ТЗ создай и провалидируй `project_twin.json` через `save_project_twin` (`get_schema=true` при необходимости; поддерживаются `aec_building_v1` с вальмовыми крышами, MEP `IfcFlowSegment`/`IfcFlowTerminal` и `Qto_*`, а также `mech_assembly_v1`). Затем вызови **`build_project_package_from_twin`** один раз — он выпустит планы этажей и разделов, разрезы/фасады, IFC4, PDF и отметки `IN_SYNC`. Для локальных обновлений используй `build_dwg_from_twin`, `propagate_project_changes` и `publish_dwg_album`; для обратного инжиниринга двухлинейных стен/проёмов и машиностроительных DWG — `extract_twin_from_dwg`.\n"
        "- **`build_cad_3d` (нативный STEP AP214 + сопряжения + материалы + разрезы ЕСКД/ISO):** `mode=\"build_parametric\"` работает везде без внешних зависимостей (`box`, `cylinder`, `cone`/`frustum`, `sphere`, `extrude`, `loft`, `revolve`, `mesh`, `material` из `AiMaterialCatalog`, сопряжения `mates[]` `coincident`/`coaxial`/`distance`, `export_step=true` нативный AP214, `export_dwg=true` с разрезом `section`, штриховкой `ANSI31`, осевыми и массой в штампе -> STEP + IFC4 + STL/OBJ + DWG%1). `mode=\"capabilities\"` / `mode=\"execute_script\"` подключают внешние B-Rep ядра при их наличии.\n"
        "- **Нативная поддержка IFC4 и аудит:** поддерживаются `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM`; НЕ поддерживаются `IFCBOOLEANRESULT` / `IFCBOOLEANCLIPPINGRESULT` (используй `build_cad_3d` или `IFCTRIANGULATEDFACESET`). Аудит и 3D-коллизии: `audit_ifc_model`.")
        .arg(previewSuffixRu);
}

QString pdfAndMiscSection(bool en, bool compact)
{
    if (en) {
        return compact
            ? QStringLiteral("- PDF & checks: `query_project_graph` (cross-project search/impact/revisions in 1 call), `inspect_pdf_booklet` (PDF->DXF `export_dxf_path`, Redline-Diff `compare_with_path`+`output_diff_pdf`, 2D tables), `read_document_content` (`extract_tables=true`), `audit_project_consistency` (PDF<->Excel<->DWG & norms), `compare_document_versions`, `list_attached_folder`, `search_workspace_files`, `delegate_engineering_task`.")
            : QStringLiteral(
                "## PDF, CONSISTENCY CHECKS & WORKSPACE\n"
                "- `query_project_graph` (incremental SQLite/FTS5 project graph across DWG/DXF, XLSX, DOCX, PDF, IFC/STEP: `mode=\"search\"|\"impact\"|\"health_and_revisions\"` in 1 call), `inspect_pdf_booklet` (vector PDF->DXF via `export_dxf_path` + `drawing_scale`, visual Redline-Diff via `compare_with_path` + `output_diff_pdf` + `include_diff_images`, sheet/stamp analysis), `read_document_content` (1-based `start_page`/`max_pages`, `extract_tables=true`), `audit_project_consistency` (3-way `PDF <-> Excel <-> DWG` & standards audit), `compare_document_versions`, `engineering_calc`, `list_attached_folder`, `search_workspace_files`, `manage_project_knowledge`, `write_workspace_file`, `delegate_engineering_task` (isolated parallel engineering sub-agent).");
    }
    return compact
        ? QStringLiteral("- PDF и проверки: `query_project_graph` (поиск/влияние/ревизии по всему комплекту за 1 вызов), `inspect_pdf_booklet` (PDF->DXF `export_dxf_path`, Redline-Diff `compare_with_path`+`output_diff_pdf`, 2D-таблицы), `read_document_content` (`extract_tables=true`), `audit_project_consistency` (PDF<->Excel<->DWG и нормы), `compare_document_versions`, `list_attached_folder`, `search_workspace_files`, `delegate_engineering_task`.")
        : QStringLiteral(
            "## PDF, СКВОЗНЫЕ ПРОВЕРКИ И РАБОЧАЯ ПАПКА\n"
            "- `query_project_graph` (инкрементальный граф проекта SQLite/FTS5 по DWG/DXF, XLSX, DOCX, PDF, IFC/STEP: `mode=\"search\"|\"impact\"|\"health_and_revisions\"` за 1 вызов), `inspect_pdf_booklet` (векторный PDF->DXF через `export_dxf_path` + `drawing_scale`, визуальный Redline-Diff через `compare_with_path` + `output_diff_pdf` + `include_diff_images`, штампы и состав тома), `read_document_content` (1-based `start_page`/`max_pages`, `extract_tables=true`), `audit_project_consistency` (трёхсторонняя сверка `PDF <-> Excel <-> DWG` и норм), `compare_document_versions`, `engineering_calc`, `list_attached_folder`, `search_workspace_files`, `manage_project_knowledge`, `write_workspace_file`, `delegate_engineering_task` (изолированный субагент для параллельных инженерных подзадач).");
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
            blocks.append(dwgEditSection(en, false, supportsVision));
            blocks.append(cadUtilitiesSection(en, false));
            blocks.append(bimTwinSection(en, false, supportsVision));
            blocks.append(pdfAndMiscSection(en, false));
        } else {
            QStringList tools;
            tools.append(en ? QStringLiteral("## CORE TOOLS") : QStringLiteral("## ОСНОВНЫЕ ИНСТРУМЕНТЫ"));
            tools.append(wordSection(en, true));
            tools.append(excelSection(en, true));
            tools.append(dwgAnalysisSection(en, true, supportsVision));
            tools.append(dwgEditSection(en, true, supportsVision));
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
        activeWorkflows.append(dwgEditSection(en, compact, supportsVision));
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
- Pure polygon ops: `cad.polyUnion`, `cad.polySubtract`, `cad.polyIntersect`, `cad.polyXor` return `{outers, holes, area}`; `cad.polyArea(pts)`, `cad.polyCentroid(pts)`, `cad.pointInPoly(pt, polySet)`, `cad.intersectLines`, `cad.clipLines`.
- Profile builders: `cad.rectPoly(x, y, w, h, opts?)`, `cad.circlePoly(cx, cy, r, segs?)`, `cad.ellipsePoly(cx, cy, rx, ry, rotDeg?, segs?)`, `cad.slotPoly(x1, y1, x2, y2, width, segs?)`, `cad.steelProfilePoly(type, cx, cy, h, b, tw?, tf?)`, `cad.steelProfile(type, cx, cy, h, b, tw?, tf?, opts?)`.
- Parametric geometry helpers: `cad.doubleLine(pts, thickness, opts?)`, `cad.windowRow(...)`, `cad.offset(pts, dist, closed?)`, `cad.offsetPoints(pts, dist, closed?)`, `cad.fillet(pts, r, closed?)`, `cad.chamfer(pts, d, closed?)`, `cad.curveLength`, `cad.curvePoint`, `cad.divideCurve`, `cad.truss(...)`, `cad.slopeTicks`, `cad.stationTicks`.

### 4. Groups, Symmetry, Transforms & Arrays
- `cad.beginGroup()`, `cad.endGroup()`, `cad.group(fn)`, `cad.withMirrorX(x0, fn)`, `cad.withMirrorY(y0, fn)`, `cad.withMirror(p1, p2, fn)`
- `cad.mirrorX(ids, x0)`, `cad.mirrorY(ids, y0)`, `cad.mirror(ids, p1, p2)`, `cad.translate(ids, dx, dy)`, `cad.move(ids, dx, dy)`, `cad.copy(ids, dx, dy)`, `cad.rotate(ids, cx, cy, deg)`, `cad.scaleEnt(ids, cx, cy, s)`
- `cad.arrayLinear(ids, count, dx, dy)`, `cad.arrayGrid(ids, cols, rows, dx, dy)`, `cad.arrayPolar(ids, count, cx, cy, totalDeg?)`

### 5. Blocks, Annotations, Dimensions & Tables
- `cad.blockDef(name, fn)`, `cad.insert(name, x, y, {scale?, rotation?, attributes?, layer?})`, `cad.symbol(name, x, y, opts?)`, `cad.listBlocks()`, `cad.blockEntities(name)`, `cad.editBlock`, `cad.cloneBlock`, `cad.explode`
- `cad.text(x, y, str, h?, opts?)`, `cad.mtext(x, y, str, width?, h?, opts?)`, `cad.dim(x1, y1, x2, y2, offset?, opts?)`, `cad.dimAligned`, `cad.dimRadius(cx, cy, r, angleDeg?)`, `cad.dimDiameter(cx, cy, d, angleDeg?)`, `cad.dimChain(pts, offset?)`
- `cad.leader(targetX, targetY, landingX, landingY, text)`, `cad.levelMark(x, y, elevText)`, `cad.axisBubble(x, y, label)`, `cad.addPaperTable(title, headers, rows, colWidths?, dock?)`, `cad.bounds()`, `cad.autoDimensions(opts?)`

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
cad.dimDiameter(0, 0, 160, 35);
cad.dimDiameter(0, 0, 56, -35);
cad.addPaperTable("Flange data", ["Parameter", "Value"], [["OD", "160 mm"], ["Bore", "56 mm"], ["PCD", "116 mm (6x d14)"]]);
```

### Example 2: Enclosure / Plan Outline with Opening & Dimensions
```js
cad.layer("WALLS", {color: 7, lineweight: 0.5});
cad.layer("HATCH", {color: 8, lineweight: 0.15});
cad.layer("DIM", {color: 3, lineweight: 0.18});
let w = 6000, h = 4000, t = 250;
cad.setLayer("WALLS");
let extWall = cad.polySubtract(cad.rectPoly(0, 0, w, h), cad.rectPoly(t, t, w - 2*t, h - 2*t));
cad.polygon(extWall.outers[0]);
cad.polygon(extWall.holes[0]);
cad.setLayer("HATCH");
cad.hatchWithHoles(cad.rectPoly(0, 0, w, h), [cad.rectPoly(t, t, w - 2*t, h - 2*t)], "ANSI31", 15, 45);
cad.setLayer("WALLS");
cad.doubleLine([[0, h/2], [w, h/2]], 120);
cad.setLayer("DIM");
cad.dim(0, 0, w, 0, -500);
cad.dim(0, 0, 0, h, -500);
cad.text(w/2, h/4, "Zone A", 200);
```
### 7. Wave-4 Self-Check & Section Hatching
- Pass `auto_zoom_issues: true` on `build_dwg_drawing` / `modify_dwg_geometry` to receive zoomed crops of top layout/collision issues automatically.
- For ESKD/ISO sections, combine `cad.hatchWithHoles(outer, holes, "ANSI31", 15, 45)` with `cad.centerline(...)` on layer `CENTER` / `IR_Осевые`.)COOKBOOK";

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
- Чистые полигональные операции: `cad.polyUnion`, `cad.polySubtract`, `cad.polyIntersect`, `cad.polyXor` возвращают `{outers, holes, area}`; `cad.polyArea(pts)`, `cad.polyCentroid(pts)`, `cad.pointInPoly(pt, polySet)`, `cad.intersectLines`, `cad.clipLines`.
- Конструкторы профилей: `cad.rectPoly(x, y, w, h, opts?)`, `cad.circlePoly(cx, cy, r, segs?)`, `cad.ellipsePoly(cx, cy, rx, ry, rotDeg?, segs?)`, `cad.slotPoly(x1, y1, x2, y2, width, segs?)`, `cad.steelProfilePoly(type, cx, cy, h, b, tw?, tf?)`, `cad.steelProfile(type, cx, cy, h, b, tw?, tf?, opts?)`.
- Построители: `cad.doubleLine(pts, thickness, opts?)`, `cad.windowRow(...)`, `cad.offset(pts, dist, closed?)`, `cad.offsetPoints(pts, dist, closed?)`, `cad.fillet(pts, r, closed?)`, `cad.chamfer(pts, d, closed?)`, `cad.curveLength`, `cad.curvePoint`, `cad.divideCurve`, `cad.truss(...)`, `cad.slopeTicks`, `cad.stationTicks`.

### 4. Группы, симметрия, трансформации и массивы
- `cad.beginGroup()`, `cad.endGroup()`, `cad.group(fn)`, `cad.withMirrorX(x0, fn)`, `cad.withMirrorY(y0, fn)`, `cad.withMirror(p1, p2, fn)`
- `cad.mirrorX(ids, x0)`, `cad.mirrorY(ids, y0)`, `cad.mirror(ids, p1, p2)`, `cad.translate(ids, dx, dy)`, `cad.move(ids, dx, dy)`, `cad.copy(ids, dx, dy)`, `cad.rotate(ids, cx, cy, deg)`, `cad.scaleEnt(ids, cx, cy, s)`
- `cad.arrayLinear(ids, count, dx, dy)`, `cad.arrayGrid(ids, cols, rows, dx, dy)`, `cad.arrayPolar(ids, count, cx, cy, totalDeg?)`

### 5. Блоки, аннотации, размеры и таблицы
- `cad.blockDef(name, fn)`, `cad.insert(name, x, y, {scale?, rotation?, attributes?, layer?})`, `cad.symbol(name, x, y, opts?)`, `cad.listBlocks()`, `cad.blockEntities(name)`, `cad.editBlock`, `cad.cloneBlock`, `cad.explode`
- `cad.text(x, y, str, h?, opts?)`, `cad.mtext(x, y, str, width?, h?, opts?)`, `cad.dim(x1, y1, x2, y2, offset?, opts?)`, `cad.dimAligned`, `cad.dimRadius(cx, cy, r, angleDeg?)`, `cad.dimDiameter(cx, cy, d, angleDeg?)`, `cad.dimChain(pts, offset?)`
- `cad.leader(targetX, targetY, landingX, landingY, text)`, `cad.levelMark(x, y, elevText)`, `cad.axisBubble(x, y, label)`, `cad.addPaperTable(title, headers, rows, colWidths?, dock?)`, `cad.bounds()`, `cad.autoDimensions(opts?)`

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
cad.dimDiameter(0, 0, 160, 35);
cad.dimDiameter(0, 0, 56, -35);
cad.addPaperTable("Данные фланца", ["Параметр", "Значение"], [["D нар.", "160 мм"], ["Отв.", "56 мм"], ["PCD", "116 мм (6x d14)"]]);
```

### Пример 2: Контур помещения/кожуха со штриховкой и размерами
```js
cad.layer("WALLS", {color: 7, lineweight: 0.5});
cad.layer("HATCH", {color: 8, lineweight: 0.15});
cad.layer("DIM", {color: 3, lineweight: 0.18});
let w = 6000, h = 4000, t = 250;
cad.setLayer("WALLS");
let extWall = cad.polySubtract(cad.rectPoly(0, 0, w, h), cad.rectPoly(t, t, w - 2*t, h - 2*t));
cad.polygon(extWall.outers[0]);
cad.polygon(extWall.holes[0]);
cad.setLayer("HATCH");
cad.hatchWithHoles(cad.rectPoly(0, 0, w, h), [cad.rectPoly(t, t, w - 2*t, h - 2*t)], "ANSI31", 15, 45);
cad.setLayer("WALLS");
cad.doubleLine([[0, h/2], [w, h/2]], 120);
cad.setLayer("DIM");
cad.dim(0, 0, w, 0, -500);
cad.dim(0, 0, 0, h, -500);
cad.text(w/2, h/4, "Зона A", 200);
```
### 7. Самопроверка Волны 4 и штриховка разрезов
- Передавай `auto_zoom_issues: true` в `build_dwg_drawing` / `modify_dwg_geometry`, чтобы получать кропы проблемных зон листа.
- Для разрезов ЕСКД/ISO сочетай `cad.hatchWithHoles(outer, holes, "ANSI31", 15, 45)` и `cad.centerline(...)` на слое `CENTER` / `IR_Осевые`.)COOKBOOK";

const char *kCookbookDwgEditEn = R"COOKBOOK(## Cookbook: `dwg_edit` (Existing DWG / DXF & PDF-to-CAD Surgical Edits)
1. **Inspect first:** call `inspect_dwg(file_path)` (`mode="block_catalog"` for symbol inventories) and `audit_dwg(file_path, deep=true, auto_zoom_issues=true)`. On dense drawings, query local fragments via `query_dwg_spatial` (`bbox` or `center`+`radius`).
2. **Vector PDF -> Editable DXF/DWG (Wave-4):** when only a vector PDF drawing is available, extract real-scale CAD geometry with `inspect_pdf_booklet(file_path="sheet.pdf", export_dxf_path="sheet.dxf", export_page=1, drawing_scale="1:100", dxf_layer_mode="color")`, then inspect/edit the resulting `.dxf` with `modify_dwg_geometry` or `audit_dwg`.
3. **Targeted edits (`modify_dwg_geometry`):** pass `file_path`, `output_path`, `operations[]` (using `handles`/`bbox` from `quality_report.top_issues[]`) and optional `auto_zoom_issues=true`. Supported ops: `move`, `copy`, `rotate`, `scale`, `mirror`, `stretch`, `offset`, `trim`, `extend`, `fillet`, `chamfer`, `join`, `pedit_join`, `explode`, `burst`, `align`, `delete`, `replace_text`, `add_entity`. Use `edit_dwg_attributes` for title-block/block attributes.
4. **Layer states (`.las`) & CAD utilities (`cad_utilities` group):**
   - `manage_dwg_layer_state` (`export` / `inspect` / `apply` / `save_to_dwg`; supports XRef layers `XrefName|LayerName` & UTF-8 BOM).
   - `manage_dwg_plot_style` (`.ctb`/`.stb` inspect/export; pass `plot_style_path` to `publish_dwg_album` / `audit_dwg`).
   - `manage_dwg_tables` (multi-pass PURGE; `upsert_style` / `delete_style` / `list` for `linetype`, `text_style`, `dim_style`, `layout`).
   - `extract_dwg_data` (CSV/JSON BOQ & entity tables with `fields[]`, `attr:<TAG>`, `group_by[]`).
   - `wblock_export_dwg`, `package_dwg_etransmit` (recursive XRef/raster ZIP + SHA-256 manifest), `inspect_cad_pattern` (`.lin`/`.pat`).
5. **External fallback:** `run_autocad_script` runs inline `script_content`/`lisp_content` on an isolated copy only when `autocad_console_available == true` (placeholders: `{{INPUT_DWG}}`, `{{OUTPUT_DWG}}`, `{{OUTPUT_FILE}}`, `{{WORK_DIR}}`, `{{LISP_FILE}}`).
6. **Verify & publish:** cap refinement at 2 targeted edits; compare versions with `compare_document_versions`; publish with `publish_dwg_album(output_mode="per_layout"|"both")`.)COOKBOOK";

const char *kCookbookDwgEditRu = R"COOKBOOK(## Справочник: `dwg_edit` (правка DWG / DXF и доработка чертежей из PDF)
1. **Сначала инспекция:** `inspect_dwg(file_path)` (`mode="block_catalog"` для каталога блоков) и `audit_dwg(file_path, deep=true, auto_zoom_issues=true)`. На плотных чертежах запрашивай фрагмент через `query_dwg_spatial` (`bbox` или `center`+`radius`).
2. **Векторный PDF -> редактируемый DXF/DWG (Волна 4):** если на входе только векторный PDF без исходника DWG, извлеки геометрию в реальном масштабе через `inspect_pdf_booklet(file_path="sheet.pdf", export_dxf_path="sheet.dxf", export_page=1, drawing_scale="1:100", dxf_layer_mode="color")`, затем доработай `.dxf` через `modify_dwg_geometry` и проверь через `audit_dwg`.
3. **Точечные правки (`modify_dwg_geometry`):** передавай `file_path`, `output_path`, `operations[]` (по `handles`/`bbox` из `quality_report.top_issues[]`) и при необходимости `auto_zoom_issues=true`. Операции: `move`, `copy`, `rotate`, `scale`, `mirror`, `stretch`, `offset`, `trim`, `extend`, `fillet`, `chamfer`, `join`, `pedit_join`, `explode`, `burst`, `align`, `delete`, `replace_text`, `add_entity`. Для атрибутов штампа и блоков используй `edit_dwg_attributes`.
4. **Состояния слоёв (`.las`) и утилиты (`cad_utilities`):**
   - `manage_dwg_layer_state` (`export` / `inspect` / `apply` / `save_to_dwg`; слои XRef `XrefName|LayerName` и UTF-8 BOM).
   - `manage_dwg_plot_style` (`.ctb`/`.stb`; передавай `plot_style_path` в `publish_dwg_album` / `audit_dwg`).
   - `manage_dwg_tables` (многопроходный PURGE; `upsert_style` / `delete_style` / `list` для `linetype`, `text_style`, `dim_style`, `layout`).
   - `extract_dwg_data` (выгрузка ведомостей в CSV/JSON: `fields[]`, `attr:<TAG>`, `group_by[]`).
   - `wblock_export_dwg`, `package_dwg_etransmit` (ZIP с XRef/растрами и SHA-256 манифестом), `inspect_cad_pattern` (`.lin`/`.pat`).
5. **Внешний резерв:** для печати PDF через консоль AutoCAD вызывай `publish_dwg_album(plot_id=..., use_autocad_plot=true)` (автоподхват шрифтов/PC3/CTB); для произвольных сценариев — `run_autocad_script` с `plot_id` или `file_path` и `script_content`/`lisp_content` (только при `autocad_console_available == true`, плейсхолдеры `{{INPUT_DWG}}`, `{{OUTPUT_DWG}}`, `{{OUTPUT_FILE}}`, `{{WORK_DIR}}`, `{{SUPPORT_DIR}}`, `{{LISP_FILE}}`).
6. **Проверка и выпуск:** не более 2 точечных правок; сравнение версий — `compare_document_versions`; выпуск — `publish_dwg_album(output_mode="per_layout"|"both")`.)COOKBOOK";

const char *kCookbookTwin3dEn = R"COOKBOOK(## Cookbook: `twin_3d` (Project Twin, OpenBIM IFC4, Native STEP AP214 & ESKD/ISO 3D CAD)
- **Single Source of Truth:** NEVER author 2D DWG and 3D models separately.
  - Multi-floor / multi-discipline facilities & brownfield plans -> `project_twin.json`.
  - Mechanical assemblies & custom 3D parts -> `build_cad_3d`.
- **1-Call Mechanical Assembly + STEP AP214 + ESKD/ISO Section DWG (Wave-4):**
  ```json
  {"mode":"build_parametric","name":"flange_assy","material":"Steel_45",
   "parts":[{"name":"base","type":"cylinder","radius":80,"height":20},
            {"name":"hub","type":"cylinder","radius":45,"height":35}],
   "mates":[{"type":"coaxial","target":"base","part":"hub","axis":"axis_z"},
            {"type":"coincident","target":"base","target_face":"top","part":"hub","part_face":"bottom"}],
   "export_step":true,"export_dwg":true,"dwg_views":["front","top","right","section"],
   "section_axis":"y","section_cut_m":0,"title_block_form":1}
  ```
  - Runs natively in C++20 (`AiMaterialCatalog` mass/CoM/inertia written to GOST 2.104 Form 1 or ISO 7200 stamp; native ISO 10303-21 STEP AP214 + IFC4 + STL/OBJ + 2D DWG with `ANSI31` section hatching around holes & `IR_Осевые` centerlines).
  - Also supports `mode="capabilities"` and `mode="execute_script"` (Python B-Rep when FreeCAD/CadQuery is installed).
- **Greenfield Twin + Hip Roofs & MEP IFC4 (Wave-4):**
  1. Call `save_project_twin(get_schema=true)` if needed. Supports `aec_building_v1` (walls, openings, gable/hip roofs, MEP `systems`/`segments` -> `IfcFlowSegment`/`IfcFlowTerminal` + `Qto_*`) and `mech_assembly_v1`.
  2. Save & validate via `save_project_twin`, then call **`build_project_package_from_twin`** once (levels × disciplines DWGs, elevations/sections, IFC4, PDF, `IN_SYNC`).
  3. Granular cascades: `build_dwg_from_twin`, `propagate_project_changes`, `publish_dwg_album`.
- **Brownfield DWG Reverse-Engineering (Wave-4):**
  - Call `extract_twin_from_dwg(file_path, output_path="00_Brief/project_twin.json")` — detects double-line walls (80..650 mm), door/window blocks, rooms, or mechanical assemblies (`domain="mech_assembly_v1"`).
- **Native IFC4 Geometry & Audit:**
  - Supported natively: `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM` (`IFCCOLOURRGB`).
  - NOT supported natively: `IFCBOOLEANRESULT` / `IFCBOOLEANCLIPPINGRESULT` (use `build_cad_3d` or `IFCTRIANGULATEDFACESET`).
  - Model audit, BOQ & 3D clash detection: `audit_ifc_model`; cross-revision diff: `compare_document_versions`.)COOKBOOK";

const char *kCookbookTwin3dRu = R"COOKBOOK(## Справочник: `twin_3d` (Project Twin, OpenBIM IFC4, нативный STEP AP214 и 3D CAD ЕСКД/ISO)
- **Единый источник истины:** НЕ создавай 2D DWG и 3D-модель раздельно вручную.
  - Здания, многоэтажные комплекты и существующие планы -> `project_twin.json`.
  - Машиностроительные узлы и 3D-детали -> `build_cad_3d`.
- **Сборка 3D + STEP AP214 + чертёж с разрезом за 1 вызов (Волна 4):**
  ```json
  {"mode":"build_parametric","name":"flange_assy","material":"Steel_45",
   "parts":[{"name":"base","type":"cylinder","radius":80,"height":20},
            {"name":"hub","type":"cylinder","radius":45,"height":35}],
   "mates":[{"type":"coaxial","target":"base","part":"hub","axis":"axis_z"},
            {"type":"coincident","target":"base","target_face":"top","part":"hub","part_face":"bottom"}],
   "export_step":true,"export_dwg":true,"dwg_views":["front","top","right","section"],
   "section_axis":"y","section_cut_m":0,"title_block_form":1}
  ```
  - Работает нативно в C++20 без FreeCAD: считает массу/ЦМ/моменты инерции по `AiMaterialCatalog`, пишет массу в штамп ГОСТ 2.104 Форма 1 или ISO 7200, экспортирует STEP AP214 + IFC4 + STL/OBJ + 2D DWG с разрезом (штриховка `ANSI31` с обходом отверстий и осевые `IR_Осевые`).
  - Также доступны `mode="capabilities"` и `mode="execute_script"` (при наличии внешнего B-Rep ядра).
- **Выпуск комплекта из Twin + вальмовые крыши и MEP IFC4 (Волна 4):**
  1. При необходимости запроси схему: `save_project_twin(get_schema=true)`. Поддерживаются `aec_building_v1` (стены, проёмы, двускатные/вальмовые крыши, трассы MEP `IfcFlowSegment`/`IfcFlowTerminal` и `Qto_*`) и `mech_assembly_v1`.
  2. Сохрани и провалидируй через `save_project_twin`, затем вызови **`build_project_package_from_twin`** один раз (DWG по этажам × разделам, разрезы/фасады, IFC4, PDF, `IN_SYNC`).
  3. Локальные обновления: `build_dwg_from_twin`, `propagate_project_changes`, `publish_dwg_album`.
- **Обратный инжиниринг DWG (Волна 4):**
  - `extract_twin_from_dwg(file_path, output_path="00_Brief/project_twin.json")` — распознаёт двухлинейные стены (80..650 мм), блоки дверей/окон, помещения или машиностроительные сборки (`domain="mech_assembly_v1"`).
- **Нативная геометрия IFC4 и аудит:**
  - Поддерживаются: `IFCEXTRUDEDAREASOLID`, `IFCTRIANGULATEDFACESET`, `IFCPOLYGONALFACESET`, `IFCFACETEDBREP`, `IFCMAPPEDITEM`, `IFCSTYLEDITEM` (`IFCCOLOURRGB`).
  - НЕ поддерживаются нативно: `IFCBOOLEANRESULT` / `IFCBOOLEANCLIPPINGRESULT` (используй `build_cad_3d` или `IFCTRIANGULATEDFACESET`).
  - Аудит, ведомости и 3D-коллизии: `audit_ifc_model`; сравнение версий: `compare_document_versions`.)COOKBOOK";

const char *kCookbookOfficeDocsEn = R"COOKBOOK(## Cookbook: `office_docs` (Word, Excel, Vector PDF->DXF & Redline-Diff)
- **Reading & 2D PDF Tables (Wave-4):** `read_document_content(file_path)` paginates via `offset_chars`/`max_chars` (text/Word/Excel) or 1-based `start_page`/`max_pages` (PDF/TIFF). Pass `extract_tables=true` on PDFs to extract 2D specification tables (preserving empty cells) and GOST/ISO/ASME title blocks.
- **Vector PDF Drawing -> Editable DXF (Wave-4):**
  `inspect_pdf_booklet(file_path="sheet.pdf", export_dxf_path="sheet.dxf", export_page=1, drawing_scale="1:100", dxf_layer_mode="color")` -> real-world mm CAD geometry ready for `modify_dwg_geometry` / `audit_dwg`.
- **PDF Revision Redline-Diff (Wave-4):**
  `inspect_pdf_booklet(file_path="Rev2.pdf", compare_with_path="Rev1.pdf", output_diff_pdf="redline.pdf", include_diff_images=true)` -> aligns inserted/reordered sheets automatically, highlights added/deleted regions on a Redline PDF, and reports changed table cells & dimensions.
- **3-Way Cross-Document Reconciliation (`PDF <-> Excel <-> DWG`):**
  `audit_project_consistency(files=[...], report_docx_path=...)` reconciles PDF specification tables, Excel BOQs, DWG blocks/tables, and normative references; use `compare_document_versions` for pairwise document diffs.
- **Volume Release & Booklet Assembly (Wave-4):**
  `publish_dwg_album` and `assemble_expertise_booklet` support automatic title pages, table of contents, running page numbers, and `standards_profile` (`RU_GOST`/`ISO_5457`/`ASME_Y14`/`UNIVERSAL`).
- **Word (`.docx`):** inspect with `inspect_word_structure(include_formatting=true)`; build with `build_gost_docx` (`include_gost_frame=false` for universal docs or `true` for framed docs); edit in place with `edit_word_document` (`replacements`, `edit_table_cells`, formatting, headers/footers, comments).
- **Excel (`.xlsx`):** inspect with `inspect_excel_structure`, check formulas with `audit_excel_formulas`, create multi-sheet workbooks with `build_excel_pro`, edit cells/rows with `edit_excel_document` (formulas recalculated with cached `<v>`, preserving tables, validations & charts).)COOKBOOK";

const char *kCookbookOfficeDocsRu = R"COOKBOOK(## Справочник: `office_docs` (Word, Excel, PDF->DXF и Redline-сравнение PDF)
- **Чтение и 2D-таблицы PDF (Волна 4):** `read_document_content(file_path)` читает частями через `offset_chars`/`max_chars` (текст/Word/Excel) или 1-based `start_page`/`max_pages` (PDF/TIFF). Для PDF передавай `extract_tables=true` — извлекаются 2D-таблицы спецификаций (с сохранением пустых ячеек) и основные надписи ГОСТ/ISO/ASME.
- **Векторный PDF-чертёж -> DXF в реальном масштабе (Волна 4):**
  `inspect_pdf_booklet(file_path="sheet.pdf", export_dxf_path="sheet.dxf", export_page=1, drawing_scale="1:100", dxf_layer_mode="color")` -> готовый `.dxf` для доработки в `modify_dwg_geometry` и проверки в `audit_dwg`.
- **Визуальный Redline-Diff двух ревизий PDF (Волна 4):**
  `inspect_pdf_booklet(file_path="Rev2.pdf", compare_with_path="Rev1.pdf", output_diff_pdf="redline.pdf", include_diff_images=true)` -> автоматически сопоставляет вставленные/смещённые листы, строит Redline-PDF с подсветкой и отчёт изменённых таблиц и размеров.
- **Трёхсторонняя сверка `PDF <-> Excel <-> DWG`:**
  `audit_project_consistency(files=[...], report_docx_path=...)` сверяет спецификации PDF, ВОР Excel, блоки/таблицы DWG и ссылки на нормы; для попарного сравнения версий — `compare_document_versions`.
- **Выпуск томов с титулом и содержанием (Волна 4):**
  `publish_dwg_album` и `assemble_expertise_booklet` поддерживают авто-титул, содержание, сквозную нумерацию страниц и `standards_profile` (`RU_GOST`/`ISO_5457`/`ASME_Y14`/`UNIVERSAL`).
- **Word (`.docx`):** инспекция `inspect_word_structure(include_formatting=true)`; создание `build_gost_docx` (`include_gost_frame=false` или `true`); точечная правка `edit_word_document` (`replacements`, `edit_table_cells`, форматирование, колонтитулы, комментарии).
- **Excel (`.xlsx`):** инспекция `inspect_excel_structure`, аудит формул `audit_excel_formulas`, создание `build_excel_pro`, правка `edit_excel_document` (пересчёт кэша `<v>` с сохранением умных таблиц, валидаций и диаграмм).)COOKBOOK";

const char *kCookbookEngineeringCalcsEn = R"COOKBOOK(## Cookbook: `engineering_calcs` (Deterministic Calculations, Mass Properties & Standards)
- **Always compute numerically — never estimate in prose:** call `engineering_calc` with `mode="notebook"` (multi-line scripts, vectors/matrices, `solve_linear(A, b)`, `solve_root(fn(x)=>..., a, b)`, SI dimensional algebra like `12.5_kN * 4200_mm` and `.to("kN*m")`) or `mode="registry"` (built-in engineering formulas) before writing loads, sizing, flow, electrical, or structural numbers into drawings or reports.
- **3D mass, CoM & inertia (Wave-4):** specify `material` (e.g. `"Steel_45"`, `"Aluminum_6061"`, `"Concrete_B25"`) in `build_cad_3d(mode="build_parametric")` to compute deterministic mass/CoM/inertia via `AiMaterialCatalog` and stamp mass into GOST/ISO title blocks automatically.
- **Read `warnings`, `limit_violations` and refusals:** a refusal means there is no verified number: fix the named input or tell the user what is missing, never substitute your own estimate. Pass every warning (assumed cos φ, source impedance, density, unread cells or unknown parameters) on to the user.
- **Electrical profile:** `mode="registry"` and feeder tables on drawings default to 400/230 V (`gost_29322_2014`), `mode="formula"` to 380/220 V (`pue_legacy_380`); set `calc_profile` (or `U_v`) explicitly when the project voltage is known. Give `phase` for single-phase groups, otherwise they are assumed to be spread evenly.
- **Notebook specifics:** `solve_root` needs an interval whose ends differ in sign; use `ln`, `log10` or `log(x, base)` (one-argument `log` is refused); convert temperatures with `kelvin(t)`/`celsius(T)`; `round/ceil/floor` of a dimensioned value takes a unit, e.g. `ceil(L, "mm")`.
- **Units discipline (SI):** explicitly verify input units (`mm` vs `m`, `W` vs `kW`, `N` vs `kN`, `Pa` vs `MPa`, `A`, `V`, `deg` vs `rad`) and state output units in tables and reports.
- **Standards verification:** use `audit_project_consistency` to verify cited standards across project files; when searching externally via `web_search`, send only anonymized standard codes and public equipment specs (strict NDA).
- **Traceability:** record assumptions, formulas, inputs, and safety factors so Excel formulas (`build_excel_pro`) and Word calculation notes (`build_gost_docx`) match verified tool outputs.)COOKBOOK";

const char *kCookbookEngineeringCalcsRu = R"COOKBOOK(## Справочник: `engineering_calcs` (детерминированные расчёты, массы и нормы)
- **Всегда считай инструментом, не в уме:** вызывай `engineering_calc` в режиме `mode="notebook"` (многострочные скрипты, матрицы, `solve_linear(A, b)`, `solve_root(fn(x)=>..., a, b)`, алгебра размерностей СИ вида `12.5_kN * 4200_mm` и `.to("kN*m")`) или `mode="registry"` (встроенный реестр формул) до записи нагрузок, сечений, расходов, электрических или прочностных величин в чертежи и отчёты.
- **Масса, ЦМ и моменты инерции 3D (Волна 4):** задавай `material` (например `"Steel_45"`, `"Aluminum_6061"`, `"Concrete_B25"`) в `build_cad_3d(mode="build_parametric")` — масса/ЦМ/инерция вычисляются по `AiMaterialCatalog` и автоматически записываются в штамп ГОСТ/ISO.
- **Читай `warnings`, `limit_violations` и отказы:** отказ означает, что проверенного числа нет: исправь названный вход или скажи пользователю, чего не хватает, не подставляй свою оценку. Все предупреждения (принятый cos φ, сопротивление источника, плотность, непрочитанные ячейки, неизвестные параметры) передавай пользователю.
- **Профиль напряжения:** `mode="registry"` и таблицы фидеров на чертежах по умолчанию считают при 400/230 В (`gost_29322_2014`), `mode="formula"` — при 380/220 В (`pue_legacy_380`); если напряжение проекта известно, задавай `calc_profile` (или `U_v`) явно. Для однофазных групп указывай `phase`, иначе принимается равномерное распределение по фазам.
- **Особенности блокнота:** `solve_root` требует интервал, на концах которого знаки функции разные; используй `ln`, `log10` или `log(x, base)` (`log` с одним аргументом отклоняется); температуру переводи через `kelvin(t)`/`celsius(T)`; `round/ceil/floor` размерной величины требует единицу: `ceil(L, "mm")`.
- **Дисциплина единиц СИ:** явно проверяй входные единицы (`мм` и `м`, `Вт` и `кВт`, `Н` и `кН`, `Па` и `МПа`, `А`, `В`, `град` и `рад`) и указывай единицы измерения в таблицах и пояснениях.
- **Проверка норм:** используй `audit_project_consistency` для сверки ссылок на стандарты; при внешнем поиске `web_search` передавай только обезличенные шифры норм и серийные марки оборудования (NDA).
- **Воспроизводимость:** фиксируй допущения, формулы и коэффициенты запаса, чтобы формулы Excel (`build_excel_pro`) и расчётная записка Word (`build_gost_docx`) совпадали с выводом расчёта.)COOKBOOK";

const char *kCookbookMcpWorkspaceEn = R"COOKBOOK(## Cookbook: `mcp_workspace` (Workspace Boundaries, Subagent Delegation & Parameter Conventions)
- **Workspace discovery & memory:** call `list_attached_folder` or `search_workspace_files` to discover allowed paths before reading/editing; persist project facts with `manage_project_knowledge`; use `write_workspace_file` for auxiliary text/binary files strictly inside attached workspace folders.
- **Subagent delegation (Wave-4):** use `delegate_engineering_task(title=..., task=..., allow_writes=false|true, tool_groups=[...])` to isolate multi-step sub-tasks (e.g. independent calculation, PDF redline audit, or discipline drawing) with bounded tool access and a concise verified summary.
- **Execution modes & File Boundary Policy:** in `PlanStaging`, all writing calls — including `inspect_pdf_booklet` with `export_dxf_path`/`output_diff_pdf` — draft inside a sandbox overlay and never touch originals until approved; in `Autonomous`, validated writes commit inside the attached folder.
- **Progressive tool groups:** activate specialized groups on demand with `request_tool_group(groups=[...])`. Canonical group IDs: `word`, `excel`, `dwg_analysis`, `dwg_edit` (`dwg_editing`), `cad_utilities`, `bim`, `expertise_pdf`, `scheduler`, `local_folders`. Loaded tools stay active for the rest of the session.
- **Universal parameter normalization:**
  - `output_path` works across writing tools (aliased to `output_dwg`, `output_pdf`, `output_xlsx`, `output_zip_path`, and `export_dxf_path`/`output_diff_pdf` in `inspect_pdf_booklet`).
  - `scale` accepts ratio strings (`"1:100"`, `"2:1"`, `"1/25"`) or numeric denominators (`100`, `0.5`).
  - `standards_profile` / `standard_profile` canonicalizes `RU_GOST`, `ISO_5457`, `ASME_Y14`, `UNIVERSAL`.
  - `files[]` accepts either plain path strings or objects `{file_path}`.)COOKBOOK";

const char *kCookbookMcpWorkspaceRu = R"COOKBOOK(## Справочник: `mcp_workspace` (границы папки, делегирование субагентам и соглашения параметров)
- **Обзор, поиск и память проекта:** используй `list_attached_folder` или `search_workspace_files` для поиска путей до чтения/правок; фиксируй ключевые решения в `manage_project_knowledge`; для вспомогательных текстовых и бинарных файлов — `write_workspace_file` строго внутри прикреплённой папки.
- **Делегирование подзадач (Волна 4):** используй `delegate_engineering_task(title=..., task=..., allow_writes=false|true, tool_groups=[...])` для изолированных многошаговых подзадач (отдельный расчёт, аудит ревизии PDF, выпуск раздела) с ограниченным набором групп инструментов.
- **Режимы выполнения и границы файлов:** в `PlanStaging` все пишущие вызовы — включая `inspect_pdf_booklet` с `export_dxf_path`/`output_diff_pdf` — пишутся в песочницу оверлея до подтверждения; в `Autonomous` проверенные файлы сохраняются строго внутри прикреплённой папки.
- **Прогрессивные группы инструментов:** подключай нужные группы через `request_tool_group(groups=[...])`. Канонические ID: `word`, `excel`, `dwg_analysis`, `dwg_edit` (`dwg_editing`), `cad_utilities`, `bim`, `expertise_pdf`, `scheduler`, `local_folders`. Подключённые инструменты остаются активными до конца сессии.
- **Универсальная нормализация параметров:**
  - `output_path` принимается пишущими инструментами (алиасится к `output_dwg`, `output_pdf`, `output_xlsx`, `output_zip_path`, а в `inspect_pdf_booklet` — к `export_dxf_path` для `.dxf` и `output_diff_pdf` для `.pdf`).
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
            "- Чертежи и оформление: листы ГОСТ 2.301 (`A4–A0` и кратные), поля 20/5/5/5 мм, основные надписи Форм 3/4/5/6, масштабы ГОСТ 2.302, засечки/оси СПДС, ГОСТ-макросы (`spds_grid`, `plan_elements`, `equipment_view`, `schematic`, `schematic_graph`, `profile`, `road_corridor`, `steel_truss`, `axonometric`, `reinforcement`, `detail_assembly`, `general_data`, `tables`) и проверка актуальности ГОСТ/СП/СНиП/ПУЭ.\n"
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
