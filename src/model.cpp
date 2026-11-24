#include "model.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <mutex>
#include <numeric>
#include <unordered_map>

namespace apium {

struct MeshAnalysis {
    struct Node {
        Bounds bounds;
        Index first, end, right = 0;
    };
    struct Adjacency { std::uint64_t edge; Index triangle; };
    std::once_flag spatial, topology;
    std::vector<Node> nodes;
    std::vector<Index> order, welded;
    std::vector<Adjacency> edges;
};

void Bounds::add(QVector3D p)
{
    if (!valid) {
        low = high = p;
        valid = true;
        return;
    }
    low = {std::min(low.x(), p.x()), std::min(low.y(), p.y()), std::min(low.z(), p.z())};
    high = {std::max(high.x(), p.x()), std::max(high.y(), p.y()), std::max(high.z(), p.z())};
}

bool validPoint(QVector3D p)
{
    return std::isfinite(p.x()) && std::isfinite(p.y()) && std::isfinite(p.z());
}

double unitToMillimeters(QStringView unit)
{
    if (unit == u"µm") return 0.001;
    if (unit == u"cm") return 10;
    if (unit == u"m") return 1000;
    if (unit == u"in") return 25.4;
    if (unit == u"ft") return 304.8;
    return 1;
}

std::optional<std::pair<float, float>> planeRange(const Scene &scene, const Plane &plane)
{
    float low = std::numeric_limits<float>::infinity(), high = -low;
    for (const auto &instance : scene.instances) {
        const auto &mesh = scene.meshes[instance.mesh];
        for (const auto index : mesh.triangles) {
            const float distance = plane.distance(instance.transform.map(mesh.vertices[index].point()));
            low = std::min(low, distance);
            high = std::max(high, distance);
        }
    }
    if (!std::isfinite(low))
        return {};
    return std::pair{low, high};
}

void finalize(Scene &scene)
{
    for (auto &mesh : scene.meshes) {
        mesh.analysis = std::make_shared<MeshAnalysis>();
        for (const auto &vertex : mesh.vertices)
            mesh.bounds.add(vertex.point());
    }
    scene.bounds = visibleBounds(scene, nullptr);
    scene.triangles = 0;
    for (const auto &instance : scene.instances)
        scene.triangles += scene.meshes[instance.mesh].triangles.size() / 3;
}

Bounds visibleBounds(const Scene &scene, const InstanceMask *visibility)
{
    Bounds result;
    for (std::size_t i = 0; i < scene.instances.size(); ++i) {
        if (!visibleInstance(visibility, i))
            continue;
        const auto &instance = scene.instances[i];
        const auto &bounds = scene.meshes[instance.mesh].bounds;
        if (!bounds.valid)
            continue;
        const auto &[low, high, valid] = bounds;
        for (unsigned mask = 0; mask < 8; ++mask)
            result.add(instance.transform.map(QVector3D(mask & 1 ? high.x() : low.x(),
                mask & 2 ? high.y() : low.y(), mask & 4 ? high.z() : low.z())));
    }
    return result;
}

namespace {

using Edge = std::uint64_t;

Edge edge(Index a, Index b)
{
    return (Edge(std::min(a, b)) << 32) | std::max(a, b);
}

std::vector<Index> weld(const Mesh &mesh)
{
    std::map<std::array<float, 3>, Index> ids;
    std::vector<Index> result;
    result.reserve(mesh.vertices.size());
    for (const auto &vertex : mesh.vertices) {
        auto at = ids.try_emplace({vertex.x, vertex.y, vertex.z}, Index(ids.size())).first;
        result.push_back(at->second);
    }
    return result;
}

std::array<QVector3D, 3> triangle(const Mesh &mesh, std::size_t at)
{
    return {mesh.vertices[mesh.triangles[at]].point(),
            mesh.vertices[mesh.triangles[at + 1]].point(),
            mesh.vertices[mesh.triangles[at + 2]].point()};
}

std::optional<float> rayTriangle(QVector3D start, QVector3D ray, const std::array<QVector3D, 3> &p)
{
    const auto ab = p[1] - p[0];
    const auto ac = p[2] - p[0];
    const auto cross = QVector3D::crossProduct(ray, ac);
    const float determinant = QVector3D::dotProduct(ab, cross);
    if (std::abs(determinant) <= ab.length() * cross.length() * 1e-7f)
        return {};
    const auto relative = start - p[0];
    const float u = QVector3D::dotProduct(relative, cross) / determinant;
    if (u < 0 || u > 1)
        return {};
    const auto second = QVector3D::crossProduct(relative, ab);
    const float v = QVector3D::dotProduct(ray, second) / determinant;
    const float t = QVector3D::dotProduct(ac, second) / determinant;
    if (v < 0 || u + v > 1 || t < 0)
        return {};
    return t;
}

bool intersectsBox(const Bounds &bounds, QVector3D from, QVector3D ray,
                   float limit = std::numeric_limits<float>::infinity())
{
    float near = 0;
    float far = limit;
    for (int axis = 0; axis < 3; ++axis) {
        if (ray[axis] == 0) {
            if (from[axis] < bounds.low[axis] || from[axis] > bounds.high[axis])
                return false;
            continue;
        }
        float a = (bounds.low[axis] - from[axis]) / ray[axis];
        float b = (bounds.high[axis] - from[axis]) / ray[axis];
        near = std::max(near, std::min(a, b));
        far = std::min(far, std::max(a, b));
    }
    return near <= far;
}

void buildSpatialIndex(const Mesh &mesh, MeshAnalysis &analysis)
{
    const auto count = Index(mesh.triangles.size() / 3);
    analysis.order.resize(count);
    std::iota(analysis.order.begin(), analysis.order.end(), Index(0));
    std::vector<Bounds> bounds(count);
    std::vector<QVector3D> centers(count);
    for (Index i = 0; i < count; ++i) {
        for (const auto &point : triangle(mesh, std::size_t(i) * 3))
            bounds[i].add(point);
        centers[i] = bounds[i].center();
    }
    analysis.nodes.reserve(count / 7 + 1);
    const auto build = [&](auto &&self, Index first, Index end) -> Index {
        MeshAnalysis::Node node{{}, first, end};
        Bounds centersBounds;
        for (Index i = first; i < end; ++i) {
            const auto id = analysis.order[i];
            node.bounds.add(bounds[id].low);
            node.bounds.add(bounds[id].high);
            centersBounds.add(centers[id]);
        }
        const auto index = Index(analysis.nodes.size());
        analysis.nodes.push_back(node);
        if (end - first <= 12)
            return index;
        const auto extent = centersBounds.high - centersBounds.low;
        const int axis = extent.x() >= extent.y() && extent.x() >= extent.z() ? 0
                       : extent.y() >= extent.z() ? 1 : 2;
        const auto middle = first + (end - first) / 2;
        std::nth_element(analysis.order.begin() + first, analysis.order.begin() + middle,
                         analysis.order.begin() + end, [&](Index a, Index b) {
            return centers[a][axis] < centers[b][axis];
        });
        self(self, first, middle);
        const auto right = self(self, middle, end);
        analysis.nodes[index].right = right;
        return index;
    };
    if (count)
        build(build, 0, count);
}

void buildAdjacency(const Mesh &mesh, MeshAnalysis &analysis)
{
    analysis.welded = weld(mesh);
    analysis.edges.reserve(mesh.triangles.size());
    for (std::size_t j = 0; j < mesh.triangles.size(); j += 3)
        for (int k = 0; k < 3; ++k)
            analysis.edges.push_back({edge(analysis.welded[mesh.triangles[j + k]],
                analysis.welded[mesh.triangles[j + (k + 1) % 3]]), Index(j / 3)});
    std::ranges::sort(analysis.edges, {}, &MeshAnalysis::Adjacency::edge);
}

QVector3D transformedNormal(const QMatrix4x4 &transform, QVector3D normal)
{
    const auto m = transform.normalMatrix();
    return QVector3D(m(0, 0)*normal.x() + m(0, 1)*normal.y() + m(0, 2)*normal.z(),
                     m(1, 0)*normal.x() + m(1, 1)*normal.y() + m(1, 2)*normal.z(),
                     m(2, 0)*normal.x() + m(2, 1)*normal.y() + m(2, 2)*normal.z()).normalized();
}

}

Statistics meshStatistics(const Scene &scene, const InstanceMask *visibility)
{
    Statistics result;
    bool closed = true;
    double volume = 0;
    struct Topology {
        std::uint64_t boundary = 0, nonManifold = 0, winding = 0, degenerate = 0;
        bool hasErrors() const { return nonManifold || winding || degenerate; }
    };
    std::vector<std::optional<Topology>> topologies(scene.meshes.size());
    for (std::size_t i = 0; i < scene.instances.size(); ++i) {
        if (!visibleInstance(visibility, i))
            continue;
        const auto &instance = scene.instances[i];
        const auto &mesh = scene.meshes[instance.mesh];
        if (mesh.triangles.empty())
            continue;
        auto &counts = result.mesh;
        auto &topology = topologies[instance.mesh];
        if (!topology) {
            ++counts.uniqueMeshes;
            topology.emplace();
            struct Incidence { int count = 0; int balance = 0; };
            std::unordered_map<Edge, Incidence> edges;
            const auto ids = weld(mesh);
            for (std::size_t at = 0; at < mesh.triangles.size(); at += 3) {
                const auto p = triangle(mesh, at);
                const auto cross = QVector3D::crossProduct(p[1] - p[0], p[2] - p[0]);
                if (cross.isNull()) {
                    ++topology->degenerate;
                    continue;
                }
                for (int j = 0; j < 3; ++j) {
                    const Index a = ids[mesh.triangles[at + j]];
                    const Index b = ids[mesh.triangles[at + (j + 1) % 3]];
                    auto &entry = edges[edge(a, b)];
                    ++entry.count;
                    entry.balance += a < b ? 1 : -1;
                }
            }
            for (const auto &[key, incidence] : edges) {
                topology->boundary += incidence.count == 1;
                topology->nonManifold += incidence.count > 2;
                topology->winding += incidence.count == 2 && incidence.balance != 0;
            }
        }
        ++counts.meshes;
        counts.vertices += mesh.vertices.size();
        counts.triangles += mesh.triangles.size() / 3;
        counts.openMeshes += topology->boundary != 0;
        counts.meshesWithErrors += topology->hasErrors();
        counts.boundaryEdges += topology->boundary;
        counts.nonManifoldEdges += topology->nonManifold;
        counts.windingErrors += topology->winding;
        counts.degenerateTriangles += topology->degenerate;
        const bool watertight = !topology->boundary && !topology->hasErrors();
        closed &= watertight;
        const auto origin = instance.transform.map(mesh.bounds.center());
        double partVolume = 0;
        for (std::size_t i = 0; i < mesh.triangles.size(); i += 3) {
            auto p = triangle(mesh, i);
            for (auto &point : p) {
                const auto world = instance.transform.map(point);
                result.bounds.add(world);
                point = world - origin;
            }
            result.area += 0.5 * QVector3D::crossProduct(p[1] - p[0], p[2] - p[0]).length();
            if (watertight)
                partVolume += QVector3D::dotProduct(p[0], QVector3D::crossProduct(p[1], p[2])) / 6.0;
        }
        volume += std::abs(partVolume);
    }
    if (closed && result.mesh.meshes)
        result.volume = volume;
    return result;
}

std::optional<SurfaceHit> pickSurface(const Scene &scene, QVector3D start, QVector3D ray,
                                      const std::optional<Plane> &clip, const InstanceMask *visibility)
{
    float nearest = std::numeric_limits<float>::infinity();
    std::size_t hit = 0;
    Index seed = 0;
    for (std::size_t i = 0; i < scene.instances.size(); ++i) {
        if (!visibleInstance(visibility, i))
            continue;
        const auto &instance = scene.instances[i];
        const auto &mesh = scene.meshes[instance.mesh];
        bool invertible = false;
        const auto inverse = instance.transform.inverted(&invertible);
        if (!invertible)
            continue;
        const auto localStart = inverse.map(start);
        const auto localRay = inverse.mapVector(ray);
        if (!mesh.bounds.valid || !intersectsBox(mesh.bounds, localStart, localRay, nearest))
            continue;
        auto &index = *mesh.analysis;
        std::call_once(index.spatial, [&] { buildSpatialIndex(mesh, index); });
        const auto search = [&](auto &&self, Index at) -> void {
            const auto &node = index.nodes[at];
            if (!intersectsBox(node.bounds, localStart, localRay, nearest))
                return;
            if (node.right) {
                self(self, at + 1);
                self(self, node.right);
                return;
            }
            for (Index j = node.first; j < node.end; ++j) {
                const auto t = rayTriangle(localStart, localRay, triangle(mesh, std::size_t(index.order[j]) * 3));
                if (t && *t < nearest && (!clip || clip->distance(start + ray * *t) <= 0)) {
                    nearest = *t;
                    hit = i;
                    seed = index.order[j];
                }
            }
        };
        if (!index.nodes.empty())
            search(search, 0);
    }
    if (!std::isfinite(nearest))
        return {};
    return SurfaceHit{hit, seed, start + nearest * ray};
}

std::optional<FaceSelection> pickFace(const Scene &scene, QVector3D start, QVector3D ray,
                                     const std::optional<Plane> &clip, const InstanceMask *visibility)
{
    const auto hit = pickSurface(scene, start, ray, clip, visibility);
    return hit ? faceAt(scene, *hit, ray) : std::nullopt;
}

std::optional<FaceSelection> faceAt(const Scene &scene, const SurfaceHit &surface, QVector3D ray, bool featureEdgesOnly)
{
    const auto hit = surface.instance;
    const auto seed = surface.triangle;
    const auto &instance = scene.instances[hit];
    const auto &mesh = scene.meshes[instance.mesh];
    const auto p = triangle(mesh, std::size_t(seed) * 3);
    Plane local{p[0], QVector3D::normal(p[0], p[1], p[2])};
    Index cadFace = std::numeric_limits<Index>::max();
    if (scene.isCad) {
        cadFace = mesh.faces[seed];
        if (cadFace >= mesh.planes.size() || !mesh.planes[cadFace])
            return {};
        local = *mesh.planes[cadFace];
    }
    auto normal = transformedNormal(instance.transform, local.normal);
    if (QVector3D::dotProduct(normal, ray) > 0)
        normal = -normal;
    const auto worldPoint = instance.transform.map(local.point);
    const auto picked = surface.point;
    FaceSelection result{{picked - normal * QVector3D::dotProduct(normal, picked - worldPoint), normal},
                         {}, hit, {}};

    auto &adjacency = *mesh.analysis;
    std::call_once(adjacency.topology, [&] { buildAdjacency(mesh, adjacency); });
    const auto &ids = adjacency.welded;
    const float tolerance = std::max(mesh.bounds.radius() * 2e-5f, 1e-8f);
    const auto coplanar = [&](Index id) {
        if (scene.isCad)
            return mesh.faces[id] == cadFace;
        const auto t = triangle(mesh, std::size_t(id) * 3);
        return std::abs(QVector3D::dotProduct(local.normal, QVector3D::normal(t[0],t[1],t[2]))) >= 0.9998477f
            && std::ranges::all_of(t, [&](auto p) { return std::abs(local.distance(p)) <= tolerance; });
    };
    std::vector<Index> queue{seed};
    std::vector<bool> seen(mesh.triangles.size() / 3);
    seen[seed] = true;
    for (std::size_t q = 0; q < queue.size(); ++q) {
        const auto j = std::size_t(queue[q]) * 3;
        for (int k = 0; k < 3; ++k) {
            const auto key = edge(ids[mesh.triangles[j + k]], ids[mesh.triangles[j + (k + 1) % 3]]);
            const auto neighbors = std::ranges::equal_range(adjacency.edges, key, {}, &MeshAnalysis::Adjacency::edge);
            bool interior = false;
            bool featureEdge = std::ranges::distance(neighbors) != 2;
            for (const auto &neighbor : neighbors) {
                const auto id = neighbor.triangle;
                if (id == queue[q])
                    continue;
                if (!seen[id] && !coplanar(id)) {
                    const auto t = triangle(mesh, std::size_t(id) * 3);
                    const auto current = triangle(mesh, j);
                    featureEdge |= std::abs(QVector3D::dotProduct(QVector3D::normal(t[0], t[1], t[2]),
                        QVector3D::normal(current[0], current[1], current[2]))) < 0.9781476f;
                    continue;
                }
                interior = true;
                if (!seen[id]) {
                    seen[id] = true;
                    queue.push_back(id);
                }
            }
            if (!interior && (!featureEdgesOnly || featureEdge)) {
                result.outline.push_back(instance.transform.map(mesh.vertices[mesh.triangles[j + k]].point()));
                result.outline.push_back(instance.transform.map(mesh.vertices[mesh.triangles[j + (k + 1) % 3]].point()));
            }
        }
    }
    result.triangles = std::move(queue);
    return result;
}

std::vector<QVector3D> meshSection(const Scene &scene, const Plane &plane, const InstanceMask *visibility)
{
    std::vector<QVector3D> lines;
    const float epsilon = std::max(scene.bounds.radius() * 1e-7f, 1e-9f);
    for (std::size_t n = 0; n < scene.instances.size(); ++n) {
        if (!visibleInstance(visibility, n))
            continue;
        const auto &instance = scene.instances[n];
        const auto &mesh = scene.meshes[instance.mesh];
        for (std::size_t i = 0; i < mesh.triangles.size(); i += 3) {
            auto p = triangle(mesh, i);
            for (auto &point : p)
                point = instance.transform.map(point);
            std::array<float, 3> d{plane.distance(p[0]), plane.distance(p[1]), plane.distance(p[2])};
            if (std::ranges::all_of(d, [&](float v) { return std::abs(v) <= epsilon; }))
                continue;
            std::array<QVector3D, 3> crossings;
            int count = 0;
            for (int a = 0; a < 3; ++a) {
                const int b = (a + 1) % 3;
                if (std::abs(d[a]) <= epsilon)
                    crossings[count++] = p[a];
                else if ((d[a] < -epsilon && d[b] > epsilon) || (d[a] > epsilon && d[b] < -epsilon))
                    crossings[count++] = p[a] + (p[b] - p[a]) * (d[a] / (d[a] - d[b]));
            }
            if (count == 2) {
                lines.push_back(crossings[0]);
                lines.push_back(crossings[1]);
            }
        }
    }
    return lines;
}
}
