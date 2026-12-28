using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using CSMath;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Built-in parametric GOST / SPDS symbol block library (УГО ГОСТ 21.201, 21.614, 2.755, 2.780, 2.782).
    /// All symbols are defined in normalized millimeter units (typically 8..12 mm nominal size on paper,
    /// or 1.0 unit span for doors/windows) around base point (0,0) on layer "0" with ByBlock/ByLayer traits,
    /// and support attributed tags (TAG, NUM, NAME, AREA, AXIS, LEVEL, REV).
    /// </summary>
    internal static class GostSymbols
    {
        public static BlockRecord EnsureProfileSymbolBlock(
            CadDocument doc,
            string roleOrSymbolName,
            Core.DrawingStandardProfile profile = null)
        {
            if (doc == null || string.IsNullOrWhiteSpace(roleOrSymbolName))
                return null;

            string key = NormalizeKey(roleOrSymbolName);
            if (key.StartsWith("ISO_", StringComparison.OrdinalIgnoreCase) ||
                key.StartsWith("ASME_", StringComparison.OrdinalIgnoreCase))
            {
                return EnsureSymbolBlock(doc, key);
            }

            string fam = (profile?.StandardFamily ?? "RU_GOST").Trim().ToUpperInvariant();
            bool isAsme = fam == "ASME_Y14";
            bool isIsoOrUniv = fam == "ISO_5457" || fam == "UNIVERSAL";

            string mapped = key;
            if (isAsme)
            {
                switch (key)
                {
                    case "SPDS_LEVEL_MARK": case "LEVEL_MARK": mapped = "ASME_LEVEL_MARK"; break;
                    case "SPDS_AXIS_BUBBLE": case "AXIS_BUBBLE": mapped = "ASME_AXIS_BUBBLE"; break;
                    case "SPDS_NORTH_ARROW": case "NORTH_ARROW": mapped = "ASME_NORTH_ARROW"; break;
                    case "SPDS_SECTION_HEAD": case "SECTION_HEAD": mapped = "ASME_SECTION_HEAD"; break;
                    case "SPDS_REV_TRIANGLE": case "REV_TAG": mapped = "ASME_REV_TAG"; break;
                    case "SPDS_ROOM_TAG": case "ROOM_TAG": mapped = "ASME_ROOM_TAG"; break;
                }
            }
            else if (isIsoOrUniv)
            {
                switch (key)
                {
                    case "SPDS_LEVEL_MARK": case "LEVEL_MARK": mapped = "ISO_LEVEL_MARK"; break;
                    case "SPDS_AXIS_BUBBLE": case "AXIS_BUBBLE": mapped = "ISO_AXIS_BUBBLE"; break;
                    case "SPDS_NORTH_ARROW": case "NORTH_ARROW": mapped = "ISO_NORTH_ARROW"; break;
                    case "SPDS_SECTION_HEAD": case "SECTION_HEAD": mapped = "ISO_SECTION_HEAD"; break;
                    case "SPDS_REV_TRIANGLE": case "REV_TAG": mapped = "ISO_REV_TAG"; break;
                    case "SPDS_ROOM_TAG": case "ROOM_TAG": mapped = "ISO_ROOM_TAG"; break;
                }
            }
            else
            {
                switch (key)
                {
                    case "LEVEL_MARK": mapped = "SPDS_LEVEL_MARK"; break;
                    case "AXIS_BUBBLE": mapped = "SPDS_AXIS_BUBBLE"; break;
                    case "NORTH_ARROW": mapped = "SPDS_NORTH_ARROW"; break;
                    case "SECTION_HEAD": mapped = "SPDS_SECTION_HEAD"; break;
                    case "REV_TAG": mapped = "SPDS_REV_TRIANGLE"; break;
                    case "ROOM_TAG": mapped = "SPDS_ROOM_TAG"; break;
                }
            }

            return EnsureSymbolBlock(doc, mapped);
        }

        internal const string UnknownPrefix = "UNKNOWN_UGO_";

        /// <summary>Symbols of the library are drawn in mm of paper and are inserted at the scale of the drawing.</summary>
        internal static bool IsSymbolName(string name)
        {
            string key = NormalizeKey(name ?? "");
            if (key.StartsWith(UnknownPrefix, StringComparison.OrdinalIgnoreCase)) return true;
            if (key.Length == 0 || !key.Equals(name, StringComparison.OrdinalIgnoreCase)) return false;
            return KnownSymbols.GetOrAdd(key, k => EnsureSymbolBlock(new CadDocument(), k) != null);
        }

        private static readonly System.Collections.Concurrent.ConcurrentDictionary<string, bool> KnownSymbols =
            new System.Collections.Concurrent.ConcurrentDictionary<string, bool>(StringComparer.OrdinalIgnoreCase);

        public static BlockRecord EnsureSymbolBlock(CadDocument doc, string symbolName)
        {
            if (doc == null || string.IsNullOrWhiteSpace(symbolName))
                return null;

            string key = NormalizeKey(symbolName);
            var existing = doc.BlockRecords.FirstOrDefault(b => b.Name.Equals(key, StringComparison.OrdinalIgnoreCase));
            if (existing != null)
                return existing;

            var layer0 = doc.Layers["0"];
            var textStyle = Core.GostStandards.EnsureGostTextStyle(doc);
            BlockRecord blk;

            switch (key)
            {
                // ==================== SPDS / ARCHITECTURE ====================
                case "SPDS_AXIS_BUBBLE":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 5.0, Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("AXIS", "1", new XYZ(0, 0, 0), 4.5, textStyle, layer0, center: true));
                    break;

                case "SPDS_LEVEL_MARK":
                    blk = new BlockRecord(key);
                    // Arrow V at (0,0), vertical stem + horizontal shelf per GOST R 21.101
                    blk.Entities.Add(MakePoly(new[] { new XY(-2.5, 2.5), new XY(0, 0), new XY(2.5, 2.5) }, false, layer0, width: 0.35));
                    blk.Entities.Add(MakePoly(new[] { new XY(0, 0), new XY(0, 6.0), new XY(14.0, 6.0) }, false, layer0));
                    blk.Entities.Add(new Line(new XYZ(-4.0, 0, 0), new XYZ(4.0, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("LEVEL", "+0,000", new XYZ(1.5, 6.8, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "SPDS_ROOM_TAG":
                    blk = new BlockRecord(key);
                    // GOST R 21.101 / SPDS room marker: circle R=4.2 for room number + name + underlined net area (box = fire category!)
                    blk.Entities.Add(new Circle { Center = new XYZ(0, 3.5, 0), Radius = 4.2, Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("NUM", "101", new XYZ(0, 3.5, 0), 3.0, textStyle, layer0, center: true));
                    blk.Entities.Add(MakeAttrDef("NAME", "", new XYZ(0, -3.5, 0), 2.5, textStyle, layer0, center: true));
                    blk.Entities.Add(new Line(new XYZ(-5.8, -9.2, 0), new XYZ(5.8, -9.2, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("AREA", "0,0", new XYZ(0, -7.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "SPDS_REV_TRIANGLE":
                    blk = new BlockRecord(key);
                    // Equilateral triangle side 7 mm with tip pointing down or upright around (0,0)
                    blk.Entities.Add(MakePoly(new[]
                    {
                        new XY(0, 4.2),
                        new XY(-3.6, -2.1),
                        new XY(3.6, -2.1)
                    }, true, layer0));
                    blk.Entities.Add(MakeAttrDef("REV", "1", new XYZ(0, -0.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "AR_DOOR_SINGLE":
                    // Normalized 1.0 unit opening along +X from (0,0) to (1,0), leaf swinging +Y
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(0, 1.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Arc
                    {
                        Center = XYZ.Zero,
                        Radius = 1.0,
                        StartAngle = 0.0,
                        EndAngle = Math.PI * 0.5,
                        Layer = layer0
                    });
                    break;

                case "AR_DOOR_DOUBLE":
                    // Normalized 1.0 unit double door opening from (0,0) to (1,0)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(0, 0.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(1.0, 0, 0), new XYZ(1.0, 0.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Arc { Center = XYZ.Zero, Radius = 0.5, StartAngle = 0.0, EndAngle = Math.PI * 0.5, Layer = layer0 });
                    blk.Entities.Add(new Arc { Center = new XYZ(1.0, 0, 0), Radius = 0.5, StartAngle = Math.PI * 0.5, EndAngle = Math.PI, Layer = layer0 });
                    break;

                case "AR_WINDOW":
                    // Normalized 1.0 x 1.0 unit window frame (XScale = opening width, YScale = wall thickness)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(0, -0.5, 1.0, 1.0, layer0));
                    blk.Entities.Add(new Line(new XYZ(0, -0.12, 0), new XYZ(1.0, -0.12, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, 0.12, 0), new XYZ(1.0, 0.12, 0)) { Layer = layer0 });
                    break;

                // ==================== ELECTRICAL (EOM / SS) ====================
                case "EOM_PANEL":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-6.0, -3.5, 12.0, 7.0, layer0));
                    blk.Entities.Add(new Line(new XYZ(-6.0, -3.5, 0), new XYZ(6.0, 3.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(-6.0, -3.5), new XY(6.0, -3.5), new XY(6.0, 3.5), layer0));
                    // Place TAG below the panel rectangle so top incoming vertical feeder wires NEVER cross over the tag!
                    blk.Entities.Add(MakeAttrDef("TAG", "ЩР1", new XYZ(0, -5.8, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "EOM_BREAKER":
                    // GOST 2.755 circuit breaker QF (vertical orientation, height 12 mm: terminals at Y=+6 and Y=-6)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 6.0, 0), new XYZ(0, 3.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -3.0, 0), new XYZ(0, -6.0, 0)) { Layer = layer0 });
                    // Moving contact blade + breaker X-cross at top contact
                    blk.Entities.Add(new Line(new XYZ(0, -3.0, 0), new XYZ(-2.8, 2.8, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-1.0, 2.2, 0), new XYZ(1.0, 3.8, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-1.0, 3.8, 0), new XYZ(1.0, 2.2, 0)) { Layer = layer0 });
                    // Thermal/magnetic release box on blade
                    blk.Entities.Add(MakeRect(-2.6, -0.8, 1.6, 2.2, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "QF1", new XYZ(3.2, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_TRANSFORMER":
                    // GOST 2.723 two overlapping winding circles (terminals at Y=+7 and Y=-7)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = new XYZ(0, 2.2, 0), Radius = 3.5, Layer = layer0 });
                    blk.Entities.Add(new Circle { Center = new XYZ(0, -2.2, 0), Radius = 3.5, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, 5.7, 0), new XYZ(0, 7.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -5.7, 0), new XYZ(0, -7.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "T1", new XYZ(5.0, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_SOCKET":
                    // GOST 21.614 wall power socket
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(-3.0, 0, 0), new XYZ(3.0, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Arc { Center = new XYZ(0, 0, 0), Radius = 2.5, StartAngle = 0, EndAngle = Math.PI, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, 2.5, 0), new XYZ(0, 4.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "", new XYZ(3.5, 2.0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_SWITCH":
                    // GOST 21.614 single-pole light switch
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 1.6, Layer = layer0 });
                    blk.Entities.Add(MakePoly(new[] { new XY(1.1, 1.1), new XY(3.8, 3.8), new XY(2.6, 4.8) }, false, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "", new XYZ(4.2, 1.0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_LUMINAIRE":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 3.2, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-2.26, -2.26, 0), new XYZ(2.26, 2.26, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-2.26, 2.26, 0), new XYZ(2.26, -2.26, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "", new XYZ(4.0, 1.5, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_MOTOR":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 4.5, Layer = layer0 });
                    blk.Entities.Add(new TextEntity("M")
                    {
                        InsertPoint = new XYZ(0, 0, 0),
                        AlignmentPoint = new XYZ(0, 0, 0),
                        Height = 3.5,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle,
                        Style = textStyle,
                        Layer = layer0
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", "M1", new XYZ(5.5, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_GROUND":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(0, -3.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-3.5, -3.0, 0), new XYZ(3.5, -3.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-2.2, -4.4, 0), new XYZ(2.2, -4.4, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-1.0, -5.8, 0), new XYZ(1.0, -5.8, 0)) { Layer = layer0 });
                    break;

                // ==================== HVAC & PLUMBING (OV / VK / TM) ====================
                case "OV_VALVE":
                    // GOST 2.785 shut-off valve bow-tie (-4..+4 along X)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[]
                    {
                        new XY(-3.5, -2.2), new XY(-3.5, 2.2),
                        new XY(3.5, -2.2), new XY(3.5, 2.2)
                    }, true, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "", new XYZ(0, 3.5, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "OV_CHECK_VALVE":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[]
                    {
                        new XY(-3.5, -2.2), new XY(-3.5, 2.2),
                        new XY(3.5, -2.2), new XY(3.5, 2.2)
                    }, true, layer0));
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 0), new XY(3.5, -2.2), new XY(3.5, 2.2), layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "", new XYZ(0, 3.5, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "OV_PUMP":
                    // GOST 2.782 pump: circle R=4.5 with inscribed directional triangle pointing +X
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 4.5, Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(-2.6, 3.6), new XY(-2.6, -3.6), new XY(4.5, 0), layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "Н1", new XYZ(0, 6.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "OV_FILTER":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[]
                    {
                        new XY(-3.5, 0), new XY(0, 3.0), new XY(3.5, 0), new XY(0, -3.0)
                    }, true, layer0));
                    blk.Entities.Add(new Line(new XYZ(0, -3.0, 0), new XYZ(0, 3.0, 0))
                    {
                        Layer = layer0,
                        LineType = Core.GostStandards.ResolveLineType(doc, "DASHED")
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", "", new XYZ(0, 4.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "OV_FAN":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 4.5, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-3.2, 3.2, 0), new XYZ(4.5, 1.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-3.2, -3.2, 0), new XYZ(4.5, -1.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "В1", new XYZ(0, 6.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "OV_RADIATOR":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-6.0, -1.8, 12.0, 3.6, layer0));
                    for (double sx = -4.0; sx <= 4.01; sx += 2.0)
                        blk.Entities.Add(new Line(new XYZ(sx, -1.8, 0), new XYZ(sx, 1.8, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "", new XYZ(0, 3.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "OV_DIFFUSER":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-3.0, -3.0, 6.0, 6.0, layer0));
                    blk.Entities.Add(new Line(new XYZ(-3.0, -3.0, 0), new XYZ(3.0, 3.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-3.0, 3.0, 0), new XYZ(3.0, -3.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "", new XYZ(4.2, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "VK_MANHOLE":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 2.5, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-2.5, 0, 0), new XYZ(2.5, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "К1", new XYZ(3.5, 2.0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                // ==================== EXTENDED GOST UGO (EOM / SS / OV / VK / SPDS) ====================
                case "EOM_RCD":
                    // GOST 2.755 differential breaker / RCD (УЗО / дифавтомат)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 6.0, 0), new XYZ(0, 3.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -3.0, 0), new XYZ(0, -6.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -3.0, 0), new XYZ(-2.8, 2.8, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Circle { Center = new XYZ(0, -1.2, 0), Radius = 1.6, Layer = layer0 });
                    blk.Entities.Add(MakeRect(-3.8, -0.5, 1.8, 2.2, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "QFD1", new XYZ(3.2, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_CONTACTOR":
                    // GOST 2.755 contactor KM (vertical terminals +6..-6)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 6.0, 0), new XYZ(0, 2.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -2.5, 0), new XYZ(0, -6.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -2.5, 0), new XYZ(-2.4, 2.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Arc { Center = new XYZ(0, 2.5, 0), Radius = 1.2, StartAngle = Math.PI, EndAngle = 2.0 * Math.PI, Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "KM1", new XYZ(3.2, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_METER":
                    // GOST 2.729 electricity meter (Wh)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-4.5, -4.5, 9.0, 9.0, layer0));
                    blk.Entities.Add(new Line(new XYZ(-4.5, 2.0, 0), new XYZ(4.5, 2.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new TextEntity("Wh")
                    {
                        InsertPoint = new XYZ(0, -1.2, 0), AlignmentPoint = new XYZ(0, -1.2, 0),
                        Height = 3.0, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle, Style = textStyle, Layer = layer0
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", "PI1", new XYZ(5.5, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_LUMINAIRE_EM":
                    // GOST 21.614 emergency luminaire (half-filled circle with cross)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 3.2, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-2.26, -2.26, 0), new XYZ(2.26, 2.26, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-2.26, 2.26, 0), new XYZ(2.26, -2.26, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 0), new XY(-2.26, -2.26), new XY(2.26, -2.26), layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "АС1", new XYZ(4.0, 1.5, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "SS_DETECTOR_SMOKE":
                    // Fire/smoke detector (СП 484 / ГОСТ 21.201)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 2.8, Layer = layer0 });
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 1.1, Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "ИП1", new XYZ(3.6, 1.0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "SS_CAMERA":
                    // CCTV surveillance camera
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-4.0, -2.0, 6.0, 4.0, layer0));
                    blk.Entities.Add(MakePoly(new[] { new XY(2.0, -1.2), new XY(4.8, -2.5), new XY(4.8, 2.5), new XY(2.0, 1.2) }, true, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "ВК1", new XYZ(0, 3.6, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "SS_RJ45":
                    // Structured cabling RJ-45 outlet (СКС)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[] { new XY(-2.6, 0), new XY(2.6, 0), new XY(0, 4.2) }, true, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "RJ", new XYZ(3.4, 1.0, 0), 2.0, textStyle, layer0, center: false));
                    break;

                case "OV_HEAT_EXCHANGER":
                    // GOST 2.782 plate/shell heat exchanger
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-5.0, -3.5, 10.0, 7.0, layer0));
                    blk.Entities.Add(MakePoly(new[] { new XY(-5.0, 0), new XY(-2.0, 2.0), new XY(2.0, -2.0), new XY(5.0, 0) }, false, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "ТО1", new XYZ(0, 5.0, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "OV_DAMPER":
                    // Fire/smoke damper (ОЗК)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-3.5, -2.5, 7.0, 5.0, layer0));
                    blk.Entities.Add(new Line(new XYZ(-3.5, -2.5, 0), new XYZ(3.5, 2.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 1.0, Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "КП1", new XYZ(0, 4.0, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "VK_HYDRANT":
                    // Fire hydrant / indoor fire cabinet (ПК)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-3.5, -2.5, 7.0, 5.0, layer0));
                    blk.Entities.Add(new TextEntity("ПК")
                    {
                        InsertPoint = XYZ.Zero, AlignmentPoint = XYZ.Zero,
                        Height = 2.6, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle, Style = textStyle, Layer = layer0
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", "ПК1", new XYZ(0, 4.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "VK_METER":
                    // Water flow meter (водосчётчик)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 3.2, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-4.5, 0, 0), new XYZ(-3.2, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(3.2, 0, 0), new XYZ(4.5, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(-1.8, 1.4), new XY(-1.8, -1.4), new XY(2.2, 0), layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "ВС1", new XYZ(0, 4.8, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "VK_SINK":
                    // Architectural/VK washbasin (умывальник)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-3.0, -2.2, 6.0, 4.4, layer0));
                    blk.Entities.Add(new Circle { Center = new XYZ(0, -0.3, 0), Radius = 0.6, Layer = layer0 });
                    break;

                case "VK_WC":
                    // Architectural/VK toilet (унитаз)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-2.0, 1.5, 4.0, 2.0, layer0));
                    blk.Entities.Add(new Circle { Center = new XYZ(0, -0.8, 0), Radius = 2.2, Layer = layer0 });
                    break;

                case "SPDS_NORTH_ARROW":
                    // GOST site plan North arrow (Стрелка Севера)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 6.0, Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 9.0), new XY(-2.6, -2.5), new XY(0, -0.5), layer0));
                    blk.Entities.Add(MakePoly(new[] { new XY(0, 9.0), new XY(2.6, -2.5), new XY(0, -0.5) }, true, layer0));
                    blk.Entities.Add(new TextEntity("С")
                    {
                        InsertPoint = new XYZ(0, 10.5, 0), AlignmentPoint = new XYZ(0, 10.5, 0),
                        Height = 3.5, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Bottom, Style = textStyle, Layer = layer0
                    });
                    break;

                // ==================== P1 EXPANDED EOM (GOST 2.755 / 21.614) ====================
                case "EOM_SURGE_ARRESTER":
                    // УЗИП / ОПН (FV): rectangle with inner lightning arrow & ground lead (vertical terminals +5..-5)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 5.0, 0), new XYZ(0, 3.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeRect(-2.4, -3.0, 4.8, 6.0, layer0));
                    blk.Entities.Add(new Line(new XYZ(0, 2.4, 0), new XYZ(0, -2.4, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, -2.4), new XY(-0.9, -0.8), new XY(0.9, -0.8), layer0));
                    blk.Entities.Add(new Line(new XYZ(0, -3.0, 0), new XYZ(0, -5.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "FV1", new XYZ(3.4, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_DISCONNECTOR":
                    // Рубильник / выключатель нагрузки (QS): vertical terminals +6..-6 with horizontal crossbar contact
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 6.0, 0), new XYZ(0, 3.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-1.5, 3.0, 0), new XYZ(1.5, 3.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -3.0, 0), new XYZ(0, -6.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -3.0, 0), new XYZ(-2.6, 2.8, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Circle { Center = new XYZ(0, 3.0, 0), Radius = 0.7, Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "QS1", new XYZ(3.2, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_CURRENT_TRANSFORMER":
                    // Трансформатор тока ТТ (TA): vertical bus through-line + secondary coil circle
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 5.0, 0), new XYZ(0, -5.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 2.4, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(2.4, 0, 0), new XYZ(4.5, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "TA1", new XYZ(5.0, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_RELAY":
                    // Реле контроля фаз / промежуточное (KV/K): GOST 2.755 coil box
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 5.0, 0), new XYZ(0, 2.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeRect(-3.2, -2.5, 6.4, 5.0, layer0));
                    blk.Entities.Add(new Line(new XYZ(0, -2.5, 0), new XYZ(0, -5.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new TextEntity("K")
                    {
                        InsertPoint = XYZ.Zero, AlignmentPoint = XYZ.Zero,
                        Height = 2.6, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle, Style = textStyle, Layer = layer0
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", "KV1", new XYZ(4.2, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_FUSE":
                    // Предохранитель плавкий (FU): GOST 2.755 rectangle with through-wire (+5..-5)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 5.0, 0), new XYZ(0, -5.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeRect(-1.5, -3.2, 3.0, 6.4, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "FU1", new XYZ(2.8, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_DIFF_BREAKER":
                    // Автоматический выключатель дифференциального тока (АВДТ, QFD): breaker X + RCD oval
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 6.0, 0), new XYZ(0, 3.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -3.0, 0), new XYZ(0, -6.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -3.0, 0), new XYZ(-2.8, 2.8, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-1.0, 2.2, 0), new XYZ(1.0, 3.8, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-1.0, 3.8, 0), new XYZ(1.0, 2.2, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeRect(-2.6, -0.6, 1.6, 2.0, layer0));
                    blk.Entities.Add(new Circle { Center = new XYZ(0, -4.4, 0), Radius = 1.2, Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "QFD1", new XYZ(3.2, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_BUS_PE":
                    // Шина PE / ГЗШ (клеммная колодка)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-6.0, -1.6, 12.0, 3.2, layer0));
                    for (double bx = -4.0; bx <= 4.01; bx += 2.0)
                        blk.Entities.Add(new Circle { Center = new XYZ(bx, 0, 0), Radius = 0.65, Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "PE", new XYZ(7.0, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "EOM_AMMETER":
                case "EOM_VOLTMETER":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 3.6, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, 3.6, 0), new XYZ(0, 5.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -3.6, 0), new XYZ(0, -5.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new TextEntity(key == "EOM_AMMETER" ? "A" : "V")
                    {
                        InsertPoint = XYZ.Zero, AlignmentPoint = XYZ.Zero,
                        Height = 3.2, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle, Style = textStyle, Layer = layer0
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", key == "EOM_AMMETER" ? "PA1" : "PV1", new XYZ(4.6, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                // ==================== P1 EXPANDED SS / PB (GOST 28130 / SP 484) ====================
                case "SS_HEAT_DETECTOR":
                    // Извещатель пожарный тепловой (ИПТ)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 2.8, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-1.8, -1.8, 0), new XYZ(1.8, 1.8, 0)) { Layer = layer0 });
                    blk.Entities.Add(new TextEntity("t°")
                    {
                        InsertPoint = new XYZ(0, 0.2, 0), AlignmentPoint = new XYZ(0, 0.2, 0),
                        Height = 1.9, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle, Style = textStyle, Layer = layer0
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", "ИПТ1", new XYZ(3.6, 1.0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "SS_MANUAL_CALL_POINT":
                    // Извещатель пожарный ручной (ИПР)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-2.6, -2.6, 5.2, 5.2, layer0));
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 1.1, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-2.6, 0, 0), new XYZ(-1.1, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(1.1, 0, 0), new XYZ(2.6, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "ИПР1", new XYZ(3.6, 1.0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "SS_SOUNDER":
                    // Оповещатель звуковой (СОУЭ)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-2.6, -1.8, 2.6, 3.6, layer0));
                    blk.Entities.Add(MakePoly(new[] { new XY(0, -1.8), new XY(3.2, -3.2), new XY(3.2, 3.2), new XY(0, 1.8) }, true, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "ОЗ1", new XYZ(4.2, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "SS_EXIT_SIGN":
                    // Табло световое «ВЫХОД»
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-5.0, -2.0, 10.0, 4.0, layer0));
                    blk.Entities.Add(new TextEntity("ВЫХОД")
                    {
                        InsertPoint = XYZ.Zero, AlignmentPoint = XYZ.Zero,
                        Height = 2.0, WidthFactor = 0.80, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle, Style = textStyle, Layer = layer0
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", "Т1", new XYZ(0, 3.5, 0), 2.0, textStyle, layer0, center: true));
                    break;

                case "SS_READER":
                    // Считыватель СКУД
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-2.0, -2.8, 4.0, 5.6, layer0));
                    blk.Entities.Add(new Arc { Center = new XYZ(0, 0, 0), Radius = 1.2, StartAngle = -Math.PI * 0.4, EndAngle = Math.PI * 0.4, Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "СР1", new XYZ(3.0, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "SS_PANEL_PPKP":
                    // ППКП / шкаф слаботочный СКС/АПС
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-5.5, -3.5, 11.0, 7.0, layer0));
                    blk.Entities.Add(MakeRect(-4.5, -2.5, 9.0, 5.0, layer0));
                    blk.Entities.Add(new Line(new XYZ(-5.5, -3.5, 0), new XYZ(5.5, 3.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "ППКП1", new XYZ(0, -5.6, 0), 2.5, textStyle, layer0, center: true));
                    break;

                // ==================== P1 EXPANDED OV / VK / ITP (GOST 2.782 / 2.785) ====================
                case "OV_HEATER":
                case "OV_COOLER":
                    // Калорифер (+) / Воздухоохладитель (-)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-4.5, -3.5, 9.0, 7.0, layer0));
                    blk.Entities.Add(new Line(new XYZ(-4.5, -3.5, 0), new XYZ(4.5, 3.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(new TextEntity(key == "OV_HEATER" ? "+" : "−")
                    {
                        InsertPoint = new XYZ(-1.8, 1.2, 0), AlignmentPoint = new XYZ(-1.8, 1.2, 0),
                        Height = 2.8, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle, Style = textStyle, Layer = layer0
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", key == "OV_HEATER" ? "К1" : "ВО1", new XYZ(0, 5.0, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "OV_RECUPERATOR":
                    // Рекуператор теплоты (ГОСТ 21.206)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-5.0, -4.5, 10.0, 9.0, layer0));
                    blk.Entities.Add(MakePoly(new[] { new XY(-5.0, 0), new XY(0, 4.5), new XY(5.0, 0), new XY(0, -4.5) }, true, layer0));
                    blk.Entities.Add(new Line(new XYZ(-3.0, 0, 0), new XYZ(3.0, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "РК1", new XYZ(0, 6.0, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "OV_VALVE_3WAY":
                    // Клапан регулирующий 3-ходовой
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[] { new XY(-3.5, -2.0), new XY(-3.5, 2.0), new XY(3.5, -2.0), new XY(3.5, 2.0) }, true, layer0));
                    blk.Entities.Add(MakePoly(new[] { new XY(0, 0), new XY(-2.0, -3.5), new XY(2.0, -3.5) }, true, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "КР1", new XYZ(0, 3.6, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "OV_RISER":
                    // Стояк ОВ / ВК на плане
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 2.2, Layer = layer0 });
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 0.8, Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "Ст.1", new XYZ(3.0, 1.2, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "VK_MANOMETER":
                    // Манометр технический (ГОСТ 2.785)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(0, 3.2, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Circle { Center = new XYZ(0, 5.6, 0), Radius = 2.4, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-1.0, 4.6, 0), new XYZ(1.2, 6.6, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "PI", new XYZ(3.2, 5.6, 0), 2.0, textStyle, layer0, center: false));
                    break;

                case "VK_THERMOMETER":
                    // Термометр технический
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(0, 3.2, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Circle { Center = new XYZ(0, 5.6, 0), Radius = 2.4, Layer = layer0 });
                    blk.Entities.Add(new TextEntity("t°")
                    {
                        InsertPoint = new XYZ(0, 5.6, 0), AlignmentPoint = new XYZ(0, 5.6, 0),
                        Height = 1.9, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle, Style = textStyle, Layer = layer0
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", "TI", new XYZ(3.2, 5.6, 0), 2.0, textStyle, layer0, center: false));
                    break;

                case "VK_EXPANSION_TANK":
                    // Мембранный расширительный бак (ИТП / котельная)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(-3.0, -2.5, 0), new XYZ(-3.0, 2.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(3.0, -2.5, 0), new XYZ(3.0, 2.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Arc { Center = new XYZ(0, 2.5, 0), Radius = 3.0, StartAngle = 0, EndAngle = Math.PI, Layer = layer0 });
                    blk.Entities.Add(new Arc { Center = new XYZ(0, -2.5, 0), Radius = 3.0, StartAngle = Math.PI, EndAngle = 2 * Math.PI, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-3.0, 0, 0), new XYZ(3.0, 0, 0))
                    {
                        Layer = layer0,
                        LineType = Core.GostStandards.ResolveLineType(doc, "DASHED")
                    });
                    blk.Entities.Add(MakeAttrDef("TAG", "РБ1", new XYZ(4.2, 0, 0), 2.5, textStyle, layer0, center: false));
                    break;

                // ==================== P1 EXPANDED GP / KM (GOST 21.508 / 2.312) ====================
                case "GP_WIND_ROSE":
                    // Роза ветров (ГОСТ 21.508)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 2.0, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -10.0, 0), new XYZ(0, 10.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-10.0, 0, 0), new XYZ(10.0, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-7.0, -7.0, 0), new XYZ(7.0, 7.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-7.0, 7.0, 0), new XYZ(7.0, -7.0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakePoly(new[]
                    {
                        new XY(0, 8.5), new XY(4.5, 4.5), new XY(6.0, 0), new XY(4.0, -4.0),
                        new XY(0, -7.0), new XY(-5.5, -5.5), new XY(-8.0, 0), new XY(-5.0, 5.0)
                    }, true, layer0));
                    blk.Entities.Add(new TextEntity("С") { InsertPoint = new XYZ(0, 11.2, 0), AlignmentPoint = new XYZ(0, 11.2, 0), Height = 2.6, HorizontalAlignment = TextHorizontalAlignment.Center, VerticalAlignment = TextVerticalAlignmentType.Bottom, Style = textStyle, Layer = layer0 });
                    blk.Entities.Add(new TextEntity("Ю") { InsertPoint = new XYZ(0, -11.2, 0), AlignmentPoint = new XYZ(0, -11.2, 0), Height = 2.6, HorizontalAlignment = TextHorizontalAlignment.Center, VerticalAlignment = TextVerticalAlignmentType.Top, Style = textStyle, Layer = layer0 });
                    blk.Entities.Add(new TextEntity("З") { InsertPoint = new XYZ(-11.2, 0, 0), AlignmentPoint = new XYZ(-11.2, 0, 0), Height = 2.6, HorizontalAlignment = TextHorizontalAlignment.Right, VerticalAlignment = TextVerticalAlignmentType.Middle, Style = textStyle, Layer = layer0 });
                    blk.Entities.Add(new TextEntity("В") { InsertPoint = new XYZ(11.2, 0, 0), AlignmentPoint = new XYZ(11.2, 0, 0), Height = 2.6, HorizontalAlignment = TextHorizontalAlignment.Left, VerticalAlignment = TextVerticalAlignmentType.Middle, Style = textStyle, Layer = layer0 });
                    break;

                case "GP_ELEV_MARK":
                    // Планировочная / чёрная отметка ГП (крест с проектной и существующей отметками)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(-8.0, 0, 0), new XYZ(8.0, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -4.5, 0), new XYZ(0, 4.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("DESIGN", "145,20", new XYZ(1.2, 1.0, 0), 2.5, textStyle, layer0, center: false));
                    blk.Entities.Add(MakeAttrDef("EXIST", "144,85", new XYZ(1.2, -3.2, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "GP_SLOPE_ARROW":
                    // Уклоноуказатель вертикальной планировки ГП
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Line(new XYZ(-7.0, 0, 0), new XYZ(7.0, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(7.0, 0), new XY(4.0, 1.1), new XY(4.0, -1.1), layer0));
                    blk.Entities.Add(MakeAttrDef("SLOPE", "0,015", new XYZ(0, 1.2, 0), 2.5, textStyle, layer0, center: true));
                    blk.Entities.Add(MakeAttrDef("LEN", "25,0", new XYZ(0, -3.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "GP_TREE":
                    // Дерево лиственное (ГП озеленение)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 4.5, Layer = layer0 });
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 0.7, Layer = layer0 });
                    blk.Entities.Add(new Arc { Center = XYZ.Zero, Radius = 3.2, StartAngle = 0.4, EndAngle = 2.4, Layer = layer0 });
                    break;

                case "GP_LAMP_POST":
                    // Опора наружного освещения (НЭС / ГП)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 2.2, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-3.2, 0, 0), new XYZ(3.2, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -3.2, 0), new XYZ(0, 3.2, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("TAG", "ОП1", new XYZ(3.6, 1.2, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "KM_WELD_MARK":
                    // Обозначение сварного шва ГОСТ 2.312 (угловой катет Δk + стандарт)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[] { new XY(0, 0), new XY(6.0, 7.0), new XY(24.0, 7.0) }, false, layer0));
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 0), new XY(2.2, 1.5), new XY(1.0, 2.6), layer0));
                    // Right-angle fillet weld triangle on shelf
                    blk.Entities.Add(MakePoly(new[] { new XY(7.5, 7.5), new XY(7.5, 10.2), new XY(10.2, 7.5) }, true, layer0));
                    blk.Entities.Add(MakeAttrDef("TAG", "6 ГОСТ 5264", new XYZ(11.0, 7.8, 0), 2.5, textStyle, layer0, center: false));
                    break;

                // ==================== CADX03 INTERNATIONAL & FACADE ELEVATION SYMBOLS ====================
                case "ISO_LEVEL_MARK":
                    // ISO 128 right-angled datum triangle (half-filled) + vertical stem + shelf
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[] { new XY(-3.5, 0), new XY(3.5, 0) }, false, layer0));
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 0), new XY(-2.6, 2.6), new XY(0, 2.6), layer0));
                    blk.Entities.Add(MakePoly(new[] { new XY(0, 0), new XY(-2.6, 2.6), new XY(2.6, 2.6) }, true, layer0));
                    blk.Entities.Add(MakePoly(new[] { new XY(0, 2.6), new XY(0, 5.5), new XY(14.0, 5.5) }, false, layer0));
                    blk.Entities.Add(MakeAttrDef("LEVEL", "+0.000", new XYZ(1.5, 6.2, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "ASME_LEVEL_MARK":
                    // US architectural circular target with alternating filled quadrants + crosshairs
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 3.2, Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 0), new XY(3.2, 0), new XY(2.26, 2.26), layer0));
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 0), new XY(2.26, 2.26), new XY(0, 3.2), layer0));
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 0), new XY(-3.2, 0), new XY(-2.26, -2.26), layer0));
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 0), new XY(-2.26, -2.26), new XY(0, -3.2), layer0));
                    blk.Entities.Add(new Line(new XYZ(-5.0, 0, 0), new XYZ(15.0, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -4.5, 0), new XYZ(0, 4.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("LEVEL", "EL. 0'-0\"", new XYZ(4.2, 1.2, 0), 2.5, textStyle, layer0, center: false));
                    break;

                case "ISO_AXIS_BUBBLE":
                    // ISO grid circle with 4 small cardinal ticks
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 4.5, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, 4.5, 0), new XYZ(0, 5.6, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0, -4.5, 0), new XYZ(0, -5.6, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(4.5, 0, 0), new XYZ(5.6, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-4.5, 0, 0), new XYZ(-5.6, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("AXIS", "A", new XYZ(0, 0, 0), 4.0, textStyle, layer0, center: true));
                    break;

                case "ASME_AXIS_BUBBLE":
                    // ASME/AIA hexagonal grid head
                    blk = new BlockRecord(key);
                    {
                        var hexPts = new XY[6];
                        for (int i = 0; i < 6; i++)
                        {
                            double a = i * (Math.PI / 3.0);
                            hexPts[i] = new XY(5.2 * Math.Cos(a), 5.2 * Math.Sin(a));
                        }
                        blk.Entities.Add(MakePoly(hexPts, true, layer0));
                    }
                    blk.Entities.Add(MakeAttrDef("AXIS", "A", new XYZ(0, 0, 0), 4.0, textStyle, layer0, center: true));
                    break;

                case "ISO_NORTH_ARROW":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 5.5, Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(-1.6, 0), new XY(0, 7.2), new XY(0, 0), layer0));
                    blk.Entities.Add(MakePoly(new[] { new XY(0, 7.2), new XY(1.6, 0), new XY(0, 0) }, true, layer0));
                    blk.Entities.Add(new TextEntity("N")
                    {
                        InsertPoint = new XYZ(0, 8.2, 0), AlignmentPoint = new XYZ(0, 8.2, 0),
                        Height = 3.2, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Bottom, Style = textStyle, Layer = layer0
                    });
                    break;

                case "ASME_NORTH_ARROW":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 5.5, Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 0), new XY(5.5, 0), new XY(3.89, 3.89), layer0));
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 0), new XY(3.89, 3.89), new XY(0, 5.5), layer0));
                    blk.Entities.Add(new Line(new XYZ(0, -6.5, 0), new XYZ(0, 7.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 7.5), new XY(-1.2, 4.8), new XY(1.2, 4.8), layer0));
                    blk.Entities.Add(new TextEntity("N")
                    {
                        InsertPoint = new XYZ(0, 8.5, 0), AlignmentPoint = new XYZ(0, 8.5, 0),
                        Height = 3.2, HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Bottom, Style = textStyle, Layer = layer0
                    });
                    break;

                case "SPDS_SECTION_HEAD":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[] { new XY(-6.0, 0), new XY(6.0, 0) }, false, layer0, width: 0.7));
                    blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(0, 6.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 7.5), new XY(-1.5, 4.5), new XY(1.5, 4.5), layer0));
                    blk.Entities.Add(MakeAttrDef("SEC", "1", new XYZ(4.5, 3.5, 0), 3.5, textStyle, layer0, center: true));
                    break;

                case "ISO_SECTION_HEAD":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[] { new XY(-6.0, 0), new XY(6.0, 0) }, false, layer0, width: 0.7));
                    blk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(0, 5.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 7.2), new XY(-1.8, 3.8), new XY(1.8, 3.8), layer0));
                    blk.Entities.Add(MakeAttrDef("SEC", "A", new XYZ(4.8, 3.5, 0), 3.5, textStyle, layer0, center: true));
                    break;

                case "ASME_SECTION_HEAD":
                    // ASME/AIA section callout circle with upper view ID, lower sheet ref, and directional pointer
                    blk = new BlockRecord(key);
                    blk.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 5.5, Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(-5.5, 0, 0), new XYZ(5.5, 0, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeSolidTriangle(new XY(0, 8.2), new XY(-3.6, 4.2), new XY(3.6, 4.2), layer0));
                    blk.Entities.Add(MakeAttrDef("SEC", "A", new XYZ(0, 2.2, 0), 2.8, textStyle, layer0, center: true));
                    blk.Entities.Add(MakeAttrDef("SHEET", "A3.01", new XYZ(0, -2.5, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "ISO_REV_TAG":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[]
                    {
                        new XY(0, 4.2),
                        new XY(-3.64, -2.1),
                        new XY(3.64, -2.1)
                    }, true, layer0));
                    blk.Entities.Add(MakeAttrDef("REV", "A", new XYZ(0, -0.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "ASME_REV_TAG":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakePoly(new[]
                    {
                        new XY(0, 4.62),
                        new XY(-4.0, -2.31),
                        new XY(4.0, -2.31)
                    }, true, layer0));
                    blk.Entities.Add(MakeAttrDef("REV", "1", new XYZ(0, -0.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "ISO_ROOM_TAG":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-10.0, -4.5, 20.0, 9.0, layer0));
                    blk.Entities.Add(new Line(new XYZ(-10.0, 0.5, 0), new XYZ(10.0, 0.5, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeAttrDef("NUM", "101", new XYZ(-5.0, 2.5, 0), 2.5, textStyle, layer0, center: true));
                    blk.Entities.Add(MakeAttrDef("NAME", "", new XYZ(2.5, 2.5, 0), 2.5, textStyle, layer0, center: true));
                    blk.Entities.Add(MakeAttrDef("AREA", "0.0 m2", new XYZ(0, -2.2, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "ASME_ROOM_TAG":
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(-5.0, 1.5, 10.0, 4.5, layer0));
                    blk.Entities.Add(MakeAttrDef("NUM", "101", new XYZ(0, 3.75, 0), 2.6, textStyle, layer0, center: true));
                    blk.Entities.Add(MakeAttrDef("NAME", "", new XYZ(0, -1.2, 0), 2.5, textStyle, layer0, center: true));
                    blk.Entities.Add(MakeAttrDef("AREA", "0 SF", new XYZ(0, -4.5, 0), 2.5, textStyle, layer0, center: true));
                    break;

                case "AR_WINDOW_ELEV":
                    // Normalized 1.0 x 1.0 facade window elevation block: bottom-left (0,0), top-right (1,1)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(0.0, 0.0, 1.0, 1.0, layer0));
                    blk.Entities.Add(MakeRect(0.06, 0.06, 0.88, 0.88, layer0));
                    blk.Entities.Add(new Line(new XYZ(0.50, 0.06, 0), new XYZ(0.50, 0.94, 0)) { Layer = layer0 });
                    blk.Entities.Add(new Line(new XYZ(0.06, 0.72, 0), new XYZ(0.94, 0.72, 0)) { Layer = layer0 });
                    blk.Entities.Add(MakeRect(-0.04, -0.04, 1.08, 0.04, layer0));
                    break;

                case "AR_DOOR_ELEV":
                    // Normalized 1.0 x 1.0 facade door elevation block: bottom-left (0,0), top-right (1,1)
                    blk = new BlockRecord(key);
                    blk.Entities.Add(MakeRect(0.0, 0.0, 1.0, 1.0, layer0));
                    blk.Entities.Add(MakeRect(0.07, 0.0, 0.86, 0.94, layer0));
                    blk.Entities.Add(MakeRect(0.18, 0.52, 0.64, 0.32, layer0));
                    blk.Entities.Add(MakeRect(0.18, 0.12, 0.64, 0.30, layer0));
                    blk.Entities.Add(new Circle { Center = new XYZ(0.84, 0.48, 0), Radius = 0.03, Layer = layer0 });
                    break;

                default:
                    return null;
            }

            // Symbols stand on layers of axes and centre lines too: a circle of an axis mark is not dash-dot.
            var solid = doc.LineTypes.FirstOrDefault(l => l.Name.Equals("Continuous", StringComparison.OrdinalIgnoreCase));
            if (solid != null)
                foreach (var e in blk.Entities)
                    if (e.LineType == null || e.LineType.Name.Equals("ByLayer", StringComparison.OrdinalIgnoreCase)) e.LineType = solid;

            doc.BlockRecords.Add(blk);
            return blk;
        }

        /// <summary>
        /// Moves a room tag that stands near a wall just far enough for the longest word of the name to fit between the walls
        /// <paramref name="x0"/> and <paramref name="x1"/>. In a room narrower than the word the tag stays.
        /// </summary>
        public static double RoomTagX(double x, string name, double x0, double x1, double scale)
        {
            if (string.IsNullOrWhiteSpace(name)) return x;
            double half = name.Trim().Split(' ').Max(w => TextMetrics.MeasureLineWidth(w, 2.5 * scale, TextMetrics.DefaultWidthFactor)) * 0.5 + scale;
            return x1 - x0 < 2.0 * half ? x : Math.Min(Math.Max(x, x0 + half), x1 - half);
        }

        /// <summary>
        /// Wraps the name of a room tag at words so that it stays between the walls. A name of several lines goes above
        /// the circle of the SPDS tag, where it has room. A name that does not fit the height of the room either is not
        /// shown: the number leads to the list of rooms.
        /// </summary>
        public static Insert FitRoomName(Insert tag, double maxWidth, double scale, bool centre = false, double maxHeight = 0.0)
        {
            var name = tag?.Attributes?.FirstOrDefault(a => a.Tag.Equals("NAME", StringComparison.OrdinalIgnoreCase));
            if (name == null || string.IsNullOrWhiteSpace(name.Value) || maxWidth <= 0.0) return tag;
            if (!(tag.Block?.Name ?? "").Equals("SPDS_ROOM_TAG", StringComparison.OrdinalIgnoreCase)) return tag;
            maxWidth = Math.Max(maxWidth, 12.0 * scale);
            double h = name.Height, wf = name.WidthFactor > 0.05 ? name.WidthFactor : TextMetrics.DefaultWidthFactor;
            string text = name.Value.Trim();
            if (TextMetrics.MeasureLineWidth(text, h, wf) <= maxWidth) return tag;
            double word = text.Split(' ').Max(w => TextMetrics.MeasureLineWidth(w, h, wf));
            if (word > maxWidth) wf = Math.Max(0.6, wf * maxWidth / word * 0.98);
            // A word is never cut in two: "гардеробн-ая" cannot be read on a plan.
            bool wordFits = text.Split(' ').All(w => TextMetrics.MeasureLineWidth(w, h, wf) <= maxWidth);
            var lines = TextMetrics.WrapTextToWidth(text, maxWidth, h, wf);
            name.WidthFactor = wf;
            if (lines.Count < 2 && wordFits) return tag;

            double block = h + (lines.Count - 1) * h * TextMetrics.DefaultLineSpacing;
            if (!wordFits || (maxHeight > 0.0 && block + 18.5 * scale > maxHeight))
            {
                name.Flags |= AttributeFlags.Hidden;
                string number = tag.Attributes.FirstOrDefault(a => a.Tag.Equals("NUM", StringComparison.OrdinalIgnoreCase))?.Value;
                BuildNotes.Warn($"Название помещения {number} «{text}» не помещается между стенами в этом масштабе и на плане не показано, на нём остались номер и площадь.");
                return tag;
            }
            var at = new XYZ(tag.InsertPoint.X, tag.InsertPoint.Y + 8.7 * scale + block * 0.5, tag.InsertPoint.Z);
            if (centre)
            {
                // The name made the group higher: its middle stays at the middle of the room.
                double down = Math.Max(0.0, block * 0.5);
                tag.InsertPoint = new XYZ(tag.InsertPoint.X, tag.InsertPoint.Y - down, tag.InsertPoint.Z);
                foreach (var a in tag.Attributes)
                {
                    a.InsertPoint = new XYZ(a.InsertPoint.X, a.InsertPoint.Y - down, a.InsertPoint.Z);
                    a.AlignmentPoint = new XYZ(a.AlignmentPoint.X, a.AlignmentPoint.Y - down, a.AlignmentPoint.Z);
                }
                at = new XYZ(at.X, at.Y - down, at.Z);
            }
            name.Value = string.Join("\n", lines);
            name.InsertPoint = name.AlignmentPoint = at;
            name.AttributeType = AttributeType.MultiLine;
            name.MText = new MText(string.Join("\\P", lines))
            {
                InsertPoint = at,
                Height = h,
                RectangleWidth = maxWidth,
                AttachmentPoint = AttachmentPointType.MiddleCenter,
                Style = name.Style,
                Layer = name.Layer
            };
            return tag;
        }

        /// <summary>
        /// Creates an Insert of a block and populates AttributeEntity instances matching the block's AttributeDefinitions.
        /// </summary>
        public static Insert CreateBlockInsert(
            BlockRecord block,
            XYZ insertPoint,
            Layer layer,
            double xScale = 1.0,
            double yScale = 1.0,
            double rotationRad = 0.0,
            IDictionary<string, string> attributeValues = null)
        {
            var ins = new Insert(block)
            {
                InsertPoint = insertPoint,
                Layer = layer,
                XScale = Math.Abs(xScale) < 1e-8 ? 1.0 : xScale,
                YScale = Math.Abs(yScale) < 1e-8 ? 1.0 : yScale,
                ZScale = 1.0,
                Rotation = rotationRad
            };

            // ACadSharp's Insert(BlockRecord) constructor pre-populates default attributes at (0,0);
            // clear them before adding properly transformed and valued AttributeEntity instances.
            ins.Attributes.Clear();

            if (block.Entities != null)
            {
                double cos = Math.Cos(rotationRad);
                double sin = Math.Sin(rotationRad);
                double sx = ins.XScale;
                double sy = ins.YScale;
                double scaleMag = Math.Sqrt(Math.Abs(sx * sy));

                XYZ basePt = block.BlockEntity?.BasePoint ?? XYZ.Zero;
                foreach (var ent in block.Entities)
                {
                    if (!(ent is AttributeDefinition def)) continue;
                    // Per DXF/DWG spec, constant AttributeDefinitions do not generate per-insert AttributeEntity instances
                    if ((def.Flags & AttributeFlags.Constant) != 0) continue;

                    string val = def.Value ?? "";
                    if (attributeValues != null)
                    {
                        var matchKey = attributeValues.Keys.FirstOrDefault(k =>
                            string.Equals(k, def.Tag, StringComparison.OrdinalIgnoreCase));
                        if (matchKey != null)
                            val = attributeValues[matchKey] ?? "";
                    }

                    XY TransformPt(XYZ p)
                    {
                        double lx = (p.X - basePt.X) * sx;
                        double ly = (p.Y - basePt.Y) * sy;
                        return new XY(
                            insertPoint.X + lx * cos - ly * sin,
                            insertPoint.Y + lx * sin + ly * cos);
                    }

                    var wp = TransformPt(def.InsertPoint);
                    var ap = TransformPt(def.AlignmentPoint);

                    var att = new AttributeEntity
                    {
                        Tag = def.Tag,
                        Value = val,
                        InsertPoint = new XYZ(wp.X, wp.Y, insertPoint.Z),
                        AlignmentPoint = new XYZ(ap.X, ap.Y, insertPoint.Z),
                        Height = Math.Max(0.1, def.Height * scaleMag),
                        Rotation = def.Rotation + rotationRad,
                        WidthFactor = def.WidthFactor,
                        ObliqueAngle = def.ObliqueAngle,
                        HorizontalAlignment = def.HorizontalAlignment,
                        VerticalAlignment = def.VerticalAlignment,
                        Style = def.Style,
                        Layer = layer,
                        Flags = def.Flags,
                        IsInvisible = def.IsInvisible
                    };
                    ins.Attributes.Add(att);
                }
            }

            return ins;
        }

        private static string NormalizeKey(string raw)
        {
            string s = raw.Trim().ToUpperInvariant().Replace('-', '_').Replace(' ', '_');
            switch (s)
            {
                case "AXIS_BUBBLE": case "ОСЬ": return "SPDS_AXIS_BUBBLE";
                case "LEVEL": case "LEVEL_MARK": case "ОТМЕТКА": return "SPDS_LEVEL_MARK";
                case "ROOM": case "ROOM_TAG": case "ПОМЕЩЕНИЕ": return "SPDS_ROOM_TAG";
                case "REV": case "REV_TRIANGLE": case "ИЗМ": return "SPDS_REV_TRIANGLE";
                case "DOOR": case "DOOR_SINGLE": case "ДВЕРЬ": return "AR_DOOR_SINGLE";
                case "DOOR_DOUBLE": case "ДВЕРЬ_2": return "AR_DOOR_DOUBLE";
                case "WINDOW": case "ОКНО": return "AR_WINDOW";
                case "PANEL": case "ЩИТ": case "ШКАФ": return "EOM_PANEL";
                case "BREAKER": case "QF": case "АВТОМАТ": return "EOM_BREAKER";
                case "TRANSFORMER": case "ТРАНСФОРМАТОР": return "EOM_TRANSFORMER";
                case "SOCKET": case "РОЗЕТКА": return "EOM_SOCKET";
                case "SWITCH": case "ВЫКЛЮЧАТЕЛЬ": return "EOM_SWITCH";
                case "LUMINAIRE": case "LAMP": case "СВЕТИЛЬНИК": return "EOM_LUMINAIRE";
                case "MOTOR": case "ДВИГАТЕЛЬ": return "EOM_MOTOR";
                case "GROUND": case "GND": case "ЗАЗЕМЛЕНИЕ": return "EOM_GROUND";
                case "VALVE": case "ЗАДВИЖКА": case "КРАН": return "OV_VALVE";
                case "CHECK_VALVE": case "ОБРАТНЫЙ_КЛАПАН": return "OV_CHECK_VALVE";
                case "PUMP": case "НАСОС": return "OV_PUMP";
                case "FILTER": case "ФИЛЬТР": return "OV_FILTER";
                case "FAN": case "ВЕНТИЛЯТОР": return "OV_FAN";
                case "RADIATOR": case "РАДИАТОР": return "OV_RADIATOR";
                case "DIFFUSER": case "РЕШЕТКА": return "OV_DIFFUSER";
                case "MANHOLE": case "КОЛОДЕЦ": return "VK_MANHOLE";
                case "RCD": case "УЗО": case "ДИФАВТОМАТ": return "EOM_RCD";
                case "CONTACTOR": case "KM": case "КОНТАКТОР": return "EOM_CONTACTOR";
                case "METER": case "СЧЕТЧИК": case "СЧЁТЧИК": return "EOM_METER";
                case "LUMINAIRE_EM": case "АВАРИЙНЫЙ_СВЕТИЛЬНИК": return "EOM_LUMINAIRE_EM";
                case "SMOKE_DETECTOR": case "DETECTOR": case "ИЗВЕЩАТЕЛЬ": return "SS_DETECTOR_SMOKE";
                case "CAMERA": case "CCTV": case "КАМЕРА": return "SS_CAMERA";
                case "RJ45": case "СКС": return "SS_RJ45";
                case "HEAT_EXCHANGER": case "ТЕПЛООБМЕННИК": return "OV_HEAT_EXCHANGER";
                case "DAMPER": case "ОЗК": case "КЛАПАН_ОГНЕЗАДЕРЖИВАЮЩИЙ": return "OV_DAMPER";
                case "HYDRANT": case "ПК": case "ГИДРАНТ": return "VK_HYDRANT";
                case "WATER_METER": case "ВОДОСЧЕТЧИК": return "VK_METER";
                case "SINK": case "УМЫВАЛЬНИК": return "VK_SINK";
                case "WC": case "УНИТАЗ": return "VK_WC";
                case "NORTH": case "NORTH_ARROW": case "СЕВЕР": return "SPDS_NORTH_ARROW";
                case "SURGE_ARRESTER": case "SPD": case "УЗИП": case "ОПН": case "FV": return "EOM_SURGE_ARRESTER";
                case "DISCONNECTOR": case "QS": case "РУБИЛЬНИК": case "ВН": return "EOM_DISCONNECTOR";
                case "CURRENT_TRANSFORMER": case "CT": case "TA": case "ТТ": return "EOM_CURRENT_TRANSFORMER";
                case "RELAY": case "KV": case "РЕЛЕ": case "РКФ": return "EOM_RELAY";
                case "FUSE": case "FU": case "ПРЕДОХРАНИТЕЛЬ": return "EOM_FUSE";
                case "DIFF_BREAKER": case "RCBO": case "АВДТ": return "EOM_DIFF_BREAKER";
                case "BUS_PE": case "PE": case "ГЗШ": return "EOM_BUS_PE";
                case "AMMETER": case "PA": case "АМПЕРМЕТР": return "EOM_AMMETER";
                case "VOLTMETER": case "PV": case "ВОЛЬТМЕТР": return "EOM_VOLTMETER";
                case "HEAT_DETECTOR": case "ИПТ": case "ТЕПЛОВОЙ_ИЗВЕЩАТЕЛЬ": return "SS_HEAT_DETECTOR";
                case "MANUAL_CALL_POINT": case "MCP": case "ИПР": return "SS_MANUAL_CALL_POINT";
                case "SOUNDER": case "ОЗ": case "ОПОВЕЩАТЕЛЬ": case "СИРЕНА": return "SS_SOUNDER";
                case "EXIT_SIGN": case "EXIT": case "ТАБЛО_ВЫХОД": case "ВЫХОД": return "SS_EXIT_SIGN";
                case "READER": case "СКУД": case "СЧИТЫВАТЕЛЬ": return "SS_READER";
                case "PPKP": case "ППКП": case "PANEL_PPKP": return "SS_PANEL_PPKP";
                case "HEATER": case "КАЛОРИФЕР": case "НАГРЕВАТЕЛЬ": return "OV_HEATER";
                case "COOLER": case "ОХЛАДИТЕЛЬ": return "OV_COOLER";
                case "RECUPERATOR": case "РЕКУПЕРАТОР": return "OV_RECUPERATOR";
                case "VALVE_3WAY": case "3WAY_VALVE": case "ТРЕХХОДОВОЙ": case "КЛАПАН_3Х": return "OV_VALVE_3WAY";
                case "RISER": case "СТОЯК": return "OV_RISER";
                case "VK_CHECK_VALVE": return "OV_CHECK_VALVE";
                case "MANOMETER": case "МАНОМЕТР": return "VK_MANOMETER";
                case "THERMOMETER": case "ТЕРМОМЕТР": return "VK_THERMOMETER";
                case "EXPANSION_TANK": case "РАСШИРИТЕЛЬНЫЙ_БАК": return "VK_EXPANSION_TANK";
                case "WIND_ROSE": case "РОЗА_ВЕТРОВ": return "GP_WIND_ROSE";
                case "ELEV_MARK": case "ГП_ОТМЕТКА": return "GP_ELEV_MARK";
                case "SLOPE_ARROW": case "УКЛОНОУКАЗАТЕЛЬ": return "GP_SLOPE_ARROW";
                case "TREE": case "ДЕРЕВО": return "GP_TREE";
                case "LAMP_POST": case "ОПОРА_ОСВЕЩЕНИЯ": return "GP_LAMP_POST";
                case "WELD": case "WELD_MARK": case "СВАРНОЙ_ШОВ": case "ШОВ": return "KM_WELD_MARK";
                case "SECTION_HEAD": case "SECTION_TAG": case "РАЗРЕЗ": return "SPDS_SECTION_HEAD";
                case "REV_TAG": case "REVISION_TAG": return "SPDS_REV_TRIANGLE";
                case "WINDOW_ELEV": case "WINDOW_ELEVATION": return "AR_WINDOW_ELEV";
                case "DOOR_ELEV": case "DOOR_ELEVATION": return "AR_DOOR_ELEV";
                default: return s;
            }
        }

        private static LwPolyline MakeRect(double x, double y, double w, double h, Layer layer)
        {
            var pl = new LwPolyline { IsClosed = true, Layer = layer };
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x, y)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x + w, y)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x + w, y + h)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x, y + h)));
            return pl;
        }

        private static LwPolyline MakePoly(XY[] pts, bool closed, Layer layer, double width = 0.0)
        {
            var pl = new LwPolyline { IsClosed = closed, Layer = layer, ConstantWidth = width };
            foreach (var p in pts)
                pl.Vertices.Add(new LwPolyline.Vertex(p));
            return pl;
        }

        private static Solid MakeSolidTriangle(XY a, XY b, XY c, Layer layer)
        {
            return new Solid
            {
                Layer = layer,
                FirstCorner = new XYZ(a.X, a.Y, 0),
                SecondCorner = new XYZ(b.X, b.Y, 0),
                ThirdCorner = new XYZ(c.X, c.Y, 0),
                FourthCorner = new XYZ(c.X, c.Y, 0)
            };
        }

        private static AttributeDefinition MakeAttrDef(
            string tag, string defaultValue, XYZ pt, double height, TextStyle style, Layer layer, bool center)
        {
            return new AttributeDefinition
            {
                Tag = tag,
                Prompt = tag,
                Value = defaultValue,
                InsertPoint = pt,
                AlignmentPoint = pt,
                Height = height,
                WidthFactor = 0.85,
                Style = style,
                Layer = layer,
                HorizontalAlignment = center ? TextHorizontalAlignment.Center : TextHorizontalAlignment.Left,
                VerticalAlignment = center ? TextVerticalAlignmentType.Middle : TextVerticalAlignmentType.Baseline
            };
        }
    }
}
