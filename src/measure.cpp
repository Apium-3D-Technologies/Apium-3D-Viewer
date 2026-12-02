#include "model.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace apium {
namespace {
using Vector = std::array<double, 3>;
Vector vector(QVector3D v) { return {v.x(), v.y(), v.z()}; }
QVector3D point(Vector v) { return {float(v[0]), float(v[1]), float(v[2])}; }
Vector operator+(Vector a, Vector b) { return {a[0]+b[0], a[1]+b[1], a[2]+b[2]}; }
Vector operator-(Vector a, Vector b) { return {a[0]-b[0], a[1]-b[1], a[2]-b[2]}; }
Vector operator*(Vector a, double s) { return {a[0]*s, a[1]*s, a[2]*s}; }
double dot(Vector a, Vector b) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; }
Vector cross(Vector a, Vector b)
{
    return {a[1]*b[2] - a[2]*b[1], a[2]*b[0] - a[0]*b[2], a[0]*b[1] - a[1]*b[0]};
}
double norm(Vector v) { return std::sqrt(dot(v, v)); }
Vector normalized(Vector v) { const auto length = norm(v); return length > 0 ? v * (1 / length) : Vector{}; }
constexpr double degrees = 180 / std::numbers::pi;

QVector3D transverse(QVector3D v, QVector3D normal)
{
    return v - QVector3D::dotProduct(v, normal) * normal;
}

Vector perpendicular(Vector axis)
{
    const Vector basis = std::abs(axis[2]) > 0.9 ? Vector{0, 1, 0} : Vector{0, 0, 1};
    return normalized(cross(axis, basis));
}

void sampleCircle(MeasureFeature &feature, Vector radial)
{
    const auto center = *feature.exactAnchor;
    const auto tangent = cross(*feature.exactDirection, radial);
    constexpr int segments = 64;
    const auto at = [&](int i) {
        const double angle = i * (2 * std::numbers::pi / segments);
        return point(center + radial * std::cos(angle) + tangent * std::sin(angle));
    };
    for (int i = 0; i < segments; ++i) {
        feature.lines.push_back(at(i));
        feature.lines.push_back(at(i + 1));
    }
}

MeasureFeature makeCircle(Vector center, Vector normal, double radius)
{
    MeasureFeature feature{FeatureKind::Circle, point(center), point(normal), 2 * radius, true, center, normal};
    return feature;
}

std::optional<MeasureFeature> fitCircle(const std::vector<QVector3D> &path, QVector3D planeNormal)
{
    if (path.size() < 9 || path.front() != path.back() || planeNormal.isNull())
        return {};
    const auto count = path.size() - 1;
    Vector mean{};
    for (std::size_t i = 0; i < count; ++i)
        mean = mean + vector(path[i]);
    mean = mean * (1.0 / count);
    const auto normal = normalized(vector(planeNormal));
    const auto axis = vector(path.front()) - mean;
    const auto u = normalized(axis - normal * dot(axis, normal));
    const auto v = cross(normal, u);
    double xx = 0, yy = 0, xy = 0, xz = 0, yz = 0, zz = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto delta = vector(path[i]) - mean;
        const double x = dot(delta, u), y = dot(delta, v);
        const double z = x*x + y*y;
        xx += x*x;
        xy += x*y;
        yy += y*y;
        xz += x*z;
        yz += y*z;
        zz += z;
    }
    const double det = xx*yy - xy*xy;
    if (det <= 1e-8 * zz*zz)
        return {};
    const double x = (yy*xz - xy*yz) / (2*det), y = (xx*yz - xy*xz) / (2*det);
    const auto center = mean + u * x + v * y;
    const double radius = std::sqrt(zz / count + x*x + y*y);
    double rotation = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto a = vector(path[i]) - center, b = vector(path[i + 1]) - center;
        const double height = dot(a, normal);
        if (std::abs(height) > radius * 0.002
            || std::abs(norm(a - normal * height) - radius) > radius * 0.01)
            return {};
        const auto step = std::atan2(dot(normal, cross(a, b)), dot(a, b));
        if (std::abs(step) > std::numbers::pi / 4 + 0.001 || step * rotation < 0)
            return {};
        rotation += step;
    }
    if (std::abs(std::abs(rotation) - 2*std::numbers::pi) > 0.01)
        return {};
    auto feature = makeCircle(center, normal, radius);
    for (std::size_t i = 0; i < count; ++i) {
        feature.lines.push_back(path[i]);
        feature.lines.push_back(path[i + 1]);
    }
    return feature;
}

MeasureSource sourceAt(const Scene &scene, const SurfaceHit &hit)
{
    const auto &instance = scene.instances[hit.instance];
    const auto &mesh = scene.meshes[instance.mesh];
    std::array<QVector3D, 3> points;
    std::array<std::uint32_t, 3> colors;
    for (int i = 0; i < 3; ++i) {
        const auto &vertex = mesh.vertices[mesh.triangles[std::size_t(hit.triangle) * 3 + i]];
        points[i] = instance.transform.map(vertex.point());
        colors[i] = vertex.color;
    }
    const auto u = vector(points[1]) - vector(points[0]), v = vector(points[2]) - vector(points[0]);
    const auto w = vector(hit.point) - vector(points[0]);
    const auto n = cross(u, v);
    const auto divisor = dot(n, n);
    const double a = divisor > 0 ? std::clamp(dot(cross(w, v), n) / divisor, 0.0, 1.0) : 0;
    const double b = divisor > 0 ? std::clamp(dot(cross(u, w), n) / divisor, 0.0, 1.0 - a) : 0;
    const std::array weights{1 - a - b, a, b};
    MeasureSource result{hit.instance, hit.point, point(normalized(n)), {}};
    for (int i = 0; i < 3; ++i) {
        const auto c = colors[i];
        if (c >> 24)
            result.color += QVector3D(float(c & 255), float((c >> 8) & 255), float((c >> 16) & 255)) * float(weights[i] / 255);
        else
            result.fallbackWeight += float(weights[i]);
    }
    return result;
}

QVector3D segmentSnap(QVector3D a, QVector3D b, QVector3D origin, QVector3D direction, const std::optional<Plane> &clip)
{
    if (clip) {
        const auto da = clip->distance(a), db = clip->distance(b);
        if (da > 0 && db > 0)
            return {std::numeric_limits<float>::infinity(), 0, 0};
        if ((da > 0) != (db > 0))
            (da > 0 ? a : b) = a + (b - a) * (da / (da - db));
    }
    const auto step = b - a;
    const auto screenStep = transverse(step, direction);
    const auto size = screenStep.lengthSquared();
    if (size > 0)
        return a + std::clamp(QVector3D::dotProduct(origin - a, screenStep) / size, 0.f, 1.f) * step;
    return QVector3D::dotProduct(a - b, direction) <= 0 ? a : b;
}

std::vector<MeasureFeature> meshFeatures(const Scene &scene, const SurfaceHit &hit, QVector3D origin, QVector3D direction,
                                        const std::optional<Plane> &clip, float tolerance, MeasureFilter filter)
{
    std::vector<MeasureFeature> result;
    if (filter == MeasureFilter::ThreePointCircle)
        return result;
    const auto &transform = scene.instances[hit.instance].transform;
    const auto squared = tolerance * tolerance;
    const auto closeToCursor = [&](QVector3D p) {
        return validPoint(p) && transverse(p - origin, direction).lengthSquared() <= squared
            && std::abs(QVector3D::dotProduct(p - hit.point, direction)) <= tolerance * 4;
    };
    const auto nearestOn = [&](const std::vector<QVector3D> &local) {
        std::pair<std::size_t, QVector3D> result{};
        float best = squared;
        auto start = transform.map(local.front());
        for (std::size_t i = 1; i < local.size(); ++i) {
            const auto end = transform.map(local[i]);
            const auto snap = segmentSnap(start, end, origin, direction, clip);
            if (closeToCursor(snap)) {
                const auto distance = transverse(snap - origin, direction).lengthSquared();
                if (distance <= best) {
                    best = distance;
                    result = {i, snap};
                }
            }
            start = end;
        }
        return result;
    };
    const auto primary = meshMeasurePatch(scene, hit);
    std::vector<std::shared_ptr<const MeshMeasurePatch>> patches;
    if (primary)
        patches.push_back(primary);
    std::vector<Index> nearby{hit.triangle};
    if (filter != MeasureFilter::Plane) {
        for (const auto neighbor : meshMeasureNeighbors(scene, hit, tolerance)) {
            nearby.push_back(neighbor);
            const auto patch = meshMeasurePatch(scene, {hit.instance, neighbor, hit.point});
            if (patch && std::ranges::find(patches, patch) == patches.end())
                patches.push_back(patch);
        }
    }
    std::vector<QVector3D> boundaryWitnesses;
    if (filter != MeasureFilter::Edge && filter != MeasureFilter::Plane) {
        std::vector<MeasureLoop> found;
        for (const auto triangle : nearby)
            for (const auto &loop : meshMeasureLoops(scene, {hit.instance, triangle, hit.point}))
                if (std::ranges::find(found, loop) == found.end())
                    found.push_back(loop);
        for (const auto &loop : found) {
            const auto [segment, witness] = nearestOn(*loop);
            if (!segment)
                continue;
            std::vector<QVector3D> world;
            world.reserve(loop->size());
            for (const auto &p : *loop)
                world.push_back(transform.map(p));
            const auto base = vector(world.front());
            Vector normal{};
            for (std::size_t i = 1; i < world.size(); ++i)
                normal = normal + cross(vector(world[i - 1]) - base, vector(world[i]) - base);
            if (auto circle = fitCircle(world, point(normalized(normal)))) {
                boundaryWitnesses.push_back(witness);
                circle->snapPoint = witness;
                if (filter != MeasureFilter::Point)
                    result.push_back(std::move(*circle));
            }
        }
    }
    const auto normalMatrix = transform.normalMatrix();
    for (const auto &patch : patches) {
        const auto n = patch->plane.normal;
        const auto normal = QVector3D(normalMatrix(0,0)*n.x() + normalMatrix(0,1)*n.y() + normalMatrix(0,2)*n.z(),
                                      normalMatrix(1,0)*n.x() + normalMatrix(1,1)*n.y() + normalMatrix(1,2)*n.z(),
                                      normalMatrix(2,0)*n.x() + normalMatrix(2,1)*n.y() + normalMatrix(2,2)*n.z()).normalized();
        if (patch == primary && patch->planar && (filter == MeasureFilter::Auto || filter == MeasureFilter::Plane)) {
            const auto offset = QVector3D::dotProduct(hit.point - transform.map(patch->plane.point), normal);
            MeasureFeature plane{FeatureKind::Plane, hit.point - normal * offset, normal};
            result.push_back(std::move(plane));
        }
        if (filter == MeasureFilter::Plane)
            continue;
        for (const auto &local : patch->paths) {
            const auto [nearest, witness] = nearestOn(local);
            if (!nearest || std::ranges::any_of(boundaryWitnesses, [&](QVector3D boundary) {
                return (witness - boundary).lengthSquared() <= squared * 0.0004f;
            }))
                continue;
            const auto total = local.size() - 1;
            const bool closed = local.front() == local.back();
            if (closed && filter != MeasureFilter::Edge) {
                std::vector<QVector3D> path;
                path.reserve(local.size());
                for (const auto &p : local)
                    path.push_back(transform.map(p));
                if (auto circle = fitCircle(path, normal)) {
                    circle->snapPoint = witness;
                    if (filter != MeasureFilter::Point)
                        result.push_back(std::move(*circle));
                    continue;
                }
            }
            if (filter == MeasureFilter::Circle)
                continue;

            const auto p = [&](std::size_t i) { return transform.map(local[closed ? i % total : i]); };
            const auto startId = nearest - 1, endId = closed ? nearest % total : nearest;
            const auto a = p(startId), b = p(endId);
            const auto axis = normalized(vector(b) - vector(a));
            if (norm(axis) == 0)
                continue;
            const auto extend = [&](std::size_t id, bool forward, Vector along) {
                const auto base = vector(p(id));
                for (std::size_t steps = 1; steps < total; ++steps) {
                    if (!closed && (forward ? id == total : id == 0))
                        break;
                    const std::size_t next = forward ? id + 1 : (id ? id - 1 : total - 1);
                    const auto step = vector(p(next)) - vector(p(id));
                    if (dot(normalized(step), along) < 0.99999
                        || norm(cross(vector(p(next)) - base, along)) > norm(vector(b) - vector(a)) * 0.0001)
                        break;
                    id = closed ? next % total : next;
                }
                return id;
            };
            const auto left = extend(startId, false, axis * -1), right = extend(endId, true, axis);
            const auto corner = [&](std::size_t id) {
                if (!closed && (id == 0 || id == total))
                    return true;
                const auto at = vector(p(id));
                const auto before = normalized(at - vector(p(id ? id - 1 : total - 1)));
                const auto after = normalized(vector(p(id + 1)) - at);
                return dot(before, after) < 0.9781476;
            };
            if (filter != MeasureFilter::Edge) {
                for (const auto id : {left, right}) {
                    const auto endpoint = p(id);
                    if (corner(id) && closeToCursor(endpoint)
                        && transverse(endpoint - origin, direction).lengthSquared() <= squared * 0.4225f
                        && (!clip || clip->distance(endpoint) <= 0)) {
                        MeasureFeature feature{FeatureKind::Point, endpoint};
                        feature.snapPoint = endpoint;
                        result.push_back(std::move(feature));
                    }
                }
            }
            if (filter != MeasureFilter::Point) {
                const auto from = p(left), to = p(right);
                MeasureFeature feature{FeatureKind::Edge, from, point(axis), norm(vector(to) - vector(from)),
                                       false, {}, {}, {from, to}};
                feature.snapPoint = witness;
                result.push_back(std::move(feature));
            }
        }
    }
    return result;
}

int priority(const MeasureFeature &feature)
{
    if (feature.surfacePoint)
        return 4;
    switch (feature.kind) {
    case FeatureKind::Point: return 0;
    case FeatureKind::Circle: return 1;
    case FeatureKind::Edge: return 2;
    case FeatureKind::Plane: return 3;
    }
    return 4;
}
}

std::optional<MeasureFeature> pickMeasureFeature(const Scene &scene, QVector3D origin, QVector3D direction,
    const std::optional<Plane> &clip, const InstanceMask *visibility, float tolerance,
    MeasureFilter filter, const MeasureFeature *reference)
{
    const auto center = pickSurface(scene, origin, direction, clip, visibility);
    std::vector<SurfaceHit> hits;
    if (center) {
        hits.push_back(*center);
    } else if (filter != MeasureFilter::Plane && filter != MeasureFilter::ThreePointCircle) {
        const auto u = point(perpendicular(vector(direction)));
        const auto v = QVector3D::crossProduct(direction, u);
        for (const auto axis : {u, -u, v, -v})
            if (const auto hit = pickSurface(scene, origin + axis * (tolerance * 0.65f), direction, clip, visibility))
                if (std::ranges::none_of(hits, [&](const auto &h) { return h.instance == hit->instance && h.triangle == hit->triangle; }))
                    hits.push_back(*hit);
    }

    std::optional<MeasureFeature> best;
    std::optional<SurfaceHit> bestHit;
    std::pair<int, float> score{5, 0};
    for (const auto &hit : hits) {
        auto candidates = scene.cad ? cadMeasureFeatures(scene, hit, origin, direction, clip, tolerance, filter)
            : meshFeatures(scene, hit, origin, direction, clip, tolerance, filter);
        if (center && (filter == MeasureFilter::Auto || filter == MeasureFilter::Point || filter == MeasureFilter::ThreePointCircle)
            && std::ranges::none_of(candidates, &MeasureFeature::surfacePoint)) {
            MeasureFeature free{FeatureKind::Point, hit.point};
            free.surfacePoint = true;
            free.approximate = bool(scene.cad);
            candidates.push_back(std::move(free));
        }
        for (auto &candidate : candidates) {
            if (!center && (candidate.surfacePoint || candidate.kind == FeatureKind::Plane))
                continue;
            const auto witness = candidate.snapPoint.value_or(hit.point);
            const auto offset = transverse(witness - origin, direction);
            const auto rank = std::pair(priority(candidate), offset.lengthSquared());
            if (rank >= score || rank.second > tolerance * tolerance)
                continue;
            if (filter == MeasureFilter::Auto && reference && !measure(*reference, &candidate))
                continue;
            if (candidate.snapPoint) {
                const auto probe = origin + offset;
                const auto front = pickSurface(scene, probe, direction, clip, visibility);
                const auto slack = std::max(tolerance * (scene.cad ? 0.15f : 0.025f), scene.bounds.radius() * 1e-6f);
                if (front && QVector3D::dotProduct(witness - front->point, direction) > slack)
                    continue;
            }
            auto source = sourceAt(scene, hit);
            source.position = witness;
            candidate.sources.push_back(source);
            score = rank;
            bestHit = hit;
            best = std::move(candidate);
        }
    }
    if (best && best->kind == FeatureKind::Plane && bestHit) {
        const auto &transform = scene.instances[bestHit->instance].transform;
        if (const auto patch = meshMeasurePatch(scene, *bestHit))
            for (const auto &path : patch->paths)
                for (std::size_t i = 1; i < path.size(); ++i) {
                    best->lines.push_back(transform.map(path[i - 1]));
                    best->lines.push_back(transform.map(path[i]));
                }
    }
    return best;
}

std::optional<MeasureFeature> circleThrough(const std::array<MeasureFeature, 3> &points)
{
    const auto a = points[0].exactAnchor.value_or(vector(points[0].anchor));
    const auto u = points[1].exactAnchor.value_or(vector(points[1].anchor)) - a;
    const auto v = points[2].exactAnchor.value_or(vector(points[2].anchor)) - a;
    const auto n = cross(u, v);
    const double uu = dot(u, u), vv = dot(v, v), ww = dot(u - v, u - v);
    const double longest = std::max({uu, vv, ww});
    const double area = norm(n);
    if (!(longest > 0) || std::min({uu, vv, ww}) <= longest * 1e-8 || area <= longest * 0.001)
        return {};
    const auto radial = (cross(v, n) * uu + cross(n, u) * vv) * (0.5 / dot(n, n));
    auto circle = makeCircle(a + radial, n * (1 / area), norm(radial));
    if (!validPoint(circle.anchor) || !std::isfinite(circle.size))
        return {};
    sampleCircle(circle, radial * -1);
    circle.snapPoint = points.front().anchor;
    for (const auto &p : points)
        circle.sources.insert(circle.sources.end(), p.sources.begin(), p.sources.end());
    return circle;
}

std::optional<Measurement> measure(const MeasureFeature &a, const MeasureFeature *b)
{
    const auto pa = a.exactAnchor.value_or(vector(a.anchor));
    const auto da = normalized(a.exactDirection.value_or(vector(a.direction)));
    if (!b) {
        if (a.kind == FeatureKind::Edge) {
            const auto end = a.lines.empty() ? point(pa + da * a.size) : a.lines.back();
            return Measurement{MeasureKind::Length, a.size, a.anchor, end, a.approximate};
        }
        if (a.kind == FeatureKind::Circle) {
            const auto witness = a.snapPoint.value_or(a.lines.empty() ? a.anchor : a.lines.front());
            const auto offset = vector(witness) - pa;
            auto radial = normalized(offset - da * dot(offset, da));
            if (norm(radial) == 0)
                radial = perpendicular(da);
            return Measurement{MeasureKind::Diameter, a.size, point(pa - radial * (0.5 * a.size)),
                               point(pa + radial * (0.5 * a.size)), a.approximate};
        }
        return {};
    }

    const auto pb = b->exactAnchor.value_or(vector(b->anchor));
    const auto db = normalized(b->exactDirection.value_or(vector(b->direction)));
    const bool approximate = a.approximate || b->approximate;
    const auto delta = pb - pa;
    const auto centerA = a.kind == FeatureKind::Circle, centerB = b->kind == FeatureKind::Circle;
    const auto pointA = a.kind == FeatureKind::Point || centerA, pointB = b->kind == FeatureKind::Point || centerB;
    const auto planeA = a.kind == FeatureKind::Plane, planeB = b->kind == FeatureKind::Plane;
    const auto lineA = a.kind == FeatureKind::Edge && norm(da) > 0, lineB = b->kind == FeatureKind::Edge && norm(db) > 0;

    std::optional<Measurement> result;
    const auto distance = [&](double value, Vector from, Vector to, DistanceReference reference) {
        result = Measurement{MeasureKind::Distance, value, point(from), point(to), approximate, {}, reference};
    };
    if (pointA && pointB) {
        distance(norm(delta), pa, pb, centerA || centerB ? DistanceReference::Centers : DistanceReference::Points);
    } else if (pointA && (planeB || lineB)) {
        const auto to = planeB ? pa + db * dot(delta, db) : pb - db * dot(delta, db);
        distance(norm(to - pa), pa, to, planeB ? DistanceReference::Plane : DistanceReference::Line);
    } else if (pointB && (planeA || lineA)) {
        const auto from = planeA ? pb - da * dot(delta, da) : pa + da * dot(delta, da);
        distance(norm(pb - from), from, pb, planeA ? DistanceReference::Plane : DistanceReference::Line);
    } else if (lineA && lineB) {
        const auto alignment = dot(da, db);
        const auto transverse = db - da * alignment;
        const auto transverseSize = dot(transverse, transverse);
        const auto stepB = transverseSize > 1e-14 ? -dot(delta, transverse) / transverseSize : 0.0;
        const auto stepA = dot(delta, da) + stepB * alignment;
        const auto from = pa + da * stepA, to = pb + db * stepB;
        distance(norm(to - from), from, to, DistanceReference::Line);
    } else if (planeA && planeB && norm(cross(da, db)) <= 1e-7) {
        const auto offset = dot(delta, da);
        distance(std::abs(offset), pa, pa + da * offset, DistanceReference::Plane);
    }

    if ((planeA || centerA || lineA) && (planeB || centerB || lineB) && norm(da) > 0 && norm(db) > 0) {
        const auto alignedB = db * (dot(da, db) < 0 ? -1 : 1);
        auto u = da, v = alignedB;
        if (planeA != planeB) {
            u = planeA ? db : da;
            const auto normal = planeA ? da : db;
            const auto parallel = u - normal * dot(u, normal);
            v = norm(parallel) > 1e-10 ? normalized(parallel) : perpendicular(normal);
        }
        const auto angle = std::atan2(norm(cross(u, v)), std::abs(dot(u, v))) * degrees;
        if (!result)
            result = Measurement{MeasureKind::Angle, angle, {}, {}, approximate};
        else
            result->angleDegrees = angle;
        const auto anchor = centerA ? a.anchor : a.snapPoint.value_or(a.anchor);
        result->angleGeometry = AngleGeometry{anchor, point(u), point(v)};
    }
    return result;
}
}
