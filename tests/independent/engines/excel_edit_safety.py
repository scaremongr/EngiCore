"""Edits of random workbooks, checked with openpyxl and a separate reference for moved addresses.

    python excel_edit_safety.py <work dir> <tst_AuditExcel> [seed] [count]

Every workbook has shared and array formulas, a table, a chart, an image, notes, validations, conditional
formats, names, links, merged cells and, in half of the files, a macro part. After every edit:
the package opens, parts the edit has no reason to touch are byte-identical, formulas outside the edit mean
the same, and everything attached to cells has moved with them.
"""
import io, json, os, random, re, subprocess, sys, zipfile
import xml.etree.ElementTree as ET
from openpyxl import Workbook, load_workbook
from openpyxl.chart import BarChart, Reference
from openpyxl.comments import Comment
from openpyxl.drawing.image import Image
from openpyxl.formatting.rule import CellIsRule
from openpyxl.formula import Tokenizer
from openpyxl.styles import Font, PatternFill
from openpyxl.utils import get_column_letter, range_boundaries
from openpyxl.workbook.defined_name import DefinedName
from openpyxl.worksheet.datavalidation import DataValidation
from openpyxl.worksheet.formula import ArrayFormula
from openpyxl.worksheet.pagebreak import Break
from openpyxl.worksheet.table import Table

NS = "{http://schemas.openxmlformats.org/spreadsheetml/2006/main}"
R = random.Random()
PNG = bytes.fromhex("89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d49444154789c6360f8cfc0f01f0005000201a5f645400000000049454e44ae426082")


def make_book(path, macros):
    n = R.randint(5, 14)
    first, last = 4, 3 + n
    wb = Workbook()
    ws = wb.active
    ws.title = "Смета 1"
    ws["A1"] = "Ведомость объёмов"
    ws.merge_cells("A1:F1")
    ws.append([])
    for c, h in enumerate(["Поз.", "Наименование", "Кол-во", "Цена", "Сумма", "Доля", "Масса"], 1):
        ws.cell(3, c, h).font = Font(bold=True)
    for r in range(first, last + 1):
        ws.cell(r, 1, r - 3)
        ws.cell(r, 2, "Позиция %d" % (r - 3))
        ws.cell(r, 3, R.randint(1, 50))
        ws.cell(r, 4, round(R.uniform(1, 900), 2)).number_format = "#,##0.00"
        ws.cell(r, 5, "=C%d*D%d" % (r, r))
        ws.cell(r, 6, "=E%d/$E$%d" % (r, last + 2))
    if R.random() < 0.4:
        ws["G%d" % first] = ArrayFormula("G%d:G%d" % (first, last), "=C%d:C%d*2" % (first, last))
    ws.cell(last + 2, 2, "Итого")
    ws.cell(last + 2, 5, "=SUM(E%d:E%d)" % (first, last))
    ws.cell(last + 3, 5, "=ROUND(E%d*НДС,2)" % (last + 2))
    ws.cell(last + 4, 3, "=SUMIF(C%d:C%d,\">10\",E%d:E%d)" % (first, last, first, last))
    ws["C%d" % first].comment = Comment("проверить", "a")
    ws["D%d" % (last - 1)].comment = Comment("уточнить", "b")
    dv = DataValidation(type="whole", operator="between", formula1="0", formula2="1000")
    dv.add("C%d:C%d" % (first, last))
    ws.add_data_validation(dv)
    ws.conditional_formatting.add("E%d:E%d" % (first, last), CellIsRule(operator="greaterThan", formula=["$E$%d/4" % (last + 2)], fill=PatternFill("solid", bgColor="FFCC00")))
    ws["B%d" % (first + 1)].hyperlink = "https://example.com/"
    ws["H%d" % first].hyperlink = "#'Данные'!A5"
    ws["H%d" % first] = "к данным"
    ws["H2"] = ArrayFormula("H2", "=SUM(C%d:C%d*D%d:D%d)" % (first, last, first, last))
    ws.row_breaks.append(Break(id=R.randint(first, last + 1)))
    ws.print_area = "A1:G%d" % (last + 4)
    chart = BarChart()
    chart.add_data(Reference(ws, min_col=5, min_row=3, max_row=last), titles_from_data=True)
    chart.set_categories(Reference(ws, min_col=2, min_row=first, max_row=last))
    ws.add_chart(chart, "J3")
    ws.add_image(Image(io.BytesIO(PNG)), "J%d" % (last + 6))

    data = wb.create_sheet("Данные")
    data.append(["Марка", "Вес", "Кол", "Итог"])
    m = R.randint(4, 9)
    for r in range(2, m + 2):
        data.append(["М-%d" % r, R.randint(1, 9), R.randint(1, 9), None])
        data.cell(r, 4, "=B%d*C%d" % (r, r))
    data.add_table(Table(displayName="Марки", ref="A1:D%d" % (m + 1)))
    data["F1"] = "=SUM(Марки[Вес])"
    data["F2"] = "='Смета 1'!E%d" % (last + 2)

    links = wb.create_sheet("Свод")
    links["A1"] = "='Смета 1'!E%d+Данные!D3" % first
    links["A2"] = "=SUM('Смета 1'!E%d:E%d)" % (first, last)
    links["A3"] = "=VLOOKUP(\"М-3\",Данные!A2:D%d,2,FALSE)" % (m + 1)
    links["A4"] = "=SUM('Смета 1'!C:C)"
    links["A5"] = "текст \"E4\" и E4"
    links["A6"] = "=\"E4 \"&'Смета 1'!B%d" % last
    wb.create_sheet("Прочее")["A1"] = "не трогать"
    wb.defined_names["НДС"] = DefinedName("НДС", attr_text="0.2")
    wb.defined_names["Объёмы"] = DefinedName("Объёмы", attr_text="'Смета 1'!$C$%d:$C$%d" % (first, last))
    wb.save(path)
    finish(path, macros, first, last)
    return first, last, m + 1


def finish(path, macros, first, last):
    """Adds what openpyxl cannot write: shared formulas and a macro part."""
    src = zipfile.ZipFile(path)
    parts = [(i.filename, src.read(i)) for i in src.infolist()]
    src.close()
    out = zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED)
    for name, body in parts:
        if name == "xl/worksheets/sheet1.xml":
            t = body.decode()
            for r in range(first, last + 1):
                old = "<f>C%d*D%d</f>" % (r, r)
                assert old in t
                t = t.replace(old, '<f t="shared" ref="E%d:E%d" si="0">C%d*D%d</f>' % (first, last, r, r) if r == first else '<f t="shared" si="0"/>')
            body = t.encode()
        if macros and name == "[Content_Types].xml":
            t = body.decode().replace("spreadsheetml.sheet.main+xml", "MACRO").replace("application/vnd.openxmlformats-officedocument.MACRO", "application/vnd.ms-excel.sheet.macroEnabled.main+xml")
            body = t.replace("</Types>", '<Default Extension="bin" ContentType="application/vnd.ms-office.vbaProject"/></Types>').encode()
        if macros and name == "xl/_rels/workbook.xml.rels":
            body = body.replace(b"</Relationships>", b'<Relationship Id="rIdVba" Type="http://schemas.microsoft.com/office/2006/relationships/vbaProject" Target="vbaProject.bin"/></Relationships>')
        out.writestr(name, body)
    if macros:
        out.writestr("xl/vbaProject.bin", bytes(range(256)) * 9)
    out.close()


class Move:
    """Row change on one sheet: `count` rows inserted before `at` (count > 0) or deleted from `at` (count < 0)."""

    def __init__(self, sheet, at, count):
        self.sheet, self.at, self.count = sheet, at, count

    def row(self, r):
        if self.count >= 0:
            return r + self.count if r >= self.at else r
        if r < self.at:
            return r
        return None if r < self.at - self.count else r + self.count

    def span(self, a, b):
        if self.count >= 0:
            return self.row(a), self.row(b)
        end = self.at - self.count
        a = a if a < self.at else self.at if a < end else a + self.count
        b = b if b < self.at else self.at - 1 if b < end else b + self.count
        return (a, b) if a <= b else None


def move_reference(text, sheet, moves):
    """Address of a formula operand after the moves; the sheet prefix decides whether it applies."""
    prefix, _, body = text.rpartition("!")
    target = prefix.strip("'").replace("''", "'") if prefix else sheet
    m = re.fullmatch(r"(\$?[A-Z]{1,3})(\$?)(\d+)(?::(\$?[A-Z]{1,3})(\$?)(\d+))?", body)
    if not m:
        return text
    a, b = int(m.group(3)), int(m.group(6) or m.group(3))
    for mv in moves:
        if mv.sheet == target:
            got = mv.span(a, b)
            if got is None:
                return (prefix + "!" if prefix else "") + "#REF!"
            a, b = got
    out = m.group(1) + m.group(2) + str(a)
    if m.group(4):
        out += ":" + m.group(4) + m.group(5) + str(b)
    return (prefix + "!" if prefix else "") + out


def move_formula(formula, sheet, moves):
    t = Tokenizer(formula)
    return "=" + "".join(move_reference(i.value, sheet, moves) if i.type == "OPERAND" and i.subtype == "RANGE" else i.value for i in t.items)


def plain(v):
    """Formula text without differences that mean nothing: spaces, case, the sheet in front of #REF!."""
    return re.sub(r"('[^']*'|\w+)!#REF!", "#REF!", re.sub(r"\s", "", v)).upper() if isinstance(v, str) else v


def formula_text(v):
    return v.text if isinstance(v, ArrayFormula) else v


def random_edit(first, last, table_end):
    """Arguments of edit_excel_document, row moves, addresses that are written."""
    kind = R.choice(["cells", "cells", "insert", "delete", "data_insert", "replace"])
    args, moves, written = {}, [], {}
    main = "Смета 1"
    if kind == "cells":
        ops = []
        for _ in range(R.randint(1, 3)):
            r, what = R.randint(first, last), R.choice(["qty", "price", "name", "formula", "master"])
            if what == "qty":
                op = {"sheet": main, "cell": "C%d" % r, "value": R.choice([7, "15", 2.5])}
            elif what == "price":
                op = {"sheet": main, "cell": "D%d" % r, "value": round(R.uniform(1, 99), 2)}
            elif what == "name":
                op = {"sheet": main, "cell": "B%d" % r, "value": R.choice(["Труба <20> & \"фитинг\"", "0012", "Кабель"])}
            elif what == "formula":
                op = {"sheet": main, "cell": "I%d" % r, "formula": "=E%d+1" % r}
            else:
                op = {"sheet": main, "cell": "E%d" % first, "formula": "=C%d*D%d*2" % (first, first)}
            ops.append(op)
            written[main, op["cell"]] = op.get("formula", op.get("value"))
        args["edit_cells"] = ops
    elif kind == "insert":
        at, n = R.randint(first, last), R.randint(1, 3)
        args["insert_rows"] = [{"sheet": main, "before_row": at, "rows": [["н", "Новая %d" % i, 1, 2] for i in range(n)]}]
        moves = [Move(main, at, n)]
        for i in range(n):
            for c in "ABCD":
                written[main, c + str(at + i)] = None
    elif kind == "delete":
        at, n = R.randint(first, last - 2), R.randint(1, 2)
        args["delete_rows"] = [{"sheet": main, "start_row": at, "count": n}]
        moves = [Move(main, at, -n)]
    elif kind == "data_insert":
        at = R.randint(3, table_end)
        args["insert_rows"] = [{"sheet": "Данные", "before_row": at, "rows": [["М-н", 1, 1]]}]
        moves = [Move("Данные", at, 1)]
        for c in "ABC":
            written["Данные", c + str(at)] = None
    else:
        args["replacements"] = {"Позиция 2": "Кран", "текст": "ТЕКСТ"}
    return kind, args, moves, written


def parts_of(path):
    z = zipfile.ZipFile(path)
    names = z.namelist()
    assert len(names) == len(set(names)), "duplicate parts"
    assert z.testzip() is None
    return {n: z.read(n) for n in names}


def check_package(parts):
    types = parts["[Content_Types].xml"].decode()
    for name, body in parts.items():
        if name.endswith((".xml", ".rels", ".vml")):
            ET.fromstring(body)
        if name.endswith(".rels"):
            base = os.path.dirname(os.path.dirname(name))
            for rel in ET.fromstring(body):
                if rel.get("TargetMode") != "External":
                    t = rel.get("Target")
                    full = t[1:] if t.startswith("/") else os.path.normpath(os.path.join(base, t)).replace("\\", "/")
                    assert full in parts, "%s points to missing %s" % (name, full)
        if name.startswith("xl/worksheets/sheet"):
            order = [c.tag.replace(NS, "") for c in ET.fromstring(body)]
            schema = ["sheetPr", "dimension", "sheetViews", "sheetFormatPr", "cols", "sheetData", "autoFilter", "mergeCells", "conditionalFormatting",
                      "dataValidations", "hyperlinks", "printOptions", "pageMargins", "pageSetup", "headerFooter", "rowBreaks", "colBreaks", "drawing", "legacyDrawing", "tableParts", "extLst"]
            assert [schema.index(t) for t in order] == sorted(schema.index(t) for t in order), "order of elements in " + name
            rows = [int(r.get("r")) for r in ET.fromstring(body).iter(NS + "row")]
            assert rows == sorted(set(rows)), "rows out of order in " + name
            for r in ET.fromstring(body).iter(NS + "row"):
                cols = [range_boundaries(c.get("r"))[0] for c in r]
                assert cols == sorted(set(cols)), "cells out of order in " + name
                assert all(range_boundaries(c.get("r"))[1] == int(r.get("r")) for c in r)
    for m in re.findall(r'PartName="/([^"]+)"', types):
        assert m in parts, "content type for missing " + m


def check(src, dst, kind, args, moves, written):
    before, after = parts_of(src), parts_of(dst)
    check_package(after)
    old, new = load_workbook(src, keep_vba=True), load_workbook(dst, keep_vba=True)
    assert old.sheetnames == new.sheetnames
    moved = {m.sheet for m in moves}

    # 1. Parts that this edit has no reason to touch.
    free = {"xl/workbook.xml", "xl/calcChain.xml", "[Content_Types].xml", "xl/_rels/workbook.xml.rels", "xl/worksheets/sheet1.xml", "xl/worksheets/sheet2.xml", "xl/worksheets/sheet3.xml"}
    if kind == "replace":
        free.add("xl/sharedStrings.xml")
    if moves:
        free |= {n for n in before if n.startswith(("xl/charts/", "xl/drawings/", "xl/comments", "xl/tables/"))}
    for n in before:
        if n not in free:
            assert after.get(n) == before[n], "untouched part changed: " + n
    assert not set(after) - set(before), "new parts: %s" % (set(after) - set(before))

    # 2. Cells and formulas.
    def move_all(sheet, r):
        for m in moves:
            if m.sheet == sheet and r is not None:
                r = m.row(r)
        return r
    for ws in old:
        nws = new[ws.title]
        for row in ws.iter_rows():
            for c in row:
                r = move_all(ws.title, c.row)
                if r is None or c.value is None:
                    continue
                addr = c.column_letter + str(r)
                got, want = formula_text(nws[addr].value), formula_text(c.value)
                if (ws.title, addr) in written:
                    w = written[ws.title, addr]
                    if w is not None:
                        assert plain(got) == plain(w) or str(got) == str(w), "%s!%s: %r written, %r found" % (ws.title, addr, w, got)
                    continue
                if isinstance(want, str) and want.startswith("="):
                    want = move_formula(want, ws.title, moves)
                    assert plain(got) == plain(want), "%s!%s: formula %r, expected %r" % (ws.title, addr, got, want)
                else:
                    for a, b in args.get("replacements", {}).items():
                        want = want.replace(a, b) if isinstance(want, str) else want
                    assert got == want, "%s!%s: %r, expected %r" % (ws.title, addr, got, want)
                assert list(nws[addr]._style) == list(c._style), "style of %s!%s" % (ws.title, addr)

    # 3. Everything attached to cells.
    def move_area(sheet, area):
        c1, r1, c2, r2 = range_boundaries(area)
        for m in moves:
            if m.sheet == sheet and r1 is not None:
                got = m.span(r1, r2)
                if got is None:
                    return None
                r1, r2 = got
        return "%s%d:%s%d" % (get_column_letter(c1), r1, get_column_letter(c2), r2)
    norm = lambda a: a if ":" in a else a + ":" + a
    for ws in old:
        nws, t = new[ws.title], ws.title
        notes = {c.column_letter + str(move_all(t, c.row)): c.comment.text for row in ws.iter_rows() for c in row if c.comment and move_all(t, c.row)}
        found = {c.coordinate: c.comment.text for row in nws.iter_rows() for c in row if c.comment}
        assert notes == found, "notes %s, expected %s" % (found, notes)
        links = {h.ref: h.target or h.location for h in nws._hyperlinks}
        for h in ws._hyperlinks:
            a = move_area(t, norm(h.ref))
            if a:
                want = h.target or h.location
                if h.location:
                    want = move_reference(h.location.lstrip("#"), t, moves)
                assert links.get(a.split(":")[0], "").lstrip("#") == want, "link at %s: %s, expected %s" % (a, links, want)
        assert {str(m) for m in nws.merged_cells.ranges} == {move_area(t, str(m)) for m in ws.merged_cells.ranges}
        dv = lambda s: sorted(str(a) for d in s.data_validations.dataValidation for a in d.sqref.ranges)
        assert sorted(map(norm, dv(nws))) == sorted(move_area(t, norm(a)) for a in dv(ws)), "validation %s" % dv(nws)
        cf = lambda s: sorted((str(k.sqref), r.formula[0]) for k in s.conditional_formatting for r in k.rules)
        assert [(norm(a), "=" + f) for a, f in cf(nws)] == [(move_area(t, norm(a)), move_formula("=" + f, t, moves)) for a, f in cf(ws)], "conditional format %s" % cf(nws)
        breaks = lambda s: [b.id for b in s.row_breaks.brk]
        want = [move_all(t, b + 1) for b in breaks(ws)]
        assert breaks(nws) == [w - 1 for w in want if w] or None in want, "page breaks %s" % breaks(nws)
        assert dict(nws.tables.items()) == {n: move_area(t, ref) for n, ref in ws.tables.items()}, "table"
        assert nws.print_area == (move_area(t, ws.print_area.split("!")[-1].replace("$", "")) and
                                  "'%s'!%s" % (t, re.sub(r"([A-Z]+)(\d+)", r"$\1$\2", move_area(t, ws.print_area.split("!")[-1].replace("$", "")))) if ws.print_area else ws.print_area), "print area %s" % nws.print_area
    for n, d in old.defined_names.items():
        assert plain(new.defined_names[n].attr_text) == plain(move_formula("=" + d.attr_text, "", moves)[1:]), "name " + n
    refs = lambda p: [e.text for n in sorted(p) if n.startswith("xl/charts/chart") for e in ET.fromstring(p[n]).iter("{http://schemas.openxmlformats.org/drawingml/2006/chart}f")]
    assert [plain(x) for x in refs(after)] == [plain(move_reference(x, "", moves)) for x in refs(before)], "chart %s" % refs(after)


def main():
    work, binary = sys.argv[1], sys.argv[2]
    seed, count = int(sys.argv[3]) if len(sys.argv) > 3 else 1, int(sys.argv[4]) if len(sys.argv) > 4 else 60
    R.seed(seed)
    os.makedirs(work, exist_ok=True)
    jobs, plan = [], []
    for i in range(count):
        ext = ".xlsm" if i % 2 else ".xlsx"
        src, dst = os.path.join(work, "in%d%s" % (i, ext)), os.path.join(work, "out%d%s" % (i, ext))
        size = make_book(src, i % 2 == 1)
        if os.path.exists(dst):
            os.remove(dst)
        kind, args, moves, written = random_edit(*size)
        jobs.append({"tool": "edit", "args": dict(args, file_path=src, output_path=dst)})
        jobs.append({"tool": "evaluate", "args": {"file_path": dst}})
        plan.append((src, dst, kind, args, moves, written))
    listing = os.path.join(work, "jobs.json")
    json.dump(jobs, open(listing, "w"))
    subprocess.run([binary, "ok_jobsOfExternalScript"], env=dict(os.environ, AICORE_EXCEL_JOBS=listing, QT_QPA_PLATFORM="offscreen"), stdout=subprocess.DEVNULL, check=True)
    results = json.load(open(listing + ".out", encoding="utf-8"))
    bad = refused = 0
    for i, (src, dst, kind, args, moves, written) in enumerate(plan):
        res, ev = results[2 * i], results[2 * i + 1]
        try:
            if not res.get("ok"):
                refused += 1
                assert not os.path.exists(dst), "refused, but a file was written"
                print("refused", i, kind, json.dumps(args, ensure_ascii=False)[:160], "->", res.get("error"))
                continue
            check(src, dst, kind, args, moves, written)
            assert ev.get("ok") and not ev.get("stale_cache_addresses"), "old values left: %s" % str(ev)[:300]
        except Exception as e:
            bad += 1
            print("FAIL", i, kind, json.dumps(args, ensure_ascii=False)[:200], "\n    ", type(e).__name__, str(e)[:400])
    print("edits %d, refused %d, failed %d" % (count, refused, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
