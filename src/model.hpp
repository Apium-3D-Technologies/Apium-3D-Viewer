#pragma once

#include <QMatrix4x4>
#include <QString>
#include <QVector3D>
#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace apium {

constexpr std::uint32_t fallbackColor = 0xff2019d7;
using Index = std::uint32_t;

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

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<Index> triangles;
    // STEP triangles refer to a planar face or carry the invalid face index.
    std::vector<Index> faces;
    std::vector<Plane> planes;
    Bounds bounds;
    std::shared_ptr<MeshAnalysis> analysis;
};

struct Instance {
    std::size_t mesh;
    QMatrix4x4 transform;
};

struct CadGeometry;

struct Scene {
    std::vector<Mesh> meshes;
    std::vector<Instance> instances;
    std::shared_ptr<CadGeometry> cad;
    Bounds bounds;
    QString unit;
    bool isCad = false;
    std::uint64_t triangles = 0;
    double importMs = 0;
    double tessellationMs = 0;
};

enum class Error { None, Unsupported, Unreadable, Invalid, Empty };
struct LoadResult {
    std::shared_ptr<const Scene> scene;
    Error error = Error::None;
    bool preview = false;
};

using Cancel = std::shared_ptr<std::atomic_bool>;
using LoadCallback = std::function<void(LoadResult)>;
void loadModel(const QString &path, const Cancel &cancel, const LoadCallback &publish);
void finalize(Scene &scene);
bool validPoint(QVector3D point);

struct Statistics {
    double area = 0;
    std::optional<double> volume;
};
Statistics meshStatistics(const Scene &scene);
Statistics statistics(const Scene &scene);

struct FaceSelection {
    Plane plane;
    std::vector<QVector3D> outline;
    std::size_t instance = 0;
    std::vector<Index> triangles;
};
std::optional<FaceSelection> pickFace(const Scene &scene, QVector3D rayStart,
                                      QVector3D direction, const std::optional<Plane> &clip);
std::vector<QVector3D> meshSection(const Scene &scene, const Plane &plane);
std::vector<QVector3D> section(const Scene &scene, const Plane &plane);
}
