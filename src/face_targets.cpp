#include "model.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numeric>
#include <ranges>
#include <utility>

namespace apium {
namespace {
// Coordinates are normalized to the radius of the visible model.
constexpr float tolerance = 0.00015f;
using Triangle = std::array<std::size_t, 3>;

struct HullFace {
    Triangle vertices;
    Plane plane;
    std::vector<std::size_t> outside;
};

struct Facet {
    Plane plane;
    std::vector<QVector3D> vertices;
};

Plane trianglePlane(QVector3D a, QVector3D b, QVector3D c)
{
    const auto normal = QVector3D::crossProduct(b - a, c - a);
    const auto length = normal.length();
    return {a, length > 1e-12f ? normal / length : QVector3D{}};
}

std::vector<Facet> hullFacets(const std::vector<QVector3D> &points, const Cancel &cancel)
{
    if (points.size() < 3)
        return {};
    const auto farthest = [&](auto distance) {
        return std::size_t(std::ranges::max_element(points, {}, distance) - points.begin());
    };
    const auto a = farthest([](QVector3D p) { return -p.x(); });
    const auto b = farthest([&](QVector3D p) { return (p - points[a]).lengthSquared(); });
    const auto ab = points[b] - points[a];
    const auto c = farthest([&](QVector3D p) {
        return QVector3D::crossProduct(ab, p - points[a]).lengthSquared();
    });
    const auto base = trianglePlane(points[a], points[b], points[c]);
    if (base.normal.isNull())
        return {};
    const auto d = farthest([&](QVector3D p) { return std::abs(base.distance(p)); });
    if (std::abs(base.distance(points[d])) <= tolerance)
        return {{base, points}, {{base.point, -base.normal}, points}};

    const auto interior = (points[a] + points[b] + points[c] + points[d]) * 0.25f;
    const auto makeFace = [&](Triangle vertices) {
        auto plane = trianglePlane(points[vertices[0]], points[vertices[1]], points[vertices[2]]);
        if (plane.distance(interior) > 0) {
            std::swap(vertices[1], vertices[2]);
            plane.normal = -plane.normal;
        }
        return HullFace{vertices, plane};
    };
    std::vector<HullFace> faces{makeFace({a,b,c}), makeFace({a,b,d}), makeFace({a,c,d}), makeFace({b,c,d})};
    const auto assign = [&](std::size_t point, std::size_t first) {
        float distance = tolerance;
        auto best = faces.size();
        for (auto i = first; i < faces.size(); ++i) {
            const auto candidate = faces[i].plane.distance(points[point]);
            if (candidate > distance) {
                best = i;
                distance = candidate;
            }
        }
        if (best != faces.size())
            faces[best].outside.push_back(point);
    };
    for (std::size_t i = 0; i < points.size(); ++i)
        assign(i, 0);

    // Replace the visible side of the hull and redistribute only its outside points.
    while (!*cancel) {
        const auto seed = std::ranges::find_if(faces, [](const auto &face) { return !face.outside.empty(); });
        if (seed == faces.end())
            break;
        const auto eye = *std::ranges::max_element(seed->outside, {}, [&](std::size_t index) {
            return seed->plane.distance(points[index]);
        });
        std::map<std::pair<std::size_t, std::size_t>, std::pair<std::size_t, std::size_t>> horizon;
        std::vector<std::size_t> outside;
        std::erase_if(faces, [&](const auto &face) {
            if (face.plane.distance(points[eye]) <= tolerance * 0.1f)
                return false;
            for (int i = 0; i < 3; ++i) {
                const auto from = face.vertices[i], to = face.vertices[(i + 1) % 3];
                const auto key = std::minmax(from, to);
                if (!horizon.try_emplace(key, from, to).second)
                    horizon.erase(key);
            }
            outside.insert(outside.end(), face.outside.begin(), face.outside.end());
            return true;
        });
        const auto first = faces.size();
        for (const auto &[key, edge] : horizon) {
            auto face = makeFace({edge.first, edge.second, eye});
            if (!face.plane.normal.isNull())
                faces.push_back(std::move(face));
        }
        for (const auto index : outside)
            if (index != eye)
                assign(index, first);
    }

    std::vector<Facet> result;
    if (*cancel)
        return result;
    for (const auto &face : faces) {
        auto match = std::ranges::find_if(result, [&](const auto &facet) {
            return QVector3D::dotProduct(facet.plane.normal, face.plane.normal) > 0.999998f
                && std::ranges::all_of(face.vertices, [&](std::size_t index) {
                    return std::abs(facet.plane.distance(points[index])) <= 2 * tolerance;
                });
        });
        if (match == result.end()) {
            result.push_back({face.plane});
            match = std::prev(result.end());
        }
        for (const auto i : face.vertices)
            match->vertices.push_back(points[i]);
    }
    return result;
}

std::vector<QVector3D> orderedPolygon(const Facet &facet)
{
    const auto n = facet.plane.normal;
    const auto u = QVector3D::crossProduct(std::abs(n.z()) > 0.9f ? QVector3D(0, 1, 0) : QVector3D(0, 0, 1), n).normalized();
    const auto v = QVector3D::crossProduct(n, u);
    std::vector<std::pair<float, float>> points;
    points.reserve(facet.vertices.size());
    for (const auto point : facet.vertices) {
        const auto local = point - facet.plane.point;
        points.emplace_back(QVector3D::dotProduct(local, u), QVector3D::dotProduct(local, v));
    }
    std::ranges::sort(points);
    const auto last = std::ranges::unique(points).begin();
    points.erase(last, points.end());
    if (points.size() < 3)
        return {};

    std::vector<std::pair<float, float>> boundary;
    const auto append = [&](const auto &ordered, std::size_t start) {
        for (const auto &p : ordered) {
            while (boundary.size() >= start + 2) {
                const auto a = boundary[boundary.size() - 2], b = boundary.back();
                if ((b.first - a.first) * (p.second - a.second) > (b.second - a.second) * (p.first - a.first))
                    break;
                boundary.pop_back();
            }
            boundary.push_back(p);
        }
        boundary.pop_back();
    };
    append(points, 0);
    append(points | std::views::reverse, boundary.size());

    std::vector<QVector3D> polygon;
    for (const auto &[x, y] : boundary)
        polygon.push_back(facet.plane.point + x * u + y * v);
    return polygon;
}
}

std::vector<FaceTarget> faceTargets(const Scene &scene, const InstanceMask *visibility, const Cancel &cancel)
{
    const auto bounds = visibleBounds(scene, visibility);
    const auto center = bounds.center();
    const auto radius = bounds.radius();
    if (!(radius > 0) || *cancel)
        return {};
    std::vector<QVector3D> points;
    for (std::size_t i = 0; i < scene.instances.size() && !*cancel; ++i) {
        if (!visibleInstance(visibility, i))
            continue;
        const auto &instance = scene.instances[i];
        for (const auto &vertex : scene.meshes[instance.mesh].vertices) {
            if (*cancel)
                return {};
            const auto point = (instance.transform.map(vertex.point()) - center) / radius;
            if (std::isfinite(point.x()) && std::isfinite(point.y()) && std::isfinite(point.z()))
                points.push_back(point);
        }
    }

    std::vector<std::pair<float, FaceTarget>> ranked;
    for (const auto &facet : hullFacets(points, cancel)) {
        if (*cancel)
            return {};
        auto polygon = orderedPolygon(facet);
        if (polygon.size() < 3)
            continue;
        const auto first = polygon.front();
        float area = 0;
        for (std::size_t i = 2; i < polygon.size(); ++i)
            area += QVector3D::crossProduct(polygon[i - 1] - first, polygon[i] - first).length() * 0.5f;
        if (area < 0.001f)
            continue;
        const auto centroid = std::accumulate(polygon.begin(), polygon.end(), QVector3D{}) / float(polygon.size());
        for (auto &point : polygon)
            point = point * 0.90f + centroid * 0.10f;
        FaceTarget target{{center + radius * facet.plane.point, facet.plane.normal}};
        for (std::size_t i = 0; i < polygon.size(); ++i) {
            const auto corner = polygon[i];
            const auto previous = polygon[(i + polygon.size() - 1) % polygon.size()];
            const auto next = polygon[(i + 1) % polygon.size()];
            const auto start = 0.84f * corner + 0.16f * previous;
            const auto end = 0.84f * corner + 0.16f * next;
            for (int step = 0; step <= 4; ++step) {
                const auto t = step * 0.25f, r = 1 - t;
                target.polygon.push_back(center + radius * (r*r*start + 2*r*t*corner + t*t*end));
            }
        }
        ranked.emplace_back(area, std::move(target));
    }
    std::ranges::sort(ranked, std::greater{}, &std::pair<float, FaceTarget>::first);
    std::vector<FaceTarget> result;
    const auto count = std::min<std::size_t>(ranked.size(), 254);
    result.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
        result.push_back(std::move(ranked[i].second));
    return result;
}
}
