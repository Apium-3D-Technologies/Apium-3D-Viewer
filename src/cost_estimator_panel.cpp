#include "cost_estimator_panel.hpp"
#include "overlays.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDoubleValidator>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSvgRenderer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace apium {

class CostEstimatorPanel::UnitSpinBox final : public QDoubleSpinBox {
public:
    using QDoubleSpinBox::QDoubleSpinBox;
    using QDoubleSpinBox::lineEdit;
};

namespace {

constexpr auto settingsGroup = "costEstimator";
constexpr int stepIconSize = 14;

QIcon stepIcon(const QString &path, const ui::Colors &colors)
{
    QSvgRenderer svg(path);
    QIcon icon;
    const auto add = [&](QIcon::Mode mode, const QColor &color) {
        for (const int scale : {1, 2, 3}) {
            QPixmap pixels(stepIconSize * scale, stepIconSize * scale);
            pixels.fill(Qt::transparent);
            pixels.setDevicePixelRatio(scale);
            QPainter painter(&pixels);
            const QRectF bounds(0, 0, stepIconSize, stepIconSize);
            svg.render(&painter, bounds);
            painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
            painter.fillRect(bounds, color);
            painter.end();
            icon.addPixmap(pixels, mode);
        }
    };
    add(QIcon::Normal, colors.text);
    add(QIcon::Disabled, colors.secondary);
    return icon;
}

QLabel *plainLabel(QWidget *parent, const char *name)
{
    auto *label = new QLabel(parent);
    label->setTextFormat(Qt::PlainText);
    label->setObjectName(QString::fromLatin1(name));
    label->setWordWrap(true);
    return label;
}

QLabel *inlineUnit(QWidget *field)
{
    auto *layout = new QHBoxLayout(field);
    layout->setContentsMargins(7, 0, 7, 0);
    layout->addStretch();
    auto *unit = new QLabel(field);
    unit->setLayoutDirection(Qt::LeftToRight);
    unit->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    unit->setProperty("secondary", true);
    unit->setAttribute(Qt::WA_TransparentForMouseEvents);
    layout->addWidget(unit);
    return unit;
}

void reserveUnitSpace(QLabel *unit, QLineEdit *editor, int width)
{
    unit->setFixedWidth(width);
    const int margin = width + 10;
    editor->setTextMargins(editor->isRightToLeft() ? margin : 0, 0,
        editor->isRightToLeft() ? 0 : margin, 0);
    unit->parentWidget()->setAccessibleDescription(unit->text());
}

// Text can change during a calculation without changing the scroll area's size hint.
class ResultLabel final : public QLabel {
public:
    ResultLabel(int lines, QWidget *parent) : QLabel(parent), lines_(lines)
    {
        setTextFormat(Qt::PlainText);
        setWordWrap(true);
        setAlignment(Qt::AlignLeading | Qt::AlignVCenter);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override { return {0, lines_ * fontMetrics().lineSpacing()}; }
    QSize minimumSizeHint() const override { return sizeHint(); }
    int heightForWidth(int) const override { return sizeHint().height(); }

private:
    int lines_;
};

std::optional<double> price(const QLineEdit *field)
{
    if (field->text().isEmpty() || !field->hasAcceptableInput())
        return {};
    bool ok = false;
    const auto value = field->locale().toDouble(field->text(), &ok);
    return ok ? std::optional<double>(value) : std::nullopt;
}

}

CostEstimatorPanel::CostEstimatorPanel(QSettings &settings, int side, QWidget *parent)
    : QWidget(parent), settings_(settings)
{
    const auto suffix = side ? QStringLiteral("B") : QString();
    const auto identify = [&suffix](QObject *object, const char *name) {
        object->setObjectName(QString::fromLatin1(name) + suffix);
    };
    identify(this, "costEstimator");
    worker_.setMaxThreadCount(1);
    worker_.setThreadPriority(QThread::LowPriority);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(11, 9, 11, 10);
    layout->setSpacing(8);
    layout->setSizeConstraint(QLayout::SetNoConstraint);
    title_ = plainLabel(this, "costEstimatorTitle");
    title_->setProperty("heading", true);
    layout->addWidget(title_);

    auto *resultsCard = new QFrame(this);
    resultsCard->setProperty("costResults", true);
    auto *results = new QGridLayout(resultsCard);
    results->setContentsMargins(10, 8, 10, 8);
    results->setHorizontalSpacing(8);
    results->setVerticalSpacing(4);
    results->setColumnStretch(0, 1);
    results->setColumnStretch(1, 1);
    cost_ = new ResultLabel(2, resultsCard);
    grams_ = new ResultLabel(2, resultsCard);
    time_ = new ResultLabel(2, resultsCard);
    cost_->setProperty("costPrimary", true);
    const std::array resultFields{cost_, grams_, time_};
    const std::array resultNames{"costEstimatePrice", "costEstimateMass", "costEstimateTime"};
    for (std::size_t i = 0; i < resultFields.size(); ++i) {
        const int row = i == 0 ? 0 : 2;
        const int column = i == 2 ? 1 : 0;
        const int width = i == 0 ? 2 : 1;
        auto *label = labels_[9 + i] = new QLabel(resultsCard);
        label->setWordWrap(true);
        label->setProperty("secondary", true);
        auto *value = resultFields[i];
        identify(value, resultNames[i]);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        results->addWidget(label, row, column, 1, width);
        results->addWidget(value, row + 1, column, 1, width);
    }
    layout->addWidget(resultsCard);

    calculate_ = new QPushButton(this);
    identify(calculate_, "costCalculate");
    calculate_->setProperty("costAction", true);
    calculate_->setAutoDefault(false);
    layout->addWidget(calculate_);

    auto *form = new QGridLayout;
    form->setHorizontalSpacing(8);
    form->setVerticalSpacing(4);
    form->setColumnStretch(1, 1);
    layout->addLayout(form);
    const auto section = [&](QLabel *&heading, int row) {
        heading = new QLabel(this);
        heading->setProperty("statsHeading", true);
        heading->setWordWrap(true);
        form->addWidget(heading, row, 0, 1, 2);
    };
    section(printSettingsTitle_, 0);
    section(ratesTitle_, 8);
    layout->addStretch();

    nozzle_ = new ui::OverlayComboBox(this);
    speed_ = new ui::OverlayComboBox(this);
    material_ = new ui::OverlayComboBox(this);
    for (auto *combo : {nozzle_, speed_, material_}) {
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(7);
    }
    height_ = new UnitSpinBox(this);
    height_->setDecimals(3);
    height_->setRange(0.001, 0.8);
    height_->setSingleStep(0.01);
    infill_ = new UnitSpinBox(this);
    infill_->setDecimals(1);
    infill_->setRange(0, 100);
    infill_->setSingleStep(5);
    shells_ = new QSpinBox(this);
    shells_->setRange(0, 999);
    for (auto *input : std::array<QAbstractSpinBox *, 3>{height_, shells_, infill_})
        input->setButtonSymbols(QAbstractSpinBox::NoButtons);
    printUnits_ = {inlineUnit(height_), inlineUnit(infill_)};
    auto *shellField = new QWidget(this);
    identify(shellField, "costShellField");
    auto *shellRow = new QHBoxLayout(shellField);
    shellRow->setContentsMargins(0, 0, 0, 0);
    shellRow->setSpacing(4);
    shellRow->addWidget(shells_, 1);
    const auto shellButton = [&](const char *name, void (QSpinBox::*step)()) {
        auto *button = new QToolButton(shellField);
        identify(button, name);
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setIconSize(QSize(stepIconSize, stepIconSize));
        button->setProperty("costChoice", true);
        button->setAutoRepeat(true);
        button->setFixedWidth(28);
        shellRow->addWidget(button);
        connect(button, &QToolButton::clicked, shells_, step);
        return button;
    };
    shellButtons_[0] = shellButton("costShellDecrease", &QSpinBox::stepDown);
    shellButtons_[1] = shellButton("costShellIncrease", &QSpinBox::stepUp);
    support_ = new ui::SettingsSwitch(this);
    materialPrice_ = new QLineEdit(this);
    machineCost_ = new QLineEdit(this);
    const std::array priceFields{materialPrice_, machineCost_};
    for (std::size_t i = 0; i < priceFields.size(); ++i) {
        auto *field = priceFields[i];
        auto *validator = new QDoubleValidator(0, 1e9, 2, field);
        validator->setNotation(QDoubleValidator::StandardNotation);
        field->setValidator(validator);
        priceValidators_[i] = validator;
    }

    const std::array<QWidget *, 9> fields{nozzle_, height_, shells_, infill_, support_, speed_, material_,
                                        materialPrice_, machineCost_};
    constexpr std::array fieldNames{"costNozzle", "costLayerHeight", "costShells", "costInfill", "costSupport",
                                    "costSpeed", "costMaterial", "costMaterialPrice", "costMachineRate"};
    constexpr std::array rows{1, 2, 3, 4, 7, 5, 6, 9, 10};
    for (std::size_t i = 0; i < fields.size(); ++i) {
        identify(fields[i], fieldNames[i]);
        fields[i]->setProperty("costField", true);
        labels_[i] = new QLabel(this);
        labels_[i]->setWordWrap(true);
        labels_[i]->setBuddy(fields[i]);
        const int row = rows[i];
        form->addWidget(labels_[i], row, 0);
        if (fields[i] == shells_)
            form->addWidget(shellField, row, 1);
        else if (fields[i] == support_)
            form->addWidget(support_, row, 1, Qt::AlignTrailing);
        else
            form->addWidget(fields[i], row, 1);
        if (i >= 7)
            rateUnits_[i - 7] = inlineUnit(fields[i]);
    }
    retranslate(QStringLiteral("EUR"));
    settings_.beginGroup(QLatin1String(settingsGroup));
    const int nozzleIndex = nozzle_->findData(settings_.value(QStringLiteral("nozzle"), 0.4).toDouble());
    if (nozzleIndex >= 0)
        nozzle_->setCurrentIndex(nozzleIndex);
    height_->setValue(settings_.value(QStringLiteral("layerHeight"), 0.2).toDouble());
    shells_->setValue(settings_.value(QStringLiteral("shells"), 2).toInt());
    infill_->setValue(settings_.value(QStringLiteral("infill"), 20).toDouble());
    support_->setChecked(settings_.value(QStringLiteral("support"), false).toBool());
    speed_->setCurrentIndex(std::clamp(settings_.value(QStringLiteral("speed"), 1).toInt(), 0, speed_->count() - 1));
    const auto savedMaterial = settings_.value(QStringLiteral("material"), QStringLiteral("PLA"));
    material_->setCurrentIndex(std::max(0, material_->findText(savedMaterial.toString())));
    for (const auto &[field, key] : {std::pair{materialPrice_, "materialPrice"}, std::pair{machineCost_, "machineCost"}}) {
        const auto value = settings_.value(QString::fromLatin1(key));
        if (value.isValid())
            field->setText(QLocale().toString(value.toDouble(), 'f', 2));
    }
    settings_.endGroup();

    const auto changed = [this] { saveInputs(); updateResults(); emit inputsChanged(); };
    connect(nozzle_, &QComboBox::currentIndexChanged, this, [this, changed](int index) {
        if (index < 0)
            return;
        const auto nozzle = nozzle_->itemData(index).toDouble();
        if (height_->value() > 0.8 * nozzle + 1e-9) {
            const QSignalBlocker blocker(height_);
            height_->setValue(0.5 * nozzle);
        }
        changed();
    });
    connect(height_, &QDoubleSpinBox::valueChanged, this, changed);
    connect(shells_, &QSpinBox::valueChanged, this, changed);
    connect(infill_, &QDoubleSpinBox::valueChanged, this, changed);
    connect(support_, &QCheckBox::toggled, this, changed);
    connect(speed_, &QComboBox::currentIndexChanged, this, changed);
    connect(material_, &QComboBox::currentIndexChanged, this, changed);
    for (auto *field : {materialPrice_, machineCost_})
        connect(field, &QLineEdit::textChanged, this, changed);
    connect(calculate_, &QPushButton::clicked, this, &CostEstimatorPanel::calculate);
    updateResults();
}

CostEstimatorPanel::~CostEstimatorPanel()
{
    if (calculation_)
        *calculation_->cancel = true;
    worker_.clear();
    worker_.waitForDone();
}

void CostEstimatorPanel::setColors(const ui::Colors &colors)
{
    shellButtons_[0]->setIcon(stepIcon(QStringLiteral(":/icons/shell-minus.svg"), colors));
    shellButtons_[1]->setIcon(stepIcon(QStringLiteral(":/icons/shell-plus.svg"), colors));
}

void CostEstimatorPanel::retranslate(const QString &currency)
{
    currency_ = currency;
    title_->setText(tr("Print Cost Estimator"));
    printSettingsTitle_->setText(tr("Print settings"));
    ratesTitle_->setText(tr("Rates"));
    calculate_->setText(tr("Calculate"));
    const std::array names{tr("Nozzle diameter"), tr("Layer height"), tr("Shells"), tr("Infill density"),
        tr("Support"), tr("Speed"), tr("Material"), tr("Material price"), tr("Machine cost"),
        tr("Estimated cost"), tr("Filament"), tr("Print time")};
    rateUnits_[0]->setText(tr("%1/kg").arg(currency_));
    rateUnits_[1]->setText(tr("%1/h").arg(currency_));
    for (std::size_t i = 0; i < names.size(); ++i) {
        labels_[i]->setText(names[i]);
        if (auto *buddy = labels_[i]->buddy())
            buddy->setAccessibleName(names[i]);
    }
    printUnits_[0]->setText(tr(" mm").trimmed());
    printUnits_[1]->setText(tr(" %").trimmed());
    reserveUnitSpace(printUnits_[0], height_->lineEdit(), printUnits_[0]->sizeHint().width());
    reserveUnitSpace(printUnits_[1], infill_->lineEdit(), printUnits_[1]->sizeHint().width());
    shellButtons_[0]->setAccessibleName(tr("Decrease shells"));
    shellButtons_[1]->setAccessibleName(tr("Increase shells"));
    for (auto *button : shellButtons_)
        button->setToolTip(button->accessibleName());
    shells_->setToolTip(tr("The same count applies to perimeters, top layers and bottom layers."));
    infill_->setToolTip(tr("Grid infill is assumed."));
    title_->setToolTip(tr("The model is estimated with its Z axis pointing up and 112% nozzle extrusion width."));
    const QLocale locale;
    const int unitWidth = std::max(rateUnits_[0]->sizeHint().width(), rateUnits_[1]->sizeHint().width());
    const std::array priceFields{materialPrice_, machineCost_};
    for (std::size_t i = 0; i < priceFields.size(); ++i) {
        auto *field = priceFields[i];
        const auto amount = price(field);
        const QSignalBlocker blocker(field);
        reserveUnitSpace(rateUnits_[i], field, unitWidth);
        field->setLocale(locale);
        priceValidators_[i]->setLocale(locale);
        if (amount)
            field->setText(locale.toString(*amount, 'f', 2));
    }
    height_->setLocale(locale);
    infill_->setLocale(locale);
    shells_->setLocale(locale);
    const QSignalBlocker nozzleSignals(nozzle_), speedSignals(speed_), materialSignals(material_);
    const int currentNozzle = nozzle_->currentIndex();
    const int currentSpeed = speed_->currentIndex();
    const int currentMaterial = material_->currentIndex();
    nozzle_->clear();
    for (const double nozzle : printNozzles)
        nozzle_->addItem(locale.toString(nozzle, 'f', 1) + tr(" mm"), nozzle);
    nozzle_->setCurrentIndex(currentNozzle < 0 ? 2 : currentNozzle);
    speed_->clear();
    const std::array speeds{tr("Slow"), tr("Medium"), tr("Fast")};
    for (std::size_t i = 0; i < speeds.size(); ++i)
        speed_->addItem(tr("%1 (%2 mm/s)").arg(speeds[i], locale.toString(printSpeeds[i])));
    speed_->setCurrentIndex(currentSpeed < 0 ? 1 : currentSpeed);
    material_->clear();
    for (const auto &material : printMaterials)
        material_->addItem(QString::fromLatin1(material.name));
    material_->setCurrentIndex(std::max(0, currentMaterial));
    updateResults();
}

PrintSettings CostEstimatorPanel::inputs() const
{
    return {nozzle_->currentData().toDouble(), height_->value(), shells_->value(), infill_->value() / 100,
            support_->isChecked(), speed_->currentIndex(), material_->currentIndex()};
}

CostEstimatorPanel::Request CostEstimatorPanel::request() const
{
    return {inputs(), price(materialPrice_), price(machineCost_), currency_};
}

void CostEstimatorPanel::saveInputs()
{
    const auto data = inputs();
    settings_.beginGroup(QLatin1String(settingsGroup));
    settings_.setValue(QStringLiteral("nozzle"), data.nozzle);
    settings_.setValue(QStringLiteral("layerHeight"), data.layerHeight);
    settings_.setValue(QStringLiteral("shells"), data.shells);
    settings_.setValue(QStringLiteral("infill"), infill_->value());
    settings_.setValue(QStringLiteral("support"), data.support);
    settings_.setValue(QStringLiteral("speed"), data.speed);
    settings_.setValue(QStringLiteral("material"), material_->currentText());
    for (const auto &[field, key] : {std::pair{materialPrice_, "materialPrice"}, std::pair{machineCost_, "machineCost"}}) {
        if (const auto value = price(field))
            settings_.setValue(QString::fromLatin1(key), *value);
        else if (field->text().isEmpty())
            settings_.remove(QString::fromLatin1(key));
    }
    settings_.endGroup();
}

void CostEstimatorPanel::syncInputsFrom(const CostEstimatorPanel &other)
{
    const QSignalBlocker nozzle(nozzle_), height(height_), shells(shells_), infill(infill_), support(support_);
    const QSignalBlocker speed(speed_), material(material_), priceSignal(materialPrice_), machine(machineCost_);
    const auto data = other.inputs();
    nozzle_->setCurrentIndex(nozzle_->findData(data.nozzle));
    height_->setValue(data.layerHeight);
    shells_->setValue(data.shells);
    infill_->setValue(other.infill_->value());
    support_->setChecked(data.support);
    support_->update();
    speed_->setCurrentIndex(data.speed);
    material_->setCurrentIndex(data.material);
    materialPrice_->setText(other.materialPrice_->text());
    machineCost_->setText(other.machineCost_->text());
    updateResults();
}

void CostEstimatorPanel::setActive(bool active)
{
    if (active == active_)
        return;
    active_ = active;
    if (!active && calculation_)
        *calculation_->cancel = true;
    updateResults();
}

void CostEstimatorPanel::setModel(std::shared_ptr<const Scene> scene,
    std::shared_ptr<const InstanceMask> visibility, double scale, std::optional<double> volume, bool pending)
{
    Model model{std::move(scene), std::move(visibility), scale, volume, pending};
    if (model_ == model)
        return;
    model_ = std::move(model);
    geometry_.reset();
    result_.reset();
    if (calculation_)
        *calculation_->cancel = true;
    updateResults();
}

void CostEstimatorPanel::calculate()
{
    if (!calculate_->isEnabled() || (calculation_ && !*calculation_->cancel))
        return;
    const auto cancel = std::make_shared<std::atomic_bool>(false);
    calculation_ = Calculation{request(), cancel};
    worker_.start([this, model = model_, geometry = geometry_, input = calculation_->request, cancel]() mutable {
        if (!geometry && !*cancel) {
            if (auto analysis = analyzePrintGeometry(*model.scene, model.visibility.get(), model.scale, *model.volume, cancel))
                geometry = std::make_shared<PrintGeometry>(std::move(*analysis));
        }
        Result result{std::move(input), {}, {}};
        if (geometry && !*cancel) {
            const auto &request = result.request;
            result.estimate = estimatePrint(*geometry, request.settings);
            if (result.estimate && request.materialRate && request.machineRate)
                result.cost = printCost(*result.estimate, *request.materialRate, *request.machineRate);
        }
        QMetaObject::invokeMethod(this, [this, geometry = std::move(geometry), result = std::move(result), cancel]() mutable {
            if (!calculation_ || calculation_->cancel != cancel)
                return;
            calculation_.reset();
            if (!*cancel) {
                geometry_ = std::move(geometry);
                result_ = std::move(result);
            }
            updateResults();
        }, Qt::QueuedConnection);
    });
}

void CostEstimatorPanel::updateResults()
{
    const auto status = [this](const QString &message, bool canCalculate = false) {
        calculate_->setEnabled(active_ && canCalculate);
        calculate_->setToolTip(message);
        calculate_->setAccessibleDescription(message);
    };
    shellButtons_[0]->setEnabled(shells_->value() > shells_->minimum());
    shellButtons_[1]->setEnabled(shells_->value() < shells_->maximum());
    const QLocale locale;
    const auto input = request();
    if (result_ && result_->request != input)
        result_.reset();
    if (calculation_ && calculation_->request != input)
        *calculation_->cancel = true;
    const auto &data = input.settings;
    const bool valid = validPrintSettings(data);
    const auto span = [&](PrintRange range, double divisor, int decimals) {
        const double factor = std::pow(10.0, decimals);
        const auto low = std::floor(range.low / divisor * factor + 1e-10) / factor;
        const auto high = std::ceil(range.high / divisor * factor - 1e-10) / factor;
        return tr("%1 – %2").arg(locale.toString(low, 'f', decimals), locale.toString(high, 'f', decimals));
    };
    const bool hasEstimate = valid && result_ && result_->estimate;
    time_->setToolTip(hasEstimate && result_->estimate->timeRangeLimited
        ? tr("The displayed range is limited. Actual print times can fall outside it.") : QString());
    if (hasEstimate) {
        const auto &estimate = *result_->estimate;
        const auto &currency = result_->request.currency;
        grams_->setText(tr("%1 g").arg(span(estimate.grams, 1, estimate.grams.high < 1 ? 2 : 1)));
        time_->setText(estimate.seconds.high < 3600 ? tr("%1 min").arg(span(estimate.seconds, 60, 1))
                                                    : tr("%1 h").arg(span(estimate.seconds, 3600, 2)));
        const int currencyDecimals = currency == QStringLiteral("JPY") || currency == QStringLiteral("KRW")
            || currency == QStringLiteral("VND") || currency == QStringLiteral("CLP") ? 0 : 2;
        cost_->setText(result_->cost
            ? tr("%1 %2").arg(span(*result_->cost, 1, currencyDecimals), currency)
            : QStringLiteral("—"));
    } else {
        for (auto *label : {cost_, grams_, time_})
            label->setText(QStringLiteral("—"));
    }

    if (!model_.scene)
        return status(tr("Open a model to estimate its print cost."));
    if (model_.visibility && std::ranges::none_of(*model_.visibility, [](auto shown) { return shown != 0; }))
        return status(tr("Show a part to estimate its print cost."));
    if (model_.pending)
        return status(tr("Analyzing visible parts…"));
    if (!model_.volume || *model_.volume <= 0)
        return status(tr("A closed solid with usable volume is required."));
    if (!valid) {
        if (data.shells == 0 && data.infill == 0)
            return status(tr("Set at least one shell or a positive infill density."));
        return status(tr("Layer height must be at most %1 mm for this nozzle.")
            .arg(locale.toString(0.8 * data.nozzle, 'f', 2)));
    }
    if (!result_)
        return status({}, true);
    if (!hasEstimate)
        return status(tr("A print estimate is unavailable for this model."), true);
    if (geometry_->overlapping)
        status(tr("Parts overlap. The estimate may count some material twice."), true);
    else if (result_->estimate->approximate)
        status(tr("Fine or complex geometry increases the uncertainty of this estimate."), true);
    else if (!input.materialRate || !input.machineRate)
        status(tr("Enter both rates to see the cost estimate."), true);
    else
        status({}, true);
}

}
