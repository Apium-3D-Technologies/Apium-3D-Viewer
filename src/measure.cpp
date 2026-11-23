#include "model.hpp"

#include <algorithm>
#include <cmath>
#include <map>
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

float segmentDistance(QVector3D p, QVector3D a, QVector3D b)
{
    const auto offset = b - a;
    const auto length = offset.lengthSquared();
    const float t = length ? std::clamp(QVector3D::dotProduct(p - a, offset) / length, 0.0f, 1.0f) : 0;
    return (p - (a + t * offset)).length();
}

std::optional<MeasureFeature> fitCircle(const std::vector<QVector3D> &loop, QVector3D normal)
{
    if (loop.size() < 8)
        return {};
    QVector3D mean;
    for (const auto p : loop)
        mean += p;
    mean /= float(loop.size());
    const auto u = (loop.front() - mean).normalized();
    const auto v = QVector3D::crossProduct(normal, u).normalized();
    if (u.isNull() || v.isNull())
        return {};
    double xx = 0, yy = 0, xy = 0, xz = 0, yz = 0, zz = 0;
    for (const auto p : loop) {
        const double x = QVector3D::dotProduct(p - mean, u), y = QVector3D::dotProduct(p - mean, v);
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
    const auto center = mean + u * float(x) + v * float(y);
    const double radius = std::sqrt(zz / loop.size() + x*x + y*y);
    double angleSum = 0;
    for (std::size_t i = 0; i < loop.size(); ++i) {
        const auto a = loop[i] - center, b = loop[(i + 1) % loop.size()] - center;
        if (std::abs(a.length() - radius) > radius * 0.01)
            return {};
        const auto angle = std::atan2(QVector3D::dotProduct(normal, QVector3D::crossProduct(a, b)),
                                      QVector3D::dotProduct(a, b));
        if (std::abs(angle) > std::numbers::pi / 4 + 0.01)
            return {};
        angleSum += angle;
    }
    if (std::abs(std::abs(angleSum) - 2*std::numbers::pi) > 0.01)
        return {};
    MeasureFeature feature{FeatureKind::Circle, center, {}, 2 * radius, true};
    for (std::size_t i = 0; i < loop.size(); ++i) {
        feature.lines.push_back(loop[i]);
        feature.lines.push_back(loop[(i + 1) % loop.size()]);
    }
    return feature;
}
}

std::optional<MeasureFeature> pickMeasureFeature(const Scene &scene, QVector3D origin, QVector3D direction,
    const std::optional<Plane> &clip, const InstanceMask *visibility, float tolerance)
{
    const auto hit = pickSurface(scene, origin, direction, clip, visibility);
    if (!hit)
        return {};
    if (scene.cad) {
        auto feature = cadMeasureFeature(scene, *hit, origin, direction, clip, tolerance);
        if (feature && feature->kind == FeatureKind::Plane) {
            if (auto face = faceAt(scene, *hit, direction))
                feature->lines = std::move(face->outline);
        }
        return feature;
    }
    auto face = faceAt(scene, *hit, direction, true);
    if (!face)
        return {};
    const auto &outline = face->outline;
    int nearest = -1;
    float distance = tolerance;
    const auto visible = [&](QVector3D p) { return !clip || clip->distance(p) <= tolerance * 0.02f; };
    for (std::size_t i = 0; i < outline.size(); i += 2) {
        auto a = outline[i], b = outline[i + 1];
        if (!visible(a) && !visible(b))
            continue;
        if (clip && visible(a) != visible(b)) {
            const auto da = clip->distance(a), db = clip->distance(b);
            const auto clipped = a + (b - a) * (da / (da - db));
            (visible(a) ? b : a) = clipped;
        }
        if (const auto d = segmentDistance(hit->point, a, b); d < distance) {
            distance = d;
            nearest = int(i / 2);
        }
    }
    if (nearest < 0)
        return MeasureFeature{FeatureKind::Plane, face->plane.point, face->plane.normal, 0, false, {}, {},
                              std::move(face->outline)};

    struct Node { QVector3D point; std::vector<int> neighbors; };
    std::vector<Node> nodes;
    std::map<std::array<long long, 3>, int> ids;
    const auto base = outline.front();
    const auto cell = std::max(scene.bounds.radius() * 1e-7, 1e-12);
    const auto node = [&](QVector3D p) {
        const auto v = p - base;
        const std::array key{std::llround(v.x()/cell), std::llround(v.y()/cell), std::llround(v.z()/cell)};
        const auto [it, added] = ids.try_emplace(key, int(nodes.size()));
        if (added)
            nodes.push_back({p, {}});
        return it->second;
    };
    int head = 0, tail = 0;
    for (std::size_t i = 0; i < outline.size(); i += 2) {
        const auto a = node(outline[i]), b = node(outline[i + 1]);
        if (int(i / 2) == nearest) {
            head = a;
            tail = b;
        }
        if (a == b || std::ranges::find(nodes[a].neighbors, b) != nodes[a].neighbors.end())
            continue;
        nodes[a].neighbors.push_back(b);
        nodes[b].neighbors.push_back(a);
    }
    std::vector<QVector3D> loop{nodes[head].point};
    int before = head, at = tail;
    // A degree-two cycle has a unique successor for every vertex.
    while (at != head && nodes[at].neighbors.size() == 2 && loop.size() < nodes.size()) {
        loop.push_back(nodes[at].point);
        const auto &edges = nodes[at].neighbors;
        const auto next = edges[0] == before ? edges[1] : edges[0];
        before = at;
        at = next;
    }
    if (at == head)
        if (auto circle = fitCircle(loop, face->plane.normal))
            return circle;

    const auto axis = (nodes[tail].point - nodes[head].point).normalized();
    const auto extend = [&](int start, int previous, QVector3D direction) {
        int at = start;
        while (nodes[at].neighbors.size() == 2) {
            const auto &adjacent = nodes[at].neighbors;
            const auto next = adjacent[0] == previous ? adjacent[1] : adjacent[0];
            const auto delta = nodes[next].point - nodes[at].point;
            if (QVector3D::dotProduct(delta.normalized(), direction) < 0.99999f
                || QVector3D::crossProduct(nodes[next].point - nodes[start].point, direction).length() > cell * 4)
                break;
            previous = at;
            at = next;
        }
        return nodes[at].point;
    };
    const auto a = extend(head, tail, -axis);
    const auto b = extend(tail, head, axis);
    const auto endpoint = (hit->point - a).lengthSquared() < (hit->point - b).lengthSquared() ? a : b;
    if (visible(endpoint) && (hit->point - endpoint).length() <= tolerance * 0.65f)
        return MeasureFeature{FeatureKind::Point, endpoint};
    return MeasureFeature{FeatureKind::Edge, a, axis, (b - a).length(), false, {}, {}, {a, b}};
}

std::optional<Measurement> measure(const MeasureFeature &a, const MeasureFeature *b)
{
    if (!b) {
        if (a.kind == FeatureKind::Edge || a.kind == FeatureKind::Circle)
            return Measurement{a.kind == FeatureKind::Edge ? MeasureKind::Length : MeasureKind::Diameter,
                               a.size, a.anchor, a.anchor, a.approximate};
        return {};
    }
    const auto pa = a.exactAnchor.value_or(vector(a.anchor)), pb = b->exactAnchor.value_or(vector(b->anchor));
    const auto da = a.exactDirection.value_or(vector(a.direction));
    const auto db = b->exactDirection.value_or(vector(b->direction));
    const auto delta = pb - pa;
    const bool approximate = a.approximate || b->approximate;
    if (a.kind == b->kind && (a.kind == FeatureKind::Point || a.kind == FeatureKind::Circle))
        return Measurement{MeasureKind::Distance, std::sqrt(dot(delta, delta)), a.anchor, b->anchor, approximate};
    if (a.kind == FeatureKind::Plane && b->kind == FeatureKind::Point)
        return measure(*b, &a);
    if (a.kind == FeatureKind::Point && b->kind == FeatureKind::Plane) {
        const auto signedDistance = dot(delta, db);
        return Measurement{MeasureKind::Distance, std::abs(signedDistance),
                           a.anchor, point(pa - db * -signedDistance), approximate};
    }
    if (a.kind == b->kind && (a.kind == FeatureKind::Edge || a.kind == FeatureKind::Plane)
        && dot(da, da) > 0 && dot(db, db) > 0) {
        if (a.kind == FeatureKind::Edge) {
            const auto u = da * (1 / std::sqrt(dot(da, da)));
            const auto v = db * (1 / std::sqrt(dot(db, db)));
            const auto alignment = dot(u, v);
            const auto transverse = v - u * alignment;
            const auto transverseSize = dot(transverse, transverse);
            const auto stepB = transverseSize > 1e-14 ? -dot(delta, transverse) / transverseSize : 0.0;
            const auto stepA = dot(delta, u) + stepB * alignment;
            const auto difference = delta + v * stepB - u * stepA;
            const auto angle = std::atan2(std::sqrt(transverseSize), std::abs(alignment)) * 180 / std::numbers::pi;
            return Measurement{MeasureKind::Distance, std::sqrt(dot(difference, difference)),
                               point(pa + u * stepA), point(pb + v * stepB), approximate, angle};
        }
        const auto cosine = std::clamp(std::abs(dot(da, db) / std::sqrt(dot(da, da) * dot(db, db))), 0.0, 1.0);
        if (cosine >= 1 - 1e-7) {
            const auto signedDistance = dot(delta, da);
            return Measurement{MeasureKind::Distance, std::abs(signedDistance),
                               a.anchor, point(pa - da * -signedDistance), approximate};
        }
        return Measurement{MeasureKind::Angle, std::acos(cosine) * 180 / std::numbers::pi,
                           a.anchor, b->anchor, approximate};
    }
    return {};
}
}
