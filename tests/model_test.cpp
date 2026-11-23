#include "model.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <lib3mf_implicit.hpp>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <STEPControl_Writer.hxx>
#include <algorithm>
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
    const auto picked = pickFace(scene, {0.75f,0.25f,1}, {0,0,-1}, {});
    check(picked && picked->triangles.size() == 2 && picked->outline.size() == 8,
          "coplanar triangles should form a four-edge face");
    check(close(picked->plane.distance({0.2f,0.3f,0}), 0), "picked plane lies on the face");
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
    check(mf.scene && mf.scene->unit == QStringLiteral("mm"), "3MF inches normalized to mm");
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
    check(!section(*cad.scene, {{1,0,0},{1,0,0}}).empty(), "STEP section curve");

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
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    try {
        geometryTests();
        importerTests();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
