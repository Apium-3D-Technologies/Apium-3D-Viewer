#pragma once

#include <QImage>
#include <QVector2D>
#include <QMatrix4x4>
#include <QString>
#include <QVector3D>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace apium {

// Imported colors have an opaque high byte. A zero high byte marks uncolored vertices.
constexpr std::uint32_t fallbackColor = 0x00c7bfb6;
using Index = std::uint32_t;
using InstanceMask = std::vector<std::uint8_t>;
inline bool visibleInstance(const InstanceMask *mask, std::size_t index)
{
    return !mask || (index < mask->size() && (*mask)[index]);
}

struct Bounds {
    QVector3D low, high;
    bool valid = false;
    void add(QVector3D point);
    QVector3D center() const { return (low + high) * 0.5f; }
    float radius() const { return (high - low).length() * 0.5f; }
};

struct Vertex {
    float x, y, z;
    std::uint32_t color = fallbackColor;
    QVector3D point() const { return {x, y, z}; }
};

struct Plane {
    QVector3D point;
    QVector3D normal;
    float distance(QVector3D p) const { return QVector3D::dotProduct(normal, p - point); }
};

struct MeshAnalysis;

// Texture ranges refer to the index buffer, keeping material seams inside
// one topological mesh. Untextured models allocate neither UVs nor images.
struct TextureRange {
    Index first, count;
    QImage image;
};

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<Index> triangles;
    // STEP triangles refer to an analytic face. Only planar faces carry a plane.
    std::vector<Index> faces;
    std::vector<std::optional<Plane>> planes;
    Bounds bounds;
    std::shared_ptr<MeshAnalysis> analysis;
    std::vector<QVector2D> uv;
    std::vector<TextureRange> textures;
};

struct Instance {
    std::size_t mesh;
    QMatrix4x4 transform;
};

struct CadGeometry;

struct Part {
    QString name;
    // Occurrences in one subtree form a contiguous range at both CAD resolutions.
    std::size_t firstInstance, endInstance;
    std::vector<Part> children;
};

struct Scene {
    std::vector<Mesh> meshes;
    std::vector<Instance> instances;
    std::shared_ptr<CadGeometry> cad;
    std::shared_ptr<const std::vector<Part>> parts;
    Bounds bounds;
    QString unit, fileUnit, inferredUnit;
    double millimetersPerUnit = 1;
    bool isCad = false;
    // Incomplete or fallback CAD meshes may be inspected, but not exported for printing.
    enum class Quality { Final, Preview, Incomplete };
    Quality quality = Quality::Final;
    std::uint64_t triangles = 0;
    double importMs = 0;
    double tessellationMs = 0;
};

enum class Error { None, Unsupported, Unreadable, Invalid, Empty, ConverterUnavailable, ConversionFailed };
struct LoadResult {
    std::shared_ptr<const Scene> scene;
    Error error = Error::None;
    bool preview = false;
};

using Cancel = std::shared_ptr<std::atomic_bool>;
// Display-only indices. Picking, measurements and export always use the source.
std::vector<Index> wireIndices(const Mesh &mesh, const Cancel &cancel);
bool intersectsFrustum(const Bounds &bounds, const QMatrix4x4 &clip);
using LoadCallback = std::function<void(LoadResult)>;
// Normalized progress to the first displayable scene. May run on importer threads.
using LoadProgress = std::function<void(double)>;
bool supportsModel(const QString &path);
QString modelFilePatterns();
void loadModel(const QString &path, const Cancel &cancel, const LoadCallback &publish, bool previewCad = true,
               const LoadProgress &progress = {});
void finalize(Scene &scene);
QString inferUnit(const Scene &scene);
bool validPoint(QVector3D point);
double unitToMillimeters(QStringView unit);

struct MeshStatistics {
    std::uint64_t meshes = 0, uniqueMeshes = 0, vertices = 0, triangles = 0;
    std::uint64_t openMeshes = 0, meshesWithErrors = 0;
    std::uint64_t boundaryEdges = 0, nonManifoldEdges = 0, windingErrors = 0, degenerateTriangles = 0;
};

struct CadStatistics {
    std::uint64_t solids = 0, faces = 0;
};

struct Statistics {
    double area = 0;
    std::optional<double> volume;
    Bounds bounds;
    MeshStatistics mesh;
    std::optional<CadStatistics> cad;
};
Statistics meshStatistics(const Scene &scene, const InstanceMask *visibility = nullptr, const Cancel &cancel = {});
std::optional<double> meshSolidVolume(const Mesh &mesh, const Cancel &cancel);
Statistics statistics(const Scene &scene, const InstanceMask *visibility = nullptr, const Cancel &cancel = {});
Bounds visibleBounds(const Scene &scene, const InstanceMask *visibility);
std::optional<std::pair<float, float>> planeRange(const Scene &scene, const Plane &plane, const InstanceMask *visibility = nullptr);

struct FaceSelection {
    Plane plane;
    std::vector<QVector3D> outline;
    std::size_t instance = 0;
    std::vector<Index> triangles;
};
struct FaceTarget {
    Plane plane;
    std::vector<QVector3D> polygon;
};
std::vector<FaceTarget> faceTargets(const Scene &scene, const InstanceMask *visibility, const Cancel &cancel);
std::optional<FaceSelection> pickFace(const Scene &scene, QVector3D rayStart,
                                      QVector3D direction, const std::optional<Plane> &clip,
                                      const InstanceMask *visibility = nullptr);
std::vector<QVector3D> meshSection(const Scene &scene, const Plane &plane,
                                   const InstanceMask *visibility = nullptr);
std::vector<QVector3D> section(const Scene &scene, const Plane &plane,
                               const InstanceMask *visibility = nullptr);

struct SurfaceHit {
    std::size_t instance;
    Index triangle;
    QVector3D point;
};
std::optional<SurfaceHit> pickSurface(const Scene &scene, QVector3D origin, QVector3D direction,
                                      const std::optional<Plane> &clip, const InstanceMask *visibility);
std::optional<FaceSelection> faceAt(const Scene &scene, const SurfaceHit &hit, QVector3D direction);

enum class FeatureKind { Point, Edge, Circle, Plane };
enum class MeasureFilter { Auto, Point, Edge, Circle, Plane, ThreePointCircle };
struct MeasureSource {
    std::size_t instance;
    QVector3D position, normal, color;
    float fallbackWeight = 0;
};

struct MeasureFeature {
    FeatureKind kind = FeatureKind::Point;
    QVector3D anchor, direction;
    double size = 0;
    bool approximate = false;
    std::optional<std::array<double, 3>> exactAnchor, exactDirection;
    std::vector<QVector3D> lines;
    std::vector<MeasureSource> sources;
    std::optional<QVector3D> snapPoint;
    bool surfacePoint = false;
};

enum class MeasureKind { Length, Diameter, Distance, Angle };
enum class DistanceReference { Points, Centers, Line, Plane };
struct AngleGeometry {
    QVector3D anchor, first, second;
};
struct Measurement {
    MeasureKind kind;
    double value;
    QVector3D first, second;
    bool approximate = false;
    std::optional<double> angleDegrees;
    DistanceReference reference = DistanceReference::Points;
    std::optional<AngleGeometry> angleGeometry;
};

struct MeshMeasurePatch {
    Plane plane;
    std::vector<std::vector<QVector3D>> paths;
    bool planar = false;
};
std::shared_ptr<const MeshMeasurePatch> meshMeasurePatch(const Scene &scene, const SurfaceHit &hit);
std::vector<Index> meshMeasureNeighbors(const Scene &scene, const SurfaceHit &hit, float tolerance);
using MeasureLoop = std::shared_ptr<const std::vector<QVector3D>>;
std::vector<MeasureLoop> meshMeasureLoops(const Scene &scene, const SurfaceHit &hit);
std::vector<MeasureLoop> meshMeasureRims(const Scene &scene, const SurfaceHit &hit, float tolerance);
std::optional<MeasureFeature> pickMeasureFeature(const Scene &scene, QVector3D origin, QVector3D direction,
    const std::optional<Plane> &clip, const InstanceMask *visibility, float tolerance,
    MeasureFilter filter = MeasureFilter::Auto, const MeasureFeature *reference = nullptr);
std::vector<MeasureFeature> cadMeasureFeatures(const Scene &scene, const SurfaceHit &hit,
    QVector3D origin, QVector3D direction, const std::optional<Plane> &clip, float tolerance, MeasureFilter filter);
std::optional<MeasureFeature> circleThrough(const std::array<MeasureFeature, 3> &points);
std::optional<Measurement> measure(const MeasureFeature &first, const MeasureFeature *second = nullptr);
}
