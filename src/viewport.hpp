#pragma once

#include "model.hpp"
#include <QColor>
#include <QElapsedTimer>
#include <QQuaternion>
#include <QStringList>
#include <QVector2D>
#include <QWindow>
#include <array>

namespace apium {

enum class Display { Solid, Mesh, Xray };

struct Ray { QVector3D origin, direction; };

class Viewport final : public QWindow {
public:
    explicit Viewport(bool diagnostics);
    ~Viewport() override;

    void setScene(int side, std::shared_ptr<const Scene> scene, bool keepCamera);
    void setDisplay(int side, Display mode);
    void setClip(int side, std::optional<Plane> clip);
    void setContour(int side, std::vector<QVector3D> points);
    void setHover(int side, std::vector<QVector3D> points);
    void setPicking(bool enabled);
    void setSplit(bool enabled);
    void setLinked(bool enabled);
    void setBackground(QColor color);
    void fit(int side);
    void setSpaceMouseMotion(QVector3D translation, QVector3D rotation);
    bool isNavigating() const;
    int activeSide() const { return active_; }

    std::function<void(int)> activated;
    std::function<void(int, Ray, bool)> faceRequested;
    std::function<void(int)> hoverEnded;
    std::function<void(int, double, double, double, double)> presented;
    std::function<void()> graphicsFailed;
    std::function<void(int, const QStringList &)> filesDropped;

protected:
    bool event(QEvent *event) override;
    void exposeEvent(QExposeEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;

private:
    struct Camera {
        QQuaternion rotation;
        QVector2D pan;
        float zoom = 1;
    };

    struct View {
        std::shared_ptr<const Scene> scene;
        // The preview and refined STEP meshes share this camera frame.
        QVector3D center;
        float radius = 1;
        Camera camera;
        Display display = Display::Solid;
        std::optional<Plane> clip;
        std::vector<QVector3D> contour, hover;
        std::uint64_t lineRevision = 0;
    };

    struct Graphics;
    std::unique_ptr<Graphics> graphics_;
    std::array<View, 2> views_;
    QPointF lastMouse_;
    QElapsedTimer navigationClock_, motionClock_;
    QVector3D spaceTranslation_, spaceRotation_;
    QColor background_{32, 32, 32};
    int active_ = 0;
    bool split_ = false;
    bool linked_ = true;
    bool picking_ = false;
    bool error_ = false;
    bool fallbackPending_ = false;
    bool diagnostics_ = false;

    void render();
    void advanceSpaceMouse();
    bool hasSpaceMouseMotion() const;
    void cameraChanged();
    void constrainCamera(int side);
    void syncCamera(int side);
    void activate(int side);
    int sideAt(QPointF point) const;
    QRect rectangle(int side, QSize size) const;
    QMatrix4x4 viewProjection(int side, QRect rect) const;
    Ray rayAt(int side, QPointF point) const;
};
}
