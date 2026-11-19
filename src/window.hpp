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

class QAction;
class QActionGroup;
class QLabel;
class QMenu;
class QSlider;
class QToolBar;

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
        Display display = Display::Solid;
        std::optional<Plane> basePlane;
        std::optional<Statistics> stats;
        std::optional<PickRequest> pendingPick;
        std::vector<double> frameTimes, gpuTimes;
        QElapsedTimer loadClock;
        QTimer contourTimer, pickTimer;
        std::uint64_t cutVersion = 0, pickVersion = 0;
        int offset = 0;
        bool flipped = false, loading = false, firstFrame = false, computingStats = false;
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
    std::array<QLabel *, 2> captions_{};
    QLabel *status_ = nullptr;
    QLabel *stats_ = nullptr;
    QSlider *offset_ = nullptr;
    QToolBar *toolbar_ = nullptr;
    QMenu *fileMenu_ = nullptr, *viewMenu_ = nullptr, *settingsMenu_ = nullptr, *helpMenu_ = nullptr;
    QMenu *displayMenu_ = nullptr, *sectionMenu_ = nullptr, *compareMenu_ = nullptr;
    QMenu *themeMenu_ = nullptr, *languageMenu_ = nullptr;
    QAction *open_ = nullptr, *fit_ = nullptr, *display_ = nullptr, *section_ = nullptr;
    QAction *compare_ = nullptr, *statistics_ = nullptr, *splitAction_ = nullptr, *linkAction_ = nullptr;
    QAction *rightAction_ = nullptr, *pickAction_ = nullptr, *clearAction_ = nullptr, *flipAction_ = nullptr;
    QAction *darkAction_ = nullptr, *lightAction_ = nullptr, *aboutAction_ = nullptr;
    std::array<QAction *, 3> displayActions_{}, axes_{};
    std::array<QAction *, 5> languages_{};
    QString language_;
    QString error_;
    bool dark_ = true, split_ = false, linked_ = true, picking_ = false, mouseStarted_ = false;

    void buildUi();
    void retranslate();
    void setLanguage(const QString &code);
    void setTheme(bool dark);
    void refresh();
    void chooseFile(int side);
    void open(int side, const QString &path);
    void applyLoad(int side, const Cancel &token, LoadResult result);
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
    void computeStats(int side);
    void presented(int side, double submitMs, double uploadMs, double gpuMs, double gpuSetupMs);
    void writeReport() const;
};

}
