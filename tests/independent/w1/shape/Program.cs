using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.IO;
using ACadSharp.Objects;
using ACadSharp.Tables;
using ACadSharp.Types.Units;
using CSMath;
using System.Text.Json;
using static System.Math;

if (args.Length < 2)
{
    Console.Error.WriteLine("Usage: shape <write|write_extended|write_plot|read> <dir>");
    return 2;
}

var mode = args[0];
var dir = args[1];
Directory.CreateDirectory(dir);

static LwPolyline MakeLp(double bulge, bool closed = false)
{
    var p = new LwPolyline { IsClosed = closed };
    p.Vertices.Add(new LwPolyline.Vertex(new XY(10, 10)) { Bulge = bulge });
    p.Vertices.Add(new LwPolyline.Vertex(new XY(50, 10)));
    p.Vertices.Add(new LwPolyline.Vertex(new XY(50, 40)));
    return p;
}

static XYZ Normalize(XYZ v)
{
    var len = Sqrt(v.X * v.X + v.Y * v.Y + v.Z * v.Z);
    return len > 0 ? new XYZ(v.X / len, v.Y / len, v.Z / len) : new XYZ(0, 0, 1);
}

static void WriteSingle(string path, Entity entity)
{
    var d = new CadDocument();
    d.ModelSpace.Entities.Add(entity);
    using var w = new DwgWriter(path, d);
    w.Write();
}

static void WriteMulti(string path, params Entity[] entities)
{
    var d = new CadDocument();
    foreach (var e in entities)
    {
        d.ModelSpace.Entities.Add(e);
    }
    using var w = new DwgWriter(path, d);
    w.Write();
}

static object[] Pt(XYZ p) => new object[] { p.X, p.Y, p.Z };

static object Describe(Entity e)
{
    object g = e switch
    {
        Line l => new { a = Pt(l.StartPoint), b = Pt(l.EndPoint) },
        Arc a => new { a = Pt(a.Center), r = a.Radius, normal = Pt(a.Normal), start = a.StartAngle, end = a.EndAngle },
        Circle c => new { a = Pt(c.Center), r = c.Radius, normal = Pt(c.Normal) },
        Ellipse el => new
        {
            a = Pt(el.Center),
            axis = Pt(el.MajorAxisEndPoint),
            ratio = el.RadiusRatio,
            normal = Pt(el.Normal),
            start = el.StartParameter,
            end = el.EndParameter
        },
        LwPolyline lp => new
        {
            pts = lp.Vertices.Select(v => new[] { v.Location.X, v.Location.Y, lp.Elevation, v.Bulge }).ToArray(),
            closed = lp.IsClosed,
            normal = Pt(lp.Normal)
        },
        Polyline3D pp => new { pts = pp.Vertices.Select(v => Pt(v.Location)).ToArray() },
        TextEntity t => new { a = Pt(t.InsertPoint), h = t.Height, val = t.Value, rot = t.Rotation },
        MText m => new { a = Pt(m.InsertPoint), h = m.Height, val = m.Value, rot = m.Rotation, normal = Pt(m.Normal) },
        _ => new { }
    };
    return new { type = e.GetType().Name, id = e.Handle.ToString("X"), g };
}

if (mode == "write")
{
    var p3 = new Polyline3D();
    p3.Vertices.Add(new Vertex3D(new XYZ(10, 10, 8)));
    p3.Vertices.Add(new Vertex3D(new XYZ(50, 10, 21)));

    var kinds = new Dictionary<string, Entity>
    {
        ["Line"] = new Line(new XYZ(10, 10, 0), new XYZ(50, 10, 0)),
        ["Arc"] = new Arc { Center = new XYZ(30, 20, 0), Radius = 12, StartAngle = 0, EndAngle = PI },
        ["Circle"] = new Circle { Center = new XYZ(30, 20, 0), Radius = 12 },
        ["Ellipse"] = new Ellipse { Center = new XYZ(30, 20, 0), MajorAxisEndPoint = new XYZ(12, 0, 0), RadiusRatio = 0.4, StartParameter = 0, EndParameter = 2 * PI },
        ["Open"] = MakeLp(0),
        ["Bulge"] = MakeLp(0.25),
        ["Closed"] = MakeLp(0, true),
        ["Text"] = new TextEntity { InsertPoint = new XYZ(10, 10, 0), Height = 2, Value = "Aa" },
        ["MText"] = new MText { InsertPoint = new XYZ(10, 10, 0), Height = 2, Value = "Bb" },
        ["LineZ"] = new Line(new XYZ(10, 10, 8), new XYZ(50, 10, 21)),
        ["Poly3D"] = p3
    };
    foreach (var kv in kinds)
    {
        WriteSingle(Path.Combine(dir, kv.Key + ".dwg"), kv.Value);
    }
}
else if (mode == "write_extended")
{
    var oblique = Normalize(new XYZ(0.6, 0.0, 0.8));

    // Displaced-pivot / non-90 / oblique normal entities
    WriteSingle(Path.Combine(dir, "ExtLine.dwg"), new Line(new XYZ(10, 10, 0), new XYZ(50, 10, 0)));
    WriteSingle(Path.Combine(dir, "ExtArc.dwg"), new Arc { Center = new XYZ(30, 20, 0), Radius = 12, StartAngle = PI / 6, EndAngle = 5 * PI / 6 });
    WriteSingle(Path.Combine(dir, "ExtCircle.dwg"), new Circle { Center = new XYZ(30, 20, 0), Radius = 12 });
    WriteSingle(Path.Combine(dir, "ExtEllipse.dwg"), new Ellipse { Center = new XYZ(30, 20, 0), MajorAxisEndPoint = new XYZ(12, 0, 0), RadiusRatio = 0.4, StartParameter = 0, EndParameter = 2 * PI });
    WriteSingle(Path.Combine(dir, "ExtBulge.dwg"), MakeLp(0.25));

    WriteSingle(Path.Combine(dir, "ObliqueCircle.dwg"), new Circle { Center = new XYZ(30, 20, 5), Radius = 12, Normal = oblique });
    WriteSingle(Path.Combine(dir, "ObliqueArc.dwg"), new Arc { Center = new XYZ(30, 20, 5), Radius = 12, StartAngle = 0, EndAngle = PI / 2, Normal = oblique });
    WriteSingle(Path.Combine(dir, "ObliqueEllipse.dwg"), new Ellipse
    {
        Center = new XYZ(30, 20, 5),
        MajorAxisEndPoint = new XYZ(0, 12, 0),
        RadiusRatio = 0.4,
        Normal = oblique,
        StartParameter = 0,
        EndParameter = 2 * PI
    });

    // Partial intersection / clip cases:
    // Circle at (30,20), r=12 -> spans x=[18, 42]
    WriteSingle(Path.Combine(dir, "ClipCircle.dwg"), new Circle { Center = new XYZ(30, 20, 0), Radius = 12 });
    // Arc at (30,20), r=12, 0..PI -> top semicircle spanning x=[18, 42], y=[20, 32]
    WriteSingle(Path.Combine(dir, "ClipArc.dwg"), new Arc { Center = new XYZ(30, 20, 0), Radius = 12, StartAngle = 0, EndAngle = PI });
    // Multi-entity file with target Ellipse + untouched neighbor Line for neighbor integrity check
    WriteMulti(
        Path.Combine(dir, "NeighborCheck.dwg"),
        new Line(new XYZ(-100, -100, 0), new XYZ(-50, -100, 0)) { Layer = new ACadSharp.Tables.Layer("NEIGHBOR") },
        new Ellipse { Center = new XYZ(30, 20, 0), MajorAxisEndPoint = new XYZ(12, 0, 0), RadiusRatio = 0.4, StartParameter = 0, EndParameter = 2 * PI }
    );
}
else if (mode == "write_plot")
{
    static void AddPlotMarker(BlockRecord blk, double x0, double y0, double w, double h, Layer lyr = null, short colorIdx = 1, double ctrlLen = 100.0, double ctrlOffset = 20.0)
    {
        var pl = new LwPolyline { IsClosed = true, Color = new Color(colorIdx) };
        if (lyr != null) pl.Layer = lyr;
        pl.Vertices.Add(new LwPolyline.Vertex(new XY(x0, y0)));
        pl.Vertices.Add(new LwPolyline.Vertex(new XY(x0 + w, y0)));
        pl.Vertices.Add(new LwPolyline.Vertex(new XY(x0 + w, y0 + h)));
        pl.Vertices.Add(new LwPolyline.Vertex(new XY(x0, y0 + h)));
        blk.Entities.Add(pl);

        var ctrl = new Line(
            new XYZ(x0 + ctrlOffset, y0 + ctrlOffset, 0),
            new XYZ(x0 + ctrlOffset + ctrlLen, y0 + ctrlOffset, 0))
        {
            Color = new Color(colorIdx),
            LineWeight = LineWeightType.W50
        };
        if (lyr != null) ctrl.Layer = lyr;
        blk.Entities.Add(ctrl);

        // Asymmetric L-corner marker to detect rotation unambiguously
        var l1 = new Line(new XYZ(x0 + ctrlOffset * 0.5, y0 + ctrlOffset * 0.5, 0), new XYZ(x0 + ctrlOffset * 0.5, y0 + ctrlOffset * 2.5, 0)) { Color = new Color(5) };
        var l2 = new Line(new XYZ(x0 + ctrlOffset * 0.5, y0 + ctrlOffset * 0.5, 0), new XYZ(x0 + ctrlOffset * 1.5, y0 + ctrlOffset * 0.5, 0)) { Color = new Color(5) };
        if (lyr != null) { l1.Layer = lyr; l2.Layer = lyr; }
        blk.Entities.Add(l1);
        blk.Entities.Add(l2);
    }

    // Main multi-layout suite
    var doc = new CadDocument();
    doc.Header.Version = ACadVersion.AC1027;
    doc.Header.InsUnits = UnitsType.Millimeters;
    var noPlot = new Layer("NOPLOT_TEST") { PlotFlag = false, Color = new Color(3) };
    doc.Layers.Add(noPlot);

    var layWin12 = new Layout("Win_1_2", "*Paper_Space10")
    {
        TabOrder = 1, PaperWidth = 420, PaperHeight = 297,
        PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.Window,
        WindowLowerLeftX = 0, WindowLowerLeftY = 0, WindowUpperLeftX = 400, WindowUpperLeftY = 300,
        Flags = PlotFlags.PlotCentered | PlotFlags.PrintLineweights,
        ScaledFit = ScaledType.ScaledToFit, // trap: UseStandardScale is OFF, so 1:2 must win!
        NumeratorScale = 1.0, DenominatorScale = 2.0,
        PaperSize = "ISO_A3_(420.00_x_297.00_MM)"
    };
    doc.Layouts.Add(layWin12); layWin12.UpdatePaperViewport();
    AddPlotMarker(layWin12.AssociatedBlock, 0, 0, 400, 300);
    // Distinctive 274 mm horizontal line on non-plottable layer (at 1:2 = 137 mm; must NOT appear in PDF!)
    layWin12.AssociatedBlock.Entities.Add(new Line(new XYZ(50, 150, 0), new XYZ(324, 150, 0)) { Layer = noPlot, Color = new Color(3) });

    var layWinFit = new Layout("Win_Fit", "*Paper_Space11")
    {
        TabOrder = 2, PaperWidth = 420, PaperHeight = 297,
        PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.Window,
        WindowLowerLeftX = 0, WindowLowerLeftY = 0, WindowUpperLeftX = 400, WindowUpperLeftY = 300,
        Flags = PlotFlags.PlotCentered | PlotFlags.UseStandardScale | PlotFlags.PrintLineweights,
        ScaledFit = ScaledType.ScaledToFit,
        PaperSize = "ISO_A3_(420.00_x_297.00_MM)"
    };
    doc.Layouts.Add(layWinFit); layWinFit.UpdatePaperViewport();
    AddPlotMarker(layWinFit.AssociatedBlock, 0, 0, 400, 300);

    var layLayout11 = new Layout("Layout_1_1", "*Paper_Space12")
    {
        TabOrder = 3, PaperWidth = 420, PaperHeight = 297,
        PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
        NumeratorScale = 1.0, DenominatorScale = 1.0,
        PaperSize = "ISO_A3_(420.00_x_297.00_MM)"
    };
    doc.Layouts.Add(layLayout11); layLayout11.UpdatePaperViewport();
    AddPlotMarker(layLayout11.AssociatedBlock, 0, 0, 420, 297);

    var layCtbRed = new Layout("CTB_Red", "*Paper_Space13")
    {
        TabOrder = 4, PaperWidth = 210, PaperHeight = 297,
        PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
        StyleSheet = "w2_qa_red_thick.ctb", NumeratorScale = 1.0, DenominatorScale = 1.0,
        PaperSize = "ISO_A4_(210.00_x_297.00_MM)"
    };
    doc.Layouts.Add(layCtbRed); layCtbRed.UpdatePaperViewport();
    AddPlotMarker(layCtbRed.AssociatedBlock, 0, 0, 210, 297, colorIdx: 1);

    var layCtbBlue = new Layout("CTB_Blue", "*Paper_Space14")
    {
        TabOrder = 5, PaperWidth = 210, PaperHeight = 297,
        PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
        StyleSheet = "w2_qa_blue_thin.ctb", NumeratorScale = 1.0, DenominatorScale = 1.0,
        PaperSize = "ISO_A4_(210.00_x_297.00_MM)"
    };
    doc.Layouts.Add(layCtbBlue); layCtbBlue.UpdatePaperViewport();
    AddPlotMarker(layCtbBlue.AssociatedBlock, 0, 0, 210, 297, colorIdx: 1);

    var layCustom = new Layout("Custom_420x1200", "*Paper_Space15")
    {
        TabOrder = 6, PaperWidth = 420, PaperHeight = 1200,
        PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
        NumeratorScale = 1.0, DenominatorScale = 1.0,
        PaperSize = "Custom_(420.00_x_1200.00_MM)"
    };
    doc.Layouts.Add(layCustom); layCustom.UpdatePaperViewport();
    AddPlotMarker(layCustom.AssociatedBlock, 0, 0, 420, 1200);

    var layRot180 = new Layout("Rot_180", "*Paper_Space16")
    {
        TabOrder = 7, PaperWidth = 210, PaperHeight = 297,
        PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
        PaperRotation = PlotRotation.Degrees180,
        NumeratorScale = 1.0, DenominatorScale = 1.0,
        PaperSize = "ISO_A4_(210.00_x_297.00_MM)"
    };
    doc.Layouts.Add(layRot180); layRot180.UpdatePaperViewport();
    AddPlotMarker(layRot180.AssociatedBlock, 0, 0, 210, 297);

    var layInch = new Layout("Inch_Win", "*Paper_Space17")
    {
        TabOrder = 8, PaperWidth = 11.0, PaperHeight = 8.5,
        PaperUnits = PlotPaperUnits.Inches, PlotType = PlotType.Window,
        WindowLowerLeftX = 0, WindowLowerLeftY = 0, WindowUpperLeftX = 10, WindowUpperLeftY = 6,
        Flags = PlotFlags.PlotCentered | PlotFlags.PrintLineweights,
        NumeratorScale = 1.0, DenominatorScale = 2.0,
        PaperSize = "ANSI_A_(11.00_x_8.50_Inches)"
    };
    doc.Layouts.Add(layInch); layInch.UpdatePaperViewport();
    // 4.0 drawing units at 1 inch = 2 units -> 2.0 in = 50.8 mm
    layInch.AssociatedBlock.Entities.Add(new Line(new XYZ(1, 2, 0), new XYZ(5, 2, 0)) { Color = new Color(1), LineWeight = LineWeightType.W50 });
    layInch.AssociatedBlock.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)) { Color = new Color(5) });

    using (var w = new DwgWriter(Path.Combine(dir, "w2_qa_plot.dwg"), doc)) w.Write();

    // Strict-mode refusal fixtures
    static void WriteStrictDwg(string outPath, Action<Layout> cfg)
    {
        var d = new CadDocument();
        d.Header.Version = ACadVersion.AC1027;
        d.Header.InsUnits = UnitsType.Millimeters;
        var lay = new Layout("StrictTest", "*Paper_Space10")
        {
            TabOrder = 1, PaperWidth = 210, PaperHeight = 297,
            PaperUnits = PlotPaperUnits.Millimeters, PlotType = PlotType.LayoutInformation,
            NumeratorScale = 1.0, DenominatorScale = 1.0,
            PaperSize = "ISO_A4_(210.00_x_297.00_MM)"
        };
        cfg(lay);
        d.Layouts.Add(lay); lay.UpdatePaperViewport();
        lay.AssociatedBlock.Entities.Add(new Line(new XYZ(10, 10, 0), new XYZ(110, 10, 0)) { Color = new Color(1) });
        using var w = new DwgWriter(outPath, d);
        w.Write();
    }

    WriteStrictDwg(Path.Combine(dir, "w2_strict_view.dwg"), l => l.PlotType = PlotType.View);
    WriteStrictDwg(Path.Combine(dir, "w2_strict_missing_ctb.dwg"), l => l.StyleSheet = "nonexistent_required_qa.ctb");
    WriteStrictDwg(Path.Combine(dir, "w2_strict_stb.dwg"), l => l.StyleSheet = "w2_qa_named.stb");
}
else if (mode != "read")
{
    Console.Error.WriteLine($"Unknown mode: {mode}");
    return 3;
}

var rows = new Dictionary<string, object>();
foreach (var f in Directory.GetFiles(dir, "*.dwg").OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
{
    try
    {
        var doc = DwgReader.Read(f);
        rows[Path.GetFileName(f)] = doc.ModelSpace.Entities.Select(Describe).ToArray();
    }
    catch (Exception ex)
    {
        rows[Path.GetFileName(f)] = new { read_error = ex.Message };
    }
}
File.WriteAllText(Path.Combine(dir, "readback.json"), JsonSerializer.Serialize(rows));
return 0;
