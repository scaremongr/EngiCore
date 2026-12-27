#include "engineering/AiIfcStepFile.h"

#include <array>

namespace {

struct SchemaRow
{
    int ifc2x3;
    int ifc4;
    int ifc4x3;
    const char *names; // without the IFC prefix
};

// Number of explicit attributes per entity from the EXPRESS schemas IFC2X3 TC1, IFC4 ADD2 TC1 and IFC4X3 ADD2
// (listed with the schema module of IfcOpenShell). -1: not in the schema, 0: abstract.
const SchemaRow kRows[] = {
    {-1, -1, 0,
     "AlignmentParameterSegment DirectrixCurveSweptAreaSolid FacilityPart GeotechnicalAssembly GeotechnicalElement "
     "OffsetCurve PositioningElement SectionedSolid Segment Spiral TransportationDevice TransportationDeviceType"},
    {-1, -1, 2,
     "Clothoid TextureCoordinateIndices WellKnownText"},
    {-1, -1, 3,
     "Axis2PlacementLinear CosineSpiral LinearPlacement OffsetCurveByDistances SectionedSolidHorizontal "
     "SectionedSurface TextureCoordinateIndicesWithVoids"},
    {-1, -1, 4,
     "GradientCurve IndexedPolygonalTextureMap PolynomialCurve SecondOrderPolynomialSpiral SegmentedReferenceCurve "
     "SineSpiral"},
    {-1, -1, 5,
     "CurveSegment PointByDistanceExpression QuantityNumber RigidOperation ThirdOrderPolynomialSpiral"},
    {-1, -1, 6,
     "DirectrixDerivedReferenceSweptAreaSolid GeographicCRS RelAdheresToElement RelAssociatesProfileDef RelPositions "
     "TriangulatedIrregularNetwork"},
    {-1, -1, 7,
     "AlignmentHorizontal AlignmentVertical BuiltSystem LinearElement LinearPositioningElement OpenCrossProfileDef"},
    {-1, -1, 8,
     "Alignment AlignmentCant AlignmentSegment Borehole BuiltElement DeepFoundation EarthworksElement Geomodel "
     "Geoslice Referent"},
    {-1, -1, 9,
     "AlignmentCantSegment AlignmentHorizontalSegment AlignmentVerticalSegment Bearing BuiltElementType "
     "CaissonFoundation ConveyorSegment Course DeepFoundationType DistributionBoard EarthworksCut EarthworksFill "
     "ElectricFlowTreatmentDevice Facility GeotechnicalStratum ImpactProtectionDevice Kerb LiquidTerminal "
     "MobileTelecommunicationsAppliance MooringDevice NavigationElement Pavement Rail ReinforcedSoil "
     "SeventhOrderPolynomialSpiral Sign Signal TrackElement Vehicle VibrationDamper"},
    {-1, -1, 10,
     "BearingType Bridge CaissonFoundationType ConveyorSegmentType CourseType DistributionBoardType "
     "ElectricFlowTreatmentDeviceType ImpactProtectionDeviceType KerbType LiquidTerminalType MarineFacility "
     "MobileTelecommunicationsApplianceType MooringDeviceType NavigationElementType PavementType RailType Railway Road "
     "SignType SignalType TendonConduit TendonConduitType TrackElementType VehicleType VibrationDamperType"},
    {-1, -1, 11,
     "BridgePart FacilityPartCommon MapConversionScaled MarinePart RailwayPart RoadPart"},
    {-1, 0, 0,
     "BSplineSurface CartesianPointList ConstructionResourceType Context CoordinateOperation CoordinateReferenceSystem "
     "ExtendedProperties ExternalInformation ExternalSpatialStructureElement IndexedTextureMap MaterialDefinition "
     "MaterialUsageDefinition PreDefinedProperties PreDefinedPropertySet PresentationItem PropertyAbstraction "
     "PropertyTemplate PropertyTemplateDefinition QuantitySet ReinforcingElementType ResourceLevelRelationship "
     "SchedulingTime SpatialElement SpatialElementType StructuralLoadOrResult TessellatedFaceSet TessellatedItem "
     "TypeProcess TypeResource"},
    {-1, 1, 1,
     "AdvancedBrep ColourRgbList IndexedPolygonalFace TextureVertexList"},
    {-1, 1, 2,
     "CartesianPointList2D CartesianPointList3D"},
    {-1, 2, 2,
     "AdvancedBrepWithVoids BoundaryCurve CompositeCurveOnSurface ConnectionVolumeGeometry CylindricalSurface "
     "IndexedPolygonalFaceWithVoids OuterBoundaryCurve Pcurve SphericalSurface TimePeriod"},
    {-1, 3, 3,
     "AdvancedFace CurveBoundedSurface IndexedPolyCurve IntersectionCurve MaterialConstituentSet "
     "MaterialProfileSetUsage SeamCurve StructuralLoadConfiguration SurfaceCurve ToroidalSurface"},
    {-1, 4, 4,
     "ExternalReferenceRelationship IndexedColourMap IndexedTriangleTextureMap MaterialProfileSet PolygonalFaceSet "
     "ReparametrisedCompositeCurveSegment ResourceApprovalRelationship ResourceConstraintRelationship "
     "SurfaceReinforcementArea"},
    {-1, 5, 5,
     "ConversionBasedUnitWithOffset ExtrudedAreaSolidTapered LagTime MaterialConstituent "
     "MaterialProfileSetUsageTapering MaterialRelationship MirroredProfileDef Reference RevolvedAreaSolidTapered "
     "TableColumn TriangulatedFaceSet"},
    {-1, 6, 6,
     "FixedReferenceSweptAreaSolid MaterialProfile RelDeclares RelDefinesByObject RelDefinesByTemplate "
     "SweptDiskSolidPolygonal WorkTime"},
    {-1, 7, 7,
     "BuildingSystem ComplexPropertyTemplate DistributionCircuit DistributionSystem EventTime "
     "MaterialProfileWithOffsets ProjectedCRS PropertySetTemplate"},
    {-1, 8, 8,
     "BSplineCurveWithKnots CivilElement MapConversion RecurrencePattern RelAssignsToGroupByFactor"},
    {-1, 9, -1,
     "BeamStandardCase ColumnStandardCase MemberStandardCase OpeningStandardCase PlateStandardCase SlabElementedCase "
     "SlabStandardCase WallElementedCase"},
    {-1, 9, 9,
     "Actuator AirTerminal AirTerminalBox AirToAirHeatRecovery Alarm AudioVisualAppliance Boiler Burner "
     "CableCarrierFitting CableCarrierSegment CableFitting CableSegment Chiller Chimney CivilElementType Coil "
     "CommunicationsAppliance Compressor Condenser Controller CooledBeam CoolingTower Damper DuctFitting DuctSegment "
     "DuctSilencer ElectricAppliance ElectricDistributionBoard ElectricFlowStorageDevice ElectricGenerator "
     "ElectricMotor ElectricTimeControl Engine EvaporativeCooler Evaporator ExternalSpatialElement Fan Filter "
     "FireSuppressionTerminal FlowInstrument FlowMeter Furniture GeographicElement HeatExchanger Humidifier "
     "Interceptor JunctionBox Lamp LightFixture MaterialLayerWithOffsets MedicalDevice MotorConnection Outlet "
     "PipeFitting PipeSegment ProjectLibrary ProtectiveDevice ProtectiveDeviceTrippingUnit Pump "
     "RationalBSplineCurveWithKnots SanitaryTerminal Sensor ShadingDevice SolarDevice SpaceHeater SpatialZone "
     "StackTerminal SurfaceFeature SwitchingDevice SystemFurnitureElement Tank Transformer TubeBundle "
     "UnitaryControlElement UnitaryEquipment Valve VibrationIsolator VoidingFeature WasteTerminal WorkCalendar"},
    {-1, 9, 10,
     "RelInterferesElements"},
    {-1, 10, 10,
     "AudioVisualApplianceType BuildingElementPartType BurnerType CableFittingType ChimneyType "
     "CommunicationsApplianceType ElectricDistributionBoardType ElementAssemblyType EngineType FootingType "
     "GeographicElementType InterceptorType MedicalDeviceType PileType ProcedureType ProtectiveDeviceTrippingUnitType "
     "RampType RelSpaceBoundary1stLevel RoofType ShadingDeviceType SolarDeviceType StairType StructuralCurveReaction "
     "StructuralSurfaceReaction TendonAnchorType UnitaryControlElementType"},
    {-1, 11, 11,
     "Event RelSpaceBoundary2ndLevel SpatialZoneType StructuralLoadCase TaskType"},
    {-1, 12, 12,
     "BSplineSurfaceWithKnots ConstructionEquipmentResourceType ConstructionMaterialResourceType "
     "ConstructionProductResourceType CrewResourceType EventType LaborResourceType SimplePropertyTemplate "
     "StructuralCurveAction StructuralSurfaceAction SubContractResourceType"},
    {-1, 13, -1,
     "DoorStandardCase WindowStandardCase"},
    {-1, 13, 13,
     "DoorType RationalBSplineSurfaceWithKnots TendonType WindowType"},
    {-1, 16, 16,
     "ReinforcingBarType"},
    {-1, 18, 18,
     "ResourceTime"},
    {-1, 20, 20,
     "ReinforcingMeshType TaskTime"},
    {-1, 21, 21,
     "TaskTimeRecurring"},
    {0, -1, -1,
     "AnnotationOccurrence BuildingElementComponent EdgeFeature PreDefinedSymbol"},
    {0, 0, -1,
     "BuildingElement BuildingElementType"},
    {0, 0, 0,
     "Address BSplineCurve BoundaryCondition BoundedCurve BoundedSurface CartesianTransformationOperator "
     "ColourSpecification Conic ConnectionGeometry Constraint ConstructionResource Control CsgPrimitive3D Curve "
     "DistributionControlElementType DistributionFlowElementType Element ElementComponent ElementComponentType "
     "ElementType ElementarySurface EnergyConversionDeviceType ExternalReference FeatureElement FeatureElementAddition "
     "FeatureElementSubtraction FlowControllerType FlowFittingType FlowMovingDeviceType FlowSegmentType "
     "FlowStorageDeviceType FlowTerminalType FlowTreatmentDeviceType GeometricRepresentationItem LightSource Loop "
     "ManifoldSolidBrep NamedUnit Object ObjectDefinition ObjectPlacement ParameterizedProfileDef PhysicalQuantity "
     "PhysicalSimpleQuantity Placement Point Port PreDefinedColour PreDefinedCurveFont PreDefinedItem "
     "PreDefinedTextFont PresentationStyle Process Product Property PropertyDefinition PropertySetDefinition "
     "ReinforcingElement RelAssigns RelConnects RelDecomposes RelDefines Relationship RepresentationItem Resource Root "
     "ShapeModel SimpleProperty SolidModel SpatialStructureElement SpatialStructureElementType StructuralAction "
     "StructuralActivity StructuralConnection StructuralConnectionCondition StructuralItem StructuralLoad "
     "StructuralLoadStatic StructuralMember StructuralReaction StyleModel Surface SurfaceTexture SweptAreaSolid "
     "SweptSurface TextureCoordinate TimeSeries TopologicalRepresentationItem Vertex WorkControl"},
    {0, 2, 2,
     "ProfileDef"},
    {0, 4, 4,
     "MaterialProperties ProfileProperties"},
    {0, 10, 10,
     "AppliedValue"},
    {1, -1, -1,
     "AngularDimension ClassificationNotation ClassificationNotationFacet DiameterDimension "
     "DimensionCurveDirectedCallout DraughtingCallout DraughtingPreDefinedTextFont FillAreaStyleTileSymbolWithStyle "
     "LinearDimension OneDirectionRepeatFactor PreDefinedDimensionSymbol PreDefinedPointMarkerSymbol "
     "PreDefinedTerminatorSymbol RadiusDimension StructuredDimensionCallout"},
    {1, 1, -1,
     "PresentationStyleAssignment"},
    {1, 1, 1,
     "CartesianPoint ClosedShell ConnectedFaceSet CsgSolid Direction DraughtingPreDefinedColour "
     "DraughtingPreDefinedCurveFont EdgeLoop Face FaceBasedSurfaceModel FacetedBrep GeometricCurveSet GeometricSet "
     "MaterialList MonetaryUnit OpenShell Path Plane PolyLoop Polyline ShellBasedSurfaceModel SurfaceStyleWithTextures "
     "TextureVertex TimeSeriesValue UnitAssignment VertexLoop VertexPoint"},
    {1, 2, 2,
     "SurfaceStyleShading"},
    {1, 3, 3,
     "Material TextureMap"},
    {2, -1, -1,
     "2DCompositeCurve AnnotationSurface ApprovalPropertyRelationship ClassificationItemRelationship "
     "ConstraintClassificationRelationship DateAndTime DefinedSymbol Relaxation SymbolStyle "
     "TimeSeriesReferenceRelationship TwoDirectionRepeatFactor VertexBasedTextureMap"},
    {2, 0, 0,
     "RepresentationContext"},
    {2, 2, 2,
     "AnnotationFillArea Axis1Placement Axis2Placement2D Circle CompositeCurve ConnectionCurveGeometry "
     "ConnectionPointGeometry ConnectionSurfaceGeometry CurveStyleFont CurveStyleFontPattern DerivedUnitElement Edge "
     "FaceBound FaceOuterBound FacetedBrepWithVoids HalfSpaceSolid IrregularTimeSeriesValue LightIntensityDistribution "
     "Line LocalPlacement MappedItem MaterialClassificationRelationship MeasureWithUnit PlanarExtent PointOnCurve "
     "RepresentationMap Sphere SurfaceStyleRefraction TableRow TextStyleForDefinedFont Vector VirtualGridIntersection"},
    {2, 2, 3,
     "GridPlacement"},
    {2, 3, 3,
     "FillAreaStyle MaterialLayerSet Table TextureCoordinateGenerator"},
    {3, -1, -1,
     "AnnotationCurveOccurrence AnnotationSurfaceOccurrence AnnotationSymbolOccurrence AnnotationTextOccurrence "
     "ApprovalActorRelationship CalendarDate ClassificationItem ConnectionPortGeometry CoordinatedUniversalTimeOffset "
     "DimensionCurve DocumentElectronicFormat ExternallyDefinedSymbol ProjectionCurve"},
    {3, 0, 0,
     "ProductRepresentation"},
    {3, 3, 3,
     "ActorRole ArbitraryClosedProfileDef ArbitraryOpenProfileDef Axis2Placement3D BooleanClippingResult BooleanResult "
     "BoxedHalfSpace CompositeCurveSegment ContextDependentUnit CurveBoundedPlane CurveStyleFontAndScaling Ellipse "
     "ExternallyDefinedHatchStyle ExternallyDefinedSurfaceStyle ExternallyDefinedTextFont FaceSurface "
     "FillAreaStyleTiles GridAxis LightDistributionData OffsetCurve2D PersonAndOrganization PlanarBox PointOnSurface "
     "ProductDefinitionShape PropertyEnumeration RightCircularCone RightCircularCylinder SectionProperties "
     "SectionedSpine StyledItem Subedge SurfaceOfRevolution SurfaceStyle TextLiteral"},
    {3, 3, 4,
     "DerivedUnit"},
    {3, 5, 5,
     "DocumentInformationRelationship DocumentReference"},
    {3, 6, 6,
     "LibraryReference"},
    {3, 7, 7,
     "MaterialLayer"},
    {4, -1, -1,
     "ConstraintRelationship DimensionCalloutRelationship DimensionPair DraughtingCalloutRelationship "
     "ExtendedMaterialProperties GeneralMaterialProperties PropertyConstraintRelationship ReferencesValueDocument "
     "TerminatorSymbol"},
    {4, 0, 0,
     "Representation"},
    {4, 4, 4,
     "Application ApprovalRelationship ArbitraryProfileDefWithVoids Block BoundaryFaceCondition BoundingBox "
     "CartesianTransformationOperator2D CenterLineProfileDef CircleProfileDef ColourRgb ComplexProperty "
     "CompositeProfileDef ConversionBasedUnit EdgeCurve ExtrudedAreaSolid LightSourceAmbient "
     "MaterialDefinitionRepresentation OffsetCurve3D OrganizationRelationship OrientedEdge PolygonalBoundedHalfSpace "
     "PresentationLayerAssignment PropertyEnumeratedValue PropertyListValue PropertyReferenceValue PropertySingleValue "
     "RectangularPyramid RevolvedAreaSolid SIUnit ShapeRepresentation SlippageConnectionCondition "
     "StructuralLoadPlanarForce StructuralLoadTemperature StyledRepresentation SurfaceOfLinearExtrusion "
     "SurfaceStyleLighting TopologyRepresentation"},
    {4, 5, 5,
     "CurveStyle MaterialLayerSetUsage QuantityArea QuantityCount QuantityLength QuantityTime QuantityVolume "
     "QuantityWeight TextStyle"},
    {4, 6, 6,
     "ClassificationReference"},
    {4, 7, 7,
     "Classification"},
    {5, -1, -1,
     "AnnotationFillAreaOccurrence AppliedValueRelationship BezierCurve Condition ConstraintAggregationRelationship "
     "DimensionCurveTerminator ElectricalCircuit EquipmentStandard FuelProperties FurnitureStandard LocalTime "
     "ProductsOfCombustionProperties TextStyleWithBoxCharacteristics ThermalMaterialProperties"},
    {5, 0, 0,
     "RelAssociates"},
    {5, 5, 5,
     "CartesianTransformationOperator2DnonUniform CartesianTransformationOperator3D CircleHollowProfileDef "
     "ConnectionPointEccentricity DerivedProfileDef EllipseProfileDef FillAreaStyleHatching Group "
     "LightSourceDirectional Organization PropertyDependencyRelationship PropertySet RectangleProfileDef ShapeAspect "
     "SweptDiskSolid System TextLiteralWithExtent TrimmedCurve"},
    {5, 6, 6,
     "ImageTexture LibraryInformation PropertyBoundedValue Zone"},
    {5, 7, 7,
     "CurrencyRelationship"},
    {5, 9, 9,
     "CostItem"},
    {6, -1, -1,
     "EnergyProperties HygroscopicMaterialProperties MechanicalMaterialProperties RationalBezierCurve "
     "RelAssociatesAppliedValue RelConnectsStructuralElement"},
    {6, 6, 6,
     "Actor ElementQuantity GeometricRepresentationContext PhysicalComplexQuantity ReinforcementBarProperties "
     "ReinforcementDefinitionProperties RelAggregates RelAssociatesApproval RelAssociatesClassification "
     "RelAssociatesDocument RelAssociatesLibrary RelAssociatesMaterial RelConnectsPortToElement "
     "RelConnectsStructuralActivity RelContainedInSpatialStructure RelCoversBldgElements RelCoversSpaces "
     "RelDefinesByProperties RelDefinesByType RelFillsElement RelFlowControlElements RelNests RelProjectsElement "
     "RelReferencedInSpatialStructure RelServicesBuildings RelVoidsElement RoundedRectangleProfileDef "
     "SectionReinforcementProperties SurfaceCurveSweptAreaSolid TextStyleFontModel TypeObject"},
    {6, 7, 7,
     "BlobTexture"},
    {6, 8, 8,
     "PerformanceHistory"},
    {6, 9, 9,
     "ActionRequest Permit"},
    {7, -1, -1,
     "ConditionCriterion GeneralProfileProperties ProjectOrderRecord RelAssignsToProjectOrder RelOverridesProperties "
     "RelSchedulesCostItems RibPlateProfileProperties ServiceLife SoundProperties SoundValue"},
    {7, 7, 7,
     "BoundaryEdgeCondition BoundaryNodeCondition CartesianTransformationOperator3DnonUniform DimensionalExponents "
     "FailureConnectionCondition Occupant RectangularTrimmedSurface RelAssignsToControl RelAssignsToGroup "
     "RelAssignsToProduct RelAssignsToResource RelAssociatesConstraint RelConnectsElements RelConnectsPorts "
     "StructuralLoadLinearForce StructuralLoadSingleDisplacement StructuralLoadSingleForce TextStyleTextModel "
     "TrapeziumProfileDef"},
    {7, 7, 8,
     "Annotation"},
    {7, 8, 8,
     "PropertyTableValue"},
    {7, 9, 9,
     "Approval"},
    {8, -1, -1,
     "ElectricalElement EquipmentElement RelAssignsTasks RelAssociatesProfileProperties RelOccupiesSpaces "
     "ServiceLifeFactor TimeSeriesSchedule WaterProperties"},
    {8, 8, 8,
     "BoundaryNodeConditionWarping DistributionElement DistributionFlowElement EnergyConversionDevice FlowController "
     "FlowFitting FlowMovingDevice FlowSegment FlowStorageDevice FlowTerminal FlowTreatmentDevice FurnishingElement "
     "OwnerHistory Person PresentationLayerWithStyle Procedure RectangleHollowProfileDef RelAssignsToActor "
     "RelAssignsToProcess StructuralLoadSingleDisplacementDistortion StructuralLoadSingleForceWarping "
     "StructuralResultGroup StructuralSurfaceConnection TypeProduct"},
    {8, 8, 9,
     "VirtualElement"},
    {8, 9, 9,
     "Beam BuildingElementPart Column CurtainWall DiscreteAccessory DistributionChamberElement Fastener Member "
     "OpeningElement PixelTexture Plate ProjectOrder ProjectionElement RampFlight RelSequence "
     "StructuralCurveConnection StructuralCurveMember StructuralCurveMemberVarying StructuralPointConnection "
     "TelecomAddress Wall WallStandardCase"},
    {8, 10, 10,
     "CostValue DistributionPort IShapeProfileDef"},
    {9, -1, -1,
     "EnvironmentalImpactValue RelInteractionRequirements"},
    {9, 8, 8,
     "CShapeProfileDef DistributionControlElement"},
    {9, 9, -1,
     "Proxy"},
    {9, 9, 9,
     "BuildingElementProxy Covering DistributionElementType DoorPanelProperties Footing FurnishingElementType "
     "IrregularTimeSeries LightSourcePositional PermeableCoveringProperties Project Railing Ramp "
     "RelConnectsWithRealizingElements RelSpaceBoundary Roof Slab Stair StructuralPointReaction "
     "StructuralSurfaceMember SurfaceStyleRendering WindowPanelProperties ZShapeProfileDef"},
    {9, 10, 10,
     "DiscreteAccessoryType FastenerType StructuralAnalysisModel SystemFurnitureElementType TendonAnchor"},
    {9, 11, 11,
     "ConstructionEquipmentResource ConstructionProductResource CrewResource"},
    {9, 12, 12,
     "MechanicalFastenerType"},
    {10, -1, -1,
     "ElectricDistributionPoint ElectricHeaterType GasTerminalType OpticalMaterialProperties RoundedEdgeFeature "
     "SpaceProgram"},
    {10, 10, 10,
     "ActuatorType AirTerminalBoxType AirTerminalType AirToAirHeatRecoveryType AlarmType BeamType BoilerType "
     "BuildingElementProxyType BuildingStorey CableCarrierFittingType CableCarrierSegmentType CableSegmentType "
     "ChillerType CoilType ColumnType CompressorType CondenserType ControllerType CooledBeamType CoolingTowerType "
     "CoveringType CurtainWallType DamperType DistributionChamberElementType DuctFittingType DuctSegmentType "
     "DuctSilencerType ElectricApplianceType ElectricFlowStorageDeviceType ElectricGeneratorType ElectricMotorType "
     "ElectricTimeControlType ElementAssembly EvaporativeCoolerType EvaporatorType FanType FilterType "
     "FireSuppressionTerminalType FlowInstrumentType FlowMeterType GeometricRepresentationSubContext HeatExchangerType "
     "HumidifierType JunctionBoxType LampType LightFixtureType LightSourceGoniometric MemberType MotorConnectionType "
     "OutletType Pile PipeFittingType PipeSegmentType PlateType PostalAddress ProtectiveDeviceType PumpType "
     "RailingType RampFlightType RegularTimeSeries RelConnectsStructuralMember SanitaryTerminalType SensorType "
     "SlabType SpaceHeaterType StackTerminalType StairFlightType StructuralLoadGroup SwitchingDeviceType TankType "
     "TransformerType TransportElementType TubeBundleType UnitaryEquipmentType ValveType VibrationIsolatorType "
     "WallType WasteTerminalType"},
    {10, 11, 11,
     "FurnitureType Grid LaborResource MechanicalFastener Metric SpaceType"},
    {10, 13, 13,
     "Door Task Window"},
    {11, -1, -1,
     "ChamferEdgeFeature OrderAction"},
    {11, 9, 9,
     "LShapeProfileDef StructuralSurfaceMemberVarying TransportElement"},
    {11, 10, 10,
     "StructuralPointAction UShapeProfileDef"},
    {11, 11, 11,
     "ConstructionMaterialResource Inventory Objective RelConnectsPathElements RelConnectsWithEccentricity Space "
     "SubContractResource"},
    {12, -1, -1,
     "CraneRailFShapeProfileDef MechanicalConcreteMaterialProperties"},
    {12, 12, -1,
     "DoorStyle WindowStyle"},
    {12, 12, 12,
     "Building StructuralLinearAction StructuralPlanarAction"},
    {12, 13, 13,
     "StairFlight"},
    {12, 15, 15,
     "AsymmetricIShapeProfileDef"},
    {13, -1, -1,
     "MechanicalSteelMaterialProperties Move"},
    {13, 10, 10,
     "CostSchedule"},
    {13, 12, 12,
     "TShapeProfileDef"},
    {13, 13, 13,
     "LightSourceSpot"},
    {13, 16, 16,
     "WindowLiningProperties"},
    {14, -1, -1,
     "ElectricalBaseProperties SpaceThermalLoadProperties StructuralLinearActionVarying StructuralPlanarActionVarying"},
    {14, 14, 14,
     "Asset ReinforcingBar Site"},
    {15, -1, -1,
     "CraneRailAShapeProfileDef"},
    {15, 14, 14,
     "WorkPlan WorkSchedule"},
    {15, 17, 17,
     "DoorLiningProperties"},
    {17, 17, 17,
     "DocumentInformation Tendon"},
    {17, 18, 18,
     "ReinforcingMesh"},
    {19, -1, -1,
     "FluidFlowProperties"},
    {23, -1, -1,
     "ScheduleTimeControl StructuralProfileProperties"},
    {27, -1, -1,
     "StructuralSteelProfileProperties"},
};

} // namespace

int aiIfcAttributeCount(const QString &schema, const QString &ifcClass)
{
    static const QHash<QString, std::array<int, 3>> table = [] {
        QHash<QString, std::array<int, 3>> t;
        for (const SchemaRow &row : kRows) {
            for (const QByteArray &n : QByteArray(row.names).split(' ')) {
                t.insert(QStringLiteral("IFC") + QString::fromLatin1(n).toUpper(), {row.ifc2x3, row.ifc4, row.ifc4x3});
            }
        }
        return t;
    }();
    const QString s = schema.toUpper();
    const int column = s.startsWith(QLatin1String("IFC2X3")) ? 0 : (s == QLatin1String("IFC4") ? 1 : (s.startsWith(QLatin1String("IFC4X3")) ? 2 : -1));
    if (column < 0) return -2;
    const auto it = table.constFind(ifcClass.toUpper());
    return it == table.constEnd() ? -1 : it->at(static_cast<size_t>(column));
}
