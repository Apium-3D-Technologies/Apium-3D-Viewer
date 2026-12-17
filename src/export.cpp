#include "export.hpp"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <assimp/Exporter.hpp>
#include <assimp/cexport.h>
#include <assimp/scene.h>
#include <lib3mf_implicit.hpp>
#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace apium {
namespace {

bool hasMesh(const Scene &scene, const InstanceMask *visibility)
{
    for (std::size_t i = 0; i < scene.instances.size(); ++i)
        if (visibleInstance(visibility, i) && !scene.meshes[scene.instances[i].mesh].triangles.empty())
            return true;
    return false;
}

bool write(QSaveFile &output, const void *bytes, std::size_t size)
{
    return size <= std::size_t(std::numeric_limits<qint64>::max())
        && output.write(static_cast<const char *>(bytes), qint64(size)) == qint64(size);
}

QMatrix4x4 meshTransform(ExportFormat format, double scale)
{
    const bool yUp = format == ExportFormat::Glb || format == ExportFormat::Gltf || format == ExportFormat::Fbx;
    if (format == ExportFormat::Glb || format == ExportFormat::Gltf)
        scale *= 0.001;
    else if (format == ExportFormat::Fbx)
        scale *= 0.1;
    const auto s = float(scale);
    if (yUp)
        return {s,0,0,0, 0,0,s,0, 0,-s,0,0, 0,0,0,1};
    QMatrix4x4 transform;
    transform.scale(s);
    return transform;
}

std::array<float, 3> rgb(std::uint32_t color)
{
    return {float(color & 255) / 255, float((color >> 8) & 255) / 255, float((color >> 16) & 255) / 255};
}

float linear(float component)
{
    return component <= 0.04045f ? component / 12.92f : std::pow((component + 0.055f) / 1.055f, 2.4f);
}

std::unique_ptr<aiScene> assetScene(const Scene &source, const InstanceMask *mask, ExportFormat format, double scale)
{
    const auto basis = meshTransform(format, scale);
    const bool linearColors = format == ExportFormat::Glb || format == ExportFormat::Gltf;
    const bool colored = format != ExportFormat::Stl;
    auto asset = std::make_unique<aiScene>();
    asset->mRootNode = new aiNode("Model");
    asset->mMaterials = new aiMaterial *[1]{};
    asset->mNumMaterials = 1;
    auto *material = asset->mMaterials[0] = new aiMaterial();
    const aiColor4D white(1, 1, 1, 1);
    material->AddProperty(&white, 1, AI_MATKEY_BASE_COLOR);
    material->AddProperty(&white, 1, AI_MATKEY_COLOR_DIFFUSE);

    std::vector<std::unique_ptr<aiMesh>> meshes;
    for (std::size_t i = 0; i < source.instances.size(); ++i) {
        const auto &instance = source.instances[i];
        const auto &mesh = source.meshes[instance.mesh];
        if (!visibleInstance(mask, i) || mesh.triangles.empty())
            continue;

        auto exported = std::make_unique<aiMesh>();
        exported->mName = aiString("Mesh " + std::to_string(i + 1));
        exported->mPrimitiveTypes = aiPrimitiveType_TRIANGLE;
        exported->mNumVertices = unsigned(mesh.vertices.size());
        exported->mVertices = new aiVector3D[exported->mNumVertices];
        if (colored)
            exported->mColors[0] = new aiColor4D[exported->mNumVertices];
        const auto transform = basis * instance.transform;
        const bool mirrored = transform.determinant() < 0;
        for (unsigned vertex = 0; vertex < exported->mNumVertices; ++vertex) {
            const auto &input = mesh.vertices[vertex];
            const auto point = transform.map(input.point());
            if (!validPoint(point))
                throw std::runtime_error("Non-finite export vertex");
            exported->mVertices[vertex] = {point.x(), point.y(), point.z()};
            if (colored) {
                auto [r,g,b] = rgb(input.color);
                exported->mColors[0][vertex] = linearColors ? aiColor4D(linear(r), linear(g), linear(b), 1)
                                                           : aiColor4D(r, g, b, 1);
            }
        }
        exported->mNumFaces = unsigned(mesh.triangles.size() / 3);
        exported->mFaces = new aiFace[exported->mNumFaces];
        for (unsigned i = 0; i < exported->mNumFaces; ++i) {
            const auto *indices = &mesh.triangles[std::size_t(i) * 3];
            auto &face = exported->mFaces[i];
            face.mIndices = new unsigned[3]{indices[0], indices[mirrored ? 2 : 1], indices[mirrored ? 1 : 2]};
            face.mNumIndices = 3;
        }
        meshes.push_back(std::move(exported));
    }
    asset->mMeshes = new aiMesh *[meshes.size()]{};
    asset->mNumMeshes = unsigned(meshes.size());
    asset->mRootNode->mChildren = new aiNode *[meshes.size()]{};
    asset->mRootNode->mNumChildren = asset->mNumMeshes;
    for (unsigned i = 0; i < asset->mNumMeshes; ++i) {
        asset->mMeshes[i] = meshes[i].release();
        auto *node = asset->mRootNode->mChildren[i] = new aiNode(asset->mMeshes[i]->mName.C_Str());
        node->mParent = asset->mRootNode;
        node->mMeshes = new unsigned[1]{i};
        node->mNumMeshes = 1;
    }
    return asset;
}

bool writeGltf(QSaveFile &output, const aiExportDataBlob &json)
{
    const auto *binary = json.next;
    if (!binary || binary->next || json.size > std::size_t(std::numeric_limits<qsizetype>::max())
        || binary->size > std::size_t(std::numeric_limits<qsizetype>::max()))
        return false;
    auto document = QJsonDocument::fromJson(QByteArray::fromRawData(
        static_cast<const char *>(json.data), qsizetype(json.size)));
    auto root = document.object();
    auto buffers = root.value(QStringLiteral("buffers")).toArray();
    if (buffers.size() != 1)
        return false;
    auto buffer = buffers[0].toObject();
    const auto data = QByteArray::fromRawData(static_cast<const char *>(binary->data), qsizetype(binary->size));
    buffer.insert(QStringLiteral("uri"), QString::fromLatin1("data:application/octet-stream;base64," + data.toBase64()));
    buffers[0] = buffer;
    root.insert(QStringLiteral("buffers"), buffers);
    document.setObject(root);
    const auto encoded = document.toJson(QJsonDocument::Compact);
    return write(output, encoded.constData(), encoded.size());
}

bool writeAsset(QSaveFile &output, const Scene &scene, const InstanceMask *mask, ExportFormat format, double scale)
{
    const auto asset = assetScene(scene, mask, format, scale);
    Assimp::Exporter exporter;
    const char *identifier = nullptr;
    switch (format) {
    case ExportFormat::Stl: identifier = "stlb"; break;
    case ExportFormat::Obj: identifier = "objnomtl"; break;
    case ExportFormat::Glb: identifier = "glb2"; break;
    case ExportFormat::Gltf: identifier = "gltf2"; break;
    case ExportFormat::Fbx: identifier = "fbxa"; break;
    default: return false;
    }
    const auto *blob = exporter.ExportToBlob(asset.get(), identifier);
    if (!blob)
        return false;
    if (format == ExportFormat::Gltf)
        return writeGltf(output, *blob);
    return !blob->next && write(output, blob->data, blob->size);
}

std::size_t write3mf(QSaveFile &output, const Scene &scene, const InstanceMask *mask, double scale,
                    bool colored = true, const Cancel &cancel = {})
{
    const auto library = Lib3MF::CWrapper::loadLibrary();
    const auto model = library->CreateModel();
    model->SetUnit(Lib3MF::eModelUnit::MilliMeter);
    const auto palette = colored ? model->AddColorGroup() : Lib3MF::PColorGroup{};
    const auto resource = palette ? palette->GetUniqueResourceID() : 0;
    std::unordered_map<std::uint32_t, Lib3MF_uint32> colors;
    std::vector<Lib3MF::PMeshObject> meshes(scene.meshes.size());
    QMatrix4x4 units;
    units.scale(float(scale));
    std::size_t count = 0;
    for (std::size_t i = 0; i < scene.instances.size(); ++i) {
        if (cancel && *cancel)
            return 0;
        const auto &instance = scene.instances[i];
        const auto &mesh = scene.meshes[instance.mesh];
        if (!visibleInstance(mask, i) || mesh.triangles.empty())
            continue;
        auto &saved = meshes[instance.mesh];
        if (!saved) {
            saved = model->AddMeshObject();
            std::vector<Lib3MF::sPosition> points;
            std::vector<Lib3MF_uint32> vertexColors;
            std::vector<Lib3MF::sTriangle> triangles;
            std::vector<Lib3MF::sTriangleProperties> properties;
            points.reserve(mesh.vertices.size());
            triangles.reserve(mesh.triangles.size() / 3);
            if (palette) {
                vertexColors.reserve(mesh.vertices.size());
                properties.reserve(mesh.triangles.size() / 3);
            }
            for (const auto &vertex : mesh.vertices) {
                if (cancel && points.size() % 4096 == 0 && *cancel)
                    return 0;
                points.push_back({{vertex.x, vertex.y, vertex.z}});
                if (palette) {
                    auto [id, added] = colors.try_emplace(vertex.color);
                    if (added)
                        id->second = palette->AddColor({std::uint8_t(vertex.color), std::uint8_t(vertex.color >> 8),
                                                        std::uint8_t(vertex.color >> 16), 255});
                    vertexColors.push_back(id->second);
                }
            }
            for (std::size_t i = 0; i < mesh.triangles.size(); i += 3) {
                if (cancel && triangles.size() % 4096 == 0 && *cancel)
                    return 0;
                const auto *indices = &mesh.triangles[i];
                triangles.push_back({{indices[0], indices[1], indices[2]}});
                if (palette)
                    properties.push_back({resource, {vertexColors[indices[0]], vertexColors[indices[1]], vertexColors[indices[2]]}});
            }
            saved->SetGeometry(points, triangles);
            if (palette)
                saved->SetAllTriangleProperties(properties);
        }
        const auto world = units * instance.transform;
        Lib3MF::sTransform transform{};
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 3; ++row)
                transform.m_Fields[column][row] = world(row, column);
        model->AddBuildItem(saved.get(), transform);
        ++count;
    }
    if (count == 0 || (cancel && *cancel))
        return 0;
    const auto writer = model->QueryWriter("3mf");
    if (cancel) {
        writer->SetProgressCallback([](bool *abort, double, Lib3MF::eProgressIdentifier, void *token) {
            *abort = static_cast<const std::atomic_bool *>(token)->load(std::memory_order_relaxed);
        }, cancel.get());
    }
    std::vector<Lib3MF_uint8> bytes;
    writer->WriteToBuffer(bytes);
    return write(output, bytes.data(), bytes.size()) ? count : 0;
}

}

std::size_t exportPrintPlate(const Scene &scene, const InstanceMask *visibility, const QString &path,
                            double millimetersPerCoordinate, const Cancel &cancel)
{
    if (scene.quality != Scene::Quality::Final || !std::isfinite(float(millimetersPerCoordinate)) || float(millimetersPerCoordinate) <= 0)
        return 0;
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly))
        return 0;
    try {
        const auto count = write3mf(output, scene, visibility, millimetersPerCoordinate, false, cancel);
        return count && !(cancel && *cancel) && output.commit() ? count : 0;
    } catch (...) {
        return 0;
    }
}

QString ExportTarget::filter() const
{
    QStringList patterns;
    for (const auto &extension : extensions)
        patterns.push_back(QStringLiteral("*.") + extension);
    return name + QStringLiteral(" (") + patterns.join(QLatin1Char(' ')) + QLatin1Char(')');
}

std::vector<ExportTarget> exportTargets(const Scene &scene, const InstanceMask *visibility)
{
    std::vector<ExportTarget> targets;
    if (scene.quality == Scene::Quality::Final && hasMesh(scene, visibility)) {
        targets = {
            {ExportFormat::Stl, QStringLiteral("STL"), {QStringLiteral("stl")}},
            {ExportFormat::ThreeMf, QStringLiteral("3MF"), {QStringLiteral("3mf")}},
            {ExportFormat::Obj, QStringLiteral("Wavefront OBJ"), {QStringLiteral("obj")}},
            {ExportFormat::Glb, QStringLiteral("GLB"), {QStringLiteral("glb")}},
            {ExportFormat::Gltf, QStringLiteral("glTF"), {QStringLiteral("gltf")}},
            {ExportFormat::Fbx, QStringLiteral("FBX"), {QStringLiteral("fbx")}}
        };
    }
    if (scene.cad)
        targets.push_back({ExportFormat::Step, QStringLiteral("STEP"), {QStringLiteral("step"), QStringLiteral("stp")}});
    return targets;
}

ExportResult exportModel(const Scene &scene, const InstanceMask *visibility, ExportFormat format,
                         const QString &path, double unitlessToMillimeters)
{
    const auto targets = exportTargets(scene, visibility);
    const auto target = std::ranges::find(targets, format, &ExportTarget::format);
    if (target == targets.end() || !target->extensions.contains(QFileInfo(path).suffix().toLower()))
        return ExportResult::Unsupported;

    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly))
        return ExportResult::Failed;
    try {
        const auto *mask = visibility;
        const double scale = scene.unit.isEmpty() ? unitlessToMillimeters : 1;
        bool written = false;
        if (format == ExportFormat::Step) {
            std::ostringstream stream;
            if (writeCadStep(scene, stream)) {
                const auto bytes = stream.view();
                written = write(output, bytes.data(), bytes.size());
            }
        } else if (std::isfinite(float(scale)) && float(scale) > 0) {
            written = format == ExportFormat::ThreeMf ? write3mf(output, scene, mask, scale)
                                                      : writeAsset(output, scene, mask, format, scale);
        }
        return written && output.commit() ? ExportResult::Success : ExportResult::Failed;
    } catch (...) {
        return ExportResult::Failed;
    }
}

}
