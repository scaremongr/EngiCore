using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder.Macros
{
    /// <summary>
    /// Generates SPDS building coordination grids (GOST R 21.101-2020) with:
    /// - Vertical numbered axes (1, 2, 3...) and horizontal Russian lettered axes (А, Б, В... skipping forbidden letters);
    /// - Dash-dot CENTER axis lines with calibrated extensions beyond outer grid lines;
    /// - Attributed Ø10 mm axis circles (SPDS_AXIS_BUBBLE);
    /// - Two-tier automatic SPDS dimension chains (inter-axis steps + overall span).
    /// </summary>
    internal static class SpdsGridGenerator
    {
        public sealed class GridAxisInfo
        {
            public string Label;
            public double Position;
        }

        public static List<Entity> Generate(
            CadDocument doc,
            BlockRecord targetBlock,
            JObject spec,
            double modelScale = 100.0,
            Dictionary<string, double> outXAxes = null,
            Dictionary<string, double> outYAxes = null)
        {
            var created = new List<Entity>();
            if (doc == null || targetBlock == null || spec == null) return created;

            double scale = Math.Max(1.0, GostStandards.ParseScaleDenominator(spec["scale"], modelScale));
            var origin = PrimitiveBuilder.ParseXY(spec["origin"]);
            bool bothSides = spec.Value<bool?>("both_sides") ?? false;
            bool includeDims = spec.Value<bool?>("include_dimensions") ?? true;

            var xAxes = ParseAxes(spec["x_axes"], spec["x_spacings"] ?? spec["x_steps"], origin.X, isLetter: false);
            var yAxes = ParseAxes(spec["y_axes"], spec["y_spacings"] ?? spec["y_steps"], origin.Y, isLetter: true);

            if (xAxes.Count == 0 && yAxes.Count == 0) return created;
            if (xAxes.Count == 0) xAxes.Add(new GridAxisInfo { Label = "1", Position = origin.X });
            if (yAxes.Count == 0) yAxes.Add(new GridAxisInfo { Label = "А", Position = origin.Y });

            xAxes.Sort((a, b) => a.Position.CompareTo(b.Position));
            yAxes.Sort((a, b) => a.Position.CompareTo(b.Position));

            if (outXAxes != null)
                foreach (var a in xAxes) outXAxes[a.Label] = a.Position;
            if (outYAxes != null)
                foreach (var a in yAxes) outYAxes[a.Label] = a.Position;

            double minX = xAxes.First().Position;
            double maxX = xAxes.Last().Position;
            double minY = yAxes.First().Position;
            double maxY = yAxes.Last().Position;

            // Extension length beyond outer grid lines (accommodates 2 dimension tiers + bubble radius 5 mm)
            double extWithBubble = (includeDims ? 28.0 : 14.0) * scale;
            double extPlain = 5.0 * scale;
            double bubbleRadius = 5.0 * scale;

            var lyrAxes = GostStandards.EnsureLayer(doc, spec.Value<string>("layer") ?? "СПДС_Оси", 1, 0.18, "CENTER");
            var lyrDims = GostStandards.EnsureLayer(doc, "СПДС_Размеры", 8, 0.18, "Continuous");
            var bubbleBlk = GostSymbols.EnsureSymbolBlock(doc, "SPDS_AXIS_BUBBLE");

            void Emit(Entity e)
            {
                if (e == null) return;
                targetBlock.Entities.Add(e);
                created.Add(e);
            }

            // 1. Vertical X-axes (1, 2, 3...)
            foreach (var ax in xAxes)
            {
                double yBotEnd = minY - extWithBubble;
                double yTopEnd = maxY + (bothSides ? extWithBubble : extPlain);

                Emit(new Line(new XYZ(ax.Position, yBotEnd, 0), new XYZ(ax.Position, yTopEnd, 0))
                {
                    Layer = lyrAxes,
                    LineTypeScale = scale
                });

                if (bubbleBlk != null)
                {
                    Emit(GostSymbols.CreateBlockInsert(
                        bubbleBlk,
                        new XYZ(ax.Position, yBotEnd - bubbleRadius, 0),
                        lyrAxes, scale, scale, 0.0,
                        new Dictionary<string, string> { ["AXIS"] = ax.Label }));

                    if (bothSides)
                    {
                        Emit(GostSymbols.CreateBlockInsert(
                            bubbleBlk,
                            new XYZ(ax.Position, yTopEnd + bubbleRadius, 0),
                            lyrAxes, scale, scale, 0.0,
                            new Dictionary<string, string> { ["AXIS"] = ax.Label }));
                    }
                }
            }

            // 2. Horizontal Y-axes (А, Б, В...)
            foreach (var ay in yAxes)
            {
                double xLeftEnd = minX - extWithBubble;
                double xRightEnd = maxX + (bothSides ? extWithBubble : extPlain);

                Emit(new Line(new XYZ(xLeftEnd, ay.Position, 0), new XYZ(xRightEnd, ay.Position, 0))
                {
                    Layer = lyrAxes,
                    LineTypeScale = scale
                });

                if (bubbleBlk != null)
                {
                    Emit(GostSymbols.CreateBlockInsert(
                        bubbleBlk,
                        new XYZ(xLeftEnd - bubbleRadius, ay.Position, 0),
                        lyrAxes, scale, scale, 0.0,
                        new Dictionary<string, string> { ["AXIS"] = ay.Label }));

                    if (bothSides)
                    {
                        Emit(GostSymbols.CreateBlockInsert(
                            bubbleBlk,
                            new XYZ(xRightEnd + bubbleRadius, ay.Position, 0),
                            lyrAxes, scale, scale, 0.0,
                            new Dictionary<string, string> { ["AXIS"] = ay.Label }));
                    }
                }
            }

            // 3. Automatic 2-tier SPDS dimension chains along bottom (X) and left (Y)
            if (includeDims)
            {
                var dimStyle = GostStandards.EnsureGostDimStyle(doc, scale);

                void EmitDim(DimensionLinear dl)
                {
                    PrimitiveBuilder.FinalizeDimension(doc, dl, scale, lyrDims);
                    Emit(dl);
                }

                if (xAxes.Count >= 2)
                {
                    double yTier1 = minY - 11.0 * scale;
                    double yTier2 = minY - 19.0 * scale;

                    for (int i = 0; i < xAxes.Count - 1; i++)
                    {
                        EmitDim(new DimensionLinear
                        {
                            FirstPoint = new XYZ(xAxes[i].Position, minY, 0),
                            SecondPoint = new XYZ(xAxes[i + 1].Position, minY, 0),
                            DefinitionPoint = new XYZ(xAxes[i + 1].Position, yTier1, 0),
                            Rotation = 0.0,
                            Style = dimStyle,
                            Layer = lyrDims
                        });
                    }

                    if (xAxes.Count >= 3)
                    {
                        EmitDim(new DimensionLinear
                        {
                            FirstPoint = new XYZ(minX, minY, 0),
                            SecondPoint = new XYZ(maxX, minY, 0),
                            DefinitionPoint = new XYZ(maxX, yTier2, 0),
                            Rotation = 0.0,
                            Style = dimStyle,
                            Layer = lyrDims
                        });
                    }
                }

                if (yAxes.Count >= 2)
                {
                    double xTier1 = minX - 11.0 * scale;
                    double xTier2 = minX - 19.0 * scale;

                    for (int i = 0; i < yAxes.Count - 1; i++)
                    {
                        EmitDim(new DimensionLinear
                        {
                            FirstPoint = new XYZ(minX, yAxes[i].Position, 0),
                            SecondPoint = new XYZ(minX, yAxes[i + 1].Position, 0),
                            DefinitionPoint = new XYZ(xTier1, yAxes[i + 1].Position, 0),
                            Rotation = Math.PI * 0.5,
                            Style = dimStyle,
                            Layer = lyrDims
                        });
                    }

                    if (yAxes.Count >= 3)
                    {
                        EmitDim(new DimensionLinear
                        {
                            FirstPoint = new XYZ(minX, minY, 0),
                            SecondPoint = new XYZ(minX, maxY, 0),
                            DefinitionPoint = new XYZ(xTier2, maxY, 0),
                            Rotation = Math.PI * 0.5,
                            Style = dimStyle,
                            Layer = lyrDims
                        });
                    }
                }
            }

            return created;
        }

        private static List<GridAxisInfo> ParseAxes(JToken explicitTok, JToken spacingsTok, double startCoord, bool isLetter)
        {
            var list = new List<GridAxisInfo>();

            if (explicitTok is JArray expArr && expArr.Count > 0)
            {
                int idx = 0;
                foreach (var item in expArr)
                {
                    string defLbl = isLetter
                        ? GostStandards.GetSpdsAxisLetter(idx)
                        : (idx + 1).ToString(CultureInfo.InvariantCulture);

                    if (item is JObject obj)
                    {
                        list.Add(new GridAxisInfo
                        {
                            Label = (obj.Value<string>("label") ?? obj.Value<string>("name") ?? defLbl).Trim(),
                            Position = PrimitiveBuilder.ToDouble(obj["pos"] ?? obj["coord"] ?? obj["x"] ?? obj["y"])
                        });
                    }
                    else
                    {
                        list.Add(new GridAxisInfo
                        {
                            Label = defLbl,
                            Position = PrimitiveBuilder.ToDouble(item)
                        });
                    }
                    idx++;
                }
                return list;
            }

            if (spacingsTok is JArray spArr && spArr.Count > 0)
            {
                double cur = startCoord;
                list.Add(new GridAxisInfo
                {
                    Label = isLetter ? GostStandards.GetSpdsAxisLetter(0) : "1",
                    Position = cur
                });

                for (int i = 0; i < spArr.Count; i++)
                {
                    cur += PrimitiveBuilder.ToDouble(spArr[i]);
                    list.Add(new GridAxisInfo
                    {
                        Label = isLetter
                            ? GostStandards.GetSpdsAxisLetter(i + 1)
                            : (i + 2).ToString(CultureInfo.InvariantCulture),
                        Position = cur
                    });
                }
            }

            return list;
        }
    }
}
