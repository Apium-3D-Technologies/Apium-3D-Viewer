#pragma once

#include "cost_estimator.hpp"

#include <QThreadPool>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleValidator;
class QLabel;
class QLineEdit;
class QPushButton;
class QSettings;
class QSpinBox;
class QToolButton;

namespace apium {

namespace ui { struct Colors; }

class CostEstimatorPanel final : public QWidget {
    Q_OBJECT

public:
    explicit CostEstimatorPanel(QSettings &settings, int side, QWidget *parent);
    ~CostEstimatorPanel() override;
    void setModel(std::shared_ptr<const Scene> scene,
        std::shared_ptr<const InstanceMask> visibility, double scale, std::optional<double> volume,
        bool pending);
    void setActive(bool active);
    void syncInputsFrom(const CostEstimatorPanel &other);
    void retranslate(const QString &currency);
    void setColors(const ui::Colors &colors);

Q_SIGNALS:
    void inputsChanged();

private:
    class UnitSpinBox;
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
    };
    struct Calculation {
        Request request;
        Cancel cancel;
    };

    QSettings &settings_;
    QThreadPool worker_;
    Model model_;
    std::shared_ptr<const PrintGeometry> geometry_;
    std::optional<Result> result_;
    std::optional<Calculation> calculation_;
    bool active_ = false;
    QString currency_;
    QComboBox *nozzle_, *speed_, *material_;
    UnitSpinBox *height_, *infill_;
    QSpinBox *shells_;
    QCheckBox *support_;
    QLineEdit *materialPrice_, *machineCost_;
    QPushButton *calculate_;
    QLabel *title_, *printSettingsTitle_, *ratesTitle_, *cost_, *grams_, *time_;
    std::array<QDoubleValidator *, 2> priceValidators_{};
    std::array<QLabel *, 2> rateUnits_{};
    std::array<QLabel *, 2> printUnits_{};
    std::array<QToolButton *, 2> shellButtons_{};
    std::array<QLabel *, 12> labels_{};

    PrintSettings inputs() const;
    Request request() const;
    void updateResults();
    void calculate();
    void saveInputs();
};

}
