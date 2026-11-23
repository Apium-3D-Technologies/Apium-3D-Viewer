#pragma once

#include "spacemouse.hpp"
#include "viewport.hpp"

#include <QElapsedTimer>
#include <QMainWindow>
#include <QSettings>
#include <QThreadPool>
#include <QTimer>
#include <QTranslator>
#include <array>

namespace apium {

class ViewerWindow final : public QMainWindow {
    Q_OBJECT

public:
    ViewerWindow(QElapsedTimer started, QString report);
    ~ViewerWindow() override;
    void openFiles(const QStringList &files);
    void openSystemFile(const QString &path);

protected:
    void dragEnterEvent(QDragEnterEvent *) override;
    void dropEvent(QDropEvent *) override;

private:
    struct PickRequest { Ray ray; bool commit; std::uint64_t version; };

    struct Document {
        QString path;
        QString pendingPath;
        std::shared_ptr<const Scene> scene;
        std::shared_ptr<const Scene> refinement;
        Cancel cancel;
        std::optional<Plane> basePlane;
        std::optional<PickRequest> pendingPick;
        std::vector<double> frameTimes, gpuTimes;
        QElapsedTimer loadClock;
        QTimer contourTimer, pickTimer, refinementTimer;
        std::uint64_t cutVersion = 0, pickVersion = 0;
        int offset = 0;
        bool flipped = false, firstFrame = false;
        bool pickRunning = false, pickCommitting = false, displayingLoad = false;
        bool cutRunning = false, cutPending = false;
        double firstFrameMs = 0, processFrameMs = 0, importMs = 0, tessellationMs = 0;
        double uploadMs = 0, gpuSetupMs = 0;
    };

    QElapsedTimer started_;
    QString report_;
    QSettings settings_;
    QTranslator translator_, qtTranslator_;
    QThreadPool workers_;
    QTimer reportTimer_;
    std::array<Document, 2> documents_;
    SpaceMouse *mouse_ = nullptr;
    Viewport *view_ = nullptr;
    bool split_ = false, picking_ = false, mouseStarted_ = false;

    void buildUi();
    void setLanguage(const QString &code);
    void setTheme(bool dark);
    void chooseFile(int side);
    void open(int side, const QString &path);
    void applyLoad(int side, const Cancel &token, LoadResult result);
    void applyRefinement(int side);
    void setSplit(bool value);
    void clearCut(int side);
    void axisCut(int axis);
    std::optional<Plane> currentPlane(int side) const;
    void updateCut(int side);
    void computeCut(int side);
    void setPicking(bool value);
    void requestPick(int side, Ray ray, bool commit);
    void computePick(int side);
    void clearHover(int side);
    void presented(int side, double submitMs, double uploadMs, double gpuMs, double gpuSetupMs);
    void writeReport() const;
};

}
