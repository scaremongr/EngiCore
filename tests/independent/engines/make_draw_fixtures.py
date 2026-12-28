"""Synthetic drawings for tst_AuditDraw.cpp, written by ezdxf (not by EngiCore).

    python make_draw_fixtures.py <repo>/tests/fixtures/drawing
"""
import sys
from pathlib import Path

import ezdxf

out = Path(sys.argv[1])


def new(units):
    doc = ezdxf.new("R2000")
    doc.header["$INSUNITS"] = units
    return doc, doc.modelspace()


# edit.dxf: one object of each kind, for editing operations
doc, msp = new(4)
for name in ("A", "HATCH", "OCS", "DIM", "MIX", "LOCKED", "FROZEN", "ROUND"):
    doc.layers.add(name)
doc.layers.get("LOCKED").lock()
doc.layers.get("FROZEN").freeze()
msp.add_line((0, 0), (100, 0), dxfattribs={"layer": "A"})
hatch = msp.add_hatch(dxfattribs={"layer": "HATCH"})
hatch.set_pattern_fill("ANSI31", scale=1)
edge = hatch.paths.add_edge_path()
edge.add_arc((800, 0), 20, 0, 180)
edge.add_line((780, 0), (820, 0))
# OCS centre (-1200, 0) with the normal (0, 0, -1) is the world point (1200, 0)
msp.add_circle((-1200, 0), 10, dxfattribs={"layer": "OCS", "extrusion": (0, 0, -1)})
msp.add_circle((400, 0), 10, dxfattribs={"layer": "ROUND"})
msp.add_linear_dim((0, -20), (0, 0), (100, 0), dimstyle="Standard", dxfattribs={"layer": "DIM"}).render()
msp.add_line((0, 200), (50, 200), dxfattribs={"layer": "MIX"})
msp.add_lwpolyline([(0, 210), (50, 210)], dxfattribs={"layer": "MIX"})
msp.add_line((0, 300), (50, 300), dxfattribs={"layer": "LOCKED"})
msp.add_line((0, 310), (50, 310), dxfattribs={"layer": "FROZEN"})
block = doc.blocks.new("TAGGED")
block.add_circle((0, 0), 5)
block.add_attdef("MARK", (0, 8), "X", height=2.5)
msp.add_blockref("TAGGED", (600, 0), dxfattribs={"layer": "A"}).add_auto_attribs({"MARK": "K-17"})
doc.layouts.get("Layout1").add_line((10, 10), (50, 10), dxfattribs={"layer": "A"})
doc.saveas(out / "edit.dxf")

# takeoff.dxf: lengths, areas and counts known by hand, millimetres
doc, msp = new(4)
for name in ("PIPE", "CABLE", "OVERLAP", "FROZEN", "INBLOCK"):
    doc.layers.add(name)
doc.layers.get("FROZEN").freeze()
msp.add_line((0, 0, 0), (5000, 0, 0), dxfattribs={"layer": "PIPE"})
msp.add_line((0, 0, 0), (0, 0, 3000), dxfattribs={"layer": "PIPE"})
msp.add_line((0, 0), (7000, 0), dxfattribs={"layer": "CABLE"})
msp.add_line((0, 0), (9000, 0), dxfattribs={"layer": "FROZEN"})
for x in (0, 500):
    hatch = msp.add_hatch(dxfattribs={"layer": "OVERLAP"})
    hatch.paths.add_polyline_path([(x, 0), (x + 1000, 0), (x + 1000, 1000), (x, 1000)])
unit = doc.blocks.new("UNIT")
unit.add_line((0, 0), (1000, 0), dxfattribs={"layer": "INBLOCK"})
nest = doc.blocks.new("NEST")
nest.add_blockref("UNIT", (0, 0))
nest.add_blockref("UNIT", (2000, 0), dxfattribs={"xscale": 2, "yscale": 2})
msp.add_blockref("UNIT", (0, 0))
msp.add_blockref("UNIT", (0, 0), dxfattribs={"xscale": -1})
msp.add_blockref("NEST", (0, 0))
doc.saveas(out / "takeoff.dxf")

# template.dxf: metres, its own line type scale, two texts placed on top of each other by its author
doc, msp = new(6)
doc.header["$LTSCALE"] = 0.5
doc.layers.add("USER")
msp.add_line((0, 0), (10, 0), dxfattribs={"layer": "USER"})
msp.add_text("AAAA", height=0.25, dxfattribs={"insert": (1, 1), "layer": "USER"})
msp.add_text("BBBB", height=0.25, dxfattribs={"insert": (1.1, 1.05), "layer": "USER"})
doc.saveas(out / "template.dxf")

# panel.dxf: one 25 m cable line from a panel to one consumer
doc, msp = new(4)
doc.layers.add("CABLE")
msp.add_lwpolyline([(0, 0), (25000, 0)], dxfattribs={"layer": "CABLE"})
doc.saveas(out / "panel.dxf")
