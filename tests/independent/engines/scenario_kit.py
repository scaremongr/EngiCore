"""Input files and result checks for tst_AuditScenario.cpp, made with third-party software only.

    python scenario_kit.py make <dir>             writes the input files (skips a format whose library is missing)
    python scenario_kit.py check <task> <dir>     prints "OK" or the first difference, exit code 0 or 1
Libraries: ezdxf, openpyxl, python-docx, ifcopenshell, PyMuPDF, pypdf.
"""
import json
import math
import sys
from pathlib import Path


def make(out):
    out.mkdir(parents=True, exist_ok=True)
    try:
        import ezdxf
        doc = ezdxf.new("R2010")
        doc.header["$INSUNITS"] = 4
        msp = doc.modelspace()
        for layer in ("EQUIP", "WALLS"):
            doc.layers.add(layer)
        for name, count, y in (("LUM-36", 7, 0), ("SOCKET-16A", 4, 1000), ("SWITCH-1G", 3, 2000)):
            block = doc.blocks.new(name)
            block.add_circle((0, 0), 100)
            for i in range(count):
                msp.add_blockref(name, (i * 700, y), dxfattribs={"layer": "EQUIP"})
        msp.add_lwpolyline([(-500, -500), (6000, -500), (6000, 3500), (-500, 3500)], close=True, dxfattribs={"layer": "WALLS"})
        doc.saveas(out / "plan.dxf")
    except ImportError:
        pass
    try:
        import docx
        import fitz
        import ifcopenshell
        import ifcopenshell.guid
        import openpyxl
    except ImportError:
        return

    d = docx.Document()
    d.add_heading("Пояснительная записка", 1)
    d.add_paragraph("Расчётная мощность щита ЩР-1 составляет 42,5 кВт. Категория надёжности II.")
    d.add_paragraph("Кабель выбран по расчётной мощности 42,5 кВт с запасом.")
    d.save(out / "note.docx")
    wb = openpyxl.Workbook()
    ws = wb.active
    ws.title = "Нагрузки"
    for row in (["Щит", "Описание", "Мощность, кВт"], ["ЩР-1", "Силовой щит", 42.5], ["ЩО-1", "Освещение", 8], ["Итого", "", "=SUM(C2:C3)"]):
        ws.append(row)
    wb.save(out / "loads.xlsx")

    d = docx.Document()
    d.add_paragraph("Замечания экспертизы по объекту «Школа на 550 мест»")
    t = d.add_table(rows=1, cols=3)
    for i, h in enumerate(("№", "Раздел", "Замечание")):
        t.rows[0].cells[i].text = h
    for row in (("1", "ЭОМ", "Не указана марка кабеля групповых линий освещения."),
                ("2", "АР", "Отсутствует экспликация помещений первого этажа."),
                ("3", "ОВ", "Не приведён расчёт воздухообмена спортивного зала.")):
        cells = t.add_row().cells
        for i, v in enumerate(row):
            cells[i].text = v
    d.save(out / "remarks.docx")

    f = ifcopenshell.file(schema="IFC4")
    unit = f.create_entity("IfcUnitAssignment", Units=[f.create_entity("IfcSIUnit", UnitType="LENGTHUNIT", Name="METRE")])
    ctx = f.create_entity("IfcGeometricRepresentationContext", ContextType="Model", CoordinateSpaceDimension=3, Precision=1e-5,
                          WorldCoordinateSystem=f.create_entity("IfcAxis2Placement3D", Location=f.create_entity("IfcCartesianPoint", (0., 0., 0.))))
    guid = ifcopenshell.guid.new
    project = f.create_entity("IfcProject", guid(), Name="School", UnitsInContext=unit, RepresentationContexts=[ctx])
    site = f.create_entity("IfcSite", guid(), Name="Site")
    building = f.create_entity("IfcBuilding", guid(), Name="B1")
    storey = f.create_entity("IfcBuildingStorey", guid(), Name="1 этаж", Elevation=0.)
    for a, b in ((project, site), (site, building), (building, storey)):
        f.create_entity("IfcRelAggregates", guid(), RelatingObject=a, RelatedObjects=[b])
    items = [f.create_entity(cls, guid(), Name=f"{cls[3:]}-{i + 1}")
             for cls, count in (("IfcWall", 5), ("IfcDoor", 3), ("IfcWindow", 2)) for i in range(count)]
    f.create_entity("IfcRelContainedInSpatialStructure", guid(), RelatedElements=items, RelatingStructure=storey)
    f.write(str(out / "model.ifc"))

    for name, pages in (("vol1", 2), ("vol2", 1), ("vol3", 3)):
        p = fitz.open()
        for i in range(pages):
            p.new_page(width=595, height=842).insert_text((72, 100), f"{name.upper()} PAGE {i + 1}", fontsize=20)
        p.save(out / f"{name}.pdf")

    # About 60 000 characters: several times a window of 8192 tokens.
    d = docx.Document()
    for i in range(400):
        d.add_paragraph(f"Пункт {i + 1}. Требование к монтажу узла {i + 1}: зазор не менее {10 + i % 7} мм, крепёж класса 8.8, "
                        "контроль визуальный и измерительный с записью в журнал работ.")
    d.save(out / "long.docx")


def need(cond, text):
    if not cond:
        raise SystemExit(text)


def cells(path):
    import openpyxl
    wb = openpyxl.load_workbook(path)
    return [[c.value for c in r] for ws in wb.worksheets for r in ws.iter_rows()]


def doc_text(path):
    import docx
    d = docx.Document(path)
    parts = [p.text for p in d.paragraphs]
    for t in d.tables:
        parts += [c.text for r in t.rows for c in r.cells]
    return "\n".join(parts)


def number_after(rows, key):
    for r in rows:
        if any(key == str(v).strip() for v in r if v is not None):
            nums = [float(v) for v in r if isinstance(v, (int, float))]
            if nums:
                return nums[-1]
    return None


def check(task, d):
    if task in ("bom", "ifc"):
        rows = cells(d / ("bom.xlsx" if task == "bom" else "ifc.xlsx"))
        want = {"LUM-36": 7, "SOCKET-16A": 4, "SWITCH-1G": 3} if task == "bom" else {"IfcWall": 5, "IfcDoor": 3, "IfcWindow": 2}
        for k, v in want.items():
            need(number_after(rows, k) == v, f"{k}: {number_after(rows, k)} instead of {v}")
    elif task == "fix":
        text = doc_text(d / "note_v2.docx")
        need(text.count("45,0 кВт") == 2 and "42,5" not in text, "note_v2.docx: " + text)
        rows = cells(d / "loads_v2.xlsx")
        need(rows[1][2] == 45 and rows[2][2] == 8 and rows[3][2] == "=SUM(C2:C3)", f"loads_v2.xlsx: {rows}")
        need(doc_text(d / "note.docx").count("42,5") == 2 and cells(d / "loads.xlsx")[1][2] == 42.5, "the originals changed")
    elif task == "remarks":
        text = doc_text(d / "answers.docx")
        for s in ("марка кабеля", "экспликация помещений", "воздухообмена", "ВВГнг(А)-LS"):
            need(s in text, "no text: " + s)
    elif task == "cable":
        # I = P / (sqrt(3) U cos) for 45 kW, 380 V, 0.85
        amp = 45000 / (math.sqrt(3) * 380 * 0.85)
        need(f"{amp:.1f}".replace(".", ",") in doc_text(d / "cable.docx"), f"no current {amp:.1f} A in cable.docx")
    elif task == "plan":
        import ezdxf
        from ezdxf import bbox
        doc = ezdxf.readfile(d / "house.dxf")
        need(len(doc.modelspace()) >= 4, "the drawing is nearly empty")
        size = bbox.extents(doc.modelspace(), fast=True).size
        need(size.x >= 6000 and size.y >= 4000, f"size {size}")
    elif task == "pdf":
        from pypdf import PdfReader
        text = [p.extract_text() for p in PdfReader(d / "album.pdf").pages]
        found = [t for t in text if "PAGE" in t]
        order = ["VOL1 PAGE 1", "VOL1 PAGE 2", "VOL2 PAGE 1", "VOL3 PAGE 1", "VOL3 PAGE 2", "VOL3 PAGE 3"]
        need(len(found) == 6 and all(a in b for a, b in zip(order, found)), f"pages: {found}")
    elif task == "twin":
        twin = json.loads((d / "house/00_Brief/project_twin.json").read_text(encoding="utf-8"))
        need(twin["parameters"]["partition_thickness_mm"]["value"] == 150, "the change is not in the model")
        need((d / "house/01_AR/AR_01_Plan_1F.dwg").read_bytes()[:4] == b"AC10", "no plan")
    elif task == "summary":
        text = (d / "summary.md").read_text(encoding="utf-8")
        need("long.docx" in text and 'C:\\Проект\\"узел"' in text, "summary.md: " + text[:200])
    else:
        raise SystemExit("unknown task " + task)


if __name__ == "__main__":
    if sys.argv[1] == "make":
        make(Path(sys.argv[2]))
    else:
        try:
            check(sys.argv[2], Path(sys.argv[3]))
        except (OSError, KeyError, IndexError) as e:
            raise SystemExit(f"{type(e).__name__}: {e}")
        print("OK")
