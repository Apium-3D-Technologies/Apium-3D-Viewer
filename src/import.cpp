#include "model.hpp"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <fast_obj.h>
#include <lib3mf_implicit.hpp>

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Section.hxx>
#include <BRepBndLib.hxx>
#include <BRepGProp.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GCPnts_QuasiUniformDeflection.hxx>
#include <GProp_GProps.hxx>
#include <Message_ProgressIndicator.hxx>
#include <Quantity_Color.hxx>
#include <RWStl.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <TDF_Tool.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <numbers>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace apium {

struct CadGeometry {
    std::mutex mutex;
    TopoDS_Compound shape;
};

namespace {

using Clock = QElapsedTimer;
constexpr auto invalidFace = std::numeric_limits<Index>::max();

class ImportProgress final : public Message_ProgressIndicator {
public:
    explicit ImportProgress(Cancel cancel) : cancel_(std::move(cancel)) {}

protected:
    bool UserBreak() override { return *cancel_; }
    void Show(const Message_ProgressScope &, const bool) override {}

private:
    Cancel cancel_;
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

void polygon(Mesh &mesh, std::vector<Index> &indices)
{
    if (indices.size() < 3)
        return;
    if (indices.size() == 3) {
        triangle(mesh, indices[0], indices[1], indices[2]);
        return;
    }
    // Ear clipping preserves concave OBJ faces.
    QVector3D normal;
    for (std::size_t i = 0; i < indices.size(); ++i)
        normal += QVector3D::crossProduct(mesh.vertices[indices[i]].point(),
            mesh.vertices[indices[(i + 1) % indices.size()]].point());
    if (normal.isNull())
        return;
    normal.normalize();
    const auto turn = [&](Index a, Index b, Index c) {
        const auto p = mesh.vertices[a].point();
        return QVector3D::dotProduct(normal, QVector3D::crossProduct(
            mesh.vertices[b].point() - p, mesh.vertices[c].point() - p));
    };
    while (indices.size() > 3) {
        bool found = false;
        for (std::size_t i = 0; i < indices.size(); ++i) {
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

void readObj(const QString &path, Scene &scene, const Cancel &cancel)
{
    const fastObjCallbacks callbacks{
        [](const char *name, void *) -> void * {
            auto file = std::make_unique<QFile>(QString::fromUtf8(name));
            return file->open(QIODevice::ReadOnly) ? file.release() : nullptr;
        },
        [](void *file, void *) { delete static_cast<QFile *>(file); },
        [](void *file, void *data, size_t size, void *user) -> size_t {
            if (**static_cast<Cancel *>(user))
                return 0;
            return size_t(std::max<qint64>(0, static_cast<QFile *>(file)->read(static_cast<char *>(data), qint64(size))));
        },
        [](void *file, void *) -> unsigned long {
            return static_cast<unsigned long>(std::min<quint64>(static_cast<QFile *>(file)->size(), ULONG_MAX));
        }
    };
    const auto absolute = QFileInfo(path).absoluteFilePath().toUtf8();
    auto token = cancel;
    const std::unique_ptr<fastObjMesh, decltype(&fast_obj_destroy)> obj(
        fast_obj_read_with_callbacks(absolute.constData(), &callbacks, &token), fast_obj_destroy);
    if (!obj)
        throw std::runtime_error("OBJ reader failed");
    scene.meshes.emplace_back();
    Cache cache;
    std::vector<Index> face;
    unsigned offset = 0;
    unsigned object = 0;
    for (unsigned i = 0; i < obj->face_count && !*cancel; ++i) {
        if (object < obj->object_count && obj->objects[object].face_offset == i) {
            if (!scene.meshes.back().triangles.empty()) {
                scene.instances.push_back({scene.meshes.size() - 1, {}});
                scene.meshes.emplace_back();
                cache.clear();
            }
            ++object;
        }
        auto &mesh = scene.meshes.back();
        const unsigned count = obj->face_vertices[i];
        if (count > obj->index_count - offset)
            throw std::runtime_error("OBJ index count mismatch");
        const unsigned material = obj->face_materials[i];
        std::uint32_t color = fallbackColor;
        if (material < obj->material_count && !obj->materials[material].fallback) {
            const auto &kd = obj->materials[material].Kd;
            color = rgba(channel(kd[0]), channel(kd[1]), channel(kd[2]));
        }
        face.clear();
        for (unsigned j = 0; j < count; ++j) {
            const auto idx = obj->indices[offset + j].p;
            if (!idx || idx >= obj->position_count)
                throw std::runtime_error("Invalid OBJ position index");
            const float *p = obj->positions + std::size_t(idx) * 3;
            face.push_back(coloredVertex(mesh, cache, idx, {p[0],p[1],p[2]}, color));
        }
        offset += count;
        polygon(mesh, face);
    }
    if (!scene.meshes.back().triangles.empty())
        scene.instances.push_back({scene.meshes.size() - 1, {}});
    else
        scene.meshes.pop_back();
}

QMatrix4x4 matrix(const Lib3MF::sTransform &transform)
{
    QMatrix4x4 result;
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 4; ++col)
            result(row,col) = transform.m_Fields[col][row];
    return result;
}

void read3mf(const QString &path, Scene &scene, const Cancel &cancel)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("3MF file could not be opened");
    const auto bytes = file.map(0, file.size());
    if (!bytes)
        throw std::runtime_error("3MF file could not be mapped");
    const auto wrapper = Lib3MF::CWrapper::loadLibrary();
    const auto model = wrapper->CreateModel();
    model->QueryReader("3mf")->ReadFromBuffer({bytes, size_t(file.size())});
    file.unmap(bytes);
    constexpr std::array scales{0.001f, 1.0f, 10.0f, 25.4f, 304.8f, 1000.0f};
    QMatrix4x4 scale;
    scale.scale(scales.at(std::size_t(model->GetUnit())));
    scene.unit = QStringLiteral("mm");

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
    std::unordered_set<Lib3MF_uint32> stack;
    const auto visit = [&](auto &&self, const Lib3MF::PObject &obj, const QMatrix4x4 &transform) -> void {
        if (*cancel)
            return;
        const auto id = obj->GetUniqueResourceID();
        if (obj->IsComponentsObject()) {
            if (stack.size() >= 128 || !stack.insert(id).second)
                throw std::runtime_error("Invalid 3MF component hierarchy");
            const auto components = model->GetComponentsObjectByID(id);
            for (Lib3MF_uint32 i = 0, count = components->GetComponentCount(); i < count && !*cancel; ++i) {
                const auto component = components->GetComponent(i);
                self(self, component->GetObjectResource(), transform * matrix(component->GetTransform()));
            }
            stack.erase(id);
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
            for (std::size_t i = 0; i < triangles.size() && !*cancel; ++i) {
                std::array<Index, 3> ids;
                for (int j = 0; j < 3; ++j) {
                    const auto idx = triangles[i].m_Indices[j];
                    const auto &p = positions.at(idx).m_Coordinates;
                    const auto color = i < props.size() && props[i].m_ResourceID
                        ? rgb(props[i].m_ResourceID, props[i].m_PropertyIDs[j]) : base;
                    ids[j] = coloredVertex(mesh, cache, idx, {p[0],p[1],p[2]}, color);
                }
                triangle(mesh, ids[0], ids[1], ids[2]);
            }
        }
        scene.instances.push_back({at->second, transform});
    };
    auto items = model->GetBuildItems();
    while (!*cancel && items->MoveNext()) {
        const auto item = items->GetCurrent();
        visit(visit, item->GetObjectResource(),
              item->HasObjectTransform() ? scale * matrix(item->GetObjectTransform()) : scale);
    }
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

struct CadAssembly {
    std::vector<CadPart> parts;
    std::vector<Instance> instances;
    std::shared_ptr<CadGeometry> geometry = std::make_shared<CadGeometry>();
};

CadAssembly cadAssembly(const occ::handle<XCAFDoc_ShapeTool> &shapes,
                        const occ::handle<XCAFDoc_ColorTool> &colors, const Cancel &cancel)
{
    CadAssembly assembly;
    BRep_Builder builder;
    builder.MakeCompound(assembly.geometry->shape);
    NCollection_Sequence<TDF_Label> roots;
    shapes->GetFreeShapes(roots);
    std::map<std::pair<std::string, std::uint32_t>, std::size_t> ids;
    const auto visit = [&](auto &&self, const TDF_Label &entry,
                           const TopLoc_Location &parent, std::uint32_t inherited) -> void {
        if (*cancel)
            return;
        TDF_Label label = entry;
        if (shapes->IsReference(entry) && !shapes->GetReferredShape(entry, label))
            return;
        const auto location = parent * shapes->GetLocation(entry);
        const auto color = cadColor(colors, entry, cadColor(colors, label, inherited));
        if (shapes->IsAssembly(label)) {
            NCollection_Sequence<TDF_Label> components;
            shapes->GetComponents(label, components);
            for (const auto &component : components)
                self(self, component, location, color);
            return;
        }
        auto shape = shapes->GetShape(label);
        if (shape.IsNull())
            return;
        shape.Location(TopLoc_Location());
        TCollection_AsciiString key;
        TDF_Tool::Entry(label, key);
        auto [at, inserted] = ids.try_emplace(std::pair(key.ToCString(), color), assembly.parts.size());
        if (inserted)
            assembly.parts.push_back({shape, label, color});
        assembly.instances.push_back({at->second, matrix(location.Transformation())});
        builder.Add(assembly.geometry->shape, shape.Moved(location));
    };
    for (const auto &root : roots)
        visit(visit, root, {}, fallbackColor);
    return assembly;
}

std::shared_ptr<Scene> tessellate(const CadAssembly &assembly,
                                 const occ::handle<XCAFDoc_ShapeTool> &shapes,
                                 const occ::handle<XCAFDoc_ColorTool> &colors,
                                 double importMs, bool coarse, const Cancel &cancel)
{
    Clock timer;
    timer.start();
    auto scene = std::make_shared<Scene>();
    scene->cad = assembly.geometry;
    scene->instances = assembly.instances;
    scene->isCad = true;
    scene->unit = QStringLiteral("mm");
    scene->importMs = importMs;
    {
        const std::lock_guard guard(assembly.geometry->mutex);
        for (const auto &part : assembly.parts) {
            if (*cancel)
                return {};
            auto &mesh = scene->meshes.emplace_back();
            Bnd_Box bounds;
            BRepBndLib::Add(part.shape, bounds, false);
            const double size = bounds.IsVoid() ? 1.0 : std::sqrt(bounds.SquareExtent());
            IMeshTools_Parameters parameters;
            parameters.Deflection = std::max(size * (coarse ? 0.005 : 0.0005), 1e-6);
            parameters.Angle = coarse ? 0.45 : 0.18;
            parameters.InParallel = true;
            occ::handle<ImportProgress> progress = new ImportProgress(cancel);
            BRepMesh_IncrementalMesh mesher(part.shape, parameters, progress->Start());
            for (TopExp_Explorer ex(part.shape, TopAbs_FACE); ex.More() && !*cancel; ex.Next()) {
                const auto face = TopoDS::Face(ex.Current());
                TopLoc_Location location;
                const auto poly = BRep_Tool::Triangulation(face, location);
                if (poly.IsNull())
                    continue;
                TDF_Label label;
                shapes->FindSubShape(part.label, face, label);
                const auto color = cadColor(colors, label, part.color);
                const BRepAdaptor_Surface surface(face);
                Index plane = invalidFace;
                if (surface.GetType() == GeomAbs_Plane) {
                    const auto p = surface.Plane();
                    const auto n = p.Axis().Direction();
                    plane = Index(mesh.planes.size());
                    mesh.planes.push_back({point(p.Location()), {float(n.X()),float(n.Y()),float(n.Z())}});
                }
                appendPoly(mesh, *poly, location.Transformation(), face.Orientation() == TopAbs_REVERSED, color, plane);
            }
        }
    }
    finalize(*scene);
    scene->tessellationMs = milliseconds(timer);
    return scene;
}
}

void loadModel(const QString &path, const Cancel &cancel, const LoadCallback &publish)
{
    Clock timer;
    timer.start();
    const auto extension = QFileInfo(path).suffix().toLower();
    QFile probe(path);
    if (!probe.open(QIODevice::ReadOnly)) {
        publish({{}, Error::Unreadable});
        return;
    }
    probe.close();
    try {
        if (extension == QStringLiteral("step") || extension == QStringLiteral("stp")) {
            occ::handle<TDocStd_Document> doc = new TDocStd_Document(TCollection_ExtendedString("BinXCAF"));
            STEPCAFControl_Reader reader;
            std::ifstream stream(std::filesystem::path(path.toStdU16String()), std::ios::binary);
            occ::handle<ImportProgress> progress = new ImportProgress(cancel);
            if (reader.ReadStream(path.toUtf8().constData(), stream) != IFSelect_RetDone
                || *cancel || !reader.Transfer(doc, progress->Start()))
                throw std::runtime_error("STEP transfer failed");
            const auto shapes = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
            const auto colors = XCAFDoc_DocumentTool::ColorTool(doc->Main());
            auto assembly = cadAssembly(shapes, colors, cancel);
            const double importMs = milliseconds(timer);
            const auto coarse = tessellate(assembly, shapes, colors, importMs, true, cancel);
            if (!*cancel && coarse && coarse->triangles) {
                publish({coarse, Error::None, true});
                try {
                    const auto fine = tessellate(assembly, shapes, colors, importMs, false, cancel);
                    if (!*cancel)
                        publish({fine && fine->triangles ? fine : coarse});
                } catch (...) {
                    if (!*cancel)
                        publish({coarse});
                }
            } else if (!*cancel) {
                publish({{}, Error::Empty});
            }
            return;
        }
        auto scene = std::make_shared<Scene>();
        if (extension == QStringLiteral("obj"))
            readObj(path, *scene, cancel);
        else if (extension == QStringLiteral("stl")) {
            std::ifstream stream(std::filesystem::path(path.toStdU16String()), std::ios::binary);
            occ::handle<ImportProgress> progress = new ImportProgress(cancel);
            const auto poly = RWStl::ReadStream(stream, std::numbers::pi / 2, progress->Start());
            if (poly.IsNull())
                throw std::runtime_error("STL reader failed");
            appendPoly(scene->meshes.emplace_back(), *poly, {}, false, fallbackColor);
            scene->instances.push_back({0, {}});
        } else if (extension == QStringLiteral("3mf"))
            read3mf(path, *scene, cancel);
        else {
            publish({{}, Error::Unsupported});
            return;
        }
        if (*cancel)
            return;
        finalize(*scene);
        scene->importMs = milliseconds(timer);
        publish(scene->triangles ? LoadResult{scene} : LoadResult{{}, Error::Empty});
    } catch (...) {
        if (!*cancel)
            publish({{}, Error::Invalid});
    }
}

Statistics statistics(const Scene &scene)
{
    if (!scene.cad)
        return meshStatistics(scene);
    const std::lock_guard guard(scene.cad->mutex);
    try {
        GProp_GProps surface, volume;
        BRepGProp::SurfaceProperties(scene.cad->shape, surface);
        BRepGProp::VolumeProperties(scene.cad->shape, volume, true);
        const bool hasSolid = TopExp_Explorer(scene.cad->shape, TopAbs_SOLID).More();
        const bool hasFreeFaces = TopExp_Explorer(scene.cad->shape, TopAbs_FACE, TopAbs_SOLID).More();
        return {surface.Mass(), hasSolid && !hasFreeFaces ? std::optional(std::abs(volume.Mass())) : std::nullopt};
    } catch (...) {
        return meshStatistics(scene);
    }
}

std::vector<QVector3D> section(const Scene &scene, const Plane &plane)
{
    if (!scene.cad)
        return meshSection(scene, plane);
    const std::lock_guard guard(scene.cad->mutex);
    try {
        const auto p = plane.point;
        const auto n = plane.normal;
        BRepAlgoAPI_Section operation(scene.cad->shape, gp_Pln(gp_Pnt(p.x(),p.y(),p.z()), gp_Dir(n.x(),n.y(),n.z())));
        std::vector<QVector3D> lines;
        if (!operation.IsDone())
            return meshSection(scene, plane);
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
        return meshSection(scene, plane);
    }
}
}
