using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using CSMath;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// CAD11 parametric CAD symbol builder with named anchors and coupled dependent dimensions:
    /// parameter changes rebuild block geometry, update insert attributes, and recompute linked dimensions.
    /// Explicitly rejects unsupported entities rather than silently exploding them to raw line segments.
    /// </summary>
    internal sealed class ParametricSymbolInstance
    {
        public string BlockName;
        public XY Origin;
        public double Width;
        public double Height;
        public double Flange;
        public double DimOffset;
        public double Scale;
        public Insert BlockInsert;
        public DimensionAligned WidthDimension;
        public DimensionAligned HeightDimension;
        public Dictionary<string, XY> Anchors = new Dictionary<string, XY>(StringComparer.OrdinalIgnoreCase);
    }

    internal readonly struct EntitySupportResult
    {
        internal readonly bool Supported;
        internal readonly string Reason;

        internal EntitySupportResult(bool supported, string reason)
        {
            Supported = supported;
            Reason = reason;
        }
    }

    internal static class ParametricSymbolEngine
    {
        public static ParametricSymbolInstance CreateEquipmentUnit(
            CadDocument doc,
            BlockRecord targetBlock,
            string symbolName,
            XY origin,
            double width,
            double height,
            double flange,
            double scale = 50.0,
            double dimOffset = 0.0)
        {
            if (doc == null || targetBlock == null)
                throw new ArgumentNullException(nameof(doc));
            if (string.IsNullOrWhiteSpace(symbolName))
                throw new ArgumentException("Имя параметрического символа обязательно.");
            if (width <= 1e-4 || height <= 1e-4 || flange < 0)
                throw new ArgumentException("Габариты параметрического символа должны быть положительными.");

            double mmPerUnit = Math.Max(1e-6, DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0);
            double unitsPerMm = 1.0 / mmPerUnit;
            double effOffset = dimOffset > 0 ? dimOffset : Math.Max(8.0 * scale * unitsPerMm, Math.Min(width, height) * 0.35);

            var blk = doc.BlockRecords.FirstOrDefault(b => b != null && b.Name.Equals(symbolName, StringComparison.OrdinalIgnoreCase));
            if (blk == null)
            {
                blk = new BlockRecord(symbolName);
                doc.BlockRecords.Add(blk);
            }

            PopulateSymbolBlock(doc, blk, width, height, flange);

            var ins = new Insert(blk)
            {
                InsertPoint = new XYZ(origin.X, origin.Y, 0),
                Layer = GostStandards.EnsureLayer(doc, "Оборудование", 3, 0.35)
            };
            AttachParamAttributes(doc, ins, blk, width, height, flange);
            targetBlock.Entities.Add(ins);

            var dimStyle = GostStandards.EnsureGostDimStyle(doc, scale);
            var dimLayer = GostStandards.EnsureLayer(doc, "Размеры", 7, 0.18);

            var dimW = new DimensionAligned
            {
                FirstPoint = new XYZ(origin.X - width * 0.5, origin.Y - height * 0.5, 0),
                SecondPoint = new XYZ(origin.X + width * 0.5, origin.Y - height * 0.5, 0),
                DefinitionPoint = new XYZ(origin.X + width * 0.5, origin.Y - height * 0.5 - effOffset, 0),
                Style = dimStyle,
                Layer = dimLayer
            };
            var dimH = new DimensionAligned
            {
                FirstPoint = new XYZ(origin.X + width * 0.5, origin.Y - height * 0.5, 0),
                SecondPoint = new XYZ(origin.X + width * 0.5, origin.Y + height * 0.5, 0),
                DefinitionPoint = new XYZ(origin.X + width * 0.5 + effOffset, origin.Y + height * 0.5, 0),
                Style = dimStyle,
                Layer = dimLayer
            };
            PrimitiveBuilder.FinalizeDimension(doc, dimW, scale);
            PrimitiveBuilder.FinalizeDimension(doc, dimH, scale);
            targetBlock.Entities.Add(dimW);
            targetBlock.Entities.Add(dimH);

            var instance = new ParametricSymbolInstance
            {
                BlockName = symbolName,
                Origin = origin,
                Width = width,
                Height = height,
                Flange = flange,
                DimOffset = effOffset,
                Scale = scale,
                BlockInsert = ins,
                WidthDimension = dimW,
                HeightDimension = dimH
            };
            RefreshAnchors(instance);
            return instance;
        }

        public static void UpdateParameters(
            CadDocument doc,
            ParametricSymbolInstance instance,
            double newWidth,
            double newHeight,
            double newFlange)
        {
            if (doc == null || instance == null || instance.BlockInsert?.Block == null)
                throw new ArgumentNullException(nameof(instance));
            if (newWidth <= 1e-4 || newHeight <= 1e-4 || newFlange < 0)
                throw new ArgumentException("Новые параметры символа должны быть положительными.");

            instance.Width = newWidth;
            instance.Height = newHeight;
            instance.Flange = newFlange;

            PopulateSymbolBlock(doc, instance.BlockInsert.Block, newWidth, newHeight, newFlange);
            AttachParamAttributes(doc, instance.BlockInsert, instance.BlockInsert.Block, newWidth, newHeight, newFlange);

            if (instance.WidthDimension != null)
            {
                instance.WidthDimension.FirstPoint = new XYZ(instance.Origin.X - newWidth * 0.5, instance.Origin.Y - newHeight * 0.5, 0);
                instance.WidthDimension.SecondPoint = new XYZ(instance.Origin.X + newWidth * 0.5, instance.Origin.Y - newHeight * 0.5, 0);
                instance.WidthDimension.DefinitionPoint = new XYZ(instance.Origin.X + newWidth * 0.5, instance.Origin.Y - newHeight * 0.5 - instance.DimOffset, 0);
                PrimitiveBuilder.FinalizeDimension(doc, instance.WidthDimension, instance.Scale);
            }
            if (instance.HeightDimension != null)
            {
                instance.HeightDimension.FirstPoint = new XYZ(instance.Origin.X + newWidth * 0.5, instance.Origin.Y - newHeight * 0.5, 0);
                instance.HeightDimension.SecondPoint = new XYZ(instance.Origin.X + newWidth * 0.5, instance.Origin.Y + newHeight * 0.5, 0);
                instance.HeightDimension.DefinitionPoint = new XYZ(instance.Origin.X + newWidth * 0.5 + instance.DimOffset, instance.Origin.Y + newHeight * 0.5, 0);
                PrimitiveBuilder.FinalizeDimension(doc, instance.HeightDimension, instance.Scale);
            }

            RefreshAnchors(instance);
        }

        public static EntitySupportResult ValidateNativeEntitySupport(Entity entity)
        {
            if (entity == null)
                return new EntitySupportResult(false, "Пустая сущность.");
            if (entity is Line || entity is Arc || entity is Circle || entity is LwPolyline ||
                entity is Ellipse || entity is TextEntity || entity is MText ||
                entity is Insert || entity is Dimension || entity is TableEntity)
            {
                return new EntitySupportResult(true, null);
            }
            return new EntitySupportResult(false,
                $"Неподдерживаемый параметрическим движком тип сущности '{entity.ObjectType}' — отказ без скрытой замены на набор отрезков.");
        }

        private static void PopulateSymbolBlock(CadDocument doc, BlockRecord blk, double width, double height, double flange)
        {
            // Keep attribute definitions if present, clear geometric primitives
            var attrDefs = blk.Entities.OfType<AttributeDefinition>().ToList();
            blk.Entities.Clear();

            double hw = width * 0.5;
            double hh = height * 0.5;
            var body = new LwPolyline { IsClosed = true };
            body.Vertices.Add(new LwPolyline.Vertex(new XY(-hw, -hh)));
            body.Vertices.Add(new LwPolyline.Vertex(new XY(hw, -hh)));
            body.Vertices.Add(new LwPolyline.Vertex(new XY(hw, hh)));
            body.Vertices.Add(new LwPolyline.Vertex(new XY(-hw, hh)));
            blk.Entities.Add(body);

            if (flange > 1e-4)
            {
                double fw = Math.Min(hh * 0.85, flange);
                blk.Entities.Add(new Line(new XYZ(-hw - flange, -fw, 0), new XYZ(-hw - flange, fw, 0)));
                blk.Entities.Add(new Line(new XYZ(-hw - flange, 0, 0), new XYZ(-hw, 0, 0)));
                blk.Entities.Add(new Line(new XYZ(hw + flange, -fw, 0), new XYZ(hw + flange, fw, 0)));
                blk.Entities.Add(new Line(new XYZ(hw, 0, 0), new XYZ(hw + flange, 0, 0)));
            }

            foreach (var ad in attrDefs)
                blk.Entities.Add(ad);
        }

        private static void AttachParamAttributes(CadDocument doc, Insert ins, BlockRecord blk, double width, double height, double flange)
        {
            ins.Attributes.Clear();
            foreach (var oldAd in blk.Entities.OfType<AttributeDefinition>().ToList())
                blk.Entities.Remove(oldAd);

            var vals = new (string tag, string val, double yOff)[]
            {
                ("WIDTH", width.ToString("0.###", CultureInfo.InvariantCulture), 0.0),
                ("HEIGHT", height.ToString("0.###", CultureInfo.InvariantCulture), -height * 0.15),
                ("FLANGE", flange.ToString("0.###", CultureInfo.InvariantCulture), -height * 0.30)
            };

            foreach (var (tag, val, yOff) in vals)
            {
                var ad = new AttributeDefinition
                {
                    Tag = tag,
                    Value = val,
                    Height = Math.Max(1.0, Math.Min(height * 0.15, 250.0)),
                    InsertPoint = new XYZ(0, yOff, 0),
                    IsInvisible = true
                };
                blk.Entities.Add(ad);

                ins.Attributes.Add(new AttributeEntity
                {
                    Tag = tag,
                    Value = val,
                    Height = ad.Height,
                    InsertPoint = new XYZ(ins.InsertPoint.X, ins.InsertPoint.Y + yOff, 0),
                    IsInvisible = true
                });
            }
        }

        public static Insert CreateStandardSymbol(
            CadDocument doc,
            BlockRecord targetBlock,
            string roleOrSymbolName,
            Core.DrawingStandardProfile profile,
            XY origin,
            double scale = 50.0,
            double xScale = 0.0,
            double yScale = 0.0,
            double rotationDeg = 0.0,
            string layerName = null,
            Dictionary<string, string> attributes = null)
        {
            if (doc == null || targetBlock == null)
                throw new ArgumentNullException(nameof(doc));
            if (string.IsNullOrWhiteSpace(roleOrSymbolName))
                throw new ArgumentException("Роль или имя стандартного символа обязательны.", nameof(roleOrSymbolName));
            if (scale <= 1e-4)
                throw new ArgumentException("Масштаб стандартного символа должен быть положительным.", nameof(scale));

            var blk = GostSymbols.EnsureProfileSymbolBlock(doc, roleOrSymbolName, profile);
            if (blk == null)
            {
                throw new ArgumentException(
                    $"Стандартный параметрический символ '{roleOrSymbolName}' не найден (скрытая подмена запрещена).",
                    nameof(roleOrSymbolName));
            }

            var lyr = GostStandards.EnsureLayer(doc, string.IsNullOrWhiteSpace(layerName) ? "Оборудование" : layerName.Trim(), 7, 0.25);
            double sx = Math.Abs(xScale) > 1e-4 ? xScale : scale;
            double sy = Math.Abs(yScale) > 1e-4 ? yScale : scale;
            double rotRad = Spatial.GeometryMath2D.DegToRad(rotationDeg);
            var ins = GostSymbols.CreateBlockInsert(blk, new XYZ(origin.X, origin.Y, 0), lyr, sx, sy, rotRad, attributes);
            targetBlock.Entities.Add(ins);
            return ins;
        }

        private static void RefreshAnchors(ParametricSymbolInstance inst)
        {
            inst.Anchors.Clear();
            double hw = inst.Width * 0.5;
            double hh = inst.Height * 0.5;
            XY o = inst.Origin;
            inst.Anchors["CENTER"] = o;
            inst.Anchors["LEFT_PORT"] = new XY(o.X - hw - inst.Flange, o.Y);
            inst.Anchors["RIGHT_PORT"] = new XY(o.X + hw + inst.Flange, o.Y);
            inst.Anchors["TOP_LEFT"] = new XY(o.X - hw, o.Y + hh);
            inst.Anchors["TOP_RIGHT"] = new XY(o.X + hw, o.Y + hh);
            inst.Anchors["BOTTOM_LEFT"] = new XY(o.X - hw, o.Y - hh);
            inst.Anchors["BOTTOM_RIGHT"] = new XY(o.X + hw, o.Y - hh);
        }
    }
}
