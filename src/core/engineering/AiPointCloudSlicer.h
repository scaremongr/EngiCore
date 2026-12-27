#ifndef AIPOINTCLOUDSLICER_H
#define AIPOINTCLOUDSLICER_H

#include "AiCore_global.h"

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <limits>
#include <vector>

struct AICORE_EXPORT AiPointCloudPoint
{
    double x = 0.0;              // Local metres (world = x + originShiftX)
    double y = 0.0;              // Local metres (world = y + originShiftY)
    double z = 0.0;              // Elevation metres (world = z + originShiftZ)
    std::uint8_t classification = 0;
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
    bool hasRgb = false;
};

struct AICORE_EXPORT AiPointCloudLoadOptions
{
    double coordScaleToMeters = 1.0;   // 1.0 = metres, 0.001 = mm, 0.3048 = ft
    bool autoOriginShift = true;       // Shifts large geodetic X/Y to local origin without losing double precision
    double originShiftThresholdM = 100.0;
    double voxelSizeM = 0.02;          // 3D voxel-grid downsampling cell size in metres (0 = disabled)
    bool enableOutlierRemoval = true;  // Statistical spatial-density outlier filter
    double outlierRadiusM = 0.18;      // Neighbor search radius in metres
    int outlierMinNeighbors = 3;       // Minimum neighbors inside outlierRadiusM
    bool detectHorizontalPlanes = true;
    double planeHistBinM = 0.02;       // Z histogram bin size in metres
    std::uint64_t maxRawPoints = 50000000ULL; // Streaming safety guard
    int maxRetainedPoints = 2000000;   // In-memory voxel/point cap
};

struct AICORE_EXPORT AiPointCloudData
{
    bool ok = false;
    QString sourcePath;
    QString format;                    // "las" | "xyz" | "pts" | "ply"
    int lasVersionMajor = 0;
    int lasVersionMinor = 0;
    int lasPointFormat = -1;
    std::uint64_t rawPointCount = 0;
    int voxelPointCount = 0;
    int outliersRemoved = 0;
    bool hasRgb = false;
    bool hasClassification = false;

    // Geodetic shift subtracted from world coordinates to form local coordinates
    double originShiftX = 0.0;
    double originShiftY = 0.0;
    double originShiftZ = 0.0;

    // Local bounding box in metres
    double minX = 0.0, maxX = 0.0;
    double minY = 0.0, maxY = 0.0;
    double minZ = 0.0, maxZ = 0.0;

    // Detected horizontal planes (floor, intermediate slabs, ceiling) sorted ascending in local Z (metres)
    QList<double> detectedHorizontalPlanesZ;
    bool hasFloorPlane = false;
    bool hasCeilingPlane = false;
    double floorZ = 0.0;
    double ceilingZ = 0.0;

    std::vector<AiPointCloudPoint> points;
    QStringList limitations;
    QString error;

    QJsonObject statsJson() const;
};

struct AICORE_EXPORT AiPointCloudSegment2D
{
    QPointF p1;                        // 2D slice metres (plan: X,Y; profile: alongAxis,Z)
    QPointF p2;                        // 2D slice metres
    int inlierCount = 0;
    double rmsErrorM = 0.0;
    bool pairedWall = false;
    double wallThicknessM = 0.0;
    QString layer;                     // PC_WALL_CONTOURS | PC_SECTION_PROFILE
};

struct AICORE_EXPORT AiPointCloudSliceOptions
{
    enum class Mode {
        HorizontalPlan,
        VerticalProfile
    };

    Mode mode = Mode::HorizontalPlan;

    // HorizontalPlan parameters (NaN sliceHeightM = auto floorZ + 1.2 m)
    double sliceHeightM = std::numeric_limits<double>::quiet_NaN();
    double sliceThicknessM = 0.25;

    // VerticalProfile parameters (in local metres)
    QPointF profileStart = QPointF(0.0, 0.0);
    QPointF profileEnd = QPointF(1.0, 0.0);
    double profileCorridorHalfWidthM = 0.30;

    // Iterative 2D RANSAC & wall stitching parameters
    double ransacInlierDistM = 0.04;
    int ransacIterations = 450;
    int ransacMinInliers = 12;
    int ransacMaxSegments = 64;
    double maxContiguousGapM = 0.35;   // Preserves doorways (>= 0.6..0.9 m) while bridging scan noise
    double minSegmentLengthM = 0.25;
    bool regularizeOrthogonal = true;
    double orthoSnapTolDeg = 3.0;
    /// Walls are aligned to the building's own axes, and only when no end moves further than this.
    double orthoSnapMaxShiftM = 0.05;
    double collinearMergeGapM = 0.14;
    double cornerSnapDistM = 0.16;
    bool detectPairedWalls = true;
    double minWallThicknessM = 0.08;
    double maxWallThicknessM = 0.65;

    // DXF export options
    int maxDxfSamplePoints = 5000;
    bool includeElevationGrid = true;
    bool allowOverwrite = true;
};

struct AICORE_EXPORT AiPointCloudSliceResult
{
    bool ok = false;
    AiPointCloudSliceOptions::Mode mode = AiPointCloudSliceOptions::Mode::HorizontalPlan;
    double sliceHeightM = 0.0;
    double sliceThicknessM = 0.25;
    double originShiftX = 0.0;
    double originShiftY = 0.0;
    double originShiftZ = 0.0;
    QList<double> detectedHorizontalPlanesZ;
    QList<QPointF> slicePoints2D;            // 2D metres
    QList<AiPointCloudSegment2D> extractedSegments;
    QList<AiPointCloudSegment2D> wallCenterlines;
    QRectF bounds2DM;
    double dominantAxisDeg = 0.0;            // Rotation of the building axes, (-45, 45] deg; 0 for profiles
    QStringList limitations;
    QString error;

    QJsonObject statsJson() const;
};

/// Pure C++20/Qt6 3D laser-scan point cloud parser, voxel filter, floor/ceiling detector,
/// 2D horizontal/vertical slicer with RANSAC wall extraction, DXF AC1021 exporter, and Vision PNG renderer.
class AICORE_EXPORT AiPointCloudSlicer
{
public:
    /// Stage 1 (W5-2-04): Streaming parser for ASPRS LAS 1.2-1.4, .xyz, .pts, and .ply (ASCII/binary LE),
    /// with 3D Voxel-Grid downsampling, spatial outlier filtering, and horizontal plane detection.
    static bool loadPointCloud(const QString &filePath,
                               const AiPointCloudLoadOptions &options,
                               AiPointCloudData &out);

    /// Stage 2 (W5-2-05): Extracts a horizontal floorplan or vertical profile slice and runs
    /// iterative 2D RANSAC + collinear/corner stitching to recover wall contours.
    static bool extractSlice(const AiPointCloudData &cloud,
                             const AiPointCloudSliceOptions &options,
                             AiPointCloudSliceResult &out);

    /// Exports the extracted slice contours, sample points, and elevation grid to UTF-8 DXF (AC1021) in mm.
    static bool writeSliceDxf(const AiPointCloudSliceResult &slice,
                              const QString &dxfPath,
                              bool allowOverwrite = true,
                              int maxSamplePoints = 5000,
                              bool includeElevationGrid = true,
                              QString *errOut = nullptr);

    /// Renders a 2D point-cloud density heatmap with overlaid RANSAC wall vectors and a metric scale bar
    /// for Vision inspection.
    static bool renderSlicePreviewPng(const AiPointCloudSliceResult &slice,
                                      const QString &pngPath,
                                      int widthPx = 1200,
                                      int heightPx = 900,
                                      bool allowOverwrite = true,
                                      QString *errOut = nullptr);
};

#endif // AIPOINTCLOUDSLICER_H
