#include "viewport.hpp"

#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QMouseEvent>
#include <QMimeData>
#include <QOffscreenSurface>
#include <QPlatformSurfaceEvent>
#include <QTimer>
#include <QUrl>
#if defined(Q_OS_LINUX) && QT_CONFIG(vulkan)
#include <QVulkanInstance>
#endif
#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>

namespace apium {
namespace {

const QVector3D defaultView = QVector3D(1, -1, 0.72f).normalized();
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

QVector2D projectionHalfExtents(QRect rect, float zoom)
{
    const float aspect = float(std::max(rect.width(), 1)) / std::max(rect.height(), 1);
    const float half = 1.0f / (0.88f * zoom);
    return {half * std::max(1.0f, aspect), half * std::max(1.0f, 1 / aspect)};
}
const QVector3D defaultLight = QVector3D(-0.35f, -0.45f, 0.82f).normalized();
constexpr int solidPass = 0;
constexpr int xrayPass = 1;
constexpr int wirePass = 2;
constexpr int overlayPass = 3;

struct alignas(16) Uniform {
    float mvp[16];
    float world[16];
    float light[4];
    float view[4];
    float plane[4];
    float tint[4];
    float options[4];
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

void vector(float *p, QVector3D value, float w)
{
    p[0] = value.x();
    p[1] = value.y();
    p[2] = value.z();
    p[3] = w;
}

std::unique_ptr<QRhiBuffer> upload(QRhi &rhi, QRhiResourceUpdateBatch &updates,
                                    QRhiBuffer::UsageFlag usage, const void *data, int size)
{
    if (!size)
        return {};
    std::unique_ptr<QRhiBuffer> buffer(rhi.newBuffer(QRhiBuffer::Immutable, usage, size));
    if (!buffer->create())
        return {};
    updates.uploadStaticBuffer(buffer.get(), data);
    return buffer;
}

struct GpuMesh {
    std::unique_ptr<QRhiBuffer> vertices, triangles, edges;
    quint32 indices = 0;
    quint32 edgeCount = 0;
};

struct GpuScene {
    std::shared_ptr<const Scene> model;
    std::vector<GpuMesh> meshes;
    double uploadMs = 0;
};

struct GpuLines {
    std::vector<Vertex> vertices;
    std::unique_ptr<QRhiBuffer> buffer;
    quint32 contour = 0;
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
};
}

struct Viewport::Graphics {
#if defined(Q_OS_LINUX) && QT_CONFIG(vulkan)
    std::unique_ptr<QVulkanInstance> vulkan;
#endif
    std::unique_ptr<QOffscreenSurface> fallback;
    std::unique_ptr<QRhi> rhi;
    std::unique_ptr<QRhiRenderBuffer> depth;
    std::unique_ptr<QRhiRenderPassDescriptor> pass;
    std::unique_ptr<QRhiSwapChain> swap;
    std::unique_ptr<QRhiBuffer> uniforms;
    std::unique_ptr<QRhiShaderResourceBindings> bindings;
    std::array<std::unique_ptr<QRhiGraphicsPipeline>, 4> pipelines;
    QShader vertexShader, fragmentShader;
    std::vector<GpuScene> cache;
    std::array<GpuLines, 2> lines;
    std::vector<Draw> draws;
    int stride = 0;
    bool needsResize = true;
    double setupMs = 0;

    void release()
    {
        cache.clear();
        lines = {};
        pipelines = {};
        bindings.reset();
        uniforms.reset();
        swap.reset();
        pass.reset();
        depth.reset();
        rhi.reset();
        fallback.reset();
        needsResize = true;
    }

    bool initialize(Viewport &window)
    {
        const auto flags = window.diagnostics_ ? QRhi::Flags(QRhi::EnableTimestamps) : QRhi::Flags();
#ifdef Q_OS_WIN
        QRhiD3D11InitParams parameters;
        rhi.reset(QRhi::create(QRhi::D3D11, &parameters, flags));
        if (!rhi)
            rhi.reset(QRhi::create(QRhi::D3D11, &parameters, flags | QRhi::PreferSoftwareRenderer));
#elif defined(Q_OS_MACOS) && QT_CONFIG(metal)
        QRhiMetalInitParams parameters;
        rhi.reset(QRhi::create(QRhi::Metal, &parameters, flags));
#else
#if defined(Q_OS_LINUX) && QT_CONFIG(vulkan)
        if (window.surfaceType() == QSurface::VulkanSurface) {
            QRhiVulkanInitParams parameters;
            parameters.inst = vulkan.get();
            parameters.window = &window;
            rhi.reset(QRhi::create(QRhi::Vulkan, &parameters, flags));
        }
#endif
#if QT_CONFIG(opengl)
        if (window.surfaceType() == QSurface::OpenGLSurface) {
            fallback.reset(QRhiGles2InitParams::newFallbackSurface());
            QRhiGles2InitParams parameters;
            parameters.fallbackSurface = fallback.get();
            parameters.window = &window;
            rhi.reset(QRhi::create(QRhi::OpenGLES2, &parameters, flags));
        }
#endif
#endif
        if (!rhi)
            return false;
        swap.reset(rhi->newSwapChain());
        swap->setWindow(&window);
        depth.reset(rhi->newRenderBuffer(QRhiRenderBuffer::DepthStencil, {}, 1,
                                         QRhiRenderBuffer::UsedWithSwapChainOnly));
        swap->setDepthStencil(depth.get());
        pass.reset(swap->newCompatibleRenderPassDescriptor());
        swap->setRenderPassDescriptor(pass.get());
        stride = rhi->ubufAligned(sizeof(Uniform));
        uniforms.reset(rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, stride * 64));
        if (!uniforms->create())
            return false;
        bindings.reset(rhi->newShaderResourceBindings());
        bindings->setBindings({QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            uniforms.get(), sizeof(Uniform))});
        if (!bindings->create())
            return false;

        return true;
    }

    bool ensurePipeline(int i)
    {
        auto &pipeline = pipelines[i];
        if (pipeline)
            return true;
        if (!vertexShader.isValid())
            vertexShader = shader(QStringLiteral(":/shaders/model.vert.qsb"));
        if (!fragmentShader.isValid())
            fragmentShader = shader(QStringLiteral(":/shaders/model.frag.qsb"));
        if (!vertexShader.isValid() || !fragmentShader.isValid())
            return false;
        QRhiVertexInputLayout layout;
        layout.setBindings({{sizeof(Vertex)}});
        layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0},
                              {0, 1, QRhiVertexInputAttribute::UNormByte4, offsetof(Vertex, color)}});
        auto candidate = std::unique_ptr<QRhiGraphicsPipeline>(rhi->newGraphicsPipeline());
        candidate->setShaderStages({{QRhiShaderStage::Vertex, vertexShader},
                                    {QRhiShaderStage::Fragment, fragmentShader}});
        candidate->setVertexInputLayout(layout);
        candidate->setShaderResourceBindings(bindings.get());
        candidate->setRenderPassDescriptor(pass.get());
        candidate->setCullMode(QRhiGraphicsPipeline::None);
        candidate->setDepthTest(i == solidPass || i == wirePass);
        candidate->setDepthWrite(i == solidPass);
        candidate->setDepthOp(QRhiGraphicsPipeline::LessOrEqual);
        if (i >= wirePass)
            candidate->setTopology(QRhiGraphicsPipeline::Lines);
        if (i == xrayPass) {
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
            gpu.vertices = upload(*rhi, updates, QRhiBuffer::VertexBuffer, mesh.vertices.data(),
                                  int(mesh.vertices.size() * sizeof(Vertex)));
            gpu.triangles = upload(*rhi, updates, QRhiBuffer::IndexBuffer, mesh.triangles.data(),
                                   int(mesh.triangles.size() * sizeof(Index)));
            gpu.indices = quint32(mesh.triangles.size());
        }
        entry.uploadMs = uploadTimer.nsecsElapsed() / 1e6;
        return entry;
    }

    void ensureEdges(GpuMesh &gpu, const Mesh &mesh, QRhiResourceUpdateBatch &updates)
    {
        if (gpu.edges)
            return;
        std::vector<Index> edges;
        edges.reserve(mesh.triangles.size() * 2);
        for (std::size_t j = 0; j < mesh.triangles.size(); j += 3) {
            const auto *t = mesh.triangles.data() + j;
            edges.insert(edges.end(), {t[0],t[1],t[1],t[2],t[2],t[0]});
        }
        gpu.edgeCount = quint32(edges.size());
        gpu.edges = upload(*rhi, updates, QRhiBuffer::IndexBuffer, edges.data(), int(edges.size() * sizeof(Index)));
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
        append(view.hover);
        gpu.buffer = upload(*rhi, updates, QRhiBuffer::VertexBuffer, gpu.vertices.data(),
                            int(gpu.vertices.size() * sizeof(Vertex)));
    }
};

Viewport::Viewport(bool diagnostics) : graphics_(std::make_unique<Graphics>()), diagnostics_(diagnostics)
{
#ifdef Q_OS_WIN
    setSurfaceType(Direct3DSurface);
#elif defined(Q_OS_MACOS)
    setSurfaceType(MetalSurface);
#else
    setSurfaceType(OpenGLSurface);
#if defined(Q_OS_LINUX) && QT_CONFIG(vulkan)
    if (!qEnvironmentVariableIsSet("APIUM_OPENGL")) {
        graphics_->vulkan = std::make_unique<QVulkanInstance>();
        if (graphics_->vulkan->create()) {
            setSurfaceType(VulkanSurface);
            setVulkanInstance(graphics_->vulkan.get());
        }
    }
#endif
#endif
}

Viewport::~Viewport() { graphics_->release(); destroy(); }

void Viewport::setScene(int side, std::shared_ptr<const Scene> scene, bool keepCamera)
{
    views_[side].scene = std::move(scene);
    if (!keepCamera) {
        auto &view = views_[side];
        view.center = view.scene ? view.scene->bounds.center() : QVector3D{};
        view.radius = radius(view.scene.get());
        const auto &other = views_[1 - side];
        view.camera = split_ && linked_ && other.scene ? other.camera : Camera{};
    }
    constrainCamera(side);
    requestUpdate();
}
void Viewport::setDisplay(int side, Display mode) { views_[side].display = mode; requestUpdate(); }
void Viewport::setClip(int side, std::optional<Plane> clip) { views_[side].clip = clip; requestUpdate(); }
void Viewport::setContour(int side, std::vector<QVector3D> points)
{
    views_[side].contour = std::move(points);
    ++views_[side].lineRevision;
    requestUpdate();
}
void Viewport::setHover(int side, std::vector<QVector3D> points)
{
    views_[side].hover = std::move(points);
    ++views_[side].lineRevision;
    requestUpdate();
}
void Viewport::setPicking(bool enabled)
{
    picking_ = enabled;
    setCursor(enabled ? Qt::CrossCursor : Qt::ArrowCursor);
}
void Viewport::setSplit(bool enabled)
{
    split_ = enabled;
    if (!split_)
        activate(0);
    constrainCamera(0);
    constrainCamera(1);
    requestUpdate();
}
void Viewport::setLinked(bool enabled)
{
    linked_ = enabled;
    syncCamera(active_);
    requestUpdate();
}
void Viewport::setBackground(QColor color) { background_ = color; requestUpdate(); }
void Viewport::fit(int side) { views_[side].camera = {}; syncCamera(side); requestUpdate(); }

void Viewport::constrainCamera(int side)
{
    auto &view = views_[side];
    auto &camera = view.camera;
    camera.zoom = std::clamp(camera.zoom, minZoom, maxZoom);
    if (!view.scene)
        return;

    const auto frame = projectionHalfExtents(rectangle(side, size()), camera.zoom);
    // Leave room to inspect the model near the viewport edges at any angle.
    // A rotating AABB must not pull the pan back toward the center.
    const float x = frame.x() + 0.85f;
    const float y = frame.y() + 0.85f;
    camera.pan = {std::clamp(camera.pan.x(), -x, x), std::clamp(camera.pan.y(), -y, y)};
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
        active_ = side;
        if (activated)
            activated(side);
    }
}
int Viewport::sideAt(QPointF at) const { return split_ && at.x() >= width() / 2 ? 1 : 0; }
QRect Viewport::rectangle(int side, QSize size) const
{
    if (!split_)
        return {{0, 0}, size};
    const int half = size.width() / 2;
    return side == 0 ? QRect(0, 0, half, size.height())
                     : QRect(half + 1, 0, std::max(0, size.width() - half - 1), size.height());
}

QMatrix4x4 Viewport::viewProjection(int side, QRect rect) const
{
    const auto &v = views_[side];
    const auto r = v.radius;
    const auto axes = screenAxes(v.camera.rotation);
    const auto target = v.center + r * (axes.right * v.camera.pan.x() + axes.up * v.camera.pan.y());
    const auto half = r * projectionHalfExtents(rect, v.camera.zoom);
    QMatrix4x4 projection, view;
    projection.ortho(-half.x(), half.x(), -half.y(), half.y(), r * 0.001f, r * 8);
    view.lookAt(target + axes.towardViewer * r * 3, target, axes.up);
    return projection * view;
}

Ray Viewport::rayAt(int side, QPointF at) const
{
    const auto rect = rectangle(side, size());
    const auto inv = viewProjection(side, rect).inverted();
    const float x = float(2 * (at.x() - rect.x()) / std::max(rect.width(), 1) - 1);
    const float y = float(1 - 2 * at.y() / std::max(rect.height(), 1));
    const auto near = inv.map(QVector3D(x, y, -1));
    return {near, (inv.map(QVector3D(x, y, 1)) - near).normalized()};
}

bool Viewport::event(QEvent *event)
{
    if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove || event->type() == QEvent::Drop) {
        auto *drop = static_cast<QDropEvent *>(event);
        QStringList paths;
        for (const auto &url : drop->mimeData()->urls())
            if (url.isLocalFile())
                paths.push_back(url.toLocalFile());
        if (!paths.isEmpty()) {
            drop->acceptProposedAction();
            if (event->type() == QEvent::Drop && filesDropped)
                filesDropped(sideAt(drop->position()), paths);
            return true;
        }
    }
    if (event->type() == QEvent::UpdateRequest) {
        render();
        return true;
    }
    if (event->type() == QEvent::PlatformSurface && graphics_ &&
        static_cast<QPlatformSurfaceEvent *>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
        graphics_->release();
    if (event->type() == QEvent::Leave && hoverEnded)
        hoverEnded(active_);
    return QWindow::event(event);
}

void Viewport::exposeEvent(QExposeEvent *) { if (isExposed()) requestUpdate(); }
void Viewport::resizeEvent(QResizeEvent *)
{
    constrainCamera(0);
    constrainCamera(1);
    requestUpdate();
}

void Viewport::mousePressEvent(QMouseEvent *event)
{
    activate(sideAt(event->position()));
    lastMouse_ = event->position();
    if (picking_ && event->button() == Qt::LeftButton && faceRequested)
        faceRequested(active_, rayAt(active_, lastMouse_), true);
}

void Viewport::mouseMoveEvent(QMouseEvent *event)
{
    const auto at = event->position();
    const auto delta = at - lastMouse_;
    lastMouse_ = at;
    auto &camera = views_[active_].camera;
    if (picking_ && !event->buttons()) {
        const int side = sideAt(at);
        if (side != active_ && hoverEnded)
            hoverEnded(active_);
        activate(side);
        if (faceRequested)
            faceRequested(side, rayAt(side, at), false);
        return;
    }
    if (picking_ && event->buttons().testFlag(Qt::LeftButton))
        return;
    if (event->buttons().testFlag(Qt::LeftButton)) {
        const auto yaw = QQuaternion::fromAxisAndAngle(worldUp, float(-delta.x() * 0.4));
        const auto turned = yaw * camera.rotation;
        const auto axes = screenAxes(turned);
        const auto horizontal = QVector3D::crossProduct(worldUp, axes.towardViewer);
        const float elevation = std::atan2(axes.towardViewer.z(), horizontal.length())
                                * 180.0f / std::numbers::pi_v<float>;
        const float pitch = elevation - std::clamp(elevation + float(delta.y() * 0.4), -89.5f, 89.5f);
        const auto right = horizontal.lengthSquared() > 1e-8f ? horizontal.normalized() : axes.right;
        camera.rotation = (QQuaternion::fromAxisAndAngle(right, pitch) * turned).normalized();
    } else if (event->buttons().testFlag(Qt::MiddleButton) || event->buttons().testFlag(Qt::RightButton)) {
        const auto rect = rectangle(active_, size());
        const auto half = projectionHalfExtents(rect, camera.zoom);
        camera.pan += QVector2D(float(-2 * delta.x() / std::max(rect.width(), 1)) * half.x(),
                                float(2 * delta.y() / std::max(rect.height(), 1)) * half.y());
    } else {
        return;
    }
    cameraChanged();
}

void Viewport::wheelEvent(QWheelEvent *event)
{
    activate(sideAt(event->position()));
    auto &camera = views_[active_].camera;
    const float delta = event->angleDelta().y() ? event->angleDelta().y() : event->pixelDelta().y();
    camera.zoom *= std::exp(delta * 0.00125f);
    cameraChanged();
}

bool Viewport::hasSpaceMouseMotion() const
{
    return !spaceTranslation_.isNull() || !spaceRotation_.isNull();
}

bool Viewport::isNavigating() const
{
    return (hasSpaceMouseMotion() && views_[active_].scene)
        || (navigationClock_.isValid() && navigationClock_.elapsed() < 150);
}

void Viewport::cameraChanged()
{
    navigationClock_.start();
    syncCamera(active_);
    requestUpdate();
}

void Viewport::setSpaceMouseMotion(QVector3D translation, QVector3D rotation)
{
    const bool wasMoving = hasSpaceMouseMotion();
    spaceTranslation_ = translation;
    spaceRotation_ = rotation;
    if (!hasSpaceMouseMotion()) {
        motionClock_.invalidate();
        return;
    }
    if (!wasMoving)
        motionClock_.start();
    requestUpdate();
}

void Viewport::advanceSpaceMouse()
{
    if (!hasSpaceMouseMotion() || !views_[active_].scene)
        return;
    const float seconds = motionClock_.isValid()
        ? std::min(float(motionClock_.nsecsElapsed()) * 1e-9f, 0.05f) : 0.0f;
    motionClock_.start();
    navigationClock_.start();
    const auto translation = spaceTranslation_ * seconds;
    const auto rotation = spaceRotation_ * seconds;
    auto &camera = views_[active_].camera;
    camera.pan -= translation.toVector2D() / camera.zoom;
    camera.zoom *= std::exp(translation.z());
    if (!rotation.isNull()) {
        const auto axes = screenAxes(camera.rotation);
        const auto axis = axes.right * rotation.x() + axes.up * rotation.y() + axes.towardViewer * rotation.z();
        camera.rotation = (QQuaternion::fromAxisAndAngle(axis, -rotation.length()) * camera.rotation).normalized();
    }
    syncCamera(active_);
}

void Viewport::render()
{
    if (!isExposed() || error_ || fallbackPending_ || width() < 2 || height() < 2)
        return;
    QElapsedTimer frame;
    frame.start();
    auto &g = *graphics_;
    const bool initializing = !g.rhi;
    if (initializing && !g.initialize(*this)) {
        g.release();
#if QT_CONFIG(opengl)
        if (surfaceType() == VulkanSurface) {
            fallbackPending_ = true;
            QTimer::singleShot(0, this, [this] {
                destroy();
#if defined(Q_OS_LINUX) && QT_CONFIG(vulkan)
                setVulkanInstance(nullptr);
#endif
                setSurfaceType(OpenGLSurface);
                fallbackPending_ = false;
                create();
                requestUpdate();
            });
            return;
        }
#endif
        error_ = true;
        if (graphicsFailed)
            graphicsFailed();
        return;
    }
    if (g.needsResize || g.swap->currentPixelSize() != g.swap->surfacePixelSize()) {
        g.needsResize = !g.swap->createOrResize();
        if (g.needsResize)
            return;
    }
    if (initializing)
        g.setupMs = frame.nsecsElapsed() / 1e6;
    const auto result = g.rhi->beginFrame(g.swap.get());
    if (result == QRhi::FrameOpSwapChainOutOfDate) {
        g.needsResize = true;
        requestUpdate();
        return;
    }
    if (result == QRhi::FrameOpDeviceLost) {
        g.release();
        requestUpdate();
        return;
    }
    if (result != QRhi::FrameOpSuccess) {
        if (hasSpaceMouseMotion())
            requestUpdate();
        return;
    }

    advanceSpaceMouse();

    auto *updates = g.rhi->nextResourceUpdateBatch();
    std::erase_if(g.cache, [&](const auto &entry) {
        return entry.model != views_[0].scene && (!split_ || entry.model != views_[1].scene);
    });
    g.cache.reserve(2);
    auto &draws = g.draws;
    draws.clear();
    std::array<bool, 2> visible{false,false};
    std::array<double, 2> uploadMs{};
    const auto size = g.swap->currentPixelSize();
    for (int side = 0; side < (split_ ? 2 : 1); ++side) {
        const auto &view = views_[side];
        if (!view.scene)
            continue;
        auto &scene = g.scene(view.scene, *updates);
        uploadMs[side] = scene.uploadMs;
        const auto vp = g.rhi->clipSpaceCorrMatrix() * viewProjection(side, rectangle(side, size));
        const auto light = view.camera.rotation.rotatedVector(defaultLight);
        const auto direction = view.camera.rotation.rotatedVector(defaultView);
        const auto uniforms = [&](const QMatrix4x4 &world, bool lit, bool clippable, float opacity, QVector3D tint) {
            Uniform result{};
            const auto mvp = vp * world;
            std::copy_n(mvp.constData(), 16, result.mvp);
            std::copy_n(world.constData(), 16, result.world);
            vector(result.light, light, 0);
            vector(result.view, direction, 0);
            if (clippable && view.clip)
                vector(result.plane, view.clip->normal, -QVector3D::dotProduct(view.clip->normal, view.clip->point));
            vector(result.tint, tint, opacity);
            result.options[0] = lit ? 1.0f : 0.0f;
            result.options[1] = view.radius * 1e-6f;
            return result;
        };
        for (const auto &instance : view.scene->instances) {
            auto &mesh = scene.meshes[instance.mesh];
            if (!mesh.vertices || !mesh.triangles)
                continue;
            visible[side] = true;
            const bool xray = view.display == Display::Xray;
            draws.push_back({&mesh, nullptr, xray ? xrayPass : solidPass, side, mesh.indices, 0, false,
                uniforms(instance.transform, true, true, xray ? 0.19f : 1.0f, {-1,0,0})});
        }
        if (view.display != Display::Solid) {
            const bool xray = view.display == Display::Xray;
            const QVector3D ink = background_.lightness() > 128 ? QVector3D(0.20f,0.16f,0.17f)
                                                               : QVector3D(0.93f,0.75f,0.70f);
            for (const auto &instance : view.scene->instances) {
                auto &mesh = scene.meshes[instance.mesh];
                if (!mesh.vertices)
                    continue;
                g.ensureEdges(mesh, view.scene->meshes[instance.mesh], *updates);
                if (mesh.edges)
                    draws.push_back({&mesh, nullptr, xray ? overlayPass : wirePass, side, mesh.edgeCount, 0, true,
                        uniforms(instance.transform, false, true, 1, ink)});
            }
        }
        g.updateLines(side, view, *updates);
        auto &lines = g.lines[side];
        if (lines.buffer) {
            if (lines.contour)
                draws.push_back({nullptr, &lines, overlayPass, side, lines.contour, 0, false,
                    uniforms({}, false, false, 1, {0.96f,0.55f,0.16f})});
            if (lines.vertices.size() > lines.contour)
                draws.push_back({nullptr, &lines, overlayPass, side, quint32(lines.vertices.size()) - lines.contour,
                    lines.contour, false, uniforms({}, false, false, 1, {0.18f,0.74f,0.98f})});
        }
    }
    const auto bytes = std::int64_t(g.stride) * std::int64_t(draws.size());
    bool ready = bytes <= std::numeric_limits<int>::max();
    if (ready && bytes > g.uniforms->size()) {
        g.uniforms->setSize(int(bytes));
        ready = g.uniforms->create() && g.bindings->create();
    }
    if (ready) {
        for (const auto &draw : draws)
            if (!g.ensurePipeline(draw.pipeline)) {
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
    auto *commands = g.swap->currentFrameCommandBuffer();
    const double gpuMs = diagnostics_ ? commands->lastCompletedGpuTime() * 1000 : 0;
    commands->beginPass(g.swap->currentFrameRenderTarget(), background_, {1.0f, 0}, updates);
    if (ready) {
        for (std::size_t i = 0; i < draws.size(); ++i) {
            const auto &draw = draws[i];
            const auto rect = rectangle(draw.side, size);
            if (rect.isEmpty())
                continue;
            commands->setGraphicsPipeline(g.pipelines[draw.pipeline].get());
            commands->setViewport({float(rect.x()), 0, float(rect.width()), float(rect.height())});
            const QRhiCommandBuffer::DynamicOffset offset(0, quint32(i * g.stride));
            commands->setShaderResources(g.bindings.get(), 1, &offset);
            if (draw.lines) {
                const QRhiCommandBuffer::VertexInput input(draw.lines->buffer.get(), 0);
                commands->setVertexInput(0, 1, &input);
                commands->draw(draw.count, 1, draw.first);
            } else {
                const QRhiCommandBuffer::VertexInput input(draw.mesh->vertices.get(), 0);
                commands->setVertexInput(0, 1, &input,
                    draw.edges ? draw.mesh->edges.get() : draw.mesh->triangles.get(), 0, QRhiCommandBuffer::IndexUInt32);
                commands->drawIndexed(draw.count);
            }
        }
    }
    commands->endPass();
    if (g.rhi->endFrame(g.swap.get()) == QRhi::FrameOpSuccess && ready && presented) {
        for (int side = 0; side < 2; ++side)
            if (visible[side])
                presented(side, frame.nsecsElapsed() / 1e6, uploadMs[side], gpuMs, g.setupMs);
    } else if (!ready && !error_) {
        error_ = true;
        if (graphicsFailed)
            graphicsFailed();
    }
    if (hasSpaceMouseMotion() && views_[active_].scene)
        requestUpdate();
}
}
