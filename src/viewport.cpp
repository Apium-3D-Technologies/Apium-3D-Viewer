#include "viewport.hpp"

#include <QApplication>
#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QMouseEvent>
#include <QMimeData>
#include <QThread>
#include <QTimer>
#include <QUrl>
#if defined(Q_OS_LINUX) && QT_CONFIG(vulkan)
#include <QVulkanInstance>
#include <QWindow>
#endif
#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <unordered_map>
#include <ranges>
#include <utility>

namespace apium {
namespace {

const QVector3D defaultView = QVector3D(-1, -1, 1).normalized();
const QVector3D worldUp(0, 0, 1);
constexpr float minZoom = 0.25f;
constexpr float maxZoom = 500.0f;

struct ScreenAxes {
    QVector3D right, up, towardViewer;
};

ScreenAxes screenAxes(const QQuaternion &rotation)
{
    const auto direction = rotation.rotatedVector(defaultView);
    const auto right = QVector3D::crossProduct(rotation.rotatedVector(worldUp), direction).normalized();
    return {right, QVector3D::crossProduct(direction, right), direction};
}

QQuaternion orbitRotation(QQuaternion rotation, QPointF delta)
{
    const auto yaw = QQuaternion::fromAxisAndAngle(worldUp, float(-delta.x() * 0.4));
    const auto turned = yaw * rotation;
    const auto axes = screenAxes(turned);
    const auto horizontal = QVector3D::crossProduct(worldUp, axes.towardViewer);
    const float elevation = std::atan2(axes.towardViewer.z(), horizontal.length())
                            * 180.0f / std::numbers::pi_v<float>;
    const float pitch = elevation - std::clamp(elevation + float(delta.y() * 0.4), -89.5f, 89.5f);
    const auto right = horizontal.lengthSquared() > 1e-8f ? horizontal.normalized() : axes.right;
    return (QQuaternion::fromAxisAndAngle(right, pitch) * turned).normalized();
}

QVector2D projectionHalfExtents(QRect rect, float zoom)
{
    const float aspect = float(std::max(rect.width(), 1)) / std::max(rect.height(), 1);
    const float half = 1.0f / (0.88f * zoom);
    return {half * std::max(1.0f, aspect), half * std::max(1.0f, 1 / aspect)};
}
constexpr int solidPass = 0;
constexpr int xrayPass = 1;
constexpr int wirePass = 2;
constexpr int overlayPass = 3;
constexpr int planePass = 4;
constexpr int highlightPass = 5;
constexpr int faceTargetPass = 6;
constexpr int stackBelowWidth = 960;

struct alignas(16) Uniform {
    float mvp[16];
    float world[16];
    float light[4];
    float view[4];
    float plane[4];
    float tint[4];
    float options[4];
    float surface[4];
};

QShader shader(const QString &name)
{
    QFile file(name);
    return file.open(QIODevice::ReadOnly) ? QShader::fromSerialized(file.readAll()) : QShader{};
}

float radius(const Scene *scene)
{
    return scene && scene->bounds.radius() > 0 ? scene->bounds.radius() : 1.0f;
}

QVector3D rgbVector(const QColor &color)
{
    return {float(color.redF()), float(color.greenF()), float(color.blueF())};
}

void vector(float *p, QVector3D value, float w)
{
    p[0] = value.x();
    p[1] = value.y();
    p[2] = value.z();
    p[3] = w;
}

std::unique_ptr<QRhiBuffer> upload(QRhi &rhi, QRhiResourceUpdateBatch &updates,
                                    QRhiBuffer::UsageFlag usage, const void *data, std::size_t size)
{
    if (!size || size > std::numeric_limits<int>::max())
        return {};
    std::unique_ptr<QRhiBuffer> buffer(rhi.newBuffer(QRhiBuffer::Immutable, usage, int(size)));
    if (!buffer || !buffer->create())
        return {};
    updates.uploadStaticBuffer(buffer.get(), data);
    return buffer;
}

struct GpuMesh {
    std::unique_ptr<QRhiBuffer> vertices, triangles, edges, uv;
    std::vector<const QMatrix4x4 *> visible;
    quint32 indices = 0;
    quint32 edgeCount = 0;
};

struct Material {
    std::unique_ptr<QRhiTexture> texture;
    std::unique_ptr<QRhiShaderResourceBindings> bindings;
};

struct IndexJob {
    Cancel cancel;
    std::vector<std::vector<Index>> ready;
};

struct GpuScene {
    GpuScene() = default;
    GpuScene(GpuScene &&) = default;
    GpuScene &operator=(GpuScene &&) = default;

    std::unordered_map<qint64, Material> materials;
    IndexJob wire;
    void stop() {
        if (wire.cancel)
            *wire.cancel = true;
    }
    std::shared_ptr<const Scene> model;
    std::vector<GpuMesh> meshes;
    double uploadMs = 0;
    bool failed = false, reported = false;
};

struct HighlightVertex {
    std::array<float, 3> start, end;
    std::array<float, 2> corner;
};

struct GpuLines {
    std::vector<Vertex> vertices;
    std::vector<HighlightVertex> highlights;
    std::vector<std::pair<quint32, quint32>> highlightRanges;
    std::vector<std::pair<quint32, quint32>> targetRanges;
    std::unique_ptr<QRhiBuffer> buffer, highlightBuffer;
    quint32 contour = 0, plane = 0, planeOutline = 0;
    std::uint64_t revision = std::numeric_limits<std::uint64_t>::max();
};

struct Draw {
    GpuMesh *mesh = nullptr;
    GpuLines *lines = nullptr;
    int pipeline = 0;
    int side = 0;
    quint32 count = 0;
    quint32 first = 0;
    bool edges = false;
    Uniform values{};
    quint32 instances = 1, instanceOffset = 0;
    QRhiShaderResourceBindings *material = nullptr;

    int variant() const { return (instances > 1 ? 1 : 0) + (material ? 2 : 0); }
};
}

struct Viewport::Graphics {
    QRhi *rhi = nullptr;
    QRhiRenderPassDescriptor *pass = nullptr;
    std::unique_ptr<QRhiBuffer> uniforms;
    std::unique_ptr<QRhiShaderResourceBindings> bindings;
    std::unique_ptr<QRhiTexture> white;
    std::unique_ptr<QRhiSampler> sampler;
    std::unique_ptr<QRhiBuffer> instanceBuffer;
    using Matrix = std::array<float, 16>;
    std::vector<Matrix> transforms;
    std::array<std::array<std::unique_ptr<QRhiGraphicsPipeline>, faceTargetPass + 1>, 4> pipelines;
    QShader vertexShader, instanceShader, highlightShader, fragmentShader;
    int samples = 1;
    bool whitePending = true, instancingAvailable = false;
    std::vector<GpuScene> cache;
    std::array<GpuLines, 2> lines;
    std::vector<Draw> draws;
    int stride = 0;
    double setupMs = 0;

    void release()
    {
        for (auto &entry : cache)
            entry.stop();
        cache.clear();
        lines = {};
        pipelines = {};
        bindings.reset();
        white.reset();
        sampler.reset();
        instanceBuffer.reset();
        uniforms.reset();
        pass = nullptr;
        rhi = nullptr;
    }

    bool initialize(QRhi *backend)
    {
        rhi = backend;
        instancingAvailable = rhi->isFeatureSupported(QRhi::Instancing);
        stride = rhi->ubufAligned(sizeof(Uniform));
        uniforms.reset(rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, stride * 64));
        if (!uniforms->create())
            return false;
        sampler.reset(rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                      QRhiSampler::Repeat, QRhiSampler::Repeat));
        white.reset(rhi->newTexture(QRhiTexture::RGBA8, QSize(1, 1)));
        whitePending = true;
        if (!sampler->create() || !white->create())
            return false;
        bindings = bind(white.get());
        return bool(bindings);
    }

    std::unique_ptr<QRhiShaderResourceBindings> bind(QRhiTexture *texture)
    {
        std::unique_ptr<QRhiShaderResourceBindings> result(rhi->newShaderResourceBindings());
        result->setBindings({QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            uniforms.get(), sizeof(Uniform)),
            QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, texture, sampler.get())});
        if (!result->create())
            return {};
        return result;
    }

    QRhiShaderResourceBindings *material(GpuScene &scene, const QImage &image, QRhiResourceUpdateBatch &updates)
    {
        auto [it, added] = scene.materials.try_emplace(image.cacheKey());
        auto &item = it->second;
        if (added) {
            item.texture.reset(rhi->newTexture(QRhiTexture::RGBA8, image.size()));
            if (item.texture->create()) {
                updates.uploadTexture(item.texture.get(), image);
                item.bindings = bind(item.texture.get());
            }
            if (!item.bindings)
                qWarning("Texture upload failed, using surface colour");
        }
        return item.bindings.get();
    }

    bool ensurePipeline(int i, int variant)
    {
        auto &pipeline = pipelines[variant][i];
        if (pipeline)
            return true;
        const bool instanced = variant & 1;
        const bool textured = variant & 2;
        auto &vertex = instanced ? instanceShader : i == highlightPass ? highlightShader : vertexShader;
        if (!vertex.isValid())
            vertex = shader(instanced ? QStringLiteral(":/shaders/instanced.vert.qsb")
                : i == highlightPass ? QStringLiteral(":/shaders/highlight.vert.qsb")
                                     : QStringLiteral(":/shaders/model.vert.qsb"));
        if (!fragmentShader.isValid())
            fragmentShader = shader(QStringLiteral(":/shaders/model.frag.qsb"));
        if (!vertex.isValid() || !fragmentShader.isValid())
            return false;
        QRhiVertexInputLayout layout;
        if (i == highlightPass) {
            layout.setBindings({{sizeof(HighlightVertex)}});
            layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, offsetof(HighlightVertex, start)},
                                  {0, 1, QRhiVertexInputAttribute::Float3, offsetof(HighlightVertex, end)},
                                  {0, 2, QRhiVertexInputAttribute::Float2, offsetof(HighlightVertex, corner)}});
        } else {
            using Attribute = QRhiVertexInputAttribute;
            std::vector<QRhiVertexInputBinding> buffers{{sizeof(Vertex)}};
            std::vector<Attribute> attributes{{0, 0, Attribute::Float3, 0},
                {0, 1, Attribute::UNormByte4, offsetof(Vertex, color)}};
            // Untextured pipelines never sample UVs. Alias two position
            // components so the same shader works without an extra buffer.
            if (textured)
                buffers.emplace_back(quint32(sizeof(QVector2D)));
            attributes.emplace_back(textured ? 1 : 0, 2, Attribute::Float2, 0);
            if (instanced) {
                for (int col = 0; col < 4; ++col)
                    attributes.emplace_back(int(buffers.size()), 3 + col, Attribute::Float4, 16 * col);
                buffers.emplace_back(quint32(sizeof(Matrix)), QRhiVertexInputBinding::PerInstance);
            }
            layout.setBindings(buffers.begin(), buffers.end());
            layout.setAttributes(attributes.begin(), attributes.end());
        }
        auto candidate = std::unique_ptr<QRhiGraphicsPipeline>(rhi->newGraphicsPipeline());
        candidate->setShaderStages({{QRhiShaderStage::Vertex, vertex},
                                    {QRhiShaderStage::Fragment, fragmentShader}});
        candidate->setVertexInputLayout(layout);
        candidate->setShaderResourceBindings(bindings.get());
        candidate->setRenderPassDescriptor(pass);
        candidate->setSampleCount(samples);
        candidate->setCullMode(QRhiGraphicsPipeline::None);
        candidate->setDepthTest(i == solidPass || i == wirePass || i == planePass || i == faceTargetPass);
        candidate->setDepthWrite(i == solidPass);
        candidate->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
        if (i == wirePass || i == overlayPass)
            candidate->setTopology(QRhiGraphicsPipeline::Lines);
        if (i == xrayPass || i == planePass || i == faceTargetPass) {
            QRhiGraphicsPipeline::TargetBlend blend;
            blend.enable = true;
            blend.srcColor = QRhiGraphicsPipeline::SrcAlpha;
            blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
            candidate->setTargetBlends({blend});
        }
        if (!candidate->create())
            return false;
        pipeline = std::move(candidate);
        return true;
    }

    GpuScene &scene(const std::shared_ptr<const Scene> &source, QRhiResourceUpdateBatch &updates)
    {
        const auto found = std::ranges::find_if(cache, [&](const auto &entry) { return entry.model.get() == source.get(); });
        if (found != cache.end())
            return *found;
        QElapsedTimer uploadTimer;
        uploadTimer.start();
        auto &entry = cache.emplace_back();
        entry.model = source;
        entry.meshes.resize(source->meshes.size());
        for (std::size_t i = 0; i < source->meshes.size(); ++i) {
            auto &gpu = entry.meshes[i];
            const auto &mesh = source->meshes[i];
            if (mesh.triangles.empty())
                continue;
            gpu.vertices = upload(*rhi, updates, QRhiBuffer::VertexBuffer, mesh.vertices.data(),
                                  mesh.vertices.size() * sizeof(Vertex));
            gpu.triangles = upload(*rhi, updates, QRhiBuffer::IndexBuffer, mesh.triangles.data(),
                                   mesh.triangles.size() * sizeof(Index));
            if (!gpu.vertices || !gpu.triangles) {
                entry.failed = true;
                break;
            }
            if (!mesh.uv.empty())
                gpu.uv = upload(*rhi, updates, QRhiBuffer::VertexBuffer, mesh.uv.data(), mesh.uv.size() * sizeof(QVector2D));
            gpu.indices = quint32(mesh.triangles.size());
        }
        entry.uploadMs = uploadTimer.nsecsElapsed() / 1e6;
        return entry;
    }

    void uploadWireframe(GpuScene &scene, QRhiResourceUpdateBatch &updates)
    {
        auto &indices = scene.wire.ready;
        for (std::size_t i = 0; i < indices.size(); ++i) {
            auto &mesh = scene.meshes[i];
            const auto &data = indices[i];
            if (data.empty())
                continue;
            mesh.edges = upload(*rhi, updates, QRhiBuffer::IndexBuffer, data.data(), data.size() * sizeof(Index));
            if (mesh.edges)
                mesh.edgeCount = quint32(data.size());
            else
                qWarning("Wireframe index buffer unavailable");
        }
        indices.clear();
    }

    bool streamInstances(QRhiResourceUpdateBatch &updates)
    {
        if (transforms.empty())
            return true;
        if (transforms.size() > INT_MAX / sizeof(Matrix))
            return false;
        const auto size = int(transforms.size() * sizeof(Matrix));
        if (!instanceBuffer || instanceBuffer->size() < size) {
            instanceBuffer.reset(rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, size));
            if (!instanceBuffer->create())
                return false;
        }
        updates.updateDynamicBuffer(instanceBuffer.get(), 0, size, transforms.data());
        return true;
    }

    void updateLines(int side, const View &view, QRhiResourceUpdateBatch &updates)
    {
        auto &gpu = lines[side];
        if (gpu.revision == view.lineRevision)
            return;
        gpu.revision = view.lineRevision;
        gpu.vertices.clear();
        const auto append = [&](const auto &points) {
            for (const auto &point : points)
                gpu.vertices.push_back({point.x(), point.y(), point.z()});
        };
        append(view.contour);
        gpu.contour = quint32(gpu.vertices.size());
        gpu.plane = gpu.planeOutline = 0;
        if (view.clip && view.scene) {
            const auto &plane = *view.clip;
            const auto reference = std::abs(plane.normal.z()) > 0.9f ? QVector3D(0, 1, 0) : worldUp;
            const auto x = QVector3D::crossProduct(reference, plane.normal).normalized() * (view.radius * 1.07f);
            const auto y = QVector3D::crossProduct(plane.normal, x);
            const auto center = view.center - plane.normal * plane.distance(view.center);
            const auto a = center - x - y, b = center + x - y, c = center + x + y, d = center - x + y;
            append(std::array{a,b,c,a,c,d});
            append(std::array{a,b,b,c,c,d,d,a});
            gpu.plane = 6;
            gpu.planeOutline = 8;
        }
        gpu.targetRanges.clear();
        if (view.faceTargets) {
            for (const auto &target : *view.faceTargets) {
                const auto first = quint32(gpu.vertices.size());
                for (std::size_t i = 2; i < target.polygon.size(); ++i)
                    append(std::array{target.polygon.front(), target.polygon[i - 1], target.polygon[i]});
                gpu.targetRanges.emplace_back(first, quint32(gpu.vertices.size()) - first);
            }
        }
        gpu.buffer = upload(*rhi, updates, QRhiBuffer::VertexBuffer, gpu.vertices.data(),
                            gpu.vertices.size() * sizeof(Vertex));
        gpu.highlights.clear();
        gpu.highlightRanges.clear();
        constexpr std::array<std::array<float, 2>, 6> corners{{{0,-1}, {1,-1}, {1,1}, {0,-1}, {1,1}, {0,1}}};
        const auto coords = [](QVector3D point) { return std::array{point.x(), point.y(), point.z()}; };
        for (const auto &highlight : view.measureHighlights) {
            const auto first = gpu.highlights.size();
            const auto limit = std::size_t(std::numeric_limits<int>::max()) / sizeof(HighlightVertex);
            if (highlight.lines.size() / 2 <= (limit - first) / corners.size())
                for (std::size_t i = 1; i < highlight.lines.size(); i += 2)
                    for (const auto &corner : corners)
                        gpu.highlights.push_back({coords(highlight.lines[i - 1]), coords(highlight.lines[i]), corner});
            gpu.highlightRanges.emplace_back(quint32(first), quint32(gpu.highlights.size() - first));
        }
        gpu.highlightBuffer = upload(*rhi, updates, QRhiBuffer::VertexBuffer, gpu.highlights.data(),
                                     gpu.highlights.size() * sizeof(HighlightVertex));
    }
};

Viewport::Viewport(bool diagnostics) : graphics_(std::make_unique<Graphics>()), diagnostics_(diagnostics)
{
    geometryWorkers_.setMaxThreadCount(1);
    geometryWorkers_.setThreadPriority(QThread::LowPriority);
    setAcceptDrops(true);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    for (int side : {0, 1}) {
        auto &animation = snapAnimations_[side];
        animation.setDuration(160);
        animation.setStartValue(0.0f);
        animation.setEndValue(1.0f);
        animation.setEasingCurve(QEasingCurve::OutCubic);
        connect(&animation, &QVariantAnimation::valueChanged, this, [this, side](const QVariant &value) {
            const float t = value.toFloat();
            const auto &from = snapFrom_[side];
            const auto &to = snapTo_[side];
            views_[side].camera = {QQuaternion::slerp(from.rotation, to.rotation, t),
                                   from.pan * (1.0f - t) + to.pan * t, std::lerp(from.zoom, to.zoom, t)};
            constrainCamera(side);
            navigationClock_.start();
            if (cameraUpdated)
                cameraUpdated();
            update();
        });
        connect(&animation, &QVariantAnimation::finished, this, [this] {
        });
    }
    if (diagnostics_)
        qputenv("QSG_RHI_PROFILE", "1");
#if defined(Q_OS_LINUX) && QT_CONFIG(vulkan)
    if (!qEnvironmentVariableIsSet("APIUM_OPENGL")) {
        QVulkanInstance instance;
        if (instance.create()) {
            // QRhiWidget selects the top-level backend once. Probe presentation as well as device creation.
            QWindow surface;
            surface.setSurfaceType(QSurface::VulkanSurface);
            surface.setVulkanInstance(&instance);
            surface.resize(16, 16);
            surface.create();
            QRhiVulkanInitParams params;
            params.inst = &instance;
            params.window = &surface;
            if (QVulkanInstance::surfaceForWindow(&surface) && QRhi::probe(QRhi::Vulkan, &params))
                setApi(Api::Vulkan);
        }
    }
#endif
    connect(this, &QRhiWidget::frameSubmitted, this, &Viewport::reportFrame);
    connect(this, &QRhiWidget::renderFailed, this, [this] {
        if (!error_ && graphicsFailed)
            graphicsFailed();
        error_ = true;
    });
}

Viewport::~Viewport()
{
    releaseResources();
    geometryWorkers_.clear();
    geometryWorkers_.waitForDone();
}

void Viewport::prepareWireframe(const std::shared_ptr<const Scene> &scene)
{
    auto &cache = graphics_->cache;
    const auto it = std::ranges::find(cache, scene, &GpuScene::model);
    if (it == cache.end() || it->failed)
        return;
    auto &job = it->wire;
    if (job.cancel)
        return;
    job.cancel = std::make_shared<std::atomic_bool>(false);
    geometryWorkers_.start([this, scene, cancel = job.cancel] {
        std::vector<std::vector<Index>> indices;
        try {
            for (const auto &mesh : scene->meshes) {
                if (*cancel)
                    return;
                indices.push_back(wireIndices(mesh, cancel));
            }
        } catch (const std::exception &error) {
            qWarning() << "Wireframe preparation failed:" << error.what();
            return;
        }
        if (*cancel)
            return;
        QMetaObject::invokeMethod(this, [this, scene, cancel, indices = std::move(indices)]() mutable {
            if (*cancel)
                return;
            for (auto &entry : graphics_->cache) {
                if (entry.model == scene) {
                    entry.wire.ready = std::move(indices);
                    update();
                    break;
                }
            }
        }, Qt::QueuedConnection);
    });
}

void Viewport::releaseResources()
{
    graphics_->release();
    frameReady_ = false;
}

void Viewport::initialize(QRhiCommandBuffer *)
{
    auto &g = *graphics_;
    if (g.rhi != rhi() || !g.bindings) {
        QElapsedTimer timer;
        timer.start();
        g.release();
        error_ = !g.initialize(rhi());
        g.setupMs = timer.nsecsElapsed() / 1e6;
        if (error_ && graphicsFailed)
            graphicsFailed();
    }
    // The automatic target can be remade during resize. Keep the meshes cached.
    if (g.pass != renderTarget()->renderPassDescriptor() || g.samples != renderTarget()->sampleCount()) {
        g.samples = renderTarget()->sampleCount();
        g.pass = renderTarget()->renderPassDescriptor();
        g.pipelines = {};
    }
}

void Viewport::setScene(int side, std::shared_ptr<const Scene> scene, bool keepCamera)
{
    stopCameraAnimation(side);
    views_[side].scene = std::move(scene);
    if (!keepCamera) {
        if (side == active_)
            clearSpaceMouseMotion();
        auto &view = views_[side];
        view.visibility.reset();
        view.center = view.scene ? view.scene->bounds.center() : QVector3D{};
        view.radius = radius(view.scene.get());
        const auto &other = views_[1 - side];
        view.camera = split_ && linked_ && other.scene ? other.camera : Camera{};
    }
    updateNavigationPoints(side);
    if (side == 0 || split_ || !keepCamera)
        constrainCamera(side);
    update();
}
void Viewport::setDisplay(Display mode) { display_ = mode; update(); }

void Viewport::setRenderScale(float scale)
{
    if (scale == renderScale_)
        return;
    renderScale_ = scale;
    resizeColorBuffer();
}

void Viewport::resizeColorBuffer()
{
    if (renderScale_ == 1.0f) {
        setFixedColorBufferSize({});
        return;
    }
    const auto scale = devicePixelRatioF() * renderScale_;
    setFixedColorBufferSize({std::max(1, qRound(width() * scale)), std::max(1, qRound(height() * scale))});
}
void Viewport::setClip(int side, std::optional<Plane> clip)
{
    views_[side].clip = clip;
    ++views_[side].lineRevision;
    update();
}
void Viewport::setContour(int side, std::vector<QVector3D> points)
{
    views_[side].contour = std::move(points);
    ++views_[side].lineRevision;
    update();
}
void Viewport::setMeasureHighlights(int side, std::vector<MeasureHighlight> highlights)
{
    auto &view = views_[side];
    if (highlights.empty() && view.measureHighlights.empty())
        return;
    if (!std::ranges::equal(view.measureHighlights, highlights, {}, &MeasureHighlight::lines, &MeasureHighlight::lines))
        ++view.lineRevision;
    view.measureHighlights = std::move(highlights);
    update();
}

void Viewport::setFaceTargets(int side, std::shared_ptr<const std::vector<FaceTarget>> targets)
{
    auto &view = views_[side];
    if (view.faceTargets == targets)
        return;
    view.faceTargets = std::move(targets);
    view.faceTargetHover.reset();
    ++view.lineRevision;
    update();
}

void Viewport::setFaceTargetHover(int side, std::optional<std::size_t> index)
{
    auto &hover = views_[side].faceTargetHover;
    if (hover != index) {
        hover = index;
        update();
    }
}

std::optional<std::pair<std::size_t, QVector3D>> Viewport::faceTargetAt(int side, Ray ray) const
{
    const auto &view = views_[side];
    if (!view.faceTargets)
        return {};
    std::optional<std::pair<std::size_t, QVector3D>> hit;
    float nearest = std::numeric_limits<float>::max();
    for (std::size_t index = 0; index < view.faceTargets->size(); ++index) {
        const auto &target = (*view.faceTargets)[index];
        const auto facing = QVector3D::dotProduct(ray.direction, target.plane.normal);
        if (facing >= -0.0001f)
            continue;
        const auto distance = -target.plane.distance(ray.origin) / facing;
        if (distance < 0 || distance >= nearest)
            continue;
        const auto point = ray.origin + distance * ray.direction;
        if (view.clip && view.clip->distance(point) > view.radius * 1e-6f)
            continue;
        const auto &polygon = target.polygon;
        const auto inside = [&](std::size_t i) {
            const auto edge = polygon[(i + 1) % polygon.size()] - polygon[i];
            const auto cross = QVector3D::crossProduct(edge, point - polygon[i]);
            return QVector3D::dotProduct(cross, target.plane.normal) >= -view.radius * view.radius * 1e-7f;
        };
        if (std::ranges::all_of(std::views::iota(std::size_t{0}, polygon.size()), inside)) {
            nearest = distance;
            hit = std::pair(index, point);
        }
    }
    return hit;
}

ui::MeasurementInk Viewport::measurementInk(int side, const std::vector<MeasureSource> &sources) const
{
    const auto &view = views_[side];
    const auto axes = screenAxes(view.camera.rotation);
    const auto light = (-0.62f * axes.right + 0.68f * axes.up + 0.39f * axes.towardViewer).normalized();
    const auto halfway = (light + axes.towardViewer).normalized();
    const auto scene = rgbVector(colors_.scene);
    const auto fallback = rgbVector(defaultSurfaceColor_);
    QVector3D sample;
    for (const auto &source : sources) {
        const auto color = showOriginalModelColors_ ? source.color + source.fallbackWeight * fallback : fallback;
        auto normal = source.normal;
        if (QVector3D::dotProduct(normal, axes.towardViewer) < 0)
            normal = -normal;
        const auto facing = std::max(QVector3D::dotProduct(normal, axes.towardViewer), 0.f);
        const auto key = std::max(QVector3D::dotProduct(normal, light), 0.f);
        const auto sheen = 0.09f * std::pow(std::max(QVector3D::dotProduct(normal, halfway), 0.f), 16.f);
        const auto shaded = color * ((0.38f + 0.17f * facing + 0.45f * key) * (1 - sheen))
            + QVector3D(sheen, sheen, sheen);
        sample += display_ == Display::Xray ? shaded * 0.25f + scene * 0.75f : shaded;
    }
    return ui::measurementContrast(sources.empty() ? scene : sample / float(sources.size()));
}
void Viewport::setPicking(std::array<bool, 2> enabled)
{
    if (picking_ == enabled)
        return;
    pickPress_.reset();
    picking_ = enabled;
    clearPickHover();
}

void Viewport::setModelSelection(bool enabled)
{
    if (modelSelection_ == enabled)
        return;
    modelSelection_ = enabled;
    modelHoverSide_ = -1;
    pickPress_.reset();
    update();
}

void Viewport::setModelHover(int side, bool hovered)
{
    if (!modelSelection_ || hovered == (modelHoverSide_ == side))
        return;
    modelHoverSide_ = hovered ? side : -1;
    update();
}

void Viewport::setSplit(bool enabled)
{
    stopSnapping();
    clearSpaceMouseMotion();
    pickPress_.reset();
    clearPickHover();
    split_ = enabled;
    views_[1].content = {};
    if (!split_)
        activate(0);
    constrainCamera(0);
    if (split_)
        constrainCamera(1);
    if (cameraUpdated)
        cameraUpdated();
    update();
}
void Viewport::setLinked(bool enabled)
{
    stopSnapping();
    linked_ = enabled;
    syncCamera(active_);
    if (cameraUpdated)
        cameraUpdated();
    update();
}
void Viewport::setColors(const ui::Colors &colors) { colors_ = colors; update(); }
void Viewport::setDefaultSurfaceColor(QColor color) { defaultSurfaceColor_ = color; update(); }
void Viewport::setShowOriginalModelColors(bool show) { showOriginalModelColors_ = show; update(); }
void Viewport::setVisibility(int side, std::shared_ptr<const InstanceMask> visibility)
{
    if (views_[side].visibility == visibility)
        return;
    views_[side].visibility = std::move(visibility);
    updateNavigationPoints(side);
    update();
}

QQuaternion Viewport::orientation(int side) const
{
    const auto axes = screenAxes(views_[side].camera.rotation);
    return QQuaternion::fromAxes(axes.right, axes.up, axes.towardViewer);
}

void Viewport::orient(int side, QVector3D towardViewer, bool animated)
{
    if (towardViewer.isNull())
        return;
    stopCameraAnimation(side);
    towardViewer.normalize();
    const auto up = std::abs(towardViewer.z()) > 0.999f ? QVector3D(0, towardViewer.z(), 0) : worldUp;
    const auto right = QVector3D::crossProduct(up, towardViewer).normalized();
    const auto correctedUp = QVector3D::crossProduct(towardViewer, right);
    const auto base = screenAxes({});
    const auto reference = QQuaternion::fromAxes(base.right, base.up, base.towardViewer);
    const auto target = QQuaternion::fromAxes(right, correctedUp, towardViewer);
    const auto rotation = (target * reference.conjugated()).normalized();
    if (animated) {
        auto camera = views_[side].camera;
        camera.rotation = rotation;
        animateCamera(side, camera);
        return;
    }
    views_[side].camera.rotation = rotation;
    constrainCamera(side);
    if (cameraUpdated)
        cameraUpdated();
    update();
}
void Viewport::orbitFromCube(QPointF delta)
{
    stopSnapping();
    navigationClock_.start();
    for (int side = 0; side < (split_ ? 2 : 1); ++side) {
        views_[side].camera.rotation = orbitRotation(views_[side].camera.rotation, delta);
        constrainCamera(side);
    }
    if (cameraUpdated)
        cameraUpdated();
    update();
}

void Viewport::orientActive(QVector3D towardViewer)
{
    orient(active_, towardViewer, true);
    if (split_ && linked_)
        orient(1 - active_, towardViewer, true);
}

void Viewport::animateCamera(int side, const Camera &target)
{
    clearPickHover();
    snapFrom_[side] = views_[side].camera;
    snapTo_[side] = target;
    snapAnimations_[side].start();
}

void Viewport::fit(int side, bool animated)
{
    if (side == active_ || (split_ && linked_))
        clearSpaceMouseMotion();
    stopSnapping();
    if (animated) {
        animateCamera(side, {});
        if (split_ && linked_)
            animateCamera(1 - side, {});
        return;
    }
    views_[side].camera = {};
    syncCamera(side);
    if (cameraUpdated)
        cameraUpdated();
    update();
}

void Viewport::updateNavigationPoints(int side)
{
    auto &view = views_[side];
    auto &points = view.navigationPoints;
    points.clear();
    if (!view.scene)
        return;
    const auto &scene = *view.scene;
    std::size_t total = 0;
    for (std::size_t i = 0; i < scene.instances.size(); ++i)
        if (visibleInstance(view.visibility.get(), i))
            total += scene.meshes[scene.instances[i].mesh].triangles.size() / 3;
    if (!total)
        return;

    // Sample the surface once per visible scene, so navigation never scans a mesh.
    constexpr std::size_t maxPoints = 192;
    const auto stride = (total - 1) / maxPoints + 1;
    std::size_t next = 0, first = 0;
    for (std::size_t i = 0; i < scene.instances.size(); ++i) {
        if (!visibleInstance(view.visibility.get(), i))
            continue;
        const auto &instance = scene.instances[i];
        const auto &mesh = scene.meshes[instance.mesh];
        const auto end = first + mesh.triangles.size() / 3;
        for (; next < end; next += stride) {
            const auto at = (next - first) * 3;
            const auto point = (mesh.vertices[mesh.triangles[at]].point()
                + mesh.vertices[mesh.triangles[at + 1]].point()
                + mesh.vertices[mesh.triangles[at + 2]].point()) / 3;
            points.push_back(instance.transform.map(point));
        }
        first = end;
    }
}

void Viewport::constrainCamera(int side)
{
    auto &view = views_[side];
    auto &camera = view.camera;
    camera.zoom = std::clamp(camera.zoom, minZoom, maxZoom);
    if (view.navigationPoints.empty())
        return;

    const auto frame = projectionHalfExtents(paneRect(side), camera.zoom) * 0.97f;
    const auto axes = screenAxes(camera.rotation);
    const auto pan = camera.pan.toVector2D();
    auto closest = pan;
    float distance = std::numeric_limits<float>::infinity();
    const bool clipped = view.clip && std::ranges::any_of(view.navigationPoints, [&](QVector3D point) {
        return view.clip->distance(point) <= 0;
    });
    for (auto point : view.navigationPoints) {
        if (clipped && view.clip->distance(point) > 0)
            continue;
        point = (point - view.center) / view.radius;
        const float x = QVector3D::dotProduct(point, axes.right);
        const float y = QVector3D::dotProduct(point, axes.up);
        const QVector2D candidate(std::clamp(pan.x(), x - frame.x(), x + frame.x()),
                                  std::clamp(pan.y(), y - frame.y(), y + frame.y()));
        const float difference = (candidate - pan).lengthSquared();
        if (difference == 0)
            return;
        if (difference < distance) {
            closest = candidate;
            distance = difference;
        }
    }
    camera.pan = QVector3D(closest, camera.pan.z());
}

void Viewport::syncCamera(int side)
{
    constrainCamera(side);
    if (split_ && linked_) {
        views_[1 - side].camera = views_[side].camera;
        constrainCamera(1 - side);
    }
}
void Viewport::activate(int side)
{
    if (side != active_) {
        clearSpaceMouseMotion();
        active_ = side;
        if (activated)
            activated(side);
    }
}
int Viewport::paneAt(QPointF at) const
{
    return split_ && (width() < stackBelowWidth ? at.y() >= height() / 2 : at.x() >= width() / 2) ? 1 : 0;
}

QRect Viewport::rectangle(int side, QSize pixels) const
{
    if (!split_)
        return {{0, 0}, pixels};
    const bool stacked = width() < stackBelowWidth;
    const int extent = stacked ? pixels.height() : pixels.width();
    const int logicalExtent = stacked ? height() : width();
    const double scale = double(extent) / std::max(1, logicalExtent);
    const int split = qRound((logicalExtent / 2) * scale);
    const int second = std::min(extent, qRound((logicalExtent / 2 + 1) * scale));
    if (stacked)
        return side == 0 ? QRect(0, 0, pixels.width(), split)
                         : QRect(0, second, pixels.width(), extent - second);
    return side == 0 ? QRect(0, 0, split, pixels.height())
                     : QRect(second, 0, extent - second, pixels.height());
}

QPointF Viewport::project(int side, QVector3D point) const
{
    const auto rect = paneRect(side);
    const auto mapped = viewProjection(side, rect).map(point);
    return {rect.x() + (mapped.x() + 1) * rect.width() * 0.5,
            rect.y() + (1 - mapped.y()) * rect.height() * 0.5};
}

void Viewport::setContentRect(int side, QRect rect)
{
    if (views_[side].content != rect) {
        views_[side].content = rect;
        update();
    }
}

QVector2D Viewport::paneHalfExtents(int side, QRect rect) const
{
    const auto &v = views_[side];
    float zoom = v.camera.zoom;
    if (v.content.isValid()) {
        auto span = std::min(v.content.width(), v.content.height());
        const auto other = views_[1 - side].content;
        if (split_ && linked_ && other.isValid())
            span = std::min({span, other.width(), other.height()});
        zoom *= float(span) / std::max(1, std::min(rect.width(), rect.height()));
    }
    return projectionHalfExtents(rect, zoom);
}

float Viewport::pickTolerance(int side) const
{
    const auto &view = views_[side];
    const auto rect = paneRect(side);
    return 16 * view.radius * paneHalfExtents(side, rect).x() / std::max(1, rect.width());
}

QMatrix4x4 Viewport::viewProjection(int side, QRect rect) const
{
    const auto &v = views_[side];
    const auto r = v.radius;
    const auto axes = screenAxes(v.camera.rotation);
    // The pivot depth matters for rotation. Keep the orthographic depth range centered on the scene.
    const auto target = v.center + r * (axes.right * v.camera.pan.x() + axes.up * v.camera.pan.y());
    const auto half = r * paneHalfExtents(side, rect);
    QMatrix4x4 projection, view;
    // Keep the user's camera unchanged when the inspector opens or closes.
    if (v.content.isValid() && rect.isValid())
        projection.translate((2.f * (v.content.x() - rect.x()) + v.content.width()) / rect.width() - 1.f,
                             1.f - (2.f * (v.content.y() - rect.y()) + v.content.height()) / rect.height(), 0.f);
    projection.ortho(-half.x(), half.x(), -half.y(), half.y(), r * 0.001f, r * 8);
    view.lookAt(target + axes.towardViewer * r * 3, target, axes.up);
    return projection * view;
}

Ray Viewport::rayAt(int side, QPointF at) const
{
    const auto rect = rectangle(side, size());
    const auto inv = viewProjection(side, rect).inverted();
    const float x = float(2 * (at.x() - rect.x()) / std::max(rect.width(), 1) - 1);
    const float y = float(1 - 2 * (at.y() - rect.y()) / std::max(rect.height(), 1));
    const auto near = inv.map(QVector3D(x, y, -1));
    return {near, (inv.map(QVector3D(x, y, 1)) - near).normalized()};
}

bool Viewport::event(QEvent *event)
{
    if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove || event->type() == QEvent::Drop) {
        auto *drop = static_cast<QDropEvent *>(event);
        QStringList paths;
        for (const auto &url : drop->mimeData()->urls())
            paths.push_back(url.toLocalFile());
        if (!paths.isEmpty()) {
            drop->acceptProposedAction();
            if (event->type() == QEvent::Drop && filesDropped)
                filesDropped(paneAt(drop->position()), paths);
            return true;
        }
    }
    if (event->type() == QEvent::Leave)
        clearPickHover();
    const auto handled = QRhiWidget::event(event);
    if (event->type() == QEvent::DevicePixelRatioChange)
        resizeColorBuffer();
    return handled;
}

void Viewport::clearPickHover()
{
    const int side = std::exchange(hoverSide_, -1);
    if (side >= 0 && hoverEnded)
        hoverEnded(side);
}

void Viewport::resizeEvent(QResizeEvent *event)
{
    QRhiWidget::resizeEvent(event);
    resizeColorBuffer();
    constrainCamera(0);
    if (split_)
        constrainCamera(1);
    if (cameraUpdated)
        cameraUpdated();
    update();
}

void Viewport::mousePressEvent(QMouseEvent *event)
{
    stopSnapping();
    const int side = paneAt(event->position());
    lastMouse_ = event->position();
    dragSide_ = side;
    pickPress_.reset();
    if (picking_[side] && event->button() == Qt::LeftButton) {
        pickPress_ = lastMouse_;
        return;
    }
    clearPickHover();
    activate(side);
}

void Viewport::mouseMoveEvent(QMouseEvent *event)
{
    const auto at = event->position();
    auto delta = at - lastMouse_;
    lastMouse_ = at;
    const int side = paneAt(at);
    if (!event->buttons()) {
        if (side != hoverSide_)
            clearPickHover();
        if (picking_[side] && faceRequested) {
            hoverSide_ = side;
            faceRequested(side, rayAt(side, at), false);
        }
        return;
    }
    const bool left = event->buttons().testFlag(Qt::LeftButton);
    if (left && pickPress_) {
        delta = at - *pickPress_;
        if (delta.manhattanLength() < QApplication::startDragDistance())
            return;
        pickPress_.reset();
        clearPickHover();
    }
    auto &camera = views_[dragSide_].camera;
    if (event->buttons().testFlag(Qt::MiddleButton) || event->buttons().testFlag(Qt::RightButton)
        || (left && event->modifiers().testFlag(Qt::ShiftModifier))) {
        const auto rect = rectangle(dragSide_, size());
        const auto half = paneHalfExtents(dragSide_, rect);
        camera.pan += QVector3D(float(-2 * delta.x() / std::max(rect.width(), 1)) * half.x(),
                                float(2 * delta.y() / std::max(rect.height(), 1)) * half.y(), 0);
    } else if (left) {
        camera.rotation = orbitRotation(camera.rotation, delta);
    } else {
        return;
    }
    activate(dragSide_);
    cameraChanged();
}

void Viewport::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    const auto start = std::exchange(pickPress_, std::nullopt);
    const auto at = event->position();
    const int side = paneAt(at);
    if (!start || !faceRequested || !rect().contains(at.toPoint()) || side != dragSide_
        || event->modifiers().testFlag(Qt::ShiftModifier)
        || (at - *start).manhattanLength() >= QApplication::startDragDistance())
        return;
    if (modelSelection_ && side != hoverSide_)
        clearPickHover();
    if (!modelSelection_)
        activate(side);
    hoverSide_ = side;
    faceRequested(side, rayAt(side, at), true);
}

void Viewport::wheelEvent(QWheelEvent *event)
{
    pickPress_.reset();
    activate(paneAt(event->position()));
    auto &camera = views_[active_].camera;
    const float delta = event->angleDelta().y() ? event->angleDelta().y() : event->pixelDelta().y();
    camera.zoom *= std::exp(delta * 0.00125f);
    cameraChanged();
}

bool Viewport::isNavigating() const
{
    return snapAnimations_[0].state() == QAbstractAnimation::Running
        || snapAnimations_[1].state() == QAbstractAnimation::Running
        || !spaceMouseSteps_.empty()
        || pendingSpaceMouseZoom_ != 0
        || (navigationClock_.isValid() && navigationClock_.elapsed() < 150);
}

void Viewport::cameraChanged()
{
    clearSpaceMouseMotion();
    stopSnapping();
    navigationClock_.start();
    syncCamera(active_);
    if (cameraUpdated)
        cameraUpdated();
    update();
}

void Viewport::stopSnapping()
{
    for (int side : {0, 1})
        stopCameraAnimation(side);
}

void Viewport::stopCameraAnimation(int side)
{
    snapAnimations_[side].stop();
}

void Viewport::queueSpaceMouseMotion(QVector3D translation, QVector3D rotation)
{
    queueSpaceMouseStep({translation.toVector2D(), rotation, translation.z()});
}

void Viewport::queueSpaceMouseButton(int button)
{
    if (button == 0 || button == 1)
        queueSpaceMouseStep({{}, {}, 0, button == 0 ? 1.0f : -1.0f});
}

void Viewport::setSpaceMouseOptions(int rotationPercent, int zoomPercent, bool legacy)
{
    const float rotation = spaceMouseRotationAt100Percent * rotationPercent / 100;
    const float zoom = spaceMouseZoomAt100Percent * zoomPercent / 100;
    // The first presented frame reapplies settings while input may be queued.
    if (rotation == spaceMouseRotationSpeed_ && zoom == spaceMouseZoomSpeed_ && legacy == legacySpaceMouse_)
        return;
    spaceMouseRotationSpeed_ = rotation;
    spaceMouseZoomSpeed_ = zoom;
    legacySpaceMouse_ = legacy;
    clearSpaceMouseMotion();
}

void Viewport::clearSpaceMouseMotion()
{
    spaceMouseSteps_.clear();
    spaceMouseRotationClock_.invalidate();
    spaceMouseZoomClock_.invalidate();
    recentSpaceMouseRotation_ = 0;
    pendingSpaceMouseZoom_ = 0;
}

void Viewport::queueSpaceMouseStep(SpaceMouseStep step)
{
    if (!views_[active_].scene || error_)
        return;
    if (spaceMouseSteps_.empty()) {
        stopSnapping();
        update();
    }
    // Drop stale reports if rendering stalls so the camera stays responsive.
    constexpr std::size_t queueLimit = 15;
    if (spaceMouseSteps_.size() == queueLimit)
        spaceMouseSteps_.pop_front();
    spaceMouseSteps_.push_back(step);
}

void Viewport::advanceSpaceMouse()
{
    if (spaceMouseSteps_.empty() && pendingSpaceMouseZoom_ == 0)
        return;
    navigationClock_.start();
    auto &camera = views_[active_].camera;
    const auto rotationPressure = [](QVector3D rotation) {
        return std::max({std::abs(rotation.x()), std::abs(rotation.y()), std::abs(rotation.z())});
    };
    float recentRotation = 0;
    if (legacySpaceMouse_) {
        // Older devices often send translation and rotation in separate reports.
        float batchRotation = 0;
        for (const auto &step : spaceMouseSteps_)
            batchRotation = std::max(batchRotation, rotationPressure(step.rotation));
        if (batchRotation >= 0.06f) {
            recentSpaceMouseRotation_ = batchRotation;
            spaceMouseRotationClock_.start();
        }
        if (spaceMouseRotationClock_.isValid())
            recentRotation = recentSpaceMouseRotation_
                * std::clamp((55.0f - spaceMouseRotationClock_.elapsed()) / 30.0f, 0.0f, 1.0f);
    }
    float frameZoom = 0;
    for (const auto &step : spaceMouseSteps_) {
        // Limit over-range reports and keep the screen-space pan speed consistent across zoom levels.
        const auto pan = step.pan / std::max(1.0f, step.pan.length());
        camera.pan += QVector3D(pan * (0.0075f / camera.zoom), 0);
        const float pressure = std::min(std::abs(step.zoomAxis), 1.0f);
        const float deadZone = legacySpaceMouse_ ? 0.045f : 0.018f;
        float zoom = std::max(pressure - deadZone, 0.0f) / (1.0f - deadZone);
        if (legacySpaceMouse_) {
            const float competingAxis = std::min(1.0f,
                std::max({std::abs(step.pan.x()), std::abs(step.pan.y()), recentRotation}));
            // Fade in depth input as it becomes distinguishable from pan or rotation.
            const float start = std::max(deadZone, competingAxis * 0.18f);
            if (const float full = competingAxis * 0.85f; full > start) {
                const float weight = std::clamp((pressure - start) / (full - start), 0.0f, 1.0f);
                zoom *= weight * weight * (3.0f - 2.0f * weight);
            }
        }
        frameZoom += std::copysign(zoom, step.zoomAxis);
        if (step.buttonZoom != 0) {
            const float factor = std::pow(1.0f - 0.1f * step.buttonZoom, -spaceMouseZoomSpeed_);
            camera.zoom = std::clamp(camera.zoom * factor, minZoom, maxZoom);
        }
        if (spaceMouseRotationSpeed_ > 0 && !step.rotation.isNull()) {
            const auto axes = screenAxes(camera.rotation);
            const auto axis = axes.right * step.rotation.x() + axes.up * step.rotation.y()
                + axes.towardViewer * step.rotation.z();
            const auto pivot = axes.right * camera.pan.x() + axes.up * camera.pan.y()
                + axes.towardViewer * camera.pan.z();
            const float degrees = std::min(step.rotation.length(), 2.0f) * spaceMouseRotationSpeed_;
            camera.rotation = (QQuaternion::fromAxisAndAngle(axis, -degrees) * camera.rotation).normalized();
            const auto turned = screenAxes(camera.rotation);
            camera.pan = {QVector3D::dotProduct(pivot, turned.right), QVector3D::dotProduct(pivot, turned.up),
                          QVector3D::dotProduct(pivot, turned.towardViewer)};
        }
    }
    const float zoomStep = (legacySpaceMouse_ ? 0.007f : 0.01f) * spaceMouseZoomSpeed_;
    spaceMouseSteps_.clear();
    // Apply clustered reports over a few frames. Opposite reports cancel outstanding motion.
    pendingSpaceMouseZoom_ = std::clamp(pendingSpaceMouseZoom_ + frameZoom * zoomStep, -0.18f, 0.18f);
    if (pendingSpaceMouseZoom_ != 0) {
        const float elapsed = spaceMouseZoomClock_.isValid()
            ? std::clamp(float(spaceMouseZoomClock_.nsecsElapsed()) * 1.0e-9f, 0.001f, 0.025f) : 0.012f;
        spaceMouseZoomClock_.start();
        const float delta = std::abs(pendingSpaceMouseZoom_) <= 0.0005f ? pendingSpaceMouseZoom_
            : std::clamp(pendingSpaceMouseZoom_ * -std::expm1(-elapsed / 0.018f), -0.06f, 0.06f);
        pendingSpaceMouseZoom_ -= delta;
        camera.zoom = std::clamp(camera.zoom * std::exp(delta), minZoom, maxZoom);
        if (camera.zoom == minZoom || camera.zoom == maxZoom)
            pendingSpaceMouseZoom_ = 0;
    }
    if (pendingSpaceMouseZoom_ == 0)
        spaceMouseZoomClock_.invalidate();
    syncCamera(active_);
    if (cameraUpdated)
        cameraUpdated();
}

void Viewport::render(QRhiCommandBuffer *commands)
{
    if (error_ || width() < 2 || height() < 2)
        return;
    QElapsedTimer frame;
    frame.start();
    auto &g = *graphics_;
    auto *target = renderTarget();
    advanceSpaceMouse();

    auto *updates = g.rhi->nextResourceUpdateBatch();
    if (std::exchange(g.whitePending, false)) {
        QImage white(1, 1, QImage::Format_RGBA8888);
        white.fill(Qt::white);
        updates->uploadTexture(g.white.get(), white);
    }
    for (auto &entry : g.cache)
        if (entry.model != views_[0].scene && entry.model != views_[1].scene)
            entry.stop();
    std::erase_if(g.cache, [&](const auto &entry) {
        return entry.model != views_[0].scene && entry.model != views_[1].scene;
    });
    renderStats_ = {};
    g.transforms.clear();
    g.cache.reserve(2);
    auto &draws = g.draws;
    draws.clear();
    std::array<bool, 2> visible{false,false};
    std::array<double, 2> uploadMs{};
    const auto size = target->pixelSize();
    for (int side = 0; side < (split_ ? 2 : 1); ++side) {
        const auto &view = views_[side];
        if (!view.scene)
            continue;
        auto &scene = g.scene(view.scene, *updates);
        // Never submit an incomplete model as a successful frame. Keep the
        // resources alive until this batch has consumed all pending uploads.
        if (scene.failed) {
            if (!std::exchange(scene.reported, true)) {
                QTimer::singleShot(0, this, [this, side, model = view.scene] {
                    for (auto &entry : graphics_->cache)
                        if (entry.model == model && entry.failed)
                            entry.meshes.clear();
                    if (views_[side].scene == model && modelUploadFailed)
                        modelUploadFailed(side);
                });
            }
            continue;
        }
        uploadMs[side] = scene.uploadMs;
        const auto clip = viewProjection(side, paneRect(side));
        const auto vp = g.rhi->clipSpaceCorrMatrix() * clip;
        if (display_ == Display::Mesh) {
            prepareWireframe(view.scene);
            g.uploadWireframe(scene, *updates);
        }
        const auto axes = screenAxes(view.camera.rotation);
        const auto light = (-0.62f * axes.right + 0.68f * axes.up + 0.39f * axes.towardViewer).normalized();
        const auto modelTint = modelSelection_
            ? rgbVector(modelHoverSide_ == side ? ui::accent : ui::modelSelectionGray)
            : QVector3D(-1, 0, 0);
        const auto uniforms = [&](const QMatrix4x4 &world, bool lit, bool clippable, float opacity, QVector3D tint) {
            Uniform result{};
            const auto mvp = vp * world;
            std::copy_n(mvp.constData(), 16, result.mvp);
            std::copy_n(world.constData(), 16, result.world);
            vector(result.light, light, 0);
            vector(result.view, axes.towardViewer, 0);
            if (clippable && view.clip)
                vector(result.plane, view.clip->normal, -QVector3D::dotProduct(view.clip->normal, view.clip->point));
            vector(result.tint, tint, opacity);
            result.options[0] = lit ? 1.0f : 0.0f;
            result.options[1] = view.radius * 1e-6f;
            vector(result.surface, rgbVector(defaultSurfaceColor_), showOriginalModelColors_ ? 1.f : 0.f);
            return result;
        };
        for (auto &mesh : scene.meshes)
            mesh.visible.clear();
        for (std::size_t n = 0; n < view.scene->instances.size(); ++n) {
            if (!visibleInstance(view.visibility.get(), n))
                continue;
            const auto &instance = view.scene->instances[n];
            auto &mesh = scene.meshes[instance.mesh];
            if (!mesh.vertices || !mesh.triangles)
                continue;
            if (!intersectsFrustum(view.scene->meshes[instance.mesh].bounds, clip * instance.transform)) {
                ++renderStats_.culled;
                continue;
            }
            mesh.visible.push_back(&instance.transform);
            visible[side] = true;
            ++renderStats_.instances;
        }
        const bool xray = display_ == Display::Xray;

        const auto wireStart = draws.size();
        for (std::size_t id = 0; id < scene.meshes.size(); ++id) {
            auto &mesh = scene.meshes[id];
            if (mesh.visible.empty())
                continue;
            if (mesh.visible.size() > 1 && g.instancingAvailable) {
                const int pass = xray ? xrayPass : solidPass;
                if (!g.ensurePipeline(pass, 1)
                    || (textures_ && mesh.uv && !g.ensurePipeline(pass, 3))
                    || (display_ == Display::Mesh && !g.ensurePipeline(wirePass, 1))) {
                    qWarning("Instanced pipeline unavailable. Falling back to individual draws.");
                    g.instancingAvailable = false;
                }
            }
            const auto batch = g.instancingAvailable ? mesh.visible.size() : std::size_t(1);
            for (std::size_t k = 0; k < mesh.visible.size(); k += batch) {
                const auto offset = quint32(g.transforms.size() * sizeof(Graphics::Matrix));
                if (batch > 1)
                    for (auto *matrix : mesh.visible)
                        std::copy_n(matrix->constData(), 16, g.transforms.emplace_back().begin());
                const auto world = batch > 1 ? QMatrix4x4{} : *mesh.visible[k];
                auto values = uniforms(world, true, true, xray ? 0.25f : 1.0f, modelTint);
                values.options[3] = studioLighting_ ? 1.f : 0.f;
                const auto append = [&](Index first, Index count, QRhiShaderResourceBindings *material) {
                    if (!count)
                        return;
                    values.options[2] = material ? 1.f : 0.f;
                    draws.push_back({&mesh, nullptr, xray ? xrayPass : solidPass, side, count, first, false,
                        values, quint32(batch), offset, material});
                    renderStats_.triangles += quint64(count / 3) * batch;
                    renderStats_.textured += material != nullptr;
                };
                Index first = 0;
                if (textures_ && mesh.uv) {
                    for (const auto &range : view.scene->meshes[id].textures) {
                        append(first, range.first - first, nullptr);
                        append(range.first, range.count, g.material(scene, range.image, *updates));
                        first = range.first + range.count;
                    }
                }
                append(first, mesh.indices - first, nullptr);
                if (display_ == Display::Mesh && mesh.edges) {
                    auto ink = uniforms(world, false, true, 1, rgbVector(colors_.wire));
                    if (!modelSelection_)
                        ink.options[0] = -2.0f;
                    draws.push_back({&mesh, nullptr, wirePass, side, mesh.edgeCount, 0, true,
                                     ink, quint32(batch), offset});
                    ++renderStats_.wire;
                }
            }
        }
        if (display_ == Display::Mesh)
            std::stable_partition(draws.begin() + wireStart, draws.end(), [](const Draw &d) { return !d.edges; });
        renderStats_.draws += int(draws.size() - wireStart);
        g.updateLines(side, view, *updates);
        auto &lines = g.lines[side];
        if (lines.buffer) {
            for (std::size_t i = 0; i < lines.targetRanges.size(); ++i) {
                if (QVector3D::dotProduct((*view.faceTargets)[i].plane.normal, axes.towardViewer) <= 0.0001f)
                    continue;
                const auto [first, count] = lines.targetRanges[i];
                const float opacity = view.faceTargetHover == i ? 0.68f : 0.32f;
                draws.push_back({nullptr, &lines, faceTargetPass, side, count, first, false,
                    uniforms({}, false, true, opacity, rgbVector(ui::faceTarget))});
            }
            if (lines.plane)
                draws.push_back({nullptr, &lines, planePass, side, lines.plane, lines.contour,
                    false, uniforms({}, false, false, 0.16f, rgbVector(ui::accent))});
            if (lines.planeOutline)
                draws.push_back({nullptr, &lines, overlayPass, side, lines.planeOutline,
                    lines.contour + lines.plane, false, uniforms({}, false, false, 1, rgbVector(ui::accent))});
            if (lines.contour)
                draws.push_back({nullptr, &lines, overlayPass, side, lines.contour, 0, false,
                    uniforms({}, false, false, 1, rgbVector(ui::accent))});
        }
        if (lines.highlightBuffer) {
            const auto logical = paneRect(side);
            for (std::size_t i = 0; i < lines.highlightRanges.size(); ++i) {
                const auto &[first, count] = lines.highlightRanges[i];
                if (!count)
                    continue;
                const auto &feature = view.measureHighlights[i];
                const auto ink = measurementInk(side, feature.sources);
                for (const bool outline : {true, false}) {
                    const float width = outline ? 5.f : 2.5f;
                    auto values = uniforms({}, false, true, 1, rgbVector(outline ? ink.outline : ink.stroke));
                    values.options[0] = feature.hover ? -1.f : 0.f;
                    values.options[2] = width / std::max(1, logical.width());
                    values.options[3] = width / std::max(1, logical.height());
                    values.surface[3] = width;
                    draws.push_back({nullptr, &lines, highlightPass, side, count, first, false, values});
                }
            }
        }
    }
    const auto bytes = std::int64_t(g.stride) * std::int64_t(draws.size());
    bool ready = bytes <= std::numeric_limits<int>::max() && g.streamInstances(*updates);
    if (ready && bytes > g.uniforms->size()) {
        g.uniforms->setSize(int(bytes));
        ready = g.uniforms->create() && g.bindings->create();
        for (auto &scene : g.cache)
            for (auto &[key, item] : scene.materials)
                if (item.bindings)
                    ready = ready && item.bindings->create();
    }
    if (ready) {
        for (const auto &draw : draws)
            if (!g.ensurePipeline(draw.pipeline, draw.variant())) {
                ready = false;
                break;
            }
    }
    if (ready && !draws.empty()) {
        auto *data = g.uniforms->beginFullDynamicBufferUpdateForCurrentFrame();
        if (data) {
            for (std::size_t i = 0; i < draws.size(); ++i)
                std::memcpy(data + i * g.stride, &draws[i].values, sizeof(Uniform));
            g.uniforms->endFullDynamicBufferUpdateForCurrentFrame();
        } else {
            ready = false;
        }
    }
    const double gpuMs = diagnostics_ ? commands->lastCompletedGpuTime() * 1000 : 0;
    commands->beginPass(target, colors_.scene, {1.0f, 0}, updates);
    if (ready) {
        for (std::size_t i = 0; i < draws.size(); ++i) {
            const auto &draw = draws[i];
            const auto rect = rectangle(draw.side, size);
            if (rect.isEmpty())
                continue;
            commands->setGraphicsPipeline(g.pipelines[draw.variant()][draw.pipeline].get());
            commands->setViewport({float(rect.x()), float(size.height() - rect.y() - rect.height()),
                                   float(rect.width()), float(rect.height())});
            const QRhiCommandBuffer::DynamicOffset offset(0, quint32(i * g.stride));
            commands->setShaderResources(draw.material ? draw.material : g.bindings.get(), 1, &offset);
            if (draw.lines) {
                const auto &buffer = draw.pipeline == highlightPass ? draw.lines->highlightBuffer : draw.lines->buffer;
                const QRhiCommandBuffer::VertexInput input(buffer.get(), 0);
                commands->setVertexInput(0, 1, &input);
                commands->draw(draw.count, 1, draw.first);
            } else {
                std::array<QRhiCommandBuffer::VertexInput, 3> inputs;
                int count = 0;
                inputs[count++] = {draw.mesh->vertices.get(), 0};
                if (draw.material)
                    inputs[count++] = {draw.mesh->uv.get(), 0};
                if (draw.instances > 1)
                    inputs[count++] = {g.instanceBuffer.get(), draw.instanceOffset};
                const auto indices = draw.edges ? draw.mesh->edges.get() : draw.mesh->triangles.get();
                commands->setVertexInput(0, count, inputs.data(), indices, 0, QRhiCommandBuffer::IndexUInt32);
                commands->drawIndexed(draw.count, draw.instances, draw.first);
            }
        }
    }
    commands->endPass();
    if (ready) {
        submitted_ = visible;
        uploadMs_ = uploadMs;
        gpuMs_ = gpuMs;
        submitMs_ = frame.nsecsElapsed() / 1e6;
        frameReady_ = true;
    } else {
        error_ = true;
        if (graphicsFailed)
            graphicsFailed();
    }
}

void Viewport::reportFrame()
{
    if (pendingSpaceMouseZoom_ != 0 && !error_)
        update();
    if (!std::exchange(frameReady_, false) || !presented)
        return;
    for (int side = 0; side < 2; ++side)
        if (submitted_[side])
            presented(side, submitMs_, uploadMs_[side], gpuMs_, graphics_->setupMs);
}
}
