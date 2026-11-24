#include "model.hpp"
#include "export.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QtEndian>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <lib3mf_implicit.hpp>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <STEPControl_Writer.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <numbers>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>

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

void geometryTests()
{
    const auto scene = square();
    const auto stats = meshStatistics(scene);
    check(close(stats.area, 1), "square area");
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
    check(meshStatistics(reversed).mesh.windingErrors == 1, "mesh diagnostics identify wrong winding");
    const auto picked = pickFace(scene, {0.75f,0.25f,1}, {0,0,-1}, {});
    check(picked && picked->triangles.size() == 2 && picked->outline.size() == 8,
          "coplanar triangles should form a four-edge face");
    check(close(picked->plane.distance({0.2f,0.3f,0}), 0), "picked plane lies on the face");
    const auto edge = pickMeasureFeature(scene, {0.5f,0.01f,1}, {0,0,-1}, {}, nullptr, 0.03f);
    check(edge && edge->kind == FeatureKind::Edge && close(measure(*edge)->value, 1), "welded edge length");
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
    auto parallelEdge = *edge;
    parallelEdge.anchor = {8,3,0};
    parallelEdge.direction = -parallelEdge.direction;
    const auto spacing = measure(*edge, &parallelEdge);
    check(spacing && spacing->angleDegrees && close(*spacing->angleDegrees, 0) && close(spacing->value, 3)
          && close(spacing->first.x(), spacing->second.x()), "straight-line distance ignores endpoint offsets");
    orthogonal.anchor = {5,2,4};
    const auto skew = measure(*edge, &orthogonal);
    check(skew && close(skew->value, 4), "shortest distance on skew lines");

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
    loadModel(path, cancel, [&](LoadResult loaded) {
        if (loaded.preview && preview)
            *preview = std::move(loaded);
        else
            result = std::move(loaded);
    });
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
    for (const auto *suffix : {"fbx", "glb", "gltf"})
        check(filters.contains(QStringLiteral("*.") + QLatin1StringView(suffix))
              && supportsModel(QStringLiteral("Model.") + QLatin1StringView(suffix).toString().toUpper()),
              "new formats are accepted by the picker and drop router");
}

void importerTests()
{
    QTemporaryDir files;
    check(files.isValid(), "fixture directory");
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

    STEPControl_Writer step;
    const auto box = BRepPrimAPI_MakeBox(2, 3, 4).Shape();
    check(step.Transfer(box, STEPControl_AsIs) == IFSelect_RetDone, "STEP fixture transfer");
    std::ostringstream stream;
    check(step.WriteStream(stream) == IFSelect_RetDone, "STEP fixture write");
    auto cad = read(files.filePath(QStringLiteral("précision.step")), QByteArray::fromStdString(stream.str()));
    check(cad.scene && cad.scene->isCad && cad.scene->triangles >= 12, "STEP geometry and tessellation");
    const auto properties = statistics(*cad.scene);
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
    check(!pickFace(*nested.scene, {1,1,5}, {0,0,-1}, {}, &onlySecond)
          && pickFace(*nested.scene, {6,1,5}, {0,0,-1}, {}, &onlySecond), "visibility filters picking");
    check(section(*nested.scene, {{1,0,0},{1,0,0}}, &onlySecond).empty()
          && !section(*nested.scene, {{6,0,0},{1,0,0}}, &onlySecond).empty(),
          "visibility filters exact sections");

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
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    try {
        geometryTests();
        importerTests();
        assetImporterTests();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
