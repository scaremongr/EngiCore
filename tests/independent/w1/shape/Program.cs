using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.IO;
using CSMath;
using System.Text.Json;
using static System.Math;

if (args.Length < 2)
{
    Console.Error.WriteLine("Usage: shape <write|write_extended|read> <dir>");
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
