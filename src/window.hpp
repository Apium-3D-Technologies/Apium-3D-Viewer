#pragma once

#include "spacemouse.hpp"
#include "viewport.hpp"
#include "slicer.hpp"

#include <QElapsedTimer>
#include <QMainWindow>
#include <QSettings>
#include <QThreadPool>
#include <QTimer>
#include <QTranslator>
#include <array>

class QBoxLayout;
class QCheckBox;
class QComboBox;
class QFrame;
class QGridLayout;
class QLabel;
class QProgressBar;
class QScrollArea;
class QSlider;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace apium {

namespace ui { class OrientationCube; class Dimension; class OverlayComboBox; }
class CostEstimatorPanel;

class ViewerWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit ViewerWindow(QElapsedTimer started, QString report, QStringList initialFiles = {});
    // Embedders with a known application list can bypass system discovery.
    ViewerWindow(QElapsedTimer started, QString report, std::vector<SlicerApplication> slicers,
                 bool detectInstalled = false);
    ~ViewerWindow() override;
    void openFiles(const QStringList &files);
    void openSystemFile(const QString &path);
    void offerFileAssociationsOnFirstRun();

Q_SIGNALS:
    void modelLoadFailed(int side, const QString &path, const QString &message);
    void modelFramePresented(int side, const QString &path);
    void finalModelFramePresented(int side, const QString &path);

protected:
    void closeEvent(QCloseEvent *) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dropEvent(QDropEvent *) override;
    void changeEvent(QEvent *) override;
    bool eventFilter(QObject *, QEvent *) override;

private:
    enum class Panel { None, Section, Measure, Stats, CostEstimator };
    enum class Pick { None, Section, Align, Measure, Model };
    // The values are stored in settings independently of the dropdown order.
    enum class Resolution { Adaptive = 0, Medium = 1, High = 2, Low = 3, ExtraHigh = 4 };
    enum class Theme { Dark, Light, System };
    struct ModelAction {
        QString slicerId;
    };
    struct PickRequest {
        Ray ray;
        Pick tool;
        float tolerance;
        bool commit;
        std::uint64_t version, hoverVersion;
        MeasureFilter filter = MeasureFilter::Auto;
        std::optional<MeasureFeature> reference;
        std::optional<std::pair<std::size_t, QVector3D>> faceTarget;
    };

    enum class MeasureNotice { None, NoMatch, Incompatible, InvalidCircle };
    struct MeasureState {
        MeasureFilter filter = MeasureFilter::Auto;
        QString unit;
        int decimals = -1;
        MeasureNotice notice = MeasureNotice::None;
        std::optional<MeasureFeature> first, hover;
        std::vector<MeasureFeature> circlePoints;
        std::array<std::optional<MeasureFeature>, 2> completed;
        std::optional<Measurement> result;
        std::optional<Ray> previewRay;
        QMatrix4x4 projection;
    };

    struct Document {
        QString path;
        QString pendingPath, error, uploadError, unitOverride;
        std::shared_ptr<const InstanceMask> visibility;
        MeasureState measure;
        std::optional<Statistics> stats;
        std::size_t visibleCount = 0;
        bool statsRunning = false, statsPending = false, statsFailed = false;
        Cancel statsCancel;
        bool loading = false, preview = false;
        std::shared_ptr<const Scene> scene;
        std::shared_ptr<const Scene> refinement;
        Cancel modelLoad, pendingLoad;
        std::shared_ptr<std::atomic_int> loadProgress;
        Cancel faceTargetCancel;
        std::shared_ptr<const std::vector<FaceTarget>> faceTargets;
        std::optional<Plane> basePlane;
        std::pair<float, float> cutRange{};
        float cutPosition = 0.5f;
        std::optional<PickRequest> pendingPick;
        std::vector<double> frameTimes, gpuTimes;
        QElapsedTimer loadClock, pendingLoadClock;
        QTimer contourTimer, pickTimer, refinementTimer, loadingTimer;
        std::uint64_t cutVersion = 0, pickVersion = 0, hoverVersion = 0, statsVersion = 0;
        bool cutPositiveSide = false, flipped = false, sectionPicking = false, firstFrame = false;
        bool pickRunning = false, pickCommitting = false;
        bool cutRunning = false, cutPending = false;
        double firstFrameMs = 0, processFrameMs = 0, importMs = 0, tessellationMs = 0;
        double uploadMs = 0, gpuSetupMs = 0;
    };

    QElapsedTimer started_;
    QString report_;
    QSettings settings_;
    QTranslator translator_, qtTranslator_;
    QThreadPool workers_;
    QThreadPool statsWorkers_;
    QTimer reportTimer_;
    std::array<Document, 2> documents_;
    SpaceMouse *mouse_ = nullptr;
    Viewport *view_ = nullptr;
    bool split_ = false, mouseStarted_ = false, compact_ = false;
    bool syncingUi_ = false, exporting_ = false;
    bool closeAfterExport_ = false;
    bool settingsOpen_ = false;
    bool sceneFullscreen_ = false, wasMaximized_ = false;
    std::vector<QWidget *> fullscreenVisible_;
    Panel panel_ = Panel::None;
    Pick pick_ = Pick::None;
    Resolution resolution_ = Resolution::Adaptive;
    Display defaultDisplay_ = Display::Solid;
    Theme themeMode_ = Theme::Dark;
    static constexpr int maxDecimalPlaces = 6;
    int decimalPlaces_ = 3;
    std::optional<ModelAction> pendingModelAction_;
    ui::Colors colors_ = ui::dark;
    QColor defaultSurfaceColor_ = ui::accent;
    QString language_ = QStringLiteral("en"), defaultUnit_;
    QString currencyMode_, languageCurrency_ = QStringLiteral("USD");

    QWidget *stage_ = nullptr, *divider_ = nullptr;
    QFrame *toolbar_ = nullptr;
    QFrame *displayTools_ = nullptr;
    QWidget *settingsBackdrop_ = nullptr;
    QScrollArea *settingsOverlay_ = nullptr;
    ui::OrientationCube *cube_ = nullptr;
    QToolButton *unit_ = nullptr;
    QLabel *notice_ = nullptr;
    QTimer noticeTimer_, overlayLayoutTimer_;
    std::array<QToolButton *, 8> tools_{};
    std::array<QScrollArea *, 2> costInspectors_{};
    std::array<CostEstimatorPanel *, 2> costPanels_{};
    std::array<QToolButton *, 3> displayModes_{};
    QToolButton *slicerOverflow_ = nullptr;
    std::vector<SlicerApplication> slicers_;
    bool costEstimatorAvailable_ = false, detectInstalled_ = false;
    void initializeWindow(const QStringList &initialFiles, bool deferred);
    std::atomic_bool cancelDiscovery_ = false;
    bool discoveryPending_ = false;
    void discoverSlicers();
    void restoreShownSlicers();
    void ensureSettings();
    void buildCostPanels();
    void translateSettings();
    void syncSettings();
    void startLoad(int side, const QString &path);
    QStringList shownSlicers_;
    struct SlicerControls {
        QToolButton *tool;
        QWidget *row;
        QLabel *logo;
        QLabel *name;
        QCheckBox *option;
        QToolButton *remove;
    };
    std::vector<SlicerControls> slicerControls_;
    QToolButton *addSlicer_ = nullptr, *manageSlicers_ = nullptr;
    QLabel *settingsTitle_ = nullptr, *settingsVersion_ = nullptr;
    QGridLayout *settingsHeader_ = nullptr;
    QToolButton *settingsClose_ = nullptr;
    QGridLayout *settingsCardsLayout_ = nullptr;
    QGridLayout *slicerSettingsLayout_ = nullptr;
    std::array<QFrame *, 4> settingsCards_{};
    std::array<QLabel *, 4> settingsCardTitles_{};
    int settingsColumns_ = 0;
    QLabel *noInstalledSlicers_ = nullptr;
    std::array<QLabel *, 16> settingLabels_{};
    std::array<QLabel *, 2> spaceMouseValues_{};
    QComboBox *theme_ = nullptr, *locale_ = nullptr, *defaultDisplayControl_ = nullptr, *assumedUnit_ = nullptr, *resolutionControl_ = nullptr;
    QComboBox *decimals_ = nullptr;
    ui::OverlayComboBox *currency_ = nullptr;
    QCheckBox *linked_ = nullptr;
    QCheckBox *legacySpaceMouse_ = nullptr;
    QSlider *spaceMouseRotation_ = nullptr, *spaceMouseZoom_ = nullptr;
    QToolButton *surfaceColorSetting_ = nullptr;
    QToolButton *fileAssociationsButton_ = nullptr;
    QLabel *fileAssociationsLabel_ = nullptr;
    void showFileAssociations();
    struct SectionUi {
        QScrollArea *inspector = nullptr;
        QLabel *title = nullptr, *offsetLabel = nullptr;
        std::array<QToolButton *, 3> axes{};
        QSlider *offset = nullptr;
        QToolButton *select = nullptr, *invert = nullptr, *clear = nullptr;
    };
    std::array<SectionUi, 2> sectionUi_;
    enum Stat { BoxSize, BoxDiagonal, Area, Volume, Parts, CadSolids, CadFaces,
                Meshes, UniqueMeshes, Vertices, Triangles, OpenMeshes, BoundaryEdges,
                MeshesWithErrors, NonManifold, Winding, Degenerate, StatCount };
    struct StatRow {
        QLabel *label = nullptr, *value = nullptr;
        QToolButton *copy = nullptr;
    };
    struct StatsUi {
        QScrollArea *inspector = nullptr;
        QLabel *title = nullptr, *status = nullptr;
        std::array<StatRow, StatCount> rows;
        std::array<QLabel *, 3> headings{};
    };
    std::array<StatsUi, 2> statsUi_;
    struct MeasureUi {
        QScrollArea *inspector = nullptr;
        QLabel *title = nullptr, *target = nullptr, *features = nullptr, *value = nullptr;
        QLabel *filterLabel = nullptr, *unitLabel = nullptr, *decimalsLabel = nullptr;
        QComboBox *filter = nullptr, *unit = nullptr, *decimals = nullptr;
        QToolButton *finish = nullptr, *clear = nullptr;
        QBoxLayout *actions = nullptr;
    };
    std::array<MeasureUi, 2> measureUi_;
    struct PaneUi {
        QFrame *parts = nullptr, *placeholder = nullptr;
        QTreeWidget *tree = nullptr;
        QToolButton *collapse = nullptr, *open = nullptr, *selectModel = nullptr;
        QLabel *identity = nullptr;
        QLabel *partsTitle = nullptr, *status = nullptr;
        QProgressBar *progress = nullptr;
        ui::Dimension *dimension = nullptr;
        bool collapsed = false, partsPending = false;
    };
    std::array<PaneUi, 2> panes_;

    void buildOverlays();
    QScrollArea *makeInspector(const char *name);
    void buildInspectors();
    bool hasVisibleModel() const;
    const SlicerApplication *slicerById(const QString &id) const;
    void chooseSlicer();
    void addSlicerControls(const SlicerApplication &app);
    void sortSlicerControls();
    void setSceneFullscreen(bool enabled);
    void removeCustomSlicer(const QString &id);
    void saveSlicerSettings();
    void updateSlicerRemovalControls();
    void layoutSlicerSettings(int columns);
    void translateSlicerControls();
    void styleSlicerControls();
    void translateUi();
    void styleUi();
    void layoutOverlays();
    void refreshUi();
    void refreshCurrency();
    void refreshDimensions();
    void refreshStats(int side);
    void setPanel(Panel panel);
    void setSettingsOpen(bool open);
    void showNotice(const QString &message);
    void rebuildParts(int side, QTreeWidgetItem *parent = nullptr);
    void refreshParts(int side);
    void togglePartVisibility(int side, const QTreeWidgetItem &item);
    void invalidateStats(int side);
    void updateRenderResolution();
    void computeStats(int side);
    bool sharedUnits() const;
    QString comparisonUnit_;
    QString effectiveUnit(int side) const;
    double displayUnitScale(int side) const;
    QString unitHint(int side) const;
    QString measurementText(int side, MeasureKind kind, double value, bool approximate) const;
    QString measurementFeatureName(const MeasureFeature &feature) const;
    void refreshMeasureUi(int side);
    QString number(double value) const;
    void showUnits();
    void handleFiles(int side, const QStringList &files);
    void setPick(Pick tool);
    Pick pickFor(int side) const;
    void setSectionPicking(int side, bool enabled);
    void invalidatePick(int side);
    bool measurementPending(int side) const;
    void resetMeasurement(int side, bool clearResult = false);
    void completeMeasurement(int side, Measurement result, std::optional<MeasureFeature> second = {});
    void acceptMeasure(int side, MeasureFeature feature);
    void updateMeasurementProjection();
    void updateFaceTargets(int side);
    void resetFaceTargets(int side);
    void acceptFace(int side, Plane plane, Pick tool);
    void updateMeasureLines(int side);

    void buildUi();
    void applySpaceMouseSettings();
    void chooseSurfaceColor();
    QString matchingLanguage(const QStringList &preferences) const;
    void setLanguage(const QString &mode);
    void setTheme(Theme theme);
    void applyTheme();
    void setDisplay(Display mode);
    void chooseFile(int side);
    bool canUseModel(int side, ModelAction action) const;
    void setPendingModelAction(std::optional<ModelAction> action);
    void requestModelAction(ModelAction action);
    void useModel(int side, ModelAction action);
    void chooseExport(int side);
    void open(int side, const QString &path);
    void applyLoad(int side, const Cancel &token, LoadResult result);
    void applyRefinement(int side);
    void setSplit(bool value);
    void clearCut(int side);
    void axisCut(int side, int axis);
    void setCutPlane(int side, Plane plane);
    std::optional<Plane> currentPlane(int side) const;
    void updateCut(int side);
    void computeCut(int side);
    void requestPick(int side, Ray ray, bool commit);
    void computePick(int side);
    void clearHover(int side);
    void presented(int side, double submitMs, double uploadMs, double gpuMs, double gpuSetupMs);
    void writeReport() const;
};

}
