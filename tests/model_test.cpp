#include "model.hpp"
#include "cost_estimator.hpp"
#include "export.hpp"

#include <QCoreApplication>
#include <QBuffer>
#include <zip.h>
#include <QDir>
#include <QElapsedTimer>
#include <QtEndian>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThread>
#include <lib3mf_implicit.hpp>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepTools.hxx>
#include <BinTools.hxx>
#include <IGESCAFControl_Writer.hxx>
#include <IGESControl_Writer.hxx>
#include <Quantity_Color.hxx>
#include <STEPControl_Writer.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <numbers>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>

using namespace apium;

namespace {
void check(bool condition, const char *message)
{
    if (!condition)
        throw std::runtime_error(message);
}

bool close(double a, double b) { return std::abs(a - b) < 1e-5; }

Scene square()
{
    Scene scene;
    auto &mesh = scene.meshes.emplace_back();
    // Duplicate positions model the disconnected indices of triangle soup.
    mesh.vertices = {{0,0,0},{1,0,0},{1,1,0},{0,0,0},{1,1,0},{0,1,0}};
    mesh.triangles = {0,1,2,3,4,5};
    scene.instances.push_back({0, {}});
    finalize(scene);
    return scene;
}

void unitInferenceTests()
{
    Scene ambiguous;
    auto &flat = ambiguous.meshes.emplace_back();
    flat.vertices = {{0,0,0},{1,0,0},{1,2,0},{0,2,0}};
    flat.triangles = {0,1,2,0,2,3};
    ambiguous.instances.push_back({0, {}});
    finalize(ambiguous);
    check(ambiguous.inferredUnit.isEmpty(), "ambiguous edge sizes have no assumed unit");

    Scene cylinder;
    auto &mesh = cylinder.meshes.emplace_back();
    constexpr int segments = 12;
    for (int i = 0; i < segments; ++i) {
        const float angle = float(2 * std::numbers::pi * i / segments);
        const float x = 12.7f * std::cos(angle), y = 12.7f * std::sin(angle);
        mesh.vertices.push_back({x, y, 0});
        mesh.vertices.push_back({x, y, 50.8f});
    }
    for (int i = 0; i < segments; ++i) {
        const Index a = 2 * i, b = 2 * ((i + 1) % segments);
        mesh.triangles.insert(mesh.triangles.end(), {a,b,a + 1,b,b + 1,a + 1});
    }
    cylinder.instances.push_back({0, {}});
    finalize(cylinder);
    check(cylinder.inferredUnit == QStringLiteral("mm"), "edge length and circular diameter identify millimeters");
    cylinder.unit = QStringLiteral("in");
    check(inferUnit(cylinder).isEmpty(), "file unit takes precedence over geometric inference");
}

void geometryTests()
{
    const auto scene = square();
    const auto stats = meshStatistics(scene);
    check(close(stats.area, 1), "square area");
    const auto cancelRender = std::make_shared<std::atomic_bool>(false);
    check(wireIndices(scene.meshes.front(), cancelRender).size() == 10,
          "wireframe contains four sides and only one diagonal");
    *cancelRender = true;
    check(wireIndices(scene.meshes.front(), cancelRender).empty(), "cancel wireframe preparation");
    QMatrix4x4 projection;
    projection.translate(0.8f, 0, 0);
    check(intersectsFrustum(scene.bounds, projection), "partial intersection keeps the instance");
    projection.translate(2, 0, 0);
    check(!intersectsFrustum(scene.bounds, projection), "cull a fully off-screen instance");
    check(!stats.volume, "open mesh must have no volume");
    check(stats.mesh.meshes == 1 && stats.mesh.triangles == 2 && stats.mesh.openMeshes == 1
          && stats.mesh.boundaryEdges == 4 && stats.mesh.meshesWithErrors == 0, "welded open mesh diagnostics");
    auto repeated = scene;
    repeated.instances.push_back(repeated.instances.front());
    const auto instances = meshStatistics(repeated).mesh;
    check(instances.meshes == 2 && instances.uniqueMeshes == 1
          && instances.vertices == 2 * scene.meshes.front().vertices.size(), "mesh instances share one unique mesh");
    check(close(stats.bounds.high.x() - stats.bounds.low.x(), 1), "mesh bounding-box dimensions");
    auto broken = scene;
    auto &brokenMesh = broken.meshes.front();
    brokenMesh.triangles.insert(brokenMesh.triangles.end(), {0, 2, 1, 0, 0, 1});
    finalize(broken);
    const auto diagnostics = meshStatistics(broken).mesh;
    check(diagnostics.nonManifoldEdges == 1 && diagnostics.degenerateTriangles == 1
          && diagnostics.meshesWithErrors == 1, "mesh diagnostics identify non-manifold and degenerate triangles");
    auto reversed = scene;
    std::swap(reversed.meshes[0].triangles[4], reversed.meshes[0].triangles[5]);
    finalize(reversed);
    check(meshStatistics(reversed).mesh.windingErrors == 1, "mesh diagnostics identify wrong winding");
    const auto picked = pickFace(scene, {0.75f,0.25f,1}, {0,0,-1}, {});
    check(picked && picked->triangles.size() == 2 && picked->outline.size() == 8,
          "coplanar triangles should form a four-edge face");
    check(close(picked->plane.distance({0.2f,0.3f,0}), 0), "picked plane lies on the face");
    const auto edge = pickMeasureFeature(scene, {0.5f,0.01f,1}, {0,0,-1}, {}, nullptr, 0.03f);
    check(edge && edge->kind == FeatureKind::Edge && close(measure(*edge)->value, 1), "welded edge length");
    const auto outside = pickMeasureFeature(scene, {0.5f,-0.028f,1}, {0,0,-1}, {}, nullptr, 0.03f);
    check(outside && outside->kind == FeatureKind::Edge && close(outside->size, 1),
          "Auto snaps to an edge throughout the screen-space pick radius");
    const auto diagonalCorner = pickMeasureFeature(scene, {1.012f,1.012f,1}, {0,0,-1}, {}, nullptr, 0.03f);
    check(diagonalCorner && diagonalCorner->kind == FeatureKind::Point && diagonalCorner->anchor == QVector3D(1,1,0),
          "Auto snaps from diagonally outside the silhouette");
    const auto point = pickMeasureFeature(scene, {0.005f,0.005f,1}, {0,0,-1}, {}, nullptr, 0.03f);
    const auto otherPoint = pickMeasureFeature(scene, {0.995f,0.995f,1}, {0,0,-1}, {}, nullptr, 0.03f);
    check(point && otherPoint && point->kind == FeatureKind::Point && otherPoint->kind == FeatureKind::Point
          && close(measure(*point, &*otherPoint)->value, std::sqrt(2.0)), "mesh snapped point distance");
    const auto plane = pickMeasureFeature(scene, {0.5f,0.5f,1}, {0,0,-1}, {}, nullptr, 0.03f);
    check(plane && plane->kind == FeatureKind::Plane, "interior triangle seams cannot be measured");
    auto parallel = *plane;
    parallel.anchor.setZ(3);
    check(close(measure(*plane, &parallel)->value, 3) && close(measure(*point, &parallel)->value, 3),
          "parallel plane and point to plane distances");
    auto orthogonal = *edge;
    orthogonal.direction = {0,1,0};
    const auto intersecting = measure(*edge, &orthogonal);
    check(intersecting && intersecting->angleDegrees && close(*intersecting->angleDegrees, 90)
          && close(intersecting->value, 0), "intersecting straight lines give zero distance and a right angle");
    MeasureFeature horizontal{FeatureKind::Edge, {0,0,0}, {1,0,0}, 4};
    MeasureFeature vertical{FeatureKind::Edge, {5,4,0}, {0,-1,0}, 3};
    horizontal.snapPoint = QVector3D(2,0,0);
    vertical.snapPoint = QVector3D(5,3,0);
    const auto roundedCorner = measure(horizontal, &vertical);
    const auto reversedCorner = measure(vertical, &horizontal);
    check(roundedCorner && reversedCorner && roundedCorner->angleDegrees
          && roundedCorner->angleGeometry && reversedCorner->angleGeometry
          && close(*roundedCorner->angleDegrees, 90)
          && roundedCorner->angleGeometry->anchor == QVector3D(5,0,0)
          && reversedCorner->angleGeometry->anchor == roundedCorner->angleGeometry->anchor
          && roundedCorner->angleGeometry->first == QVector3D(-1,0,0)
          && roundedCorner->angleGeometry->second == QVector3D(0,1,0)
          && reversedCorner->angleGeometry->first == roundedCorner->angleGeometry->second
          && reversedCorner->angleGeometry->second == roundedCorner->angleGeometry->first,
          "the angle at a rounded corner is placed at the intersection of the extended edges");
    auto nearlyPerpendicular = vertical;
    nearlyPerpendicular.direction = {-0.0002f,-1,0};
    const auto nearRightAngle = measure(horizontal, &nearlyPerpendicular);
    check(nearRightAngle && nearRightAngle->angleGeometry && nearRightAngle->angleGeometry->second.y() > 0,
          "small mesh deviations do not flip the arc to the other side of a right-angle corner");
    auto parallelEdge = *edge;
    parallelEdge.anchor = {8,3,0};
    parallelEdge.direction = -parallelEdge.direction;
    const auto spacing = measure(*edge, &parallelEdge);
    check(spacing && spacing->angleDegrees && !spacing->angleGeometry && close(*spacing->angleDegrees, 0) && close(spacing->value, 3)
          && close(spacing->first.x(), spacing->second.x()), "straight-line distance ignores endpoint offsets");
    orthogonal.anchor = {5,2,4};
    const auto skew = measure(*edge, &orthogonal);
    check(skew && close(skew->value, 4) && skew->angleGeometry && skew->angleGeometry->anchor == QVector3D(5,0,2),
          "the skew angle uses the midpoint of the shortest connector");

    const MeasureFeature floor{FeatureKind::Plane, {3,4,0}, {0,0,1}};
    const MeasureFeature wallPlane{FeatureKind::Plane, {6,0,2}, {0,1,0}};
    const auto planeCorner = measure(floor, &wallPlane);
    check(planeCorner && planeCorner->angleGeometry && close(planeCorner->value, 90)
          && planeCorner->angleGeometry->anchor == QVector3D(4.5f,0,0)
          && planeCorner->angleGeometry->first == QVector3D(0,1,0)
          && planeCorner->angleGeometry->second == QVector3D(0,0,1),
          "plane angle is drawn along the selected sides of their shared intersection");
    const MeasureFeature slopedEdge{FeatureKind::Edge, {1,1,3}, {1,0,-1}, 5};
    const auto slopedContact = measure(slopedEdge, &floor);
    check(slopedContact && slopedContact->angleGeometry && close(slopedContact->value, 45)
          && (slopedContact->angleGeometry->anchor - QVector3D(4,1,0)).length() < 1e-5f
          && slopedContact->angleGeometry->first.z() > 0 && close(slopedContact->angleGeometry->second.z(), 0),
          "the angle between an edge and a plane starts at their intersection");

    Scene disk;
    auto &plate = disk.meshes.emplace_back();
    plate.vertices.emplace_back();
    constexpr int segments = 36;
    for (int i = 0; i < segments; ++i) {
        const auto angle = i * 2 * std::numbers::pi / segments;
        plate.vertices.push_back({float(5 * std::cos(angle)), float(5 * std::sin(angle)), 0});
        plate.triangles.insert(plate.triangles.end(), {0, Index(i + 1), Index((i + 1) % segments + 1)});
    }
    disk.instances.push_back({0, {}});
    finalize(disk);
    const auto circle = pickMeasureFeature(disk, {4.99f,0,1}, {0,0,-1}, {}, nullptr, 0.15f);
    check(circle && circle->kind == FeatureKind::Circle && circle->approximate
          && close(measure(*circle)->value, 10), "closed planar loop fits an approximate circle");
    const auto circleFromOutside = pickMeasureFeature(disk, {5.02f,0,1}, {0,0,-1}, {}, nullptr, 0.15f, MeasureFilter::Circle);
    check(circleFromOutside && close(circleFromOutside->size, 10), "circle snaps at a visible silhouette");
    const auto freePoint = pickMeasureFeature(disk, {4.99f,0,1}, {0,0,-1}, {}, nullptr, 0.15f, MeasureFilter::Point);
    check(freePoint && freePoint->surfacePoint, "circle tessellation vertices are not corners");

    QMatrix4x4 circleTransform;
    circleTransform.translate(10, -5, 3);
    circleTransform.scale(2);
    disk.instances.front().transform = circleTransform;
    finalize(disk);
    const auto scaled = pickMeasureFeature(disk, {19.98f,-5,4}, {0,0,-1}, {}, nullptr, 0.3f, MeasureFilter::Circle);
    check(scaled && close(scaled->size, 20) && close(scaled->anchor.z(), 3)
          && close(std::abs(scaled->direction.z()), 1), "transformed circle uses world position and radius");
    circleTransform.scale(1, 0.6f, 1);
    disk.instances.front().transform = circleTransform;
    finalize(disk);
    check(!pickMeasureFeature(disk, {19.98f,-5,4}, {0,0,-1}, {}, nullptr, 0.3f, MeasureFilter::Circle),
          "a non-uniformly scaled ellipse does not pass as a circle");

    Scene annulus;
    auto &ring = annulus.meshes.emplace_back();
    for (int i = 0; i < segments; ++i) {
        const auto angle = i * 2 * std::numbers::pi / segments;
        ring.vertices.push_back({float(4 * std::cos(angle)), float(4 * std::sin(angle)), 0});
        ring.vertices.push_back({float(2 * std::cos(angle)), float(2 * std::sin(angle)), 0});
        const Index a = 2 * i, b = 2 * ((i + 1) % segments);
        ring.triangles.insert(ring.triangles.end(), {a, b, a + 1, b, b + 1, a + 1});
    }
    annulus.instances.push_back({0, {}});
    finalize(annulus);
    const auto inner = pickMeasureFeature(annulus, {2.01f,0,1}, {0,0,-1}, {}, nullptr, 0.08f, MeasureFilter::Circle);
    const auto outer = pickMeasureFeature(annulus, {3.99f,0,1}, {0,0,-1}, {}, nullptr, 0.08f, MeasureFilter::Circle);
    check(inner && outer && close(inner->size, 4) && close(outer->size, 8), "typed snap distinguishes inner and outer rims");
    const auto clipped = pickMeasureFeature(annulus, {2.01f,0,1}, {0,0,-1}, Plane{{0,0,0},{1,0,0}}, nullptr,
                                            0.08f, MeasureFilter::Circle);
    const InstanceMask hidden{0};
    check(!clipped && !pickMeasureFeature(annulus, {2.01f,0,1}, {0,0,-1}, {}, &hidden, 0.08f, MeasureFilter::Circle),
          "clipped and hidden circle targets cannot snap");
    ring.triangles.resize(ring.triangles.size() - 6);
    finalize(annulus);
    check(!pickMeasureFeature(annulus, {2.01f,0,1}, {0,0,-1}, {}, nullptr, 0.08f, MeasureFilter::Circle),
          "an open arc cannot produce an automatic diameter");

    Scene tube;
    auto &wall = tube.meshes.emplace_back();
    for (int i = 0; i < segments; ++i) {
        const auto angle = i * 2 * std::numbers::pi / segments;
        const auto x = float(2 * std::cos(angle)), y = float(2 * std::sin(angle));
        wall.vertices.push_back({x,y,0});
        wall.vertices.push_back({x,y,2});
        const Index a = 2 * i, b = 2 * ((i + 1) % segments);
        wall.triangles.insert(wall.triangles.end(), {a,b,a + 1,b,b + 1,a + 1});
    }
    tube.instances.push_back({0, {}});
    finalize(tube);
    const auto tubeRim = pickMeasureFeature(tube, {5,0.1f,1.98f}, {-1,0,0}, {}, nullptr, 0.08f);
    check(tubeRim && tubeRim->kind == FeatureKind::Circle && close(tubeRim->size, 4)
          && close(tubeRim->anchor.z(), 2), "an open tube rim snaps from the curved side without a planar cap");

    Scene rounded;
    auto &rim = rounded.meshes.emplace_back();
    constexpr int radialSteps = 48, roundSteps = 24;
    std::vector<std::pair<double, double>> profile{{2.6, -2}};
    for (int i = 0; i <= roundSteps; ++i) {
        const auto angle = i * std::numbers::pi / roundSteps;
        profile.emplace_back(2.3 + 0.3 * std::cos(angle), 0.3 * std::sin(angle));
    }
    profile.emplace_back(2.0, -2);
    for (const auto &[radius, height] : profile)
        for (int i = 0; i < radialSteps; ++i) {
            const auto angle = i * 2 * std::numbers::pi / radialSteps;
            rim.vertices.push_back({float(radius * std::cos(angle)), float(radius * std::sin(angle)), float(height)});
        }
    for (std::size_t row = 0; row < profile.size(); ++row)
        for (int i = 0; i < radialSteps; ++i) {
            const auto next = (i + 1) % radialSteps;
            const auto upper = (row + 1) % profile.size();
            const auto a = Index(row * radialSteps + i), b = Index(row * radialSteps + next);
            const auto c = Index(upper * radialSteps + i), d = Index(upper * radialSteps + next);
            rim.triangles.insert(rim.triangles.end(), {a,b,c,b,d,c});
        }
    rounded.instances.push_back({0, {}});
    finalize(rounded);
    const auto angle = std::numbers::pi / radialSteps;
    const auto radial = 2.45 * std::cos(angle) + 0.003;
    const QVector3D overRim(float(radial * std::cos(angle)), float(radial * std::sin(angle)), 1);
    const auto softRim = pickMeasureFeature(rounded, overRim, {0,0,-1}, {}, nullptr, 0.02f);
    check(softRim && softRim->kind == FeatureKind::Circle && softRim->approximate
          && close(softRim->size, 4.9), "Auto snaps to a rounded rim in a closed mesh");
    rounded.instances.front().transform.scale(1.3f, 1, 1);
    finalize(rounded);
    check(!pickMeasureFeature(rounded, {overRim.x() * 1.3f, overRim.y(), 1}, {0,0,-1}, {}, nullptr, 0.02f, MeasureFilter::Circle),
          "a rounded elliptical rim does not snap as a circle");

    const MeasureFeature p1{FeatureKind::Point, {2,0,0}}, p2{FeatureKind::Point, {0,2,0}}, p3{FeatureKind::Point, {-2,0,0}};
    const auto manual = circleThrough({p1, p2, p3});
    check(manual && manual->approximate && close(manual->size, 4) && manual->anchor.length() < 1e-6,
          "three points produce the expected circle");
    const auto diameter = measure(*manual);
    check(close((diameter->second - diameter->first).length(), 4), "diameter guide spans the computed circle");
    const MeasureFeature tinyOffset{FeatureKind::Point, {0,0.0001f,0}};
    check(!circleThrough({p1, p1, p3}) && !circleThrough({p1, tinyOffset, p3}), "degenerate manual circles are rejected");
    auto tilted = *manual;
    tilted.anchor = {0,0,6};
    tilted.exactAnchor = std::array{0.,0.,6.};
    tilted.direction = {0,1,1};
    tilted.exactDirection.reset();
    const auto axisPair = measure(*manual, &tilted);
    check(axisPair && axisPair->angleDegrees && axisPair->angleGeometry && close(axisPair->value, 6)
          && close(*axisPair->angleDegrees, 45), "circles measure both center distance and acute axis angle");
    const auto acrossPlane = measure(*plane, &*manual);
    const auto inPlane = measure(*edge, &*plane);
    check(acrossPlane && acrossPlane->angleDegrees && close(*acrossPlane->angleDegrees, 90)
          && inPlane && inPlane->kind == MeasureKind::Angle && close(inPlane->value, 0),
          "axis-to-plane and edge-to-plane angles use the plane rather than its normal");

    const auto lines = meshSection(scene, {{0.5f,0,0},{1,0,0}});
    check(lines.size() == 4, "two section segments");
    for (auto p : lines)
        check(close(p.x(), 0.5), "intersection lies on plane");

    Scene tetra;
    auto &mesh = tetra.meshes.emplace_back();
    mesh.vertices = {{0,0,0},{1,0,0},{0,1,0},{0,0,1}};
    mesh.triangles = {0,2,1,0,1,3,0,3,2,1,2,3};
    QMatrix4x4 transform;
    transform.translate(5, 6, 7);
    transform.scale(2);
    tetra.instances = {{0,{}},{0,transform}};
    finalize(tetra);
    const auto mass = meshStatistics(tetra);
    check(mass.volume && close(*mass.volume, 1.5), "instance transforms affect volume");
    check(tetra.triangles == 8 && close(tetra.bounds.high.z(), 9), "instance counts and bounds");
    const auto zRange = planeRange(tetra, {{0,0,4}, {0,0,1}});
    check(zRange && close(zRange->first, -4) && close(zRange->second, 5),
          "section range covers translated and scaled instances");
    const auto diagonal = QVector3D(1,1,1).normalized();
    const auto obliqueRange = planeRange(tetra, {{}, diagonal});
    check(obliqueRange && close(obliqueRange->first, 0)
          && close(obliqueRange->second, 20 * diagonal.x()),
          "oblique section range ends on model geometry rather than empty bounding-box corners");
    const auto flatRange = planeRange(scene, {{}, {0,0,1}});
    check(flatRange && close(flatRange->first, 0) && close(flatRange->second, 0)
          && !planeRange(Scene{}, {{}, {1,0,0}}), "flat and empty section ranges");
}

LoadResult read(const QString &path, const QByteArray &contents, LoadResult *preview = nullptr)
{
    QFile file(path);
    check(file.open(QIODevice::WriteOnly), "fixture creation");
    check(file.write(contents) == contents.size(), "fixture write");
    file.close();
    LoadResult result;
    auto cancel = std::make_shared<std::atomic_bool>(false);
    double previousProgress = -1;
    bool validProgress = true;
    int progressUpdates = 0;
    loadModel(path, cancel, [&](LoadResult loaded) {
        if (loaded.preview && preview)
            *preview = std::move(loaded);
        else
            result = std::move(loaded);
    }, true, [&](double progress) {
        validProgress &= std::isfinite(progress) && progress >= previousProgress && progress >= 0 && progress <= 1;
        previousProgress = progress;
        ++progressUpdates;
    });
    check(validProgress && progressUpdates > 0, "import progress is monotonic and normalized");
    if (result.scene)
        check(previousProgress == 1 && progressUpdates >= 3, "successful import reports intermediate progress and completion");
    else
        check(previousProgress < 1, "failed import never reports completion");
    return result;
}

template<class T>
void appendLittleEndian(QByteArray &bytes, T value)
{
    char data[sizeof(T)];
    qToLittleEndian(value, data);
    bytes.append(data, sizeof(T));
}

void assetImporterTests()
{
    QTemporaryDir directory;
    check(directory.isValid(), "asset fixture directory");
    const auto folder = directory.filePath(QStringLiteral("百分比%20"));
    check(QDir().mkpath(folder), "asset fixture Unicode directory");
    QByteArray geometry;
    for (float value : {0,0,0, 2,0,0, 0,3,1})
        appendLittleEndian(geometry, std::bit_cast<quint32>(value));
    for (quint16 index : {0,1,2})
        appendLittleEndian(geometry, index);

    const QString document = QStringLiteral(R"({
        "asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,2]}],
        "nodes":[{"translation":[1,2,3],"children":[1]},
                 {"translation":[2,-1,0],"mesh":0},
                 {"translation":[-2,1,-1],"mesh":0}],
        "buffers":[{"byteLength":42%1}],
        "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},
                       {"buffer":0,"byteOffset":36,"byteLength":6}],
        "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",
                     "min":[0,0,0],"max":[2,3,1]},
                    {"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}],
        "materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.25,1,0,1]}}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}]
    })");
    QFile external(QDir(folder).filePath(QStringLiteral("mesh positions.bin")));
    check(external.open(QIODevice::WriteOnly) && external.write(geometry) == geometry.size(), "external glTF buffer");
    external.close();
    const auto externalJson = document.arg(QStringLiteral(",\"uri\":\"mesh%20positions.bin\"")).toUtf8();
    const auto gltf = read(QDir(folder).filePath(QStringLiteral("模型.GLTF")), externalJson);
    QImage swatch(2, 2, QImage::Format_RGBA8888);
    swatch.fill(Qt::cyan);
    QBuffer png;
    png.open(QIODevice::WriteOnly);
    check(swatch.save(&png, "PNG"), "encode glTF texture");
    QByteArray uv;
    for (float value : {0,0,1,0,0,1})
        appendLittleEndian(uv, std::bit_cast<quint32>(value));
    auto mapped = externalJson;
    mapped.replace(R"(bin"}])", R"(bin"},{"byteLength":24,"uri":"data:application/octet-stream;base64,)"
                   + uv.toBase64() + R"("}])");
    mapped.replace(R"("byteLength":6}])", R"("byteLength":6},{"buffer":1,"byteLength":24}])");
    mapped.replace(R"("SCALAR"}])", R"("SCALAR"},{"bufferView":2,"componentType":5126,"count":3,"type":"VEC2"}])");
    mapped.replace(R"("materials":)", R"("textures":[{"source":0}],"images":[{"uri":"data:image/png;base64,)"
                   + png.data().toBase64() + R"("}],"materials":)");
    mapped.replace(R"("baseColorFactor":)", R"("baseColorTexture":{"index":0},"baseColorFactor":)");
    mapped.replace(R"("POSITION":0)", R"("POSITION":0,"TEXCOORD_0":2)");
    const auto painted = read(QDir(folder).filePath(QStringLiteral("mapped.gltf")), mapped);
    check(painted.scene && painted.scene->meshes.at(0).textures.size() == 1
          && painted.scene->meshes.at(0).textures.front().image.pixelColor(0,0) == Qt::cyan
          && painted.scene->meshes.at(0).uv.at(0) == QVector2D(0,0), "embedded glTF base color and UVs");

    auto json = document.arg(QString()).toUtf8();
    json.append(QByteArray((4 - json.size() % 4) % 4, ' '));
    auto padded = geometry + QByteArray((4 - geometry.size() % 4) % 4, '\0');
    QByteArray binary("glTF");
    appendLittleEndian(binary, quint32(2));
    appendLittleEndian(binary, quint32(28 + json.size() + padded.size()));
    appendLittleEndian(binary, quint32(json.size()));
    binary.append("JSON");
    binary.append(json);
    appendLittleEndian(binary, quint32(padded.size()));
    binary.append("BIN\0", 4);
    binary.append(padded);
    const auto glb = read(QDir(folder).filePath(QStringLiteral("模型.glb")), binary);

    for (const auto *loaded : {&gltf, &glb}) {
        check(loaded->scene && loaded->scene->triangles == 2 && !loaded->scene->isCad,
              "GLTF and GLB load as meshes with shared geometry");
        const auto &scene = *loaded->scene;
        check(scene.instances.size() == 2 && scene.meshes.size() == 1, "glTF instances retain mesh reuse");
        check(scene.parts && scene.parts->front().children.size() == 2
              && scene.parts->front().children[1].firstInstance == 1, "glTF preserves node subtrees");
        check(scene.instances.front().transform.map(QVector3D{}) == QVector3D(3000,-3000,1000),
              "glTF nested transforms and Y-up conversion");
        check(scene.bounds.low == QVector3D(-2000,-4000,1000) && scene.bounds.high == QVector3D(5000,1000,4000),
              "glTF bounds include all instances in millimeters");
        check(scene.fileUnit == QStringLiteral("m") && close(scene.millimetersPerUnit, 1000)
              && scene.meshes[0].vertices[0].color == 0xff00ff89, "glTF units and linear base color");
    }
    const auto invalid = read(QDir(folder).filePath(QStringLiteral("missing.gltf")),
        document.arg(QStringLiteral(",\"uri\":\"missing.bin\"")).toUtf8());
    check(!invalid.scene && invalid.error == Error::Invalid, "missing glTF buffer reports an import error");

    const auto fbx = read(QDir(folder).filePath(QStringLiteral("Modell.FBX")), R"FBX(; FBX 7.4.0 project file
FBXHeaderExtension: {
    FBXHeaderVersion: 1003
    FBXVersion: 7400
}
GlobalSettings: {
    Version: 1000
    Properties70: {
        P: "UpAxis", "int", "Integer", "", 2
        P: "UpAxisSign", "int", "Integer", "", 1
        P: "FrontAxis", "int", "Integer", "", 1
        P: "FrontAxisSign", "int", "Integer", "", -1
        P: "CoordAxis", "int", "Integer", "", 0
        P: "CoordAxisSign", "int", "Integer", "", 1
        P: "UnitScaleFactor", "double", "Number", "", 100
    }
}
Objects: {
    Geometry: 1, "Geometry::Square", "Mesh" {
        Vertices: *12 { a: 0,0,0, 2,0,0, 2,3,0, 0,3,0 }
        PolygonVertexIndex: *4 { a: 0,1,2,-4 }
    }
    Model: 2, "Model::Square", "Mesh" {
        Version: 232
        Properties70: {
            P: "Lcl Translation", "Lcl Translation", "", "A", 1,2,3
        }
    }
}
Connections: {
    C: "OO", 1, 2
    C: "OO", 2, 0
}
)FBX");
    check(fbx.scene && fbx.scene->triangles == 2 && fbx.scene->instances.size() == 1,
          "FBX ASCII polygon is triangulated");
    check(fbx.scene->bounds.low == QVector3D(1000,2000,3000)
          && fbx.scene->bounds.high == QVector3D(3000,5000,3000)
          && fbx.scene->fileUnit == QStringLiteral("m"), "FBX axis, translation and file units");

    const auto filters = modelFilePatterns().split(QLatin1Char(' '));
    for (const auto *suffix : {"fbx", "glb", "gltf", "dxf", "3ds", "stpz", "stepz"})
        check(filters.contains(QStringLiteral("*.") + QLatin1StringView(suffix))
              && supportsModel(QStringLiteral("Model.") + QLatin1StringView(suffix).toString().toUpper()),
              "new formats are accepted by the picker and drop router");
}

void importerTests()
{
    QTemporaryDir files;
    check(files.isValid(), "fixture directory");
    for (const auto face : {"f 1 2 3 4\n", "f 4 3 2 1\n"}) {
        const auto quad = read(files.filePath(QStringLiteral("translated.obj")),
            QByteArray("v 10000 10000 0\nv 10001 10000 0\nv 10001 10001 0\nv 10000 10001 0\n") + face
            + "v 10000 10000 2\nv 10001 10000 2\nv 10000 10001 2\nf 5 6 7\n");
        check(quad.scene && quad.scene->triangles == 3 && close(meshStatistics(*quad.scene).area, 1.5),
              "translation and winding preserve OBJ polygons alongside triangles");
    }
    const auto shells = read(files.filePath(QStringLiteral("shells.obj")),
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 0 1\nf 1 3 2\nf 1 2 4\nf 1 4 3\nf 2 3 4\n"
        "v 3 0 0\nv 4 0 0\nv 3 1 0\nv 3 0 1\nf 5 6 7\nf 5 8 6\nf 5 7 8\nf 6 8 7\n");
    check(shells.scene && close(statistics(*shells.scene).volume.value_or(0), 1.0 / 3),
          "separate shells of opposite winding both contribute volume");
    const auto token = std::make_shared<std::atomic_bool>(true);
    check(!statistics(*shells.scene, nullptr, token).bounds.valid, "cancel mesh statistics even on a cache hit");
    *token = false;
    check(analyzePrintGeometry(*shells.scene, nullptr, 1, 1.0 / 3, token).has_value(),
          "opposite shell winding does not cancel print volume");
    const auto hollow = read(files.filePath(QStringLiteral("hollow.obj")),
        "v 0 0 0\nv 6 0 0\nv 0 6 0\nv 0 0 6\nf 1 3 2\nf 1 2 4\nf 1 4 3\nf 2 3 4\n"
        "v 1 1 1\nv 2 1 1\nv 1 2 1\nv 1 1 2\nf 5 6 7\nf 5 8 6\nf 5 7 8\nf 6 8 7\n");
    check(hollow.scene && close(statistics(*hollow.scene).volume.value_or(0), 36 - 1.0 / 6),
          "a nested shell remains a cavity");
    const auto dae = read(files.filePath(QStringLiteral("materials.dae")), R"(<COLLADA xmlns="http://www.collada.org/2005/11/COLLADASchema" version="1.4.1">
      <asset><unit name="millimeter" meter="0.001"/><up_axis>Z_UP</up_axis></asset>
      <library_geometries><geometry id="body"><mesh>
        <source id="pos"><float_array id="values" count="12">0 0 0 1 0 0 0 1 0 0 0 1</float_array>
        <technique_common><accessor source="#values" count="4" stride="3"><param name="X" type="float"/>
        <param name="Y" type="float"/><param name="Z" type="float"/></accessor></technique_common></source>
        <vertices id="v"><input semantic="POSITION" source="#pos"/></vertices>
        <triangles count="3" material="a"><input semantic="VERTEX" source="#v" offset="0"/><p>0 2 1 0 1 3 1 2 3</p></triangles>
        <triangles count="1" material="b"><input semantic="VERTEX" source="#v" offset="0"/><p>2 0 3</p></triangles>
      </mesh></geometry></library_geometries>
      <library_visual_scenes><visual_scene id="scene"><node id="a"><instance_geometry url="#body"/></node>
      <node id="b"><translate>1 0 0</translate><instance_geometry url="#body"/></node></visual_scene></library_visual_scenes>
      <scene><instance_visual_scene url="#scene"/></scene></COLLADA>)");
    check(dae.scene && dae.scene->instances.size() == 2 && statistics(*dae.scene).mesh.boundaryEdges == 0
          && close(statistics(*dae.scene).volume.value_or(0), 1.0 / 3), "material seams close within each DAE instance");

    QByteArray ply("ply\nformat binary_little_endian 1.0\nelement vertex 3\nproperty float x\nproperty float y\n"
                   "property float z\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n");
    for (float value : {0,0,0, 2,0,0, 0,3,0})
        appendLittleEndian(ply, std::bit_cast<quint32>(value));
    ply.append(char(3));
    for (quint32 index : {0,1,2})
        appendLittleEndian(ply, index);
    const auto binaryPly = read(files.filePath(QStringLiteral("binary.ply")), ply);
    check(binaryPly.scene && close(statistics(*binaryPly.scene).area, 3), "binary PLY triangles");
    ply[ply.size() - 4] = 3;
    check(!read(files.filePath(QStringLiteral("invalid.ply")), ply).scene, "binary PLY rejects invalid indices");
    const auto obj = read(files.filePath(QStringLiteral("Müster 部品.obj")),
        "v 0 0 0\nv 2 0 0\nv 2 2 0\nv 1 1 0\nv 0 2 0\nf 1 2 3 4 5\n");
    check(obj.scene && obj.scene->triangles == 3, "concave Unicode OBJ");
    check(close(meshStatistics(*obj.scene).area, 3), "concave OBJ triangulation area");
    QFile materials(files.filePath(QStringLiteral("colors.mtl")));
    check(materials.open(QIODevice::WriteOnly), "MTL fixture creation");
    materials.write("newmtl blue\nKd 0 0 1\n");
    materials.close();
    const auto colored = read(files.filePath(QStringLiteral("two parts.obj")),
        "mtllib colors.mtl\nusemtl blue\n"
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 0 1\no first\nf 1 2 3\no second\nf 1 3 4\n");
    check(colored.scene && colored.scene->meshes.size() == 2, "OBJ object boundaries");
    check(colored.scene->meshes[1].vertices[0].color == 0xffff0000, "OBJ MTL diffuse color");

    check(colored.scene->parts && colored.scene->parts->at(1).name == QStringLiteral("second"),
          "OBJ object names survive import");
    const InstanceMask onlyFirstMesh{1, 0};
    const auto selectedPath = files.filePath(QStringLiteral("visible.obj"));
    check(exportModel(*colored.scene, &onlyFirstMesh, ExportFormat::Obj, selectedPath) == ExportResult::Success,
          "mesh visibility is applied to export");
    LoadResult selected;
    loadModel(selectedPath, token, [&](LoadResult loaded) { selected = std::move(loaded); });
    check(selected.scene && selected.scene->triangles == 1 && selected.scene->bounds.high.z() == 0,
          "hidden mesh was excluded from exported geometry");
    QImage tile(4, 4, QImage::Format_RGBA8888);
    tile.fill(Qt::green);
    check(tile.save(files.filePath(QStringLiteral("tile.png"))), "write texture");
    check(materials.open(QIODevice::WriteOnly), "texture material");
    materials.write("newmtl tile\nmap_Kd tile.png\n");
    materials.close();
    const auto textured = read(files.filePath(QStringLiteral("texture.obj")),
        "mtllib colors.mtl\nusemtl tile\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nf 1/1 2/2 3/3\nv 1 1 0\nf 2 4 3\n");
    check(textured.scene && textured.scene->triangles == 2 && textured.scene->meshes[0].textures.size() == 1
          && textured.scene->meshes[0].textures[0].count == 3
          && textured.scene->meshes[0].textures[0].image.pixelColor(0,0) == Qt::green
          && textured.scene->meshes[0].uv[0] == QVector2D(0,1), "OBJ diffuse texture and flipped UVs");
    const auto dxf = read(files.filePath(QStringLiteral("face.dxf")),
        "0\nSECTION\n2\nHEADER\n9\n$INSUNITS\n70\n5\n0\nENDSEC\n0\nSECTION\n2\nENTITIES\n0\n3DFACE\n8\n0\n"
        "10\n0\n20\n0\n30\n0\n11\n2\n21\n0\n31\n0\n12\n0\n22\n3\n32\n0\n13\n0\n23\n3\n33\n0\n0\nENDSEC\n0\nEOF\n");
    check(dxf.scene && dxf.scene->fileUnit == QStringLiteral("cm") && dxf.scene->triangles == 1
          && dxf.scene->bounds.high == QVector3D(20,30,0), "3DFACE restores DXF Z-up and drawing units");
    const auto chunk = [](quint16 id, const QByteArray &data) {
        QByteArray header;
        appendLittleEndian(header, id);
        appendLittleEndian(header, quint32(data.size() + 6));
        return header + data;
    };
    QByteArray vertices, indices;
    appendLittleEndian(vertices, quint16(3));
    for (float v : {0,0,0,2,0,0,0,3,0})
        appendLittleEndian(vertices, std::bit_cast<quint32>(v));
    for (quint16 i : {1,0,1,2,0})
        appendLittleEndian(indices, i);
    const auto triMesh = chunk(0x4100, chunk(0x4110, vertices) + chunk(0x4120, indices));
    const auto studio = read(files.filePath(QStringLiteral("triangle.3ds")),
        chunk(0x4d4d, chunk(0x3d3d, chunk(0x4000, QByteArray("part\0",5) + triMesh))));
    check(studio.scene && studio.scene->triangles == 1 && close(statistics(*studio.scene).area, 3),
          "3DS triangle geometry");

    const auto ascii = read(files.filePath(QStringLiteral("mesh.stl")),
        "solid tri\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\n"
        "endloop\nendfacet\nendsolid tri\n");
    check(ascii.scene && ascii.scene->triangles == 1, "ASCII STL");

    QByteArray binary(134, '\0');
    binary[80] = 1;
    const float record[] = {0,0,1, 0,0,0, 2,0,0, 0,3,0};
    std::memcpy(binary.data() + 84, record, sizeof(record));
    auto stl = read(files.filePath(QStringLiteral("binär.STL")), binary);
    check(stl.scene && close(meshStatistics(*stl.scene).area, 3), "binary STL");

    const auto bad = read(files.filePath(QStringLiteral("broken.obj")), "f 1 2 3\n");
    check(!bad.scene && bad.error != Error::None, "invalid document");
    const auto unknown = read(files.filePath(QStringLiteral("unknown.txt")), "text");
    check(unknown.error == Error::Unsupported, "unknown file type");

    const auto library = Lib3MF::CWrapper::loadLibrary();
    const auto model = library->CreateModel();
    model->SetUnit(Lib3MF::eModelUnit::Inch);
    const auto mesh = model->AddMeshObject();
    const std::vector<Lib3MF::sPosition> points{{{0,0,0}}, {{1,0,0}}, {{0,1,0}}, {{0,0,1}}};
    const std::vector<Lib3MF::sTriangle> faces{{{0,2,1}}, {{0,1,3}}, {{0,3,2}}, {{1,2,3}}};
    mesh->SetGeometry(points, faces);
    const auto colors = model->AddColorGroup();
    const auto blue = colors->AddColor({0,0,255,255});
    mesh->SetObjectLevelProperty(colors->GetUniqueResourceID(), blue);
    auto transform = library->GetIdentityTransform();
    model->AddBuildItem(mesh.get(), transform);
    transform.m_Fields[3][0] = 2;
    model->AddBuildItem(mesh.get(), transform);
    std::vector<Lib3MF_uint8> archive;
    model->QueryWriter("3mf")->WriteToBuffer(archive);
    auto mf = read(files.filePath(QStringLiteral("components.3mf")),
                   QByteArray(reinterpret_cast<const char *>(archive.data()), qsizetype(archive.size())));
    check(mf.scene && mf.scene->unit == QStringLiteral("mm") && mf.scene->fileUnit == QStringLiteral("in")
          && close(mf.scene->millimetersPerUnit, 25.4), "3MF retains file units and normalizes geometry");
    check(mf.scene->meshes.size() == 1 && mf.scene->instances.size() == 2, "3MF instance reuse");
    check(std::abs(mf.scene->bounds.high.x() - 76.2) < 1e-3, "3MF transformed bounds");
    check(mf.scene->meshes[0].vertices[0].color == 0xffff0000, "3MF display color");

    check(mf.scene->parts && mf.scene->parts->size() == 2, "3MF build item tree");
    const auto plateProject = [&](int second) {
        const auto path = files.filePath(QStringLiteral("plates%1.3mf").arg(second));
        QFile file(path);
        check(file.open(QIODevice::WriteOnly) && file.write(reinterpret_cast<const char *>(archive.data()),
              archive.size()) == qint64(archive.size()), "write plate project");
        file.close();
        const auto plate = [&](const char *name, int index) {
            return QByteArray("<plate><metadata key=\"plater_name\" value=\"") + name
                + "\"/><model_instance><metadata key=\"object_id\" value=\"" + QByteArray::number(mesh->GetModelResourceID())
                + "\"/><metadata key=\"instance_id\" value=\"" + QByteArray::number(index)
                + "\"/></model_instance></plate>";
        };
        const auto xml = "<config>" + plate("Cover", 1) + plate("Frame", second) + "</config>";
        auto *zip = zip_open(QFile::encodeName(path).constData(), 0, nullptr);
        check(zip && zip_file_add(zip, "Metadata/model_settings.config",
              zip_source_buffer(zip, xml.constData(), xml.size(), 0), 0) >= 0 && zip_close(zip) == 0,
              "add plate assignments");
        LoadResult result;
        loadModel(path, token, [&](LoadResult loaded) { result = std::move(loaded); });
        return result.scene;
    };
    const auto plates = plateProject(0);
    check(plates && plates->parts && plates->parts->size() == 2 && plates->parts->front().name == QStringLiteral("Cover")
          && plates->parts->front().children.size() == 1 && plates->instances.size() == 2
          && close(plates->instances.front().transform(0,3), 50.8), "3MF plates preserve instance transforms");
    const auto incomplete = plateProject(9);
    check(incomplete && incomplete->parts && incomplete->parts->front().children.empty()
          && incomplete->instances.size() == 2 && close(incomplete->instances.front().transform(0,3), 0),
          "incomplete plate metadata preserves the original 3MF build");
    const auto component = model->AddComponentsObject();
    component->SetName("Assembly");
    mesh->SetName("Insert");
    component->AddComponent(mesh.get(), transform);
    model->AddBuildItem(component.get(), library->GetIdentityTransform());
    QBuffer png;
    png.open(QIODevice::WriteOnly);
    check(tile.save(&png, "PNG"), "encode texture");
    const auto attachment = model->AddAttachment("/3D/Textures/tile.png",
        "http://schemas.microsoft.com/3dmanufacturing/2013/01/3dtexture");
    attachment->ReadFromBuffer({reinterpret_cast<const Lib3MF_uint8 *>(png.data().constData()), size_t(png.size())});
    const auto texture = model->AddTexture2DFromAttachment(attachment.get());
    texture->SetContentType(Lib3MF::eTextureType::PNG);
    const auto group = model->AddTexture2DGroup(texture.get());
    const auto u = group->AddTex2Coord({0,0}), v = group->AddTex2Coord({1,0}), w = group->AddTex2Coord({0,1});
    mesh->SetTriangleProperties(0, {group->GetUniqueResourceID(), {u,v,w}});
    model->QueryWriter("3mf")->WriteToBuffer(archive);
    const auto assembled = read(files.filePath(QStringLiteral("texture.3mf")),
        QByteArray(reinterpret_cast<const char *>(archive.data()), qsizetype(archive.size())));
    check(assembled.scene && assembled.scene->parts && assembled.scene->parts->size() == 3
          && assembled.scene->parts->back().children.at(0).name == QStringLiteral("Insert")
          && assembled.scene->meshes.at(0).textures.size() == 1, "textured nested 3MF assembly");

    STEPControl_Writer step;
    const auto box = BRepPrimAPI_MakeBox(2, 3, 4).Shape();
    check(step.Transfer(box, STEPControl_AsIs) == IFSelect_RetDone, "STEP fixture transfer");
    std::ostringstream stream;
    check(step.WriteStream(stream) == IFSelect_RetDone, "STEP fixture write");
    auto cad = read(files.filePath(QStringLiteral("précision.step")), QByteArray::fromStdString(stream.str()));
    check(cad.scene && cad.scene->isCad && cad.scene->triangles >= 12, "STEP geometry and tessellation");
    const auto zipPath = files.filePath(QStringLiteral("fixture.zip"));
    const auto payload = stream.str();
    auto *zip = zip_open(QFile::encodeName(zipPath).constData(), ZIP_CREATE, nullptr);
    check(zip && zip_file_add(zip, "nested/model.step", zip_source_buffer(zip, payload.data(), payload.size(), 0), 0) >= 0
          && zip_close(zip) == 0, "write STEP archive");
    QFile compressed(zipPath);
    check(compressed.open(QIODevice::ReadOnly), "open STEP archive");
    const auto compressedCad = read(files.filePath(QStringLiteral("assembly.stpz")), compressed.readAll());
    check(compressedCad.scene && compressedCad.scene->isCad
          && close(statistics(*compressedCad.scene).volume.value_or(0), 24), "compressed STEP remains analytic");
    check(!read(files.filePath(QStringLiteral("broken.step.zip")), "invalid").scene, "reject malformed STEP archive");
    const auto properties = statistics(*cad.scene);
    check(!statistics(*cad.scene, nullptr, std::make_shared<std::atomic_bool>(true)).cad,
          "cancel CAD statistics even on a cache hit");
    check(properties.volume && close(*properties.volume, 24) && close(properties.area, 52), "STEP exact properties");
    check(properties.cad && properties.cad->solids == 1 && properties.cad->faces == 6, "STEP topology counts");
    check(!section(*cad.scene, {{1,0,0},{1,0,0}}).empty(), "STEP section curve");
    const auto cadEdge = pickMeasureFeature(*cad.scene, {1,0.01f,5}, {0,0,-1}, {}, nullptr, 0.04f);
    check(cadEdge && cadEdge->kind == FeatureKind::Edge && !cadEdge->approximate
          && close(measure(*cadEdge)->value, 2), "STEP exact edge length");
    const auto opposite = pickMeasureFeature(*cad.scene, {1,1,-1}, {0,0,1}, {}, nullptr, 0.04f);
    const auto top = pickMeasureFeature(*cad.scene, {1,1,5}, {0,0,-1}, {}, nullptr, 0.04f);
    check(top && opposite && top->exactDirection && close(measure(*top, &*opposite)->value, 4),
          "STEP exact parallel-plane distance");

    STEPControl_Writer roundStep;
    check(roundStep.Transfer(BRepPrimAPI_MakeCylinder(20, 40).Shape(), STEPControl_AsIs) == IFSelect_RetDone,
          "STEP cylinder fixture transfer");
    std::ostringstream roundStream;
    check(roundStep.WriteStream(roundStream) == IFSelect_RetDone, "STEP cylinder fixture write");
    LoadResult preview;
    const auto round = read(files.filePath(QStringLiteral("cylinder.step")),
                            QByteArray::fromStdString(roundStream.str()), &preview);
    check(preview.scene && round.scene && !round.preview && round.scene->triangles > preview.scene->triangles,
          "STEP cylinder is refined after the preview");
    const auto roundStats = statistics(*round.scene);
    check(roundStats.volume && std::abs(*roundStats.volume - 16000 * std::numbers::pi) < 0.05
              && std::abs(roundStats.area - 2400 * std::numbers::pi) < 0.05
              && close(roundStats.bounds.low.x(), -20) && close(roundStats.bounds.high.x(), 20)
              && close(roundStats.bounds.low.z(), 0) && close(roundStats.bounds.high.z(), 40),
          "parallel analytic statistics retain cylinder area, volume, and tight bounds");
    const auto &roundMesh = round.scene->meshes.front();
    float maxChordError = 0;
    for (std::size_t i = 0; i < roundMesh.triangles.size(); i += 3) {
        const auto a = roundMesh.vertices[roundMesh.triangles[i]].point();
        const auto b = roundMesh.vertices[roundMesh.triangles[i + 1]].point();
        const auto c = roundMesh.vertices[roundMesh.triangles[i + 2]].point();
        if (close(a.z(), b.z()) && close(b.z(), c.z()))
            continue; // Only check the cylindrical wall.
        for (const auto midpoint : {(a + b) / 2, (b + c) / 2, (c + a) / 2})
            maxChordError = std::max(maxChordError, 20.0f - midpoint.toVector2D().length());
    }
    check(maxChordError > 0 && maxChordError <= 0.02f, "STEP cylinder chord error is at most 0.02 mm");
    const auto cadCircle = pickMeasureFeature(*round.scene, {19.95f,0,42}, {0,0,-1}, {}, nullptr, 0.15f);
    check(cadCircle && cadCircle->kind == FeatureKind::Circle && !cadCircle->approximate
          && close(measure(*cadCircle)->value, 40), "STEP exact circular edge diameter");

    occ::handle<TDocStd_Document> document = new TDocStd_Document(TCollection_ExtendedString("BinXCAF"));
    const auto tool = XCAFDoc_DocumentTool::ShapeTool(document->Main());
    const auto leaf = tool->AddShape(box, false);
    const auto root = tool->NewShape();
    const auto branch = tool->NewShape();
    TDataStd_Name::Set(leaf, TCollection_ExtendedString("Housing"));
    TDataStd_Name::Set(root, TCollection_ExtendedString("Root"));
    TDataStd_Name::Set(branch, TCollection_ExtendedString("Module"));
    tool->AddComponent(branch, leaf, {});
    gp_Trsf move;
    move.SetTranslation(gp_Vec(5, 0, 0));
    tool->AddComponent(branch, leaf, TopLoc_Location(move));
    tool->AddComponent(root, branch, {});
    tool->UpdateAssemblies();
    STEPCAFControl_Writer assemblyWriter;
    check(assemblyWriter.Transfer(document), "nested STEP transfer");
    std::ostringstream assemblyStream;
    check(assemblyWriter.WriteStream(assemblyStream) == IFSelect_RetDone, "nested STEP write");
    const auto nested = read(files.filePath(QStringLiteral("nested.step")),
        QByteArray::fromStdString(assemblyStream.str()), &preview);
    check(nested.scene && preview.scene && nested.scene->parts == preview.scene->parts,
          "preview and refined STEP share topology IDs");
    const auto &tree = *nested.scene->parts;
    check(tree.size() == 1 && tree[0].name == QStringLiteral("Root") && tree[0].children.size() == 1
          && tree[0].children[0].name == QStringLiteral("Module"), "named nested STEP assemblies");
    const auto &children = tree[0].children[0].children;
    check(children.size() == 2 && children[0].firstInstance == 0 && children[1].firstInstance == 1
          && nested.scene->meshes.size() == 1, "stable repeated occurrence IDs");
    const InstanceMask onlySecond{0, 1};
    const auto bounds = visibleBounds(*nested.scene, &onlySecond);
    const auto visible = statistics(*nested.scene, &onlySecond);
    check(bounds.valid && close(bounds.low.x(), 5) && close(visible.area, 52)
          && visible.volume && close(*visible.volume, 24) && visible.cad
          && visible.cad->solids == 1 && visible.cad->faces == 6, "visibility filters bounds and exact stats");
    const auto full = statistics(*preview.scene);
    const InstanceMask allInstances{1, 1}, noInstances{0, 0};
    const auto refinedStats = statistics(*nested.scene, &allInstances);
    const auto hiddenStats = statistics(*nested.scene, &noInstances);
    const auto visibleAgain = statistics(*preview.scene, &onlySecond);
    check(full.cad && full.cad->solids == 2 && full.cad->faces == 12
              && full.volume && close(*full.volume, 48) && close(full.area, 104)
              && close(refinedStats.area, full.area) && close(refinedStats.bounds.high.x(), 7)
              && hiddenStats.cad && hiddenStats.cad->faces == 0 && !hiddenStats.bounds.valid
              && !hiddenStats.volume && close(visibleAgain.bounds.low.x(), 5)
              && close(visibleAgain.area, visible.area),
          "cached CAD statistics preserve occurrences, visibility, and preview/refinement bounds");
    check(!pickFace(*nested.scene, {1,1,5}, {0,0,-1}, {}, &onlySecond)
          && pickFace(*nested.scene, {6,1,5}, {0,0,-1}, {}, &onlySecond), "visibility filters picking");
    check(section(*nested.scene, {{1,0,0},{1,0,0}}, &onlySecond).empty()
          && !section(*nested.scene, {{6,0,0},{1,0,0}}, &onlySecond).empty(),
          "visibility filters exact sections");

    check(planeRange(*nested.scene, {{}, {1,0,0}}, &onlySecond)->first == 5,
          "hidden occurrences do not extend the section slider");
    for (const auto quality : {Scene::Quality::Preview, Scene::Quality::Incomplete}) {
        auto incomplete = *nested.scene;
        incomplete.quality = quality;
        const auto allowed = exportTargets(incomplete, nullptr);
        check(allowed.size() == 1 && allowed.front().format == ExportFormat::Step,
              "fallback tessellation only offers analytic STEP export");
        check(!exportPrintPlate(incomplete, nullptr, files.filePath(QStringLiteral("partial.3mf")), 1, {}),
              "a failed CAD refinement cannot supply a print plate");
    }
    const auto combined = exportTargets(*nested.scene, &onlySecond);
    const auto includes = [](const auto &targets, ExportFormat format) {
        return std::ranges::any_of(targets, [format](const auto &target) { return target.format == format; });
    };
    check(includes(combined, ExportFormat::Stl) && includes(combined, ExportFormat::Step),
          "CAD export offers mesh formats and exact STEP");
    check(!includes(exportTargets(*stl.scene, nullptr), ExportFormat::Step),
          "STL export never offers STEP");
    const InstanceMask none{0, 0};
    const auto hidden = exportTargets(*nested.scene, &none);
    check(hidden.size() == 1 && hidden[0].format == ExportFormat::Step,
          "fully hidden CAD only offers STEP");

    const auto reload = [](const QString &path) {
        LoadResult result;
        loadModel(path, std::make_shared<std::atomic_bool>(false), [&](LoadResult loaded) {
            if (!loaded.preview)
                result = std::move(loaded);
        });
        return result.scene;
    };

    const auto stlPath = files.filePath(QStringLiteral("Bauteil 部品.stl"));
    check(exportModel(*nested.scene, &onlySecond, ExportFormat::Stl, stlPath) == ExportResult::Success,
          "export STEP to STL");
    const auto selectedMesh = reload(stlPath);
    check(selectedMesh && selectedMesh->bounds.low == QVector3D(5,0,0)
          && selectedMesh->bounds.high == QVector3D(7,3,4)
          && selectedMesh->triangles == 12, "CAD mesh export only includes visible occurrences");
    const auto exactPath = files.filePath(QStringLiteral("Exact.STP"));
    check(exportModel(*nested.scene, &none, ExportFormat::Step, exactPath) == ExportResult::Success,
          "export whole exact STEP with all mesh parts hidden");
    const auto exact = reload(exactPath);
    check(exact && exact->cad && exact->instances.size() == 2 && exact->parts
          && exact->parts->front().name == QStringLiteral("Root"), "STEP export preserves CAD assembly");
    check(exportModel(*selectedMesh, nullptr, ExportFormat::Step, exactPath) == ExportResult::Unsupported
          && reload(exactPath)->cad, "mesh-to-STEP rejection leaves the destination intact");
    check(exportModel(*nested.scene, &none, ExportFormat::Stl, stlPath) == ExportResult::Unsupported
          && reload(stlPath)->triangles == 12, "empty mesh export leaves the destination intact");
    check(exportModel(*selectedMesh, nullptr, ExportFormat::Obj, stlPath) == ExportResult::Unsupported,
          "export rejects mismatched extension");

    auto repeated = *selectedMesh;
    QMatrix4x4 offset;
    offset.translate(-5, 0, 0);
    repeated.instances.push_back({0, offset});
    finalize(repeated);
    for (const auto &target : exportTargets(repeated, nullptr)) {
        const auto path = files.filePath(QStringLiteral("converted.") + target.extensions.front());
        if (exportModel(repeated, nullptr, target.format, path, unitToMillimeters(u"cm")) != ExportResult::Success)
            throw std::runtime_error("write export format " + target.name.toStdString());
        const auto saved = reload(path);
        if (!saved || saved->triangles != 24 || saved->bounds.low.length() >= 1e-3
            || (saved->bounds.high - QVector3D(70,30,40)).length() >= 1e-3)
            throw std::runtime_error("round-trip bounds and units in " + target.name.toStdString());
    }
    check(!QFileInfo::exists(files.filePath(QStringLiteral("converted.bin"))),
          "glTF export embeds its geometry buffer");

}

void additionalMeshImportTests()
{
    QTemporaryDir files;
    check(files.isValid(), "additional mesh fixture directory");
    const QByteArray plyHeader = "ply\nformat %1 1.0\nelement vertex 4\n"
        "property float x\nproperty float y\nproperty float z\n"
        "element face 1\nproperty list uchar int vertex_indices\nend_header\n";
    const QByteArray coordinates = "0 0 0\n2 0 0\n2 3 0\n0 3 0\n";
    auto binary = QByteArray(plyHeader).replace("%1", "binary_little_endian");
    for (float value : {0,0,0, 2,0,0, 2,3,0, 0,3,0})
        appendLittleEndian(binary, std::bit_cast<quint32>(value));
    binary.append(char(4));
    for (quint32 index : {0,1,2,3})
        appendLittleEndian(binary, index);
    const auto ascii = read(files.filePath(QStringLiteral("Fläche.PLY")),
                            QByteArray(plyHeader).replace("%1", "ascii") + coordinates + "4 0 1 2 3\n");
    const auto packed = read(files.filePath(QStringLiteral("binary.ply")), binary);
    const auto off = read(files.filePath(QStringLiteral("部品.OFF")), "OFF\n4 1 0\n" + coordinates + "4 0 1 2 3\n");
    for (const auto *result : {&ascii, &packed, &off})
        check(result->scene && !result->scene->isCad && result->scene->unit.isEmpty()
              && result->scene->triangles == 2 && close(meshStatistics(*result->scene).area, 6),
              "PLY and OFF triangulate polygon faces in unitless coordinates");

    const auto points = read(files.filePath(QStringLiteral("points.ply")),
        "ply\nformat ascii 1.0\nelement vertex 4\nproperty float x\nproperty float y\nproperty float z\n"
        "end_header\n" + coordinates);
    check(!points.scene && points.error == Error::Empty, "PLY point clouds report no displayable geometry");

    const auto collada = read(files.filePath(QStringLiteral("verschachtelt.DAE")), R"DAE(
<COLLADA xmlns="http://www.collada.org/2005/11/COLLADASchema" version="1.4.1">
  <asset><unit name="centimeter" meter="0.01"/><up_axis>Z_UP</up_axis></asset>
  <library_effects><effect id="greenfx"><profile_COMMON><technique sid="common"><lambert>
    <diffuse><color>0 1 0 1</color></diffuse>
  </lambert></technique></profile_COMMON></effect></library_effects>
  <library_materials><material id="green"><instance_effect url="#greenfx"/></material></library_materials>
  <library_geometries><geometry id="triangle"><mesh>
    <source id="positions"><float_array id="points" count="9">0 0 0 2 0 0 0 0 3</float_array>
      <technique_common><accessor source="#points" count="3" stride="3">
        <param name="X" type="float"/><param name="Y" type="float"/><param name="Z" type="float"/>
      </accessor></technique_common>
    </source>
    <vertices id="vertices"><input semantic="POSITION" source="#positions"/></vertices>
    <triangles count="1" material="surface"><input semantic="VERTEX" source="#vertices" offset="0"/>
      <p>0 1 2</p></triangles>
  </mesh></geometry></library_geometries>
  <library_visual_scenes><visual_scene id="scene">
    <node id="parent"><translate>1 2 3</translate><node id="child"><translate>4 5 6</translate>
      <instance_geometry url="#triangle"><bind_material><technique_common>
        <instance_material symbol="surface" target="#green"/>
      </technique_common></bind_material></instance_geometry>
    </node></node>
  </visual_scene></library_visual_scenes>
  <scene><instance_visual_scene url="#scene"/></scene>
</COLLADA>)DAE");
    check(collada.scene && collada.scene->triangles == 1 && collada.scene->unit == QStringLiteral("mm"),
          "COLLADA imports as a millimeter mesh");
    check((collada.scene->bounds.low - QVector3D(50,70,90)).length() < 1e-4
          && (collada.scene->bounds.high - QVector3D(70,70,120)).length() < 1e-4,
          "COLLADA normalizes units, axis and nested translations once");
    check(collada.scene->meshes.front().vertices.front().color == 0xff00ff00, "COLLADA diffuse color");

    const auto filters = modelFilePatterns().split(QLatin1Char(' '));
    for (const auto suffix : {u"igs", u"iges", u"brep", u"ply", u"off", u"dae"}) {
        const auto extension = QStringView(suffix).toString();
        check(filters.contains(QStringLiteral("*.") + extension)
              && supportsModel(QStringLiteral("Model.") + extension.toUpper()),
              "additional extensions work in the picker and drop router");
        const auto invalid = read(files.filePath(QStringLiteral("invalid.") + extension), "broken model\n");
        check(!invalid.scene && invalid.error == Error::Invalid, "additional format rejects malformed input");
    }
}

void additionalCadImportTests()
{
    QTemporaryDir files;
    check(files.isValid(), "additional CAD fixture directory");
    const auto cylinder = BRepPrimAPI_MakeCylinder(20, 40).Shape();
    std::ostringstream text, binary, metric, inch;
    BRepTools::Write(cylinder, text);
    BinTools::Write(cylinder, binary);
    IGESControl_Writer metricWriter("MM", 1), inchWriter("INCH", 1);
    check(metricWriter.AddShape(cylinder) && metricWriter.Write(metric)
          && inchWriter.AddShape(cylinder) && inchWriter.Write(inch), "IGES fixture transfer and write");

    const std::array fixtures{
        std::pair{QStringLiteral("Fläche.BREP"), &text}, std::pair{QStringLiteral("部品.brep"), &binary},
        std::pair{QStringLiteral("Zylinder.IGES"), &metric}, std::pair{QStringLiteral("Zoll.igs"), &inch}
    };
    for (const auto &[name, stream] : fixtures) {
        const auto loaded = read(files.filePath(name), QByteArray::fromStdString(stream->str()));
        if (!loaded.scene)
            throw std::runtime_error("CAD fixture failed to load: " + name.toStdString());
        const auto &scene = *loaded.scene;
        const auto props = statistics(scene);
        check(scene.isCad && scene.cad && scene.unit == QStringLiteral("mm") && props.cad
              && props.cad->solids == 1 && props.volume && std::abs(*props.volume - 16000 * std::numbers::pi) < 0.05,
              "BREP and IGES preserve exact cylinder volume");
        check(std::abs(props.bounds.high.z() - props.bounds.low.z() - 40) < 1e-4,
              "BREP and IGES preserve millimeter bounds");
        if (stream == &inch || stream == &metric)
            check(scene.fileUnit == (stream == &inch ? QStringLiteral("in") : QStringLiteral("mm"))
                  && close(scene.millimetersPerUnit, stream == &inch ? 25.4 : 1), "IGES preserves file units");
        const auto edge = pickMeasureFeature(scene, {19.95f,0,42}, {0,0,-1}, {}, nullptr, 0.15f);
        check(edge && edge->kind == FeatureKind::Circle && !edge->approximate
              && std::abs(measure(*edge)->value - 40) < 1e-4, "BREP and IGES allow exact radius measurement");
        check(!section(scene, {{0,0,20},{0,0,1}}).empty(), "BREP and IGES allow CAD sectioning");

        const auto step = files.filePath(name + QStringLiteral(".step"));
        check(exportModel(scene, nullptr, ExportFormat::Step, step) == ExportResult::Success, "export imported CAD to STEP");
        LoadResult reloaded;
        loadModel(step, std::make_shared<std::atomic_bool>(false), [&](LoadResult result) {
            reloaded = std::move(result);
        }, false);
        check(reloaded.scene && reloaded.scene->isCad, "reopen exported STEP as CAD");
        const auto exported = statistics(*reloaded.scene);
        check(exported.volume && std::abs(*exported.volume - *props.volume) < 0.05, "STEP round trip preserves CAD volume");
    }

    occ::handle<TDocStd_Document> document = new TDocStd_Document(TCollection_ExtendedString("BinXCAF"));
    const auto label = XCAFDoc_DocumentTool::ShapeTool(document->Main())->AddShape(cylinder, false);
    TDataStd_Name::Set(label, TCollection_ExtendedString("Housing"));
    XCAFDoc_DocumentTool::ColorTool(document->Main())->SetColor(label, Quantity_Color(Quantity_NOC_YELLOW), XCAFDoc_ColorGen);
    IGESCAFControl_Writer attributedWriter;
    std::ostringstream attributes;
    check(attributedWriter.Transfer(document) && attributedWriter.Write(attributes), "write named and colored IGES fixture");
    const auto attributed = read(files.filePath(QStringLiteral("colored.iges")), QByteArray::fromStdString(attributes.str()));
    check(attributed.scene && attributed.scene->parts && !attributed.scene->parts->empty()
          && attributed.scene->parts->front().name == QStringLiteral("Housing"), "IGES preserves part names");
    check(attributed.scene->meshes.front().vertices.front().color == 0xff00ffff, "IGES preserves display colors");
}

void cadmpegImportTests()
{
    QTemporaryDir files;
    check(files.isValid(), "cadmpeg fixture directory");
    const auto previous = qgetenv("APIUM_CADMPEG_EXECUTABLE");
    qputenv("APIUM_CADMPEG_EXECUTABLE", files.filePath(QStringLiteral("missing cadmpeg")).toUtf8());
    const auto missing = read(files.filePath(QStringLiteral("missing.sat")), "SAT fixture");
    check(!missing.scene && missing.error == Error::ConverterUnavailable, "missing cadmpeg has a dedicated error");

    qputenv("APIUM_CADMPEG_EXECUTABLE", QCoreApplication::applicationFilePath().toUtf8());
    const auto rejected = read(files.filePath(QStringLiteral("rejected.sat")), "SAT fixture");
    check(!rejected.scene && rejected.error == Error::ConversionFailed, "converter exit failure propagates");
    const auto noOutput = read(files.filePath(QStringLiteral("no output.sab")), "SAT fixture");
    check(!noOutput.scene && noOutput.error == Error::ConversionFailed, "converter must write a STEP artifact");

    STEPControl_Writer writer;
    std::ostringstream stream;
    check(writer.Transfer(BRepPrimAPI_MakeBox(2, 3, 4).Shape(), STEPControl_AsIs) == IFSelect_RetDone
          && writer.WriteStream(stream) == IFSelect_RetDone, "write STEP output for converter fixture");
    for (const auto name : {u"Bauteil Größe.SAT", u"部品.SAB", u"Fusion body.F3D"}) {
        const auto fileName = QStringView(name).toString();
        const auto suffix = QFileInfo(fileName).suffix().toLower();
        check(supportsModel(fileName) && modelFilePatterns().split(u' ').contains(QStringLiteral("*.") + suffix),
              "converted CAD formats are accepted by the picker and drop router");
        const auto path = files.filePath(fileName);
        const auto contents = QByteArray::fromStdString(stream.str());
        const auto imported = read(path, contents);
        check(imported.scene && imported.scene->isCad && imported.scene->cad, "converted model reuses the CAD loader");
        const auto props = statistics(*imported.scene);
        check(props.volume && close(*props.volume, 24), "converted CAD retains exact measurements");
        QFile original(path);
        check(original.open(QIODevice::ReadOnly) && original.readAll() == contents,
              "conversion leaves the source file intact");
    }
    const auto lossy = read(files.filePath(QStringLiteral("lossy.sat")), QByteArray::fromStdString(stream.str()));
    check(!lossy.scene && lossy.error == Error::ConversionFailed, "declared CAD topology loss prevents loading");
    const auto scaled = read(files.filePath(QStringLiteral("scaled.sat")),
        "700 0 1 0\n-0 body $-1 -1 $-1 $2 $-1 $3 #\n-3 transform $-1 -1 1 0 0 0 1 0 0 0 1 0 0 0\n"
        "0.5 no_rotate no_reflect no_shear #\n");
    check(scaled.scene && close(scaled.scene->bounds.high.z(), 2), "apply ACIS body scale to imported STEP geometry");
    const auto scaledVolume = statistics(*scaled.scene).volume;
    check(scaledVolume && close(*scaledVolume, 3), "scaled ACIS volume uses millimeters");

    const auto slow = files.filePath(QStringLiteral("slow.sat"));
    QFile source(slow);
    check(source.open(QIODevice::WriteOnly), "create cancellation fixture");
    source.close();
    const auto marker = slow + QStringLiteral(".started");
    auto cancel = std::make_shared<std::atomic_bool>(false);
    bool started = false;
    std::jthread cancelAfterStart([&] {
        for (int attempt = 0; attempt < 500 && !QFileInfo::exists(marker); ++attempt)
            QThread::msleep(10);
        started = QFileInfo::exists(marker);
        *cancel = true;
    });
    bool published = false;
    QElapsedTimer elapsed;
    elapsed.start();
    loadModel(slow, cancel, [&](LoadResult) { published = true; });
    cancelAfterStart.join();
    check(started && !published && elapsed.elapsed() < 6000,
          "cancelling an active converter stops the process without publishing a result");

    if (previous.isNull())
        qunsetenv("APIUM_CADMPEG_EXECUTABLE");
    else
        qputenv("APIUM_CADMPEG_EXECUTABLE", previous);
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    // Emulate the standalone converter so the subprocess contract is tested on every platform.
    const auto args = app.arguments();
    if (args.size() == 3 && args[1] == QStringLiteral("--load-performance")) {
        QElapsedTimer timer;
        timer.start();
        std::vector<std::shared_ptr<const Scene>> scenes;
        loadModel(args[2], std::make_shared<std::atomic_bool>(false), [&](LoadResult result) {
            if (!result.scene)
                return;
            std::cout << (result.preview ? "preview" : "refined") << " ready_ms=" << timer.elapsed()
                      << " import_ms=" << result.scene->importMs
                      << " tessellation_ms=" << result.scene->tessellationMs
                      << " triangles=" << result.scene->triangles << std::endl;
            scenes.push_back(std::move(result.scene));
        });
        for (const auto &scene : scenes) {
            timer.restart();
            const auto stats = statistics(*scene);
            std::cout << "statistics_ms=" << timer.nsecsElapsed() / 1e6 << " area=" << stats.area
                      << " volume=" << stats.volume.value_or(0) << std::endl;
        }
        return scenes.empty() ? 1 : 0;
    }
    if (args.size() == 7 && args[1] == QStringLiteral("convert") && args[3] == QStringLiteral("-o")
        && args[5] == QStringLiteral("--report")) {
        const QFileInfo input(args[2]);
        const auto source = input.fileName();
        if (source == QStringLiteral("rejected.sat"))
            return 1;
        if (source == QStringLiteral("no output.sab"))
            return 0;
        if (source == QStringLiteral("slow.sat")) {
            QFile marker(args[2] + QStringLiteral(".started"));
            if (!marker.open(QIODevice::WriteOnly))
                return 1;
            marker.close();
            QThread::sleep(10);
            return 1;
        }
        const bool scaled = source == QStringLiteral("scaled.sat");
        const bool lossy = source == QStringLiteral("lossy.sat");
        const auto fixture = scaled ? input.dir().filePath(QStringLiteral("Bauteil Größe.SAT")) : args[2];
        QFile report(args[6]);
        if (!QFile::copy(fixture, args[4]) || !report.open(QIODevice::WriteOnly))
            return 1;
        const QByteArray data = scaled ? R"({"generator":"cadmpeg 0.6.12+fixture","decode_report":{
            "transfer":{"geometry_transferred":true},"identity":{"dialects":{"primary":{"dialect":"sat:text"}}}},
            "check_report":{"entity_counts":{"bodies":1}}})"
            : lossy ? R"({"decode_report":{"transfer":{"geometry_transferred":true}},
                "export":{"losses":[{"severity":"warning","code":{"kind":"topology_not_transferred"}}]}})"
            : R"({"decode_report":{"transfer":{"geometry_transferred":true}}})";
        return report.write(data) == data.size() ? 0 : 1;
    }
    try {
        unitInferenceTests();
        geometryTests();
        importerTests();
        assetImporterTests();
        additionalMeshImportTests();
        additionalCadImportTests();
        cadmpegImportTests();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
