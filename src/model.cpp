#include "model.hpp"
#include "cost_estimator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <map>
#include <mutex>
#include <numeric>
#include <numbers>
#include <unordered_map>
#include <unordered_set>

namespace apium {

struct MeshTopology {
    std::uint64_t boundary = 0, nonManifold = 0, winding = 0, degenerate = 0;
    bool hasErrors() const { return nonManifold || winding || degenerate; }
    std::optional<double> volume;
};

struct MeshAnalysis {
    std::once_flag weldOnce;
    std::mutex statisticsMutex;
    std::optional<MeshTopology> statistics;
    struct Node {
        Bounds bounds;
        Index first, end, right = 0;
    };
    struct Adjacency { std::uint64_t edge; Index triangle; };
    std::once_flag spatial, topology, boundaries, creases;
    std::vector<Node> nodes;
    std::vector<Index> order, welded;
    std::vector<Adjacency> edges;
    std::mutex measureMutex;
    std::unordered_map<Index, std::shared_ptr<const MeshMeasurePatch>> measurePatches;
    std::unordered_map<std::uint64_t, MeasureLoop> boundaryLoops;
    std::vector<std::pair<Index, Index>> creaseEdges;
    std::vector<Index> creaseVertices;
    std::unordered_map<std::uint64_t, MeasureLoop> creaseLoops;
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

QString inferUnit(const Scene &scene)
{
    if (!scene.unit.isEmpty() || !scene.bounds.valid)
        return {};
    const double extent = (scene.bounds.high - scene.bounds.low).length();
    if (!std::isfinite(extent) || extent <= 0)
        return {};

    struct Sample { double size; double weight; };
    std::vector<Sample> samples;
    const auto add = [&](double size, double weight) {
        if (!std::isfinite(size) || size < extent * 0.015 || size > extent * 1.01)
            return;
        if (std::ranges::any_of(samples, [size](const Sample &sample) {
            return std::abs(std::log(sample.size / size)) < 0.012;
        }))
            return;
        if (samples.size() < 128)
            samples.push_back({size, weight});
    };
    std::size_t edges = 0;
    for (const auto &instance : scene.instances) {
        const auto &mesh = scene.meshes[instance.mesh];
        for (std::size_t i = 0; i + 2 < mesh.triangles.size() && edges < 30000; i += 3)
            for (int j = 0; j < 3; ++j, ++edges) {
                const auto a = instance.transform.map(mesh.vertices[mesh.triangles[i + j]].point());
                const auto b = instance.transform.map(mesh.vertices[mesh.triangles[i + (j + 1) % 3]].point());
                add((a - b).length(), 1);
            }

        // A circular rim has many angular positions at a common outer radius.
        // This excludes the four corners of a rectangular face.
        Bounds bounds;
        for (std::size_t i = 0; i < mesh.vertices.size() && i < 4096; ++i)
            bounds.add(instance.transform.map(mesh.vertices[i].point()));
        if (!bounds.valid)
            continue;
        for (const auto axes : {std::pair{0, 1}, std::pair{0, 2}, std::pair{1, 2}}) {
            const auto [x, y] = axes;
            const auto width = bounds.high[x] - bounds.low[x];
            const auto height = bounds.high[y] - bounds.low[y];
            if (width <= 0 || std::abs(width - height) > 0.02 * std::max(width, height))
                continue;
            const auto center = bounds.center();
            const double radius = (width + height) * 0.25;
            std::uint32_t sectors = 0;
            for (std::size_t i = 0; i < mesh.vertices.size() && i < 4096; ++i) {
                const auto point = instance.transform.map(mesh.vertices[i].point()) - center;
                const double distance = std::hypot(point[x], point[y]);
                if (std::abs(distance - radius) > radius * 0.025)
                    continue;
                const double angle = std::atan2(point[y], point[x]) + 3.141592653589793;
                sectors |= 1u << std::min(15, int(angle * (16 / (2 * 3.141592653589793))));
            }
            if (std::popcount(sectors) >= 8)
                add(2 * radius, 2);
        }
    }

    constexpr std::array metric{0.25, 0.5, 0.8, 1.0, 1.5, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0,
        8.0, 10.0, 12.0, 16.0, 20.0, 25.0, 30.0, 40.0, 50.0, 60.0, 80.0, 100.0,
        120.0, 150.0, 200.0, 250.0, 300.0, 400.0, 500.0, 600.0, 800.0, 1000.0};
    constexpr std::array imperial{1.0 / 32, 1.0 / 16, 1.0 / 8, 3.0 / 16, 1.0 / 4,
        5.0 / 16, 3.0 / 8, 1.0 / 2, 5.0 / 8, 3.0 / 4, 1.0, 1.25, 1.5, 2.0,
        3.0, 4.0, 6.0, 8.0, 12.0, 24.0};
    const auto nominal = [&](double millimeters) {
        return std::ranges::any_of(metric, [millimeters](double size) {
            return std::abs(std::log(millimeters / size)) < 0.012;
        }) || std::ranges::any_of(imperial, [millimeters](double size) {
            return std::abs(std::log(millimeters / (size * 25.4))) < 0.012;
        });
    };
    constexpr std::array candidates{QStringView{u"µm"}, QStringView{u"mm"}, QStringView{u"cm"},
        QStringView{u"m"}, QStringView{u"in"}, QStringView{u"ft"}};
    double best = 0, runnerUp = 0;
    QString result;
    for (const auto candidate : candidates) {
        const auto scale = unitToMillimeters(candidate);
        const double size = extent * scale;
        if (size < 0.1 || size > 10000)
            continue;
        double score = 0;
        int matches = 0;
        for (const auto &sample : samples)
            if (nominal(sample.size * scale)) {
                score += sample.weight;
                ++matches;
            }
        if (matches < 2)
            continue;
        score -= 0.35 * std::abs(std::log(size / 100));
        if (score > best) {
            runnerUp = best;
            best = score;
            result = candidate.toString();
        } else {
            runnerUp = std::max(runnerUp, score);
        }
    }
    return best >= 2 && best - runnerUp >= 1.5 ? result : QString{};
}

std::optional<std::pair<float, float>> planeRange(const Scene &scene, const Plane &plane, const InstanceMask *visibility)
{
    float low = std::numeric_limits<float>::infinity(), high = -low;
    for (std::size_t i = 0; i < scene.instances.size(); ++i) {
        if (!visibleInstance(visibility, i))
            continue;
        const auto &instance = scene.instances[i];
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
        mesh.bounds = {};
        for (const auto &vertex : mesh.vertices)
            mesh.bounds.add(vertex.point());
    }
    scene.bounds = visibleBounds(scene, nullptr);
    scene.triangles = 0;
    for (const auto &instance : scene.instances)
        scene.triangles += scene.meshes[instance.mesh].triangles.size() / 3;
    scene.inferredUnit = inferUnit(scene);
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

// Mesh data is immutable after finalize(). Publish the index only once complete,
// even if a background statistics job is cancelled during the first build.
struct AnalysisCancelled {};
void checkCancel(const Cancel &cancel)
{
    if (cancel && cancel->load(std::memory_order_relaxed))
        throw AnalysisCancelled{};
}

void weld(const Mesh &mesh, const Cancel &cancel = {})
{
    auto &analysis = *mesh.analysis;
    std::call_once(analysis.weldOnce, [&] {
        constexpr Index empty = std::numeric_limits<Index>::max();
        const auto size = std::bit_ceil(mesh.vertices.size() * 2 + 1);
        std::vector<Index> table(size, empty), ids;
        ids.reserve(mesh.vertices.size());
        const auto bits = [](float x) { return x == 0 ? 0u : std::bit_cast<unsigned>(x); };
        for (Index i = 0; i < mesh.vertices.size(); ++i) {
            if (i % 4096 == 0)
                checkCancel(cancel);
            const auto &v = mesh.vertices[i];
            auto hash = bits(v.x) * 73856093u ^ bits(v.y) * 19349663u ^ bits(v.z) * 83492791u;
            hash ^= hash >> 16;
            hash *= 0x7feb352du;
            auto at = (hash ^ (hash >> 15)) & (size - 1);
            while (table[at] != empty && mesh.vertices[table[at]].point() != v.point())
                at = (at + 1) & (size - 1);
            if (table[at] == empty)
                table[at] = i;
            ids.push_back(table[at]);
        }
        analysis.welded = std::move(ids);
    });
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
    weld(mesh);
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

bool detail::printRayHits(const Mesh &mesh, const QMatrix4x4 &inverse,
    const QMatrix4x4 &normalTransform, QVector3D start, QVector3D ray,
    std::vector<PrintRayHit> &hits, std::size_t &budget)
{
    const auto localStart = inverse.map(start);
    const auto localRay = inverse.mapVector(ray);
    if (!mesh.bounds.valid || !intersectsBox(mesh.bounds, localStart, localRay))
        return true;
    auto &index = *mesh.analysis;
    std::call_once(index.spatial, [&] { buildSpatialIndex(mesh, index); });
    const auto search = [&](auto &&self, Index at) -> bool {
        if (budget == 0)
            return false;
        --budget;
        const auto &node = index.nodes[at];
        if (!intersectsBox(node.bounds, localStart, localRay))
            return true;
        if (node.right)
            return self(self, at + 1) && self(self, node.right);
        for (Index j = node.first; j < node.end; ++j) {
            if (budget == 0)
                return false;
            --budget;
            const auto points = triangle(mesh, std::size_t(index.order[j]) * 3);
            if (const auto distance = rayTriangle(localStart, localRay, points)) {
                const auto normal = QVector3D::crossProduct(points[1] - points[0], points[2] - points[0]);
                const auto worldNormal = normalTransform.mapVector(normal);
                const auto length = worldNormal.length();
                if (length > 0)
                    hits.push_back({*distance, std::abs(worldNormal.z()) / length});
            }
        }
        return true;
    };
    return index.nodes.empty() || search(search, 0);
}

namespace {
double determinant(QVector3D a, QVector3D b, QVector3D c)
{
    return a.x() * (double(b.y()) * c.z() - double(b.z()) * c.y())
         + a.y() * (double(b.z()) * c.x() - double(b.x()) * c.z())
         + a.z() * (double(b.x()) * c.y() - double(b.y()) * c.x());
}

struct Shell {
    Bounds bounds;
    double volume = 0;
    Index first = 0;
};

// A closed shell subtends +/-4 pi at an interior point and zero outside.
// Only nested bounding boxes need this test. Solid angles avoid edge/vertex ray ties.
bool insideShell(const Mesh &mesh, const Shell &shell, const std::vector<Index> &next,
                 QVector3D point, const Cancel &cancel)
{
    double angle = 0;
    for (auto i = shell.first; i != 0; i = next[i - 1]) {
        checkCancel(cancel);
        auto [a, b, c] = triangle(mesh, 3 * (i - 1));
        a -= point;
        b -= point;
        c -= point;
        const double x = a.length(), y = b.length(), z = c.length();
        angle += std::atan2(determinant(a, b, c), x*y*z + x*QVector3D::dotProduct(b, c)
            + y*QVector3D::dotProduct(c, a) + z*QVector3D::dotProduct(a, b));
    }
    return std::abs(angle) > std::numbers::pi;
}

double shellVolume(const Mesh &mesh, std::vector<Index> &parents, const Cancel &cancel)
{
    std::vector<Shell> shells;
    std::unordered_map<Index, Index> ids;
    // Reuse the flattened component table for one-based linked triangle lists.
    for (Index i = 0; i < parents.size(); ++i) {
        if (i % 1024 == 0)
            checkCancel(cancel);
        const auto [it, added] = ids.try_emplace(parents[i], Index(shells.size()));
        if (added)
            shells.emplace_back();
        auto &shell = shells[it->second];
        parents[i] = std::exchange(shell.first, i + 1);
        const auto [a, b, c] = triangle(mesh, 3 * i);
        const auto origin = mesh.vertices[mesh.triangles[3 * it->first]].point();
        shell.volume += determinant(a - origin, b - origin, c - origin) / 6;
        shell.bounds.add(a);
        shell.bounds.add(b);
        shell.bounds.add(c);
    }

    std::ranges::sort(shells, [&](const Shell &a, const Shell &b) {
        checkCancel(cancel);
        return a.bounds.low.x() < b.bounds.low.x();
    });
    for (auto &shell : shells)
        shell.volume = std::abs(shell.volume);
    double sum = 0;
    for (std::size_t i = 0; i < shells.size(); ++i) {
        checkCancel(cancel);
        const auto &outer = shells[i];
        sum += outer.volume;
        const auto &box = outer.bounds;
        for (std::size_t j = i + 1; j < shells.size() && shells[j].bounds.low.x() < box.high.x(); ++j) {
            checkCancel(cancel);
            auto &inner = shells[j];
            const auto &b = inner.bounds;
            if (b.low.x() <= box.low.x() || b.low.y() <= box.low.y() || b.low.z() <= box.low.z()
                || b.high.x() >= box.high.x() || b.high.y() >= box.high.y() || b.high.z() >= box.high.z())
                continue;
            const auto sample = mesh.vertices[mesh.triangles[3 * (inner.first - 1)]].point();
            if (insideShell(mesh, outer, parents, sample, cancel))
                inner.volume = -inner.volume;
        }
    }
    return sum;
}

MeshTopology analyzeTopology(const Mesh &mesh, const Cancel &cancel)
{
    auto &cache = *mesh.analysis;
    const std::lock_guard lock(cache.statisticsMutex);
    checkCancel(cancel);
    if (cache.statistics)
        return *cache.statistics;
    weld(mesh, cancel);
    const auto &ids = cache.welded;
    const auto &indices = mesh.triangles;
    MeshTopology result;
    std::vector<Index> parents(indices.size() / 3);
    std::iota(parents.begin(), parents.end(), Index{});
    const auto root = [&](Index i) {
        while (parents[i] != i) {
            parents[i] = parents[parents[i]];
            i = parents[i];
        }
        return i;
    };

    // Store a reference to the first directed edge, not copies of its endpoints.
    // Allocate for the worst case (all triangles disconnected).
    enum class State : unsigned char { Empty, Single, Paired, Reversed, Multiple };
    const auto capacity = std::bit_ceil(indices.size() + indices.size() / 4 + 1);
    std::vector<Index> first(capacity);
    std::vector<State> states(capacity);
    const auto from = [&](Index i) { return ids[indices[i]]; };
    const auto to = [&](Index i) { return from(i % 3 == 2 ? i - 2 : i + 1); };
    for (Index i = 0; i < indices.size(); i += 3) {
        if (i % 3072 == 0)
            checkCancel(cancel);
        const auto [p, q, r] = triangle(mesh, i);
        if (QVector3D::crossProduct(q - p, r - p).isNull()) {
            ++result.degenerate;
            continue;
        }
        for (Index j = i; j < i + 3; ++j) {
            const Index a = from(j), b = to(j);
            const auto key = edge(a, b);
            const auto hash = (key ^ (key >> 31)) * 0x9e3779b97f4a7c15ULL;
            auto at = (hash ^ (hash >> 32)) & (capacity - 1);
            while (states[at] != State::Empty && edge(from(first[at]), to(first[at])) != key)
                at = (at + 1) & (capacity - 1);
            auto &state = states[at];
            if (state == State::Empty) {
                first[at] = j;
                state = State::Single;
                ++result.boundary;
            } else if (state == State::Single) {
                --result.boundary;
                const bool reversed = from(first[at]) == a;
                result.winding += reversed;
                state = reversed ? State::Reversed : State::Paired;
                const auto x = root(first[at] / 3), y = root(i / 3);
                parents[std::max(x, y)] = std::min(x, y);
            } else if (state != State::Multiple) {
                result.winding -= state == State::Reversed;
                ++result.nonManifold;
                state = State::Multiple;
            }
        }
    }
    if (!result.boundary && !result.hasErrors()) {
        for (Index i = 0; i < parents.size(); ++i) {
            if (i % 4096 == 0)
                checkCancel(cancel);
            parents[i] = root(i);
        }
        result.volume = shellVolume(mesh, parents, cancel);
    }
    cache.statistics = result;
    return result;
}
}

bool intersectsFrustum(const Bounds &bounds, const QMatrix4x4 &clip)
{
    if (!bounds.valid)
        return false;
    // The viewer uses orthographic projection. Project the box's half-extents
    // onto the clip axes, before the backend-specific depth/Y correction.
    const auto center = clip.map(bounds.center());
    const auto extent = (bounds.high - bounds.low) * 0.5f;
    for (int row = 0; row < 3; ++row) {
        const float reach = std::abs(clip(row, 0)) * extent.x() + std::abs(clip(row, 1)) * extent.y()
            + std::abs(clip(row, 2)) * extent.z();
        if (std::abs(center[row]) > 1.00001f + reach)
            return false;
    }
    return true;
}

std::vector<Index> wireIndices(const Mesh &mesh, const Cancel &cancel)
try {
    checkCancel(cancel);
    weld(mesh, cancel);
    const auto &ids = mesh.analysis->welded;
    const auto &indices = mesh.triangles;
    const auto capacity = std::bit_ceil(indices.size() + indices.size() / 4 + 1);
    std::vector<Edge> table(capacity);
    std::vector<Index> lines;
    lines.reserve(indices.size());
    for (std::size_t i = 0; i < indices.size(); ++i) {
        if (i % 4096 == 0)
            checkCancel(cancel);
        const auto a = ids[indices[i]], b = ids[indices[i % 3 == 2 ? i - 2 : i + 1]];
        if (a == b)
            continue;
        const auto key = edge(a, b);
        const auto hash = (key ^ (key >> 31)) * 0x9e3779b97f4a7c15ULL;
        auto at = (hash ^ (hash >> 32)) & (capacity - 1);
        while (table[at] && table[at] != key)
            at = (at + 1) & (capacity - 1);
        if (!table[at]) {
            table[at] = key;
            lines.push_back(a);
            lines.push_back(b);
        }
    }
    return lines;
} catch (const AnalysisCancelled &) {
    return {};
}

std::optional<double> meshSolidVolume(const Mesh &mesh, const Cancel &cancel)
{
    try {
        return analyzeTopology(mesh, cancel).volume;
    } catch (const AnalysisCancelled &) {
        return {};
    }
}

Statistics meshStatistics(const Scene &scene, const InstanceMask *visibility, const Cancel &cancel)
try {
    checkCancel(cancel);
    Statistics result;
    bool closed = true;
    double volume = 0;
    std::vector<bool> counted(scene.meshes.size());
    for (std::size_t i = 0; i < scene.instances.size(); ++i) {
        checkCancel(cancel);
        if (!visibleInstance(visibility, i))
            continue;
        const auto &instance = scene.instances[i];
        const auto &mesh = scene.meshes[instance.mesh];
        if (mesh.triangles.empty())
            continue;
        auto &counts = result.mesh;
        const auto topology = analyzeTopology(mesh, cancel);
        counts.uniqueMeshes += !counted[instance.mesh];
        counted[instance.mesh] = true;
        ++counts.meshes;
        counts.vertices += mesh.vertices.size();
        counts.triangles += mesh.triangles.size() / 3;
        counts.openMeshes += topology.boundary != 0;
        counts.meshesWithErrors += topology.hasErrors();
        counts.boundaryEdges += topology.boundary;
        counts.nonManifoldEdges += topology.nonManifold;
        counts.windingErrors += topology.winding;
        counts.degenerateTriangles += topology.degenerate;
        if (topology.volume)
            volume += *topology.volume * std::abs(instance.transform.determinant());
        else
            closed = false;
        for (std::size_t j = 0; j < mesh.triangles.size(); j += 3) {
            if (j % 3072 == 0)
                checkCancel(cancel);
            auto p = triangle(mesh, j);
            for (auto &point : p) {
                point = instance.transform.map(point);
                result.bounds.add(point);
            }
            result.area += 0.5 * QVector3D::crossProduct(p[1] - p[0], p[2] - p[0]).length();
        }
    }
    if (closed && result.mesh.meshes)
        result.volume = volume;
    return result;
} catch (const AnalysisCancelled &) {
    return {};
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

namespace {
std::optional<FaceSelection> collectFace(const Mesh &mesh, Index seed, bool cad, bool featureEdgesOnly)
{
    const auto p = triangle(mesh, std::size_t(seed) * 3);
    Plane local{p[0], QVector3D::normal(p[0], p[1], p[2])};
    Index cadFace = std::numeric_limits<Index>::max();
    if (cad) {
        cadFace = mesh.faces[seed];
        if (cadFace >= mesh.planes.size() || !mesh.planes[cadFace])
            return {};
        local = *mesh.planes[cadFace];
    }
    FaceSelection result{local};

    auto &adjacency = *mesh.analysis;
    std::call_once(adjacency.topology, [&] { buildAdjacency(mesh, adjacency); });
    const auto &ids = adjacency.welded;
    const float tolerance = std::max(mesh.bounds.radius() * (featureEdgesOnly ? 2e-6f : 2e-5f), 1e-8f);
    const auto coplanar = [&](Index id) {
        if (cad)
            return mesh.faces[id] == cadFace;
        const auto t = triangle(mesh, std::size_t(id) * 3);
        const auto minAlignment = featureEdgesOnly ? 0.9999996f : 0.9998477f;
        return std::abs(QVector3D::dotProduct(local.normal, QVector3D::normal(t[0],t[1],t[2]))) >= minAlignment
            && std::ranges::all_of(t, [&](auto p) { return std::abs(local.distance(p)) <= tolerance; });
    };
    std::vector<Index> queue{seed};
    std::vector<bool> seen(featureEdgesOnly ? 0 : mesh.triangles.size() / 3);
    std::unordered_set<Index> sparse;
    const auto visited = [&](Index id) { return featureEdgesOnly ? sparse.contains(id) : seen[id]; };
    const auto visit = [&](Index id) {
        if (featureEdgesOnly)
            sparse.insert(id);
        else
            seen[id] = true;
    };
    visit(seed);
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
                if (!visited(id) && !coplanar(id)) {
                    const auto t = triangle(mesh, std::size_t(id) * 3);
                    const auto current = triangle(mesh, j);
                    featureEdge |= std::abs(QVector3D::dotProduct(QVector3D::normal(t[0], t[1], t[2]),
                        QVector3D::normal(current[0], current[1], current[2]))) < 0.9781476f;
                    continue;
                }
                interior = true;
                if (!visited(id)) {
                    visit(id);
                    queue.push_back(id);
                }
            }
            if (!interior && (!featureEdgesOnly || featureEdge)) {
                result.outline.push_back(mesh.vertices[mesh.triangles[j + k]].point());
                result.outline.push_back(mesh.vertices[mesh.triangles[j + (k + 1) % 3]].point());
            }
        }
    }
    result.triangles = std::move(queue);
    return result;
}
}

std::optional<FaceSelection> faceAt(const Scene &scene, const SurfaceHit &surface, QVector3D ray)
{
    const auto &instance = scene.instances[surface.instance];
    auto result = collectFace(scene.meshes[instance.mesh], surface.triangle, scene.isCad, false);
    if (!result)
        return {};
    const auto worldPoint = instance.transform.map(result->plane.point);
    auto normal = transformedNormal(instance.transform, result->plane.normal);
    if (QVector3D::dotProduct(normal, ray) > 0)
        normal = -normal;
    result->instance = surface.instance;
    result->plane = {surface.point - normal * QVector3D::dotProduct(normal, surface.point - worldPoint), normal};
    for (auto &point : result->outline)
        point = instance.transform.map(point);
    return result;
}

std::shared_ptr<const MeshMeasurePatch> meshMeasurePatch(const Scene &scene, const SurfaceHit &hit)
{
    const auto &mesh = scene.meshes[scene.instances[hit.instance].mesh];
    auto &analysis = *mesh.analysis;
    const std::lock_guard lock(analysis.measureMutex);
    if (const auto cached = analysis.measurePatches.find(hit.triangle); cached != analysis.measurePatches.end())
        return cached->second;
    auto face = collectFace(mesh, hit.triangle, scene.isCad, true);
    if (!face)
        return {};

    auto patch = std::make_shared<MeshMeasurePatch>();
    patch->plane = face->plane;
    struct Node { QVector3D point; std::vector<std::pair<Index, std::size_t>> edges; };
    std::vector<Node> nodes;
    std::map<std::array<float, 3>, Index> ids;
    std::vector<bool> used;
    const auto node = [&](QVector3D point) {
        const auto [it, added] = ids.try_emplace({point.x(), point.y(), point.z()}, Index(nodes.size()));
        if (added)
            nodes.push_back({point, {}});
        return it->second;
    };
    for (std::size_t i = 0; i < face->outline.size(); i += 2) {
        const auto a = node(face->outline[i]), b = node(face->outline[i + 1]);
        if (a == b || std::ranges::any_of(nodes[a].edges, [b](const auto &edge) { return edge.first == b; }))
            continue;
        const auto id = used.size();
        used.push_back(false);
        nodes[a].edges.emplace_back(b, id);
        nodes[b].edges.emplace_back(a, id);
    }
    const auto trace = [&](Index start, Index next, std::size_t id) {
        if (used[id])
            return;
        auto &path = patch->paths.emplace_back();
        path.push_back(nodes[start].point);
        while (!used[id]) {
            used[id] = true;
            path.push_back(nodes[next].point);
            if (next == start || nodes[next].edges.size() != 2)
                break;
            const auto &edges = nodes[next].edges;
            const auto &other = edges[edges[0].second == id ? 1 : 0];
            next = other.first;
            id = other.second;
        }
    };
    for (const bool branches : {true, false})
        for (Index i = 0; i < nodes.size(); ++i)
            if ((nodes[i].edges.size() != 2) == branches)
                for (const auto &[next, id] : nodes[i].edges)
                    trace(i, next, id);
    // A flat pair of triangles on a curved, tessellated wall is not sufficient evidence for a plane.
    patch->planar = !patch->plane.normal.isNull() && (scene.isCad || face->triangles.size() > 2
        || std::ranges::any_of(patch->paths, [](const auto &path) { return path.size() > 3 && path.front() == path.back(); }));
    // Keep a bounded cache when hovering across millions of isolated mesh facets.
    constexpr std::size_t maxCachedTriangles = 131072;
    if (analysis.measurePatches.size() >= maxCachedTriangles)
        analysis.measurePatches.clear();
    analysis.measurePatches.try_emplace(hit.triangle, patch);
    for (const auto id : face->triangles) {
        if (analysis.measurePatches.size() >= maxCachedTriangles)
            break;
        analysis.measurePatches.try_emplace(id, patch);
    }
    return patch;
}

std::vector<Index> meshMeasureNeighbors(const Scene &scene, const SurfaceHit &hit, float tolerance)
{
    const auto &instance = scene.instances[hit.instance];
    const auto &mesh = scene.meshes[instance.mesh];
    auto &analysis = *mesh.analysis;
    std::call_once(analysis.topology, [&] { buildAdjacency(mesh, analysis); });
    const auto offset = std::size_t(hit.triangle) * 3;
    std::vector<Index> result;
    for (int i = 0; i < 3; ++i) {
        const auto a = mesh.triangles[offset + i], b = mesh.triangles[offset + (i + 1) % 3];
        const auto start = instance.transform.map(mesh.vertices[a].point());
        const auto step = instance.transform.map(mesh.vertices[b].point()) - start;
        const auto length = step.lengthSquared();
        if (length <= 0)
            continue;
        const auto t = std::clamp(QVector3D::dotProduct(hit.point - start, step) / length, 0.f, 1.f);
        if ((hit.point - (start + t * step)).lengthSquared() > tolerance * tolerance)
            continue;
        const auto key = edge(analysis.welded[a], analysis.welded[b]);
        const auto adjacent = std::ranges::equal_range(analysis.edges, key, {}, &MeshAnalysis::Adjacency::edge);
        if (std::ranges::distance(adjacent) == 2)
            for (const auto &entry : adjacent)
                if (entry.triangle != hit.triangle && std::ranges::find(result, entry.triangle) == result.end())
                    result.push_back(entry.triangle);
    }
    return result;
}

namespace {
void buildBoundaryLoops(const Mesh &mesh, MeshAnalysis &analysis)
{
    struct Node { QVector3D point; std::vector<Index> neighbors; };
    std::unordered_map<Index, Node> nodes;
    const auto &edges = analysis.edges;
    for (std::size_t first = 0; first < edges.size();) {
        std::size_t next = first + 1;
        while (next < edges.size() && edges[first].edge == edges[next].edge)
            ++next;
        if (next == first + 1) {
            const auto key = edges[first].edge;
            const auto a = Index(key >> 32), b = Index(key);
            if (a != b) {
                const auto offset = std::size_t(edges[first].triangle) * 3;
                for (int i = 0; i < 3; ++i) {
                    const auto vertex = mesh.triangles[offset + i];
                    const auto id = analysis.welded[vertex];
                    if (id == a || id == b) {
                        auto &node = nodes[id];
                        node.point = mesh.vertices[vertex].point();
                        const auto neighbor = id == a ? b : a;
                        if (std::ranges::find(node.neighbors, neighbor) == node.neighbors.end())
                            node.neighbors.push_back(neighbor);
                    }
                }
            }
        }
        first = next;
    }

    std::unordered_set<Index> visited;
    for (const auto &[start, node] : nodes) {
        if (node.neighbors.size() != 2 || visited.contains(start))
            continue;
        std::vector<Index> loop{start};
        visited.insert(start);
        auto previous = start, current = node.neighbors.front();
        while (current != start && nodes.at(current).neighbors.size() == 2 && visited.insert(current).second) {
            loop.push_back(current);
            const auto &neighbors = nodes.at(current).neighbors;
            const auto next = neighbors[neighbors.front() == previous ? 1 : 0];
            previous = current;
            current = next;
        }
        if (current != start || loop.size() < 8)
            continue;
        loop.push_back(start);
        auto points = std::make_shared<std::vector<QVector3D>>();
        points->reserve(loop.size());
        for (const auto id : loop)
            points->push_back(nodes.at(id).point);
        for (std::size_t i = 1; i < loop.size(); ++i)
            analysis.boundaryLoops.emplace(edge(loop[i - 1], loop[i]), points);
    }
}
}

std::vector<MeasureLoop> meshMeasureLoops(const Scene &scene, const SurfaceHit &hit)
{
    const auto &mesh = scene.meshes[scene.instances[hit.instance].mesh];
    auto &analysis = *mesh.analysis;
    std::call_once(analysis.topology, [&] { buildAdjacency(mesh, analysis); });
    const auto offset = std::size_t(hit.triangle) * 3;
    const auto at = [&](int i) { return analysis.welded[mesh.triangles[offset + i]]; };
    std::vector<MeasureLoop> result;
    for (const auto key : {edge(at(0), at(1)), edge(at(1), at(2)), edge(at(2), at(0))}) {
        const auto adjacent = std::ranges::equal_range(analysis.edges, key, {}, &MeshAnalysis::Adjacency::edge);
        if (std::ranges::distance(adjacent) != 1)
            continue;
        std::call_once(analysis.boundaries, [&] { buildBoundaryLoops(mesh, analysis); });
        if (const auto it = analysis.boundaryLoops.find(key); it != analysis.boundaryLoops.end()
            && std::ranges::find(result, it->second) == result.end())
            result.push_back(it->second);
    }
    return result;
}

namespace {
constexpr float creaseAlignment = 0.99863f;

void buildMeasureCreases(const Mesh &mesh, MeshAnalysis &analysis)
{
    auto &vertices = analysis.creaseVertices;
    vertices.resize(mesh.vertices.size());
    for (Index i = 0; i < mesh.vertices.size(); ++i)
        vertices[analysis.welded[i]] = i;
    std::vector<QVector3D> normals;
    normals.reserve(mesh.triangles.size() / 3);
    for (std::size_t i = 0; i < mesh.triangles.size(); i += 3) {
        const auto p = triangle(mesh, i);
        normals.push_back(QVector3D::normal(p[0], p[1], p[2]));
    }
    const auto &edges = analysis.edges;
    for (std::size_t first = 0; first < edges.size();) {
        std::size_t next = first + 1;
        while (next < edges.size() && edges[first].edge == edges[next].edge)
            ++next;
        if (next == first + 2) {
            const auto u = normals[edges[first].triangle], v = normals[edges[first + 1].triangle];
            const auto key = edges[first].edge;
            const auto a = Index(key >> 32), b = Index(key);
            if (a != b && !u.isNull() && !v.isNull()
                && std::abs(QVector3D::dotProduct(u, v)) < creaseAlignment) {
                analysis.creaseEdges.emplace_back(a, b);
                analysis.creaseEdges.emplace_back(b, a);
            }
        }
        first = next;
    }
    std::ranges::sort(analysis.creaseEdges);
}

MeasureLoop traceMeasureRim(const Mesh &mesh, MeshAnalysis &analysis, std::uint64_t key)
{
    const auto position = [&](Index id) { return mesh.vertices[analysis.creaseVertices[id]].point(); };
    const auto trace = [&](Index start, Index first) -> MeasureLoop {
        std::vector<Index> chain{start, first};
        const auto base = position(start);
        const auto step = position(first) - base;
        const float planeTolerance = std::max(step.length() * 0.025f, mesh.bounds.radius() * 1e-6f);
        QVector3D normal;
        // A near-planar tangent continuation follows the rim through junctions with other creases.
        while (chain.size() < 2048) {
            const auto id = chain.back();
            const auto at = position(id);
            const auto before = chain[chain.size() - 2];
            const auto tangent = (at - position(before)).normalized();
            const auto neighbors = std::ranges::equal_range(analysis.creaseEdges, id, {},
                &std::pair<Index, Index>::first);
            std::optional<Index> next;
            float best = 0.55f;
            for (const auto &[from, to] : neighbors) {
                if (to == before || (to == start && chain.size() < 8))
                    continue;
                const auto point = position(to);
                if (!normal.isNull() && std::abs(QVector3D::dotProduct(normal, point - base)) > planeTolerance)
                    continue;
                const auto alignment = QVector3D::dotProduct(tangent, (point - at).normalized());
                if (alignment > best) {
                    best = alignment;
                    next = to;
                }
            }
            if (!next)
                return {};
            if (*next == start) {
                chain.push_back(start);
                auto result = std::make_shared<std::vector<QVector3D>>();
                result->reserve(chain.size());
                for (std::size_t i = 0; i < chain.size(); ++i) {
                    result->push_back(position(chain[i]));
                    if (i) {
                        auto &cached = analysis.creaseLoops[edge(chain[i - 1], chain[i])];
                        if (!cached)
                            cached = result;
                    }
                }
                return result;
            }
            if (std::ranges::find(chain, *next) != chain.end())
                return {};
            if (normal.isNull() && best < 0.99999f)
                normal = QVector3D::crossProduct(tangent, (position(*next) - at).normalized()).normalized();
            chain.push_back(*next);
        }
        return {};
    };
    const auto a = Index(key >> 32), b = Index(key);
    if (auto result = trace(a, b))
        return result;
    return trace(b, a);
}
}

std::vector<MeasureLoop> meshMeasureRims(const Scene &scene, const SurfaceHit &hit, float tolerance)
{
    const auto &instance = scene.instances[hit.instance];
    const auto &mesh = scene.meshes[instance.mesh];
    auto &analysis = *mesh.analysis;
    std::call_once(analysis.topology, [&] { buildAdjacency(mesh, analysis); });
    const auto offset = std::size_t(hit.triangle) * 3;
    const auto local = triangle(mesh, offset);
    const auto normal = QVector3D::normal(local[0], local[1], local[2]);
    std::vector<MeasureLoop> result;
    for (int i = 0; i < 3; ++i) {
        const auto a = instance.transform.map(local[i]);
        const auto step = instance.transform.map(local[(i + 1) % 3]) - a;
        const auto length = step.lengthSquared();
        if (length <= 0)
            continue;
        const auto along = std::clamp(QVector3D::dotProduct(hit.point - a, step) / length, 0.f, 1.f);
        if ((hit.point - (a + along * step)).lengthSquared() > tolerance * tolerance)
            continue;
        const auto key = edge(analysis.welded[mesh.triangles[offset + i]],
                              analysis.welded[mesh.triangles[offset + (i + 1) % 3]]);
        const auto adjacent = std::ranges::equal_range(analysis.edges, key, {}, &MeshAnalysis::Adjacency::edge);
        if (std::ranges::distance(adjacent) != 2 || normal.isNull())
            continue;
        const auto &other = adjacent[adjacent.front().triangle == hit.triangle ? 1 : 0];
        const auto p = triangle(mesh, std::size_t(other.triangle) * 3);
        const auto n = QVector3D::normal(p[0], p[1], p[2]);
        if (n.isNull() || std::abs(QVector3D::dotProduct(normal, n)) >= creaseAlignment)
            continue;
        std::call_once(analysis.creases, [&] { buildMeasureCreases(mesh, analysis); });
        const std::lock_guard lock(analysis.measureMutex);
        if (analysis.creaseLoops.size() >= 32768)
            analysis.creaseLoops.clear();
        auto it = analysis.creaseLoops.find(key);
        const auto loop = it != analysis.creaseLoops.end() ? it->second : traceMeasureRim(mesh, analysis, key);
        analysis.creaseLoops.try_emplace(key, loop);
        if (loop && std::ranges::find(result, loop) == result.end())
            result.push_back(loop);
    }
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
