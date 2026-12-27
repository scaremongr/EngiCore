"""Synthetic documents for tst_AuditRecon.cpp, written by python-docx, openpyxl, PyMuPDF, ifcopenshell and ezdxf (not by EngiCore).

    python make_recon_fixtures.py docs <repo>/tests/fixtures/recon     # needs python-docx, openpyxl, PyMuPDF, ifcopenshell
    python make_recon_fixtures.py dxf  <repo>/tests/fixtures/recon     # needs ezdxf
"""
import sys
from pathlib import Path

out = Path(sys.argv[2])
out.mkdir(parents=True, exist_ok=True)
HEAD = ("Поз.", "Наименование", "Марка", "Ед. изм.", "Кол-во")
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"


def xlsx(name, *sheets, head=HEAD):
    import openpyxl
    book = openpyxl.Workbook()
    book.remove(book.active)
    for i, rows in enumerate(sheets):
        s = book.create_sheet(f"Лист{i + 1}")
        for r in [head, *rows]:
            s.append(r)
    book.save(out / name)


def docx(name, *parts):
    """str is a paragraph, ("style", text) a styled paragraph, list a table"""
    import docx as d
    doc = d.Document()
    for p in parts:
        if isinstance(p, str):
            doc.add_paragraph(p)
        elif isinstance(p, tuple):
            doc.add_paragraph(p[1], style=p[0])
        else:
            t = doc.add_table(rows=0, cols=len(p[0]))
            for r in p:
                cells = t.add_row().cells
                for i, v in enumerate(r):
                    cells[i].text = str(v)
    doc.save(out / name)


def pdf(name, *pages, widths=(40, 190, 110, 60, 60), scan=False, above=""):
    import fitz
    doc = fitz.open()
    for rows in pages:
        page = doc.new_page()
        if scan:
            pix = fitz.Pixmap(fitz.csRGB, fitz.IRect(0, 0, 200, 300))
            pix.clear_with(200)
            if name == "scan_b.pdf":  # the same sheet with one more mark on it
                pix.set_rect(fitz.IRect(60, 80, 90, 84), (0, 0, 0))
            page.insert_image(page.rect, pixmap=pix)
            continue
        if above:
            page.insert_text((40, 40), above, fontsize=9, fontname="dv", fontfile=FONT)
        y = 60
        for r in rows:
            x = 40
            for v, w in zip(r, widths):
                page.draw_rect(fitz.Rect(x, y, x + w, y + 22))
                page.insert_text((x + 3, y + 15), str(v), fontsize=9, fontname="dv", fontfile=FONT)
                x += w
            y += 22
    doc.subset_fonts()
    doc.save(out / name, garbage=4, deflate=True)


def docs():
    valve = lambda q, u="шт", m="КЛОП-1": (1, "Клапан", m, u, q)
    pipe = lambda u, q: [valve(1), (2, "Труба Т1", "", u, q)]
    xlsx("valve10.xlsx", [valve(10)])
    xlsx("valve10b.xlsx", [valve(10)])
    xlsx("valve11.xlsx", [valve(11)])
    xlsx("valve_sheets.xlsx", [valve(10)], [valve(10)])
    xlsx("valve_pack.xlsx", [valve(10, "уп")])
    xlsx("valve_mark10.xlsx", [valve(10, "шт", "КЛОП-10")])
    docx("valve12.docx", "Спецификация", [HEAD, valve(12)])
    docx("valve1250.docx", [HEAD, valve("10"), (2, "Труба Т1", "", "м", "1 250,5")])
    xlsx("pipe1250.xlsx", [valve(10), (2, "Труба Т1", "", "м", 1250.5)])
    docx("note.docx", "Пояснительная записка", "Клапанов КЛОП-1 принято 14 шт.")
    docx("norms_a.docx", "Нагрузки приняты по СНиП 2.01.07-85.", "Бетон рассчитан по СНиП 2.03.01-84.")
    docx("norms_b.docx", "Нагрузки приняты по СНиП 2.01.07-85.", "Бетон рассчитан по СП 63.13330.2018.")
    for n, u, q in (("m", "м", 12), ("mm", "мм", 12), ("km", "км", 0.012)):
        xlsx(f"pipe12{n}.xlsx", pipe(u, q))
    xlsx("marks.xlsx", [(1, "Плита", "A500C", "шт", 4), (2, "Колонна", "К11", "шт", 3)])
    gost = "ГОСТ 3262-75"
    xlsx("gost.xlsx", [(1, "Труба Ду15", gost, "м", 100), (2, "Труба Ду20", gost, "м", 50)])
    pdf("gost_swapped.pdf", [HEAD, (1, "Труба Ду15", gost, "м", 50), (2, "Труба Ду20", gost, "м", 100)])
    pdf("spelling.pdf", [HEAD, (1, "Труба 25х2.5", "", "м", 10), (2, "Уголок", "25х25", "м", 5), (3, "Плита 200х100", "", "шт", 3),
                         (4, "Стержень Ø16 А500С", "", "т", "1,25"), (5, "Щётка в25", "", "100 м", 2)])
    xlsx("spelling.xlsx", [(1, "Труба 25x2,5", "", "м", 10), (2, "Уголок", "25×25", "м", 5), (3, "Плита 200×100", "", "шт", 3),
                           (4, "Стержень ⌀16 A500C", "", "кг", 1250), (5, "Щетка B25", "", "м", 200)])
    pdf("scan.pdf", [], scan=True)
    pdf("scan_b.pdf", [], scan=True)
    pdf("no_code.pdf", [HEAD, valve(10)], above="Шифр 2024-16-АР")
    docx("code150.docx", "Шифр 2024-150-АР")
    docx("code_latin.docx", "Шифр 2024-15-AP")
    # revisions
    rows = [(1, "Клапан", "К-1", "шт", 5), (2, "Насос", "Н-1", "шт", 2), (3, "Труба", "Т-1", "м", 30)]
    new = [(1, "Труба", "Т-1", "м", 30), (2, "Клапан", "К-1", "шт", 5), (3, "Насос", "Н-1", "шт", 3)]
    xlsx("rev_a.xlsx", rows)
    xlsx("rev_b.xlsx", new)
    xlsx("rev_unit.xlsx", rows[:2] + [(3, "Труба", "Т-1", "мм", 30)])
    docx("rev_a.docx", [HEAD, *rows])
    docx("rev_b.docx", [HEAD, *new])
    pdf("rev_a.pdf", [HEAD, *rows])
    pdf("rev_b.pdf", [HEAD, *new])
    (out / "broken.xlsx").write_bytes(b"PK\x03\x04 cut off")
    # remarks
    rh = ("№ п/п", "Раздел", "Замечание", "Ответ")
    docx("remarks_table.docx", [rh, ("1", "АР", "Указать предел огнестойкости стен по СП 2.13130.2020.", ""),
                                ("1.1", "АР, лист 3", "Нет РЗ.", ""), ("1.10", "КР, лист 5", "Представить расчёт плиты.\n1) на прогиб;\n2) на трещины.", ""),
                                ("2", "", "Уточнить нагрузки.", "")])
    docx("remarks_text.docx", "Замечания экспертизы", "Раздел 3. Архитектурные решения", "1. Не указана площадь застройки.",
         "2 Не указана отметка чистого пола (лист 4).", "2.1.3 Уточнить марку бетона по СП 63.13330.2018.", "Дополнительно представить:",
         "1) расчёт фундамента;", "2) схему армирования.", "3. Исправить.", "4. Срок устранения:", "12.05.2026 направлено повторно.",
         "Раздел 4. Конструктивные решения", "5. Представить расчёт балки, лист КЖ-7.")
    docx("remarks_auto.docx", "Замечания", ("List Number", "Указать класс бетона плиты перекрытия."), ("List Number", "Представить расчёт на продавливание."))
    docx("remarks_220.docx", *[f"{i}. Уточнить решение узла {i} на листе АР-{i}." for i in range(1, 221)])
    rw = (40, 60, 380)
    body = [(str(i), "АР", f"Замечание {i}: уточнить узел {i}.") for i in range(1, 31)]
    pdf("remarks_table.pdf", [rh[:3], *body[:18]], body[18:], widths=rw)
    # The first row of the second page has an empty cell
    sparse = [(str(i), "" if i == 4 else "АР", "Уточнить марку.") for i in range(1, 8)]
    pdf("remarks_sparse.pdf", [rh[:3], *sparse[:3]], sparse[3:], widths=rw)
    pdf("remarks_25_pages.pdf", *[[rh[:3], (str(i), "АР", f"Замечание {i}: уточнить узел {i}.")] for i in range(1, 26)], widths=rw)
    ifc()


def ifc():
    import ifcopenshell.api as api
    import numpy as np
    f = api.run("project.create_file", version="IFC4")
    p = api.run("root.create_entity", f, ifc_class="IfcProject", name="P")
    api.run("unit.assign_unit", f)
    ctx = api.run("context.add_context", f, context_type="Model")
    body = api.run("context.add_context", f, context_type="Model", context_identifier="Body", target_view="MODEL_VIEW", parent=ctx)
    st = api.run("root.create_entity", f, ifc_class="IfcBuildingStorey", name="1")
    api.run("aggregate.assign_object", f, products=[st], relating_object=p)
    for i in range(3):
        w = api.run("root.create_entity", f, ifc_class="IfcWall", name=f'Стена <{i}> & "ю"')
        r = api.run("geometry.add_wall_representation", f, context=body, length=5, height=3, thickness=0.2)
        api.run("geometry.assign_representation", f, product=w, representation=r)
        m = np.eye(4)
        m[0, 3] = i * 7
        api.run("geometry.edit_object_placement", f, product=w, matrix=m)
        api.run("spatial.assign_container", f, products=[w], relating_structure=st)
    f.write(str(out / "walls.ifc"))


def dxf():
    import ezdxf

    def drawing(name, units, valves=(), pipe=0):
        d = ezdxf.new("R2000")
        d.header["$INSUNITS"] = units
        m = d.modelspace()
        y = 0
        for mark, count in valves:
            b = d.blocks.get("VALVE") or d.blocks.new("VALVE")
            if not len(b):
                b.add_circle((0, 0), 50)
                b.add_attdef("MARK", (0, 0), dxfattribs={"height": 50})
            for _ in range(count):
                y += 500
                m.add_blockref("VALVE", (0, y)).add_auto_attribs({"MARK": mark})
        if pipe:
            d.layers.add("ТРУБА Т1")
            m.add_line((5000, 0), (5000 + pipe, 0), dxfattribs={"layer": "ТРУБА Т1"})
        d.saveas(out / name)

    drawing("valve10.dxf", 4, [("КЛОП-1", 10)])
    drawing("marks.dxf", 4, [("А500С", 4), ("К1.1", 3)])
    for n, u, k in (("mm", 4, 12000), ("cm", 5, 1200), ("m", 6, 12), ("none", 0, 12000)):
        drawing(f"pipe_{n}.dxf", u, [("КЛОП-1", 1)], k)


globals()[sys.argv[1]]()
