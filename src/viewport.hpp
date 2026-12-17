#pragma once

#include "model.hpp"
#include "ui_colors.hpp"
#include <QColor>
#include <QElapsedTimer>
#include <QThreadPool>
#include <QQuaternion>
#include <QStringList>
#include <QVector2D>
#include <QRhiWidget>
#include <QVariantAnimation>
#include <array>
#include <deque>

namespace apium {

enum class Display { Solid, Mesh, Xray };

inline constexpr float spaceMouseRotationAt100Percent = 1.875f;
inline constexpr float spaceMouseZoomAt100Percent = 4.0f;

struct Ray {
    QVector3D origin, direction;
    bool operator==(const Ray &) const = default;
};

struct MeasureHighlight {
    std::vector<QVector3D> lines;
    std::vector<MeasureSource> sources;
    bool hover = false;
};

class Viewport final : public QRhiWidget {
public:
    explicit Viewport(bool diagnostics);
    ~Viewport() override;

    void setScene(int side, std::shared_ptr<const Scene> scene, bool keepCamera);
    void setDisplay(Display mode);
    void setStudioLighting(bool enabled) { studioLighting_ = enabled; update(); }
    void setTextures(bool enabled) { textures_ = enabled; update(); }
    struct RenderStats {
        int draws = 0, culled = 0, instances = 0, textured = 0, wire = 0;
        quint64 triangles = 0;
    };
    RenderStats renderStats() const { return renderStats_; }
    Display display() const { return display_; }
    void setRenderScale(float scale);
    float renderScale() const { return renderScale_; }
    void setClip(int side, std::optional<Plane> clip);
    void setContour(int side, std::vector<QVector3D> points);
    void setMeasureHighlights(int side, std::vector<MeasureHighlight> highlights);
    void setFaceTargets(int side, std::shared_ptr<const std::vector<FaceTarget>> targets);
    void setFaceTargetHover(int side, std::optional<std::size_t> index);
    std::optional<std::pair<std::size_t, QVector3D>> faceTargetAt(int side, Ray ray) const;
    ui::MeasurementInk measurementInk(int side, const std::vector<MeasureSource> &sources) const;
    void setPicking(std::array<bool, 2> enabled);
    void setModelSelection(bool enabled);
    void setModelHover(int side, bool hovered);
    void setSplit(bool enabled);
    void setContentRect(int side, QRect rect);
    void setLinked(bool enabled);
    void setColors(const ui::Colors &colors);
    void setDefaultSurfaceColor(QColor color);
    void setShowOriginalModelColors(bool show);
    void setVisibility(int side, std::shared_ptr<const InstanceMask> visibility);
    void orient(int side, QVector3D towardViewer, bool animated = false);
    void orientActive(QVector3D towardViewer);
    void orbitFromCube(QPointF delta);
    QQuaternion orientation(int side) const;
    std::optional<Plane> clipPlane(int side) const { return views_[side].clip; }
    void activate(int side);
    QRect paneRect(int side) const { return rectangle(side, size()); }
    int paneAt(QPointF point) const;
    QPointF project(int side, QVector3D point) const;
    QMatrix4x4 paneProjection(int side) const { return viewProjection(side, paneRect(side)); }
    float pickTolerance(int side) const;
    void fit(int side, bool animated = false);
    void queueSpaceMouseMotion(QVector3D translation, QVector3D rotation);
    void queueSpaceMouseButton(int button);
    void setSpaceMouseOptions(int rotationPercent, int zoomPercent, bool legacy);
    void clearSpaceMouseMotion();
    bool isNavigating() const;
    int activeSide() const { return active_; }

    std::function<void(int)> activated;
    std::function<void()> cameraUpdated;
    std::function<void(int, Ray, bool)> faceRequested;
    std::function<void(int)> hoverEnded;
    std::function<void(int, double, double, double, double)> presented;
    std::function<void()> graphicsFailed;
    std::function<void(int)> modelUploadFailed;
    std::function<void(int, const QStringList &)> filesDropped;

protected:
    bool event(QEvent *event) override;
    void initialize(QRhiCommandBuffer *) override;
    void render(QRhiCommandBuffer *) override;
    void releaseResources() override;
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;

private:
    struct Camera {
        QQuaternion rotation;
        QVector3D pan;
        float zoom = 1;
    };

    struct View {
        QRect content;
        std::shared_ptr<const Scene> scene;
        // The preview and refined STEP meshes share this camera frame.
        QVector3D center;
        float radius = 1;
        Camera camera;
        std::optional<Plane> clip;
        std::shared_ptr<const InstanceMask> visibility;
        std::vector<QVector3D> contour;
        std::vector<MeasureHighlight> measureHighlights;
        std::shared_ptr<const std::vector<FaceTarget>> faceTargets;
        std::optional<std::size_t> faceTargetHover;
        std::vector<QVector3D> navigationPoints;
        std::uint64_t lineRevision = 0;
    };

    struct Graphics;
    std::unique_ptr<Graphics> graphics_;
    QThreadPool geometryWorkers_;
    RenderStats renderStats_;
    bool studioLighting_ = false, textures_ = true;
    void prepareWireframe(const std::shared_ptr<const Scene> &scene);
    std::array<View, 2> views_;
    std::array<QVariantAnimation, 2> snapAnimations_;
    std::array<Camera, 2> snapFrom_, snapTo_;
    void animateCamera(int side, const Camera &target);
    void stopCameraAnimation(int side);
    QPointF lastMouse_;
    std::optional<QPointF> pickPress_;
    struct SpaceMouseStep {
        QVector2D pan;
        QVector3D rotation;
        float zoomAxis;
        float buttonZoom = 0;
    };
    QElapsedTimer navigationClock_;
    std::deque<SpaceMouseStep> spaceMouseSteps_;
    QElapsedTimer spaceMouseRotationClock_;
    QElapsedTimer spaceMouseZoomClock_;
    float recentSpaceMouseRotation_ = 0;
    float pendingSpaceMouseZoom_ = 0;
    float spaceMouseRotationSpeed_ = spaceMouseRotationAt100Percent;
    float spaceMouseZoomSpeed_ = spaceMouseZoomAt100Percent;
    bool legacySpaceMouse_ = false;
    ui::Colors colors_ = ui::dark;
    QColor defaultSurfaceColor_ = ui::accent;
    bool showOriginalModelColors_ = false;
    Display display_ = Display::Solid;
    int active_ = 0;
    bool split_ = false;
    bool linked_ = true;
    std::array<bool, 2> picking_{};
    bool modelSelection_ = false;
    int modelHoverSide_ = -1;
    int hoverSide_ = -1, dragSide_ = 0;
    bool error_ = false;
    bool diagnostics_ = false;
    bool frameReady_ = false;
    std::array<bool, 2> submitted_{};
    std::array<double, 2> uploadMs_{};
    double submitMs_ = 0, gpuMs_ = 0;
    float renderScale_ = 1.0f;

    void reportFrame();
    void resizeColorBuffer();
    void clearPickHover();
    void advanceSpaceMouse();
    void queueSpaceMouseStep(SpaceMouseStep step);
    void cameraChanged();
    void stopSnapping();
    void constrainCamera(int side);
    void updateNavigationPoints(int side);
    void syncCamera(int side);
    QRect rectangle(int side, QSize size) const;
    QVector2D paneHalfExtents(int side, QRect rect) const;
    QMatrix4x4 viewProjection(int side, QRect rect) const;
    Ray rayAt(int side, QPointF point) const;
};
}
