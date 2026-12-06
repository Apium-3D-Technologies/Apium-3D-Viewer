#include "cost_estimator_panel.hpp"
#include "overlays.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDoubleValidator>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QIntValidator>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedLayout>
#include <QStylePainter>
#include <QStyleOptionToolButton>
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

class CostEstimatorPanel::CopyButton final : public QToolButton {
public:
    explicit CopyButton(QWidget *parent) : QToolButton(parent)
    {
        feedback_.setDuration(210);
        feedback_.setStartValue(1.0);
        feedback_.setKeyValueAt(0.35, 0.83);
        feedback_.setEndValue(1.0);
        connect(&feedback_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
            scale_ = value.toReal();
            update();
        });
    }

    void confirmCopy()
    {
        feedback_.stop();
        feedback_.start();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QStyleOptionToolButton option;
        initStyleOption(&option);
        QStylePainter painter(this);
        const auto center = QRectF(rect()).center();
        const auto scale = isDown() ? 0.94 : scale_;
        painter.translate(center);
        painter.scale(scale, scale);
        painter.translate(-center);
        painter.drawComplexControl(QStyle::CC_ToolButton, option);
    }

private:
    QVariantAnimation feedback_;
    qreal scale_ = 1;
};

namespace {

constexpr auto settingsGroup = "costEstimator";
constexpr std::array rateKeys{"materialPrice", "machineCost"};
constexpr int stepIconSize = 14;
constexpr int customSpeedIndex = int(printSpeeds.size());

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

std::optional<double> defaultPrice(double euroPerKg, const QString &currency)
{
    // Rounded December 2026 reference rates for offline price estimates (ECB and Banca d'Italia).
    constexpr std::pair<const char *, double> unitsPerEuro[] = {
        {"AED", 3.97}, {"AUD", 1.64}, {"BRL", 6.16}, {"CAD", 1.54}, {"CHF", 0.92}, {"CLP", 1070},
        {"CNY", 7.20}, {"CZK", 24.4}, {"DKK", 7.47}, {"EGP", 55}, {"EUR", 1}, {"GBP", 0.83},
        {"HKD", 8.46}, {"HUF", 370}, {"IDR", 19900}, {"INR", 100}, {"JPY", 174}, {"KRW", 1430},
        {"MXN", 21.4}, {"NOK", 10.7}, {"NZD", 2.01}, {"PLN", 4.45}, {"SAR", 4.05}, {"SEK", 11.2},
        {"SGD", 1.40}, {"THB", 36.8}, {"TRY", 55.1}, {"TWD", 35}, {"USD", 1.08}, {"VND", 28300}, {"ZAR", 18.9},
    };
    for (const auto &[code, rate] : unitsPerEuro)
        if (currency == QLatin1StringView(code))
            return std::round(euroPerKg * rate);
    return {};
}

}

CostEstimatorPanel::CostEstimatorPanel(QSettings &settings, int side, std::optional<ApiumSlicerCli> slicer,
                                       QWidget *parent, bool detectInstalled)
    : QWidget(parent), settings_(settings), slicer_(std::move(slicer)), detectInstalled_(detectInstalled)
{
    const auto suffix = side ? QStringLiteral("B") : QString();
    const auto identify = [&suffix](QObject *object, const char *name) {
        object->setObjectName(QString::fromLatin1(name) + suffix);
    };
    identify(this, "costEstimator");
    worker_.setMaxThreadCount(1);
    worker_.setThreadPriority(QThread::LowPriority);
    elapsedTimer_.setInterval(1000);
    connect(&elapsedTimer_, &QTimer::timeout, this, &CostEstimatorPanel::updateCalculationMessage);
    backgroundTimer_.setInterval(350);
    connect(&backgroundTimer_, &QTimer::timeout, this, &CostEstimatorPanel::backgroundWork);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(11, 9, 11, 10);
    layout->setSpacing(8);
    layout->setSizeConstraint(QLayout::SetNoConstraint);
    title_ = plainLabel(this, "costEstimatorTitle");
    title_->setProperty("heading", true);
    layout->addWidget(title_);

    auto *resultsCard = new QFrame(this);
    resultsCard->setProperty("costResults", true);
    resultPages_ = new QStackedLayout(resultsCard);
    auto *values = new QWidget(resultsCard);
    resultPages_->addWidget(values);
    auto *results = new QGridLayout(values);
    results->setContentsMargins(10, 8, 10, 8);
    results->setHorizontalSpacing(8);
    results->setVerticalSpacing(4);
    results->setColumnStretch(0, 1);
    results->setColumnStretch(1, 1);
    cost_ = new ResultLabel(2, resultsCard);
    grams_ = new ResultLabel(2, resultsCard);
    time_ = new ResultLabel(2, resultsCard);
    cost_->setProperty("costPrimary", true);
    copy_ = new CopyButton(resultsCard);
    identify(copy_, "costCopyEstimate");
    copy_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    copy_->setIconSize(QSize(16, 16));
    auto *resultHeader = new QHBoxLayout;
    resultHeader->setSpacing(6);
    results->addLayout(resultHeader, 0, 0, 1, 2);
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
        if (i == 0) {
            resultHeader->addWidget(label, 1);
            resultHeader->addWidget(copy_, 0, Qt::AlignTop);
        } else {
            results->addWidget(label, row, column);
        }
        results->addWidget(value, row + 1, column, 1, width);
    }
    auto *calculationPage = new QWidget(resultsCard);
    calculationPage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    auto *calculationLayout = new QVBoxLayout(calculationPage);
    calculationLayout->setContentsMargins(10, 8, 10, 8);
    calculationLayout->setSpacing(6);
    calculationMessage_ = new QLabel(calculationPage);
    calculationMessage_->setTextFormat(Qt::PlainText);
    calculationMessage_->setWordWrap(true);
    calculationMessage_->setAlignment(Qt::AlignCenter);
    identify(calculationMessage_, "costCalculationMessage");
    progress_ = new ui::ProgressBar(calculationPage, ui::ProgressBar::Fill::Bounce);
    identify(progress_, "costCalculationProgress");
    progress_->setProgress(-1);
    calculationElapsed_ = new ResultLabel(1, calculationPage);
    calculationElapsed_->setAlignment(Qt::AlignCenter);
    calculationElapsed_->setProperty("secondary", true);
    identify(calculationElapsed_, "costCalculationElapsed");
    calculationLayout->addStretch(1);
    calculationLayout->addWidget(calculationMessage_);
    calculationLayout->addWidget(progress_);
    calculationLayout->addWidget(calculationElapsed_);
    calculationLayout->addStretch(1);
    resultPages_->addWidget(calculationPage);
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
    for (auto *combo : std::array<QComboBox *, 3>{nozzle_, speed_, material_}) {
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(7);
    }
    speed_->setEditable(true);
    speed_->setProperty("costSpeedField", true);
    speed_->setInsertPolicy(QComboBox::NoInsert);
    speed_->setCompleter(nullptr);
    speedValidator_ = new QIntValidator(minPrintSpeed, maxPrintSpeed, speed_);
    speed_->setValidator(speedValidator_);
    for (std::size_t index = 0; index < printMaterials.size(); ++index)
        material_->addItem(QString::fromLatin1(printMaterials[index].name), int(index));
    material_->model()->sort(0);
    material_->setCurrentIndex(material_->findData(PrintSettings{}.material));
    height_ = new UnitSpinBox(this);
    height_->setDecimals(3);
    height_->setSingleStep(0.01);
    infill_ = new UnitSpinBox(this);
    infill_->setDecimals(0);
    infill_->setRange(0, 100);
    infill_->setSingleStep(5);
    shells_ = new QSpinBox(this);
    shells_->setRange(0, 999);
    for (auto *input : std::array<QAbstractSpinBox *, 3>{height_, shells_, infill_})
        input->setButtonSymbols(QAbstractSpinBox::NoButtons);
    printUnits_ = {inlineUnit(height_), inlineUnit(infill_), inlineUnit(speed_->lineEdit())};
    identify(printUnits_[2], "costSpeedUnit");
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
        // Let the spin box set the row height and fill it with both buttons.
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Ignored);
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
    updateLayerHeightRange();
    height_->setValue(settings_.value(QStringLiteral("layerHeight"), 0.2).toDouble());
    shells_->setValue(settings_.value(QStringLiteral("shells"), 2).toInt());
    infill_->setValue(settings_.value(QStringLiteral("infill"), 20).toDouble());
    support_->setChecked(settings_.value(QStringLiteral("support"), false).toBool());
    const auto speedIndex = std::clamp(settings_.value(QStringLiteral("speed"), 1).toInt(), 0, customSpeedIndex);
    setSpeed(speedIndex == customSpeedIndex
        ? std::clamp(settings_.value(QStringLiteral("customSpeed"), printSpeeds[1]).toInt(), minPrintSpeed, maxPrintSpeed)
        : printSpeeds[std::size_t(speedIndex)]);
    auto materialName = settings_.value(QStringLiteral("material")).toString();
    if (materialName == QStringLiteral("ULTEM-9085"))
        materialName = QStringLiteral("PEI (ULTEM 9085)");
    else if (materialName == QStringLiteral("PA-CFR (Creality)"))
        materialName = QStringLiteral("PA-CFR");
    const int savedMaterial = material_->findText(materialName);
    if (savedMaterial >= 0)
        material_->setCurrentIndex(savedMaterial);
    const std::array rateDefaults{QVariant{}, QVariant(10.0)};
    for (std::size_t i = 0; i < priceFields.size(); ++i) {
        bool ok = false;
        const auto value = settings_.value(QLatin1String(rateKeys[i]), rateDefaults[i]).toDouble(&ok);
        if (ok)
            priceFields[i]->setText(QLocale().toString(value, 'f', 2));
        else
            priceFields[i]->clear();
    }
    useDefaultMaterialPrice_ = !settings_.contains(QLatin1String(rateKeys[0]));
    settings_.endGroup();
    if (useDefaultMaterialPrice_)
        setDefaultMaterialPrice();

    const auto changed = [this] { saveInputs(); updateResults(); emit inputsChanged(); };
    connect(nozzle_, &QComboBox::currentIndexChanged, this, [this, changed](int index) {
        if (index < 0)
            return;
        {
            const QSignalBlocker blocker(height_);
            updateLayerHeightRange();
        }
        changed();
    });
    connect(height_, &QDoubleSpinBox::valueChanged, this, changed);
    connect(shells_, &QSpinBox::valueChanged, this, changed);
    connect(infill_, &QDoubleSpinBox::valueChanged, this, changed);
    connect(support_, &QCheckBox::toggled, this, changed);
    const auto selectSpeed = [this, changed](int index) {
        if (index >= 0) {
            const int value = speed_->itemData(index).toInt();
            if (speedValue() != value) {
                setSpeed(value);
                changed();
            }
        }
    };
    connect(speed_, &QComboBox::currentIndexChanged, this, selectSpeed);
    connect(speed_, &QComboBox::activated, this, selectSpeed);
    connect(speed_->lineEdit(), &QLineEdit::textEdited, this, [this, changed] {
        if (speedValue())
            changed();
        else
            updateResults();
    });
    connect(speed_->lineEdit(), &QLineEdit::editingFinished, this, [this] {
        if (const int value = speedValue())
            setSpeed(value);
    });
    connect(material_, &QComboBox::currentIndexChanged, this, [this, changed] {
        useDefaultMaterialPrice_ = true;
        setDefaultMaterialPrice();
        changed();
    });
    connect(materialPrice_, &QLineEdit::textChanged, this, [this, changed] {
        useDefaultMaterialPrice_ = false;
        changed();
    });
    connect(machineCost_, &QLineEdit::textChanged, this, changed);
    connect(calculate_, &QPushButton::clicked, this, &CostEstimatorPanel::calculate);
    connect(copy_, &QToolButton::clicked, this, &CostEstimatorPanel::copyEstimate);
    updateResults();
}

CostEstimatorPanel::~CostEstimatorPanel()
{
    if (calculation_)
        *calculation_->cancel = true;
    if (platePreparation_)
        *platePreparation_->cancel = true;
    worker_.clear();
    worker_.waitForDone();
}

void CostEstimatorPanel::setColors(const ui::Colors &colors)
{
    copy_->setIcon(ui::icon(ui::Icon::Copy, colors, copy_->iconSize().width()));
    shellButtons_[0]->setIcon(stepIcon(QStringLiteral(":/icons/shell-minus.svg"), colors));
    shellButtons_[1]->setIcon(stepIcon(QStringLiteral(":/icons/shell-plus.svg"), colors));
}

void CostEstimatorPanel::retranslate(const QString &currency)
{
    currency_ = currency;
    title_->setText(tr("Print Cost Estimator"));
    material_->setPopupSearch(tr("Search materials…"), tr("No matching materials"));
    printSettingsTitle_->setText(tr("Print settings"));
    ratesTitle_->setText(tr("Rates"));
    calculate_->setText(tr("Calculate"));
    copy_->setAccessibleName(tr("Copy print estimate"));
    copy_->setToolTip(copy_->accessibleName());
    const std::array names{tr("Nozzle diameter"), tr("Layer height"), tr("Shells"), tr("Infill density"),
        tr("Support"), tr("Speed"), tr("Material"), tr("Material price"), tr("Machine cost"),
        tr("Estimated cost"), tr("Filament"), tr("Print time")};
    rateUnits_[0]->setText(tr("%1 / kg").arg(currency_));
    rateUnits_[1]->setText(tr("%1 / h").arg(currency_));
    for (std::size_t i = 0; i < names.size(); ++i) {
        labels_[i]->setText(names[i]);
        if (auto *buddy = labels_[i]->buddy())
            buddy->setAccessibleName(names[i]);
    }
    printUnits_[0]->setText(tr(" mm").trimmed());
    printUnits_[1]->setText(tr(" %").trimmed());
    printUnits_[2]->setText(QStringLiteral("mm/s"));
    reserveUnitSpace(printUnits_[0], height_->lineEdit(), printUnits_[0]->sizeHint().width());
    reserveUnitSpace(printUnits_[1], infill_->lineEdit(), printUnits_[1]->sizeHint().width());
    reserveUnitSpace(printUnits_[2], speed_->lineEdit(), printUnits_[2]->sizeHint().width());
    speed_->setAccessibleDescription(printUnits_[2]->text());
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
    if (useDefaultMaterialPrice_)
        setDefaultMaterialPrice();
    height_->setLocale(locale);
    infill_->setLocale(locale);
    shells_->setLocale(locale);
    const QSignalBlocker nozzleSignals(nozzle_), speedSignals(speed_);
    const int currentNozzle = nozzle_->currentIndex();
    const int currentSpeed = speedValue();
    nozzle_->clear();
    for (const double nozzle : printNozzles)
        nozzle_->addItem(locale.toString(nozzle, 'f', 1) + tr(" mm"), nozzle);
    nozzle_->setCurrentIndex(currentNozzle < 0 ? 2 : currentNozzle);
    updateLayerHeightRange();
    speed_->clear();
    const std::array speeds{tr("Slow"), tr("Medium"), tr("Fast")};
    for (std::size_t i = 0; i < speeds.size(); ++i)
        speed_->addItem(tr("%1 (%2 mm/s)").arg(speeds[i], locale.toString(printSpeeds[i])), printSpeeds[i]);
    auto speedLocale = locale;
    speedLocale.setNumberOptions(QLocale::RejectGroupSeparator | QLocale::OmitGroupSeparator);
    speedValidator_->setLocale(speedLocale);
    setSpeed(currentSpeed ? currentSpeed : printSpeeds[1]);
    updateResults();
}

PrintSettings CostEstimatorPanel::inputs() const
{
    return {nozzle_->currentData().toDouble(), height_->value(), shells_->value(), infill_->value() / 100,
            support_->isChecked(), speedValue(),
            material_->currentIndex() < 0 ? -1 : material_->currentData().toInt()};
}

int CostEstimatorPanel::speedValue() const
{
    const auto *editor = speed_->lineEdit();
    return editor->hasAcceptableInput() ? speedValidator_->locale().toInt(editor->text()) : 0;
}

void CostEstimatorPanel::setSpeed(int speed)
{
    const QSignalBlocker blocker(speed_);
    speed_->setCurrentIndex(speed_->findData(speed));
    speed_->setEditText(speedValidator_->locale().toString(speed));
}

void CostEstimatorPanel::updateLayerHeightRange()
{
    const double nozzle = nozzle_->currentData().toDouble();
    height_->setRange(minLayerHeightRatio * nozzle, maxLayerHeightRatio * nozzle);
}

CostEstimatorPanel::Request CostEstimatorPanel::request() const
{
    return {inputs(), price(materialPrice_), price(machineCost_), currency_};
}

void CostEstimatorPanel::setDefaultMaterialPrice()
{
    const QSignalBlocker blocker(materialPrice_);
    std::optional<double> amount;
    if (material_->currentIndex() >= 0)
        if (const auto rate = printMaterials[material_->currentData().toInt()].euroPerKg)
            amount = defaultPrice(*rate, currency_);
    materialPrice_->setText(amount ? materialPrice_->locale().toString(*amount, 'f', 2) : QString());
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
    if (data.speed) {
        const int preset = speed_->findData(data.speed);
        settings_.setValue(QStringLiteral("speed"), preset < 0 ? customSpeedIndex : preset);
        if (preset < 0)
            settings_.setValue(QStringLiteral("customSpeed"), data.speed);
    }
    settings_.setValue(QStringLiteral("material"), material_->itemText(material_->currentIndex()));
    const std::array priceFields{materialPrice_, machineCost_};
    for (std::size_t i = 0; i < priceFields.size(); ++i) {
        const auto *field = priceFields[i];
        const QLatin1String key(rateKeys[i]);
        if (field == materialPrice_ && useDefaultMaterialPrice_)
            settings_.remove(key);
        else if (const auto value = price(field))
            settings_.setValue(key, *value);
        else if (field->text().isEmpty())
            settings_.setValue(key, QString{});
    }
    settings_.endGroup();
}

void CostEstimatorPanel::syncInputsFrom(const CostEstimatorPanel &other)
{
    const QSignalBlocker nozzle(nozzle_), height(height_), shells(shells_), infill(infill_), support(support_);
    const QSignalBlocker material(material_);
    const QSignalBlocker priceSignal(materialPrice_), machine(machineCost_);
    const auto data = other.inputs();
    nozzle_->setCurrentIndex(nozzle_->findData(data.nozzle));
    updateLayerHeightRange();
    height_->setValue(data.layerHeight);
    shells_->setValue(data.shells);
    infill_->setValue(other.infill_->value());
    support_->setChecked(data.support);
    support_->update();
    if (data.speed)
        setSpeed(data.speed);
    material_->setCurrentIndex(material_->findData(data.material));
    useDefaultMaterialPrice_ = other.useDefaultMaterialPrice_;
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

void CostEstimatorPanel::setBackgroundReady(std::function<bool()> ready)
{
    backgroundReady_ = std::move(ready);
}

void CostEstimatorPanel::PlatePreparation::prepare(const Model &model, bool sharedMemory)
{
    if (*cancel || (plate && requestedSharedMemory == sharedMemory))
        return;
    plate.reset();
    requestedSharedMemory = sharedMemory;
    plate = PreparedPrintPlate::create(*model.scene, model.visibility.get(), model.scale, cancel, sharedMemory);
}

void CostEstimatorPanel::backgroundWork()
{
    if (backgroundReady_ && !backgroundReady_())
        return;
    if (platePreparation_ && !platePreparation_->queued) {
        platePreparation_->queued = true;
        worker_.start([this, preparation = platePreparation_, model = model_] {
            const auto slicer = *preparation->cancel ? std::nullopt
                : detectInstalled_ ? ApiumSlicerCli::latestInstalled() : slicer_;
            if (slicer)
                preparation->prepare(model, slicer->supportsSharedMesh(preparation->cancel));
        });
    }
    backgroundTimer_.stop();
}

void CostEstimatorPanel::setModel(std::shared_ptr<const Scene> scene,
    std::shared_ptr<const InstanceMask> visibility, double scale, const Statistics *stats,
    bool pending, bool meshReady, const QString &fileName, const QString &displayUnit, double displayScale)
{
    fileName_ = fileName;
    bounds_ = stats ? stats->bounds : Bounds{};
    displayUnit_ = displayUnit.isEmpty() ? QStringLiteral("mm") : displayUnit;
    displayScale_ = displayUnit.isEmpty() ? 1 / scale : displayScale;
    Model model{std::move(scene), std::move(visibility), scale, stats ? stats->volume : std::nullopt, pending};
    const bool plateChanged = model.scene != model_.scene || model.visibility != model_.visibility
        || model.scale != model_.scale;
    if (plateChanged && platePreparation_) {
        *platePreparation_->cancel = true;
        worker_.start([retired = std::move(platePreparation_)] { retired->plate.reset(); });
        backgroundTimer_.stop();
    }
    if ((slicer_ || detectInstalled_) && meshReady && model.scene && !platePreparation_
        && (!model.visibility || std::ranges::any_of(*model.visibility, [](auto shown) { return shown != 0; }))) {
        platePreparation_ = std::make_shared<PlatePreparation>();
        backgroundTimer_.start();
    }
    if (model_ == model)
        return;
    model_ = std::move(model);
    geometry_.reset();
    result_.reset();
    lastSlice_.reset();
    if (calculation_)
        *calculation_->cancel = true;
    updateResults();
}

void CostEstimatorPanel::calculate()
{
    if (!calculate_->isEnabled())
        return;
    if (calculation_ && !*calculation_->cancel) {
        *calculation_->cancel = true;
        updateResults();
        return;
    }

    const auto cancel = std::make_shared<std::atomic_bool>(false);
    calculation_ = Calculation{request(), cancel};
    if (platePreparation_)
        platePreparation_->queued = true;
    calculation_->elapsed.start();
    updateResults();
    worker_.start([this, model = model_, geometry = geometry_, cached = lastSlice_, preparation = platePreparation_,
                      input = calculation_->request, cancel]() mutable {
        Result result{input, {}, {}, {}, {}, {}};
        QElapsedTimer viewerClock;
        viewerClock.start();
        const auto slicer = *cancel ? std::nullopt : detectInstalled_ ? ApiumSlicerCli::latestInstalled() : slicer_;
        result.slicerIdentity = slicer ? slicer->fingerprint() : QString{};
        const auto discoveryMs = viewerClock.elapsed();
        if (cached && cached->settings == input.settings && cached->identity == result.slicerIdentity) {
            result.sliced = cached->print;
            result.timings = cached->timings;
        } else if (slicer && preparation && !*cancel) {
            viewerClock.restart();
            preparation->prepare(model, slicer->supportsSharedMesh(cancel));
            const auto preparationMs = viewerClock.elapsed();
            if (preparation->plate) {
                const auto onProgress = [this, cancel](EstimatePhase phase, int percent) {
                    QMetaObject::invokeMethod(this, [this, cancel, phase, percent] {
                        if (!calculation_ || calculation_->cancel != cancel || *cancel)
                            return;
                        calculation_->phase = phase;
                        calculation_->percent = percent;
                        progress_->setProgress(percent);
                        updateCalculationMessage();
                    }, Qt::QueuedConnection);
                };
                auto reply = slicer->estimate(*preparation->plate, input.settings, cancel, onProgress);
                if (reply.errorCode == QStringLiteral("UNSUPPORTED_SHARED_MESH") ||
                    (preparation->plate->usesSharedMemory() && reply.errorCode == QStringLiteral("UNSUPPORTED_SCHEMA_VERSION"))) {
                    preparation->prepare(model, false);
                    if (preparation->plate && !*cancel)
                        reply = slicer->estimate(*preparation->plate, input.settings, cancel, onProgress);
                }
                result.sliced = std::move(reply.print);
                result.errorCode = std::move(reply.errorCode);
                result.diagnostic = std::move(reply.diagnostic);
                result.timings = std::move(reply.timings);
                if (!result.timings.isEmpty())
                    result.timings += QStringLiteral("\nViewer discovery: %1 ms\nViewer preparation on demand: %2 ms")
                        .arg(discoveryMs).arg(preparationMs);
            }
        }
        std::optional<PrintEstimate> geometricEstimate;
        if (result.errorCode.isEmpty() && (!result.sliced || (input.settings.support && !result.sliced->partGrams))
            && !*cancel) {
            viewerClock.restart();
            if (!geometry) {
                if (auto analysis = analyzePrintGeometry(*model.scene, model.visibility.get(), model.scale, *model.volume, cancel))
                    geometry = std::make_shared<PrintGeometry>(std::move(*analysis));
            }
            if (geometry && !*cancel)
                geometricEstimate = estimatePrint(*geometry, input.settings);
            if (!result.timings.isEmpty())
                result.timings += QStringLiteral("\nViewer geometry estimate: %1 ms").arg(viewerClock.elapsed());
        }
        if (result.sliced) {
            const auto grams = result.sliced->grams;
            const auto seconds = result.sliced->seconds;
            // A slice with supports reports total filament. Use the part-only estimate for the clipboard.
            const auto partVolume = geometricEstimate ? geometricEstimate->partVolume : 0;
            result.estimate = PrintEstimate{{grams, grams, grams}, {seconds, seconds, seconds}, partVolume, 0, false, false};
        } else {
            result.estimate = std::move(geometricEstimate);
        }
        if (result.estimate && input.materialRate && input.machineRate)
            result.cost = printCost(*result.estimate, *input.materialRate, *input.machineRate);
        QMetaObject::invokeMethod(this, [this, geometry = std::move(geometry), result = std::move(result), cancel]() mutable {
            if (!calculation_ || calculation_->cancel != cancel)
                return;
            calculation_.reset();
            if (!*cancel) {
                if (result.sliced)
                    lastSlice_ = CachedSlice{result.request.settings, *result.sliced, result.slicerIdentity, result.timings};
                geometry_ = std::move(geometry);
                result_ = std::move(result);
            }
            updateResults();
        }, Qt::QueuedConnection);
    });
}

void CostEstimatorPanel::copyEstimate() const
{
    if (!copy_->isEnabled())
        return;
    const auto &estimate = *result_->estimate;
    const auto &settings = result_->request.settings;
    const auto &material = printMaterials[settings.material];
    const auto size = bounds_.high - bounds_.low;
    const auto length = [this](double value) { return QString::number(value / displayScale_, 'g', 8) + displayUnit_; };
    const double scale = displayScale_;
    const auto volume = QString::number(*model_.volume / (scale * scale * scale), 'g', 8)
        + displayUnit_ + QChar(0x00b3);
    const auto time = formatPrintDuration(estimate.seconds.central);
    const auto geometricWeight = estimate.partVolume * material.density / 1000;
    const auto weight = QString::number(result_->sliced
        ? result_->sliced->partGrams.value_or(settings.support ? geometricWeight : result_->sliced->grams)
        : geometricWeight, 'g', 6);
    // The clipboard template uses fixed English labels and decimal points.
    QApplication::clipboard()->setText(QStringLiteral(
        "Part: %1\n\n"
        "Lenght: %2\nWidth: %3\nHeight: %4\nVolume: %5\n\n"
        "Printing Material: %6\nColor : \n\n"
        "Nozzle: %7 mm\nLayerheight: %8 mm\nShells: %9\nInfill density: %10 %\n"
        "Print speed: %11 mm/s\nSupport: %12\n\n"
        "Net weight: ~ %13g\nPrint time: ~ %14\n\n"
        "HS Code: 39269097\nCountry of Origin: Federal Republic of Germany")
        .arg(fileName_, length(size.x()), length(size.y()), length(size.z()), volume,
            QString::fromLatin1(material.name), QString::number(settings.nozzle), QString::number(settings.layerHeight),
            QString::number(settings.shells), QString::number(settings.infill * 100),
            QString::number(settings.speed), settings.support ? QStringLiteral("yes") : QStringLiteral("no"),
            weight, time));
    copy_->confirmCopy();
}

QString CostEstimatorPanel::calculationMessage() const
{
    if (calculation_ && !*calculation_->cancel) {
        if (!calculation_->phase)
            return tr("Calculating…");
        switch (*calculation_->phase) {
        case EstimatePhase::Validate: return tr("Checking print job…");
        case EstimatePhase::LoadModel: return tr("Loading model…");
        case EstimatePhase::Arrange: return tr("Arranging parts…");
        case EstimatePhase::Slice: return tr("Calculating toolpaths…");
        case EstimatePhase::Simulate: return tr("Simulating print time and material…");
        case EstimatePhase::Finalize: return tr("Preparing estimate…");
        case EstimatePhase::Done: return tr("Calculation complete");
        case EstimatePhase::Mesh: return tr("Processing the mesh…");
        case EstimatePhase::Perimeters: return tr("Generating perimeters…");
        case EstimatePhase::Infill: return tr("Generating infill…");
        case EstimatePhase::Supports: return tr("Checking support areas…");
        case EstimatePhase::ExportGcode: return tr("Generating GCODE");
        }
    }
    if (!result_ || result_->errorCode.isEmpty())
        return {};
    if (result_->errorCode == QStringLiteral("DOES_NOT_FIT"))
        return tr("ApiumSlicer could not fit all parts on one plate.");
    if (result_->errorCode == QStringLiteral("INVALID_MODEL"))
        return tr("ApiumSlicer rejected the model.");
    if (result_->errorCode == QStringLiteral("INVALID_CONFIG"))
        return tr("ApiumSlicer rejected the print settings.");
    if (result_->errorCode == QStringLiteral("INVALID_RESPONSE"))
        return tr("ApiumSlicer returned an invalid estimate.");
    return tr("ApiumSlicer could not complete the estimate.");
}

void CostEstimatorPanel::updateCalculationMessage()
{
    auto message = calculationMessage();
    QString elapsedText;
    if (calculation_ && !*calculation_->cancel) {
        const auto seconds = calculation_->elapsed.elapsed() / 1000;
        const auto elapsed = QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
        elapsedText = tr("Elapsed time %1").arg(elapsed);
        if (calculation_->percent >= 0)
            message += QStringLiteral(" · %1%").arg(calculation_->percent);
    }
    calculationMessage_->setText(message);
    calculationElapsed_->setText(elapsedText);
    progress_->setAccessibleName(message);
    progress_->setAccessibleDescription(elapsedText);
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
    const bool calculating = calculation_ && !*calculation_->cancel;
    const auto message = calculationMessage();
    const bool failed = !calculating && result_ && !result_->errorCode.isEmpty();
    calculate_->setText(calculating ? tr("Cancel") : tr("Calculate"));
    resultPages_->setCurrentIndex(calculating || failed ? 1 : 0);
    updateCalculationMessage();
    calculationMessage_->setToolTip(failed ? result_->diagnostic + u'\n' + result_->timings : QString());
    progress_->setVisible(calculating);
    calculationElapsed_->setVisible(calculating);
    if (calculating) {
        progress_->setProgress(calculation_->percent);
        if (!elapsedTimer_.isActive())
            elapsedTimer_.start();
    } else {
        elapsedTimer_.stop();
    }
    const auto &data = input.settings;
    const bool valid = validPrintSettings(data);
    const auto span = [&](PrintRange range, double divisor, int decimals) {
        const double factor = std::pow(10.0, decimals);
        const auto low = std::floor(range.low / divisor * factor + 1e-10) / factor;
        const auto high = std::ceil(range.high / divisor * factor - 1e-10) / factor;
        return tr("%1 – %2").arg(locale.toString(low, 'f', decimals), locale.toString(high, 'f', decimals));
    };
    const bool hasEstimate = valid && result_ && result_->estimate;
    const bool sliced = hasEstimate && result_->sliced;
    const auto source = sliced ? (result_->sliced->approximate ? tr("Approximate estimate from ApiumSlicer.")
        : tr("Sliced with ApiumSlicer using Apium P400 T0 and the selected print settings."))
        : hasEstimate && !result_->slicerIdentity.isEmpty() ? tr("Showing a geometry estimate because ApiumSlicer results are unavailable.")
        : QString();
    const auto format = [&](PrintRange range, double divisor, int decimals) {
        return sliced ? locale.toString(range.central / divisor, 'f', decimals) : span(range, divisor, decimals);
    };
    copy_->setEnabled(active_ && hasEstimate && bounds_.valid && !fileName_.isEmpty()
        && (!sliced || !data.support || result_->sliced->partGrams || result_->estimate->partVolume > 0));
    grams_->setToolTip(source);
    cost_->setToolTip(source);
    auto timeTip = hasEstimate && result_->estimate->timeRangeLimited
        ? tr("The displayed range is limited. Actual print times can fall outside it.") : source;
    if (result_ && !result_->timings.isEmpty())
        timeTip += QStringLiteral("\n\n") + result_->timings;
    time_->setToolTip(timeTip.trimmed());
    if (hasEstimate) {
        const auto &estimate = *result_->estimate;
        const auto &currency = result_->request.currency;
        auto filament = tr("%1 g").arg(format(estimate.grams, 1, estimate.grams.high < 1 ? 2 : 1));
        if (sliced) {
            const auto length = result_->sliced->filamentMillimeters;
            filament += u'\n' + tr("%1 m").arg(locale.toString(length / 1000, 'f', length < 100 ? 4 : 2));
        }
        grams_->setText(filament);
        if (sliced) {
            time_->setText(formatPrintDuration(estimate.seconds.central));
        } else {
            const auto low = formatPrintDuration(estimate.seconds.low);
            const auto high = formatPrintDuration(std::ceil(estimate.seconds.high / 60) * 60);
            time_->setText(low == high ? low : tr("%1 – %2").arg(low, high));
        }
        const int currencyDecimals = currency == QStringLiteral("JPY") || currency == QStringLiteral("KRW")
            || currency == QStringLiteral("VND") || currency == QStringLiteral("CLP") ? 0 : 2;
        cost_->setText(result_->cost
            ? tr("%1 %2").arg(format(*result_->cost, 1, currencyDecimals), currency)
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
        if (data.speed < minPrintSpeed || data.speed > maxPrintSpeed)
            return status(tr("Enter a speed from %1 to %2 mm/s.").arg(minPrintSpeed).arg(maxPrintSpeed));
        if (data.material < 0)
            return status(tr("Select a material."));
        if (data.shells == 0 && data.infill == 0)
            return status(tr("Set at least one shell or a positive infill density."));
        return status(tr("Layer height must be between %1 and %2 mm for this nozzle.")
            .arg(locale.toString(height_->minimum()), locale.toString(height_->maximum())));
    }
    if (calculating)
        return status(message, true);
    if (failed)
        return status(message, true);
    if (!result_)
        return status({}, true);
    if (!hasEstimate)
        return status(tr("A print estimate is unavailable for this model."), true);
    if (sliced)
        status(input.materialRate && input.machineRate ? source : tr("Enter both rates to see the cost estimate."), true);
    else if (geometry_ && geometry_->overlapping)
        status(tr("Parts overlap. The estimate may count some material twice."), true);
    else if (result_->estimate->approximate)
        status(tr("Fine or complex geometry increases the uncertainty of this estimate."), true);
    else if (!input.materialRate || !input.machineRate)
        status(tr("Enter both rates to see the cost estimate."), true);
    else
        status({}, true);
}

}
