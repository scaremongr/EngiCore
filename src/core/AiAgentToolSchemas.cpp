#include "AiAgentService.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace {

QJsonObject makeToolDef(const QString &name,
                        const QString &description,
                        bool readOnly,
                        const QString &category,
                        const QJsonObject &properties,
                        const QStringList &required = {})
{
    QJsonObject schema;
    schema.insert("type", "object");
    schema.insert("properties", properties);
    if (!required.isEmpty()) {
        QJsonArray reqArr;
        for (const QString &r : required) {
            reqArr.append(r);
        }
        schema.insert("required", reqArr);
    }

    QJsonObject def;
    def.insert("name", name);
    def.insert("description", description);
    def.insert("readOnly", readOnly);
    def.insert("category", category);
    def.insert("inputSchema", schema);
    return def;
}

QJsonObject propString(const QString &desc)
{
    return QJsonObject{{"type", "string"}, {"description", desc}};
}

QJsonObject propInt(const QString &desc)
{
    return QJsonObject{{"type", "integer"}, {"description", desc}};
}

QJsonObject propNumber(const QString &desc)
{
    return QJsonObject{{"type", "number"}, {"description", desc}};
}

QJsonObject propBool(const QString &desc)
{
    return QJsonObject{{"type", "boolean"}, {"description", desc}};
}

QJsonObject propObject(const QString &desc)
{
    return QJsonObject{{"type", "object"}, {"additionalProperties", true}, {"description", desc}};
}

QJsonObject itemStr() { return QJsonObject{{"type", "string"}}; }
QJsonObject itemInt() { return QJsonObject{{"type", "integer"}}; }
QJsonObject itemNum() { return QJsonObject{{"type", "number"}}; }
QJsonObject itemBool() { return QJsonObject{{"type", "boolean"}}; }
QJsonObject itemObj() { return QJsonObject{{"type", "object"}, {"additionalProperties", true}}; }
QJsonObject itemArrStr() { return QJsonObject{{"type", "array"}, {"items", itemStr()}}; }
QJsonObject itemArrInt() { return QJsonObject{{"type", "array"}, {"items", itemInt()}}; }
QJsonObject itemArrNum() { return QJsonObject{{"type", "array"}, {"items", itemNum()}}; }
QJsonObject itemArrObj() { return QJsonObject{{"type", "array"}, {"items", itemObj()}}; }
QJsonObject itemArr2DStr() { return QJsonObject{{"type", "array"}, {"items", itemArrStr()}}; }
QJsonObject itemArr2DNum() { return QJsonObject{{"type", "array"}, {"items", itemArrNum()}}; }

// Object item schema for array-of-objects parameters: declares explicit properties AND keeps
// additionalProperties:true so strict JSON-schema gateways (OpenRouter/DeepSeek/OpenAI/Gemini)
// never strip array-of-objects arguments while still allowing optional extension keys.
QJsonObject propObjectItems(const QJsonObject &properties)
{
    return QJsonObject{
        {"type", "object"},
        {"properties", properties},
        {"additionalProperties", true}
    };
}

// Accepts either plain string paths or structured objects in strict JSON-Schema gateways.
QJsonObject propStringOrObjectItems(const QJsonObject &objProperties)
{
    return QJsonObject{
        {"anyOf", QJsonArray{
            itemStr(),
            propObjectItems(objProperties)
        }}
    };
}

QJsonObject wordCommentItemSchema()
{
    return propObjectItems(QJsonObject{
        {"element_index", itemInt()}, {"paragraph_match", itemStr()},
        {"table_index", itemInt()}, {"row", itemInt()}, {"col", itemInt()},
        {"text", itemStr()}
    });
}

QJsonObject wordTableCellSchema()
{
    return QJsonObject{
        {"anyOf", QJsonArray{
            itemStr(),
            itemNum(),
            propObjectItems(QJsonObject{
                {"text", itemStr()},
                {"runs", itemArrObj()},
                {"colspan", itemInt()},
                {"col_span", itemInt()},
                {"rowspan", itemInt()},
                {"row_span", itemInt()},
                {"bold", itemBool()},
                {"italic", itemBool()},
                {"align", itemStr()},
                {"fill", itemStr()},
                {"shading", itemStr()}
            })
        }}
    };
}

QJsonObject wordTableRowsSchema()
{
    return QJsonObject{
        {"type", "array"},
        {"items", QJsonObject{{"type", "array"}, {"items", wordTableCellSchema()}}}
    };
}

QJsonObject wordBlockItemSchema()
{
    return propObjectItems(QJsonObject{
        {"type", itemStr()}, {"text", itemStr()}, {"runs", itemArrObj()},
        {"level", itemInt()}, {"align", itemStr()},
        {"font_name", itemStr()}, {"bold", itemBool()}, {"italic", itemBool()},
        {"color", itemStr()}, {"highlight", itemStr()}, {"shading", itemStr()},
        {"font_size_pt", itemNum()}, {"indent_first_line", itemBool()},
        {"items", itemArrStr()}, {"caption", itemStr()},
        {"headers", itemArrStr()}, {"header_rows", wordTableRowsSchema()},
        {"rows", wordTableRowsSchema()}, {"col_widths_pct", itemArrNum()},
        {"header_fill", itemStr()}, {"file_path", itemStr()}, {"image_plot_id", itemInt()},
        {"width_mm", itemNum()}, {"max_level", itemInt()}
    });
}

QJsonObject wordPageItemSchema()
{
    return propObjectItems(QJsonObject{
        {"orientation", itemStr()}, {"paper_size", itemStr()},
        {"heading", itemStr()}, {"blocks", itemArrObj()},
        {"paragraphs", itemArrStr()}, {"table", itemObj()}, {"images", itemArrObj()}
    });
}

QJsonObject propArray(const QString &desc,
                      const QJsonObject &itemsSchema = QJsonObject{{"type", "string"}})
{
    QJsonObject obj{{"type", "array"}, {"description", desc}};
    if (!itemsSchema.isEmpty()) {
        QJsonObject items = itemsSchema;
        if (items.value("type").toString() == QLatin1String("object") &&
            !items.contains("properties") &&
            !items.contains("additionalProperties")) {
            items.insert("additionalProperties", true);
        }
        obj.insert("items", items);
    }
    return obj;
}

QJsonObject propStringArray(const QString &desc)
{
    return propArray(desc, QJsonObject{{"type", "string"}});
}

QJsonObject propEnum(const QString &desc, const QStringList &values)
{
    QJsonArray arr;
    for (const QString &v : values) {
        arr.append(v);
    }
    return QJsonObject{{"type", "string"}, {"description", desc}, {"enum", arr}};
}

} // namespace

QJsonArray AiAgentService::coreToolDefinitions()
{
    static const QJsonArray s_coreTools = []() {
        QJsonArray tools;

    tools.append(makeToolDef(
        "get_context",
        "Get current AI session context: application identity, temp directory, CAD/Office engine capabilities, and active host metadata.",
        true, "context", QJsonObject{
            {"schedule_action", propString("Optional local schedule op: list|create|update|delete|run_now.")},
            {"schedule_params", propObject("Optional schedule params (schedule_id, title, cron, run_at, delay_minutes, prompt, project_id, enabled).")}
        }));

    tools.append(makeToolDef(
        "get_domain_guide",
        "Get focused domain-neutral engineering cookbooks and API references on demand: cad_script (full cad.* JS API + runnable examples), dwg_edit (inspection & surgical DWG/DXF edits), twin_3d (Project Twin, OpenBIM IFC4 & build_cad_3d), office_docs (Word/Excel/PDF), engineering_calcs (deterministic SI calculations & norms), mcp_workspace (workspace boundaries, tool groups & parameter normalization), or all.",
        true, "context",
        QJsonObject{
            {"topic", propString("Optional topic: all (default), cad_script, dwg_edit, twin_3d (aliases: ifc, ifc4, 3d, bim, twin), office_docs (aliases: word, excel, pdf), engineering_calcs (aliases: calc, norms), mcp_workspace (aliases: workspace, mcp, groups).")}
        }));

    tools.append(makeToolDef(
        "read_document_content",
        "Download (if plot_id is given) and read text and tables of a Word (.docx, .doc, .rtf), Excel (.xlsx, .xls), PDF (text layer, 2D structured tables & title blocks when extract_tables=true or page_range/crop_rect is set, plus scanned PDFs via offline OCR + Vision), raster image scans (.png, .jpg, .tif), DWG, text document, or paged session spill (`spill_id`). `truncated` indicates the input was capped at max_chars/max_pages; paginate via `next_offset` (`offset_chars`) or `next_page` (`start_page`). For PDF Redline-Diff or vector PDF->DXF export use `inspect_pdf_booklet`.",
        true, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Host document/plot ID to download and read.")},
            {"file_path", propString("Optional local file path (if not using plot_id).")},
            {"spill_id", propString("Optional spill_id from a truncated session tool output to read a paged UTF-8 chunk (`offset_chars`, `max_chars`).")},
            {"offset_chars", propInt("Optional character offset for reading subsequent chunks when a large document or spilled output was truncated (default 0).")},
            {"max_chars", propInt("Maximum characters to extract in one call (default 24000, max 50000; requests above 50000 are capped at 50000 and set truncated=true).")},
            {"start_page", propInt("Optional 1-based starting page for multi-page PDF/TIFF documents (default 1).")},
            {"max_pages", propInt("Optional maximum pages to process in one call for PDF/TIFF documents (default 10 for scans).")},
            {"page_range", propString("Optional 1-based PDF page range, e.g. '1-3,5' (activates 2D structured PDF table & title-block extraction).")},
            {"extract_tables", propBool("For PDF files, extract 2D structured tables (`structured_tables`) and GOST/ISO/ASME title block fields (`title_block_fields`) via AiPdfDocumentReader (default false).")},
            {"crop_rect", propArray("Optional normalized PDF crop rectangle [x, y, width, height] in 0..1 (top-left origin), e.g. [0.55, 0.80, 0.45, 0.20] for a title block.")},
            {"rotation_degrees", propInt("Optional explicit PDF page rotation override: -1 (auto, default), 0, 90, 180, or 270.")},
            {"include_vision_for_scans", propBool("For scanned PDFs (or cropped PDF reads), also attach rendered images for direct visual inspection (default true).")},
            {"parse_remarks", propBool("Extract structured numbered expertise/customer remarks from a remarks PDF/DOCX/XLSX/TXT file (default false).")}
        }));

    tools.append(makeToolDef(
        "inspect_document_images",
        "Render pages of a PDF (scanned or vector/drawing PDFs with stamps, seals, signatures, tables, schemas) or open a raster image document (.png, .jpg, .tif, .bmp) as JPEG images for direct visual inspection (Vision) along with offline Windows OCR text.",
        true, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Host document/plot ID to inspect visually.")},
            {"file_path", propString("Optional local PDF/image file path (if not using plot_id).")},
            {"start_page", propInt("1-based starting page number (default 1).")},
            {"max_pages", propInt("Number of pages to render in this call (default 4, max 6).")},
            {"max_px", propInt("Maximum image dimension in pixels for Vision JPEG (default 1536, range 800..2048).")},
            {"run_ocr", propBool("Also run local Windows OCR on rendered pages (default true).")}
        }));

    tools.append(makeToolDef(
        "inspect_word_structure",
        "Inspect structural outline of a Word (.docx/.doc/.rtf) doc before editing: body elements, heading ranges, tables, default_font/size, optional formatting (`include_formatting=true`), DOCPROPERTY, SDT controls, comments, track changes.",
        true, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Host Word document ID (.docx / .doc / .rtf).")},
            {"file_path", propString("Optional local Word file path.")},
            {"max_elements", propInt("Max body elements to list (default 250, max 800).")},
            {"include_formatting", propBool("Include per-paragraph formatting summary (align, fonts, sizes, colors, highlights, b/i/u, shading).")}
        }));

    tools.append(makeToolDef(
        "edit_word_document",
        "Universal in-place OOXML editor for any Word (.docx/.doc/.rtf) doc preserving frames, headers/footers, section breaks, and styles. Supports text replacements / Track Changes, rich formatting (`format_text`, `format_paragraphs`, `format_table`, `page_setup`, `headers_footers`), merge-aware table edits (`edit_table_cells` with text/runs[]/style-only updates, insert/delete/replace rows/tables), section/block edits, DOCPROPERTY, comments, and PDF export.",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Source Host document ID (.docx / .doc / .rtf) to edit.")},
            {"file_path", propString("Optional local .docx / .doc / .rtf file path (if not using plot_id).")},
            {"default_font", propString("Default font for newly inserted blocks (auto-detected if omitted).")},
            {"default_font_size_pt", propNumber("Default font size (pt) for newly inserted blocks.")},
            {"replacements", propObject("Key-value map of exact old_text -> new_text replacements (works in body, tables, headers, footers/GOST stamps, footnotes/endnotes; preserves formatting and textboxes).")},
            {"format_text", propArray("Format text runs in-place (splits runs at match bounds): [{match?, regex?, occurrence?, element_index?, paragraph_match?, table_index?, row?, col?, scope?:'body'|'headers_footers'|'all', font_name?, font_size_pt?, bold?, italic?, underline?, strike?, color?, highlight?, shading?, vert_align?, clear_formatting?}].",
                                      itemObj())},
            {"format_paragraphs", propArray("Format paragraphs in-place: [{element_index?, paragraph_match?, table_index?, apply_all?, align?, style?, line_spacing?, space_before_pt?, space_after_pt?, indent_left_mm?, indent_right_mm?, indent_first_line_mm?, shading?, border?, keep_next?, page_break_before?, font_name?, font_size_pt?, bold?, italic?, color?, highlight?}].",
                                            itemObj())},
            {"format_table", propArray("Style existing table: [{table_index, borders?, border_style?, border_color?, border_size_pt?, header_fill?, header_text_color?, stripe_fill?, font_name?, font_size_pt?, color?, align?, cell_padding_mm?}].",
                                       itemObj())},
            {"page_setup", propObject("Page layout: {section_index?, paper_size?:'A4'|'A3'|'A5'|'Letter'|'Legal', orientation?, margins_mm?, columns?:1..3}.")},
            {"headers_footers", propObject("Default header/footer: {header_text?, header_align?, footer_text?, footer_align?, page_numbers?:bool, font_name?, font_size_pt?, color?}.")},
            {"track_changes", propBool("If true, applies `replacements` as real Word Track Changes (<w:del>/<w:ins>) instead of silent overwrite (default false).")},
            {"tracked_replacements", propObject("Optional separate map of old_text -> new_text to record strictly as Word Track Changes (<w:del>/<w:ins>).")},
            {"author", propString("Author name for Track Changes and Word Comments (default 'ИИ-Инженер').")},
            {"comments", propArray("Optional array of real Word margin comments (word/comments.xml): [{element_index?|paragraph_match?|(table_index,row,col), text, author?}].",
                                   wordCommentItemSchema())},
            {"edit_table_cells", propArray("Cell edits (text, runs[], and/or style-only): [{table_index, row, col, text?, runs?, fill?, color?, highlight?, bold?, italic?, underline?, font_name?, font_size_pt?, align?, v_align?}].",
                                           propObjectItems(QJsonObject{
                                               {"table_index", itemInt()}, {"row", itemInt()}, {"col", itemInt()},
                                               {"text", itemStr()}, {"runs", itemArrObj()},
                                               {"fill", itemStr()}, {"color", itemStr()}, {"bold", itemBool()}
                                           }))},
            {"insert_table_rows", propArray("PREFERRED for adding rows at any position (or end with before_row=-1): [{table_index, before_row, rows: [[...], ...]}].",
                                            propObjectItems(QJsonObject{{"table_index", itemInt()}, {"before_row", itemInt()}, {"rows", itemArr2DStr()}}))},
            {"delete_table_rows", propArray("Delete rows by 0-based indices: [{table_index, rows: [2, 4]}].",
                                            propObjectItems(QJsonObject{{"table_index", itemInt()}, {"rows", itemArrInt()}}))},
            {"insert_table_column", propArray("Insert a column into an existing table with grid validation: [{table_index, before_col?, width_mm?, cells?: [\"Header\", ...]}].",
                                              itemObj())},
            {"delete_table_column", propArray("Delete a column by 0-based index with grid validation: [{table_index, col_index}].",
                                              itemObj())},
            {"resize_table_columns", propArray("Resize table columns: [{table_index, widths_mm?: [20, 80, 40], widths_dxa?: [...]}].",
                                               itemObj())},
            {"merge_table_cells", propArray("Merge a rectangular cell range (gridSpan + vMerge): [{table_index, start_row, start_col, end_row, end_col}].",
                                            itemObj())},
            {"split_table_cell", propArray("Split a previously merged table cell: [{table_index, row, col}].",
                                           itemObj())},
            {"insert_image", propArray("Insert PNG/JPEG diagrams or drawings into an existing .docx: [{image_path, width_mm?, height_mm?, caption?, align?, position?: 'end'|'after_heading'|'before_heading'|'after_index'|'before_index', heading_match?, element_index?}].",
                                       itemObj())},
            {"replace_image", propArray("Replace an embedded image in an existing .docx: [{image_index?, rel_id?, image_path, width_mm?, height_mm?}].",
                                        itemObj())},
            {"insert_formulas", propArray("Insert native editable Word OMML equations (<m:oMath>) compiled from LaTeX/engineering expressions (\\frac, ^, _, \\sqrt, \\sum, Greek, \\le, \\ge, \\cdot): [{latex, display?: true, number?, prefix?, position?, heading_match?, element_index?}].",
                                          itemObj())},
            {"replace_table", propArray("Replace an existing table in-place: [{table_index, caption?, headers?, header_rows?, rows, col_widths_pct?}].",
                                        propObjectItems(QJsonObject{{"table_index", itemInt()}, {"headers", itemArrStr()}, {"rows", itemArr2DStr()}}))},
            {"replace_section", propArray("Replace content under a heading up to the next heading of same/higher level (preserves mid-doc landscape section breaks and host heading styles): [{heading_match, keep_heading?:true, new_heading?, blocks:[...]}].",
                                          propObjectItems(QJsonObject{{"heading_match", itemStr()}, {"blocks", itemArrObj()}}))},
            {"insert_blocks_at", propArray("Insert structured blocks anywhere in the document: [{position:'after_heading'|'before_heading'|'after_index'|'before_index', heading_match?, element_index?, blocks:[...]}].",
                                           propObjectItems(QJsonObject{{"position", itemStr()}, {"heading_match", itemStr()}, {"element_index", itemInt()}, {"blocks", itemArrObj()}}))},
            {"delete_elements", propObject("Delete body elements (preserving section breaks): {indices?:[3,4], heading_section?:'3.2', matching_text?:['...']}.")},
            {"doc_properties", propObject("Update Custom Document Properties (docProps/custom.xml DOCPROPERTY fields) and matching <w:sdt> Content Controls.")},
            {"replace_body_keep_frame", propBool("If true, clears the old body before <w:sectPr> and replaces it with `pages` / `blocks` while 100% preserving the document's GOST frame, headers, footers, and styles (default false).")},
            {"pages", propArray("For replace_body_keep_frame=true or appending full pages: array of page objects (auto-separated by page breaks). Supports inline **bold**, *italic*, ^{sup}, _{sub}.",
                                wordPageItemSchema())},
            {"blocks", propArray("For replace_body_keep_frame=true (or appending blocks): array of structured blocks (heading, paragraph, bullet_list, numbered_list, table, image, toc, page_break).",
                                 wordBlockItemSchema())},
            {"append_blocks", propArray("Append structured blocks at the end of the document before <w:sectPr> (do NOT duplicate content in both `blocks` and `append_blocks`).",
                                        wordBlockItemSchema())},
            {"append_paragraphs", propArray("Optional array of plain paragraph strings to append at the end of the document.")},
            {"append_table_rows", propArray("Legacy shorthand to append rows to table `table_index`; prefer `insert_table_rows` for multi-table or positional edits.",
                                            QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}})},
            {"table_index", propInt("Zero-based table index for append_table_rows only (default 0; matches inspect_word_structure).")},
            {"also_export_pdf", propBool("Also export a companion PDF via Word COM/LibreOffice with updated TOC & page fields (default false).")},
            {"preview_pages", propInt("When also_export_pdf=true, render first N PDF pages (0..4) as Vision images for visual self-check.")},
            {"output_path", propString("Optional local output .docx path.")},
            {"spec_json", propString("Optional fallback: JSON string with edit params (e.g. '{\"comments\":[...],\"edit_table_cells\":[...],\"replacements\":{...}}') if provider strips nested arrays.")},
            {"save_as_new_version", propBool("If true and plot_id is given, save edited file back to that document (staged for review in Plan Mode).")},
            {"create_new_version", propBool("When save_as_new_version=true: true (default) creates a native host NEW DOCUMENT VERSION (v1->v2 in place without duplicate); false updates the file inside current version.")},
            {"version_comment", propString("Optional version comment when save_as_new_version=true.")},
            {"target_project_id", propInt("Alternative to save_as_new_version: upload edited file as a brand-new document in this project.")},
            {"type_id", propInt("Document tree branch ID (id_type from list_document_tree_types) when uploading as a new document.")},
            {"tree_leaf_name", propString("Optional branch name/path in project tree when uploading as a new document.")},
            {"code", propString("Cipher/code when uploading as a new document.")},
            {"sheet", propString("Sheet number when uploading as a new document.")},
            {"stage", propString("Stage when uploading as a new document.")},
            {"section", propString("Section/complect when uploading as a new document.")},
            {"name_top", propString("Top title when uploading as a new document.")},
            {"name", propString("Main title when uploading as a new document.")}
        }));

    tools.append(makeToolDef(
        "review_word_document",
        "Norm-control & GIP review mode for Word (.docx, .doc, .rtf): attaches real Word margin comments (word/comments.xml) to specific paragraphs/headings/table cells AND/OR records proposed text edits as real Word Track Changes (<w:del>/<w:ins>) so the engineer can Accept/Reject every change in Word. Respects Plan Mode.",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Source Host Word document ID.")},
            {"file_path", propString("Optional local Word file path.")},
            {"author", propString("Reviewer author name (default 'ИИ-Инженер').")},
            {"action", propString("Optional action: 'review' (default) or 'inspect_review' (lists tracked revisions & threaded comments via AiWordReviewEngine).")},
            {"review_ops", propArray("Optional structured review operations [{kind: accept_revision|reject_revision|accept_all|reject_all|add_tracked_replacement|add_comment|reply_comment|set_thread_resolved|delete_comment, revision_id?, comment_id?, target_substring?, replacement_text?, comment_text?, resolved?, part_path?, block_path?}].")},
            {"comments", propArray("Array of review comments: [{element_index?|paragraph_match?|(table_index,row,col), text, author?}].",
                                   wordCommentItemSchema())},
            {"replacements", propObject("Optional map of old_text -> new_text recorded strictly as Word Track Changes (<w:del>/<w:ins>).")},
            {"also_export_pdf", propBool("Also export reviewed document with comments/markup to PDF (default false).")},
            {"preview_pages", propInt("When also_export_pdf=true, render first N pages (0..4) as Vision images.")},
            {"output_path", propString("Optional local output .docx path.")},
            {"spec_json", propString("Optional fallback: JSON string with review params (e.g. '{\"comments\":[{\"paragraph_match\":\"...\",\"text\":\"...\"}],\"replacements\":{...}}') if provider strips nested arrays.")},
            {"save_as_new_version", propBool("Upload reviewed file as new version (staged in Plan Mode).")},
            {"create_new_version", propBool("When save_as_new_version=true: true (default) creates a native new document version (v1->v2); false updates file in current version.")},
            {"version_comment", propString("Optional version comment when save_as_new_version=true.")},
            {"target_project_id", propInt("Alternative: upload reviewed file as new document in this project.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading as new document.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading as new document.")},
            {"code", propString("Cipher/code when uploading as new document.")},
            {"name_top", propString("Top title.")},
            {"name", propString("Main title.")}
        }));

    tools.append(makeToolDef(
        "convert_to_pdf",
        "Convert a Word (.docx, .doc, .rtf, .odt) or Excel (.xlsx, .xls, .ods) document (by plot_id or local file_path) to PDF via Microsoft Word/Excel COM (automatically updating Table of Contents, PAGE/NUMPAGES, and DOCPROPERTY fields!) with LibreOffice fallback. Optionally renders first pages as Vision previews (preview_pages=1..4) for visual layout verification and/or uploads the PDF into the connected host project (staged in Plan Mode).",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Optional Host document ID to download and convert to PDF.")},
            {"file_path", propString("Optional local Office file path (.docx/.doc/.rtf/.xlsx/.xls).")},
            {"output_path", propString("Optional local output .pdf path.")},
            {"preview_pages", propInt("Optional count (0..4) of rendered PDF pages to attach as Vision images for visual self-check.")},
            {"project_id", propInt("Optional Project ID to upload the generated PDF into the host project (staged in Plan Mode).")},
            {"code", propString("Cipher/code when uploading PDF.")},
            {"sheet", propString("Sheet number when uploading PDF.")},
            {"stage", propString("Stage when uploading PDF.")},
            {"section", propString("Section/complect when uploading PDF.")},
            {"name_top", propString("Top title when uploading PDF.")},
            {"name", propString("Main title when uploading PDF.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading PDF.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading PDF.")}
        }));

    tools.append(makeToolDef(
        "merge_word_documents",
        "Merge two or more Word (.docx, .doc, .rtf) documents (by plot_id or file_path) into a single .docx volume, preserving the first document's GOST frame/styles and cleanly remapping all embedded images and relationships without collisions. Optionally exports to PDF (also_export_pdf=true) and uploads into a project (staged in Plan Mode).",
        false, "cad_office",
        QJsonObject{
            {"sources", propArray("Ordered array of >=2 source Word docs: [{plot_id? | file_path?, page_break_before?: true}].",
                                  propObjectItems(QJsonObject{{"plot_id", itemInt()}, {"file_path", itemStr()}, {"page_break_before", itemBool()}}))},
            {"also_export_pdf", propBool("Also export the merged Word document to PDF (default false).")},
            {"preview_pages", propInt("When also_export_pdf=true, render first N pages (0..4) as Vision images.")},
            {"output_path", propString("Optional output .docx path.")},
            {"project_id", propInt("Optional Project ID to upload the merged .docx into the host project.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading.")},
            {"code", propString("Document cipher/code.")},
            {"stage", propString("Stage.")},
            {"section", propString("Section.")},
            {"name_top", propString("Top title.")},
            {"name", propString("Main document title.")}
        },
        {"sources"}));

    tools.append(makeToolDef(
        "edit_excel_document",
        "In-place OOXML editor for existing Excel (.xlsx, .xls) workbooks preserving all styles, formatting, merges, and formulas (auto-converting legacy .xls via Excel COM): supports targeted cell value/formula edits (`edit_cells`, e.g. 'Лист2!C14' or {sheet, cell, value/formula}), row insertion (`insert_rows`, auto-shifting subsequent rows/merges/formulas), row deletion (`delete_rows`), and single-pass text `replacements` (optionally scoped to a single `sheet`). Automatically invalidates calcChain & cached formula values with fullCalcOnLoad=1 so Excel recalculates cleanly on open.",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Source Host document ID (.xlsx / .xls) to edit.")},
            {"file_path", propString("Optional local .xlsx / .xls file path.")},
            {"sheet", propString("Optional default target sheet name or 0-based index (scopes `replacements` to this sheet only and serves as default for edit_cells/insert_rows/delete_rows).")},
            {"edit_cells", propArray("Targeted cell edits preserving cell styles: [{sheet?, cell:'B5'|'Лист2!C14' (or 1-based row/col), value?, formula?}]. Values starting with '=' or explicit `formula` are written as live Excel formulas. Number-like strings become numbers unless the cell holds text; `value_type` ('number' or 'text') decides explicitly, value null clears the cell.",
                                     propObjectItems(QJsonObject{{"sheet", itemStr()}, {"cell", itemStr()}, {"row", itemInt()}, {"col", itemInt()}, {"value", itemStr()}, {"value_type", itemStr()}, {"formula", itemStr()}}))},
            {"insert_rows", propArray("Insert rows preserving template row styles and auto-shifting formulas/merges: [{sheet?, before_row (1-based; 0/omitted = append), rows: [[v1, v2, '=SUM(...)'], ...]}].",
                                      propObjectItems(QJsonObject{{"sheet", itemStr()}, {"before_row", itemInt()}, {"rows", itemArr2DStr()}}))},
            {"delete_rows", propArray("Delete rows and shift formulas/merges up: [{sheet?, start_row (1-based), count?: 1}] or [{sheet?, rows: [5, 7]}].",
                                      propObjectItems(QJsonObject{{"sheet", itemStr()}, {"start_row", itemInt()}, {"count", itemInt()}, {"rows", itemArrInt()}}))},
            {"replacements", propObject("Optional single-pass key-value map of old_text -> new_text replacements (workbook-wide unless `sheet` is specified).")},
            {"output_path", propString("Optional local output .xlsx path.")},
            {"save_as_new_version", propBool("If true and plot_id is given, upload edited file as a new version of that document.")},
            {"create_new_version", propBool("When save_as_new_version=true: true (default) creates a native new document version (v1->v2); false updates file in current version.")},
            {"version_comment", propString("Optional version comment when save_as_new_version=true.")},
            {"target_project_id", propInt("Alternative: upload edited file as a new document in this project.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading as a new document.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading as a new document.")},
            {"code", propString("Cipher/code when uploading as a new document.")},
            {"sheet_num", propString("Optional sheet number metadata for host document card.")},
            {"stage", propString("Stage.")},
            {"section", propString("Section/complect.")},
            {"name_top", propString("Top title.")},
            {"name", propString("Main title.")}
        }));

    tools.append(makeToolDef(
        "inspect_dwg",
        "Deeply inspect a DWG/DXF drawing (R12–R2025) standalone via AiDwgCore (no AutoCAD required): returns versioned structured block groups & addressable block_inserts[] (with Model/PaperSpace, layer, layout, attributes, handles, and XRef source), completeness & pagination metadata, layers with total line/polyline lengths and closed areas, XRefs, TEXT/MTEXT/MLEADER/TABLE texts, overridden manual dimensions, and proxy object presence.",
        true, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Host document/plot ID (.dwg / .dxf).")},
            {"file_path", propString("Optional local .dwg / .dxf path (if not using plot_id).")},
            {"layout", propString("Optional layout name filter (e.g. 'Model', 'Layout1').")},
            {"layer", propString("Optional layer name substring filter.")},
            {"query", propString("Optional substring filter for texts and block attributes.")},
            {"view", propString("Output detail level: 'chat' (default compact view) or 'full' (full calculation view with larger block/insert pages).")},
            {"space", propString("Optional space filter for blocks/inserts: 'all' (default), 'model', or 'paper'.")},
            {"include_xref_inserts", propBool("Include resolved external XRef inserts in structured blocks[]/block_inserts[] (default true).")},
            {"offset", propInt("Zero-based insert pagination offset for block_inserts[] (default 0).")},
            {"page_size", propInt("Max addressable inserts per page in block_inserts[] (default 200 in chat, 1000 in full, max 5000).")},
            {"max_texts", propInt("Max text items returned (default 250, max 1000).")},
            {"max_blocks", propInt("Max block groups/attributed blocks returned (default 200 in chat, max 5000).")},
            {"include_quantities", propBool("Compute per-layer total lengths and closed areas in Model space (default true).")},
            {"include_block_catalog", propBool("Also return corporate block/symbol catalog (block names, bounding boxes, attribute tags) from this .dwg/.dwt template (default false).")},
            {"mode", propString("Optional mode: '' (standard inspect) or 'block_catalog' (fast corporate symbol library catalog extraction).")}
        }));

    tools.append(makeToolDef(
        "audit_dwg",
        "Run comprehensive engineering revision/audit of a DWG/DXF drawing standalone (no AutoCAD required): detects manually overridden dimensions (geometry vs typed value mismatch!), title-block discrepancies against the host project card, empty/placeholder stamp attributes, absolute/unloaded XRefs, objects on layer '0' or non-printing 'Defpoints', non-ByLayer properties, tiny text heights, outdated standards references, and proxy objects. With `deep=true` and `auto_zoom_issues=true` (or `also_render_preview=true`), attaches automatic zoomed Vision crops around geometric issues.",
        true, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Host document/plot ID (.dwg / .dxf). Automatically cross-checks against document card code/sheet/stage.")},
            {"file_path", propString("Optional local .dwg / .dxf path.")},
            {"deep", propBool("If true, run geometric Deep Audit (text OBB overlaps, viewport-scaled paper text heights, duplicate overlapping lines, zero-length/non-zero-Z entities, micro-gaps, spatial outliers). Default false.")},
            {"auto_zoom_issues", propBool("When deep=true, automatically attach zoomed Vision crops around top geometric issues (default false for audit_dwg; set true to inspect flagged defects visually).")},
            {"also_render_preview", propBool("When deep=true, also render full layout preview PNGs alongside auto-zoom issue crops (default false).")},
            {"max_px", propInt("Optional max image dimension in pixels for preview rendering (1000..2400, default 1600).")},
            {"xref_map", propObject("Optional XRef name -> local file path map for rendering/auditing external references.")},
            {"xref_fade", propNumber("Optional XRef fade factor 0.0..0.85 for preview rendering.")},
            {"plot_style", propString("Optional preview plot style: 'color' or 'monochrome'.")},
            {"plot_style_path", propString("Optional path to .ctb/.stb plot style table for preview rendering.")},
            {"standard_profile", propString("Optional drafting/audit standard profile: 'RU_GOST', 'ISO_5457', 'ASME_Y14', or 'UNIVERSAL' (defaults to active host profile).")},
            {"expected_code", propString("Optional expected cipher/code override for title-block check.")},
            {"expected_sheet", propString("Optional expected sheet number override.")},
            {"expected_stage", propString("Optional expected stage override.")}
        }));

    tools.append(makeToolDef(
        "render_dwg_preview",
        "Render layout(s) of a DWG/DXF drawing into JPEG images for direct visual inspection (Vision) using our primary standalone AiDwgCore 2D renderer (fast, no AutoCAD needed; optional use_autocad_plot=true fallback when installed).",
        true, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Host document/plot ID (.dwg / .dxf).")},
            {"file_path", propString("Optional local .dwg / .dxf path.")},
            {"layout", propString("Optional layout name to render (if omitted, renders non-empty Paper Space layouts and/or Model).")},
            {"max_px", propInt("Max image dimension in pixels (default 3200, range 800..3200; Vision preview auto-fits to 1800 px).")},
            {"max_layouts", propInt("Max layouts to render (default 3, max 5).")},
            {"plot_style", propString("Plot style: 'color' (default) or 'monochrome' (GOST black-ink CTB).")},
            {"plot_style_path", propString("Optional path to a native AutoCAD .ctb/.stb plot style table (CTB pens override color/screening/lineweight per ACI color). Relative paths resolve against attached folders.")},
            {"use_autocad_plot", propBool("If true and AutoCAD is installed, plot reference PDF/PNG via accoreconsole.exe (default false).")}
        }));

    tools.append(makeToolDef(
        "edit_dwg_attributes",
        "Safely edit block/title-block attributes in an existing DWG/DXF drawing (uses standalone AiDwgCore for clean drawings and automatically switches to proxy-safe AutoCAD Core Console when SPDS/Civil3D proxies are detected). Respects Plan Mode (creates local draft and stages upload for review).",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Source Host document/plot ID (.dwg / .dxf).")},
            {"file_path", propString("Optional local .dwg / .dxf path.")},
            {"updates", propArray("Array of update rule objects: {tag, new_value, block_name?, layout?, handle?, old_value?}.",
                                  propObjectItems(QJsonObject{{"tag", itemStr()}, {"new_value", itemStr()}, {"block_name", itemStr()}, {"handle", itemStr()}}))},
            {"allow_proxy_save", propBool("Force standalone save even if proxy objects exist and AutoCAD is absent (default false).")},
            {"output_path", propString("Optional new non-existent local output .dwg/.dxf path (overwriting the source or an existing file is rejected).")},
            {"save_as_new_version", propBool("If true and plot_id is given, upload edited DWG as a new version (staged for review in Plan Mode).")},
            {"create_new_version", propBool("When save_as_new_version=true: true (default) creates a native new document version (v1->v2); false updates file in current version.")},
            {"version_comment", propString("Optional version comment when save_as_new_version=true.")},
            {"target_project_id", propInt("Alternative: upload edited DWG as a new document in this project.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading as a new document.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading as a new document.")}
        },
        {"updates"}));

    tools.append(makeToolDef(
        "replace_dwg_text",
        "Find and replace text across TEXT, MTEXT, MLEADER, and block attributes in an existing DWG/DXF drawing (fixing typos, updating outdated GOST/SP norms, ciphers, marks). Auto-selects proxy-safe AutoCAD Core Console if proxy objects exist. Respects Plan Mode.",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Source Host document/plot ID (.dwg / .dxf).")},
            {"file_path", propString("Optional local .dwg / .dxf path.")},
            {"replacements", propObject("Key-value map of old_text -> new_text replacements.")},
            {"layout", propString("Optional layout name filter.")},
            {"layer", propString("Optional layer substring filter.")},
            {"handles", propArray("Optional array of hex entity handles to restrict replacements to.")},
            {"include_attributes", propBool("Also replace inside block attributes (default true).")},
            {"case_sensitive", propBool("Case-sensitive match (default true).")},
            {"allow_proxy_save", propBool("Force standalone save if proxies exist and AutoCAD is absent (default false).")},
            {"output_path", propString("Optional new non-existent local output .dwg/.dxf path (overwriting the source or an existing file is rejected).")},
            {"save_as_new_version", propBool("If true and plot_id is given, upload as a new version (staged in Plan Mode).")},
            {"create_new_version", propBool("When save_as_new_version=true: true (default) creates a native new document version (v1->v2); false updates file in current version.")},
            {"version_comment", propString("Optional version comment when save_as_new_version=true.")},
            {"target_project_id", propInt("Alternative: upload as a new document in this project.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading as a new document.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading as a new document.")}
        },
        {"replacements"}));

    tools.append(makeToolDef(
        "fix_dwg_layers",
        "Standardize layers and entity properties in a DWG/DXF drawing: rename layers, move entities off layer '0'/'Defpoints', force Color/LineWeight to ByLayer, purge empty unused layers. Proxy-safe auto-backend. Respects Plan Mode.",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Source Host document/plot ID (.dwg / .dxf).")},
            {"file_path", propString("Optional local .dwg / .dxf path.")},
            {"rename_layers", propObject("Optional map of old_layer_name -> new_layer_name.")},
            {"move_from_layer", propString("Optional source layer to move entities from (e.g. '0' or 'Defpoints').")},
            {"move_to_layer", propString("Target layer name for move_from_layer.")},
            {"force_bylayer", propBool("Set entity colors and lineweights to ByLayer (default false).")},
            {"purge_empty_layers", propBool("Remove unused empty layers (default false).")},
            {"allow_proxy_save", propBool("Force standalone save if proxies exist and AutoCAD is absent (default false).")},
            {"output_path", propString("Optional local output .dwg path.")},
            {"save_as_new_version", propBool("If true and plot_id is given, upload as a new version (staged in Plan Mode).")},
            {"create_new_version", propBool("When save_as_new_version=true: true (default) creates a native new document version (v1->v2); false updates file in current version.")},
            {"version_comment", propString("Optional version comment.")},
            {"target_project_id", propInt("Alternative: upload as a new document in this project.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading as a new document.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading as a new document.")}
        }));

    tools.append(makeToolDef(
        "audit_purge_dwg",
        "Clean a DWG drawing before issue. Standalone AiDwgCore runs mode='empty_layers' (purge_empty_layers=true, no external AutoCAD needed). Full AUDIT/PURGE RegApps/PURGE All/SCALELISTEDIT requires AutoCAD Core Console (mode='full_autocad' or use_autocad=true, or explicit flags audit/purge_regapps/purge_all/reset_scales=true) and is explicitly rejected if AutoCAD is unavailable.",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Source Host document/plot ID (.dwg).")},
            {"file_path", propString("Optional local .dwg path.")},
            {"mode", propString("Cleanup engine mode: 'empty_layers' (default standalone AiDwgCore) or 'full_autocad' (AutoCAD Core Console AUDIT+PURGE+SCALELISTEDIT).")},
            {"purge_empty_layers", propBool("Standalone AiDwgCore: purge empty unused layers (default true).")},
            {"use_autocad", propBool("Require AutoCAD Core Console full AUDIT/PURGE (default false).")},
            {"audit", propBool("AutoCAD Core Console only: run AUDIT _Y (defaults to false unless use_autocad=true or mode='full_autocad').")},
            {"purge_regapps", propBool("AutoCAD Core Console only: purge unused RegApps (defaults to false unless use_autocad=true or mode='full_autocad').")},
            {"purge_all", propBool("AutoCAD Core Console only: purge all unused blocks/layers/styles (defaults to false unless use_autocad=true or mode='full_autocad').")},
            {"reset_scales", propBool("AutoCAD Core Console only: reset annotation scale list (defaults to false unless use_autocad=true or mode='full_autocad').")},
            {"allow_proxy_save", propBool("Allow standalone clean if AutoCAD is absent (default false).")},
            {"output_path", propString("Optional local output .dwg path.")},
            {"save_as_new_version", propBool("If true and plot_id is given, upload cleaned DWG as a new version (staged in Plan Mode).")},
            {"create_new_version", propBool("When save_as_new_version=true: true (default) creates a native new document version (v1->v2); false updates file in current version.")},
            {"version_comment", propString("Optional version comment.")},
            {"target_project_id", propInt("Alternative: upload as a new document in this project.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading as a new document.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading as a new document.")}
        }));

    tools.append(makeToolDef(
        "build_dwg_drawing",
        "Autonomously build a complete engineering DWG/DXF drawing (100% standalone via AiDwgCore, zero AutoCAD needed!) using: (A) Embedded Sandboxed Procedural CAD Script Engine (`cad_script`: JS loops/functions/math/curves/symmetry/arrays/trusses/custom blocks/dims/tables — USE THIS for ANY complex, curved, symmetric, lattice, mechanical, elevation, or non-standard drawing instead of crude 5-line schematics!); (B) High-level CAD/SPDS macros (`spds_grid`, `plan_elements`, `equipment_view`, `schematic`, `profile`, `axonometric`, `detail_assembly`, `reinforcement`, `road_corridor`, `steel_truss`, `general_data`, `tables`); (C) Declarative CAD & procedural `entities` (`line`, `polyline`, `rect`, `circle`, `arc`, `ellipse`, `spline`, `hatch`, `dimension`, `mleader`, `insert`, `offset_polyline`, `fillet_polyline`, `chamfer_polyline`, `bezier`, `parabola`, `truss_lattice`, `slope_hachures`, `station_ticks`, `linear_array`, `grid_array`, `polar_array`, `mirror_group`); and Paper Space sheets (`sheet` / `gost_sheet` / `auto_sheet`) under GOST, ISO 5457, ASME Y14, or UNIVERSAL standards. Auto-resolves overlapping labels, returns Vision preview PNG(s), optionally exports Vector PDF/SVG, and optionally uploads to the connected project.",
        false, "cad_office",
        QJsonObject{
            {"standard_profile", propString("Optional drafting standard profile: 'RU_GOST' (GOST R 21.101), 'ISO_5457' (ISO 5457/7200), 'ASME_Y14' (ASME Y14.1), or 'UNIVERSAL' (or custom profile JSON object). Defaults to active host profile.")},
            {"scale", propString("ModelSpace scale: '1:10'/'1:20' for equipment/cabinets/details, '1:50' for trusses, '1:100' for plans/elevations, '1:500' for roads/site plans, '1:1' for schematics. Default '1:100'.")},
            {"units", propString("Optional drawing InsUnits: 'Millimeters' (default), 'Meters', or 'Inches'.")},
            {"cad_script", propString("Sandboxed JS procedural CAD engine (300k ops/25k ents) — use for complex/curved/symmetric/parametric drawings (target 60-350+ ents). Globals: PI,TAU,sin,cos,tan,atan2,sqrt,abs,pow,hypot,min,max,floor,ceil,round,rad,deg,lerp,clamp,dist,polar(x,y,r,deg),midpoint,range,linspace,scale,params. Exact `cad.*`: layer(name,col,lw,lt), setLayer/Color/Linetype/Lineweight, line(x1,y1,x2,y2,o?), centerline(x1,y1,x2,y2), rect(x,y,w,h,{fillet?,hatch?}), circle(cx,cy,r,o?), arc(cx,cy,r,a0,a1,o?), ellipse(cx,cy,rx,ry,rot?,o?), polyline(pts,{closed?}), polygon(pts), regularPolygon(cx,cy,r,n,rot?), spline(pts), bezier(p0,p1,p2,p3,segs?), parabola/catenary(p1,p2,sag,segs?), hatch(pts,pat,sc?), hatchWithHoles(out,holes,pat,sc?); CSG: union/subtract/intersect/xor, polyUnion/Subtract/Intersect/Area/Centroid, pointInPoly, intersectLines, clipLines, rectPoly/circlePoly/ellipsePoly/slotPoly/steelProfilePoly/steelProfile, doubleLine(pts,th,cl?,{hatch?}), windowRow(x,y,W,H,n,gap?,arched?); Ops/Arrays/Blocks: offset/fillet/chamfer(pts,d,cl?), offsetPoints/bezierPoints/parabolaPoints/curveLength/curvePoint/divideCurve, truss(top,bot,n,type), slopeTicks, stationTicks, withMirrorX/Y, group, mirrorX/Y/move/copy/rotate/scaleEnt, arrayLinear/Grid/Polar, blockDef(name,fn), insert/symbol(name,x,y,sc?,rot?,attrs?,o?), listBlocks/blockEntities/editBlock/cloneBlock/explode; Scene: text(x,y,str,h?,o?), mtext(x,y,str,w?,h?,o?), dim/dimAligned(x1,y1,x2,y2,off?,o?), dimChain, dimRadius(cx,cy,r,ang?), dimDiameter(cx,cy,d,ang?), leader(tx,ty,lx,ly,str), levelMark(x,y,s), axisBubble(x,y,lbl), addPaperTable(title,hdrs,rows,colW?,dock?), bounds(), query({layer?,type?,block?,bbox?,text?,handle?}), entityInfo/Bounds, remove/setProps/clearLayer/listLayers/autoDimensions/log.")},
            {"spds_grid", propObject("Optional SPDS coordination grid: {origin:[x,y], x_spacings:[6000,6000], y_spacings:[6000,4500], both_sides?, include_dimensions?}.")},
            {"equipment_view", propObject("ESKD cabinet/equipment view (front/side/top, plinth, DIN, dims, spec): {name, width, depth, height, plinth_height?, ip_rating?, include_side_view?, include_top_view?, compartments?:[{label,type,qty}], build_spec_table?}.")},
            {"plan_elements", propObject("Floor plan: {walls:[{from,to,thickness,material}], openings:[{type,wall,offset,width,swing?,mark?}], columns:[{pos,size}], stairs:[{origin,width,treads,flights,mark?}], rooms:[{num,name,rect,category?}], build_explication?:true}.")},
            {"schematic", propObject("GOST 2.702/21.613 schematic: {title?, nodes:[{id,symbol,label,params?,pos?}], buses:[{id,start,end,label?}], connections:[{from,to,label?}], groups?:[{node_id,group,cable,length_m,power_kw,cos_phi?,phases?,material?,current_a?,delta_u_pct?,consumer}], calc_profile?, build_cable_journal?}. Missing or unreadable group data is drawn as a dash and listed in builder_warnings.")},
            {"schematic_graph", propObject("Scheme graph {discipline, layout_mode, nodes:[{id,symbol,tag,label}], connections:[{from:'id.port',to,label}]}; pass details.schematic_graph of electrical_distribution_tree unchanged.")},
            {"cad_diagrams", propObject("Force diagrams {entities:[...]}: pass details.cad_diagrams of frame_beam_2d_3d_fea unchanged.")},
            {"profile", propObject("Longitudinal profile: {network_name, pipe_diameter_mm, h_scale, v_scale, groundwater_elev?, stations:[{well,chainage_m,ground_elev,pipe_elev,soil}], crossings?:[{chainage_m,elev,label,casing_diameter_mm?}]}.")},
            {"road_corridor", propObject("GOST 21.508 road plan: {name?, centerline:[[x,y],...], curve_radius?:15000, lanes?:2, lane_width?:3500, shoulder_width?:1500, sidewalk_width?:1500, slope_width?:2500, build_boq_table?:true}.")},
            {"steel_truss", propObject("GOST 21.502 steel truss: {mark?, span_mm, height_mm?, height_edge_mm?, height_ridge_mm?, arch_rise_mm?, panels?:12, bracing?:'warren_v'|'pratt'|'howe'|'x_brace', steel_grade?:'С255', build_spec_table?:true}.")},
            {"axonometric", propObject("Optional 3D->2D GOST 2.317 axonometric (OV/VK): {projection?:'iso30'|'dim45', system:'В1'|'Т1'|'К1', risers:[{id,x,y,z_start,z_end,diameter,floors:[0,3300]}], nodes:[{id,x,y,z,symbol?,label?}], pipes:[{from,to,diameter,slope?}], build_spec_table?:true}.")},
            {"detail_assembly", propObject("Optional AR construction pie (with GOST comb-leader) or facade: {kind?:'assembly'|'facade', orientation?:'horizontal'|'vertical', layers:[{name,thickness_mm,hatch?}], floors?:[0,3300,6600], width_mm?, title?}.")},
            {"reinforcement", propObject("Optional KJ rebar (with GOST 21.501 VRS) or KM steel joint: {mode:'beam'|'slab'|'column'|'steel_joint', width_mm, height_mm, length_mm, cover_mm?, top_bars:{count,diameter,class}, bottom_bars:{count,diameter,class}, stirrups:{diameter,step_mm}, bolts?:{rows,cols,diameter_mm}}.")},
            {"general_data", propObject("Optional GOST R 21.101 General Data sheet (Form 1 + Form 2 + Notes): {format?:'A2'|'A3', code, project_name, sheets_list:[{sheet,name,note?}], reference_docs:[{designation,name,note?}], general_notes:[...]}.")},
            {"tables", propArray("Optional tables: [{title, headers:[...], col_widths?:[paper_mm], rows:[[...]], preset?:'gost_21_110', paginate?:true, layout?, dock?:'top_right'|'above_stamp'|'top_left', pos?:[x,y]}]. Set paginate=true to auto-split across sheets!",
                                 propObjectItems(QJsonObject{{"title", itemStr()}, {"headers", itemArrStr()}, {"rows", itemArr2DStr()}, {"layout", itemStr()}, {"dock", itemStr()}}))},
            {"entities", propArray("Optional CAD & procedural primitives: [{type:'line'|'polyline'|'rect'|'circle'|'arc'|'ellipse'|'spline'|'hatch'|'text'|'mtext'|'dimension'|'dim_chain'|'mleader'|'insert'|'elevation_mark'|'section_mark'|'node_callout'|'centerline'|'break_line'|'revision_cloud'|'wipeout'|'offset_polyline'|'fillet_polyline'|'chamfer_polyline'|'double_line'|'boolean_union'|'boolean_subtract'|'boolean_intersect'|'bezier'|'parabola'|'truss_lattice'|'slope_hachures'|'station_ticks'|'linear_array'|'grid_array'|'polar_array'|'mirror_group', layer?, ...}].",
                                   propObjectItems(QJsonObject{{"type", itemStr()}, {"layer", itemStr()}, {"points", itemArr2DNum()}, {"pos", itemArrNum()}, {"text", itemStr()}, {"name", itemStr()}}))},
            {"spec_json", propString("Optional fallback: complete drawing JSON spec serialized as a string (e.g. '{\"entities\":[...],\"sheet\":{...},\"layers\":[...]}'). Use this if your provider strips nested object arrays from tool arguments.")},
            {"layers", propArray("Optional custom layers: [{name, color, lineweight_mm, linetype, plottable}].",
                                 propObjectItems(QJsonObject{{"name", itemStr()}, {"color", itemInt()}}))},
            {"blocks", propArray("Optional custom block definitions: [{name, base_point, entities:[...], attributes:[{tag,default,pos,height}]}].",
                                 propObjectItems(QJsonObject{{"name", itemStr()}, {"entities", itemArrObj()}}))},
            {"xrefs", propArray("Optional external reference underlays: [{plot_id?|file_path?, name?, mode?:'overlay'|'attach', pos?:[x,y], scale?:1|'auto', rotation_deg?:0, layer?, xclip?:[minX,minY,maxX,maxY]|[[x,y],...], display_clip_boundary?:true}].",
                                propObjectItems(QJsonObject{{"plot_id", itemInt()}, {"file_path", itemStr()}, {"name", itemStr()}, {"mode", itemStr()}}))},
            {"xref_fade", propNumber("Optional XRef underlay fading factor 0.0..0.85 for preview/PDF (default 0.55).")},
            {"sheet", propObject("Profile-neutral Paper Space sheet (alias of `gost_sheet`): {name:'Sheet 1', format:'A3'|'A4'|'A2'|'A1'|'ANSI_A'|'ANSI_B'|'ANSI_C'|'ANSI_D'|'ARCH_D', landscape:true, form?:3|4|5|6, scale?:'1:100', standard_profile?:'RU_GOST'|'ISO_5457'|'ASME_Y14'|'UNIVERSAL', viewports?:[{model_bbox:[x1,y1,x2,y2], scale:'1:50', title:'Detail A', show_border?:true}], code, project_name, building_name, drawing_title, stage, sheet, total_sheets, organization, developer, checker, gip, norm_control, notes:[...]}.")},
            {"gost_sheet", propObject("Optional Paper Space sheet (GOST / ISO 5457 / ASME Y14): {name:'Лист 1', format:'A3'|'A4'|'A2'|'A1'|'ANSI_B'|'ARCH_D', landscape:true, form:1|3|4|5|6 (1 ESKD with litera, mass, material; 4 product with mass, material), scale?:'1:100', viewports?:[{model_bbox:[x1,y1,x2,y2], scale:'1:50', title:'Узел А (М 1:20)', show_border?:true}], code, project_name, building_name, drawing_title, stage, sheet, total_sheets, organization, developer, checker, gip, norm_control, notes:[...]}.")},
            {"sheets", propArray("Optional multiple Paper Space sheets.",
                                 propObjectItems(QJsonObject{{"name", itemStr()}, {"format", itemStr()}, {"form", itemInt()}, {"scale", itemStr()}, {"code", itemStr()}}))},
            {"template_plot_id", propInt("Optional host document plot_id of a .dwg template to draw upon.")},
            {"template_path", propString("Optional local .dwg/.dxf template path.")},
            {"library_plot_id", propInt("Optional host document plot_id of a corporate .dwg/.dwt symbol/block library: clones its BlockRecords & layers so you can place blocks via entities[].type='insert'.")},
            {"library_path", propString("Optional local path to corporate .dwg/.dwt block library.")},
            {"library_paths", propArray("Optional array of local corporate .dwg/.dwt block library paths.", QJsonObject{{"type", "string"}})},
            {"output_path", propString("Optional local output .dwg/.dxf path.")},
            {"format", propString("Optional output CAD format ('dwg' default or 'dxf') or sheet format alias.")},
            {"orientation", propString("Optional sheet orientation ('landscape' or 'portrait').")},
            {"title_block", propObject("Optional title block / stamp fields {code?, name?, title?, sheet?, stage?, organization?, developer?, checker?, gip?, norm_control?}.")},
            {"plot_style", propString("Preview/PDF plot style: 'color' (default) or 'monochrome' (black-ink CTB).")},
            {"plot_style_path", propString("Optional path to a native AutoCAD .ctb plot style table for region preview/export.")},
            {"also_export_pdf", propBool("Also export standalone Vector PDF 1.4 with calibrated page dimensions (default false).")},
            {"also_export_svg", propBool("Also export Vector SVG 1.1 (default false).")},
            {"also_render_preview", propBool("Attach rendered sheet image(s) for immediate Vision self-check (default true).")},
            {"auto_zoom_issues", propBool("Automatically attach zoomed Vision crops around top geometric issues found by quality_report (default true when also_render_preview=true).")},
            {"auto_dimension", propBool("Automatically add 2-tier exterior dimension chains around ModelSpace geometry (default false).")},
            {"auto_sheet", propBool("If sheet/gost_sheet/sheets omitted, automatically pick optimal paper format & scale and create a Paper Space sheet (default false).")},
            {"project_id", propInt("Optional host Project ID to upload the created DWG (staged in Plan Mode).")},
            {"type_id", propInt("Document tree branch ID (id_type from list_document_tree_types(project_id)) belonging to this project's tree. Check list_document_tree_types before uploading.")},
            {"tree_leaf_name", propString("Optional branch/subsection name or path from list_document_tree_types(project_id).")},
            {"code", propString("Document cipher/code for host project card & title block.")},
            {"sheet_num", propString("Optional top-level sheet number string when passing an object in `sheet`.")},
            {"stage", propString("Stage (П, Р, IFC, For Construction).")},
            {"section", propString("Section/discipline (АР, КР, ОВ, ВК, ЭОМ, ARCH, STR, MEP).")},
            {"name_top", propString("Top title / building name.")},
            {"name", propString("Main drawing title.")},
            {"datums", propObject("Optional named coordinate axes/datums for symbolic anchors (e.g. {x:{'1':0,'2':6000}, y:{'A':0,'B':4500}, points:{'P0':[0,0]}}). Supports '@axis:2+125', '@handle:1A4.end', '@bbox:1A4.ne', {ref,dx,dy}.")},
            {"strict_anchors", propBool("If true, fail immediately when any symbolic coordinate anchor cannot be resolved instead of falling back with a warning (default false).")}
        }));

    tools.append(makeToolDef(
        "modify_dwg_geometry",
        "Surgically add, delete, move, rotate, scale, mirror, copy/array, update properties, or resolve overlapping annotations on an existing DWG/DXF drawing by hex entity handles or layer/type/bbox/text filter. Preserves proxy safety, returns post-edit Vision preview, and respects Plan Mode.",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Source Host document/plot ID (.dwg / .dxf).")},
            {"file_path", propString("Optional local .dwg / .dxf path.")},
        {"operations", propArray("Array of geometric, script, 2D-edit & XRef operations (mutually exclusive with top-level cad_script; for sequential script + edits, put action:'run_script' inside operations; replaced handles are auto-remapped across steps and returned in handle_remap): [{action:'add'|'run_script'|'delete'|'move'|'rotate'|'scale'|'mirror'|'copy'|'array'|'set_properties'|'stretch'|'offset'|'clip_to_polygon'|'match_properties'|'resolve_overlaps'|'attach_xref'|'bind_xref'|'detach_xref'|'fix_xref_paths'|'explode'|'burst'|'join'|'pedit_join'|'fillet'|'chamfer'|'trim'|'extend'|'align'|'insert_vertex'|'move_vertex'|'delete_vertex'|'set_bulge'|'break'|'boolean_contours'|'edit_data_table'|'edit_table'|'edit_table_cell'|'update_table_cell', code?, handle?, handles?:['1A4'], target_handles?, filter_layer?, filter_type?, filter_text?, filter_block?, filter_bbox?:[x1,y1,x2,y2], select_all?, entities?:[...], delta?:[dx,dy], window?:[x1,y1,x2,y2], polygon?:[[x,y],...], vertices?:[[x,y],...], distance?, outside?, clip_mode?:'geometry'|'center', source_handle?, properties?:[...], base_point?:[cx,cy], angle_deg?, factor?, p1?:[x,y], p2?:[x,y], rows?, cols?, col_spacing?, row_spacing?, name?, plot_id?, file_path?, mode?:'overlay'|'attach', xclip?, insert_mode?, layout?:name|'*' (filters touch the model only by default), include_locked?, include_frozen?, recursive?:true|false, tolerance_mm?:0.5, close?:true|false, radius?:number, dist1?, dist2?, boundary_handles?:['AA','BB'], pick_point?:[x,y], pick_points?:[[x,y],...], trim_mode?:'cut_picked'|'keep_picked', vertex_index?, segment_index?, bulge?, boolean_op?:'union'|'subtract'|'intersect', handle_a?, handle_b?, updates?:[{row,col,value}], add_rows?:[[...]], delete_rows?:[0], src1?:[x,y], src2?:[x,y], dst1?:[x,y], dst2?:[x,y], scale?:true|false}].",
                                     propObjectItems(QJsonObject{
                                         {"action", itemStr()}, {"code", itemStr()},
                                         {"handle", itemStr()}, {"handles", itemArrStr()}, {"target_handles", itemArrStr()},
                                         {"filter_layer", itemStr()}, {"filter_type", itemStr()}, {"filter_text", itemStr()},
                                         {"filter_block", itemStr()}, {"filter_bbox", itemArrNum()}, {"select_all", QJsonObject{{"type", "boolean"}}},
                                         {"entities", itemArrObj()}, {"delta", itemArrNum()},
                                         {"window", itemArrNum()}, {"polygon", itemArr2DNum()}, {"vertices", itemArr2DNum()},
                                         {"distance", QJsonObject{{"type", "number"}}}, {"outside", QJsonObject{{"type", "boolean"}}},
                                         {"clip_mode", itemStr()},
                                         {"source_handle", itemStr()}, {"properties", itemArrStr()},
                                         {"layout", itemStr()}, {"include_locked", QJsonObject{{"type", "boolean"}}}, {"include_frozen", QJsonObject{{"type", "boolean"}}}
                                     }))},
            {"cad_script", propString("JS CAD script on this existing DWG (mutually exclusive with non-empty operations; use action:'run_script' inside operations to combine script and array ops). Live-scene & block API: cad.query({layer?,type?,block?,bbox?,text?,handle?}), entityInfo/Bounds, remove/setProps/clearLayer/listLayers, explode(id,{keep_source?,recursive?}), cloneBlock(id,newName), editBlock(name,fn), blockEntities/listBlocks, plus geometry/CSG/dims (line, circle, polyline, text, dim).")},
            {"scale", propString("Default GOST scale for newly added annotations/symbols (default '1:100').")},
            {"library_plot_id", propInt("Optional host plot_id of a corporate .dwg/.dwt block library to clone symbols from before inserting.")},
            {"library_path", propString("Optional local path to corporate .dwg/.dwt block library.")},
            {"auto_resolve_overlaps", propBool("Run annotation anti-collision after edits (default false).")},
            {"also_render_preview", propBool("Attach post-edit Vision preview image (default true).")},
            {"auto_zoom_issues", propBool("Automatically attach zoomed Vision crops around top geometric issues found after edits (default true when also_render_preview=true).")},
            {"preview_bbox", propArray("Optional post-edit zoom [minX,minY,maxX,maxY] in ModelSpace: returns a zoomed Vision PNG with grid & #HANDLEs of ONLY the edited area.", QJsonObject{{"type", "number"}})},
            {"plot_style", propString("Preview plot style after edit: 'color' (default) or 'monochrome'.")},
            {"plot_style_path", propString("Optional path to a native AutoCAD .ctb plot style table for the after-edit preview.")},
            {"allow_proxy_save", propBool("Allow standalone save if proxy objects exist (default false).")},
            {"output_path", propString("Optional new non-existent local output .dwg/.dxf path (overwriting the source or an existing file is rejected).")},
            {"save_as_new_version", propBool("If true and plot_id is given, upload edited DWG as a new version (staged in Plan Mode).")},
            {"create_new_version", propBool("When save_as_new_version=true: true (default) creates a native new document version (v1->v2); false updates file in current version.")},
            {"version_comment", propString("Optional version comment when save_as_new_version=true.")},
            {"target_project_id", propInt("Alternative: upload edited DWG as a new document in this project.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading as a new document.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading as a new document.")},
            {"action", propString("Optional shortcut action instead of operations: 'cleanup_geometry', 'add_revision_clouds', 'auto_dimension' (SPDS 2-tier exterior dimension chains + optional auto_sheet=true), or 'auto_sheet' (frame raw ModelSpace onto optimal GOST sheet & scale).")},
            {"auto_sheet", propBool("When action='auto_dimension', also frame onto optimal GOST Paper Space sheet.")},
            {"datums", propObject("Optional named coordinate axes/datums for symbolic anchors (existing drawing axes and handles are auto-indexed).")},
            {"strict_anchors", propBool("If true, fail immediately when any symbolic coordinate anchor cannot be resolved instead of falling back with a warning (default false).")},
            {"session_id", propString("Optional stateful edit session ID held in persistent AiDwgCore --server daemon. Supports iterative batches with checkpoint/undo/redo/session_history/close.")},
            {"session_action", propString("Optional stateful session command when session_id is set: 'checkpoint', 'undo', 'redo', 'session_history', or 'close'.")},
            {"checkpoint_label", propString("Optional human-readable label when session_action='checkpoint'.")},
            {"cleanup_operations", propArray("When action='cleanup_geometry', subset of ['flatten_2d','remove_zero_length','overkill_duplicates','snap_gaps','snap_t_junctions','resolve_text_overlaps'] (default all).", QJsonObject{{"type", "string"}})},
            {"snap_tolerance", propNumber("Optional gap snap tolerance in mm for cleanup_geometry (default 15.0).")}
        }));

    tools.append(makeToolDef(
        "render_dwg_region",
        "Zoom-render a specific region/detail of a DWG/DXF drawing for high-precision Vision inspection (by bbox, around entity handle(s), by SPDS axes intersection, or text search) with calibrated coordinate grid and #HANDLE badges, AND/OR export layouts directly to standalone Vector PDF 1.4 or SVG 1.1 (no AutoCAD needed).",
        true, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Host document/plot ID (.dwg / .dxf).")},
            {"file_path", propString("Optional local .dwg / .dxf path.")},
            {"layout", propString("Optional layout name ('Model' or Paper Space sheet name).")},
            {"bbox", propArray("Optional zoom bounding box [minX, minY, maxX, maxY] in layout units (supports both meters and fine mm details without min-size clamp!).", QJsonObject{{"type", "number"}})},
            {"around_handle", propString("Optional hex handle to zoom around (highlights the entity).")},
            {"handles", propArray("Optional array of hex handles to frame and highlight.", QJsonObject{{"type", "string"}})},
            {"axes", propArray("Optional SPDS axis labels to zoom onto, e.g. ['А', 'Б', '1', '2'].", QJsonObject{{"type", "string"}})},
            {"query_text", propString("Optional text/tag substring to locate and zoom onto.")},
            {"padding", propNumber("Optional padding around target in layout units.")},
            {"show_grid", propBool("Overlay calibrated X/Y coordinate grid & rulers (default true).")},
            {"show_handles", propBool("Overlay [#HANDLE] badges on visible entities for surgical editing (default false).")},
            {"export_format", propString("Optional vector export format: 'pdf', 'svg', or 'both'.")},
            {"plot_style", propString("Plot style: 'color' (default) or 'monochrome' (GOST black-ink CTB).")},
            {"plot_style_path", propString("Optional path to a native AutoCAD .ctb plot style table for vector export.")},
            {"paper_format", propString("Optional GOST paper format override for vector export (e.g. 'A3', 'A2', 'A1').")},
            {"scale", propString("Optional scale override for ModelSpace vector export (e.g. '1:100').")},
            {"output_path", propString("Optional local output path for PNG/PDF/SVG.")},
            {"max_px", propInt("Max image resolution in pixels (default 1600, max 2800).")}
        }));

    tools.append(makeToolDef(
        "query_dwg_spatial",
        "Spatial-topological CAD analysis (R-tree 2D index) on a DWG/DXF drawing without AutoCAD: (1) mode='spatial' — find entities by bbox, radius around point, nearest around handle, or SPDS axes window; (2) mode='snaps' — query dynamic object snaps (endpoint/midpoint/center/insertion/nearest/perpendicular/intersection) with F02 revision & insert_path locators and F05 completeness flags; (3) mode='topology' — extract closed room polygons and trace MEP networks; (4) mode='clashes' — detect geometric intersections/clearance violations between layer groups.",
        true, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Host document/plot ID (.dwg / .dxf).")},
            {"file_path", propString("Optional local .dwg / .dxf path.")},
            {"mode", propString("Analysis mode: 'spatial' (default), 'snaps', 'topology', or 'clashes'.")},
            {"layout", propString("Optional layout name (default 'Model').")},
            {"space", propString("For mode='snaps': coordinate space ('M' or 'P').")},
            {"kinds", propArray("For mode='snaps': snap types ['endpoint','midpoint','center','insertion','nearest','perpendicular','intersection'].", QJsonObject{{"type", "string"}})},
            {"include_viewports", propBool("For mode='snaps' on PaperSpace: also search projected ModelSpace viewports.")},
            {"viewport_handle", propString("For mode='snaps': restrict search to specific PaperSpace viewport hex handle.")},
            {"tolerance", propNumber("For mode='snaps': distance tie tolerance (default 1e-6).")},
            {"expected_sha256", propString("Optional F02 expected SHA-256 document revision; query fails if document changed.")},
            {"bbox", propArray("For mode='spatial': [minX, minY, maxX, maxY].", QJsonObject{{"type", "number"}})},
            {"center", propArray("For mode='spatial'/'snaps': [x, y] center for radius query.", QJsonObject{{"type", "number"}})},
            {"radius", propNumber("For mode='spatial'/'snaps': search radius around center or handle.")},
            {"around_handle", propString("For mode='spatial': find neighbors around this hex handle.")},
            {"axes", propArray("For mode='spatial': SPDS axis labels e.g. ['А','Б','1','2'].", QJsonObject{{"type", "string"}})},
            {"layers", propArray("Optional layer name filter.", QJsonObject{{"type", "string"}})},
            {"types", propArray("Optional entity type filter (e.g. ['LINE','LWPOLYLINE','INSERT','TEXT']).", QJsonObject{{"type", "string"}})},
            {"wall_layers", propArray("For mode='topology': explicit wall layer names (auto-detected if omitted).", QJsonObject{{"type", "string"}})},
            {"network_layers", propArray("For mode='topology': MEP network layer names to trace.", QJsonObject{{"type", "string"}})},
            {"trace_networks", propBool("For mode='topology': trace connected cable/pipe networks (default true).")},
            {"layers_a", propArray("For mode='clashes': first discipline layer names (e.g. ['ОВ_Воздуховоды']).", QJsonObject{{"type", "string"}})},
            {"layers_b", propArray("For mode='clashes': second discipline layer names (e.g. ['КЖ_Колонны','КР_Колонны']).", QJsonObject{{"type", "string"}})},
            {"source_a", propString("For mode='clashes': optional source filter for group A: '' (all), 'host' (main drawing only), 'xref' (any XRef underlay), or specific XRef block name.")},
            {"source_b", propString("For mode='clashes': optional source filter for group B: '' (all), 'host', 'xref', or specific XRef block name (enables host-vs-geobase/AR clashes!).")},
            {"clearance", propNumber("For mode='clashes': minimum clearance threshold in mm (default 0 = hard intersection).")},
            {"render_first_clash", propBool("For mode='clashes': render zoomed PNG around clash #1 for Vision (default true).")}
        }));

    tools.append(makeToolDef(
        "diff_dwg_drawings",
        "Geometric & semantic CAD comparison of two DWG/DXF revisions (works by historical plot_id versions, two plot_ids, or local paths): matches entities by geometry & handle, clusters changed zones (#1..#N), renders a color-coded Visual Diff PNG (Gray=unchanged, Green=added, Red=deleted, Orange=moved/modified), AND optionally draws GOST revision clouds + SPDS Izм. triangles directly into the new DWG (add_revision_clouds=true).",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Optional single host plot_id to diff two historical versions of the same DWG.")},
            {"version_old", propInt("Optional older version number when using single plot_id.")},
            {"version_new", propInt("Optional newer version number when using single plot_id.")},
            {"plot_id_old", propInt("Optional older host plot_id.")},
            {"plot_id_new", propInt("Optional newer host plot_id.")},
            {"file_old", propString("Optional local path to older .dwg / .dxf.")},
            {"file_new", propString("Optional local path to newer .dwg / .dxf.")},
            {"layout", propString("Optional layout name (default 'Model').")},
            {"tolerance", propNumber("Geometric matching tolerance in real millimetres, converted by the drawing units (default 2.0 in model space, 0.5 on sheets).")},
            {"render_diff_png", propBool("Render color-coded Visual Diff PNG for Vision inspection (default true).")},
            {"add_revision_clouds", propBool("If true, automatically draw GOST revision clouds + SPDS revision triangles around every changed cluster into a new DWG.")},
            {"rev_number", propString("Revision number for triangles & stamp (default '1').")},
            {"update_stamp", propBool("When add_revision_clouds=true, also populate revision row in GOST title block.")},
            {"scale_denominator", propNumber("Drawing scale denominator for revision cloud arc sizing (default 100).")},
            {"output_revcloud_path", propString("Optional local output path for DWG with revision clouds.")},
            {"save_as_new_version", propBool("When add_revision_clouds=true, upload cloud-marked DWG as a new version (staged in Plan Mode).")},
            {"target_project_id", propInt("Alternative: upload cloud-marked DWG as a new document in this project.")}
        }));

    tools.append(makeToolDef(
        "convert_cad_bim",
        "Autonomous multi-format CAD / OpenBIM / GIS pipeline (zero AutoCAD/Revit/Python needed): (1) mode='pdf_to_dwg' — convert Vector PDF drawing (lines, polylines, Bezier arcs/circles, fills, Cyrillic text) into editable DWG; (2) mode='ifc_inspect' — parse OpenBIM IFC2x3/IFC4 STEP model (storeys, rooms/IfcSpace, walls/columns/MEP BOQ & BaseQuantities); (3) mode='ifc_to_dwg' — slice an IFC storey horizontally (default +1200 mm) into a GOST-layered 2D DWG floor plan with room explication & GOST sheet; (4) mode='gis_to_dwg' — convert GeoJSON (WGS84 or projected) or Geodetic Survey CSV/TXT (N,X,Y,H,Code with geodetic X=North/Y=East swap) into DWG topobase with coordinate grid.",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Optional host plot_id of source .pdf / .ifc / .geojson / .csv file.")},
            {"file_path", propString("Optional local path to source .pdf / .ifc / .geojson / .csv file.")},
            {"mode", propString("Pipeline mode: 'auto' (by extension), 'pdf_to_dwg', 'ifc_inspect', 'ifc_to_dwg', or 'gis_to_dwg'.")},
            {"page", propInt("For pdf_to_dwg: 1-based PDF page number (default 1).")},
            {"scale_denominator", propNumber("Drawing scale denominator (pdf_to_dwg: 1.0=paper mm or 100.0=1:100 model mm; ifc_to_dwg: 100; gis_to_dwg: 500).")},
            {"storey", propString("For ifc_to_dwg: optional storey name substring to slice (defaults to lowest storey).")},
            {"cut_offset_mm", propNumber("For ifc_to_dwg: horizontal section height above storey elevation in mm (default 1200).")},
            {"add_gost_sheet", propBool("For ifc_to_dwg: generate GOST Paper Space sheet A3/A2 with Viewport (default true).")},
            {"geodetic_xy_swap", propBool("For gis_to_dwg (CSV): swap geodetic X=North/Y=East to CAD X/Y (default true).")},
            {"grid_step_m", propNumber("For gis_to_dwg: coordinate cross grid step in meters (default 50).")},
            {"also_render_preview", propBool("Render converted DWG preview PNG for Vision self-check (default true).")},
            {"output_path", propString("Optional local output .dwg path.")},
            {"project_id", propInt("Optional Project ID to upload resulting DWG into the host project (staged in Plan Mode).")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading.")},
            {"code", propString("Optional host document cipher when uploading.")},
            {"name", propString("Optional host document title when uploading.")}
        }));

    tools.append(makeToolDef(
        "coordinate_project_drawings",
        "Multi-discipline BIM/CAD Project Coordinator (standalone, no Navisworks/AutoCAD needed): overlays 2+ discipline DWG drawings (e.g. AR, KR, OV, VK, EOM, SS, GP) in unified coordinates, runs a full cross-discipline clash matrix with clearance tolerance, renders a color-coded Composite Coordination Plan PNG with legend & clash callout circles (#1..#N) + top zoomed clash PNGs for Vision, and optionally saves a merged Coordination DWG with discipline-prefixed layers.",
        false, "cad_office",
        QJsonObject{
            {"drawings", propArray("Array of discipline drawings: [{discipline:'АР'|'КР'|'ОВ'|'ВК'|'ЭОМ'|'СС'|'ГП', plot_id?, file_path?, color?:'#RRGGBB', offset_x?, offset_y?, scale?, include_layers?:[...], exclude_layers?:[...], is_reference?:false}].",
                                   propObjectItems(QJsonObject{{"discipline", itemStr()}, {"plot_id", itemInt()}, {"file_path", itemStr()}}))},
            {"project_id", propInt("Alternative to drawings[]: host Project ID to auto-collect the latest DWG per section/discipline.")},
            {"max_drawings", propInt("Max drawings to auto-collect when using project_id (default 8, max 16).")},
            {"clearance_mm", propNumber("Minimum required clearance between disciplines in mm (default 0 = hard geometric intersection).")},
            {"ignore_reference_to_reference", propBool("Skip clashes between two reference/background disciplines (default true).")},
            {"max_clashes", propInt("Maximum clashes returned (default 80).")},
            {"max_zoom_clashes", propInt("Number of top clashes to zoom-render for Vision (default 3).")},
            {"save_merged_dwg", propBool("Save merged multi-discipline Coordination DWG with discipline-prefixed layers (default false).")},
            {"output_dwg", propString("Optional local output path for merged Coordination DWG.")},
            {"upload_to_project", propBool("When save_merged_dwg=true and project_id/target_project_id is set, upload merged DWG to host project (staged in Plan Mode).")},
            {"target_project_id", propInt("Optional Project ID to upload merged Coordination DWG.")},
            {"code", propString("Optional cipher when uploading merged DWG.")},
            {"name", propString("Optional title when uploading merged DWG.")}
        }));

    tools.append(makeToolDef(
        "analyze_mep_network",
        "Geometry-linked MEP Engineering Calculator directly on real DWG networks (including XRef underlays): traces connected cable/duct/pipe graphs from the drawing, computes normative RF sizing — (1) Electrical (PUE-7 / GOST 32144): branch lengths, load current I, breaker QF, copper/aluminum cable cross-section, voltage drop ΔU%; (2) HVAC (SP 60.13330): duct diameter Ø, air velocity v, Altshul friction + local bend/tee ΔP Pa; (3) Plumbing (SP 30/32.13330): pipe DN, velocity, head loss ΔH, gravity sewer slope i — and optionally writes GOST callout leaders + calculation schedule table directly back into DWG (with Vision preview & Plan Mode upload).",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Host document/plot ID (.dwg / .dxf). Automatically loads host XRef underlays.")},
            {"file_path", propString("Optional local .dwg / .dxf path.")},
            {"discipline", propString("Calculation mode: 'electrical'/'eom' (default), 'hvac'/'ov', or 'plumbing'/'vk'.")},
            {"layers", propArray("Layer names containing the MEP traces (e.g. ['ЭОМ_Кабели'] or ['ОВ_Воздуховоды']). Auto-detected by discipline if omitted.", QJsonObject{{"type", "string"}})},
            {"units", propString("Drawing units: mm, cm, m, in or ft. Default: read from the drawing ($INSUNITS).")},
            {"reserve_factor", propNumber("Routing/vertical drop reserve multiplier (default 1.15).")},
            {"phases", propInt("Electrical: 1 (230V, default) or 3 (400V).")},
            {"voltage_v", propNumber("Electrical: nominal voltage in V (default 230 or 400).")},
            {"cos_phi", propNumber("Electrical: power factor cos φ (default 0.85).")},
            {"max_voltage_drop_pct", propNumber("Electrical: maximum allowable ΔU% (default 5.0).")},
            {"conductor", propString("Electrical: 'Cu' (default) or 'Al'.")},
            {"power_kw", propNumber("Electrical: explicit power per branch in kW (0 = estimate from connected luminaire/load blocks).")},
            {"flow_m3h", propNumber("HVAC: air flow per branch in m³/h (default 450).")},
            {"max_velocity_ms", propNumber("HVAC/Plumbing: max velocity in m/s (HVAC default 5.0, Plumbing default 1.5).")},
            {"flow_ls", propNumber("Plumbing: water/sewer flow per branch in l/s (default 1.5).")},
            {"is_gravity_sewer", propBool("Plumbing: true for gravity sewage slope sizing (default false).")},
            {"annotate_dwg", propBool("If true, writes GOST callout leaders + calculation schedule table back into DWG and returns Vision preview (default false).")},
            {"output_annotated_dwg", propString("Optional local output path for annotated DWG.")},
            {"scale_denominator", propNumber("Scale denominator for GOST callout/table sizing (default 100).")},
            {"save_as_new_version", propBool("When annotate_dwg=true and plot_id is given, upload annotated DWG as new version (staged in Plan Mode).")},
            {"target_project_id", propInt("Alternative: upload annotated DWG as a new document in this project.")}
        }));

    tools.append(makeToolDef(
        "publish_dwg_album",
        "Publish one or more DWG/DXF drawings (accepts drawings[], top-level plot_id for a single DB document, input_dir, or project_id; including multi-layout DWGs with configured AutoCAD PlotSettings frames, paper sizes, rotations, Window areas, and CTB stylesheets) into Vector PDF 1.4: either ONE stitched multi-page heterogeneous-format album ('merged'), separate per-layout PDFs into output_dir ('per_layout'), or 'both'. Supports A4-A0/Custom sizes, OCG layers, clickable PDF bookmarks, optional GOST Form 1 Sheet List page, stamp, visual Contact Sheet PNG, and optional use_autocad_plot=true via AutoCAD Core Console.",
        false, "cad_office",
        QJsonObject{
            {"file_path", propString("Optional single local .dwg/.dxf or Office (.docx/.doc/.xlsx/.xls/.rtf/.odt) path to publish/convert to PDF.")},
            {"drawings", propArray("Array of sheets: [{plot_id?, file_path?, sheet?, code?, name?, layout?, paper_format?, scale?, rotation_deg?, plot_style?, plot_style_path?}]. Leave paper_format/scale omitted to preserve each layout's saved AutoCAD PlotSettings.",
                                   propObjectItems(QJsonObject{{"plot_id", itemInt()}, {"file_path", itemStr()}, {"sheet", itemStr()}, {"name", itemStr()}, {"layout", itemStr()}, {"paper_format", itemStr()}, {"scale", itemStr()}, {"rotation_deg", QJsonObject{{"type", "integer"}}}, {"plot_style", itemStr()}, {"plot_style_path", itemStr()}}))},
            {"sources", propArray("Alternative: stitch ready PDFs and scans (PNG/JPG/TIF/BMP) into output_pdf keeping vectors and page sizes: [{file_path, page_range?, label?}].",
                                  propStringOrObjectItems(QJsonObject{{"file_path", itemStr()}, {"page_range", itemStr()}, {"label", itemStr()}}))},
            {"input_dir", propString("Alternative: local directory of DWG/DXF drawings to publish (all paths validated against allowed read roots).")},
            {"folder_path", propString("Alias for input_dir (must match if both are supplied).")},
            {"recursive", propBool("Scan subdirectories when using input_dir/folder_path (default false; each discovered file is checked against allowed read roots).")},
            {"project_id", propInt("Alternative: host Project ID to auto-collect DWG sheets (optionally filtered by section).")},
            {"section", propString("Optional section/complect filter when using project_id (e.g. 'АР', 'ОВ', 'ЭОМ').")},
            {"output_mode", propString("Output mode: 'merged' (default - single multi-page PDF), 'per_layout' (separate PDF file per layout into output_dir), or 'both' (per-layout PDFs + merged PDF). Atomic commit: no partial outputs on failure.")},
            {"output_dir", propString("Optional local directory for per-layout PDF files (and contact sheet PNG).")},
            {"respect_plot_settings", propBool("Honor each DWG layout's configured PlotSettings (paper size, units, margins, rotation, Window/Extents/Limits/Layout plot area, fixed scale vs Fit, PlotOrigin shift, CTB file) (default true).")},
            {"strict", propBool("Block publishing with diagnostic error if any sheet has missing CTB/XRef/raster, unsupported STB/PC3-PMP/PlotType.View, substituted SHX font, or empty output (default false).")},
            {"style_search_paths", propArray("Optional explicit directories searched for layout .ctb/.stb files (checked against allowed read roots; never scans whole disk).", itemStr())},
            {"rotation_deg", propInt("Optional explicit content rotation override (0, 90, 180, or 270 degrees CCW).")},
            {"layouts", propArray("Optional list of specific layout names to export (defaults to all non-empty Paper Space layouts sorted by TabOrder).", itemStr())},
            {"skip_empty_layouts", propBool("Skip empty Paper Space layouts (default true).")},
            {"album_title", propString("Album title for PDF metadata and Form 1 sheet list.")},
            {"code", propString("Album cipher/code.")},
            {"stage", propString("Stage (П, Р).")},
            {"include_sheet_list", propBool("Prepend Page 1 as GOST Form 1 'Ведомость рабочих чертежей' (default true for 'merged', false for 'per_layout'/'both').")},
            {"watermark_text", propString("Optional production stamp text e.g. 'В ПРОИЗВОДСТВО РАБОТ' or 'ЧЕРНОВИК'.")},
            {"watermark_subtext", propString("Optional stamp subtext (date / signature).")},
            {"watermark_red", propBool("Use red stamp instead of blue (default false).")},
            {"plot_style", propString("Plot style: 'auto' (default - respects each layout's CTB stylesheet e.g. monochrome.ctb), 'color', or 'monochrome'.")},
            {"plot_style_path", propString("Optional path to a native AutoCAD .ctb/.stb plot style table applied to every album sheet.")},
            {"use_autocad_plot", propBool("If true and AutoCAD Core Console (accoreconsole.exe) is installed, plot each drawing/layout to PDF via AutoCAD Core Console (DWG To PDF.pc3 + companion fonts/CTB/PC3) instead of native AiDwgCore (default false). Use when the user explicitly requests printing/PDF via AutoCAD Core Console.")},
            {"output_pdf", propString("Optional local output .pdf path for merged/both modes.")},
            {"render_contact_sheet", propBool("Render a visual thumbnail contact sheet PNG of published album pages (default true).")},
            {"upload_to_project", propBool("Upload resulting album PDF into project_id (staged in Plan Mode).")},
            {"target_project_id", propInt("Optional Project ID to upload album PDF.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading.")}
        }));

    tools.append(makeToolDef(
        "extract_dwg_boq",
        "Automated GOST 21.110-2013 Quantity Takeoff (ВОР / Спецификация) & Room Finishing breakdown directly from 1 or many DWG drawings (including cross-XRef room classification of MEP equipment): outputs standardized 9-column GOST 21.110 rows (equipment шт., linear cables/ducts/pipes with reserve м, hatched/room areas м²), room finishing areas, AND optionally builds a printable GOST 21.110 Form 1 Specification Sheet DWG.",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Single host DWG plot_id (auto-loads v_xref2dwg underlays).")},
            {"plot_ids", propArray("Multiple host DWG plot_ids for aggregated takeoff.", QJsonObject{{"type", "integer"}})},
            {"project_id", propInt("Alternative: host Project ID to aggregate across DWGs (filtered by section).")},
            {"section", propString("Optional section filter when using project_id.")},
            {"file_path", propString("Optional local .dwg/.dxf path.")},
            {"files", propArray("Optional local .dwg/.dxf paths (string paths or {file_path, plot_id?} objects).",
                                propStringOrObjectItems(QJsonObject{{"file_path", itemStr()}, {"plot_id", itemInt()}}))},
            {"units", propString("Drawing units: mm, cm, m, in or ft. Default: read from every drawing ($INSUNITS).")},
            {"ceiling_height_m", propNumber("Ceiling height in m for wall finishing area calculation (default 3.0).")},
            {"generate_spec_dwg", propBool("Also generate native GOST 21.110-2013 Form 1 Specification Sheet DWG + Vision preview (default false).")},
            {"output_spec_dwg", propString("Optional local output path for Spec Sheet DWG.")},
            {"code", propString("Optional cipher for Spec Sheet DWG title block.")},
            {"upload_to_project", propBool("Upload Spec Sheet DWG into project_id (staged in Plan Mode).")},
            {"target_project_id", propInt("Optional Project ID to upload Spec Sheet DWG.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading.")}
        }));

    tools.append(makeToolDef(
        "build_gost_docx",
        "Universal Word (.docx) builder: creates ANY doc (`doc_type='standard'` or `include_gost_frame=false`) OR GOST R 21.101-2020 with frame/Form 5 & 6 (`gost_*`, default). Supports custom `default_font`/size/colors, margins, columns, headers/footers/`page_numbers`, mixed A4/A3/A5/Letter/Legal pages, rich `runs[]` (incl. `url` hyperlinks, color, highlight, shading, underline), inline markup (`**b**`, `*i*`, `++u++`, `~~s~~`, `{color:...}`, `{bg:...}`), `callout`/`quote`/`divider`, zebra tables, images, TOC, templates.",
        false, "cad_office",
        QJsonObject{
            {"doc_type", propString("'standard'|'report'|'contract'|'letter' (no GOST frame) or 'gost_text_doc' (default), 'gost_21_110_spec', 'gost_drawing_list'.")},
            {"include_gost_frame", propBool("GOST frame & stamps (default true for gost_*, false otherwise).")},
            {"default_font", propString("Body font family (default 'Times New Roman').")},
            {"default_font_size_pt", propNumber("Body font size in pt (default 12).")},
            {"default_color", propString("Body text color (#RRGGBB or name).")},
            {"heading_color", propString("Heading1..6 color (#RRGGBB or name).")},
            {"margins_mm", propObject("Custom margins in mm: {top,bottom,left,right}.")},
            {"columns", propInt("Text columns (1..3).")},
            {"header_text", propString("Running header text (non-GOST; optional header_align).")},
            {"footer_text", propString("Running footer text (non-GOST; optional footer_align).")},
            {"page_numbers", propBool("Live PAGE/NUMPAGES in custom footer (non-GOST).")},
            {"orientation", propString("'portrait', 'landscape', or 'auto' (pages[] can override).")},
            {"paper_size", propString("'A4' (default), 'A3', 'A5', 'Letter', or 'Legal'.")},
            {"template_plot_id", propInt("Optional host plot_id of a corporate .docx template (e.g. from project -1): preserves its GOST frame, headers/footers/emblem/styles and fills its body with `pages`/`blocks`.")},
            {"template_path", propString("Optional local path to a corporate .docx template.")},
            {"replacements", propObject("Optional text replacements in template headers/footers when using template_plot_id/template_path.")},
            {"doc_properties", propObject("Optional Custom Document Properties (docProps/custom.xml DOCPROPERTY fields) to store in the generated .docx.")},
            {"title", propString("Document title (shown in Form 5 stamp and host document card).")},
            {"project_name", propString("Project / object name for Form 5 stamp (alias: object_name).")},
            {"object_name", propString("Alias of project_name for Form 5 stamp.")},
            {"organization", propString("Design organization name for Form 5 stamp (bottom-right box).")},
            {"organization_logo_path", propString("Optional local PNG/JPEG path of the organization emblem/logo to embed into Form 5's bottom-right organization box.")},
            {"organization_logo_plot_id", propInt("Optional host plot_id of a PNG/JPEG organization emblem/logo to embed into Form 5's bottom-right box.")},
            {"developer", propString("Developer surname (Разраб.) for Form 5 stamp.")},
            {"checker", propString("Checker surname (Пров.) for Form 5 stamp.")},
            {"gip", propString("Chief project engineer surname (ГИП) for Form 5 stamp.")},
            {"norm_control", propString("Norm-control surname (Н.контр.) for Form 5 stamp.")},
            {"approver", propString("Approver surname (Утв.) for Form 5 stamp.")},
            {"pages", propArray("Arbitrary multi-page layout (auto-separated by page breaks or section breaks when orientation/paper_size changes!). Each page object supports: orientation? ('portrait'|'landscape'), paper_size? ('A4'|'A3'), heading, heading_level (1..3), blocks[], paragraphs[], bullets[], numbered_list[], table ({caption?, headers?, header_rows?, header_fill? (empty/white by default per GOST 2.105), rows (strings or {text,colspan?,rowspan?,bold?,align?,fill?}), col_widths_pct?}), images ([{file_path?|image_plot_id?, width_mm?, caption?}]).",
                                wordPageItemSchema())},
            {"blocks", propArray("Arbitrary ordered array of typed blocks: {type:'heading', text, level?:1..3, align?}, {type:'paragraph', text (supports **bold**, *italic*, ^{sup}, _{sub}), align?, bold?, italic?, font_size_pt?, indent_first_line?}, {type:'bullet_list'|'numbered_list', items:[]}, {type:'table', caption?, headers?, header_rows?, header_fill? (white by default per GOST 2.105), rows, col_widths_pct?, font_size_pt?}, {type:'image', file_path?|image_plot_id?, width_mm?, caption?}, {type:'toc', title?:'СОДЕРЖАНИЕ', max_level?:3}, {type:'page_break'}.",
                                 wordBlockItemSchema())},
            {"header_fill", propString("Optional default hex fill color for table header rows (e.g. 'EAEAEA'); omitted/empty = white GOST 2.105 / GOST R 21.101 table header (default).")},
            {"content_json", propString("Optional fallback: JSON string with {\"pages\":[...],\"blocks\":[...]} if a provider strips nested arrays.")},
            {"intro_text", propString("Optional intro paragraphs (legacy mode when `pages`/`blocks` are omitted).")},
            {"headers", propArray("Optional table column headers (legacy mode when `pages`/`blocks` are omitted).")},
            {"rows", propArray("Optional array of table rows (legacy mode when `pages`/`blocks` are omitted).",
                               QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}})},
            {"also_export_pdf", propBool("Also convert the generated .docx to PDF via Word COM/LibreOffice with updated TOC & page fields (default false).")},
            {"preview_pages", propInt("When also_export_pdf=true, render first N PDF pages (0..4) as Vision images for visual self-check.")},
            {"output_path", propString("Optional output .docx path.")},
            {"project_id", propInt("Optional Project ID to upload the generated .docx into the host project (staged in Plan Mode).")},
            {"code", propString("Document cipher/code (shown in Form 5 & Form 6 stamps and host document card; aliases: cipher, doc_code).")},
            {"cipher", propString("Alias of code for Form 5 & Form 6 stamps.")},
            {"sheet", propString("Sheet number.")},
            {"stage", propString("Stage (П, Р, ПД, РД — shown in Form 5 stamp and host document card).")},
            {"section", propString("Section/complect.")},
            {"name_top", propString("Top title for host document card.")},
            {"name", propString("Main document title for host document card.")},
            {"type_id", propInt("Document tree branch ID (id_type from list_document_tree_types(project_id)) belonging to this project's tree when uploading.")},
            {"tree_leaf_name", propString("Optional branch/subsection name or path from list_document_tree_types(project_id).")},
            {"version_int", propString("Optional internal version string when uploading (defaults to '1').")}
        }));

    tools.append(makeToolDef(
        "parse_expertise_remarks",
        "Parse an Expertise / MGE / GGE / Customer remarks document (PDF including scans, DOCX, DOC, XLSX, XLS, RTF, TXT) into structured numbered remark items with detected norm references (СП/ГОСТ/ПП РФ) and section hints, plus automatically loads the project's volumes (v_proj_consist), sections, and active engineers so you can map every remark to its volume and executor.",
        true, "expertise",
        QJsonObject{
            {"plot_id", propInt("Host document ID of the remarks file (or pass file_path).")},
            {"file_path", propString("Local path to the remarks file (e.g. dragged into chat).")},
            {"project_id", propInt("Project ID (auto-detected from plot_id if omitted) for loading volumes & engineers.")},
            {"max_remarks", propInt("Maximum remarks to return (default 150, max 300). The result gives total_remarks_found and a warning when more were found.")},
            {"first_remark", propInt("Ordinal number of the first remark to return (default 1); use it to read a long list in parts.")}
        }));

    tools.append(makeToolDef(
        "build_expertise_response_docx",
        "Generate an official Landscape A4 Word (.docx) MGE/GGE/Customer expertise response table (Сводная таблица ответов на замечания экспертизы) with repeating GOST header rows (white by default; optional header_fill), object/cipher header, GIP signature block, optional companion .xlsx, and optional upload into the host project (staged in Plan Mode).",
        false, "expertise",
        QJsonObject{
            {"title", propString("Document title (default 'Сводная таблица ответов на замечания экспертизы').")},
            {"header_fill", propString("Optional hex fill color for header row (empty/white by default per GOST).")},
            {"expertise_name", propString("Expertise body name (e.g. 'ГАУ г. Москвы «Мосгосэкспертиза»').")},
            {"object_name", propString("Full capital construction object name.")},
            {"cipher", propString("Project/document cipher.")},
            {"letter_ref", propString("Reference to remarks letter/conclusion.")},
            {"gip_name", propString("GIP full name for signature block.")},
            {"remarks", propArray("Array of remark/response rows: [{remark_num, section, remark_text, norm_ref?, response_text, changed_sheets?, executor?, status?}].",
                                  QJsonObject{
                                      {"type", "object"},
                                      {"properties", QJsonObject{
                                          {"remark_num", propString("Remark number.")},
                                          {"section", propString("Section/volume (e.g. 'Том 3 (АР)').")},
                                          {"remark_text", propString("Original remark text.")},
                                          {"norm_ref", propString("Optional normative reference.")},
                                          {"response_text", propString("Engineer's response / corrective action taken.")},
                                          {"changed_sheets", propString("Modified drawing sheets / document cipher.")},
                                          {"executor", propString("Responsible engineer.")},
                                          {"status", propString("Optional status (e.g. 'Устранено', 'В работе').")}
                                      }},
                                      {"required", QJsonArray{"remark_text", "response_text"}}
                                  })},
            {"also_build_xlsx", propBool("Also generate a matching Excel (.xlsx) companion file (default false).")},
            {"output_path", propString("Optional output .docx path.")},
            {"project_id", propInt("Optional Project ID to upload the generated .docx into the host project.")},
            {"code", propString("Document cipher for host document card.")},
            {"sheet", propString("Sheet number.")},
            {"stage", propString("Stage.")},
            {"section", propString("Section.")},
            {"name_top", propString("Top title for host document card.")},
            {"name", propString("Main document title for host document card.")}
        },
        {"remarks"}));

    tools.append(makeToolDef(
        "web_search",
        "OPTIONAL on-demand tool: call ONLY when the user asks to verify current RF building norms (ГОСТ, СП, СНиП, ПП РФ, ФЗ) online, check equipment datasheets/catalogs, look up public technical facts, or search public web resources. Prefer passing `queries` (1–5 parallel queries merged without duplicates) when checking a norm or topic from multiple angles. Set search_type='images' (or use search_web_images directly) to find reference photos/diagrams/silhouettes! STRICT PRIVACY RULE: NEVER include confidential project names, addresses, customer names, contract numbers, or personal data in queries.",
        true, "web",
        QJsonObject{
            {"url", propString("Open this known public http(s) address instead of searching: returns the text of a web page or of a PDF/DOCX/XLSX document, or attaches an image. Do not combine with query.")},
            {"offset_chars", propInt("With url: character offset of the next chunk (default 0).")},
            {"max_chars", propInt("With url: max characters to return (default 18000, max 40000).")},
            {"query", propString("Single public search query, e.g. '\"СП 60.13330.2020\" действующий изменения' or 'Wilo CronoLine IL 50/160 характеристики'.")},
            {"queries", propArray("Optional batch of 1–5 public search queries to run in parallel and merge (preferred when checking a norm/topic from multiple angles).", itemStr())},
            {"search_type", propEnum("Optional search mode: 'web' (default text/normative search) or 'images' (reference images/diagrams).", {"web", "images"})},
            {"site", propString("Optional domain restriction, e.g. 'docs.cntd.ru' or 'minstroyrf.gov.ru'.")},
            {"max_results", propInt("Max search results (default 6, max 15).")},
            {"allow_wikipedia_fallback", propBool("Explicitly allow Wikipedia encyclopedia fallback if free DuckDuckGo/Bing search is blocked (default false).")}
        },
        {}));

    tools.append(makeToolDef(
        "search_web_images",
        "OPTIONAL on-demand public image search (Wikimedia Commons + Openverse CC/PD library + configured Tavily/Brave/SearXNG): finds reference photos, silhouettes, technical diagrams, equipment pictures, or human figures, automatically downloads top N images locally and attaches them for immediate Vision inspection (e.g. as visual reference before drafting in build_dwg_drawing). STRICT PRIVACY RULE: use only generic non-confidential keywords (Russian or English; short English phrases like 'human figure silhouette' or 'person standing front view' give the richest results).",
        true, "web",
        QJsonObject{
            {"query", propString("Public image search query in Russian or English, e.g. 'human standing silhouette', 'person front view proportions', 'человек силуэт'.")},
            {"max_results", propInt("Max image results to return (default 6, max 15).")},
            {"download_top", propInt("Number of top found images to download locally and send to Vision (default 2, range 0..4).")}
        },
        {"query"}));

    tools.append(makeToolDef(
        "fetch_web_page",
        "Download and extract clean readable text and links from a public HTTP/HTTPS web page (strips nav/sidebar/footer boilerplate, preserves Markdown links + returns `links` array), OR download & extract full text from public PDF/DOCX/XLSX/DOC/XLS/RTF documents (e.g. ГОСТ/СП PDFs, equipment datasheets up to 15 MB), OR download a public image URL (PNG/JPEG/WEBP) locally and attach it for Vision inspection. Supports pagination via offset_chars/max_chars. Private/local IPs are strictly blocked (SSRF protection).",
        true, "web",
        QJsonObject{
            {"url", propString("Full public http:// or https:// URL to read (web page, direct PDF/DOCX/XLSX document URL, or direct image URL).")},
            {"offset_chars", propInt("Character offset for reading subsequent chunks of long pages/documents (default 0).")},
            {"max_chars", propInt("Max extracted text characters to return (default 18000, max 40000).")},
            {"allow_documents", propBool("Allow downloading and parsing PDF/DOCX/XLSX/DOC/XLS/RTF documents by URL (default true).")},
            {"allow_image", propBool("Allow downloading image URLs locally for Vision inspection (default true).")},
            {"strip_boilerplate", propBool("Strip navigation/sidebar/footer/form chrome on HTML pages with automatic fallback (default true).")}
        },
        {"url"}));

    tools.append(makeToolDef(
        "engineering_calc",
        "OPTIONAL on-demand deterministic pure-C++ engineering calculator: call ONLY when the user's task requires arithmetic verification, unit conversion, BOQ/specification sum/VAT checking, multi-line scripted calculation with SI units/matrices/solvers, or normative engineering calculation (do NOT call on general search/overview questions!). Supports modes: 'expression', 'convert', 'table_sum', 'formula', 'registry', 'list_procedures', and 'notebook' (alias: solve_engineering_notebook). Supports normative calculators: heat_loss_radiators (СП 50/60.13330), electrical_groups_load_drop (СП 256/ПУЭ-7), hydraulic_pipe_sizing (СП 30/60.13330), and preliminary_structural_sizing (балка/стропило/фундамент — предварительный подбор; требует проверки конструктором/МКЭ).",
        true, "engineering",
        QJsonObject{
            {"mode", propString("Mode: 'expression' | 'convert' | 'table_sum' | 'formula' | 'registry' | 'list_procedures' | 'notebook' (auto-detected if omitted).")},
            {"script", propString("Multi-line calculation script for mode='notebook' (supports variables, fn/lambdas, loops, matrices, solve_linear(A,b), solve_root(fn(x)=>...,a,b), SI unit literals like 12.5_kN*4200_mm, .to('kN*m'), assert()).")},
            {"code", propString("Alias of 'script' for mode='notebook'.")},
            {"expression", propString("Math expression for mode='expression', e.g. 'sqrt(3) * 380 * 42.5 * 0.85 / 1000'.")},
            {"expressions", propArray("Batch array of math expressions to evaluate at once.")},
            {"value", propNumber("Numeric value for mode='convert'.")},
            {"from_unit", propString("Source unit for mode='convert', e.g. 'Гкал/ч', 'МПа', 'м3/ч', 'л/с', 'мм2', 'C'.")},
            {"to_unit", propString("Target unit for mode='convert', e.g. 'кВт', 'бар', 'м вод.ст.', 'л/с', 'м2', 'K'.")},
            {"items", propArray("Row objects for mode='table_sum': [{name, qty, unit_price?, unit_weight?, total?}]. Unreadable cells are refused and listed in unreadable_cells.",
                                propObjectItems(QJsonObject{{"name", itemStr()}, {"qty", itemNum()}, {"unit_price", itemNum()}, {"unit_weight", itemNum()}, {"total", itemNum()}}))},
            {"vat_rate", propNumber("VAT in percent for mode='table_sum' (e.g. 20, not 0.2; default 0).")},
            {"vat_included", propBool("True if prices in items already include VAT (default false).")},
            {"expected_total", propNumber("Claimed grand total to verify against computed total.")},
            {"expected_weight", propNumber("Claimed total weight to verify against computed weight.")},
            {"formula", propString("Formula/procedure name: three_phase_current | single_phase_current | voltage_drop | pipe_flow | heat_loss_radiators | electrical_groups_load_drop | short_circuit_phase_zero | hydraulic_pipe_sizing | duct_aerodynamics_sizing | preliminary_structural_sizing | frame_beam_2d_3d_fea | hydraulic_duct_network_solver | electrical_distribution_tree | mechanical_tolerance_chain | pipe_volume | heat_power | steel_pipe_weight | concrete_volume.")},
            {"procedure", propString("Registry procedure ID for mode='registry': frame_beam_2d_3d_fea (2D/3D FEA frame/beam/truss/shaft + N/Q/M cad_diagrams), hydraulic_duct_network_solver (Hardy-Cross pipe/duct network + pump/fan point), electrical_distribution_tree (radial tree dU%, Ik3/Ik1, selectivity + schematic_graph), mechanical_tolerance_chain (min-max/3sigma + ISO 286 fits), heat_loss_radiators, electrical_groups_load_drop, short_circuit_phase_zero, hydraulic_pipe_sizing, duct_aerodynamics_sizing, preliminary_structural_sizing.")},
            {"inputs", propObject("Structured inputs object for registry procedures or notebook scripts (alternative to flat params).")},
            {"params", propObject("Named numeric parameters for mode='formula', e.g. {P_kw: 45, U_v: 380, cos_phi: 0.85}.")},
            {"calc_profile", propString("Voltage profile: gost_29322_2014 (400/230 V) | gost_32144_2013 (380/220 V) | pue_legacy_380 (380/220 V, default of mode=formula) | nec_us_480.")},
            {"precision", propInt("Rounding decimals (default 6).")}
        }));

    tools.append(makeToolDef(
        "solve_engineering_notebook",
        "Sandboxed deterministic pure-C++20 engineering calculation notebook (zero filesystem/network/Python, <=2000ms budget). Use for any non-standard mechanics, frames/beams (solve_linear(A, b) Gaussian elimination), implicit hydraulics like Colebrook-White (solve_root(fn(x)=>..., a, b) Brent; f(a) and f(b) must differ in sign), tabular aggregations, assertions, and strict SI dimensional algebra [L,M,T,I,Theta,N] (e.g. 12.5_kN * 4200_mm -> .to('kN*m'); adding 10_kW + 5_MPa immediately raises a line-numbered unit error). Returns structured inputs, steps, results with SI units, assertions, and markdown_report.",
        true, "engineering",
        QJsonObject{
            {"script", propString("Multi-line calculation script. Supports let/const, compound assign (+=/-=/*=/=), if/else, while, for (i=0;i<n;i+=1) / for (x in arr), fn name(a,b){...}, lambda fn(x)=>expr, vectors/matrices, solve_linear(A,b), solve_root(f,a,b[,tol,max_iter]), det, transpose, matmul/A*B, dot, norm, sum/mean/min/max, ln/log10/log(x,base), unit literals (mm,m,N,kN,Pa,kPa,MPa,GPa,W,kW,V,A,Ohm,kg,s,h,m2,m3,m3_h,deg,rad...), to(x,'kN*m')/x.to('kN*m'), kelvin(t)/celsius(T), round/ceil/floor(x,'unit'), input/step/output/assert.")},
            {"code", propString("Alias of 'script'.")},
            {"inputs", propObject("Optional pre-populated variables (numbers, arrays, strings, or {value, unit} objects).")},
            {"max_time_ms", propInt("Optional wall-clock timeout in ms (50..2000, default 2000).")},
            {"max_steps", propInt("Optional operation step limit (100..500000, default 200000).")}
        }));

    tools.append(makeToolDef(
        "run_engineering_calc",
        "Deterministic normative C++ calculation registry (AiCalcRegistry): executes heat_loss_radiators (СП 50/60.13330), electrical_groups_load_drop (СП 256/ПУЭ-7 с проверкой координации Ib <= In <= Iz, X0 и temp_c), short_circuit_phase_zero (токи КЗ Ik1/Ik3 и кратность отсечки B/C/D), hydraulic_pipe_sizing (СП 30/60.13330), duct_aerodynamics_sizing (круглые и прямоугольные воздуховоды), preliminary_structural_sizing (балка 1..3 пролёта/консоль/защемление + срез, стропило, фундамент), system solvers frame_beam_2d_3d_fea (рамы, балки, фермы), mechanical_tolerance_chain (посадки, размерные цепи), hydraulic_duct_network_solver (сети труб и воздуховодов), electrical_distribution_tree (щиты и линии от ТП), or lists available procedures.",
        true, "engineering",
        QJsonObject{
            {"action", propString("Action: 'execute' (default) or 'list_procedures'.")},
            {"procedure", propString("Procedure ID or alias: heat_loss_radiators (heat_loss, radiator_sizing), electrical_groups_load_drop (eom_groups), short_circuit_phase_zero (short_circuit, ik1), hydraulic_pipe_sizing (pipe_sizing, hvac_pipe_sizing), duct_aerodynamics_sizing (duct_sizing, hvac_duct_sizing), preliminary_structural_sizing (beam_sizing, rafter_sizing, foundation_sizing), three_phase_current, single_phase_current, voltage_drop, pipe_flow.")},
            {"calc_profile", propString("Voltage profile: 'gost_29322_2014' (400/230 V, default) | 'gost_32144_2013' (380/220 V) | 'pue_legacy_380' (380/220 V) | 'nec_us_480'.")},
            {"inputs", propObject("Procedure input parameters matching procedure meta (required_inputs / optional_inputs).")},
            {"input_sources", propObject("Optional source provenance map per input key, e.g. {L_m: 'model_extracted'}.") }
        }));

    tools.append(makeToolDef(
        "verify_mep_graph",
        "Extract a connected MEP network graph (AiMepGraphExtractor) from segments/connectors (collapsing double-line pairs, honoring explicit connectors, applying reserve factor) and optionally verify each branch against AiCalcRegistry normative procedures (AiMepGraphCalcVerifier) returning JSON + Markdown verification protocol.",
        true, "engineering",
        QJsonObject{
            {"segments", propArray("Array of segment objects {segment_id?, sheet_handle?, layer?, start_m:[x,y,z], end_m:[x,y,z], diameter_or_section?, is_double_line_pair?, double_line_pair_id?}.")},
            {"connectors", propArray("Optional array of explicit connectors {connector_id?, kind: tee|cross|transition|elbow|equipment_port, position_m:[x,y,z], layer?, sheet_handle?}.")},
            {"endpoint_snap_tolerance_m", propNumber("Endpoint snapping tolerance in meters (default 0.05).")},
            {"design_reserve_factor", propNumber("Length reserve multiplier >= 1.0 (default 1.10).")},
            {"length_rounding_decimals", propInt("Rounding decimals for lengths (default 2).")},
            {"merge_crossing_without_connector", propBool("Merge crossing lines without explicit connector (default false).")},
            {"branch_inputs", propArray("Optional array of branch verification specs {component_id, branch_label, procedure_id, calc_profile_id?, parameters, reference_value?, reference_output_key?, allowed_abs_tolerance?}.")},
            {"norm_reference", propObject("Optional normative reference freshness metadata {norm_id, publisher, edition, verified_at_utc, confirmed_source, max_cache_age_days}.")}
        },
        {"segments"}));

    tools.append(makeToolDef(
        "link_cross_source_revisions",
        "Cross-source provenance reconciliation (AiCrossSourceLinker) across IFC, DWG, XLSX, and PDF records with alias dictionary, confirmed mappings, stale-revision detection, XRef mirror exclusion, and optional incremental discipline register evaluation (AiIncrementalDisciplineRegister).",
        true, "engineering",
        QJsonObject{
            {"records", propArray("Array of cross-source records {source_kind: ifc|dwg|xlsx|pdf, source_id, revision_id, instance_key, canonical_key, display_name?, quantity, unit, is_xref_mirror?, xref_origin_source_id?, attributes?}.")},
            {"alias_dictionary", propObject("Optional alias->canonical_key map.")},
            {"expected_revisions", propObject("Optional source_id->expected_revision_id map to flag stale bindings.")},
            {"confirmed_mappings", propArray("Optional confirmed mappings {source_instance_key, target_canonical_key, bound_revision_id, confirmed_by}.")},
            {"quantity_tolerance", propNumber("Quantity match tolerance (default 0.001).")},
            {"discipline_rows", propArray("Optional rows for AiIncrementalDisciplineRegister {row_key, ifc_global_id?, dwg_region_handle?, xlsx_cell_ref?, discipline?, measured_quantity, spec_quantity, calc_procedure_id?, calc_inputs?, calc_profile_id?, revision_id?}.")},
            {"register_id", propString("Optional cache key for incremental discipline register updates across calls (falls back to project_dir).")},
            {"removed_row_keys", propArray("Optional row keys to delete during incremental update.", itemStr())},
            {"manual_remarks", propObject("Optional row_key->remark strings preserved across incremental updates.")},
            {"force_full_rebuild", propBool("Force fullRebuild even when register_id is cached (default false).")}
        }));

    tools.append(makeToolDef(
        "audit_normative_references",
        "OPTIONAL on-demand tool: call ONLY when the user asks to check normative compliance / GOST / SP / SNiP actuality or during a dedicated document/drawing review (do NOT run automatically on unrelated queries!). Scans Word, Excel, PDF, DWG/DXF, or plain text for all RF normative references (ГОСТ, ГОСТ Р, СП, СНиП, СанПиН, ПУЭ, НПБ, ПП РФ, ФЗ), flags superseded editions against a curated 60+ RF norm registry with exact replacements, warns on legacy СНиП/НПБ, and optionally verifies unknown norms online on docs.cntd.ru (verify_online=true).",
        true, "engineering",
        QJsonObject{
            {"plot_id", propInt("Host document/drawing ID to scan.")},
            {"file_path", propString("Local file path to scan (alternative to plot_id).")},
            {"text", propString("Direct plain text to scan (alternative to plot_id/file_path).")},
            {"verify_online", propBool("If true and web search is enabled, verifies unknown norms online on docs.cntd.ru (default false).")},
            {"max_online_checks", propInt("Max unknown norms to check online (default 5, max 10).")}
        }));

    tools.append(makeToolDef(
        "compare_document_versions",
        "Compare two historical versions of a single host project document/drawing (plot_id + optional version_old/version_new; defaults to comparing the two most recent versions!), OR two different documents (plot_id_old + plot_id_new), OR two local files (file_path_old + file_path_new). Produces structured diffs for Word/PDF/text (ordered paragraphs & tables), Excel (full-range OOXML cells, values and formulas without recalculation), and DWG/DXF (attributes, layers, blocks, texts, XRefs, and geometry). Reports `complete`/`incomplete`, `input_truncated` vs `changes_truncated`; if `ok=false` with partial `result`, comparison is incomplete and must NOT be reported as identical.",
        true, "engineering",
        QJsonObject{
            {"plot_id", propInt("Single Host document ID to compare two of its versions from history (v_dwg).")},
            {"version_old", propInt("Older version number of plot_id (optional; omit to auto-pick previous version).")},
            {"version_new", propInt("Newer version number of plot_id (optional; omit to auto-pick latest version).")},
            {"plot_id_old", propInt("First Host document ID when comparing two different documents.")},
            {"plot_id_new", propInt("Second Host document ID when comparing two different documents.")},
            {"file_path_old", propString("Local path of older file (alternative to plot_id).")},
            {"file_path_new", propString("Local path of newer file (alternative to plot_id).")},
            {"max_diffs", propInt("Max change entries to return in output (default 120, max 500; caps output and sets changes_truncated=true without hiding completeness).")},
            {"max_read_chars", propInt("Max characters to read per text/Word/PDF document across paginated chunks (default 2000000); exceeding it marks input_truncated=true and incomplete=true.")}
        }));

    tools.append(makeToolDef(
        "inspect_pdf_booklet",
        "Inspect a PDF booklet/drawing set (GOST 2.301 paper formats, orientation anomalies, blank/scan/text-layer audit), optionally build a visual Redline-Diff against a baseline PDF (`compare_with_path` + optional `output_diff_pdf` & Vision PNGs with sheet-code/content matching and shift compensation), or convert a vector PDF drawing page — OR a raster scan PDF / PNG / JPG / TIFF drawing image (`vectorize_raster_scan=true`) — directly into editable UTF-8 DXF in real mm (`export_dxf_path`, `export_page`, `drawing_scale`) with zero external dependencies.",
        true, "documents",
        QJsonObject{
            {"plot_id", propInt("Host PDF document ID to inspect.")},
            {"file_path", propString("Local PDF file path to inspect (newer revision when compare_with_path is given; may also be a raster drawing .png/.jpg/.tif/.bmp when export_dxf_path is set).")},
            {"max_pages_detail", propInt("Max per-page records to include in output (default 200).")},
            {"compare_with_path", propString("Optional baseline/older local PDF path for visual Redline-Diff (AiPdfVisualDiffEngine: title-block/content sheet pairing, shift compensation, table diff, and changed regions).")},
            {"output_diff_pdf", propString("Optional output .pdf path to write a multi-page Redline-Diff PDF containing changed sheets.")},
            {"include_diff_images", propBool("Attach Redline PNG vision images of the most changed sheets when compare_with_path is set (default true).")},
            {"max_diff_images", propInt("Maximum Redline vision PNG images to attach (default 4, range 1..12).")},
            {"export_dxf_path", propString("Optional output .dxf path to extract vector geometry and text (or vectorize a raster scan) into an AutoCAD DXF in real mm.")},
            {"export_page", propInt("1-based PDF page number to extract to DXF when export_dxf_path is set (default 1).")},
            {"drawing_scale", propString("Drawing scale for PDF/Scan->DXF real mm conversion, e.g. '1:100', '1:50', '2:1', or '100' (default '1:1').")},
            {"dxf_layer_mode", propEnum("DXF layer grouping mode for vector export: 'kind' (default), 'color', or 'source' (PDF optional-content layers).", {"kind", "color", "source"})},
            {"vectorize_raster_scan", propBool("When true, automatically vectorizes raster-only PDF scan pages (Sauvola binarization, deskew, Zhang-Suen skeletonization, Kasa/Pratt circles & arcs, OCR text layer) into DXF (default false; always enabled for .png/.jpg/.tif/.bmp inputs).")},
            {"raster_dpi", propInt("Scan resolution. Image files: defaults to the resolution stored in the file (300 if absent), 50..2400. PDF scan pages: rendering DPI, default 300, 150..600; the scale does not depend on it.")},
            {"overwrite_dest", propBool("Allow overwriting an existing output_diff_pdf or export_dxf_path file (default false).")}
        }));

    tools.append(makeToolDef(
        "merge_pdf_files",
        "Merge multiple PDF documents (including per-layout PDFs exported by publish_dwg_album) and/or raster scans (PNG/JPG/TIF/BMP) from local files (file_path) or host storage (plot_id) into a single lossless vector multi-format PDF booklet while preserving exact per-page dimensions (A4/A3/A2/A1/A0) and orientations, adding clickable PDF bookmarks (/Outlines). Supports page_range per source (e.g. '1-5,8').",
        false, "documents",
        QJsonObject{
            {"sources", propArray("Ordered list of sources to merge: [{plot_id? or file_path?, page_range?, label?}].",
                                  propObjectItems(QJsonObject{{"plot_id", itemInt()}, {"file_path", itemStr()}, {"page_range", itemStr()}, {"label", itemStr()}}))},
            {"title", propString("PDF document title metadata, e.g. 'Том 5.1 Электроснабжение'.")},
            {"output_path", propString("Optional local output .pdf path (auto-generated in temp dir if omitted).")},
            {"add_bookmarks", propBool("Add clickable PDF bookmarks (/Outlines) per merged source (default true).")},
            {"dpi", propInt("Render DPI for raster images / fallback path (default 180, range 96..300).")},
            {"upload_project_id", propInt("Optional Project ID to upload the merged PDF as a new host project document.")},
            {"upload_plot_id", propInt("Optional existing plot_id to upload as a new version.")},
            {"create_new_version", propBool("When upload_plot_id is given: true (default) creates a native new document version; false updates file in current version.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading as a new document.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading as a new document.")},
            {"code", propString("Optional cipher/code when creating a new host project document.")},
            {"name_top", propString("Optional upper document name.")},
            {"name_bottom", propString("Optional lower document name.")},
            {"stage", propString("Optional stage (ПД/РД).")},
            {"section", propString("Optional section/mark (ЭОМ, ОВ, ВК...).")}
        },
        {"sources"}));

    tools.append(makeToolDef(
        "audit_ifc_model",
        "Pure-C++ MGE / SP 333 entrance-control audit of an OpenBIM .ifc file (IFC2x3/IFC4/IFC4X3, local file_path or host plot_id, works without Revit/Navisworks): checks schema, spatial hierarchy (IfcProject→IfcSite→IfcBuilding→IfcBuildingStorey), SI units, GlobalId validity & duplicates, orphan elements without storey, coordinate outliers (>5 km), IfcSpace completeness, PropertySets & KSI/MGE classification coverage, computes readiness score (0..100) + green/yellow/red traffic light, auto-drafts Russian MGE BIM Help text (suggested_bim_help), and optionally exports a 2-sheet Excel remarks report.",
        true, "bim",
        QJsonObject{
            {"file_path", propString("Local path to .ifc file (optional if plot_id provided).")},
            {"plot_id", propInt("Host document ID of an .ifc file (optional if file_path provided).")},
            {"expected_code", propString("Optional expected project/volume cipher to verify against IFC filename/project/building.")},
            {"export_report_xlsx", propString("Optional local .xlsx path to save a 2-sheet MGE entrance-control audit report.")},
            {"clash_check", propBool("true: find 3D clashes between disciplines instead of the audit (one federated model in file_path, or file_path + file_path_b).")},
            {"file_path_b", propString("Clash check: second discipline .ifc model.")},
            {"classes_a", propStringArray("Clash check: IFC classes of the first discipline (default architecture and structure).")},
            {"classes_b", propStringArray("Clash check: IFC classes of the second discipline (default MEP).")},
            {"clearance_m", propNumber("Clash check: required clearance in metres (default 0).")},
            {"contact_tolerance_m", propNumber("Clash check: surface touch tolerance in metres (default 0.001).")},
            {"output_bcf_path", propString("Clash check: optional .bcfzip issue archive.")},
            {"max_issues", propInt("Max issue groups to return (default 50, max 300).")}
        }));

    tools.append(makeToolDef(
        "extract_ifc_boq",
        "Extract per-storey Room Explication (IfcSpace numbers, Russian names, areas m², volumes m³) and building/MEP element BOQ (ВОР: counts, lengths, areas, volumes grouped by Russian category, type, and storey) directly from an OpenBIM .ifc file (file_path or plot_id). Optionally exports a formatted GOST Excel Pro (.xlsx) workbook with live =SUM formulas.",
        true, "bim",
        QJsonObject{
            {"file_path", propString("Local path to .ifc file (optional if plot_id provided).")},
            {"plot_id", propInt("Host document ID of an .ifc file (optional if file_path provided).")},
            {"group_by_storey", propBool("Group element BOQ rows per storey (default true).")},
            {"output_xlsx", propString("Optional local .xlsx path to export Room Explication + Element BOQ with live =SUM formulas.")}
        }));

    tools.append(makeToolDef(
        "diff_ifc_models",
        "Compare two versions of an OpenBIM .ifc model by element GlobalId (added, deleted, and modified elements with exact storey/name/type/area/volume/length/PropertySet deltas). Accepts two local files (file_path_old + file_path_new), two host documents (plot_id_old + plot_id_new), or two historical versions of a single host project document (plot_id + optional version_old/version_new).",
        true, "bim",
        QJsonObject{
            {"file_path_old", propString("Local path to older .ifc file.")},
            {"file_path_new", propString("Local path to newer .ifc file.")},
            {"plot_id_old", propInt("Host document ID of older .ifc model.")},
            {"plot_id_new", propInt("Host document ID of newer .ifc model.")},
            {"plot_id", propInt("Single host .ifc document ID to compare two historical versions from v_dwg.")},
            {"version_old", propInt("Optional older version number when using single plot_id.")},
            {"version_new", propInt("Optional newer version number when using single plot_id.")},
            {"max_changes", propInt("Max entries per added/deleted/modified list (default 80, max 500).")}
        }));

    tools.append(makeToolDef(
        "detect_ifc_clashes",
        "Pure-C++20 3D spatial clash detection (AiSpatialClashEngine) across two disciplines of a federated IFC (file_path) or two separate IFC files (file_path_a + file_path_b), honoring opening voids and coordinate system mismatches. Optionally checks IDS/information requirements and exports a BCF 2.1/3.0 .bcfzip issue archive (AiBcfIssueExporter).",
        false, "bim",
        QJsonObject{
            {"file_path", propString("Single federated .ifc model path (splits AR/KR vs MEP automatically by IFC class).")},
            {"file_path_a", propString("Discipline A .ifc model path (alternative to file_path).")},
            {"file_path_b", propString("Discipline B .ifc model path (alternative to file_path).")},
            {"discipline_a", propString("Label for discipline A (default 'AR_KR').")},
            {"discipline_b", propString("Label for discipline B (default 'MEP').")},
            {"classes_a", propStringArray("Optional IFC classes filter for discipline A.")},
            {"classes_b", propStringArray("Optional IFC classes filter for discipline B.")},
            {"contact_tolerance_m", propNumber("Surface touch tolerance in meters (default 0.001).")},
            {"clearance_m", propNumber("Required clearance distance in meters (default 0.0).")},
            {"include_separated_z", propBool("Include separated-Z diagnostic pairs (default false).")},
            {"requirements", propArray("Optional IDS rules {rule_id, rule_kind: required_property|property_regex|min_quantity, target_ifc_class, property_name, expected_pattern?, min_quantity?, severity?}.")},
            {"output_bcf_path", propString("Optional output .bcfzip path for clash/requirement topics (alias: output_path).")},
            {"bcf_version", propEnum("BCF archive schema version (default '2.1').", {"2.1", "3.0"})}
        }));

    tools.append(makeToolDef(
        "build_ifc_from_twin",
        "Pure-C++20 OpenBIM IFC4/IFC2X3 exporter: compiles a validated Building IR v1 project_twin.json (file_path, folder_path, or inline twin_json) into a compliant ISO 10303-21 STEP .ifc file with spatial hierarchy (Project->Site->Building->Storeys), SI units, 3D extruded solids, hip/gable/flat roofs, window/door opening voids & fills, IfcSpace rooms with NetFloorArea, PropertySets (LoadBearing/IsExternal), Qto_*BaseQuantities net of openings, MEP IfcFlowSegment/IfcFlowTerminal runs grouped into IfcSystem, and optional MGE entrance audit. Result `warnings` lists what was left out or changed, `assumptions` what the twin does not say (stair and shaft envelopes, panel size, slab edge): report both. Fire ratings and classification codes are never made up.",
        false, "bim",
        QJsonObject{
            {"file_path", propString("Local path to project_twin.json (optional if folder_path or twin_json provided).")},
            {"folder_path", propString("Project folder containing project_twin.json or 00_Brief/project_twin.json.")},
            {"twin_json", propObject("Inline Building IR v1 JSON object.")},
            {"output_path", propString("Output .ifc path (auto-generated in temp dir if omitted).")},
            {"schema", propEnum("OpenBIM STEP schema version (default 'IFC4').", {"IFC4", "IFC2X3"})},
            {"author", propString("Optional author name written to STEP FILE_NAME / IfcOwnerHistory.")},
            {"organization", propString("Optional organization name written to STEP FILE_NAME / IfcOwnerHistory.")},
            {"fail_on_validation_errors", propBool("Abort export if Building IR validation reports errors (default true).")},
            {"run_audit", propBool("Run MGE audit_ifc_model immediately on generated .ifc (default true).")},
            {"include_spaces", propBool("Include IfcSpace room solids & BaseQuantities (default true).")},
            {"include_slabs_and_roof", propBool("Include floor slabs and flat/gable/hip roof solids (default true).")},
            {"include_mep", propBool("Include MEP panels, shafts, IfcFlowSegment runs & IfcFlowTerminal devices grouped in IfcSystem (default true).")},
            {"include_openings", propBool("Include opening voids and window/door fills (default true).")}
        }));

    tools.append(makeToolDef(
        "slice_ifc_to_dwg",
        "Pure-C++20 3D-to-2D slicer: slices/projects any OpenBIM `.ifc` model OR 3D laser-scan point cloud (`.las` 1.2-1.4, `.ply`, `.xyz`, `.pts` via AiPointCloudSlicer with floor/ceiling auto-detection, 2D RANSAC wall extraction & Vision density heatmap PNG) into deterministic 2D CAD views (plan, top, section, facades). For IFC models produces DWG views with 3D HLR, ESKD/ISO `ANSI31` section hatching, dash-dot centerlines, and GOST 2.104 Form 1 / ISO 7200 title-block mass & material; for point clouds exports UTF-8 DXF (`AC1021`) wall contours & density preview.",
        false, "bim",
        QJsonObject{
            {"file_path", propString("Local path to `.ifc` model OR 3D point cloud (`.las`, `.ply`, `.xyz`, `.pts`).")},
            {"output_path", propString("Output `.dwg` (for IFC) or `.dxf` (for point clouds) path (auto-generated if omitted).")},
            {"point_units", propEnum("Point clouds only: units of the coordinates in the file (default 'm').", {"m", "cm", "mm", "ft"})},
            {"views", propStringArray("Views to slice/project ('plan', 'top', 'section', 'front'/'facade_south', 'back'/'facade_north', 'right'/'facade_east', 'left'/'facade_west'; defaults to all 6 architectural views for IFC; point clouds take one of 'plan' (default) or 'section').")},
            {"storey", propString("Storey name for plan slicing (or 'ALL' to slice every storey).")},
            {"plan_cut_height_m", propNumber("Horizontal cut height above storey/floor elevation in meters (default 1.2 m for buildings/point clouds, mid-height for compact parts).")},
            {"slice_thickness_m", propNumber("Point-cloud slice slab thickness in meters (default 0.25 m).")},
            {"section_axis", propEnum("Section cut plane axis ('y' or 'x'; default 'y').", {"y", "x"})},
            {"section_cut_m", propNumber("Optional explicit section cut coordinate in meters.")},
            {"section_name", propString("Section designation label (default '1-1').")},
            {"standards_profile", propString("Drafting profile ('RU_GOST', 'ISO_5457', 'ASME_Y14', 'UNIVERSAL'; 'ISO_GENERIC' accepted as alias; default 'RU_GOST').")},
            {"layout_mode", propEnum("Sheet arrangement mode (default 'multi_sheet').", {"multi_sheet", "single_sheet"})},
            {"sheet_format", propString("Sheet format ('AUTO', 'A4', 'A3', 'A2', 'A1', 'A0'; default 'AUTO').")},
            {"scale", propNumber("Optional scale denominator (e.g. 1, 2, 5, 50, or 100).")},
            {"project_code", propString("Optional title block code.")},
            {"project_name", propString("Optional project name.")},
            {"stage", propString("Optional stage (e.g. 'П' or 'РД').")},
            {"title_block_mass_text", propString("Optional formatted mass string written into GOST 2.104 Form 1 / ISO 7200 title block (e.g. '4,25 кг' or '4.25 kg').")},
            {"title_block_material", propString("Optional material designation written into the title block (e.g. 'Сталь 45 ГОСТ 1050-2013').")},
            {"title_block_form", propInt("Optional RU_GOST title block form override (1 = ESKD GOST 2.104 Form 1 with Mass & Material, 3 = SPDS; 0 = auto).")},
            {"include_hidden_lines", propBool("Enable dashed hidden edges via geometric 3D HLR on layer IR_Невидимые (default: auto — true for compact mechanical parts/details, false for architectural facades).")},
            {"also_render_preview", propBool("Render sheet/slice PNG preview (default true).")}
        },
        {"file_path"}));

    tools.append(makeToolDef(
        "render_ifc_views",
        "Pure-C++20 + QtGui headless 3D OpenBIM renderer: renders multi-angle PNG views of any .ifc file without OpenGL/GPU for Vision inspection. Native supported IFC4 geometry: IFCEXTRUDEDAREASOLID, IFCTRIANGULATEDFACESET, IFCPOLYGONALFACESET, IFCFACETEDBREP, IFCMAPPEDITEM, IFCSTYLEDITEM (IFCBOOLEANRESULT is unsupported natively — use build_cad_3d instead).",
        true, "bim",
        QJsonObject{
            {"file_path", propString("Local path to .ifc model.")},
            {"output_dir", propString("Directory for output PNGs (auto-generated in temp dir if omitted).")},
            {"views", propStringArray("Views to render ('iso_sw', 'iso_ne', 'top', 'section_z', 'section_x', 'section_y', 'front'/'south', 'back'/'north', 'left'/'west', 'right'/'east'; default 6 views).")},
            {"width", propInt("Output PNG width in pixels (default 1024, range 240..2560).")},
            {"height", propInt("Output PNG height in pixels (default 768, range 180..2048).")},
            {"clip_z_m", propNumber("Optional explicit horizontal Z section cut elevation in meters.")},
            {"hidden_storeys", propStringArray("Optional list of storey names to hide.")},
            {"show_spaces", propBool("Render translucent IfcSpace boxes (default false).")},
            {"show_roof", propBool("Render IfcRoof elements (default true).")},
            {"dark_background", propBool("Use dark slate background (default false).")}
        },
        {"file_path"}));

    tools.append(makeToolDef(
        "build_cad_3d",
        "Universal dual-tier 3D CAD builder with guaranteed 3D->2D synchronization (Single Source of Truth). mode='capabilities' inspects native engine + optional external B-Rep kernels (FreeCADCmd, CadQuery, build123d, OCCT CLI). mode='build_parametric' (pure C++20, zero external deps, mm units) builds mechanical/industrial parts & multi-part assemblies from `parts[]` (box w/ chamfer, cylinder w/ bevel, cone/frustum, sphere, extrude w/ fillet/taper/bevel, loft, revolve, mesh, watertight CSG union/subtract/intersect, holes w/ chamfer/counterbore, shell, linear/circular arrays), solves declarative assembly constraints `mates[]` (`coaxial`, `coincident_plane`/`coincident`, `distance`, `align_axes`, with conflict detection), resolves materials via `AiMaterialCatalog` (`material`/`density_kg_m3` -> exact mass, CoM, inertia tensor, automatic GOST 2.104 Form 1 / ISO 7200 stamp mass), and natively exports ISO 10303-21 STEP AP214 (`export_step=true` via AiStepExchange!), IFC4, STL/OBJ, synchronized ESKD/ISO 2D DWG views (with ANSI31 section hatching, hole island exclusion, centerlines, 3D HLR hidden lines), and 3D Vision PNGs in one call. mode='execute_script' runs a Python B-Rep script via FreeCADCmd/CadQuery/build123d when installed.",
        false, "bim",
        QJsonObject{
            {"mode", propEnum("Operation mode: capabilities, build_parametric (native C++20 with native STEP AP214), or execute_script (external FreeCAD/CadQuery/build123d B-Rep).",
                              {QStringLiteral("capabilities"), QStringLiteral("build_parametric"), QStringLiteral("execute_script")})},
            {"name", propString("Model base name used for output filenames (default 'model_3d').")},
            {"material", propString("Optional default model-level material from AiMaterialCatalog (e.g. 'Steel_45', 'Сталь 45', 'Steel_09G2S', 'Aluminum_6061', 'Titanium_Ti6Al4V', 'Brass_LS59', 'Concrete_B25') for mass/CoM/inertia and title block.")},
            {"density_kg_m3", propNumber("Optional custom material density in kg/m^3 (overrides catalog density).")},
            {"parts", propArray("For mode='build_parametric': array of part objects {name, type: box|cylinder|cone|frustum|sphere|extrude|loft|revolve|mesh|boolean|union|subtract|intersect|shell|array_linear|array_circular, material?, density_kg_m3?, color? (#RRGGBB), ifc_class?, holes?: [{position|center, diameter|radius, depth?, axis?, chamfer?, counterbore_diameter?, counterbore_depth?}], shell_thickness_mm?, open_face?, translate?: [x,y,z], rotate_deg?: [rx,ry,rz], scale?: [sx,sy,sz], mirror?: 'x'|'y'|'z', ...primitive/CSG params} in millimeters.",
                                propObjectItems(QJsonObject{{"name", itemStr()}, {"type", itemStr()}, {"material", itemStr()}, {"color", itemStr()}}))},
            {"mates", propArray("Declarative 3D assembly constraints applied to parts[] with conflict detection: [{type: 'coaxial'|'coincident_plane'|'coincident'|'distance'|'align_axes', target (anchor part name), part (moving part name), axis?: 'axis_x'|'axis_y'|'axis_z', target_face?: 'top'|'bottom'|'left'|'right'|'front'|'back'|'+z'|'-z'..., part_face?: ..., offset_mm?: number, distance_mm?: number, target_axis_point?/part_axis_point?: [x,y,z] (coaxial about another axis than the middle of the part, e.g. a hole)}]. Aliases 'concentric'->'coaxial' and 'parallel'->'align_axes' are normalized automatically.",
                                propObjectItems(QJsonObject{{"type", itemStr()}, {"target", itemStr()}, {"part", itemStr()}, {"axis", itemStr()}, {"target_face", itemStr()}, {"part_face", itemStr()}}))},
            {"script", propString("For mode='execute_script': Python script assigning RESULT_SHAPE (or EXPORT_PARTS=[(name, shape), ...]) in FreeCAD/CadQuery/build123d.")},
            {"output_dir", propString("Target directory for generated files (.step, .ifc, .stl, .obj, .dwg, views_3d/*.png). Auto-generated in temp dir if omitted.")},
            {"export_stl", propBool("Export ASCII STL mesh (default true).")},
            {"export_obj", propBool("Export Wavefront OBJ mesh (default false).")},
            {"export_step", propBool("Export ISO 10303-21 STEP AP214 (.step) natively in build_parametric (pure C++20 AiStepExchange) and in execute_script (default true).")},
            {"export_dwg", propBool("Automatically project synchronized 2D DWG drawing from the 3D model with ANSI31 section hatch, centerlines & title-block mass (default true).")},
            {"dwg_views", propStringArray("2D projection views for synchronized DWG (e.g. ['front', 'top', 'right', 'section']; default ['front', 'top', 'right']).")},
            {"section_axis", propEnum("Section cut plane axis when dwg_views includes 'section' ('y' or 'x'; default 'y').", {"y", "x"})},
            {"section_cut_m", propNumber("Optional explicit section cut coordinate in meters when dwg_views includes 'section'.")},
            {"section_name", propString("Optional section designation label when dwg_views includes 'section' (default '1-1', e.g. 'А-А').")},
            {"title_block_form", propInt("Optional RU_GOST title block form override (1 = ESKD GOST 2.104 Form 1 with Mass & Material, 3 = SPDS; auto-selects 1 when mass > 0).")},
            {"include_hidden_lines", propBool("Render dashed hidden edges via geometric 3D HLR on layer IR_Невидимые (default true for mechanical parts).")},
            {"render_views", propStringArray("3D Vision PNG views (default ['iso_sw', 'front', 'top', 'right']; pass [] to skip).")},
            {"layout_mode", propEnum("DWG sheet layout mode (default 'single_sheet').", {"single_sheet", "multi_sheet"})},
            {"standards_profile", propString("Drafting profile ('RU_GOST', 'ISO_5457', 'ASME_Y14', 'UNIVERSAL'; 'ISO_GENERIC' accepted as alias; default 'RU_GOST').")},
            {"sheet_format", propString("Sheet format ('AUTO', 'A4', 'A3', 'A2', 'A1', 'A0'; default 'AUTO').")},
            {"scale", propNumber("Optional explicit DWG scale denominator (e.g. 1, 2, 5; 0=auto).")},
            {"project_code", propString("Optional title block code.")},
            {"dark_background", propBool("Use dark background for 3D Vision renders (default false).")},
            {"adapter_cli_path", propString("Optional override path for FreeCADCmd / OCCT CLI / mock script ('__none__' disables lookup).")},
            {"skip_system_discovery", propBool("Skip system PATH / FreeCAD / Python module scan (default false).")},
            {"timeout_ms", propInt("External script execution timeout in ms (default 60000, range 250..300000).")}
        }));

    tools.append(makeToolDef(
        "inspect_step_iges",
        "Native C++20 STEP AP214/AP203 (`AiStepExchange`) + optional external FreeCAD/OpenCASCADE CLI inspector & converter for mechanical 3D CAD files (.step, .stp, .iges, .igs). Handles `.step`/`.stp` natively WITHOUT FreeCAD for `inspect`, `convert_to_stl`, `convert_to_obj`, `convert_to_ifc`, `convert_to_dwg`, `convert_to_dxf`, and `render_preview` (reporting parts, solids/shells/faces, bbox, volume, surface area, mass properties); reads planar, cylindrical, conical, spherical, toroidal, swept and B-spline faces, voids and nested assemblies. `complete`=false means part of the file was not read (see `warnings`), `volume_known`=false means volume and mass must not be quoted; volumes carry `volume_tolerance_percent`. IGES or advanced B-Rep optionally use FreeCAD/OCCT CLI when installed. Heavy OpenBIM .ifc files must use audit_ifc_model / slice_ifc_to_dwg / render_ifc_views.",
        false, "bim",
        QJsonObject{
            {"mode", propEnum("Operation mode: capabilities (detect native STEP + external CLI), inspect (default, read assembly/part stats, bbox & mass), convert_to_ifc, convert_to_stl, convert_to_obj, convert_to_dwg, convert_to_dxf, or render_preview.",
                              {QStringLiteral("capabilities"), QStringLiteral("inspect"), QStringLiteral("convert_to_ifc"),
                               QStringLiteral("convert_to_stl"), QStringLiteral("convert_to_obj"), QStringLiteral("convert_to_dwg"),
                               QStringLiteral("convert_to_dxf"), QStringLiteral("render_preview")})},
            {"file_path", propString("Local path to STEP (.step, .stp) or IGES (.iges, .igs) file (required for all modes except capabilities).")},
            {"output_path", propString("Optional target path for converted output (.ifc, .stl, .obj, .dwg, .dxf) or preview (.png). Auto-generated in temp dir if omitted.")},
            {"adapter_cli_path", propString("Optional override path or command for FreeCADCmd / OpenCASCADE CLI executable (pass '__none__' or 'native' to force pure C++20 AiStepExchange for .step/.stp).")},
            {"skip_system_discovery", propBool("Skip system PATH and standard FreeCAD installation scan; uses pure C++20 AiStepExchange for .step/.stp unless explicit adapter_cli_path/AICORE_MECH3D_CLI is set (default false).")},
            {"standards_profile", propString("Engineering standards profile tag ('RU_GOST', 'ISO_5457', 'ASME_Y14', 'UNIVERSAL'; 'ISO_GENERIC' accepted as alias; default 'RU_GOST').")},
            {"timeout_ms", propInt("CLI process execution timeout in milliseconds (default 60000, range 250..300000).")}
        }));

    tools.append(makeToolDef(
        "inspect_excel_structure",
        "Inspect full OOXML structure of an Excel (.xlsx/.xls) workbook: all sheets (including hidden), merged cells, print setup (A4/A3, orientation, fitToWidth, repeating Print_Titles), formulas vs cached values, formula errors, and row previews.",
        true, "office",
        QJsonObject{
            {"plot_id", propInt("Host document ID of Excel file (optional if file_path provided).")},
            {"file_path", propString("Local .xlsx/.xls file path (optional if plot_id provided).")},
            {"preview_rows", propInt("Rows to preview per sheet (default 15, max 80).")}
        }));

    tools.append(makeToolDef(
        "audit_excel_formulas",
        "Audit an Excel (.xlsx/.xls) specification, BOQ (ВОР), estimate, or calculation workbook: catches #REF!/#DIV/0!/#VALUE!/#NAME? errors, hardcoded numbers in ИТОГО/ВСЕГО/НДС rows instead of =SUM(...), SUM range off-by-one/stale-cache bugs, inconsistent column formulas, and hidden sheets/rows with data.",
        true, "office",
        QJsonObject{
            {"plot_id", propInt("Host document ID of Excel file (optional if file_path provided).")},
            {"file_path", propString("Local .xlsx/.xls file path (optional if plot_id provided).")}
        }));

    tools.append(makeToolDef(
        "build_excel_pro",
        "Generate a professional multi-sheet GOST Excel (.xlsx) workbook with live Excel formulas (=SUM, =E5*F5, VAT), merged cells, number formats (#,##0.00 / 0 / 0.0%), auto column widths & wrapped row heights, freeze panes, A4/A3 print setup, fit-to-width, and repeating Print_Titles headers on every printed page. Optionally exports PDF and uploads to host project.",
        false, "office",
        QJsonObject{
            {"sheet_name", propString("Sheet name for single-sheet mode (default 'Спецификация').")},
            {"title", propString("Table title placed in merged row 1.")},
            {"subtitle", propString("Optional subtitle / cipher row.")},
            {"headers", propStringArray("Column header labels.")},
            {"rows", propArray("2D array of rows: [[col1, col2, ...], ...]. Cells can be strings, numbers (or numeric strings), or '=FORMULA' strings.",
                               QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}})},
            {"totals_row", propArray("Optional bold totals row: array of strings, numbers, or '=SUM(E4:E20)' formulas.",
                                     QJsonObject{{"type", "string"}})},
            {"sheets", propArray("Multi-sheet array: [{name, title?, subtitle?, headers:[...], rows:[[...]], totals_row?:[...], merges?:[...], col_widths?:[...], orientation?, paper_size?, fit_to_width?, freeze_rows?, repeat_header_rows?}].",
                                 propObjectItems(QJsonObject{{"name", itemStr()}, {"title", itemStr()}, {"headers", itemArrStr()}, {"rows", itemArr2DStr()}, {"totals_row", itemArrStr()}, {"merges", itemArrStr()}, {"col_widths", itemArrNum()}}))},
            {"merges", propStringArray("Additional merged cell ranges, e.g. ['A1:G1'].")},
            {"orientation", propEnum("Page orientation for printing.", {"landscape", "portrait"})},
            {"paper_size", propEnum("GOST paper format.", {"A4", "A3"})},
            {"also_export_pdf", propBool("Also convert resulting workbook to PDF via Excel COM / LibreOffice.")},
            {"output_path", propString("Optional local output .xlsx path.")},
            {"project_id", propInt("Optional host project ID to upload resulting file into.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading.")},
            {"code", propString("Document cipher when uploading.")},
            {"name", propString("Document title when uploading.")}
        }));

    tools.append(makeToolDef(
        "merge_excel_specs",
        "Consolidate multiple Excel (.xlsx) specifications or BOQ (ВОР) across project sections into one multi-sheet workbook with a live 'Сводная' summary sheet (quantities aggregated by name/mark/code/unit, live totals per unit) or single unified table. Reads every visible sheet; rows whose quantity is unclear are listed in `uncertain_items` and on the sheet 'Не учтено' - report them to the user.",
        false, "office",
        QJsonObject{
            {"sources", propArray("Array of sources: [{plot_id or file_path, label}]. Minimum 2 sources.",
                                  propObjectItems(QJsonObject{{"plot_id", itemInt()}, {"file_path", itemStr()}, {"label", itemStr()}}))},
            {"mode", propEnum("summary_and_sheets (Сводная + each section sheet) or single_table.", {"summary_and_sheets", "single_table"})},
            {"title", propString("Consolidated workbook title.")},
            {"qty_column", propString("Column letter or header text of the quantity when a table has several quantity columns.")},
            {"include_hidden", propBool("Also read hidden sheets and rows (default false).")},
            {"output_path", propString("Optional local output .xlsx path.")},
            {"also_export_pdf", propBool("Also export merged workbook to PDF.")},
            {"project_id", propInt("Optional host project ID to upload merged workbook into.")},
            {"type_id", propInt("Document tree branch ID (from list_document_tree_types) when uploading.")},
            {"tree_leaf_name", propString("Optional branch name/path when uploading.")}
        },
        {"sources"}));

    tools.append(makeToolDef(
        "generate_iul_docx",
        "Generate an official GOST 2.051 / Ministry of Construction Order 783/pr Information Certification Sheet (ИУЛ) in Word (.docx) + optional PDF with real computed MD5 & CRC32 checksums, exact byte sizes, timestamps, and sign-off table.",
        false, "deliverables",
        QJsonObject{
            {"files", propArray("Array of file paths or objects: [{file_path or plot_id, designation?, title?, version?}].",
                                propStringOrObjectItems(QJsonObject{{"file_path", itemStr()}, {"plot_id", itemInt()}, {"designation", itemStr()}, {"title", itemStr()}, {"version", itemStr()}}))},
            {"cipher", propString("Base document/volume cipher (e.g. '2026-01-ПЗ'; '-УЛ' appended automatically).")},
            {"object_name", propString("Project / object name.")},
            {"organization", propString("Design organization name.")},
            {"stage", propString("Design stage (П, Р, etc.).")},
            {"gip", propString("Chief Project Engineer (ГИП) name.")},
            {"developer", propString("Developer (Разработал) name.")},
            {"checker", propString("Checker (Проверил) name.")},
            {"norm_control", propString("Norm-control (Н.контр.) name.")},
            {"hash_algorithm", propEnum("Primary hash column emphasis.", {"MD5", "CRC32", "SHA256"})},
            {"also_export_pdf", propBool("Also convert ИУЛ to PDF.")},
            {"output_path", propString("Optional local .docx output path.")},
            {"project_id", propInt("Optional host project ID to upload ИУЛ into.")}
        },
        {"files"}));

    tools.append(makeToolDef(
        "assemble_expertise_booklet",
        "Turnkey MGE/GGE expertise volume assembly (Order 783/pr): takes a project_id + section/plot_ids or local sources, converts all Word/Excel/DWG/scans to PDF, checks 80 MB limit & GOST formats/blank pages/text layer, optionally renders a title page (`title_page`), auto-generated table of contents (`table_of_contents`), and running vector page numbers (`stamp_page_numbers`), merges the PDF booklet, generates ИУЛ with real MD5/CRC32, and outputs a Green/Yellow/Red readiness traffic light.",
        false, "deliverables",
        QJsonObject{
            {"project_id", propInt("host project ID (auto-collects project metadata and documents if sources omitted).")},
            {"section", propString("Optional section/volume filter when collecting from project_id (e.g. 'АР', 'КР', 'ПЗ').")},
            {"plot_ids", propArray("Specific host plot IDs in exact desired booklet order.", QJsonObject{{"type", "integer"}})},
            {"sources", propArray("Explicit array of {plot_id or file_path, label?, designation?}.",
                                  propObjectItems(QJsonObject{{"plot_id", itemInt()}, {"file_path", itemStr()}, {"label", itemStr()}, {"designation", itemStr()}}))},
            {"title", propString("Volume title.")},
            {"cipher", propString("Volume cipher (alias: code).")},
            {"code", propString("Volume code/cipher (alias of cipher).")},
            {"object_name", propString("Object name (auto-filled from project if omitted).")},
            {"organization", propString("Design organization printed on the title page and ИУЛ.")},
            {"stage", propString("Design stage printed on the title page and ИУЛ (e.g. 'ПД', 'РД').")},
            {"gip", propString("Chief project engineer (GIP) name.")},
            {"chief_engineer", propString("Chief engineer name for the title page (defaults to gip).")},
            {"developer", propString("Developer name for ИУЛ sign-off table.")},
            {"checker", propString("Checker name for ИУЛ sign-off table.")},
            {"norm_control", propString("Norm-control reviewer name for ИУЛ sign-off table.")},
            {"release_year", propString("Release year printed on the title page, e.g. '2026'.")},
            {"version", propString("Volume version label recorded in ИУЛ (default '1').")},
            {"hash_algorithm", propEnum("Checksum algorithm for ИУЛ: 'MD5' (default), 'CRC32', or 'SHA256'.", {"MD5", "CRC32", "SHA256"})},
            {"organization_logo_path", propString("Optional organization logo image path for ИУЛ.")},
            {"title_page", propBool("Prepend an auto-generated volume title page (requires merge_pdf=true, default false).")},
            {"table_of_contents", propBool("Prepend an auto-generated table of contents with exact page ranges (requires merge_pdf=true, default false).")},
            {"stamp_page_numbers", propBool("Stamp running vector page numbers on assembled volume pages (title page counted without printed number; requires merge_pdf=true, default false).")},
            {"page_number_corner", propEnum("Corner for running page numbers: 'top_left', 'top_right', 'bottom_left', or 'bottom_right' (default depends on standards_profile).", {"top_left", "top_right", "bottom_left", "bottom_right"})},
            {"standards_profile", propEnum("Front-matter standards profile: 'RU_GOST' (default), 'ISO_5457', 'ASME_Y14', or 'UNIVERSAL'.", {"RU_GOST", "ISO_5457", "ASME_Y14", "UNIVERSAL"})},
            {"merge_pdf", propBool("Merge all converted PDFs into a single booklet PDF (default true).")},
            {"output_dir", propString("Optional local output directory for assembled booklet and ИУЛ.")},
            {"output_pdf", propString("Optional explicit local output .pdf path for the merged booklet.")},
            {"dpi", propInt("Render DPI for raster/fallback sources (96..250, default 150).")},
            {"generate_iul", propBool("Automatically generate GOST ИУЛ (.docx) with MD5 & CRC32 (default true).")},
            {"iul_to_pdf", propBool("Also convert generated ИУЛ to PDF (default false).")},
            {"upload_project_id", propInt("Optional project ID to upload resulting PDF booklet into.")}
        }));

    tools.append(makeToolDef(
        "audit_project_consistency",
        "GIP cross-document norm-control across a project package (DWG <-> Excel specs <-> 2D PDF specification tables <-> Word notes <-> Project Card & Consist & TU): detects cipher/stage/GIP mismatches, 3-way quantity discrepancies (DWG <-> Excel, DWG <-> PDF spec, and PDF spec <-> Excel in `cross_check_pdf_excel`), Excel formula errors, outdated GOST/SP, DWG audit issues, inter-discipline clashes, empty consist volumes, and expired TU. Returns explicit `files_summary`, `files_status`, `rules_summary`, `cross_check`, `cross_check_pdf_excel`, and `complete`/`incomplete` flags (when `incomplete=true`, the package MUST NOT be reported as fully verified). Optionally builds a consolidated GIP remarks sheet (.docx / .xlsx).",
        true, "deliverables",
        QJsonObject{
            {"project_id", propInt("host project ID to audit (loads project card, consist, TU, and downloads active files).")},
            {"section", propString("Optional section filter (e.g. 'ОВ', 'ЭОМ', 'АР').")},
            {"plot_ids", propArray("Specific plot IDs to cross-check (optional).", QJsonObject{{"type", "integer"}})},
            {"files", propArray("Explicit local file paths or objects [{file_path, label?, level?}] for standalone audit (supports .dwg, .dxf, .xlsx, .xls, .docx, .doc, .rtf, .pdf).",
                                propStringOrObjectItems(QJsonObject{{"file_path", itemStr()}, {"plot_id", itemInt()}, {"label", itemStr()}, {"level", itemStr()}}))},
            {"expected_meta", propObject("Expected {code, stage, object_name, gip} (auto-populated from project_id when given).")},
            {"max_files", propInt("Maximum project files to inspect in one run (default 15, max 40).")},
            {"check_norms", propBool("Also run outdated GOST/SP check on Word docs (default true).")},
            {"check_dwg_clashes", propBool("When 2+ DWG drawings are audited, also run inter-discipline clash coordination (coordinate_project_drawings) and include clashes + composite PNG (default true).")},
            {"counting_scope", propString("DWG block counting scope: 'model_only' (default), 'model_and_paper', 'model_and_xref', or 'all'.")},
            {"dedup_paper_repeats", propBool("Deduplicate PaperSpace repeats of ModelSpace blocks during reconciliation (default false).")},
            {"allowed_units", propArray("Optional list of allowed specification units for reconciliation unit-compatibility checks.", itemStr())},
            {"space", propString("Optional DWG space filter forwarded to inspect_dwg ('model_only', 'paper_only', 'all').")},
            {"xref_map", propObject("Optional XRef name -> local file path map for resolving external DWG references.")},
            {"project_dictionary", propObject("Optional alias map {dwg_or_spec_alias: canonical_key} for deterministic matching without substring guessing.")},
            {"generate_report_docx", propBool("Generate consolidated GIP remarks Word report (default false).")},
            {"generate_report_xlsx", propBool("Generate consolidated GIP remarks Excel report (default false).")},
            {"report_docx_path", propString("Optional output path for generated Word remarks report.")},
            {"report_xlsx_path", propString("Optional output path for generated Excel remarks report.")}
        }));

    tools.append(makeToolDef(
        "ask_user_options",
        "Display a structured interactive choice widget with clickable buttons or multi-select checkboxes in the AI chat UI when asking the engineer to pick from 2 to 8 options or confirm next steps. Calling this tool pauses execution until the engineer confirms. Set allow_multiple=true whenever offering independent follow-up tasks, fixes, or checks where executing several items together makes sense. Call it AT MOST ONCE per turn.",
        true, "ui",
        QJsonObject{
            {"question", propString("Short clear question shown above the option buttons (in Russian), e.g. \"Какие дальнейшие шаги выполнить?\"")},
            {"options", QJsonObject{
                {"type", "array"},
                {"items", QJsonObject{{"type", "string"}}},
                {"minItems", 2},
                {"maxItems", 8},
                {"description", "Array of 2 to 8 concise option strings in Russian for clickable buttons/checkboxes. Example: [\"1. Исправить реквизиты в ПЗ\", \"2. Проверить остальные разделы\"]"}
            }},
            {"allow_multiple", propBool("If true, renders checkboxes + 'Выбрать все' so the engineer can pick several options at once (default false). Set true whenever listing independent follow-up actions, fixes, or checks where several or all items can be executed together.")}
        },
        {"question", "options"}));

    tools.append(makeToolDef(
        "enable_tool_group",
        "Load specialized tool groups on demand (never removes loaded tools): 'word' (edit/review/build/merge Word & PDF), 'excel' (formulas/edit/build/merge Excel), 'dwg_analysis' (audit/clashes/MEP/BOQ/diff/render), 'dwg_edit' / 'dwg_editing' (build/modify DWG, attrs/text/layers, .las, album, workspace files, AutoCAD scripts, IFC/PDF), 'cad_utilities' (plot style .ctb/.stb, etransmit .zip, DWG tables, extract_dwg_data, wblock, .lin/.pat patterns, AutoCAD .scr scripts — auto-loaded by .ctb/.stb/.lin/.pat/.las/.scr attachments and matching keywords), 'bim' (OpenBIM IFC MGE audit/BOQ/diff, project_twin package builder, BIM registry/help), 'expertise_pdf' (PDF booklet, IUL, remarks, norms, GIP audit), 'correspondence' (letters/replies/customers/emails), 'project_mgmt' (card/consist/TU/approvals/tasks/vacations/contracts), 'archive_sql' (FTS5 search, readonly SQL), 'scheduler' (cron/timed schedules), 'local_folders' (list_attached_folder, write_workspace_file, manage_dwg_layer_state).",
        true, "context",
        QJsonObject{
            {"groups", propArray("Group IDs to activate.",
                                 propEnum("Tool group ID", {"word", "excel", "dwg_analysis", "dwg_edit", "dwg_editing", "cad_utilities", "bim", "expertise_pdf", "correspondence", "project_mgmt", "archive_sql", "scheduler", "local_folders"}))}
        },
        {"groups"}));

    tools.append(makeToolDef(
        "request_tool_group",
        "Alias of enable_tool_group: request and activate specialized tool groups (e.g. 'cad_utilities' for plot styles/etransmit/extract_dwg_data/patterns/scripts, 'dwg_edit', 'bim'). Never removes already loaded tools.",
        true, "context",
        QJsonObject{
            {"groups", propArray("Group IDs to activate.",
                                 propEnum("Tool group ID", {"word", "excel", "dwg_analysis", "dwg_edit", "dwg_editing", "cad_utilities", "bim", "expertise_pdf", "correspondence", "project_mgmt", "archive_sql", "scheduler", "local_folders"}))}
        },
        {"groups"}));

    tools.append(makeToolDef(
        "list_attached_folder",
        "Read-only listing of files and subfolders inside local folder(s) explicitly attached by the engineer to this chat (sandboxed: cannot access paths outside attached folders). Use this to discover every file_path before inspecting, converting, editing, or uploading documents into the host project.",
        true, "context",
        QJsonObject{
            {"folder_path", propString("Optional path to an attached folder or its subfolder (omit to list all attached folders).")},
            {"recursive", propBool("Scan subfolders recursively (default true).")},
            {"max_depth", propInt("Maximum subfolder depth when recursive=true (default 5, max 10).")},
            {"extensions", propStringArray("Optional extension filter, e.g. ['dwg','pdf','docx','xlsx'].")},
            {"name_filter", propString("Optional case-insensitive filename/path substring filter.")},
            {"max_files", propInt("Maximum number of files to return (default 200, max 500).")}
        }));

    tools.append(makeToolDef(
        "manage_schedule",
        "Create, list, update, pause/resume, run, or delete local cron / one-shot scheduled AI tasks while the host application is running. "
        "Active schedules appear in the AI window UI (and host status bar) where the engineer can inspect or delete them. "
        "When a schedule triggers, the AI chat dock opens automatically (even if it was closed) and executes `prompt` in its own session. "
        "Always write a clear, self-contained Russian `prompt` including the exact project_id/object when scheduling a project report.",
        false, "scheduler",
        QJsonObject{
            {"action", propEnum("Operation to perform.", {"create", "list", "update", "delete", "run_now"})},
            {"schedule_id", propString("Schedule ID (required for update/delete/run_now unless unambiguous title is supplied).")},
            {"title", propString("Short Russian title shown in the UI schedule list (e.g. 'Ежедневный отчёт по проекту #1450').")},
            {"cron", propString("Standard 5-field cron expression 'minute hour dom month dow' (e.g. '0 12 * * *' daily at 12:00, '0 9 * * 1-5' weekdays at 09:00, '0 10 * * 1' Mondays at 10:00, '*/30 9-18 * * 1-5') or macro (@hourly, @daily, @weekly, @weekdays, @monthly).")},
            {"run_at", propString("Exact local datetime 'YYYY-MM-DD HH:MM' for a one-shot schedule (disables automatically after running once).")},
            {"delay_minutes", propInt("Convenience for one-shot schedule: trigger once after N minutes from now (>= 1).")},
            {"prompt", propString("Self-contained task instruction in Russian that the AI agent will execute automatically when the schedule fires.")},
            {"project_id", propInt("Optional host project ID to bind as session context when triggered (0 for cross-project tasks).")},
            {"enabled", propBool("Enable (true, default) or pause (false) the schedule.")},
            {"session_mode", propEnum("Session behavior on trigger: 'new_session' (fresh dated session each run, default) or 'reuse_session' (append to the schedule's previous session).", {"new_session", "reuse_session"})},
            {"reveal_mode", propEnum("How to notify/reveal the dialog on trigger: 'open_and_focus' (default: open chat dock even if closed + alert/toast if in background), 'open_quiet' (open dock quietly), 'background_badge' (run silently with badge).", {"open_and_focus", "open_quiet", "background_badge"})}
        },
        {"action"}));

    tools.append(makeToolDef(
        "generate_word_redline",
        "Compare two DOCX versions semantically and generate a Word document with genuine OOXML Track Changes (w:ins / w:del) redlines without Microsoft Word.",
        false, "word",
        QJsonObject{
            {"old_file_path", propString("Path to the baseline/old DOCX file.")},
            {"new_file_path", propString("Path to the revised/new DOCX file.")},
            {"output_path", propString("Output path for the redline DOCX artifact.")},
            {"author", propString("Reviewer author name written into OOXML revisions (default 'AiCore').")},
            {"overwrite_dest", propBool("Allow overwriting an existing destination file (default false).")}
        },
        {"old_file_path", "new_file_path", "output_path"}));

    tools.append(makeToolDef(
        "recalculate_excel_formulas",
        "Evaluate Excel workbook formulas locally in pure C++ (detecting stale caches, errors, and hidden-row dependencies), and optionally apply targeted cell edits to a new XLSX file.",
        true, "excel",
        QJsonObject{
            {"file_path", propString("Path to the source XLSX workbook.")},
            {"output_path", propString("Optional output XLSX path when applying targeted edits.")},
            {"edits", propArray("Optional targeted cell edits (sheet_name, cell_ref, number_value | text_value | formula).",
                                QJsonObject{
                                    {"type", "object"},
                                    {"properties", QJsonObject{
                                        {"sheet_name", propString("Worksheet name.")},
                                        {"cell_ref", propString("Cell reference, e.g. 'B2'.")},
                                        {"number_value", QJsonObject{{"type", "number"}, {"description", "Numeric value to set."}}},
                                        {"text_value", propString("Text string to set.")},
                                        {"formula", propString("Formula string to set (e.g. '=SUM(B2:B3)').")}
                                    }}
                                })}
        },
        {"file_path"}));

    tools.append(makeToolDef(
        "read_pdf_pages",
        "Read selected PDF pages (1-based ranges like '1-3,5') with automatic or explicit rotation normalization, normalized crop_rect [x,y,w,h], 2D table row reconstruction, optional Vision PNG rendering, text-layer/OCR provenance (Windows OCR + cross-platform Tesseract CLI fallback), and deduplication.",
        true, "expertise",
        QJsonObject{
            {"file_path", propString("Path to the PDF file.")},
            {"page_range", propString("Optional 1-based page range, e.g. '1-2,4' (omit for all pages).")},
            {"crop_rect", propArray("Optional normalized crop rectangle [x, y, width, height] in 0..1 (top-left origin), e.g. [0.55, 0.80, 0.45, 0.20] for a title block.")},
            {"rotation_degrees", propInt("Optional explicit rotation override: -1 (auto, default), 0, 90, 180, or 270.")},
            {"include_vision_images", propBool("Attach rendered (and cropped) page PNGs as _vision_images for Vision inspection (default false).")},
            {"ocr_languages", propString("Optional Tesseract OCR languages (e.g. 'eng', 'rus+eng'); empty = auto-select installed languages.")},
            {"enable_ocr", propBool("Run OCR (Windows OCR / Tesseract CLI) on scan or mixed pages (default true).")},
            {"render_dpi", propInt("Render DPI for scan inspection/OCR (72..300, default 150).")}
        },
        {"file_path"}));

    tools.append(makeToolDef(
        "assemble_volume_release",
        "Assemble PDF/DOCX/XLSX deliverables into a single release volume PDF with optional title page, auto-generated table of contents, running vector page numbers, sheet index, bookmarks, mapped review remarks, untouched parts SHA-256 protocol, and JSON manifest.",
        false, "deliverables",
        QJsonObject{
            {"volume_code", propString("Volume designation/code, e.g. 'ТОМ 1 · ЭОМ'.")},
            {"project_name", propString("Project name written to the release manifest and title page.")},
            {"output_dir", propString("Output directory for assembled PDF and manifest JSON.")},
            {"volume_base_name", propString("Base filename (without extension) for output artifacts.")},
            {"overwrite_dest", propBool("Allow overwriting existing release output (default false).")},
            {"title_page", propBool("Prepend an auto-generated volume title page (default false).")},
            {"table_of_contents", propBool("Prepend an auto-generated table of contents with page ranges (default false).")},
            {"stamp_page_numbers", propBool("Stamp running vector page numbers on assembled volume pages (default false).")},
            {"page_number_corner", propEnum("Corner for running page numbers: 'top_left', 'top_right', 'bottom_left', or 'bottom_right'.", {"top_left", "top_right", "bottom_left", "bottom_right"})},
            {"standards_profile", propEnum("Front-matter standards profile: 'RU_GOST' (default), 'ISO_5457', 'ASME_Y14', or 'UNIVERSAL'.", {"RU_GOST", "ISO_5457", "ASME_Y14", "UNIVERSAL"})},
            {"volume_title", propString("Optional title printed on the volume title page.")},
            {"organization", propString("Optional design organization printed on the title page.")},
            {"stage", propString("Optional design stage printed on the title page.")},
            {"chief_engineer", propString("Optional chief engineer (GIP) name printed on the title page.")},
            {"release_year", propString("Optional release year printed on the title page, e.g. '2026'.")},
            {"entries", propArray("Ordered list of deliverable artifacts.",
                                  QJsonObject{
                                      {"type", "object"},
                                      {"properties", QJsonObject{
                                          {"artifact_id", propString("Unique artifact ID.")},
                                          {"kind", propString("Kind: 'pdf', 'docx', or 'xlsx'.")},
                                          {"title", propString("Human title shown in TOC/bookmarks.")},
                                          {"section_code", propString("Section code, e.g. 'ПЗ', 'ЭОМ'.")},
                                          {"source_path", propString("Path to the source file.")}
                                      }}
                                  })}
        },
        {"volume_code", "output_dir", "volume_base_name", "entries"}));

    tools.append(makeToolDef(
        "inspect_project_twin",
        "Load and inspect a Building IR v1 project_twin.json model (or inline twin_json): resolves AxisAnchor grid coordinates in mm, computes room areas and MEP power totals, and optionally builds a compact (~1-2k token) cross-chat project digest.",
        true, "bim",
        QJsonObject{
            {"file_path", propString("Local path to project_twin.json (optional if folder_path or twin_json provided).")},
            {"folder_path", propString("Optional local project folder containing project_twin.json or 00_Brief/project_twin.json.")},
            {"twin_json", propObject("Optional inline Building IR v1 JSON object.")},
            {"include_resolved_geometry", propBool("Include resolved wall/shaft/room coordinates in mm (default true).")},
            {"include_digest", propBool("Include compact project digest for cross-chat memory (default true).")},
            {"digest_max_tokens", propInt("Maximum estimated tokens for compact project digest (default 1800).")},
            {"list_component_library", propBool("Include matching components from AiComponentLibraryRegistry (embedded AEC/Mech manifests and optional host library).")},
            {"component_domain", propString("Optional domain filter when list_component_library=true.")},
            {"component_kind", propString("Optional kind filter when list_component_library=true.")},
            {"component_tag", propString("Optional tag filter when list_component_library=true.")}
        }));

    tools.append(makeToolDef(
        "validate_project_twin",
        "Run deterministic 6-rule Building IR v1 validation on project_twin.json (or inline twin_json): unique case-insensitive IDs, strict axis/level monotonicity (>=2000 mm storey height), host_wall_id/axis/level references, openings within wall bounds without overlaps (min 100 mm pier), through-floor stair & wet_mep shafts, and room area / MEP load consistency.",
        true, "bim",
        QJsonObject{
            {"file_path", propString("Local path to project_twin.json (optional if folder_path or twin_json provided).")},
            {"folder_path", propString("Optional local project folder containing project_twin.json.")},
            {"twin_json", propObject("Optional inline Building IR v1 JSON object.")}
        }));

    tools.append(makeToolDef(
        "save_project_twin",
        "Author, validate, update, or stamp a Building IR v1 (`aec_building_v1` with walls, openings, flat/gable/hip roofs, MEP `systems[]`/`segments[]` -> `IfcFlowSegment`, `terminals[]` -> `IfcFlowTerminal`) or mechanical assembly (`mech_assembly_v1`) `project_twin.json`. Call with get_schema=true first if you need the compact schema and a minimal valid example. Refuses saving on validation errors or door_swing_conflict warnings (unless fail_on_door_conflict=false) and returns exact offending IDs so you can fix them.",
        false, "bim",
        QJsonObject{
            {"get_schema", propBool("If true, return the compact Building IR v1 schema (including hip roofs, MEP flow schema & mech_assembly_v1) and a minimal valid example JSON without writing any file.")},
            {"twin_json", propObject("Full project_twin.json object (supports 2-layer datums/domain_data or flat grid/levels/walls/openings/rooms/roof/mep for aec_building_v1, or mech_assembly_v1 parts/BOM).")},
            {"output_path", propString("Target path for project_twin.json (relative paths resolve against folder_path or project_root).")},
            {"file_path", propString("Path to existing project_twin.json for incremental artifact registration/stamping (or alias for output_path).")},
            {"folder_path", propString("Optional project folder; defaults output_path to <folder_path>/00_Brief/project_twin.json or locates an existing twin for incremental updates.")},
            {"project_root", propString("Optional project root folder used to resolve relative paths when stamping artifacts.")},
            {"register_artifacts", QJsonObject{
                {"type", "array"},
                {"items", propObjectItems(QJsonObject{
                    {"logical_id", itemStr()},
                    {"path", itemStr()},
                    {"kind", itemStr()},
                    {"depends_on", itemArrStr()}
                })},
                {"description", "Upsert artifact entries in artifacts[] (deduplicated case-insensitively by logical_id)."}
            }},
            {"stamp_synced_logical_ids", QJsonObject{
                {"type", "array"},
                {"items", itemStr()},
                {"description", "Stamp listed logical_id entries as IN_SYNC against current model SHA-256 and on-disk file SHA-256 (pass ['*'] to stamp all existing on-disk declared artifacts)."}
            }},
            {"fail_on_door_conflict", propBool("Refuse saving if validator detects any door_swing_conflict warnings (default true).")},
            {"replace_existing", propBool("Allow replacing an existing model of another project (default false).")}
        }));

    tools.append(makeToolDef(
        "apply_twin_patch",
        "Atomically patch project_twin.json by owner_scope with base_ir_sha256 optimistic lock (no 3-way merge). Rejects foreign/frozen edits with scope_ownership_violation (use interface_requests[]) and outdated base hash with stale_base_ir + changed_sections[].",
        false, "bim",
        QJsonObject{
            {"file_path", propString("Path to project_twin.json.")},
            {"folder_path", propString("Optional folder containing project_twin.json.")},
            {"base_ir_sha256", propString("Expected current model SHA-256.")},
            {"owner_scope", propString("Caller hierarchical scope (e.g. 'struct/frame', 'routing/piping_a', 'mep/vk', 'coord').")},
            {"patch_ops", QJsonObject{
                {"type", "array"},
                {"items", propObjectItems(QJsonObject{
                    {"op", itemStr()},
                    {"section", itemStr()},
                    {"id", itemStr()},
                    {"key", itemStr()},
                    {"value", QJsonObject{{"description", "JSON value for upsert_by_id/set_field."}}},
                    {"target", itemStr()},
                    {"scope", itemStr()}
                })},
                {"description", "Ops: upsert_by_id, remove_by_id, set_field, remove_field, claim_scope, freeze_scope, unfreeze_scope."}
            }},
            {"invalidate_work_package_id", propString("Optional work_packages[] ID to reset and mark all downstream dependents as stale atomically.")},
            {"validate_after", propBool("Validate resulting IR (default true).")},
            {"fail_on_validation_errors", propBool("Reject save on validation errors (default true).")},
            {"export_interface_requests_md_path", propString("Optional output path to export interface_requests[] as Markdown table.")},
            {"export_interface_requests_bcf_path", propString("Optional output path to export interface_requests[] as BCF 2.1 archive.")},
            {"import_bcf_path", propString("Optional input BCF archive path whose interface_requests are merged via upsert_by_id.")}
        },
        {"file_path", "owner_scope"}));

    tools.append(makeToolDef(
        "route_3d_connections",
        "Deterministic domain-neutral 3D orthogonal router between ports[] avoiding obstacles with clearances, priority corridors, min bend radius, optional downward slope, and auto-generated interface_requests[] on barrier crossings.",
        false, "bim",
        QJsonObject{
            {"file_path", propString("Path to project_twin.json.")},
            {"folder_path", propString("Optional folder containing project_twin.json.")},
            {"owner_scope", propString("Caller hierarchical scope (e.g. 'mep/vk', 'routing/skid').")},
            {"allow_barrier_penetration", propBool("Allow crossing penetrable barriers and emit opening interface_requests[] (default true).")},
            {"write_to_twin", propBool("Persist routed routes_3d[] and interface_requests[] atomically to project_twin.json (default true).")},
            {"corridors", QJsonObject{
                {"type", "array"},
                {"items", propObjectItems(QJsonObject{
                    {"id", itemStr()},
                    {"min_mm", propArray("Min corner [x,y,z] mm.")},
                    {"max_mm", propArray("Max corner [x,y,z] mm.")},
                    {"cost_multiplier", propNumber("Cost factor < 1.0 (default 0.45).")}
                })},
                {"description", "Optional priority routing corridors."}
            }},
            {"connections", QJsonObject{
                {"type", "array"},
                {"items", propObjectItems(QJsonObject{
                    {"id", itemStr()},
                    {"from_port_id", itemStr()},
                    {"to_port_id", itemStr()},
                    {"system", itemStr()},
                    {"medium", itemStr()},
                    {"kind", itemStr()},
                    {"diameter_mm", propNumber("Round diameter mm.")},
                    {"width_mm", propNumber("Rect width mm.")},
                    {"height_mm", propNumber("Rect height mm.")},
                    {"clearance_mm", propNumber("Minimum clearance mm (default 25).")},
                    {"min_bend_radius_mm", propNumber("Minimum bend radius mm.")},
                    {"slope_pct", propNumber("Optional downward gravity slope %.")}
                })},
                {"description", "Connections to route between ports[]."}
            }}
        },
        {"file_path", "connections"}));

    tools.append(makeToolDef(
        "diff_project_twin",
        "Compute engineering semantic diff between two Building IR v1 versions (axes_changed, levels_changed, elements_added/removed/modified, derived_deltas for room areas/wall lengths/loads, and topologically ordered stale_artifacts[]).",
        true, "bim",
        QJsonObject{
            {"file_path_old", propString("Local path to older/baseline project_twin.json.")},
            {"file_path_new", propString("Local path to newer/revised project_twin.json.")},
            {"old_twin", propObject("Optional inline older Building IR v1 JSON object.")},
            {"new_twin", propObject("Optional inline newer Building IR v1 JSON object.")}
        }));

    tools.append(makeToolDef(
        "check_project_sync",
        "Check SHA-256 synchronization status of all project artifacts (DWG/IFC/XLSX/DOCX/PDF) against project_twin.json and dependency graph, detect external edits or missing files, validate sheet_overrides.json semantic IDs, and optionally emit a non-destructive cascade update plan.",
        true, "bim",
        QJsonObject{
            {"file_path", propString("Local path to project_twin.json (optional if folder_path provided).")},
            {"folder_path", propString("Optional project folder containing project_twin.json or 00_Brief/project_twin.json.")},
            {"overrides_path", propString("Optional path to sheet_overrides.json (auto-detected if omitted).")},
            {"include_cascade_plan", propBool("Include non-destructive cascade update plan requiring approval (default true).")},
            {"include_digest", propBool("Include compact project digest reflecting sync state (default false).")}
        }));

    tools.append(makeToolDef(
        "build_dwg_from_twin",
        "Deterministic Layer 2+1 projection from a validated Building IR v1 project_twin.json (or inline twin_json) into a 2D DWG plan, section, or facade on semantic IR_* layers with automatic grid, cut walls, openings, exterior-only multi-tier dimension chains, level marks, and Paper Space GOST/ISO/ASME sheet.",
        false, "bim",
        QJsonObject{
            {"file_path", propString("Local path to project_twin.json (optional if folder_path or twin_json provided).")},
            {"folder_path", propString("Optional project folder containing project_twin.json or 00_Brief/project_twin.json.")},
            {"project_root", propString("Optional project root directory for resolving relative twin paths and overrides.")},
            {"twin_json", propObject("Optional inline Building IR v1 JSON object.")},
            {"level", propString("Target building level ID for plan view (e.g. 'L1' or 'L2'; defaults to first level with walls).")},
            {"discipline", propString("Target discipline tag ('AR', 'KR', 'MEP'; default 'AR').")},
            {"view_kind", propString("Projection view kind ('plan' | 'section' | 'facade_south' | 'facade_north' | 'facade_west' | 'facade_east'; default 'plan').")},
            {"section_axis", propString("Cut axis for section view_kind ('y' = cut parallel to X showing X-axes, 'x' = cut parallel to Y showing Y-axes; default 'y').")},
            {"section_cut_mm", propNumber("Optional cut coordinate in mm along orthogonal axis for section view_kind (defaults to stair shaft or building center).")},
            {"section_name", propString("Optional section designation label (default '1-1').")},
            {"output_path", propString("Output DWG path (relative paths resolve against attached folder / temp dir).")},
            {"sheet_format", propString("Sheet format ('AUTO', 'A4', 'A3', 'A2', 'A1', 'A0'; default 'AUTO').")},
            {"landscape", propBool("Use landscape sheet orientation (default true).")},
            {"scale", propNumber("Optional explicit scale denominator (e.g. 50 or 100; <=0 or omitted => auto-fit).")},
            {"sheet_code", propString("Optional title block code.")},
            {"title", propString("Optional drawing title in title block.")},
            {"sheet_number", propString("Optional sheet number string (default '1').")},
            {"sheet_name", propString("Optional layout tab name (default 'Лист 1').")},
            {"include_room_explication", propBool("Include Paper Space top-right room explication table on plan views (default true).")},
            {"include_opening_marks", propBool("Include window/door mark annotations (default true).")},
            {"include_mep_panels", propBool("Include electrical panel block symbols on plan views (default true).")},
            {"overrides_path", propString("Optional path to sheet_overrides.json (auto-detected beside project_twin.json if present).")},
            {"fail_on_clearance_clash", propBool("Abort build if any door swing or clearance envelope clash is detected (default false).")},
            {"also_render_preview", propBool("Also render PNG sheet preview and compute quality_report (default true).")}
        }));

    tools.append(makeToolDef(
        "project_2d_elevations_and_sections",
        "Semi-automatic CADX02 multi-view 2D DWG projection from validated Building IR v1 project_twin.json (or inline twin_json): generates architectural section(s) and up to 4 orthogonal facades (south/north/west/east) with floor slabs, roof contours, windows/doors, stairs, exterior vertical/horizontal dimension chains, and profile-specific level marks into multi-sheet or single-sheet DWG.",
        false, "bim",
        QJsonObject{
            {"file_path", propString("Local path to project_twin.json (optional if folder_path or twin_json provided).")},
            {"folder_path", propString("Optional project folder containing project_twin.json or 00_Brief/project_twin.json.")},
            {"twin_json", propObject("Optional inline Building IR v1 JSON object.")},
            {"output_path", propString("Output DWG path (relative paths resolve against attached folder / temp dir).")},
            {"views", QJsonObject{{"type", "array"}, {"items", itemStr()}, {"description", "List of view kinds ('section', 'facade_south', 'facade_north', 'facade_west', 'facade_east'); defaults to all 5 views."}}},
            {"section_axis", propString("Section cut plane axis ('y' = parallel to X showing X-axes, 'x' = parallel to Y showing Y-axes; default 'y').")},
            {"section_cut_mm", propNumber("Optional explicit cut coordinate in mm along orthogonal axis (defaults to staircase shaft or center).")},
            {"section_name", propString("Optional section designation (default '1-1').")},
            {"layout_mode", propString("Sheet arrangement mode ('multi_sheet' = separate Paper Space tab per view | 'single_sheet' = all viewports on one A1/A0 sheet; default 'multi_sheet').")},
            {"sheet_format", propString("Sheet format ('AUTO', 'A3', 'A2', 'A1', 'A0'; default 'AUTO').")},
            {"scale", propNumber("Optional explicit scale denominator (e.g. 50 or 100; <=0 or omitted => auto-fit).")},
            {"sheet_code", propString("Optional title block code.")},
            {"title", propString("Optional overall drawing title override.")},
            {"overrides_path", propString("Optional path to sheet_overrides.json (auto-detected beside project_twin.json if present).")},
            {"also_render_preview", propBool("Also render PNG sheet preview and compute quality_report (default true).")}
        }));

    tools.append(makeToolDef(
        "build_project_package_from_twin",
        "One-call batch package builder from a validated Building IR v1 project_twin.json: generates the full DWG sheet matrix levels x disciplines (all twin levels/disciplines by default), elevations/sections, optional IFC4 and merged PDF album, stamps generated artifacts IN_SYNC via AiProjectTwinSync and returns a compact summary (paths, sheets_count, sync_status, warnings, collision_counts). Use instead of many sequential build_dwg_from_twin / project_2d_elevations_and_sections / build_ifc_from_twin / publish_dwg_album calls. output_dir is mandatory and validated by the file boundary policy (temp sandbox in Plan Staging).",
        false, "bim",
        QJsonObject{
            {"twin_path", propString("Path to project_twin.json (alias: file_path).")},
            {"file_path", propString("Alias of twin_path.")},
            {"output_dir", propString("Mandatory output directory for generated DWG/IFC/PDF files; must be inside attached workspace folder or temp sandbox in Plan Staging.")},
            {"levels", QJsonObject{{"type", "array"}, {"items", itemStr()}, {"description", "Optional array of level_id values; default = all levels from project_twin.json."}}},
            {"disciplines", QJsonObject{{"type", "array"}, {"items", itemStr()}, {"description", "Optional array of discipline tags (e.g. ['AR','KR','EOM']); default = disciplines from twin.json / artifact paths, else ['AR']."}}},
            {"include_elevations_and_sections", propBool("Include the multi-sheet elevations/sections DWG bundle (default true).")},
            {"include_ifc", propBool("Include IFC4 model export (default true).")},
            {"include_step", propBool("Include STEP AP214 assembly export (default true for mech_assembly_v1).")},
            {"include_pdf_album", propBool("Include merged PDF album of all generated DWG sheets (default true).")},
            {"plot_style", propString("Optional plot style preset forwarded to publish_dwg_album.")},
            {"plot_style_path", propString("Optional .ctb/.stb path forwarded to publish_dwg_album.")},
            {"sheet_format", propString("Sheet format for plan sheets ('AUTO', 'A4', 'A3', 'A2', 'A1', 'A0'; default 'AUTO').")},
            {"landscape", propBool("Landscape sheet orientation (default true).")},
            {"scale", propNumber("Optional explicit scale denominator; <=0/omitted => auto-fit.")},
            {"title", propString("Optional drawing title prefix.")},
            {"include_room_explication", propBool("Include room explication table on plan sheets (default true).")},
            {"include_opening_marks", propBool("Include opening marks on plan sheets (default true).")},
            {"include_mep_panels", propBool("Include electrical panel symbols on plan sheets (default true).")},
            {"overrides_path", propString("Optional sheet_overrides.json path (auto-detected beside the twin).")},
            {"project_root", propString("Optional explicit project root for artifact paths.")},
            {"also_render_preview", propBool("Also render sheet previews (default false for speed).")}
        },
        {"output_dir"}));

    tools.append(makeToolDef(
        "extract_twin_from_dwg",
        "Reverse-engineer one or more existing DWG/DXF files into a validated `project_twin.json` (auto-detecting `aec_building_v1` vs `mech_assembly_v1`): reconstructs double-line architectural walls (80..650 mm parallel face pairs with exact thickness & joined corner axes), doors/windows from face gaps and INSERT blocks, datums (grid axes), closed room contours & tags, tables, and Paper Space title metadata; or extracts a mechanical assembly (`mech_assembly_v1`) from parts lists and position leaders.",
        false, "bim",
        QJsonObject{
            {"file_path", propString("Single DWG/DXF file path to extract.")},
            {"file_paths", QJsonObject{{"type", "array"}, {"items", itemStr()}, {"description", "Array of DWG/DXF file paths to extract and merge across sheets into one project_twin.json."}}},
            {"output_path", propString("Optional destination path to save merged project_twin.json (requires export permission).")},
            {"domain", propEnum("Optional target domain override: 'aec_building_v1' or 'mech_assembly_v1' (omit to auto-detect from drawing walls vs parts list/leaders).", {"aec_building_v1", "mech_assembly_v1"})},
            {"project_id", propString("Optional project identifier stored in parameters.project_id.")},
            {"project_name", propString("Optional project display name overriding title-block metadata.")},
            {"project_code", propString("Optional project code/cipher overriding title-block metadata.")},
            {"stage", propString("Optional design stage overriding title-block metadata (e.g. 'П', 'Р').")},
            {"level_id", propString("Optional level ID for single-sheet extraction (default L1; auto-inferred per sheet if omitted).")},
            {"project_root", propString("Optional project root folder for storing relative artifact paths in project_twin.json.")},
            {"discipline", propString("Optional discipline hint (AR, KR, EOM, OV, VK, MEP).")},
            {"datum_dedupe_mm", propNumber("Optional tolerance in mm for deduplicating grid/datum coordinates across sheets (default 25.0).")},
            {"units", propEnum("Drawing units, only when the file declares none or wrong ones (default: $INSUNITS of the file).", {"mm", "cm", "m", "in", "ft"})},
            {"replace_existing", propBool("Allow replacing an existing model at output_path that was not made by extraction (default false).")}
        }));

    tools.append(makeToolDef(
        "propagate_project_changes",
        "Cascade propagator over validated project_twin.json: regenerates stale or missing deliverables transactionally with non-destructive IR_* DWG layer merge (preserving custom non-IR_* user layers).",
        false, "bim",
        QJsonObject{
            {"file_path", propString("Path to project_twin.json.")},
            {"folder_path", propString("Optional project folder path (auto-locates project_twin.json).")},
            {"project_root", propString("Optional project root folder overriding auto-detected root.")},
            {"overrides_path", propString("Optional path to sheet_overrides.json.")},
            {"logical_ids", QJsonObject{{"type", "array"}, {"items", itemStr()}, {"description", "Optional subset of artifact logical_id values to update."}}},
            {"dry_run", propBool("Plan cascade steps without writing files to disk.")},
            {"stage_only", propBool("Build drafts in temp sandbox without overwriting final deliverables (used by Plan Review).")},
            {"apply", propBool("Approve and commit drafted deliverables atomically to disk and stamp artifacts in project_twin.json.")},
            {"also_render_preview", propBool("Render sheet PNG previews for updated DWG artifacts (default false).")}
        }));

    tools.append(makeToolDef(
        "plan_project_team",
        "Multi-discipline team planner over project_twin.json: validates Building IR, checks sync status, builds a compact shared project digest, and decomposes an engineering goal into isolated read-only sub-agent tasks for disciplines AR, KR, MEP, and NormController.",
        true, "bim",
        QJsonObject{
            {"user_goal", propString("Engineering task or audit goal for the multi-discipline team (required).")},
            {"file_path", propString("Local path to project_twin.json (optional if folder_path or twin_json is provided).")},
            {"folder_path", propString("Project folder path containing project_twin.json or 00_Brief/project_twin.json.")},
            {"twin_json", propObject("Optional inline Building IR JSON object.")},
            {"disciplines", QJsonObject{{"type", "array"}, {"items", itemStr()}, {"description", "Optional discipline subset: ['AR','KR','MEP','NORM'] (defaults to all 4)."}}},
            {"digest_max_tokens", propInt("Token cap for compact shared project digest (default 1200).")}
        },
        {"user_goal"}));

    tools.append(makeToolDef(
        "manage_dwg_layer_state",
        "Native management of AutoCAD layer state files (.las, LAYERSTATEDICTIONARY/LAYERSTATE) via AiDwgCore without requiring AutoCAD. "
        "action=export: exports layer properties of a DWG/DXF (including attached XRef layers 'XrefName|LayerName' when include_xref_layers=true) to a .las file (default UTF-8 BOM for non-ASCII layer names) with optional layer_filter and overrides, or synthesizes a .las from layers[] + state_name. "
        "action=inspect: reads a .las file (auto-detecting UTF-8 BOM, UTF-16LE/BE BOM, UTF-8, CP1251) and returns state_name, mask, current_layer, and full layer flags. "
        "action=apply: applies a .las file to a COPY of DWG (source stays untouched), supporting XRef overrides, allow_proxy_save, and no_effective_changes; save_into_dwg_dictionary=true (or action=save_to_dwg) also stores the named state inside the ACAD_LAYERSTATES dictionary.",
        false, "cad_office",
        QJsonObject{
            {"action", propEnum("Action: export | inspect | apply | save_to_dwg", {"export", "inspect", "apply", "save_to_dwg"})},
            {"file_path", propString("export: source DWG/DXF; inspect: .las file; apply: source DWG/DXF (or .las when dwg_path is set).")},
            {"output_path", propString("Output file: .las for export, .dwg/.dxf for apply. Relative paths resolve strictly inside attached workspace folders.")},
            {"las_path", propString("apply: path to .las file (may be relative to the attached folder).")},
            {"dwg_path", propString("apply: source DWG/DXF when file_path points to a .las file.")},
            {"state_name", propString("Layer state name for export (default 'LayerState').")},
            {"description", propString("Optional layer state description for export.")},
            {"current_layer", propString("Current layer stored in the exported state (default '0' or first layer).")},
            {"layers", propArray("export without DWG: [{name, on, frozen, locked, plot, new_viewport_frozen, color_index, true_color ('#RRGGBB' or int), rgb [r,g,b], linetype, lineweight, plot_style, transparency (0..90%), description}].", itemObj())},
            {"layer_filter", propStringArray("export: optional exact layer names or wildcards (e.g. 'AR_*', 'Ref|*').")},
            {"overrides", propObject("export: optional property overrides keyed by layer name (incl. 'XrefName|LayerName'), e.g. {\"Ref|Walls\": {\"on\": false}}.")},
            {"include_xref_layers", propBool("export: include attached XRef layers ('XrefName|LayerName') with host overrides (default true).")},
            {"resolve_xrefs", propBool("export: resolve external references on disk (default true).")},
            {"xref_search_dirs", propStringArray("export: extra XRef search directories (within allowed workspace folders).")},
            {"encoding", propEnum("export: .las file encoding (default utf-8-bom for reliable Unicode/Cyrillic support in AutoCAD).", {"utf-8-bom", "utf-16le", "cp1251", "utf-8"})},
            {"mask", propInt("Layer state property bitmask (default 2047: all properties enabled).")},
            {"allow_proxy_save", propBool("apply: allow saving a DWG that contains proxy objects (default false for proxy safety).")},
            {"save_into_dwg_dictionary", propBool("apply/save_to_dwg: write state into the ACAD_LAYERSTATES XRecord dictionary inside the DWG.")},
            {"overwrite_existing", propBool("apply: overwrite output_path if it already exists (default true).")}
        },
        {"action"}));

    tools.append(makeToolDef(
        "write_workspace_file",
        "Write any text or binary file strictly inside an attached workspace folder with no extension whitelist (.las, .scr, .lsp, .dcl, .lin, .pat, .ctb, .stb, .dwt, .csv, .json, .md, .txt, .xml, .yaml, .py, .bat, .png, .bin, etc.). "
        "Provide file_path (or output_path) and exactly one of content (text) or content_base64 (binary). Path traversal outside attached folders is rejected; size limit 25 MB; atomic write. "
        "In PlanStaging drafts inside a temp sandbox as save_local_file; in Autonomous writes directly to the attached folder.",
        false, "cad_office",
        QJsonObject{
            {"file_path", propString("Target path relative to the attached workspace folder or absolute inside it (any extension).")},
            {"output_path", propString("Alias of file_path (when file_path is omitted).")},
            {"content", propString("Text content to write. Supply content OR content_base64 (exactly one).")},
            {"content_base64", propString("Base64-encoded binary content (png, pdf, dwg, bin, etc.). Supply content OR content_base64.")},
            {"encoding", propEnum("Text encoding (default utf-8).", {"utf-8", "utf-8-bom", "cp1251", "ascii"})},
            {"line_endings", propEnum("Line ending conversion for text content (default preserve).", {"crlf", "lf", "preserve"})},
            {"overwrite", propBool("Overwrite existing file (default true; returns file_exists when false).")}
        }));

    tools.append(makeToolDef(
        "run_autocad_script",
        "Run AutoCAD Core Console (accoreconsole.exe) on an isolated temp copy of a DWG ONLY when the user explicitly asks for AutoCAD/AutoLISP or rare AutoCAD-only features (dynamic blocks, vertical Civil/MEP proxies, custom .lsp). "
        "Accepts either plot_id (Host/EDMS DB drawing, auto-downloaded with companion fonts/PC3/CTB into isolated {{INPUT_DWG}} and support_dirs) or local file_path. "
        "For printing DWG to PDF via AutoCAD Core Console, prefer publish_dwg_album(plot_id=..., use_autocad_plot=true) instead of hand-writing a 17-prompt _-PLOT script. "
        "Do NOT use for standard DWG creation, geometry edits, viewport scale/framing, or native PDF/PNG export — use build_dwg_drawing, modify_dwg_geometry, publish_dwg_album, and render_dwg_preview instead. "
        "Pass script_content and optional lisp_content inline (do not save temp .scr/.lsp files via write_workspace_file). Supports placeholders {{INPUT_DWG}}, {{OUTPUT_DWG}}, {{OUTPUT_FILE}}, {{WORK_DIR}}, {{SUPPORT_DIR}}, {{LISP_FILE}}. "
        "Returns output_path, collected_files[], console_output, stderr_output, exit_code. When accoreconsole.exe is absent, returns autocad_console_unavailable so you can fall back to native tools. "
        "In PlanStaging runs in an isolated sandbox and stages final artifacts for review; in Autonomous writes results to the attached folder.",
        false, "cad_office",
        QJsonObject{
            {"plot_id", propInt("Optional Host/EDMS document ID (.dwg/.dxf); automatically downloads the drawing and its companion fonts/CTB/PC3 files into isolated {{INPUT_DWG}} and support_dirs.")},
            {"file_path", propString("Optional source .dwg/.dxf copied to isolated {{INPUT_DWG}} (source stays untouched).")},
            {"template_path", propString("Optional .dwt/.dwg template when file_path is omitted.")},
            {"script_content", propString("AutoCAD .scr script text supporting {{INPUT_DWG}}, {{OUTPUT_DWG}}, {{OUTPUT_FILE}}, {{WORK_DIR}}, {{LISP_FILE}}. FILEDIA/CMDDIA are disabled automatically. For DWG output always save with (command \"_.SAVEAS\" \"2018\" \"{{OUTPUT_DWG}}\") (never use _.QSAVE on a new drawing without file_path, and never hardcode absolute temp paths). Headless accoreconsole.exe has no graphical viewport pickbox: avoid coordinate-pick commands like _.DIMDIAMETER/_.DIMRADIUS by point; use _.DIMLINEAR/_.DIMALIGNED, (entlast), or entmake.")},
            {"lisp_content", propString("Optional AutoLISP (.lsp) source saved in the sandbox as {{LISP_FILE}}; load via (load \"{{LISP_FILE}}\").")},
            {"output_path", propString("Optional target output file (.pdf/.dwg/.dxf/.las/etc.) written by the script via {{OUTPUT_FILE}}/{{OUTPUT_DWG}}.")},
            {"collect_files", propStringArray("Optional filenames or globs of extra files created in {{WORK_DIR}} (e.g. [\"*.pdf\",\"*.las\",\"*.csv\"]).")},
            {"timeout_sec", propInt("Execution timeout in seconds (default 90, max 600).")},
            {"idle_timeout_sec", propInt("Optional idle timeout in seconds while waiting for interactive prompts (default 12).")},
            {"autocad_console_path", propString("Optional override path to accoreconsole.exe.")},
            {"keep_work_dir", propBool("Optional: keep temp sandbox directory after execution for debugging.")}
        }));

    tools.append(makeToolDef(
        "manage_dwg_plot_style",
        "Native AutoCAD plot style table (.ctb/.stb) inspection and export without AutoCAD. "
        "action=inspect reads a .ctb/.stb file and returns description, scale_factor, apply_factor, lineweight_table[], and ACI 1..255 styles[]. "
        "action=export builds a zlib-compressed .ctb/.stb from preset 'monochrome_gost' | 'grayscale' | 'color_gost' (default color_gost) with custom lineweights, colors, screening, and styles[]. "
        "Generated or existing .ctb files work via plot_style_path in render_dwg_preview, render_dwg_region, export_vector, and publish_dwg_album.",
        false, "cad_office",
        QJsonObject{
            {"action", propEnum("Action: inspect | export", {"inspect", "export"})},
            {"file_path", propString("inspect: path to .ctb/.stb file.")},
            {"output_path", propString("export: output .ctb/.stb path (inside attached workspace folder).")},
            {"preset", propString("export preset: monochrome_gost | grayscale | color_gost (default color_gost).")},
            {"format", propEnum("export format (inferred from output_path extension if omitted).", {"ctb", "stb"})},
            {"description", propString("Plot style table description.")},
            {"scale_factor", propNumber("Table scale factor (default 1.0).")},
            {"apply_factor", propBool("Apply scale_factor to lineweights (default false).")},
            {"lineweights_mm", propArray("Full lineweight table in mm (overrides custom_lineweight_table).", itemNum())},
            {"colors", propObject("Per-ACI color overrides: {\"1\":\"#000000\", \"2\":[r,g,b], ...}.")},
            {"aci_colors", propObject("Alias of colors.")},
            {"lineweight_mm_by_aci", propObject("Per-ACI lineweights in mm: {\"1\":0.5,\"8\":0.18,...}.")},
            {"thickness_mm", propObject("Alias of lineweight_mm_by_aci.")},
            {"styles", propArray("Detailed style overrides: [{aci, color, screening, lineweight_mm, linetype, fill_style, color_policy, grayscale}].", itemObj())}
        },
        {"action"}));

    tools.append(makeToolDef(
        "package_dwg_etransmit",
        "Native ETRANSMIT packager creating a UTF-8 ZIP bundle from one or more DWG files on isolated copies (originals are never modified). "
        "Recursively resolves XRefs and raster references, reports missing_references[], optionally converts XRef paths to relative or binds XRefs (proxy-safe), adds include_files[], and writes transmittal_report.txt and/or manifest.json with SHA-256 hashes.",
        false, "cad_office",
        QJsonObject{
            {"file_path", propString("Primary source DWG (or use files[]).")},
            {"files", propArray("Multiple source DWGs: path strings or objects {file_path}.",
                                propStringOrObjectItems(QJsonObject{{"file_path", itemStr()}}))},
            {"output_zip_path", propString("Target .zip ETRANSMIT archive path (relative paths stay inside attached folder).")},
            {"include_files", propArray("Additional files (.ctb/.las/.lin/.pat/PDF/specs) as path strings or {file_path, target_path?}.",
                                        propStringOrObjectItems(QJsonObject{{"file_path", itemStr()}, {"target_path", itemStr()}}))},
            {"relative_xref_paths", propBool("Rewrite XRef paths to relative paths inside copied DWGs (default true).")},
            {"bind_xrefs", propBool("Bind XRefs into copied DWGs instead of keeping external paths (default false; requires allow_proxy_save for proxy DWGs).")},
            {"report_format", propEnum("Reports to embed in ZIP: txt | json | both.", {"txt", "json", "both"})},
            {"allow_proxy_save", propBool("Allow bind_xrefs on DWGs containing proxy objects (default false).")}
        }));

    tools.append(makeToolDef(
        "manage_dwg_tables",
        "Native DWG table management and multi-pass PURGE without AutoCAD. "
        "action=purge iteratively removes unused blocks, layers, linetypes, text_styles, and dim_styles while protecting system entries ('0','Defpoints','Continuous','ByLayer','ByBlock','Standard', Model/Paper, anonymous/XRef blocks). "
        "action=upsert_style creates/updates a linetype (pattern[], pattern_text, or .lin import), text_style, dim_style, or layout (PlotSettings). "
        "action=delete_style deletes an unused non-system style or layout. action=list reads tables. Writes to output_path (source stays untouched).",
        false, "cad_office",
        QJsonObject{
            {"action", propEnum("Action: purge | upsert_style | delete_style | list", {"purge", "upsert_style", "delete_style", "list"})},
            {"file_path", propString("Source DWG/DXF path.")},
            {"output_path", propString("Output DWG copy (not needed for list).")},
            {"types", propArray("purge: categories to clean (blocks, layers, linetypes, text_styles, dim_styles; default all).", itemStr())},
            {"table", propString("Table name: linetype | text_style | dim_style | layout (plural aliases accepted).")},
            {"name", propString("Style or layout name.")},
            {"new_name", propString("New name when renaming a layout.")},
            {"description", propString("Description for linetype or text_style.")},
            {"pattern", propArray("Linetype dash/gap pattern in drawing units (e.g. [12,-3,1.5,-3]).", itemNum())},
            {"pattern_text", propString("Linetype pattern text, e.g. 'A,12,-3,1.5,-3'.")},
            {"lin_file_path", propString("Import linetype definition from a .lin file (selected by name).")},
            {"lin_content", propString("Import linetype definition from inline .lin text.")},
            {"font", propString("text_style: font filename.")},
            {"bigfont", propString("text_style: big font filename.")},
            {"height", propNumber("text_style: fixed height in drawing units (0 = variable).")},
            {"width_factor", propNumber("text_style: width factor.")},
            {"oblique_angle", propNumber("text_style: oblique angle in degrees.")},
            {"text_height", propNumber("dim_style: dimension text height.")},
            {"arrow_size", propNumber("dim_style: arrowhead size.")},
            {"scale", propNumber("dim_style: overall scale factor (dimscale).")},
            {"linear_scale_factor", propNumber("dim_style: linear measurement scale factor.")},
            {"decimal_places", propInt("dim_style: decimal precision.")},
            {"text_style", propString("dim_style: text style name.")},
            {"linetype", propString("dim_style: linetype name.")},
            {"units", propString("dim_style: LinearUnitFormat (Decimal, Architectural, etc.).")},
            {"paper_width", propNumber("layout: paper width in paper_units (mm/inches).")},
            {"paper_height", propNumber("layout: paper height in paper_units.")},
            {"paper_size", propString("layout: canonical paper size name (e.g. ISO_full_bleed_A3_(420.00_x_297.00_MM)).")},
            {"paper_units", propString("layout: mm | inches.")},
            {"paper_rotation", propString("layout: 0 | 90 | 180 | 270 degrees.")},
            {"plot_type", propString("layout: layout | extents | limits | window | view | display.")},
            {"style_sheet", propString("layout: plot style table filename (.ctb/.stb).")},
            {"plot_settings", propObject("layout: nested PlotSettings object accepting the same layout fields.")},
            {"allow_proxy_save", propBool("Allow saving a DWG containing proxy objects (default false).")},
            {"overwrite_existing", propBool("Overwrite output_path if it exists (default true).")}
        },
        {"action"}));

    tools.append(makeToolDef(
        "extract_dwg_data",
        "Native tabular extraction of DWG entities (DATAEXTRACTION equivalent) without AutoCAD. "
        "Filters: entity_types[], layers[], block_names[], layout, bbox [x0,y0,x1,y1]. "
        "Supports fields[] (handle, type, layer, color, color_index, linetype, lineweight, length, area, perimeter, center_x, center_y, min_x..max_y, text, block_name, rotation_deg, scale_x, scale_y, attributes, attr:<TAG>), "
        "group_by[] (count, sum_length, sum_area), and CSV (UTF-8 BOM) / JSON export.",
        false, "cad_office",
        QJsonObject{
            {"file_path", propString("Source DWG/DXF path.")},
            {"entity_types", propArray("Filter by entity type: Line, LwPolyline, Polyline2D, Arc, Circle, TextEntity, MText, Insert, Dimension, ...", itemStr())},
            {"layers", propArray("Filter by layer names or wildcards (e.g. AR_*).", itemStr())},
            {"block_names", propArray("Filter inserts by block name or wildcard.", itemStr())},
            {"layout", propString("Filter by layout name (Model, Layout1, ...).")},
            {"bbox", propArray("Filter by bounds intersection with [x0,y0,x1,y1].", itemNum())},
            {"fields", propArray("Output columns (default: handle,type,layer,text,block_name,length,area).", itemStr())},
            {"group_by", propArray("Group-by columns producing groups[] with count/sum_length/sum_area.", itemStr())},
            {"output_csv_path", propString("Optional output .csv path (UTF-8 BOM, CRLF).")},
            {"output_json_path", propString("Optional output .json path with full result.")},
            {"csv_delimiter", propString("CSV delimiter: ';' (default) or ','.")},
            {"max_rows", propInt("Maximum rows to return (default 50000).")}
        },
        {"file_path"}));

    tools.append(makeToolDef(
        "wblock_export_dwg",
        "Native WBLOCK exporter: writes selected entities (handles[], layer, bbox, or block_name definition) into a new clean DWG shifted relative to base_point [x,y], carrying only referenced layers, linetypes, styles, and nested blocks. Source DWG stays untouched.",
        false, "cad_office",
        QJsonObject{
            {"file_path", propString("Source DWG/DXF path.")},
            {"output_path", propString("Output clean DWG path (must differ from source).")},
            {"handles", propArray("Entity handles to export.", itemStr())},
            {"layer", propString("Export all ModelSpace entities on this layer.")},
            {"bbox", propArray("Export ModelSpace entities whose bounds intersect [x0,y0,x1,y1].", itemNum())},
            {"block_name", propString("Export a block definition's contents as top-level entities.")},
            {"base_point", propArray("Base point [x,y] shifted to (0,0); default [0,0].", itemNum())},
            {"overwrite_existing", propBool("Overwrite output_path if it exists (default true).")}
        },
        {"file_path", "output_path"}));

    tools.append(makeToolDef(
        "inspect_cad_pattern",
        "Parser and generator for AutoCAD .lin (linetypes) and .pat (hatch patterns). "
        "action=inspect parses a .lin/.pat file into structured JSON (linetypes[] or patterns[]). "
        "action=export generates a CRLF .lin/.pat file from linetypes[]/patterns[]. Import a .lin linetype into a DWG via manage_dwg_tables action=upsert_style table=linetype lin_file_path=...",
        false, "cad_office",
        QJsonObject{
            {"action", propEnum("Action: inspect | export", {"inspect", "export"})},
            {"file_path", propString("inspect: path to .lin/.pat file.")},
            {"output_path", propString("export: output .lin/.pat path.")},
            {"format", propEnum("export format: lin | pat (inferred from extension if omitted).", {"lin", "pat"})},
            {"linetypes", propArray("export lin: [{name, description, pattern:[12,-3,1.5,-3]}].", itemObj())},
            {"patterns", propArray("export pat: [{name, description, lines:[{angle_deg, origin:[x,y], delta:[dx,dy], dashes:[...]}]}].", itemObj())}
        }));

    tools.append(makeToolDef(
        "read_spilled_tool_output",
        "Read a paged UTF-8 chunk of an oversized tool output saved during the current session.",
        false, "core",
        QJsonObject{
            {"spill_id", propString("Identifier from the spill_id field of a truncated tool response.")},
            {"offset_chars", propInt("0-based character offset to start reading from (default 0).")},
            {"max_chars", propInt("Maximum characters to return, clamped to 256..40000 (default 12000).")}
        },
        {"spill_id"}));

    tools.append(makeToolDef(
        "delegate_engineering_task",
        "Delegate an isolated domain-neutral engineering sub-task to a sub-agent with a clean 15k-35k context window and bounded step budget.",
        false, "runtime",
        QJsonObject{
            {"task", propString("Clear self-contained engineering sub-task prompt.")},
            {"title", propString("Short label for the delegated sub-task.")},
            {"allow_writes", propBool("Allow writing/updating artifacts inside parent workspace bounds (default false).")},
            {"allowed_files", propArray("Optional workspace file paths relevant to the sub-task.", itemStr())},
            {"tool_groups", propArray("Optional tool group IDs to pre-activate for the sub-agent.", itemStr())},
            {"max_steps", propInt("Maximum sub-agent steps, clamped to 2..12 (default 6).")},
            {"context_window_tokens", propInt("Isolated context window tokens, clamped to 15000..35000 (default 24000).")}
        },
        {"task"}));

    tools.append(makeToolDef(
        "query_project_graph",
        "Incremental SQLite/FTS5 project graph across DWG/DXF, XLSX, DOCX, PDF, IFC/STEP. Modes: search (cross-format entities+locators with Cyrillic/Latin homoglyphs), impact (1..N-hop blast radius & checks), health_and_revisions (broken refs, qty/power/rev conflicts), reindex.",
        true, "context",
        QJsonObject{
            {"mode", propEnum("Query mode: search|impact|health_and_revisions|reindex.", {"search", "impact", "health_and_revisions", "reindex"})},
            {"project_dir", propString("Project folder path (defaults to attached folder).")},
            {"project_id", propInt("Optional DMS project ID via host bridge.")},
            {"query", propString("Entity mark, ESKD/doc code, axis, or file path (for search/impact).")},
            {"max_hops", propInt("Impact traversal depth 1..4 (default 2).")},
            {"limit", propInt("Max search hits (default 25).")},
            {"entity_kinds", propArray("Optional entity kind filter.", itemStr())},
            {"graph_db_path", propString("Optional explicit SQLite graph DB path.")}
        }));

    tools.append(makeToolDef(
        "search_workspace_files",
        "Index attached/workspace folders into a local SQLite FTS5 search index (AiArchiveIndex) and search file contents by keywords with BM25 ranking and contextual snippets.",
        false, "local_folders",
        QJsonObject{
            {"action", propEnum("Operation: 'search' (default; auto-indexes if dir_path/directories given or index empty) | 'index' | 'stats'.", {"search", "index", "stats"})},
            {"query", propString("Search query text (required for action='search').")},
            {"dir_path", propString("Workspace directory path to index/search (must be inside attached folders).")},
            {"directories", propArray("Optional list of workspace directories to index/search.", itemStr())},
            {"extensions", propArray("Optional lowercase extensions to index/filter (e.g. ['dwg','docx','xlsx','pdf','md','txt','json']).", itemStr())},
            {"extension", propString("Optional single extension filter for search.")},
            {"reindex", propBool("Force re-indexing even if files are already indexed (default false).")},
            {"limit", propInt("Maximum search hits to return (default 15, max 100).")},
            {"db_path", propString("Optional SQLite FTS5 index path inside workspace or temp dir.")}
        }));

    tools.append(makeToolDef(
        "manage_project_knowledge",
        "Manage versioned, source-bound project knowledge records in SQLite FTS5 (AiProjectKnowledgeIndex): upsert facts, query with project isolation and revision matching, view history, or revert to an earlier version.",
        false, "local_folders",
        QJsonObject{
            {"action", propEnum("Operation: 'upsert' | 'query' | 'history' | 'revert'.", {"upsert", "query", "history", "revert"})},
            {"project_id", propString("Logical project identifier for strict isolation (default 'default').")},
            {"entry_id", propString("Stable knowledge entry ID (required for upsert/history/revert).")},
            {"title", propString("Short title of the engineering fact or decision (upsert).")},
            {"marks", propString("Optional discipline/tag markers, e.g. 'AR EOM HVAC' (upsert).")},
            {"content", propString("Full factual statement, parameter value, or constraint (upsert).")},
            {"source_ref", propString("Optional source file path or document reference (upsert).")},
            {"query", propString("Full-text query string (query).")},
            {"max_results", propInt("Maximum hits to return for query (default 5, max 50).")},
            {"target_version", propInt("1-based version number to restore (revert).")},
            {"db_path", propString("Optional SQLite knowledge DB path inside workspace or temp dir.")}
        },
        {"action"}));

    tools.append(makeToolDef(
        "build_revision_change_register",
        "Compare two project revisions (directories or explicit file manifests) via AiChangeRegisterService, tracking new, recurring, and closed remarks: quantity contradictions between DWG, Excel, Word and PDF, Excel formula errors, and outdated norms (drawing quality issues are only named, see drawing_quality_note), with optional JSON/XLSX export.",
        false, "expertise_pdf",
        QJsonObject{
            {"previous_dir", propString("Directory containing the previous revision files.")},
            {"current_dir", propString("Directory containing the current revision files.")},
            {"previous_label", propString("Optional label for the previous revision.")},
            {"current_label", propString("Optional label for the current revision.")},
            {"previous_entries", propArray("Optional explicit previous file entries [{file_path, logical_id?, revision?, role?}].", itemObj())},
            {"current_entries", propArray("Optional explicit current file entries [{file_path, logical_id?, revision?, role?}].", itemObj())},
            {"counting_scope", propString("DWG counting scope: model_only | model_and_paper | model_and_xref | all.")},
            {"dedup_paper_repeats", propBool("Deduplicate PaperSpace repeats of ModelSpace blocks (default false).")},
            {"project_dictionary", propObject("Optional alias -> canonical item key map for reconciliation.")},
            {"check_norms", propBool("Check outdated normative references in documents (default true).")},
            {"check_dwg_clashes", propBool("Run DWG clash checks when comparing revisions (default false).")},
            {"previous_register_json", propObject("Optional JSON register from an earlier run to serve as baseline.")},
            {"output_json_path", propString("Optional output path for the change register JSON report.")},
            {"output_xlsx_path", propString("Optional output path for the change register Excel (.xlsx) report.")},
            {"output_path", propString("Optional output path (.xlsx or .json inferred from extension).")}
        }));

    // S2-03: Orthogonal canonical tool showcase (<=51 visible tools in openAiToolDefinitions / MCP tools/list)
    // while keeping 100% backward compatibility in toolDefinitions(), AiToolAccessPolicy, and executeTool().
    static const QHash<QString, QString> kHiddenAliasOf = {
        {QStringLiteral("enable_tool_group"),                  QStringLiteral("request_tool_group")},
        {QStringLiteral("run_engineering_calc"),               QStringLiteral("engineering_calc")},
        {QStringLiteral("solve_engineering_notebook"),         QStringLiteral("engineering_calc")},
        {QStringLiteral("read_pdf_pages"),                     QStringLiteral("read_document_content")},
        {QStringLiteral("inspect_document_images"),            QStringLiteral("read_document_content")},
        {QStringLiteral("read_spilled_tool_output"),           QStringLiteral("read_document_content")},
        {QStringLiteral("recalculate_excel_formulas"),         QStringLiteral("edit_excel_document")},
        {QStringLiteral("merge_excel_specs"),                  QStringLiteral("build_excel_pro")},
        {QStringLiteral("plan_project_team"),                  QStringLiteral("delegate_engineering_task")},
        {QStringLiteral("diff_dwg_drawings"),                  QStringLiteral("compare_document_versions")},
        {QStringLiteral("diff_ifc_models"),                    QStringLiteral("compare_document_versions")},
        {QStringLiteral("diff_project_twin"),                  QStringLiteral("compare_document_versions")},
        {QStringLiteral("generate_word_redline"),              QStringLiteral("compare_document_versions")},
        {QStringLiteral("search_web_images"),                  QStringLiteral("web_search")},
        {QStringLiteral("render_dwg_preview"),                 QStringLiteral("inspect_dwg")},
        {QStringLiteral("render_dwg_region"),                  QStringLiteral("inspect_dwg")},
        {QStringLiteral("replace_dwg_text"),                   QStringLiteral("modify_dwg_geometry")},
        {QStringLiteral("fix_dwg_layers"),                     QStringLiteral("modify_dwg_geometry")},
        {QStringLiteral("audit_purge_dwg"),                    QStringLiteral("manage_dwg_tables")},
        {QStringLiteral("convert_cad_bim"),                    QStringLiteral("build_dwg_drawing")},
        {QStringLiteral("analyze_mep_network"),                QStringLiteral("audit_dwg")},
        {QStringLiteral("verify_mep_graph"),                   QStringLiteral("audit_dwg")},
        {QStringLiteral("extract_dwg_boq"),                    QStringLiteral("extract_dwg_data")},
        {QStringLiteral("link_cross_source_revisions"),        QStringLiteral("audit_project_consistency")},
        {QStringLiteral("audit_normative_references"),         QStringLiteral("audit_project_consistency")},
        {QStringLiteral("build_revision_change_register"),     QStringLiteral("audit_project_consistency")},
        {QStringLiteral("assemble_volume_release"),            QStringLiteral("publish_dwg_album")},
        {QStringLiteral("extract_ifc_boq"),                    QStringLiteral("audit_ifc_model")},
        {QStringLiteral("detect_ifc_clashes"),                 QStringLiteral("audit_ifc_model")},
        {QStringLiteral("build_ifc_from_twin"),                QStringLiteral("build_dwg_from_twin")},
        {QStringLiteral("render_ifc_views"),                   QStringLiteral("audit_ifc_model")},
        {QStringLiteral("inspect_step_iges"),                  QStringLiteral("build_cad_3d")},
        {QStringLiteral("inspect_project_twin"),               QStringLiteral("save_project_twin")},
        {QStringLiteral("validate_project_twin"),              QStringLiteral("save_project_twin")},
        {QStringLiteral("check_project_sync"),                 QStringLiteral("propagate_project_changes")},
        {QStringLiteral("project_2d_elevations_and_sections"), QStringLiteral("build_dwg_from_twin")},
        {QStringLiteral("manage_schedule"),                    QStringLiteral("get_context")},
        {QStringLiteral("merge_word_documents"),               QStringLiteral("edit_word_document")},
        {QStringLiteral("review_word_document"),               QStringLiteral("edit_word_document")},
        {QStringLiteral("convert_to_pdf"),                     QStringLiteral("publish_dwg_album")},
        {QStringLiteral("merge_pdf_files"),                    QStringLiteral("publish_dwg_album")},
        {QStringLiteral("fetch_web_page"),                     QStringLiteral("web_search")}
    };

    static const QHash<QString, QString> kCompactExamples = {
        {QStringLiteral("build_dwg_drawing"),
         QStringLiteral(" Example: {\"output_path\":\"plan.dwg\",\"units\":\"mm\",\"scale\":\"1:100\",\"cad_script\":\"cad.rect(0,0,6000,4000,'WALLS');\"}")},
        {QStringLiteral("modify_dwg_geometry"),
         QStringLiteral(" Example: {\"file_path\":\"plan.dwg\",\"operations\":[{\"op\":\"move\",\"handles\":[\"A1\"],\"dx\":500,\"dy\":0}]}")},
        {QStringLiteral("edit_word_document"),
         QStringLiteral(" Example: {\"file_path\":\"pz.docx\",\"replacements\":{\"Старый шифр\":\"2026-АР-01\"},\"edit_table_cells\":[{\"table_index\":0,\"row\":1,\"col\":2,\"text\":\"120 м²\"}]}")},
        {QStringLiteral("build_gost_docx"),
         QStringLiteral(" Example: {\"output_path\":\"pz.docx\",\"title\":\"Пояснительная записка\",\"blocks\":[{\"type\":\"heading\",\"level\":1,\"text\":\"1. Общие данные\"}]}")},
        {QStringLiteral("edit_excel_document"),
         QStringLiteral(" Example: {\"file_path\":\"spec.xlsx\",\"edit_cells\":[{\"sheet\":\"ВОР\",\"cell\":\"C5\",\"value\":12}]}")},
        {QStringLiteral("build_excel_pro"),
         QStringLiteral(" Example: {\"output_path\":\"spec.xlsx\",\"sheets\":[{\"name\":\"ВОР\",\"headers\":[\"Поз.\",\"Кол-во\"],\"rows\":[[\"1\",10]]}]}")},
        {QStringLiteral("inspect_pdf_booklet"),
         QStringLiteral(" Example: {\"file_path\":\"rev2.pdf\",\"compare_with_path\":\"rev1.pdf\",\"output_diff_pdf\":\"redline.pdf\"}")},
        {QStringLiteral("engineering_calc"),
         QStringLiteral(" Example: {\"mode\":\"notebook\",\"script\":\"I = P*1000/(sqrt(3)*U*cos_phi);\",\"inputs\":{\"P\":15,\"U\":400,\"cos_phi\":0.9}}")},
        {QStringLiteral("build_cad_3d"),
         QStringLiteral(" Example: {\"mode\":\"build_parametric\",\"name\":\"flange\",\"material\":\"Steel_45\",\"parts\":[{\"name\":\"base\",\"type\":\"cylinder\",\"radius\":60,\"height\":20}],\"export_step\":true}")},
        {QStringLiteral("save_project_twin"),
         QStringLiteral(" Example: {\"output_path\":\"00_Brief/project_twin.json\",\"twin_json\":{\"schema_version\":1,\"domain\":\"aec_building_v1\"}}")},
        {QStringLiteral("apply_twin_patch"),
         QStringLiteral(" Example: {\"file_path\":\"project_twin.json\",\"base_ir_sha256\":\"...\",\"owner_scope\":\"routing/piping_a\",\"patch_ops\":[{\"op\":\"set_field\",\"section\":\"parameters\",\"key\":\"p\",\"value\":1}]}")},
        {QStringLiteral("route_3d_connections"),
         QStringLiteral(" Example: {\"file_path\":\"project_twin.json\",\"owner_scope\":\"routing/skid\",\"connections\":[{\"id\":\"R1\",\"from_port_id\":\"P1\",\"to_port_id\":\"P2\",\"diameter_mm\":50,\"clearance_mm\":30}]}")},
        {QStringLiteral("delegate_engineering_task"),
         QStringLiteral(" Example: {\"title\":\"Расчёт нагрузок\",\"task\":\"Рассчитай группы ЭОМ\",\"allow_writes\":true,\"tool_groups\":[\"excel\"]}")},
        {QStringLiteral("query_project_graph"),
         QStringLiteral(" Example: {\"mode\":\"impact\",\"project_dir\":\"proj\",\"query\":\"ЩО-2\",\"max_hops\":2}")}
    };

    // Ensure canonical document/CAD/BIM write tools uniformly expose optional EDMS host-upload fields
    // when a custom IAiHostBridge is attached (stripped to 0 bytes in standalone by filterHostDbSchemaFields).
    static const QSet<QString> kCanonicalEdmsCapableWriteTools = {
        QStringLiteral("build_gost_docx"),
        QStringLiteral("build_excel_pro"),
        QStringLiteral("build_dwg_drawing"),
        QStringLiteral("build_dwg_from_twin"),
        QStringLiteral("build_project_package_from_twin"),
        QStringLiteral("build_cad_3d"),
        QStringLiteral("build_expertise_response_docx"),
        QStringLiteral("generate_iul_docx"),
        QStringLiteral("assemble_expertise_booklet"),
        QStringLiteral("convert_to_pdf"),
        QStringLiteral("publish_dwg_album"),
        QStringLiteral("run_autocad_script"),
        QStringLiteral("package_dwg_etransmit"),
        QStringLiteral("extract_dwg_data"),
        QStringLiteral("manage_dwg_tables"),
        QStringLiteral("manage_dwg_layer_state"),
        QStringLiteral("wblock_export_dwg"),
        QStringLiteral("propagate_project_changes")
    };
    const QJsonObject kStandardEdmsUploadProps{
        {QStringLiteral("plot_id"), propInt(QStringLiteral("Host/EDMS document ID to update an existing record or read as the source document when a custom host bridge is attached."))},
        {QStringLiteral("save_as_new_version"), propBool(QStringLiteral("Save the generated or modified artifact as a new version of plot_id in the connected host/EDMS database."))},
        {QStringLiteral("target_project_id"), propInt(QStringLiteral("Target host/EDMS project ID for uploading the output as a newly registered document."))},
        {QStringLiteral("type_id"), propInt(QStringLiteral("Target host/EDMS project tree leaf/section ID where the document should be placed."))},
        {QStringLiteral("tree_leaf_name"), propString(QStringLiteral("Target host/EDMS project tree section name or path used to resolve type_id automatically."))},
        {QStringLiteral("version_comment"), propString(QStringLiteral("Version or revision note recorded when uploading the output to the connected host/EDMS."))}
    };

    for (int i = 0; i < tools.size(); ++i) {
        QJsonObject def = tools.at(i).toObject();
        const QString name = def.value(QStringLiteral("name")).toString();
        bool changed = false;
        const auto aliasIt = kHiddenAliasOf.constFind(name);
        if (aliasIt != kHiddenAliasOf.constEnd()) {
            def.insert(QStringLiteral("hiddenAliasOf"), aliasIt.value());
            changed = true;
        }
        const auto exIt = kCompactExamples.constFind(name);
        if (exIt != kCompactExamples.constEnd()) {
            const QString curDesc = def.value(QStringLiteral("description")).toString();
            if (!curDesc.contains(QStringLiteral("Example:"))) {
                def.insert(QStringLiteral("description"), curDesc + exIt.value());
                changed = true;
            }
        }
        if (kCanonicalEdmsCapableWriteTools.contains(name)) {
            QJsonObject schema = def.value(QStringLiteral("inputSchema")).toObject();
            QJsonObject props = schema.value(QStringLiteral("properties")).toObject();
            bool propsChanged = false;
            for (auto it = kStandardEdmsUploadProps.constBegin(); it != kStandardEdmsUploadProps.constEnd(); ++it) {
                if (!props.contains(it.key())) {
                    props.insert(it.key(), it.value());
                    propsChanged = true;
                }
            }
            if (propsChanged) {
                schema.insert(QStringLiteral("properties"), props);
                def.insert(QStringLiteral("inputSchema"), schema);
                changed = true;
            }
        }
        if (changed) {
            tools[i] = def;
        }
    }

        return tools;
    }();
    return s_coreTools;
}
