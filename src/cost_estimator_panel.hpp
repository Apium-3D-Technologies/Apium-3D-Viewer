#pragma once

#include "cost_estimator_slicer.hpp"

#include <QElapsedTimer>
#include <QThreadPool>
#include <QTimer>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleValidator;
class QIntValidator;
class QLabel;
class QLineEdit;
class QPushButton;
class QSettings;
class QSpinBox;
class QStackedLayout;
class QToolButton;

namespace apium {

namespace ui { struct Colors; class OverlayComboBox; class ProgressBar; }

class CostEstimatorPanel final : public QWidget {
    Q_OBJECT

public:
    explicit CostEstimatorPanel(QSettings &settings, int side, std::optional<ApiumSlicerCli> slicer,
                                QWidget *parent, bool detectInstalled = false);
    ~CostEstimatorPanel() override;
    void setModel(std::shared_ptr<const Scene> scene,
        std::shared_ptr<const InstanceMask> visibility, double scale, const Statistics *stats,
        bool pending, bool meshReady, const QString &fileName, const QString &displayUnit, double displayScale);
    void setActive(bool active);
    void setBackgroundReady(std::function<bool()> ready);
    void syncInputsFrom(const CostEstimatorPanel &other);
    void retranslate(const QString &currency);
    void setColors(const ui::Colors &colors);

Q_SIGNALS:
    void inputsChanged();

private:
    class UnitSpinBox;
    class CopyButton;
    struct Model {
        std::shared_ptr<const Scene> scene;
        std::shared_ptr<const InstanceMask> visibility;
        double scale = 1;
        std::optional<double> volume;
        bool pending = false;
        bool operator==(const Model &) const = default;
    };

    struct Request {
        PrintSettings settings;
        std::optional<double> materialRate, machineRate;
        QString currency;
        bool operator==(const Request &) const = default;
    };

    struct Result {
        Request request;
        std::optional<PrintEstimate> estimate;
        std::optional<PrintRange> cost;
        std::optional<SlicedPrint> sliced;
        QString errorCode, diagnostic, timings{}, slicerIdentity{};
    };
    struct Calculation {
        Request request;
        Cancel cancel;
        std::optional<EstimatePhase> phase{};
        int percent = -1;
        QElapsedTimer elapsed{};
    };
    struct PlatePreparation {
        Cancel cancel = std::make_shared<std::atomic_bool>(false);
        // Only the panel's single worker thread accesses the prepared plate.
        std::shared_ptr<const PreparedPrintPlate> plate;
        std::optional<bool> requestedSharedMemory;
        bool queued = false;
        void prepare(const Model &model, bool sharedMemory);
    };

    QSettings &settings_;
    const std::optional<ApiumSlicerCli> slicer_;
    const bool detectInstalled_;
    QThreadPool worker_;
    QTimer elapsedTimer_;
    QTimer backgroundTimer_;
    std::function<bool()> backgroundReady_;
    Model model_;
    std::shared_ptr<PlatePreparation> platePreparation_;
    std::shared_ptr<const PrintGeometry> geometry_;
    std::optional<Result> result_;
    struct CachedSlice {
        PrintSettings settings;
        SlicedPrint print;
        QString identity, timings;
    };
    std::optional<CachedSlice> lastSlice_;
    std::optional<Calculation> calculation_;
    bool active_ = false;
    bool useDefaultMaterialPrice_ = true;
    QString currency_, fileName_, displayUnit_;
    Bounds bounds_;
    double displayScale_ = 1;
    QComboBox *nozzle_, *speed_;
    ui::OverlayComboBox *material_;
    UnitSpinBox *height_, *infill_;
    QSpinBox *shells_;
    QCheckBox *support_;
    QLineEdit *materialPrice_, *machineCost_;
    QIntValidator *speedValidator_;
    QPushButton *calculate_;
    CopyButton *copy_;
    QLabel *title_, *printSettingsTitle_, *ratesTitle_, *cost_, *grams_, *time_;
    QLabel *calculationMessage_, *calculationElapsed_;
    ui::ProgressBar *progress_;
    QStackedLayout *resultPages_;
    std::array<QDoubleValidator *, 2> priceValidators_{};
    std::array<QLabel *, 2> rateUnits_{};
    std::array<QLabel *, 3> printUnits_{};
    std::array<QToolButton *, 2> shellButtons_{};
    std::array<QLabel *, 12> labels_{};

    PrintSettings inputs() const;
    Request request() const;
    int speedValue() const;
    void setSpeed(int speed);
    void updateLayerHeightRange();
    void setDefaultMaterialPrice();
    QString calculationMessage() const;
    void updateCalculationMessage();
    void updateResults();
    void calculate();
    void backgroundWork();
    void copyEstimate() const;
    void saveInputs();
};

}
