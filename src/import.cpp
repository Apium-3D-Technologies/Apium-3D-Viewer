#include "model.hpp"
#include "export.hpp"

#include <QBuffer>
#include <QImageReader>
#include <QCoreApplication>
#include <zip.h>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>
#include <QUrl>
#include <QXmlStreamReader>
#include <QtEndian>
#include <bit>
#include <fast_obj.h>
#include <lib3mf_implicit.hpp>
#include <assimp/DefaultIOSystem.h>
#include <assimp/Importer.hpp>
#include <assimp/ProgressHandler.hpp>
#include <assimp/commonMetaData.h>
#include <assimp/config.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Section.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepGProp.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <BinTools.hxx>
#include <Bnd_Box.hxx>
#include <GCPnts_QuasiUniformDeflection.hxx>
#include <GProp_GProps.hxx>
#include <IGESCAFControl_Reader.hxx>
#include <IGESData_IGESModel.hxx>
#include <IntCurvesFace_Intersector.hxx>
#include <Message_ProgressIndicator.hxx>
#include <Quantity_Color.hxx>
#include <RWStl.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <TDF_Tool.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS_Vertex.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace apium {

struct CadStatisticsGeometry {
    std::mutex mutex;
    TopoDS_Compound shape;
    std::vector<TopoDS_Shape> occurrences;
    std::optional<Statistics> all;
    std::optional<std::pair<InstanceMask, Statistics>> last;
};

struct CadGeometry {
    std::mutex mutex;
    occ::handle<TDocStd_Document> document;
    TopoDS_Compound shape;
    std::vector<TopoDS_Shape> occurrences;
    std::vector<TopLoc_Location> transforms;
    std::vector<std::vector<TopoDS_Face>> faces;
    std::mutex statisticsMutex;
    std::shared_ptr<CadStatisticsGeometry> statistics;
};

namespace {

using Clock = QElapsedTimer;

enum class ModelFormat { Obj, Stl, ThreeMf, Step, Iges, Brep, Cadmpeg, Fbx, Gltf, Ply, Off, Collada, StepZip, Dxf, ThreeDs, Unsupported };

constexpr std::array formats{
    std::pair{QLatin1StringView("obj"), ModelFormat::Obj},
    std::pair{QLatin1StringView("stl"), ModelFormat::Stl},
    std::pair{QLatin1StringView("3mf"), ModelFormat::ThreeMf},
    std::pair{QLatin1StringView("stp"), ModelFormat::Step},
    std::pair{QLatin1StringView("step"), ModelFormat::Step},
    std::pair{QLatin1StringView("igs"), ModelFormat::Iges},
    std::pair{QLatin1StringView("iges"), ModelFormat::Iges},
    std::pair{QLatin1StringView("brep"), ModelFormat::Brep},
    std::pair{QLatin1StringView("sat"), ModelFormat::Cadmpeg},
    std::pair{QLatin1StringView("sab"), ModelFormat::Cadmpeg},
    std::pair{QLatin1StringView("f3d"), ModelFormat::Cadmpeg},
    std::pair{QLatin1StringView("fbx"), ModelFormat::Fbx},
    std::pair{QLatin1StringView("glb"), ModelFormat::Gltf},
    std::pair{QLatin1StringView("gltf"), ModelFormat::Gltf},
    std::pair{QLatin1StringView("ply"), ModelFormat::Ply},
    std::pair{QLatin1StringView("off"), ModelFormat::Off},
    std::pair{QLatin1StringView("dae"), ModelFormat::Collada},
    std::pair{QLatin1StringView("stpz"), ModelFormat::StepZip},
    std::pair{QLatin1StringView("stepz"), ModelFormat::StepZip},
    std::pair{QLatin1StringView("dxf"), ModelFormat::Dxf},
    std::pair{QLatin1StringView("3ds"), ModelFormat::ThreeDs}
};

ModelFormat formatOf(const QString &path)
{
    if (path.endsWith(u".step.zip", Qt::CaseInsensitive) || path.endsWith(u".stp.zip", Qt::CaseInsensitive))
        return ModelFormat::StepZip;
    const auto suffix = QFileInfo(path).suffix().toLower();
    const auto entry = std::ranges::find_if(formats, [&](const auto &format) { return format.first == suffix; });
    return entry == formats.end() ? ModelFormat::Unsupported : entry->second;
}

void reportProgress(const LoadProgress &progress, double value)
{
    if (progress && std::isfinite(value))
        progress(std::clamp(value, 0.0, 1.0));
}

LoadProgress progressRange(const LoadProgress &progress, double first, double last)
{
    if (!progress)
        return {};
    return [progress, first, last](double value) {
        if (std::isfinite(value) && value >= 0)
            progress(first + (last - first) * std::clamp(value, 0.0, 1.0));
    };
}

// Keep byte progress independent of parser lookahead and seeks.
class ProgressFile final : public std::streambuf {
public:
    ProgressFile(const QString &path, LoadProgress progress)
        : progress_(std::move(progress)), size_(QFileInfo(path).size())
    {
        file_.open(std::filesystem::path(path.toStdU16String()), std::ios::in | std::ios::binary);
    }

    bool is_open() const { return file_.is_open(); }

protected:
    int_type underflow() override
    {
        if (gptr() && gptr() < egptr())
            return traits_type::to_int_type(*gptr());
        const auto count = file_.sgetn(buffer_.data(), buffer_.size());
        if (count <= 0)
            return traits_type::eof();
        setg(buffer_.data(), buffer_.data(), buffer_.data() + count);
        if (progress_ && size_ > 0) {
            const auto position = file_.pubseekoff(0, std::ios::cur, std::ios::in);
            if (position != pos_type(off_type(-1)))
                reportProgress(progress_, double(off_type(position)) / size_);
        }
        return traits_type::to_int_type(*gptr());
    }

    pos_type seekoff(off_type offset, std::ios::seekdir direction, std::ios::openmode mode) override
    {
        if (direction == std::ios::cur && gptr())
            offset -= egptr() - gptr();
        const auto position = file_.pubseekoff(offset, direction, mode);
        if (position != pos_type(off_type(-1)))
            setg(nullptr, nullptr, nullptr);
        return position;
    }

    pos_type seekpos(pos_type position, std::ios::openmode mode) override
    {
        const auto result = file_.pubseekpos(position, mode);
        if (result != pos_type(off_type(-1)))
            setg(nullptr, nullptr, nullptr);
        return result;
    }

private:
    std::filebuf file_;
    std::array<char, 64 * 1024> buffer_;
    LoadProgress progress_;
    qint64 size_;
};

class ImportProgress final : public Message_ProgressIndicator {
public:
    explicit ImportProgress(Cancel cancel, LoadProgress progress = {})
        : cancel_(std::move(cancel)), progress_(std::move(progress)) {}

protected:
    bool UserBreak() override { return *cancel_; }
    void Show(const Message_ProgressScope &, const bool) override { reportProgress(progress_, GetPosition()); }

private:
    Cancel cancel_;
    LoadProgress progress_;
};

double milliseconds(const Clock &timer) { return timer.nsecsElapsed() / 1e6; }

std::uint32_t rgba(unsigned r, unsigned g, unsigned b)
{
    return r | (g << 8) | (b << 16) | 0xff000000u;
}

unsigned channel(double v)
{
    return unsigned(std::lround(std::clamp(std::isfinite(v) ? v : 0, 0.0, 1.0) * 255));
}

Index vertex(Mesh &mesh, QVector3D p, std::uint32_t color = fallbackColor)
{
    if (!validPoint(p) || mesh.vertices.size() >= std::size_t(std::numeric_limits<int>::max()) / sizeof(Vertex))
        throw std::runtime_error("Invalid or oversized mesh");
    const auto result = Index(mesh.vertices.size());
    mesh.vertices.push_back({p.x(), p.y(), p.z(), color});
    return result;
}

void triangle(Mesh &mesh, Index a, Index b, Index c)
{
    if (a >= mesh.vertices.size() || b >= mesh.vertices.size() || c >= mesh.vertices.size()
        || mesh.triangles.size() > std::size_t(std::numeric_limits<int>::max()) / (2 * sizeof(Index)) - 3)
        throw std::runtime_error("Invalid or oversized index buffer");
    mesh.triangles.insert(mesh.triangles.end(), {a, b, c});
}

QVector3D point(const gp_Pnt &p) { return {float(p.X()), float(p.Y()), float(p.Z())}; }

QMatrix4x4 matrix(const gp_Trsf &trsf)
{
    QMatrix4x4 result;
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 4; ++col)
            result(row, col) = float(trsf.Value(row + 1, col + 1));
    return result;
}

void appendPoly(Mesh &mesh, const Poly_Triangulation &poly, const gp_Trsf &location,
                bool reverse, std::uint32_t color, std::optional<Index> face = {})
{
    const auto base = Index(mesh.vertices.size());
    if (!face) {
        mesh.vertices.reserve(poly.NbNodes());
        mesh.triangles.reserve(std::size_t(poly.NbTriangles()) * 3);
    }
    for (int i = 1; i <= poly.NbNodes(); ++i)
        vertex(mesh, point(poly.Node(i).Transformed(location)), color);
    for (int i = 1; i <= poly.NbTriangles(); ++i) {
        int a, b, c;
        poly.Triangle(i).Get(a, b, c);
        if (reverse)
            std::swap(b, c);
        triangle(mesh, base + a - 1, base + b - 1, base + c - 1);
        if (face)
            mesh.faces.push_back(*face);
    }
}

using Cache = std::unordered_map<std::uint64_t, Index>;

Index coloredVertex(Mesh &mesh, Cache &cache, Index original, QVector3D position, std::uint32_t color)
{
    auto [it, inserted] = cache.try_emplace((std::uint64_t(original) << 32) | color, 0);
    if (inserted)
        it->second = vertex(mesh, position, color);
    return it->second;
}

void polygon(Mesh &mesh, std::vector<Index> &indices, const Cancel &cancel)
{
    if (indices.size() < 3)
        return;
    if (indices.size() == 3) {
        triangle(mesh, indices[0], indices[1], indices[2]);
        return;
    }
    // Ear clipping preserves concave OBJ faces.
    // Use a local frame and project onto the dominant plane. Absolute
    // float cross products lose the entire area of small translated faces.
    const auto origin = mesh.vertices[indices.front()].point();
    const auto coord = [&](Index i, int axis) {
        return double(mesh.vertices[i].point()[axis]) - origin[axis];
    };
    std::array<double, 3> normal{};
    for (std::size_t i = 0; i < indices.size(); ++i) {
        const auto a = indices[i], b = indices[(i + 1) % indices.size()];
        for (int k = 0; k < 3; ++k) {
            const int x = (k + 1) % 3, y = (k + 2) % 3;
            normal[k] += coord(a,x) * coord(b,y) - coord(a,y) * coord(b,x);
        }
    }
    const int axis = int(std::ranges::max_element(normal, {}, [](double v) { return std::abs(v); }) - normal.begin());
    if (normal[axis] == 0)
        throw std::runtime_error("Degenerate OBJ polygon");
    const int x = (axis + 1) % 3, y = (axis + 2) % 3;
    const auto sign = std::copysign(1.0, normal[axis]);
    const auto turn = [&](Index a, Index b, Index c) {
        const double left = (coord(b,x) - coord(a,x)) * (coord(c,y) - coord(a,y));
        const double right = (coord(b,y) - coord(a,y)) * (coord(c,x) - coord(a,x));
        const auto tolerance = (std::abs(left) + std::abs(right)) * 8 * std::numeric_limits<double>::epsilon();
        return std::abs(left - right) <= tolerance ? 0.0 : sign * (left - right);
    };
    while (indices.size() > 3) {
        bool found = false;
        for (std::size_t i = 0; i < indices.size(); ++i) {
            if (*cancel)
                return;
            const auto a = indices[(i + indices.size() - 1) % indices.size()];
            const auto b = indices[i];
            const auto c = indices[(i + 1) % indices.size()];
            if (turn(a,b,c) <= 0)
                continue;
            if (std::ranges::any_of(indices, [&](Index p) {
                return p != a && p != b && p != c
                    && turn(a,b,p) >= 0 && turn(b,c,p) >= 0 && turn(c,a,p) >= 0;
            }))
                continue;
            triangle(mesh, a,b,c);
            indices.erase(indices.begin() + std::ptrdiff_t(i));
            found = true;
            break;
        }
        if (!found)
            throw std::runtime_error("OBJ polygon cannot be triangulated");
    }
    triangle(mesh, indices[0], indices[1], indices[2]);
}

// Decode on the import worker. Missing or unsupported textures leave the
// diffuse colour intact. Keep external references local to the model folder.
QImage decodeTexture(QIODevice &input)
{
    QImageReader reader(&input);
    const auto size = reader.size();
    if (!size.isValid() || size.width() > 8192 || size.height() > 8192
        || qint64(size.width()) * size.height() > 32 * 1024 * 1024)
        return {};
    return reader.read().convertToFormat(QImage::Format_RGBA8888);
}

QImage textureBytes(const void *data, qsizetype size)
{
    QBuffer buffer;
    buffer.setData(QByteArray::fromRawData(static_cast<const char *>(data), size));
    buffer.open(QIODevice::ReadOnly);
    return decodeTexture(buffer);
}

QImage localTexture(const QString &model, QString name)
{
    const QDir folder(QFileInfo(model).canonicalPath());
    name = QDir::fromNativeSeparators(name);
    if (name.startsWith(u"//") || name.contains(u"://"))
        return {};
    const QFileInfo target(folder, name);
    const auto file = target.canonicalFilePath();
    if (file.isEmpty() || folder.relativeFilePath(file).startsWith(u"../")
        || QDir::isAbsolutePath(folder.relativeFilePath(file)) || !target.isFile())
        return {};
    QFile input(file);
    return input.open(QIODevice::ReadOnly) ? decodeTexture(input) : QImage{};
}

void textureRange(Mesh &mesh, Index first, const QImage &image)
{
    if (image.isNull() || first == mesh.triangles.size())
        return;
    mesh.uv.resize(mesh.vertices.size());
    const auto count = Index(mesh.triangles.size() - first);
    if (!mesh.textures.empty()) {
        auto &last = mesh.textures.back();
        if (last.first + last.count == first && last.image.cacheKey() == image.cacheKey()) {
            last.count += count;
            return;
        }
    }
    mesh.textures.push_back({first, count, image});
}

void readObj(const QString &path, Scene &scene, const Cancel &cancel, const LoadProgress &progress)
{
    struct Context {
        const Cancel &cancel;
        const LoadProgress &progress;
        QString path;
    } context{cancel, progress, QFileInfo(path).absoluteFilePath()};
    const fastObjCallbacks callbacks{
        [](const char *name, void *) -> void * {
            auto file = std::make_unique<QFile>(QString::fromUtf8(name));
            return file->open(QIODevice::ReadOnly) ? file.release() : nullptr;
        },
        [](void *file, void *) { delete static_cast<QFile *>(file); },
        [](void *file, void *data, size_t size, void *user) -> size_t {
            const auto &context = *static_cast<Context *>(user);
            if (*context.cancel)
                return 0;
            auto &input = *static_cast<QFile *>(file);
            const auto read = input.read(static_cast<char *>(data), qint64(size));
            if (input.fileName() == context.path && input.size() > 0)
                reportProgress(context.progress, 0.45 * double(input.pos()) / input.size());
            return size_t(std::max<qint64>(0, read));
        },
        [](void *file, void *) -> unsigned long {
            return static_cast<unsigned long>(std::min<quint64>(static_cast<QFile *>(file)->size(), ULONG_MAX));
        }
    };
    const auto absolute = QFileInfo(path).absoluteFilePath().toUtf8();
    const std::unique_ptr<fastObjMesh, decltype(&fast_obj_destroy)> obj(
        fast_obj_read_with_callbacks(absolute.constData(), &callbacks, &context), fast_obj_destroy);
    if (!obj)
        throw std::runtime_error("OBJ reader failed");
    scene.meshes.emplace_back();
    Cache cache;
    if (obj->object_count <= 1) {
        cache.reserve(obj->position_count);
        scene.meshes.back().vertices.reserve(obj->position_count);
        scene.meshes.back().triangles.reserve(obj->index_count);
    }
    std::vector<Index> face;
    unsigned offset = 0;
    unsigned object = 0, group = 0;
    auto parts = std::make_shared<std::vector<Part>>();
    QString objectName, groupName;
    std::unordered_map<unsigned, QImage> images;
    std::map<std::tuple<unsigned, unsigned, std::uint32_t>, Index> textured;
    const auto finish = [&] {
        auto &mesh = scene.meshes.back();
        if (mesh.triangles.empty())
            return;
        if (!mesh.uv.empty())
            mesh.uv.resize(mesh.vertices.size());
        const auto first = scene.instances.size();
        scene.instances.push_back({scene.meshes.size() - 1, {}});
        const auto name = groupName.isEmpty() ? objectName : objectName.isEmpty() ? groupName
            : objectName + QStringLiteral(" / ") + groupName;
        parts->push_back({name, first, first + 1, {}});
    };
    for (unsigned i = 0; i < obj->face_count && !*cancel; ++i) {
        if (i % 1024 == 0)
            reportProgress(progress, 0.45 + 0.55 * double(i) / obj->face_count);
        const bool nextObject = object < obj->object_count && obj->objects[object].face_offset == i;
        const bool nextGroup = group < obj->group_count && obj->groups[group].face_offset == i;
        if (nextObject || nextGroup) {
            if (!scene.meshes.back().triangles.empty()) {
                finish();
                scene.meshes.emplace_back();
                cache.clear();
                textured.clear();
            }
            if (nextObject) {
                objectName = QString::fromUtf8(obj->objects[object++].name);
                groupName.clear();
            }
            if (nextGroup)
                groupName = QString::fromUtf8(obj->groups[group++].name);
        }
        auto &mesh = scene.meshes.back();
        const unsigned count = obj->face_vertices[i];
        if (count > obj->index_count - offset)
            throw std::runtime_error("OBJ index count mismatch");
        const unsigned material = obj->face_materials[i];
        std::uint32_t color = fallbackColor;
        const QImage *texture = nullptr;
        if (material < obj->material_count && !obj->materials[material].fallback) {
            const auto &kd = obj->materials[material].Kd;
            color = rgba(channel(kd[0]), channel(kd[1]), channel(kd[2]));
            const auto map = obj->materials[material].map_Kd;
            if (map && map < obj->texture_count) {
                auto [it, added] = images.try_emplace(map);
                if (added)
                    it->second = localTexture(path, QString::fromUtf8(obj->textures[map].path));
                if (!it->second.isNull())
                    texture = &it->second;
            }
        }
        // A material can also be used on faces without texture coordinates.
        for (unsigned j = 0; texture && j < count; ++j) {
            const auto t = obj->indices[offset + j].t;
            if (!t || t >= obj->texcoord_count)
                texture = nullptr;
        }
        face.clear();
        for (unsigned j = 0; j < count; ++j) {
            const auto idx = obj->indices[offset + j].p;
            if (!idx || idx >= obj->position_count)
                throw std::runtime_error("Invalid OBJ position index");
            const float *p = obj->positions + std::size_t(idx) * 3;
            const auto t = obj->indices[offset + j].t;
            if (texture) {
                auto [it, added] = textured.try_emplace(std::tuple{idx, t, color}, 0);
                if (added) {
                    it->second = vertex(mesh, {p[0], p[1], p[2]}, color);
                    mesh.uv.resize(mesh.vertices.size());
                    mesh.uv.back() = {obj->texcoords[2 * t], 1 - obj->texcoords[2 * t + 1]};
                }
                face.push_back(it->second);
            } else {
                face.push_back(coloredVertex(mesh, cache, idx, {p[0], p[1], p[2]}, color));
            }
        }
        offset += count;
        const auto first = Index(mesh.triangles.size());
        polygon(mesh, face, cancel);
        if (texture)
            textureRange(mesh, first, *texture);
    }
    finish();
    if (scene.meshes.back().triangles.empty())
        scene.meshes.pop_back();
    if (parts->size() > 1 || (!parts->empty() && !parts->front().name.isEmpty()))
        scene.parts = parts;
}

QMatrix4x4 matrix(const Lib3MF::sTransform &transform)
{
    QMatrix4x4 result;
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 4; ++col)
            result(row,col) = transform.m_Fields[col][row];
    return result;
}

auto openArchive(const uchar *bytes, qint64 size)
{
    auto *source = bytes ? zip_source_buffer_create(bytes, size, 0, nullptr) : nullptr;
    auto *archive = source ? zip_open_from_source(source, ZIP_RDONLY, nullptr) : nullptr;
    if (source && !archive)
        zip_source_free(source);
    return std::unique_ptr<zip_t, decltype(&zip_discard)>(archive, zip_discard);
}

// Slicer plate assignments are optional. Only use them if each build item
// can be matched exactly once by model object ID and occurrence number.
struct PlateLayout {
    std::vector<QString> names;
    std::map<std::pair<unsigned, unsigned>, std::size_t> assignments;
};

PlateLayout readPlates(const uchar *bytes, qint64 size)
{
    auto zip = openArchive(bytes, size);
    zip_stat_t info{};
    if (!zip || zip_stat(zip.get(), "Metadata/model_settings.config", 0, &info)
        || !info.size || info.size > 4 * 1024 * 1024)
        return {};
    std::unique_ptr<zip_file_t, decltype(&zip_fclose)> entry(zip_fopen_index(zip.get(), info.index, 0), zip_fclose);
    QByteArray data(qsizetype(info.size), Qt::Uninitialized);
    if (!entry || zip_fread(entry.get(), data.data(), info.size) != data.size())
        return {};
    PlateLayout layout;
    QXmlStreamReader xml(data);
    bool plate = false, instance = false;
    QString id, name, object, occurrence;
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isDTD())
            return {};
        if (xml.isStartElement()) {
            if (xml.name() == u"plate") {
                if (plate)
                    return {};
                plate = true;
                id.clear();
                name.clear();
            } else if (plate && xml.name() == u"model_instance") {
                instance = true;
                object.clear();
                occurrence.clear();
            } else if (plate && xml.name() == u"metadata") {
                const auto attributes = xml.attributes();
                const auto key = attributes.value(u"key");
                const auto value = attributes.value(u"value").toString();
                if (instance && key == u"object_id")
                    object = value;
                else if (instance && key == u"instance_id")
                    occurrence = value;
                else if (!instance && (key == u"plater_name" || key == u"plate_name"))
                    name = value;
                else if (!instance && key == u"plater_id")
                    id = value;
            }
        } else if (xml.isEndElement() && instance && xml.name() == u"model_instance") {
            bool valid = false;
            const auto key = std::pair{object.toUInt(), occurrence.toUInt(&valid)};
            if (!key.first || !valid || !layout.assignments.emplace(key, layout.names.size()).second)
                return {};
            instance = false;
        } else if (xml.isEndElement() && xml.name() == u"plate") {
            if (id.isEmpty())
                id = QString::number(layout.names.size() + 1);
            layout.names.push_back(name.isEmpty() ? QStringLiteral("#") + id : name);
            plate = false;
        }
    }
    if (xml.hasError() || layout.names.size() < 2)
        return {};
    return layout;
}

void read3mf(const QString &path, Scene &scene, const Cancel &cancel, const LoadProgress &progress)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("3MF file could not be opened");
    const auto bytes = file.map(0, file.size());
    if (!bytes)
        throw std::runtime_error("3MF file could not be mapped");
    const auto wrapper = Lib3MF::CWrapper::loadLibrary();
    const auto model = wrapper->CreateModel();
    const auto reader = model->QueryReader("3mf");
    struct Context {
        const Cancel &cancel;
        LoadProgress progress;
    } context{cancel, progressRange(progress, 0, 0.55)};
    reader->SetProgressCallback([](bool *aborted, double value, Lib3MF::eProgressIdentifier, void *user) {
        const auto &context = *static_cast<Context *>(user);
        *aborted = *context.cancel;
        if (value >= 0)
            reportProgress(context.progress, value);
    }, &context);
    reader->ReadFromBuffer({bytes, size_t(file.size())});
    reportProgress(progress, 0.55);
    const auto plates = readPlates(bytes, file.size());
    file.unmap(bytes);
    constexpr std::array scales{0.001, 1.0, 10.0, 25.4, 304.8, 1000.0};
    const std::array names{QStringLiteral("µm"), QStringLiteral("mm"), QStringLiteral("cm"),
                           QStringLiteral("in"), QStringLiteral("ft"), QStringLiteral("m")};
    const auto unit = std::size_t(model->GetUnit());
    QMatrix4x4 scale;
    scale.scale(scales.at(unit));
    scene.unit = QStringLiteral("mm");
    scene.fileUnit = names.at(unit);
    scene.millimetersPerUnit = scales.at(unit);

    std::unordered_map<std::uint64_t, std::uint32_t> colors;
    const auto rgb = [&](Lib3MF_uint32 resource, Lib3MF_uint32 property) {
        if (!resource)
            return fallbackColor;
        const auto key = (std::uint64_t(resource) << 32) | property;
        auto [at, added] = colors.try_emplace(key, fallbackColor);
        if (added) {
            using Type = Lib3MF::ePropertyType;
            const auto type = model->GetPropertyTypeByID(resource);
            Lib3MF::sColor color{};
            if (type == Type::Colors)
                color = model->GetColorGroupByID(resource)->GetColor(property);
            else if (type == Type::BaseMaterial)
                color = model->GetBaseMaterialGroupByID(resource)->GetDisplayColor(property);
            else
                return at->second;
            at->second = rgba(color.m_Red, color.m_Green, color.m_Blue);
        }
        return at->second;
    };
    std::unordered_map<Lib3MF_uint32, std::size_t> meshIds;
    const auto meshCount = std::max<Lib3MF_uint64>(1, model->GetMeshObjects()->Count());
    std::unordered_set<Lib3MF_uint32> stack;
    std::size_t visited = 0;
    struct TextureGroup {
        Lib3MF::PTexture2DGroup group;
        QImage image;
    };
    std::unordered_map<Lib3MF_uint32, TextureGroup> groups;
    auto parts = std::make_shared<std::vector<Part>>();
    const auto visit = [&](auto &&self, const Lib3MF::PObject &obj, const QMatrix4x4 &transform,
                           std::vector<Part> &tree, QString label) -> void {
        if (*cancel)
            return;
        // Shared subassemblies can expand exponentially even at modest depth.
        if (++visited > 1'000'000)
            throw std::runtime_error("Too many expanded 3MF objects");
        const auto id = obj->GetUniqueResourceID();
        if (label.isEmpty())
            label = QString::fromStdString(obj->GetName());
        if (label.isEmpty())
            label = QString::fromStdString(obj->GetPartNumber());
        Part part{label, scene.instances.size(), 0, {}};
        if (obj->IsComponentsObject()) {
            if (stack.size() >= 128 || !stack.insert(id).second)
                throw std::runtime_error("Invalid 3MF component hierarchy");
            const auto components = model->GetComponentsObjectByID(id);
            for (Lib3MF_uint32 i = 0, count = components->GetComponentCount(); i < count && !*cancel; ++i) {
                const auto component = components->GetComponent(i);
                self(self, component->GetObjectResource(), transform * matrix(component->GetTransform()),
                     part.children, {});
            }
            stack.erase(id);
            part.endInstance = scene.instances.size();
            if (part.firstInstance != part.endInstance)
                tree.push_back(std::move(part));
            return;
        }
        if (!obj->IsMeshObject())
            return;
        auto [at, added] = meshIds.try_emplace(id, scene.meshes.size());
        if (added) {
            const auto source = model->GetMeshObjectByID(id);
            auto &mesh = scene.meshes.emplace_back();
            std::vector<Lib3MF::sPosition> positions;
            std::vector<Lib3MF::sTriangle> triangles;
            std::vector<Lib3MF::sTriangleProperties> props;
            source->GetVertices(positions);
            source->GetTriangleIndices(triangles);
            source->GetAllTriangleProperties(props);
            Lib3MF_uint32 resource = 0, property = 0;
            const auto base = source->GetObjectLevelProperty(resource, property) ? rgb(resource, property) : fallbackColor;
            Cache cache;
            std::map<std::tuple<unsigned, unsigned, unsigned>, Index> textured;
            for (std::size_t i = 0; i < triangles.size() && !*cancel; ++i) {
                if (i % 1024 == 0)
                    reportProgress(progress, 0.55 + 0.4 * (meshIds.size() - 1 + double(i) / triangles.size())
                        / meshCount);
                const bool assigned = i < props.size() && props[i].m_ResourceID;
                const auto groupId = assigned ? props[i].m_ResourceID : resource;
                TextureGroup *texture = nullptr;
                if (groupId) {
                    auto [it, addedGroup] = groups.try_emplace(groupId);
                    if (addedGroup && model->GetPropertyTypeByID(groupId) == Lib3MF::ePropertyType::TexCoord) {
                        auto &entry = it->second;
                        try {
                            entry.group = model->GetTexture2DGroupByID(groupId);
                            const auto attachment = entry.group->GetTexture2D()->GetAttachment();
                            if (attachment->GetStreamSize() <= 128 * 1024 * 1024) {
                                std::vector<Lib3MF_uint8> data;
                                attachment->WriteToBuffer(data);
                                entry.image = textureBytes(data.data(), data.size());
                            }
                        } catch (const Lib3MF::ELib3MFException &) {
                            qWarning("Unavailable 3MF texture, using surface colour");
                        }
                    }
                    if (!it->second.image.isNull())
                        texture = &it->second;
                }
                std::array<Index, 3> ids;
                for (int j = 0; j < 3; ++j) {
                    const auto idx = triangles[i].m_Indices[j];
                    const auto &p = positions.at(idx).m_Coordinates;
                    if (texture) {
                        const auto uvId = assigned ? props[i].m_PropertyIDs[j] : property;
                        auto [it, fresh] = textured.try_emplace(std::tuple{idx, groupId, uvId}, 0);
                        if (fresh) {
                            const auto uv = texture->group->GetTex2Coord(uvId);
                            it->second = vertex(mesh, {p[0], p[1], p[2]});
                            mesh.uv.resize(mesh.vertices.size());
                            mesh.uv.back() = {float(uv.m_U), 1 - float(uv.m_V)};
                        }
                        ids[j] = it->second;
                        continue;
                    }
                    const auto color = assigned
                        ? rgb(props[i].m_ResourceID, props[i].m_PropertyIDs[j]) : base;
                    ids[j] = coloredVertex(mesh, cache, idx, {p[0],p[1],p[2]}, color);
                }
                triangle(mesh, ids[0], ids[1], ids[2]);
                if (texture)
                    textureRange(mesh, Index(mesh.triangles.size() - 3), texture->image);
            }
            if (!mesh.uv.empty())
                mesh.uv.resize(mesh.vertices.size());
        }
        scene.instances.push_back({at->second, transform});
        part.endInstance = scene.instances.size();
        tree.push_back(std::move(part));
    };
    const auto addItem = [&](const Lib3MF::PBuildItem &item, std::vector<Part> &tree) {
        visit(visit, item->GetObjectResource(),
              item->HasObjectTransform() ? scale * matrix(item->GetObjectTransform()) : scale,
              tree, QString::fromStdString(item->GetPartNumber()));
    };
    auto items = model->GetBuildItems();
    std::vector<std::vector<Lib3MF::PBuildItem>> grouped(plates.names.size());
    bool complete = !grouped.empty() && items->Count() == plates.assignments.size();
    if (complete) {
        std::unordered_map<unsigned, unsigned> occurrences;
        while (!*cancel && items->MoveNext()) {
            const auto item = items->GetCurrent();
            const auto id = item->GetObjectResource()->GetModelResourceID();
            const auto it = plates.assignments.find({id, occurrences[id]++});
            if (it == plates.assignments.end()) {
                complete = false;
                items = model->GetBuildItems();
                break;
            }
            grouped[it->second].push_back(item);
        }
    }
    if (complete) {
        for (std::size_t i = 0; i < grouped.size() && !*cancel; ++i) {
            Part plate{plates.names[i], scene.instances.size(), 0, {}};
            for (const auto &item : grouped[i])
                addItem(item, plate.children);
            plate.endInstance = scene.instances.size();
            if (!plate.children.empty())
                parts->push_back(std::move(plate));
        }
    } else {
        while (!*cancel && items->MoveNext())
            addItem(items->GetCurrent(), *parts);
    }
    if (!parts->empty() && (parts->size() > 1 || !parts->front().children.empty() || !parts->front().name.isEmpty()))
        scene.parts = parts;
}

// Common scanner output: tightly packed float XYZ and triangle indices.
// All other layouts (including colours, normals and polygons) stay with Assimp.
bool readBinaryPly(const QString &path, Scene &scene, const Cancel &cancel, const LoadProgress &progress)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const auto line = [&] {
        QByteArray value;
        do {
            value = file.readLine(1024).trimmed();
        } while (value.startsWith("comment ") || value.startsWith("obj_info "));
        return value;
    };
    const auto count = [&](QByteArray prefix) {
        const auto value = line();
        return value.startsWith(prefix) ? value.mid(prefix.size()).toUInt() : 0u;
    };
    if (line() != "ply" || line() != "format binary_little_endian 1.0")
        return false;
    const auto vertices = count("element vertex ");
    if (!vertices || line() != "property float x" || line() != "property float y" || line() != "property float z")
        return false;
    const auto faces = count("element face ");
    if (!faces || line() != "property list uchar int vertex_indices" || line() != "end_header")
        return false;
    if (file.size() - file.pos() != 12LL * vertices + 13LL * faces)
        return false;
    if (vertices > INT_MAX / sizeof(Vertex) || faces > INT_MAX / (6 * sizeof(Index)))
        throw std::runtime_error("Oversized PLY");
    const auto data = file.map(file.pos(), file.size() - file.pos());
    if (!data)
        return false;
    Mesh mesh;
    mesh.vertices.reserve(vertices);
    mesh.triangles.reserve(3 * faces);
    const auto scalar = [](const uchar *p) { return std::bit_cast<float>(qFromLittleEndian<quint32>(p)); };
    for (unsigned i = 0; i < vertices; ++i) {
        if (i % 8192 == 0) {
            if (*cancel)
                return true;
            reportProgress(progress, 0.35 * i / vertices);
        }
        const auto p = data + 12 * i;
        vertex(mesh, {scalar(p), scalar(p + 4), scalar(p + 8)});
    }
    std::vector<bool> used(vertices);
    for (unsigned i = 0; i < faces; ++i) {
        if (i % 8192 == 0) {
            if (*cancel)
                return true;
            reportProgress(progress, 0.35 + 0.65 * i / faces);
        }
        const auto p = data + 12 * vertices + 13 * i;
        if (*p != 3)
            return false;
        const auto a = qFromLittleEndian<Index>(p + 1), b = qFromLittleEndian<Index>(p + 5),
                   c = qFromLittleEndian<Index>(p + 9);
        triangle(mesh, a,b,c);
        used[a] = used[b] = used[c] = true;
    }
    if (std::ranges::find(used, false) != used.end())
        return false;
    scene.meshes.push_back(std::move(mesh));
    scene.instances.push_back({0, {}});
    return true;
}

class AssetProgress final : public Assimp::ProgressHandler {
public:
    explicit AssetProgress(Cancel cancel, LoadProgress progress)
        : cancel_(std::move(cancel)), progress_(std::move(progress)) {}
    bool Update(float value) override
    {
        if (value >= 0)
            reportProgress(progress_, value);
        return !*cancel_;
    }

private:
    Cancel cancel_;
    LoadProgress progress_;
};

class GltfIO final : public Assimp::IOSystem {
public:
    explicit GltfIO(QString entry) : entry_(std::move(entry)), directory_(entry_.left(entry_.lastIndexOf('/') + 1)) {}

    bool Exists(const char *path) const override { return files_.Exists(localPath(path).constData()); }
    char getOsSeparator() const override { return files_.getOsSeparator(); }
    Assimp::IOStream *Open(const char *path, const char *mode) override
    {
        return files_.Open(localPath(path).constData(), mode);
    }
    void Close(Assimp::IOStream *stream) override { files_.Close(stream); }

private:
    // Assimp passes relative buffer URIs through as paths. Decode only the URI
    // suffix, leaving the user's actual filename and directory spelling intact.
    QByteArray localPath(const char *path) const
    {
        const auto requested = QDir::fromNativeSeparators(QString::fromUtf8(path));
        if (requested != entry_ && requested.startsWith(directory_))
            return (directory_ + QUrl::fromPercentEncoding(requested.mid(directory_.size()).toUtf8())).toUtf8();
        return requested.toUtf8();
    }

    QString entry_, directory_;
    Assimp::DefaultIOSystem files_;
};

QMatrix4x4 matrix(const aiMatrix4x4 &m)
{
    return {m.a1, m.a2, m.a3, m.a4, m.b1, m.b2, m.b3, m.b4,
            m.c1, m.c2, m.c3, m.c4, m.d1, m.d2, m.d3, m.d4};
}

template<class T>
T metadata(const aiScene &asset, const char *name, T fallback)
{
    if (asset.mMetaData)
        asset.mMetaData->Get(name, fallback);
    return fallback;
}

// ASCII DXF header units are optional. Preserve unknown units for manual assignment.
void dxfUnits(const QString &path, Scene &scene)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return;
    while (!file.atEnd() && file.pos() < 1024 * 1024) {
        const auto code = file.readLine(1024).trimmed();
        const auto value = file.readLine(1024).trimmed();
        if (code == "0" && value == "ENDSEC")
            break;
        if (code != "9" || value != "$INSUNITS")
            continue;
        if (file.readLine(1024).trimmed() != "70")
            break;
        switch (file.readLine(1024).trimmed().toInt()) {
        case 1: scene.fileUnit = QStringLiteral("in"); break;
        case 2: scene.fileUnit = QStringLiteral("ft"); break;
        case 4: scene.fileUnit = QStringLiteral("mm"); break;
        case 5: scene.fileUnit = QStringLiteral("cm"); break;
        case 6: scene.fileUnit = QStringLiteral("m"); break;
        case 13: scene.fileUnit = QStringLiteral("µm"); break;
        default: return;
        }
        scene.unit = QStringLiteral("mm");
        scene.millimetersPerUnit = unitToMillimeters(scene.fileUnit);
        return;
    }
}

QMatrix4x4 assetTransform(const aiScene &asset, Scene &scene, ModelFormat format)
{
    if (format == ModelFormat::Ply || format == ModelFormat::Off)
        return {};
    if (format == ModelFormat::Dxf || format == ModelFormat::ThreeDs)
        return {1,0,0,0, 0,0,-1,0, 0,1,0,0, 0,0,0,1};
    scene.unit = QStringLiteral("mm");
    if (format == ModelFormat::Gltf) {
        scene.fileUnit = QStringLiteral("m");
        scene.millimetersPerUnit = 1000;
    }
    // glTF uses meters and Y-up. Assimp brings COLLADA into the same frame at its root node.
    if (format == ModelFormat::Gltf || format == ModelFormat::Collada)
        return {1000,0,0,0, 0,0,-1000,0, 0,1000,0,0, 0,0,0,1};

    // FBX describes its basis and gives the number of centimeters per file unit.
    const std::array axes{metadata(asset, "CoordAxis", 0), metadata(asset, "FrontAxis", 2),
                          metadata(asset, "UpAxis", 1)};
    const std::array signs{double(metadata(asset, "CoordAxisSign", 1)),
                           -double(metadata(asset, "FrontAxisSign", 1)),
                           double(metadata(asset, "UpAxisSign", 1))};
    const auto millimeters = 10.0 * metadata(asset, "UnitScaleFactor", 1.0f);
    if (!std::isfinite(millimeters) || millimeters <= 0 || !std::isfinite(float(millimeters))
        || float(millimeters) == 0
        || std::ranges::any_of(axes, [](int axis) { return axis < 0 || axis > 2; })
        || axes[0] == axes[1] || axes[1] == axes[2] || axes[0] == axes[2]
        || std::ranges::any_of(signs, [](double sign) { return std::abs(sign) != 1; }))
        throw std::runtime_error("Invalid FBX basis or length scale");
    QMatrix4x4 result;
    result.fill(0);
    for (int row = 0; row < 3; ++row)
        result(row, axes[row]) = float(signs[row] * millimeters);
    result(3, 3) = 1;

    constexpr std::array units{
        std::pair{0.001, "µm"}, std::pair{1.0, "mm"}, std::pair{10.0, "cm"},
        std::pair{25.4, "in"}, std::pair{304.8, "ft"}, std::pair{1000.0, "m"}
    };
    for (const auto &[scale, symbol] : units) {
        if (std::abs(millimeters - scale) <= scale * 1e-6) {
            scene.fileUnit = QString::fromUtf8(symbol);
            scene.millimetersPerUnit = scale;
            break;
        }
    }
    return result;
}

void readAsset(const QString &path, Scene &scene, const Cancel &cancel, ModelFormat format, const LoadProgress &progress)
{
    if (format == ModelFormat::Ply && readBinaryPly(path, scene, cancel, progress))
        return;
    const auto fullPath = QFileInfo(path).absoluteFilePath();
    Assimp::Importer importer;
    importer.SetProgressHandler(new AssetProgress(cancel, progressRange(progress, 0, 0.6)));
    if (format == ModelFormat::Fbx) {
        importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_IGNORE_UP_DIRECTION, true);
        importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_READ_ANIMATIONS, false);
        importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_READ_CAMERAS, false);
        importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_READ_LIGHTS, false);
        importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_READ_TEXTURES, true);
        importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_READ_WEIGHTS, false);
    } else if (format == ModelFormat::Gltf) {
        importer.SetIOHandler(new GltfIO(fullPath));
    } else if (format == ModelFormat::Collada) {
        importer.SetPropertyBool(AI_CONFIG_IMPORT_NO_SKELETON_MESHES, true);
    }
    constexpr unsigned processing = aiProcess_Triangulate | aiProcess_JoinIdenticalVertices
        | aiProcess_ValidateDataStructure;
    const auto *asset = importer.ReadFile(fullPath.toUtf8().constData(), format == ModelFormat::Ply ? 0u : processing);
    if (format == ModelFormat::Ply && asset && !*cancel) {
        // Assimp represents a PLY point cloud as a mesh without faces, which its validator rejects.
        if (asset->mNumMeshes == 1 && asset->mMeshes[0]->mNumVertices && !asset->mMeshes[0]->mNumFaces)
            return;
        asset = importer.ApplyPostProcessing(processing);
    }
    if (*cancel)
        return;
    if (!asset || !asset->mRootNode)
        throw std::runtime_error("Asset import failed");
    reportProgress(progress, 0.6);

    const bool linearColor = format == ModelFormat::Gltf;
    const auto assetVersion = metadata(*asset, AI_METADATA_SOURCE_FORMAT_VERSION, aiString{});
    const bool gltf2 = linearColor && assetVersion.C_Str()[0] == '2';
    const auto encode = [&](float value) {
        if (!linearColor || value <= 0)
            return channel(value);
        return channel(value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1 / 2.4f) - 0.055f);
    };
    const auto color = [&](const aiColor4D &base, const aiColor4D &tint) {
        return rgba(encode(base.r * tint.r), encode(base.g * tint.g), encode(base.b * tint.b));
    };

    std::map<QString, QImage> images;
    const auto baseTexture = [&](const aiMaterial *material) -> QImage {
        aiString name;
        if (!material || (material->GetTexture(aiTextureType_BASE_COLOR, 0, &name) != AI_SUCCESS
            && material->GetTexture(aiTextureType_DIFFUSE, 0, &name) != AI_SUCCESS))
            return {};
        const auto key = QString::fromUtf8(name.C_Str());
        auto [it, added] = images.try_emplace(key);
        if (added) {
            if (const auto *embedded = asset->GetEmbeddedTexture(name.C_Str())) {
                if (!embedded->mHeight)
                    it->second = textureBytes(embedded->pcData, embedded->mWidth);
                else if (embedded->mWidth <= 8192 && embedded->mHeight <= 8192
                         && embedded->mWidth * embedded->mHeight <= 32 * 1024 * 1024)
                    it->second = QImage(reinterpret_cast<const uchar *>(embedded->pcData),
                        embedded->mWidth, embedded->mHeight, QImage::Format_ARGB32).convertToFormat(QImage::Format_RGBA8888);
            } else {
                it->second = localTexture(path, QUrl::fromPercentEncoding(name.C_Str()));
            }
        }
        return it->second;
    };
    std::map<std::vector<unsigned>, std::size_t> meshIds;
    std::size_t processed = 0;
    const auto appendMesh = [&](Mesh &mesh, unsigned id) {
        const auto &source = *asset->mMeshes[id];
        if (source.mNumVertices > std::size_t(std::numeric_limits<int>::max()) / sizeof(Vertex))
            throw std::runtime_error("Oversized asset mesh");
        const auto baseIndex = Index(mesh.vertices.size());
        if (!baseIndex) {
            mesh.vertices.reserve(source.mNumVertices);
            mesh.triangles.reserve(std::size_t(source.mNumFaces) * 3);
        }
        aiColor4D base(1,1,1,1);
        const auto *material = source.mMaterialIndex < asset->mNumMaterials
            ? asset->mMaterials[source.mMaterialIndex] : nullptr;
        const bool hasColor = material && (material->Get(AI_MATKEY_BASE_COLOR, base) == AI_SUCCESS
            || material->Get(AI_MATKEY_COLOR_DIFFUSE, base) == AI_SUCCESS);
        auto uniform = hasColor ? color(base, {1,1,1,1}) : fallbackColor;
        if (hasColor) {
            // Assimp adds a material when the source has none. Keep its RGB for exports.
            const bool implicit = format == ModelFormat::Off
                || (gltf2 && source.mMaterialIndex == asset->mNumMaterials - 1)
                || (format == ModelFormat::Fbx && material->mNumProperties == 2
                    && material->GetName() == aiString(AI_DEFAULT_MATERIAL_NAME));
            aiColor3D ambient, specular;
            const auto white = aiColor3D(1,1,1);
            const bool implicitPly = format == ModelFormat::Ply && asset->mNumMaterials == 1
                && material->mNumProperties == 5 && base == aiColor4D(1,1,1,1)
                && material->Get(AI_MATKEY_COLOR_AMBIENT, ambient) == AI_SUCCESS && ambient == white
                && material->Get(AI_MATKEY_COLOR_SPECULAR, specular) == AI_SUCCESS && specular == white;
            if (implicit || implicitPly)
                uniform &= 0x00ffffff;
        }
        const auto image = source.HasTextureCoords(0) ? baseTexture(material) : QImage{};
        const auto first = Index(mesh.triangles.size());
        if (!image.isNull())
            mesh.uv.resize(baseIndex);
        const bool hasVertexColors = source.HasVertexColors(0);
        for (unsigned i = 0; i < source.mNumVertices && !*cancel; ++i) {
            const auto &p = source.mVertices[i];
            if (!image.isNull()) {
                const auto &uv = source.mTextureCoords[0][i];
                mesh.uv.emplace_back(uv.x, 1 - uv.y);
            }
            vertex(mesh, {p.x, p.y, p.z}, hasVertexColors ? color(base, source.mColors[0][i]) : uniform);
        }
        for (unsigned i = 0; i < source.mNumFaces && !*cancel; ++i) {
            const auto &face = source.mFaces[i];
            if (face.mNumIndices == 3)
                triangle(mesh, baseIndex + face.mIndices[0], baseIndex + face.mIndices[1], baseIndex + face.mIndices[2]);
        }
        textureRange(mesh, first, image);
        if (!mesh.uv.empty())
            mesh.uv.resize(mesh.vertices.size());
        reportProgress(progress, 0.6 + 0.4 * ++processed / std::max(1u, asset->mNumMeshes));
    };

    // Retain node transforms and mesh sharing instead of baking each occurrence into another mesh.
    auto parts = std::make_shared<std::vector<Part>>();
    const auto visit = [&](auto &&self, const aiNode *node, const QMatrix4x4 &parent,
                           std::vector<Part> &tree, unsigned depth) -> void {
        if (*cancel)
            return;
        if (depth > 128)
            throw std::runtime_error("Asset hierarchy too deep");
        Part part{QString::fromUtf8(node->mName.C_Str()), scene.instances.size(), 0, {}};
        const auto world = parent * matrix(node->mTransformation);
        if (!world.isAffine() || !std::all_of(world.constData(), world.constData() + 16,
                                               [](float v) { return std::isfinite(v); }))
            throw std::runtime_error("Invalid asset transform");
        // Assimp splits one geometry into material primitives. Reassemble
        // them within this node only, retaining the per-vertex colours.
        std::vector<std::vector<unsigned>> groups;
        std::map<std::string, std::size_t> geometries;
        for (unsigned i = 0; i < node->mNumMeshes && !*cancel; ++i) {
            const auto id = node->mMeshes[i];
            const auto &source = *asset->mMeshes[id];
            if (!(source.mPrimitiveTypes & aiPrimitiveType_TRIANGLE))
                continue;
            if (format == ModelFormat::Gltf || (format == ModelFormat::Collada && source.mName.length)) {
                const auto [it, added] = geometries.try_emplace(
                    format == ModelFormat::Gltf ? "" : source.mName.C_Str(), groups.size());
                if (added)
                    groups.emplace_back();
                groups[it->second].push_back(id);
            } else {
                groups.push_back({id});
            }
        }
        for (const auto &group : groups) {
            const auto [it, added] = meshIds.try_emplace(group, scene.meshes.size());
            if (added) {
                auto &mesh = scene.meshes.emplace_back();
                for (auto id : group)
                    appendMesh(mesh, id);
            }
            if (!scene.meshes[it->second].triangles.empty()) {
                const auto first = scene.instances.size();
                scene.instances.push_back({it->second, world});
                if (groups.size() > 1 || node->mNumChildren)
                    part.children.push_back({QString::fromUtf8(asset->mMeshes[group.front()]->mName.C_Str()),
                                             first, first + 1, {}});
            }
        }
        for (unsigned i = 0; i < node->mNumChildren && !*cancel; ++i)
            self(self, node->mChildren[i], world, part.children, depth + 1);
        part.endInstance = scene.instances.size();
        if (part.firstInstance != part.endInstance)
            tree.push_back(std::move(part));
    };
    auto basis = assetTransform(*asset, scene, format);
    if (format == ModelFormat::Dxf) {
        dxfUnits(path, scene);
        basis.scale(float(scene.millimetersPerUnit));
    }
    visit(visit, asset->mRootNode, basis, *parts, 0);
    if (scene.instances.size() > 1)
        scene.parts = parts;
}

std::uint32_t cadColor(const occ::handle<XCAFDoc_ColorTool> &colors, const TDF_Label &label,
                     std::uint32_t fallback)
{
    Quantity_Color color;
    if (!label.IsNull() && (colors->GetColor(label, XCAFDoc_ColorSurf, color)
                         || colors->GetColor(label, XCAFDoc_ColorGen, color))) {
        double red, green, blue;
        color.Values(red, green, blue, Quantity_TOC_sRGB);
        return rgba(channel(red), channel(green), channel(blue));
    }
    return fallback;
}

struct CadPart {
    TopoDS_Shape shape;
    TDF_Label label;
    std::uint32_t color;
};

struct CadUnits {
    QString symbol;
    double millimetersPerUnit = 1;
};

QString cadmpegExecutable()
{
    const auto configured = qEnvironmentVariable("APIUM_CADMPEG_EXECUTABLE");
    if (!configured.isEmpty())
        return QStandardPaths::findExecutable(QFileInfo(configured).absoluteFilePath());
    const auto name = QStringLiteral("cadmpeg");
    const auto bundled = QStandardPaths::findExecutable(name, {QCoreApplication::applicationDirPath()});
    if (!bundled.isEmpty())
        return bundled;
    const auto onPath = QStandardPaths::findExecutable(name);
    if (!onPath.isEmpty())
        return onPath;

    // Desktop launchers may start with a smaller PATH than the user's shell.
    const auto home = QDir::home();
    QStringList locations{home.filePath(QStringLiteral(".cargo/bin")), home.filePath(QStringLiteral(".local/bin"))};
#ifdef Q_OS_MACOS
    locations << QStringLiteral("/opt/homebrew/bin") << QStringLiteral("/usr/local/bin");
#endif
    return QStandardPaths::findExecutable(name, locations);
}

// cadmpeg 0.6.12 omits the uniform scale of text ACIS body transforms in STEP output.
// For a single body with no translated origin, a global length correction is equivalent.
double textAcisScale(const QString &path, int bodies, const Cancel &cancel)
{
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly))
        return 0;
    const QRegularExpression entity(QStringLiteral(R"(^\s*(?:-?(\d+)\s+)?(body|transform)\s+)"));
    double scale = 1;
    QByteArray bodyTransform, scaledTransform;
    while (!source.atEnd() && !*cancel) {
        auto record = source.readLine(4096);
        const auto match = entity.match(QString::fromLatin1(record));
        if (!match.hasMatch())
            continue;
        while (!record.contains('#') && !source.atEnd() && record.size() < 4096)
            record += source.readLine(4096);
        const auto terminator = record.indexOf('#');
        if (terminator < 0)
            return 0;
        const auto fields = record.first(terminator).simplified().split(' ');
        if (match.capturedView(2) == u"body") {
            bodyTransform = fields.back();
            continue;
        }
        if (fields.size() < 17 || !fields[fields.size() - 3].endsWith("rotate")
            || !fields[fields.size() - 2].endsWith("reflect") || !fields.back().endsWith("shear"))
            return 0;
        bool ok = false;
        const auto factor = fields[fields.size() - 4].toDouble(&ok);
        if (!ok || !std::isfinite(factor) || factor <= 0 || !std::isfinite(1 / factor))
            return 0;
        if (factor == 1)
            continue;
        if (bodies != 1 || scale != 1 || match.capturedLength(1) == 0)
            return 0;
        for (qsizetype i = fields.size() - 7; i < fields.size() - 4; ++i) {
            if (fields[i].toDouble(&ok) != 0 || !ok)
                return 0;
        }
        scale = factor;
        scaledTransform = '$' + match.captured(1).toLatin1();
    }
    return scale == 1 || bodyTransform == scaledTransform ? scale : 0;
}

Error convertToStep(const QString &path, const QString &output, const Cancel &cancel, double &scale)
{
    const auto executable = cadmpegExecutable();
    if (executable.isEmpty())
        return Error::ConverterUnavailable;

    QByteArray diagnostic;
    const auto reportPath = output + QStringLiteral(".json");
    QProcess converter;
    converter.setWorkingDirectory(QFileInfo(output).absolutePath());
    converter.setProcessChannelMode(QProcess::MergedChannels);
    QObject::connect(&converter, &QProcess::readyRead, &converter, [&] {
        diagnostic.append(converter.readAll());
        diagnostic = diagnostic.last(std::min<qsizetype>(diagnostic.size(), 4096));
    });
    converter.start(executable, {QStringLiteral("convert"), QFileInfo(path).absoluteFilePath(),
                                QStringLiteral("-o"), output, QStringLiteral("--report"), reportPath}, QIODevice::ReadOnly);
    if (!converter.waitForStarted(3000)) {
        qWarning().noquote() << "Could not start cadmpeg:" << converter.errorString();
        return Error::ConverterUnavailable;
    }
    QElapsedTimer conversion;
    conversion.start();
    while (converter.state() != QProcess::NotRunning) {
        if (*cancel || conversion.hasExpired(300'000)) {
            converter.kill();
            converter.waitForFinished(3000);
            return *cancel ? Error::None : Error::ConversionFailed;
        }
        converter.waitForFinished(50);
    }
    if (converter.exitStatus() != QProcess::NormalExit || converter.exitCode() != 0 || QFileInfo(output).size() <= 0) {
        qWarning().noquote() << "cadmpeg conversion failed:" << QString::fromUtf8(diagnostic).trimmed();
        return Error::ConversionFailed;
    }

    QFile reportFile(reportPath);
    if (!reportFile.open(QIODevice::ReadOnly))
        return Error::ConversionFailed;
    const auto report = QJsonDocument::fromJson(reportFile.readAll()).object();
    const auto decode = report.value(QStringLiteral("decode_report")).toObject();
    const auto transfer = decode.value(QStringLiteral("transfer")).toObject();
    if (!transfer.value(QStringLiteral("geometry_transferred")).toBool())
        return Error::ConversionFailed;
    for (const auto &stage : {decode, report.value(QStringLiteral("export")).toObject()}) {
        for (const auto &entry : stage.value(QStringLiteral("losses")).toArray()) {
            const auto loss = entry.toObject();
            const auto code = loss.value(QStringLiteral("code")).toObject();
            const auto kind = code.value(QStringLiteral("kind")).toString();
            const auto severity = loss.value(QStringLiteral("severity")).toString();
            // ACIS base extensions can be unprojected even when the shared geometry was transferred.
            const bool unprojectedAcisExtensions = severity == QStringLiteral("warning")
                && code.value(QStringLiteral("namespace")).toString() == QStringLiteral("sat")
                && code.value(QStringLiteral("code")).toString() == QStringLiteral("source.record-extensions-unprojected");
            if (severity == QStringLiteral("error") || severity == QStringLiteral("blocking")
                || kind == QStringLiteral("topology_not_transferred")
                || (kind == QStringLiteral("geometry_not_transferred") && !unprojectedAcisExtensions)
                || kind == QStringLiteral("curveless_edge_omitted")) {
                qWarning().noquote() << "cadmpeg discarded CAD geometry:" << loss.value(QStringLiteral("message")).toString();
                return Error::ConversionFailed;
            }
        }
    }

    const auto generator = report.value(QStringLiteral("generator")).toString();
    const auto dialect = decode.value(QStringLiteral("identity")).toObject().value(QStringLiteral("dialects"))
        .toObject().value(QStringLiteral("primary")).toObject().value(QStringLiteral("dialect")).toString();
    if ((generator == QStringLiteral("cadmpeg 0.6.12") || generator.startsWith(QStringLiteral("cadmpeg 0.6.12+")))
        && dialect == QStringLiteral("sat:text")) {
        const auto counts = report.value(QStringLiteral("check_report")).toObject().value(QStringLiteral("entity_counts")).toObject();
        scale = textAcisScale(path, counts.value(QStringLiteral("bodies")).toInt(), cancel);
        if (!scale) {
            qWarning() << "cadmpeg could not preserve the ACIS body scale";
            return Error::ConversionFailed;
        }
    }
    return Error::None;
}

CadUnits stepUnits(STEPCAFControl_Reader &reader)
{
    NCollection_Sequence<TCollection_AsciiString> lengths, angles, solidAngles;
    reader.ChangeReader().FileUnits(lengths, angles, solidAngles);
    if (lengths.Length() != 1)
        return {};
    const auto name = QString::fromLatin1(lengths.First().ToCString()).trimmed().toLower();
    if (name == QStringLiteral("inch") || name == QStringLiteral("in"))
        return {QStringLiteral("in"), 25.4};
    if (name == QStringLiteral("foot") || name == QStringLiteral("feet"))
        return {QStringLiteral("ft"), 304.8};
    if (name == QStringLiteral("micrometre") || name == QStringLiteral("micrometer"))
        return {QStringLiteral("µm"), 0.001};
    if (name == QStringLiteral("millimetre") || name == QStringLiteral("millimeter"))
        return {QStringLiteral("mm"), 1};
    if (name == QStringLiteral("centimetre") || name == QStringLiteral("centimeter"))
        return {QStringLiteral("cm"), 10};
    if (name == QStringLiteral("metre") || name == QStringLiteral("meter"))
        return {QStringLiteral("m"), 1000};
    return {};
}

CadUnits readCad(ModelFormat format, const QString &path, const Cancel &cancel,
                 const occ::handle<TDocStd_Document> &document, double scale, const LoadProgress &callback)
{
    occ::handle<ImportProgress> progress = new ImportProgress(cancel, progressRange(callback, 0.35, 1));
    XCAFDoc_DocumentTool::SetLengthUnit(document, 1 / scale, UnitsMethods_LengthUnit_Millimeter);
    if (format == ModelFormat::Iges) {
        // The IGES translator uses shared state, including during transfer.
        static std::mutex igesMutex;
        const std::lock_guard lock(igesMutex);
        if (*cancel)
            return {};
        IGESCAFControl_Reader reader;
        if (reader.ReadFile(QFileInfo(path).absoluteFilePath().toUtf8().constData()) != IFSelect_RetDone
            || *cancel || !reader.Transfer(document, progress->Start()))
            throw std::runtime_error("IGES transfer failed");
        const auto &section = reader.IGESModel()->GlobalSection();
        constexpr std::array<const char *, 12> symbols{
            "", "in", "mm", "", "ft", "mi", "m", "km", "mil", "µm", "cm", "µin"
        };
        const auto flag = section.UnitFlag();
        if (flag > 0 && std::size_t(flag) < symbols.size())
            return {QString::fromUtf8(symbols[flag]), section.UnitValue()};
        return {};
    }

    ProgressFile buffer(path, progressRange(callback, 0, 0.35));
    std::istream stream(&buffer);
    if (!buffer.is_open())
        throw std::runtime_error("Cannot open CAD stream");
    if (format == ModelFormat::Step) {
        STEPCAFControl_Reader reader;
        if (reader.ReadStream(path.toUtf8().constData(), stream) != IFSelect_RetDone
            || *cancel || !reader.Transfer(document, progress->Start()))
            throw std::runtime_error("STEP transfer failed");
        if (scale != 1)
            XCAFDoc_DocumentTool::SetLengthUnit(document, 1, UnitsMethods_LengthUnit_Millimeter);
        return stepUnits(reader);
    }

    std::array<char, 128> prefix;
    stream.read(prefix.data(), prefix.size());
    const std::string_view header(prefix.data(), std::size_t(stream.gcount()));
    stream.clear();
    stream.seekg(0);
    TopoDS_Shape shape;
    if (header.find("Open CASCADE Topology V") != std::string_view::npos)
        BinTools::Read(shape, stream, progress->Start());
    else if (header.find("CASCADE Topology V") != std::string_view::npos)
        BRepTools::Read(shape, stream, BRep_Builder{}, progress->Start());
    if (*cancel)
        return {};
    if (shape.IsNull() || !stream)
        throw std::runtime_error("BREP read failed");
    XCAFDoc_DocumentTool::ShapeTool(document->Main())->AddShape(shape, false);
    return {};
}

// Never extract archive paths. Select one STEP payload and stream it to a
// private, fixed destination so the existing CAD loader can handle it.
void unpackStep(const QString &path, const QString &target, const Cancel &cancel)
{
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly) || input.size() <= 0)
        throw std::runtime_error("Invalid STEP archive");
    auto *bytes = input.map(0, input.size());
    auto zip = openArchive(bytes, input.size());
    if (!zip)
        throw std::runtime_error("Invalid ZIP");
    zip_int64_t member = -1;
    const auto count = zip_get_num_entries(zip.get(), 0);
    for (zip_int64_t i = 0; i < count && !*cancel; ++i) {
        const auto name = QString::fromUtf8(zip_get_name(zip.get(), i, 0));
        if (formatOf(name) != ModelFormat::Step)
            continue;
        if (member >= 0)
            throw std::runtime_error("Ambiguous STEP archive");
        member = i;
    }
    if (*cancel)
        return;
    zip_stat_t info{};
    constexpr zip_uint64_t maxSize = 2ULL * 1024 * 1024 * 1024;
    if (member < 0 || zip_stat_index(zip.get(), member, 0, &info) || !info.size || info.size > maxSize)
        throw std::runtime_error("Missing or oversized STEP payload");
    std::unique_ptr<zip_file_t, decltype(&zip_fclose)> entry(zip_fopen_index(zip.get(), member, 0), zip_fclose);
    QFile output(target);
    if (!entry || !output.open(QIODevice::WriteOnly))
        throw std::runtime_error("Cannot extract STEP file");
    QByteArray block(256 * 1024, Qt::Uninitialized);
    while (!*cancel) {
        const auto n = zip_fread(entry.get(), block.data(), block.size());
        if (n < 0 || zip_uint64_t(output.pos() + n) > info.size || output.write(block.constData(), n) != n)
            throw std::runtime_error("STEP archive read failed");
        if (!n)
            break;
    }
    if (!*cancel && (zip_uint64_t(output.pos()) != info.size || !output.flush()))
        throw std::runtime_error("Incomplete STEP archive");
}

struct CadAssembly {
    std::vector<CadPart> parts;
    CadUnits units;
    std::vector<Instance> instances;
    std::shared_ptr<std::vector<Part>> tree = std::make_shared<std::vector<Part>>();
    std::shared_ptr<CadGeometry> geometry = std::make_shared<CadGeometry>();
};

QString partName(const TDF_Label &label)
{
    occ::handle<TDataStd_Name> name;
    if (!label.FindAttribute(TDataStd_Name::GetID(), name))
        return {};
    const auto &value = name->Get();
    QByteArray utf8(value.LengthOfCString() + 1, '\0');
    auto *data = utf8.data();
    return QString::fromUtf8(data, value.ToUTF8CString(data));
}

CadAssembly cadAssembly(const occ::handle<XCAFDoc_ShapeTool> &shapes,
                        const occ::handle<XCAFDoc_ColorTool> &colors, const Cancel &cancel)
{
    CadAssembly assembly;
    BRep_Builder builder;
    builder.MakeCompound(assembly.geometry->shape);
    NCollection_Sequence<TDF_Label> roots;
    shapes->GetFreeShapes(roots);
    std::map<std::pair<std::string, std::uint32_t>, std::size_t> ids;
    const auto add = [&](const TopoDS_Shape &shape, const TDF_Label &label, const std::string &key,
                         const TopLoc_Location &location, std::uint32_t color) {
        auto [at, inserted] = ids.try_emplace(std::pair(key, color), assembly.parts.size());
        if (inserted) {
            assembly.parts.push_back({shape, label, color});
            auto &faces = assembly.geometry->faces.emplace_back();
            for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next())
                faces.push_back(TopoDS::Face(ex.Current()));
        }
        assembly.instances.push_back({at->second, matrix(location.Transformation())});
        const auto occurrence = shape.Moved(location);
        assembly.geometry->occurrences.push_back(occurrence);
        assembly.geometry->transforms.push_back(location);
        builder.Add(assembly.geometry->shape, occurrence);
    };
    const auto visit = [&](auto &&self, const TDF_Label &entry, const TopLoc_Location &parent,
                           std::uint32_t inherited, std::vector<Part> &tree) -> void {
        if (*cancel)
            return;
        TDF_Label label = entry;
        if (shapes->IsReference(entry) && !shapes->GetReferredShape(entry, label))
            return;
        auto name = partName(entry);
        if (name.isEmpty() || (entry != label && name.startsWith(QStringLiteral("=>["))))
            name = partName(label);
        Part node{std::move(name), assembly.instances.size(), 0, {}};
        const auto location = parent * shapes->GetLocation(entry);
        const auto color = cadColor(colors, entry, cadColor(colors, label, inherited));
        if (shapes->IsAssembly(label)) {
            NCollection_Sequence<TDF_Label> components;
            shapes->GetComponents(label, components);
            for (const auto &component : components)
                self(self, component, location, color, node.children);
        } else {
            auto shape = shapes->GetShape(label);
            if (shape.IsNull())
                return;
            shape.Location(TopLoc_Location());
            TCollection_AsciiString key;
            TDF_Tool::Entry(label, key);
            const auto body = [&](auto &&walk, const TopoDS_Shape &current, const std::string &id,
                                  Part &part) -> void {
                if (*cancel)
                    return;
                std::vector<TopoDS_Shape> bodies;
                if (current.ShapeType() == TopAbs_COMPOUND || current.ShapeType() == TopAbs_COMPSOLID)
                    for (TopoDS_Iterator it(current); it.More(); it.Next())
                        bodies.push_back(it.Value());
                const bool separate = bodies.size() > 1 && std::ranges::all_of(bodies, [](const auto &child) {
                    const auto type = child.ShapeType();
                    return type == TopAbs_SOLID || type == TopAbs_SHELL
                        || type == TopAbs_COMPOUND || type == TopAbs_COMPSOLID;
                });
                if (!separate) {
                    add(current, label, id, location, color);
                    return;
                }
                for (std::size_t i = 0; i < bodies.size(); ++i) {
                    TDF_Label sublabel;
                    shapes->FindSubShape(label, bodies[i], sublabel);
                    Part child{sublabel.IsNull() ? QString{} : partName(sublabel), assembly.instances.size(), 0, {}};
                    walk(walk, bodies[i], id + "/" + std::to_string(i), child);
                    child.endInstance = assembly.instances.size();
                    if (child.firstInstance != child.endInstance)
                        part.children.push_back(std::move(child));
                }
            };
            body(body, shape, key.ToCString(), node);
        }
        node.endInstance = assembly.instances.size();
        if (node.firstInstance != node.endInstance)
            tree.push_back(std::move(node));
    };
    for (const auto &root : roots)
        visit(visit, root, {}, fallbackColor, *assembly.tree);
    return assembly;
}

template<class Geometry>
TopoDS_Shape visibleShape(const Geometry &cad, const InstanceMask *visibility, const Cancel &cancel = {})
{
    if (!visibility || (visibility->size() == cad.occurrences.size()
        && std::ranges::all_of(*visibility, [](auto shown) { return shown != 0; })))
        return cad.shape;
    TopoDS_Compound shape;
    BRep_Builder builder;
    builder.MakeCompound(shape);
    for (std::size_t i = 0; i < cad.occurrences.size() && (!cancel || !*cancel); ++i)
        if (visibleInstance(visibility, i))
            builder.Add(shape, cad.occurrences[i]);
    return shape;
}

std::shared_ptr<CadStatisticsGeometry> statisticsGeometry(CadGeometry &cad, const Cancel &cancel)
{
    const std::lock_guard guard(cad.statisticsMutex);
    if (cancel && *cancel)
        return {};
    if (!cad.statistics) {
        // Statistics must not hold up tessellation or mutate its triangulations.
        // Create this snapshot after publishing the first preview, off the UI thread.
        const std::lock_guard geometryGuard(cad.mutex);
        BRepBuilderAPI_Copy copy(cad.shape, true, true);
        auto geometry = std::make_shared<CadStatisticsGeometry>();
        geometry->shape = TopoDS::Compound(copy.Shape());
        geometry->occurrences.reserve(cad.occurrences.size());
        for (const auto &occurrence : cad.occurrences) {
            if (cancel && *cancel)
                return {};
            geometry->occurrences.push_back(copy.ModifiedShape(occurrence));
        }
        cad.statistics = std::move(geometry);
    }
    return cad.statistics;
}

Bnd_Box exactBounds(const TopoDS_Shape &shape, const Cancel &cancel)
{
    // The tight bounds of trimmed spline faces are expensive. Each face can be
    // bounded independently; retain analytic precision while sharing the work.
    std::vector<TopoDS_Shape> elements;
    for (TopExp_Explorer it(shape, TopAbs_FACE); it.More() && (!cancel || !*cancel); it.Next())
        elements.push_back(it.Current());
    for (TopExp_Explorer it(shape, TopAbs_EDGE, TopAbs_FACE); it.More() && (!cancel || !*cancel); it.Next())
        elements.push_back(it.Current());
    for (TopExp_Explorer it(shape, TopAbs_VERTEX, TopAbs_EDGE); it.More() && (!cancel || !*cancel); it.Next())
        elements.push_back(it.Current());
    Bnd_Box box;
    const int threads = elements.size() < 32 ? 1 : std::clamp(QThread::idealThreadCount() / 4, 1, 4);
    std::atomic_size_t next = 0;
    std::mutex mutex;
    std::exception_ptr failure;
    const auto work = [&] {
        try {
            Bnd_Box local;
            for (auto i = next.fetch_add(1); i < elements.size() && (!cancel || !*cancel); i = next.fetch_add(1))
                BRepBndLib::AddOptimal(elements[i], local, false, false);
            const std::lock_guard guard(mutex);
            box.Add(local);
        } catch (...) {
            const std::lock_guard guard(mutex);
            failure = std::current_exception();
        }
    };
    if (threads == 1) {
        work();
    } else {
        QThreadPool pool;
        pool.setMaxThreadCount(threads);
        pool.setThreadPriority(QThread::LowPriority);
        for (int i = 0; i < threads; ++i)
            pool.start(work);
        pool.waitForDone();
    }
    if (failure)
        std::rethrow_exception(failure);
    return box;
}

std::shared_ptr<Scene> tessellate(const CadAssembly &assembly,
                                 const occ::handle<XCAFDoc_ShapeTool> &shapes,
                                 const occ::handle<XCAFDoc_ColorTool> &colors,
                                 double importMs, bool preview, const Cancel &cancel, const LoadProgress &callback = {})
{
    Clock timer;
    timer.start();
    auto scene = std::make_shared<Scene>();
    scene->cad = assembly.geometry;
    scene->instances = assembly.instances;
    scene->parts = assembly.tree;
    scene->isCad = true;
    scene->quality = preview ? Scene::Quality::Preview : Scene::Quality::Final;
    scene->unit = QStringLiteral("mm");
    scene->fileUnit = assembly.units.symbol;
    scene->millimetersPerUnit = assembly.units.millimetersPerUnit;
    scene->importMs = importMs;
    {
        const std::lock_guard guard(assembly.geometry->mutex);
        for (std::size_t i = 0; i < assembly.parts.size(); ++i) {
            const auto &part = assembly.parts[i];
            const auto &faces = assembly.geometry->faces[i];
            if (*cancel)
                return {};
            auto &mesh = scene->meshes.emplace_back();
            Bnd_Box bounds;
            BRepBndLib::Add(part.shape, bounds, false);
            const double size = bounds.IsVoid() ? 1.0 : std::sqrt(bounds.SquareExtent());
            IMeshTools_Parameters parameters;
            parameters.Deflection = std::max(size * (preview ? 0.006 : 0.0002), 1e-6);
            parameters.Angle = preview ? 0.5 : 0.10;
            parameters.InParallel = true;
            const double first = double(i) / assembly.parts.size();
            const double last = double(i + 1) / assembly.parts.size();
            occ::handle<ImportProgress> progress = new ImportProgress(cancel,
                progressRange(callback, first, first + (last - first) * 0.8));
            BRepMesh_IncrementalMesh mesher(part.shape, parameters, progress->Start());
            if (!mesher.IsDone())
                scene->quality = Scene::Quality::Incomplete;
            mesh.planes.resize(faces.size());
            for (std::size_t id = 0; id < faces.size() && !*cancel; ++id) {
                if (id % 64 == 0)
                    reportProgress(callback, first + (last - first) * (0.8 + 0.2 * double(id) / faces.size()));
                const auto &face = faces[id];
                TopLoc_Location location;
                const auto poly = BRep_Tool::Triangulation(face, location);
                if (poly.IsNull() || !poly->NbTriangles()) {
                    scene->quality = Scene::Quality::Incomplete;
                    continue;
                }
                TDF_Label label;
                shapes->FindSubShape(part.label, face, label);
                const auto color = cadColor(colors, label, part.color);
                const BRepAdaptor_Surface surface(face);
                if (surface.GetType() == GeomAbs_Plane) {
                    const auto p = surface.Plane();
                    const auto n = p.Axis().Direction();
                    mesh.planes[id] = Plane{point(p.Location()), {float(n.X()),float(n.Y()),float(n.Z())}};
                }
                appendPoly(mesh, *poly, location.Transformation(), face.Orientation() == TopAbs_REVERSED, color, Index(id));
            }
            reportProgress(callback, last);
        }
    }
    finalize(*scene);
    scene->tessellationMs = milliseconds(timer);
    return scene;
}
}

bool supportsModel(const QString &path)
{
    return formatOf(path) != ModelFormat::Unsupported;
}

QString modelFilePatterns()
{
    QString patterns;
    for (const auto &format : formats) {
        if (!patterns.isEmpty())
            patterns += QLatin1Char(' ');
        patterns += QStringLiteral("*.") + format.first;
    }
    return patterns;
}

void loadModel(const QString &path, const Cancel &cancel, const LoadCallback &publish, bool previewCad,
               const LoadProgress &progress)
{
    if (*cancel)
        return;
    std::mutex progressMutex;
    double previousProgress = -1;
    const LoadProgress report = progress ? LoadProgress{[&](double value) {
        if (*cancel || !std::isfinite(value))
            return;
        const std::lock_guard guard(progressMutex);
        value = std::clamp(value, 0.0, 1.0);
        if (value > previousProgress) {
            previousProgress = value;
            progress(value);
        }
    }} : LoadProgress{};
    reportProgress(report, 0);
    Clock timer;
    timer.start();
    const auto format = formatOf(path);
    QFile probe(path);
    if (!probe.open(QIODevice::ReadOnly)) {
        publish({{}, Error::Unreadable});
        return;
    }
    probe.close();
    reportProgress(report, 0.02);
    try {
        if (format == ModelFormat::Step || format == ModelFormat::Iges || format == ModelFormat::Brep
            || format == ModelFormat::Cadmpeg || format == ModelFormat::StepZip) {
            occ::handle<TDocStd_Document> doc = new TDocStd_Document(TCollection_ExtendedString("BinXCAF"));
            CadUnits units;
            if (format == ModelFormat::StepZip) {
                QTemporaryDir workspace;
                if (!workspace.isValid())
                    throw std::runtime_error("No temporary directory");
                const auto output = workspace.filePath(QStringLiteral("payload.step"));
                unpackStep(path, output, cancel);
                if (*cancel)
                    return;
                units = readCad(ModelFormat::Step, output, cancel, doc, 1, progressRange(report, 0.1, 0.55));
            } else if (format == ModelFormat::Cadmpeg) {
                QTemporaryDir workspace;
                if (!workspace.isValid()) {
                    publish({{}, Error::ConversionFailed});
                    return;
                }
                const auto output = workspace.filePath(QStringLiteral("converted.step"));
                double scale = 1;
                const auto error = convertToStep(path, output, cancel, scale);
                if (*cancel)
                    return;
                if (error != Error::None) {
                    publish({{}, error});
                    return;
                }
                reportProgress(report, 0.2);
                units = readCad(ModelFormat::Step, output, cancel, doc, scale, progressRange(report, 0.2, 0.55));
            } else {
                units = readCad(format, path, cancel, doc, 1, progressRange(report, 0.02, 0.55));
            }
            if (*cancel)
                return;
            const auto shapes = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
            const auto colors = XCAFDoc_DocumentTool::ColorTool(doc->Main());
            reportProgress(report, 0.55);
            auto assembly = cadAssembly(shapes, colors, cancel);
            reportProgress(report, 0.65);
            assembly.geometry->document = doc;
            assembly.units = std::move(units);
            const double importMs = milliseconds(timer);
            const auto initial = tessellate(assembly, shapes, colors, importMs, previewCad, cancel,
                progressRange(report, 0.65, 0.97));
            if (!*cancel && initial && initial->triangles) {
                reportProgress(report, 1);
                publish({initial, Error::None, previewCad});
                if (previewCad) {
                    try {
                        if (*cancel)
                            return;
                        if (!statisticsGeometry(*assembly.geometry, cancel))
                            return;
                        const auto fine = tessellate(assembly, shapes, colors, importMs, false, cancel);
                        if (!*cancel)
                            publish({fine && fine->triangles ? fine : initial});
                    } catch (...) {
                        if (!*cancel)
                            publish({initial});
                    }
                }
            } else if (!*cancel) {
                publish({{}, Error::Empty});
            }
            return;
        }
        auto scene = std::make_shared<Scene>();
        const bool isAsset = format == ModelFormat::Fbx || format == ModelFormat::Gltf
            || format == ModelFormat::Ply || format == ModelFormat::Off || format == ModelFormat::Collada
            || format == ModelFormat::Dxf || format == ModelFormat::ThreeDs;
        if (format == ModelFormat::Obj)
            readObj(path, *scene, cancel, progressRange(report, 0.02, 0.92));
        else if (format == ModelFormat::Stl) {
            ProgressFile buffer(path, progressRange(report, 0.02, 0.65));
            std::istream stream(&buffer);
            occ::handle<ImportProgress> indicator = new ImportProgress(cancel, progressRange(report, 0.02, 0.65));
            const auto poly = RWStl::ReadStream(stream, std::numbers::pi / 2, indicator->Start());
            if (poly.IsNull())
                throw std::runtime_error("STL reader failed");
            reportProgress(report, 0.65);
            appendPoly(scene->meshes.emplace_back(), *poly, {}, false, fallbackColor);
            reportProgress(report, 0.92);
            scene->instances.push_back({0, {}});
        } else if (format == ModelFormat::ThreeMf)
            read3mf(path, *scene, cancel, progressRange(report, 0.02, 0.92));
        else if (isAsset)
            readAsset(path, *scene, cancel, format, progressRange(report, 0.02, 0.92));
        else {
            publish({{}, Error::Unsupported});
            return;
        }
        if (*cancel)
            return;
        reportProgress(report, 0.94);
        finalize(*scene);
        if (isAsset && scene->bounds.valid && !std::isfinite(scene->bounds.radius()))
            throw std::runtime_error("Invalid asset bounds");
        scene->importMs = milliseconds(timer);
        if (scene->triangles)
            reportProgress(report, 1);
        publish(scene->triangles ? LoadResult{scene} : LoadResult{{}, Error::Empty});
    } catch (...) {
        if (!*cancel)
            publish({{}, Error::Invalid});
    }
}

bool writeCadStep(const Scene &scene, std::ostream &stream)
{
    if (!scene.cad || scene.cad->document.IsNull())
        return false;
    const std::lock_guard guard(scene.cad->mutex);
    STEPCAFControl_Writer writer;
    const DESTEP_Parameters parameters;
    return writer.Transfer(scene.cad->document, parameters)
        && writer.WriteStream(stream) == IFSelect_RetDone && stream.good();
}

Statistics statistics(const Scene &scene, const InstanceMask *visibility, const Cancel &cancel)
{
    if (!scene.cad)
        return meshStatistics(scene, visibility, cancel);
    try {
        if (cancel && *cancel)
            return {};
        const auto geometry = statisticsGeometry(*scene.cad, cancel);
        if (!geometry)
            return {};
        const std::lock_guard guard(geometry->mutex);
        const bool all = !visibility || (visibility->size() == geometry->occurrences.size()
            && std::ranges::all_of(*visibility, [](auto shown) { return shown != 0; }));
        if (all && geometry->all)
            return *geometry->all;
        if (!all && geometry->last && geometry->last->first == *visibility)
            return geometry->last->second;
        if (cancel && *cancel)
            return {};
        const auto shape = visibleShape(*geometry, visibility, cancel);
        double area = 0, volume = 0;
        CadStatistics counts;
        // All three operations read an immutable analytic snapshot. Run them
        // independently, with low priority so imports and rendering take precedence.
        std::mutex failureMutex;
        std::exception_ptr failure;
        const auto compute = [&](auto operation) {
            try {
                if (!cancel || !*cancel)
                    operation();
            } catch (...) {
                const std::lock_guard guard(failureMutex);
                failure = std::current_exception();
            }
        };
        QThreadPool propertiesWorkers;
        propertiesWorkers.setMaxThreadCount(2);
        propertiesWorkers.setThreadPriority(QThread::LowPriority);
        // OCCT property calls have no cancellation callback. Limit each call
        // to one face or solid, preserving inner shells of hollow solids.
        propertiesWorkers.start([&] {
            compute([&] {
                for (TopExp_Explorer it(shape, TopAbs_FACE); it.More() && (!cancel || !*cancel); it.Next()) {
                    GProp_GProps properties;
                    BRepGProp::SurfaceProperties(it.Current(), properties);
                    area += properties.Mass();
                    ++counts.faces;
                }
            });
        });
        propertiesWorkers.start([&] {
            compute([&] {
                for (TopExp_Explorer it(shape, TopAbs_SOLID); it.More() && (!cancel || !*cancel); it.Next()) {
                    GProp_GProps properties;
                    BRepGProp::VolumeProperties(it.Current(), properties, true);
                    volume += std::abs(properties.Mass());
                    ++counts.solids;
                }
            });
        });
        const auto box = exactBounds(shape, cancel);
        propertiesWorkers.waitForDone();
        if (failure)
            std::rethrow_exception(failure);
        if (cancel && *cancel)
            return {};
        const bool hasFreeFaces = TopExp_Explorer(shape, TopAbs_FACE, TopAbs_SOLID).More();
        Bounds bounds;
        if (!box.IsVoid() && !box.IsOpen()) {
            double x0, y0, z0, x1, y1, z1;
            box.Get(x0, y0, z0, x1, y1, z1);
            bounds.add(QVector3D(float(x0), float(y0), float(z0)));
            bounds.add(QVector3D(float(x1), float(y1), float(z1)));
        }
        Statistics result;
        result.area = area;
        if (counts.solids && !hasFreeFaces)
            result.volume = volume;
        result.bounds = bounds;
        result.cad = counts;
        if (all)
            geometry->all = result;
        else
            geometry->last = std::pair{*visibility, result};
        return result;
    } catch (...) {
        return meshStatistics(scene, visibility, cancel);
    }
}

std::vector<QVector3D> section(const Scene &scene, const Plane &plane, const InstanceMask *visibility)
{
    if (!scene.cad)
        return meshSection(scene, plane, visibility);
    const std::lock_guard guard(scene.cad->mutex);
    try {
        const auto p = plane.point;
        const auto n = plane.normal;
        BRepAlgoAPI_Section operation(visibleShape(*scene.cad, visibility), gp_Pln(gp_Pnt(p.x(),p.y(),p.z()), gp_Dir(n.x(),n.y(),n.z())));
        std::vector<QVector3D> lines;
        if (!operation.IsDone())
            return meshSection(scene, plane, visibility);
        for (TopExp_Explorer ex(operation.Shape(), TopAbs_EDGE); ex.More(); ex.Next()) {
            const BRepAdaptor_Curve curve(TopoDS::Edge(ex.Current()));
            const GCPnts_QuasiUniformDeflection points(curve, std::max(scene.bounds.radius() * 0.0002, 1e-6));
            if (!points.IsDone())
                continue;
            for (int i = 2; i <= points.NbPoints(); ++i) {
                lines.push_back(point(points.Value(i - 1)));
                lines.push_back(point(points.Value(i)));
            }
        }
        return lines;
    } catch (...) {
        return meshSection(scene, plane, visibility);
    }
}
std::vector<MeasureFeature> cadMeasureFeatures(const Scene &scene, const SurfaceHit &hit,
    QVector3D origin, QVector3D direction, const std::optional<Plane> &clip, float tolerance, MeasureFilter filter)
{
    const auto &instance = scene.instances[hit.instance];
    const auto &faces = scene.meshes[instance.mesh].faces;
    const auto &cad = *scene.cad;
    if (hit.triangle >= faces.size() || faces[hit.triangle] >= cad.faces[instance.mesh].size())
        return {};
    try {
        const std::lock_guard guard(scene.cad->mutex);
        const auto face = TopoDS::Face(cad.faces[instance.mesh][faces[hit.triangle]].Moved(cad.transforms[hit.instance]));
        const auto coords = [](const auto &p) { return std::array{p.X(), p.Y(), p.Z()}; };
        const auto inside = [&](const gp_Pnt &p) {
            return !clip || clip->distance(point(p)) <= tolerance * 0.02f;
        };
        const auto at = QVector3D::dotProduct(hit.point - origin, direction);
        const gp_Lin ray(gp_Pnt(origin.x(), origin.y(), origin.z()), gp_Dir(direction.x(), direction.y(), direction.z()));
        IntCurvesFace_Intersector intersection(face, 1e-8);
        const double window = std::max<double>(tolerance * 4, scene.bounds.radius() * 0.025);
        intersection.Perform(ray, std::max(0.0, at - window), at + window);
        gp_Pnt picked(hit.point.x(), hit.point.y(), hit.point.z());
        double discrepancy = std::numeric_limits<double>::infinity();
        for (int i = 1; i <= intersection.NbPnt(); ++i) {
            if (const auto delta = std::abs(intersection.WParameter(i) - at);
                delta < discrepancy && inside(intersection.Pnt(i))) {
                picked = intersection.Pnt(i);
                discrepancy = delta;
            }
        }
        const auto makePoint = [&](const gp_Pnt &p, bool approximate = false) {
            MeasureFeature feature;
            feature.anchor = point(p);
            feature.exactAnchor = coords(p);
            feature.approximate = approximate;
            return feature;
        };
        const auto setDirection = [&](MeasureFeature &feature, const gp_Dir &n) {
            feature.exactDirection = coords(n);
            feature.direction = {float(n.X()), float(n.Y()), float(n.Z())};
        };
        std::vector<MeasureFeature> result;
        if (filter == MeasureFilter::Auto || filter == MeasureFilter::Point || filter == MeasureFilter::ThreePointCircle) {
            auto feature = makePoint(picked, !std::isfinite(discrepancy));
            feature.surfacePoint = true;
            result.push_back(std::move(feature));
        }
        if (filter == MeasureFilter::ThreePointCircle)
            return result;

        if (filter == MeasureFilter::Auto || filter == MeasureFilter::Plane) {
            const BRepAdaptor_Surface surface(face);
            if (surface.GetType() == GeomAbs_Plane) {
                const auto plane = surface.Plane();
                auto n = plane.Axis().Direction();
                auto feature = makePoint(picked.Translated(gp_Vec(n) * -gp_Vec(plane.Location(), picked).Dot(gp_Vec(n))));
                feature.kind = FeatureKind::Plane;
                if (n.Dot(ray.Direction()) > 0)
                    n.Reverse();
                setDirection(feature, n);
                result.push_back(std::move(feature));
            }
        }
        if (filter == MeasureFilter::Plane)
            return result;

        const auto vertex = BRepBuilderAPI_MakeVertex(picked).Vertex();
        const auto nearRay = [&](const gp_Pnt &p, double pixels) {
            return inside(p) && ray.Distance(p) <= tolerance * pixels && p.Distance(picked) <= tolerance * 4;
        };
        for (TopExp_Explorer it(face, TopAbs_EDGE); it.More(); it.Next()) {
            const auto candidate = TopoDS::Edge(it.Current());
            if (BRep_Tool::Degenerated(candidate) || BRep_Tool::IsClosed(candidate, face))
                continue;
            const BRepAdaptor_Curve curve(candidate);
            const auto circular = curve.GetType() == GeomAbs_Circle;
            if ((filter == MeasureFilter::Circle && !circular) || (filter == MeasureFilter::Edge && circular))
                continue;

            const auto first = curve.Value(curve.FirstParameter());
            const auto last = curve.Value(curve.LastParameter());
            if ((filter == MeasureFilter::Auto || filter == MeasureFilter::Point) && !first.IsEqual(last, 1e-8)) {
                for (const auto &end : {first, last}) {
                    if (nearRay(end, 0.65)) {
                        auto feature = makePoint(end);
                        feature.snapPoint = feature.anchor;
                        result.push_back(std::move(feature));
                    }
                }
            }
            if (filter == MeasureFilter::Point)
                continue;
            const BRepExtrema_DistShapeShape distance(vertex, candidate);
            if (!distance.IsDone() || !distance.NbSolution() || !nearRay(distance.PointOnShape2(1), 1.0))
                continue;

            auto feature = makePoint(first);
            if (circular) {
                const auto circle = curve.Circle();
                feature = makePoint(circle.Location());
                feature.kind = FeatureKind::Circle;
                feature.size = circle.Radius() * 2;
                setDirection(feature, circle.Axis().Direction());
            } else {
                GProp_GProps properties;
                BRepGProp::LinearProperties(candidate, properties);
                feature.kind = FeatureKind::Edge;
                feature.size = properties.Mass();
                if (curve.GetType() == GeomAbs_Line)
                    setDirection(feature, curve.Line().Direction());
            }
            feature.snapPoint = point(distance.PointOnShape2(1));
            const GCPnts_QuasiUniformDeflection samples(curve, std::max<double>(tolerance * 0.06, 1e-7));
            if (samples.IsDone())
                for (int i = 2; i <= samples.NbPoints(); ++i) {
                    feature.lines.push_back(point(samples.Value(i - 1)));
                    feature.lines.push_back(point(samples.Value(i)));
                }
            result.push_back(std::move(feature));
        }
        return result;
    } catch (const Standard_Failure &) {
        return {};
    }
}

}
