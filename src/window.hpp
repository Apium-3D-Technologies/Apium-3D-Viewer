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
class QScrollArea;
class QSlider;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace apium {

namespace ui { class OrientationCube; class Dimension; }

class ViewerWindow final : public QMainWindow {
    Q_OBJECT

public:
    ViewerWindow(QElapsedTimer started, QString report);
    ~ViewerWindow() override;
    void openFiles(const QStringList &files);
    void openSystemFile(const QString &path);

Q_SIGNALS:
    void modelLoadFailed(int side, const QString &path, const QString &message);
    void modelFramePresented(int side, const QString &path);

protected:
    void dragEnterEvent(QDragEnterEvent *) override;
    void dropEvent(QDropEvent *) override;
    void changeEvent(QEvent *) override;
    bool eventFilter(QObject *, QEvent *) override;

private:
    enum class Panel { None, Section, Measure, Stats };
    enum class Pick { None, Section, Align, Measure };
    enum class Resolution { Adaptive, Medium, High };
    enum class Theme { Dark, Light, System };
    struct ModelAction {
        std::optional<std::size_t> slicer;
    };
    struct PickRequest {
        Ray ray;
        Pick tool;
        float tolerance;
        bool commit;
        std::uint64_t version, hoverVersion;
        MeasureFilter filter = MeasureFilter::Auto;
        std::optional<MeasureFeature> reference;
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
        QString pendingPath, error, unitOverride;
        std::shared_ptr<const InstanceMask> visibility, selected;
        MeasureState measure;
        std::optional<Statistics> stats;
        std::size_t visibleCount = 0;
        bool statsRunning = false, statsPending = false, statsAfterFrame = false;
        bool loading = false, preview = false;
        std::shared_ptr<const Scene> scene;
        std::shared_ptr<const Scene> refinement;
        Cancel cancel;
        std::optional<Plane> basePlane;
        std::pair<float, float> cutRange{};
        float cutPosition = 0.5f;
        std::optional<PickRequest> pendingPick;
        std::vector<double> frameTimes, gpuTimes;
        QElapsedTimer loadClock;
        QTimer contourTimer, pickTimer, refinementTimer;
        std::uint64_t cutVersion = 0, pickVersion = 0, hoverVersion = 0, statsVersion = 0;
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
    QTimer reportTimer_, resolutionTimer_;
    std::array<Document, 2> documents_;
    SpaceMouse *mouse_ = nullptr;
    Viewport *view_ = nullptr;
    bool split_ = false, mouseStarted_ = false, compact_ = false;
    bool syncingUi_ = false, exporting_ = false;
    bool settingsOpen_ = false;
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

    QWidget *stage_ = nullptr, *divider_ = nullptr;
    QFrame *toolbar_ = nullptr;
    QFrame *displayTools_ = nullptr;
    QScrollArea *inspector_ = nullptr;
    QWidget *settingsBackdrop_ = nullptr;
    QScrollArea *settingsOverlay_ = nullptr;
    ui::OrientationCube *cube_ = nullptr;
    QToolButton *unit_ = nullptr;
    QLabel *notice_ = nullptr;
    QTimer noticeTimer_, overlayLayoutTimer_;
    std::array<QToolButton *, 7> tools_{};
    std::array<QToolButton *, 3> displayModes_{};
    std::vector<QToolButton *> slicerTools_;
    QToolButton *slicerOverflow_ = nullptr;
    std::vector<SlicerApplication> slicers_;
    QStringList shownSlicers_;
    std::vector<QLabel *> slicerLogos_;
    QLabel *sectionTitle_ = nullptr;
    QLabel *settingsTitle_ = nullptr;
    QToolButton *settingsClose_ = nullptr;
    QGridLayout *settingsCardsLayout_ = nullptr;
    QBoxLayout *modelSettingsLayout_ = nullptr;
    QGridLayout *slicerSettingsLayout_ = nullptr;
    std::array<QFrame *, 4> settingsCards_{};
    std::array<QLabel *, 4> settingsCardTitles_{};
    int settingsColumns_ = 0;
    QLabel *noInstalledSlicers_ = nullptr;
    std::array<QLabel *, 11> settingLabels_{};
    std::array<QLabel *, 2> spaceMouseValues_{};
    QComboBox *theme_ = nullptr, *locale_ = nullptr, *defaultDisplayControl_ = nullptr, *assumedUnit_ = nullptr, *resolutionControl_ = nullptr;
    QComboBox *decimals_ = nullptr;
    QCheckBox *linked_ = nullptr;
    QCheckBox *legacySpaceMouse_ = nullptr;
    QSlider *spaceMouseRotation_ = nullptr, *spaceMouseZoom_ = nullptr;
    QToolButton *surfaceColorSetting_ = nullptr;
    std::array<QToolButton *, 3> cutAxes_{};
    QLabel *offsetLabel_ = nullptr;
    QSlider *offset_ = nullptr;
    QToolButton *select_ = nullptr, *invert_ = nullptr, *clearSection_ = nullptr;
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
        QLabel *partsTitle = nullptr, *status = nullptr;
        ui::Dimension *dimension = nullptr;
        bool collapsed = false;
    };
    std::array<PaneUi, 2> panes_;

    void buildOverlays();
    void translateUi();
    void styleUi();
    void layoutOverlays();
    void refreshUi();
    void refreshDimensions();
    void refreshStats(int side);
    void setPanel(Panel panel);
    void setSettingsOpen(bool open);
    void showNotice(const QString &message);
    void rebuildParts(int side);
    void refreshParts(int side);
    void setPartVisible(int side, const QTreeWidgetItem &item, bool visible);
    void selectPart(int side, const QTreeWidgetItem *item);
    void invalidateStats(int side, bool afterFrame = false);
    void updateRenderResolution();
    void computeStats(int side);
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
    void invalidatePick(int side);
    bool measurementPending(int side) const;
    void resetMeasurement(int side, bool clearResult = false);
    void completeMeasurement(int side, Measurement result, std::optional<MeasureFeature> second = {});
    void acceptMeasure(int side, MeasureFeature feature);
    void updatePickTarget();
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
    void requestModelAction(ModelAction action);
    void useModel(int side, ModelAction action);
    void chooseExport(int side);
    void open(int side, const QString &path);
    void applyLoad(int side, const Cancel &token, LoadResult result);
    void applyRefinement(int side);
    void setSplit(bool value);
    void clearCut(int side);
    void axisCut(int axis);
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
