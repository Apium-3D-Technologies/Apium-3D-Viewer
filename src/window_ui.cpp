#include "window.hpp"
#include "cost_estimator_panel.hpp"
#include "overlays.hpp"
#include "file_associations.hpp"

#include <QApplication>
#include <QActionGroup>
#include <QBoxLayout>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDebug>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFont>
#include <QFileInfo>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGridLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QImage>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QProgressBar>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QTreeWidget>
#include <QVariantAnimation>
#include <algorithm>
#include <cmath>
#include <functional>
#include <numeric>

namespace apium {
namespace {
constexpr int margin = 10;
constexpr int visibilityColumn = 1;
constexpr int settingRowHeight = 28;
constexpr QSize toolbarIconSize(25, 25);
constexpr int dropIconSourceSize = 66;
constexpr int firstRole = Qt::UserRole;
constexpr int endRole = Qt::UserRole + 1;
constexpr int unnamedRole = Qt::UserRole + 2;
constexpr int partIndexRole = Qt::UserRole + 3;
const std::array units{QString{}, QStringLiteral("µm"), QStringLiteral("mm"), QStringLiteral("cm"),
                       QStringLiteral("m"), QStringLiteral("in"), QStringLiteral("ft")};

int dropIconSidePadding(int size)
{
    return qRound(size / 8.0);
}

class PartsTree final : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;

protected:
    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        // Qt sends a double-click instead of the second press. Treat the eye
        // as a button and let the normal release check the clicked cell.
        if (event->button() == Qt::LeftButton && indexAt(event->position().toPoint()).column() == visibilityColumn)
            QTreeWidget::mousePressEvent(event);
        else
            QTreeWidget::mouseDoubleClickEvent(event);
    }
};

class EditableSlicerName final : public QLabel {
public:
    using QLabel::QLabel;
    std::function<void()> edit;

protected:
    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && edit) {
            edit();
            event->accept();
            return;
        }
        QLabel::mouseDoubleClickEvent(event);
    }
};

using ui::OverlayComboBox;
using ui::SettingsSwitch;

QIcon colorSwatch(QColor color)
{
    QPixmap pixmap(36, 36);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QColor(127, 127, 127, 170));
    painter.setBrush(color);
    painter.drawRoundedRect(QRectF(1, 1, 16, 16), 4, 4);
    painter.end();
    return QIcon(pixmap);
}

class SaturationValueField final : public QWidget {
public:
    SaturationValueField()
    {
        setMinimumSize(270, 158);
        setFocusPolicy(Qt::StrongFocus);
    }

    void setChannels(qreal hue, qreal saturation, qreal value)
    {
        hue_ = hue;
        selected_ = {saturation, 1 - value};
        update();
    }

    std::function<void(qreal, qreal)> changed;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto area = fieldRect();
        QLinearGradient saturation(area.topLeft(), area.topRight());
        saturation.setColorAt(0, Qt::white);
        saturation.setColorAt(1, QColor::fromHsvF(hue_, 1, 1));
        QLinearGradient value(area.topLeft(), area.bottomLeft());
        value.setColorAt(0, Qt::transparent);
        value.setColorAt(1, Qt::black);
        painter.setPen(Qt::NoPen);
        for (const auto &gradient : {saturation, value}) {
            painter.setBrush(gradient);
            painter.drawRoundedRect(area, 7, 7);
        }
        painter.setBrush(Qt::NoBrush);
        if (hasFocus()) {
            painter.setPen(palette().color(QPalette::WindowText));
            painter.drawRoundedRect(area.adjusted(-2, -2, 2, 2), 8, 8);
        }
        const auto marker = area.topLeft() + QPointF(selected_.x() * area.width(), selected_.y() * area.height());
        painter.setPen(QPen(Qt::black, 4));
        painter.drawEllipse(marker, 5, 5);
        painter.setPen(QPen(Qt::white, 2));
        painter.drawEllipse(marker, 5, 5);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton)
            selectAt(event->position());
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (event->buttons().testFlag(Qt::LeftButton))
            selectAt(event->position());
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        const qreal step = event->modifiers().testFlag(Qt::ShiftModifier) ? 0.05 : 0.01;
        QPointF delta;
        switch (event->key()) {
        case Qt::Key_Left: delta.setX(-step); break;
        case Qt::Key_Right: delta.setX(step); break;
        case Qt::Key_Up: delta.setY(-step); break;
        case Qt::Key_Down: delta.setY(step); break;
        default: QWidget::keyPressEvent(event); return;
        }
        select(selected_ + delta);
    }

private:
    QRectF fieldRect() const { return QRectF(rect()).adjusted(7, 7, -7, -7); }

    void selectAt(QPointF position)
    {
        const auto area = fieldRect();
        select({(position.x() - area.x()) / area.width(), (position.y() - area.y()) / area.height()});
    }

    void select(QPointF value)
    {
        if (changed)
            changed(std::clamp(value.x(), 0.0, 1.0), 1 - std::clamp(value.y(), 0.0, 1.0));
    }

    qreal hue_ = 0;
    QPointF selected_;
};

class OverlayTooltip final : public QLabel {
public:
    explicit OverlayTooltip(QWidget *stage)
        : QLabel(stage), owner_(stage->window())
    {
        setObjectName(QStringLiteral("overlayTooltip"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setTextFormat(Qt::PlainText);
        hide();
        timeout_.setSingleShot(true);
        connect(&timeout_, &QTimer::timeout, this, &QWidget::hide);
        qApp->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::ToolTip) {
            const auto *widget = qobject_cast<QWidget *>(watched);
            if (!widget || !parentWidget()->isAncestorOf(widget) || widget->window() != owner_)
                return false;
            const auto *help = static_cast<QHelpEvent *>(event);
            auto text = widget->toolTip();
            auto region = widget->rect();
            if (const auto *tree = qobject_cast<QTreeWidget *>(widget->parentWidget()); tree && widget == tree->viewport()) {
                const auto index = tree->indexAt(help->pos());
                text = index.data(Qt::ToolTipRole).toString();
                region = tree->visualRect(index);
            }
            if (text.isEmpty())
                return false;
            source_ = widget;
            region_ = region;
            setText(text);
            const auto *stage = parentWidget();
            const auto cursor = stage->mapFromGlobal(help->globalPos());
            const auto available = stage->rect().adjusted(4, 4, -4, -4);
            setWordWrap(false);
            const auto natural = sizeHint();
            const int tipWidth = std::min({natural.width(), 360, available.width()});
            setWordWrap(tipWidth < natural.width());
            resize(tipWidth, wordWrap() ? heightForWidth(tipWidth) : natural.height());
            const int right = available.right() + 1 - width();
            const int bottom = available.bottom() + 1 - height();
            const int y = cursor.y() + 12 <= bottom ? cursor.y() + 12 : cursor.y() - height() - 6;
            move(std::clamp(cursor.x() + 8, available.left(), std::max(available.left(), right)),
                 std::clamp(y, available.top(), std::max(available.top(), bottom)));
            show();
            raise();
            timeout_.start(widget->toolTipDuration() >= 0 ? widget->toolTipDuration() : 5000);
            return true;
        }
        if (!isVisible())
            return false;
        switch (event->type()) {
        case QEvent::Leave:
        case QEvent::Hide:
            if (watched == source_ || watched == owner_)
                hide();
            break;
        case QEvent::MouseMove:
            if (!source_ || !region_.contains(source_->mapFromGlobal(static_cast<QMouseEvent *>(event)->globalPosition().toPoint())))
                hide();
            break;
        case QEvent::MouseButtonPress:
        case QEvent::KeyPress:
        case QEvent::Wheel:
        case QEvent::WindowDeactivate:
            hide();
            break;
        default:
            break;
        }
        return false;
    }

private:
    QWidget *owner_;
    QPointer<const QWidget> source_;
    QRect region_;
    QTimer timeout_;
};

QToolButton *button(QWidget *parent, const char *name, bool checkable = false)
{
    auto *control = new QToolButton(parent);
    control->setObjectName(QString::fromLatin1(name));
    control->setFocusPolicy(Qt::TabFocus);
    control->setCheckable(checkable);
    control->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    control->setIconSize(QSize(20, 20));
    return control;
}

void caption(QToolButton *control, const QString &text)
{
    control->setText(text);
    control->setAccessibleName(text);
    control->setToolTip(text);
}

QToolButton *slicerSettingsButton(QWidget *parent, const char *name, bool checkable = false)
{
    auto *action = button(parent, name, checkable);
    action->setProperty("slicerSettingsAction", true);
    action->setToolButtonStyle(Qt::ToolButtonIconOnly);
    action->setFixedSize(28, 28);
    action->setIconSize(QSize(16, 16));
    return action;
}

QIcon toolbarLogo(const QIcon &icon)
{
    constexpr int scale = 3;
    const auto pixels = icon.pixmap(toolbarIconSize * scale).toImage().convertToFormat(QImage::Format_ARGB32);
    QRect visible;
    for (int y = 0; y < pixels.height(); ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
        for (int x = 0; x < pixels.width(); ++x)
            if (qAlpha(line[x]) >= 64)
                visible |= QRect(x, y, 1, 1);
    }
    if (visible.isEmpty())
        return icon;

    // Native application icons often include a transparent margin around the artwork.
    return QIcon(QPixmap::fromImage(pixels.copy(visible.adjusted(-scale, -scale, scale, scale))));
}

void surface(QWidget *widget)
{
    widget->setProperty("surface", true);
    widget->setAttribute(Qt::WA_StyledBackground);
}

std::pair<std::size_t, std::size_t> range(const QTreeWidgetItem &item)
{
    return {item.data(0, firstRole).toULongLong(), item.data(0, endRole).toULongLong()};
}

void updateStyle(QWidget *widget)
{
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}
}

void ViewerWindow::buildOverlays()
{
    divider_ = new QWidget(stage_);
    divider_->setObjectName(QStringLiteral("compareDivider"));
    divider_->setAttribute(Qt::WA_StyledBackground);
    divider_->setAttribute(Qt::WA_TransparentForMouseEvents);
    displayTools_ = new QFrame(stage_);
    displayTools_->setObjectName(QStringLiteral("displayTools"));
    surface(displayTools_);
    auto *displayLayout = new QHBoxLayout(displayTools_);
    displayLayout->setContentsMargins(3, 3, 3, 3);
    displayLayout->setSpacing(1);
    constexpr std::array displayNames{"solidDisplay", "meshDisplay", "xrayDisplay"};
    for (std::size_t i = 0; i < displayModes_.size(); ++i) {
        auto *tool = button(displayTools_, displayNames[i], true);
        tool->setToolButtonStyle(Qt::ToolButtonIconOnly);
        tool->setIconSize(QSize(22, 22));
        tool->setFixedSize(30, 30);
        displayLayout->addWidget(tool);
        displayModes_[i] = tool;
        connect(tool, &QToolButton::clicked, this, [this, i] { setDisplay(Display(i)); });
    }
    toolbar_ = new QFrame(stage_);
    toolbar_->setObjectName(QStringLiteral("toolbar"));
    surface(toolbar_);
    auto *toolsLayout = new QHBoxLayout(toolbar_);
    toolsLayout->setContentsMargins(5, 5, 5, 5);
    toolsLayout->setSpacing(4);
    constexpr std::array names{"settingsTool", "sectionTool", "compareTool", "statsTool", "measureTool",
                               "alignTool", "exportTool", "costEstimatorTool"};
    for (std::size_t i = 0; i < tools_.size(); ++i) {
        tools_[i] = button(toolbar_, names[i], true);
        tools_[i]->setIconSize(toolbarIconSize);
        tools_[i]->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        toolsLayout->addWidget(tools_[i]);
    }
    connect(tools_[0], &QToolButton::clicked, this, &ViewerWindow::setSettingsOpen);
    connect(tools_[1], &QToolButton::clicked, this, [this](bool on) { setPanel(on ? Panel::Section : Panel::None); });
    connect(tools_[2], &QToolButton::clicked, this, &ViewerWindow::setSplit);
    connect(tools_[3], &QToolButton::clicked, this, [this](bool on) { setPanel(on ? Panel::Stats : Panel::None); });
    connect(tools_[4], &QToolButton::clicked, this, [this](bool on) { setPanel(on ? Panel::Measure : Panel::None); });
    connect(tools_[5], &QToolButton::clicked, this, [this](bool on) {
        if (on)
            setPanel(Panel::None);
        setPick(on ? Pick::Align : Pick::None);
    });

    connect(tools_[6], &QToolButton::clicked, this, [this] { requestModelAction({}); });
    connect(tools_[7], &QToolButton::clicked, this, [this](bool on) { setPanel(on ? Panel::CostEstimator : Panel::None); });
    slicerOverflow_ = button(toolbar_, "slicerOverflow", true);
    slicerOverflow_->setIconSize(toolbarIconSize);
    toolsLayout->addWidget(slicerOverflow_);
    slicerOverflow_->hide();
    connect(slicerOverflow_, &QToolButton::clicked, this, [this] {
        QMenu menu(stage_);
        menu.setObjectName(QStringLiteral("slicerOverflowMenu"));
        ui::prepareDropdown(menu);
        for (std::size_t i = 0; i < slicerControls_.size(); ++i) {
            const auto *tool = slicerControls_[i].tool;
            const auto &id = slicers_[i].id;
            if (tool->isHidden() && shownSlicers_.contains(id)) {
                if (pendingModelAction_ && pendingModelAction_->slicerId == id) {
                    requestModelAction({id});
                    return;
                }
                auto *action = menu.addAction(tool->icon(), tool->text());
                action->setEnabled(tool->isEnabled());
                action->setData(id);
            }
        }
        menu.ensurePolished();
        const auto anchor = slicerOverflow_->mapToGlobal(QPoint(slicerOverflow_->width(), slicerOverflow_->height() + 8));
        if (const auto *selected = menu.exec(anchor - QPoint(menu.sizeHint().width(), 0)))
            requestModelAction({selected->data().toString()});
        else
            refreshUi();
    });

    unit_ = button(stage_, "unitBadge");
    surface(unit_);
    unit_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    unit_->setLayoutDirection(Qt::RightToLeft);
    unit_->setIconSize(QSize(12, 12));
    connect(unit_, &QToolButton::clicked, this, &ViewerWindow::showUnits);
    cube_ = new ui::OrientationCube(stage_);
    cube_->dragged = [this](QPointF delta) { view_->orbitFromCube(delta); };
    cube_->chosen = [this](QVector3D direction) {
        const int side = view_->activeSide();
        if (pickFor(side) == Pick::Section) {
            setCutPlane(side, {documents_[side].scene->bounds.center(), direction});
            return;
        }
        view_->orient(0, direction, true);
        if (split_)
            view_->orient(1, direction, true);
    };

    settingsBackdrop_ = new QWidget(stage_);
    settingsBackdrop_->setObjectName(QStringLiteral("settingsBackdrop"));
    settingsBackdrop_->setAttribute(Qt::WA_StyledBackground);
    settingsBackdrop_->hide();
    settingsOverlay_ = makeInspector("settingsOverlay");
    auto *settingsShadow = new QGraphicsDropShadowEffect(settingsOverlay_);
    settingsShadow->setBlurRadius(36);
    settingsShadow->setOffset(0, 10);
    settingsShadow->setColor(QColor(0, 0, 0, 135));
    settingsOverlay_->setGraphicsEffect(settingsShadow);
    settingsOverlay_->hide();
    buildInspectors();
}

QScrollArea *ViewerWindow::makeInspector(const char *name)
{
    auto *scroll = new QScrollArea(stage_);
    scroll->setObjectName(QString::fromLatin1(name));
    surface(scroll);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->viewport()->setAutoFillBackground(false);
    return scroll;
}

void ViewerWindow::restoreShownSlicers()
{
    shownSlicers_.clear();
    if (settings_.contains(QStringLiteral("shownSlicers"))) {
        shownSlicers_ = settings_.value(QStringLiteral("shownSlicers")).toStringList();
    } else if (settings_.contains(QStringLiteral("hiddenSlicers"))) {
        const auto hidden = settings_.value(QStringLiteral("hiddenSlicers")).toStringList();
        for (const auto &app : slicers_)
            if (!hidden.contains(app.id))
                shownSlicers_.append(app.id);
        if (!discoveryPending_)
            settings_.setValue(QStringLiteral("shownSlicers"), shownSlicers_);
    } else if (!slicers_.empty()) {
        shownSlicers_.append(slicers_.front().id);
    }
}

void ViewerWindow::ensureSettings()
{
    if (settingsTitle_)
        return;
    for (const auto &path : settings_.value(QStringLiteral("customSlicers")).toStringList()) {
        if (!QDir::isAbsolutePath(path))
            continue;
        auto app = SlicerApplication::fromCustomPath(path);
        if (!slicerById(app.id))
            slicers_.push_back(std::move(app));
    }
    const auto savedNames = settings_.value(QStringLiteral("slicerNames")).toMap();
    for (auto &app : slicers_) {
        const auto name = savedNames.value(app.id).toString().trimmed();
        if (!name.isEmpty())
            app.name = name;
    }
    std::ranges::stable_sort(slicers_, [](const auto &first, const auto &second) {
        return first.name.compare(second.name, Qt::CaseInsensitive) < 0;
    });
    restoreShownSlicers();
    auto *container = new QWidget(settingsOverlay_);
    container->setObjectName(QStringLiteral("settingsPanel"));
    container->installEventFilter(this);
    auto *settingsPage = new QVBoxLayout(container);
    settingsTitle_ = new QLabel(container);
    settingsTitle_->setObjectName(QStringLiteral("settingsTitle"));
    settingsTitle_->setProperty("heading", true);
    settingsTitle_->setWordWrap(true);
    settingsPage->setContentsMargins(12, 8, 12, 12);
    settingsPage->setSpacing(6);
    settingsOverlay_->setWidget(settingsPage->parentWidget());
    settingsPage->parentWidget()->setAutoFillBackground(false);
    settingsHeader_ = new QGridLayout;
    settingsHeader_->setVerticalSpacing(0);
    settingsHeader_->setHorizontalSpacing(8);
    settingsHeader_->setColumnStretch(0, 1);
    settingsHeader_->setColumnStretch(2, 1);
    settingsHeader_->addWidget(settingsTitle_, 0, 0, Qt::AlignLeading | Qt::AlignVCenter);
    const auto version = QCoreApplication::applicationVersion();
    if (!version.isEmpty()) {
        settingsVersion_ = new QLabel(QStringLiteral("v") + version, container);
        settingsVersion_->setObjectName(QStringLiteral("settingsVersion"));
        settingsVersion_->setTextFormat(Qt::PlainText);
        settingsVersion_->setProperty("secondary", true);
        settingsHeader_->addWidget(settingsVersion_, 0, 1, Qt::AlignCenter);
    }
    settingsClose_ = button(nullptr, "settingsClose");
    settingsClose_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    settingsClose_->setFixedSize(32, 32);
    settingsHeader_->addWidget(settingsClose_, 0, 2, Qt::AlignTrailing | Qt::AlignVCenter);
    settingsPage->addLayout(settingsHeader_);
    connect(settingsClose_, &QToolButton::clicked, this, [this] { setSettingsOpen(false); });
    settingsCardsLayout_ = new QGridLayout;
    settingsCardsLayout_->setSpacing(8);
    settingsPage->addLayout(settingsCardsLayout_);
    std::array<QGridLayout *, 4> forms{};
    constexpr std::array cardNames{"settingsAppearance", "settingsSpaceMouse", "settingsModels", "settingsSlicers"};
    for (std::size_t i = 0; i < forms.size(); ++i) {
        auto *card = new QFrame(settingsPage->parentWidget());
        card->setObjectName(QString::fromLatin1(cardNames[i]));
        card->setProperty("settingsCard", true);
        auto *form = new QGridLayout(card);
        form->setContentsMargins(12, 8, 12, 8);
        form->setHorizontalSpacing(8);
        form->setVerticalSpacing(4);
        form->setColumnStretch(0, 1);
        auto *title = new QLabel;
        title->setProperty("heading", true);
        title->setIndent(0);
        title->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        if (i != 3)
            form->addWidget(title, 0, 0, 1, 2);
        settingsCards_[i] = card;
        settingsCardTitles_[i] = title;
        forms[i] = form;
    }
    forms[0]->setColumnMinimumWidth(1, 152);
    forms[2]->setColumnMinimumWidth(1, 132);
    fileAssociationsLabel_ = new QLabel;
    fileAssociationsLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    fileAssociationsLabel_->setWordWrap(true);
    fileAssociationsButton_ = button(nullptr, "fileAssociationsButton");
    fileAssociationsButton_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    fileAssociationsButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    fileAssociationsButton_->setMinimumHeight(settingRowHeight);
    fileAssociationsLabel_->setBuddy(fileAssociationsButton_);
    forms[2]->addWidget(fileAssociationsLabel_, 1, 0);
    forms[2]->addWidget(fileAssociationsButton_, 1, 1);
    connect(fileAssociationsButton_, &QToolButton::clicked, this, &ViewerWindow::showFileAssociations);
    theme_ = new OverlayComboBox;
    theme_->setObjectName(QStringLiteral("themeSetting"));
    locale_ = new OverlayComboBox;
    locale_->setObjectName(QStringLiteral("languageSetting"));
    locale_->setIconSize(QSize(16, 16));
    currency_ = new OverlayComboBox;
    currency_->setObjectName(QStringLiteral("currencySetting"));
    currencyMode_ = settings_.value(QStringLiteral("currencyMode")).toString();
    defaultDisplayControl_ = new OverlayComboBox;
    defaultDisplayControl_->setObjectName(QStringLiteral("defaultDisplaySetting"));
    assumedUnit_ = new OverlayComboBox;
    resolutionControl_ = new OverlayComboBox;
    resolutionControl_->setObjectName(QStringLiteral("resolutionSetting"));
    decimals_ = new OverlayComboBox;
    decimals_->setObjectName(QStringLiteral("decimalPlacesSetting"));
    linked_ = new SettingsSwitch;
    linked_->setObjectName(QStringLiteral("linkedCamerasSwitch"));
    legacySpaceMouse_ = new SettingsSwitch;
    legacySpaceMouse_->setObjectName(QStringLiteral("legacySpaceMouseSetting"));
    legacySpaceMouse_->setChecked(settings_.value(QStringLiteral("spaceMouseLegacy"), false).toBool());
    const auto speedPercent = [this](const QString &oldKey, float baseline) {
        const auto oldValue = settings_.value(oldKey);
        return oldValue.isValid() ? qRound(oldValue.toInt() / baseline) : 100;
    };
    spaceMouseRotation_ = new QSlider(Qt::Horizontal);
    spaceMouseRotation_->setObjectName(QStringLiteral("spaceMouseRotationSetting"));
    spaceMouseRotation_->setRange(0, 200);
    const auto previousRotation = settings_.value(QStringLiteral("spaceMouseRotationPercent"));
    const int rotationPercent = previousRotation.isValid() ? qRound(previousRotation.toInt() / 0.75f)
        : speedPercent(QStringLiteral("spaceMouseRotation"), spaceMouseRotationAt100Percent);
    spaceMouseRotation_->setValue(settings_.value(QStringLiteral("spaceMouseRotationPercentV2"), rotationPercent).toInt());
    spaceMouseZoom_ = new QSlider(Qt::Horizontal);
    spaceMouseZoom_->setObjectName(QStringLiteral("spaceMouseZoomSetting"));
    spaceMouseZoom_->setRange(0, 200);
    spaceMouseZoom_->setValue(settings_.value(QStringLiteral("spaceMouseZoomPercent"),
        speedPercent(QStringLiteral("spaceMouseZoom"), spaceMouseZoomAt100Percent)).toInt());
    surfaceColorSetting_ = button(nullptr, "defaultSurfaceColorSetting");
    surface(surfaceColorSetting_);
    surfaceColorSetting_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    surfaceColorSetting_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    surfaceColorSetting_->setIcon(colorSwatch(defaultSurfaceColor_));
    surfaceColorSetting_->setText(defaultSurfaceColor_.name().toUpper());
    connect(surfaceColorSetting_, &QToolButton::clicked, this, &ViewerWindow::chooseSurfaceColor);
    auto *originalModelColors = new SettingsSwitch;
    originalModelColors->setObjectName(QStringLiteral("showOriginalModelColorsSetting"));
    originalModelColors->setChecked(settings_.value(QStringLiteral("showOriginalModelColors"), false).toBool());
    view_->setShowOriginalModelColors(originalModelColors->isChecked());
    connect(originalModelColors, &QCheckBox::toggled, this, [this](bool show) {
        settings_.setValue(QStringLiteral("showOriginalModelColors"), show);
        view_->setShowOriginalModelColors(show);
        refreshDimensions();
    });
    const auto option = [&](const QString &key, bool fallback, auto apply) {
        auto *toggle = new SettingsSwitch;
        toggle->setObjectName(key + QStringLiteral("Setting"));
        toggle->setChecked(settings_.value(key, fallback).toBool());
        connect(toggle, &QCheckBox::toggled, this, [this, key, apply](bool enabled) {
            settings_.setValue(key, enabled);
            apply(enabled);
        });
        return toggle;
    };
    auto *textures = option(QStringLiteral("textures"), true, [this](bool on) { view_->setTextures(on); });
    auto *studio = option(QStringLiteral("studioLighting"), false, [this](bool on) { view_->setStudioLighting(on); });
    auto *antialiasing = option(QStringLiteral("antialiasing"), false, [this](bool on) { view_->setSampleCount(on ? 4 : 1); });
    const std::array<QWidget *, 16> settingControls{
        locale_, currency_, theme_, defaultDisplayControl_, surfaceColorSetting_, assumedUnit_,
        resolutionControl_, originalModelColors, decimals_, linked_, spaceMouseRotation_, spaceMouseZoom_, legacySpaceMouse_,
        textures, studio, antialiasing};
    constexpr std::array cardFor{0, 0, 0, 0, 0, 2, 0, 0, 2, 2, 1, 1, 1, 0, 0, 0};
    std::array<int, 3> nextRow{1, 1, 2};
    for (std::size_t i = 0; i < settingControls.size(); ++i) {
        auto *control = settingControls[i];
        auto *combo = qobject_cast<QComboBox *>(control);
        if (combo) {
            // The Appearance grid owns the width when translated items change.
            combo->setSizeAdjustPolicy(cardFor[i] == 0 ? QComboBox::AdjustToMinimumContentsLengthWithIcon
                                                     : QComboBox::AdjustToContents);
            combo->setMinimumHeight(settingRowHeight);
        }
        auto *label = settingLabels_[i] = new QLabel;
        // Let control rows absorb extra height so each heading stays at the top.
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
        label->setWordWrap(true);
        label->setBuddy(control);
        const int card = cardFor[i];
        if (card == 0)
            control->setAttribute(Qt::WA_LayoutUsesWidgetRect);
        auto *form = forms[card];
        const int row = nextRow[card]++;
        form->addWidget(label, row, 0);
        if (auto *slider = qobject_cast<QSlider *>(control)) {
            auto *value = new QLabel;
            value->setProperty("secondary", true);
            value->setAlignment(Qt::AlignTrailing | Qt::AlignVCenter);
            form->addWidget(value, row, 1);
            const int sliderRow = nextRow[card]++;
            form->setRowMinimumHeight(sliderRow, 18);
            form->addWidget(slider, sliderRow, 0, 1, 2, Qt::AlignTop);
            slider->setSingleStep(5);
            slider->setPageStep(25);
            spaceMouseValues_[slider == spaceMouseRotation_ ? 0 : 1] = value;
        } else {
            form->setRowMinimumHeight(row, settingRowHeight);
            form->addWidget(control, row, 1, qobject_cast<QCheckBox *>(control) ? Qt::AlignTrailing : Qt::Alignment{});
        }
    }
    surfaceColorSetting_->setMinimumHeight(settingRowHeight);
    theme_->addItems({QString(), QString(), QString()});
    locale_->addItem(QStringLiteral("English"), QStringLiteral("en"));
    locale_->addItem(QStringLiteral("Deutsch"), QStringLiteral("de"));
    locale_->addItem(QStringLiteral("简体中文"), QStringLiteral("zh_CN"));
    locale_->addItem(QStringLiteral("हिन्दी"), QStringLiteral("hi"));
    locale_->addItem(QStringLiteral("Español"), QStringLiteral("es"));
    locale_->addItem(QStringLiteral("Français"), QStringLiteral("fr"));
    locale_->addItem(QStringLiteral("العربية"), QStringLiteral("ar"));
    locale_->addItem(QString(), QStringLiteral("system"));
    defaultDisplayControl_->addItems({QString(), QString(), QString()});
    for (const auto mode : {Resolution::Adaptive, Resolution::Low, Resolution::Medium,
                            Resolution::High, Resolution::ExtraHigh})
        resolutionControl_->addItem({}, int(mode));
    for (int places = 0; places <= maxDecimalPlaces; ++places)
        decimals_->addItem(QString::number(places));
    for (const auto &unit : units)
        assumedUnit_->addItem(unit.isEmpty() ? QStringLiteral("Auto") : unit, unit);
    auto *slicerHeader = new QFrame;
    slicerHeader->setObjectName(QStringLiteral("slicerSettingsHeader"));
    auto *slicerHeaderLayout = new QHBoxLayout(slicerHeader);
    slicerHeaderLayout->setContentsMargins(0, 0, 0, 2);
    slicerHeaderLayout->setSpacing(4);
    slicerHeaderLayout->addWidget(settingsCardTitles_[3], 1);
    addSlicer_ = slicerSettingsButton(slicerHeader, "addSlicer");
    manageSlicers_ = slicerSettingsButton(slicerHeader, "manageSlicers", true);
    slicerHeaderLayout->addWidget(addSlicer_);
    slicerHeaderLayout->addWidget(manageSlicers_);
    forms[3]->addWidget(slicerHeader, 0, 0, 1, 2);
    connect(addSlicer_, &QToolButton::clicked, this, &ViewerWindow::chooseSlicer);
    connect(manageSlicers_, &QToolButton::toggled, this, [this] {
        updateSlicerRemovalControls();
        layoutOverlays();
    });

    auto *slicerList = new QFrame;
    slicerList->setObjectName(QStringLiteral("slicerSettingsList"));
    slicerSettingsLayout_ = new QGridLayout(slicerList);
    slicerSettingsLayout_->setContentsMargins(0, 0, 0, 0);
    slicerSettingsLayout_->setHorizontalSpacing(10);
    slicerSettingsLayout_->setVerticalSpacing(2);
    forms[3]->addWidget(slicerList, 1, 0, 1, 2);
    noInstalledSlicers_ = new QLabel;
    noInstalledSlicers_->setProperty("secondary", true);
    noInstalledSlicers_->setWordWrap(true);
    slicerSettingsLayout_->addWidget(noInstalledSlicers_, 0, 0);
    for (const auto &app : slicers_)
        addSlicerControls(app);
    updateSlicerRemovalControls();
    layoutSlicerSettings(1);
    settingsPage->addStretch();
    connect(theme_, &QComboBox::currentIndexChanged, this, [this](int at) {
        if (!syncingUi_ && at >= 0)
            setTheme(Theme(at));
    });
    connect(locale_, &QComboBox::currentIndexChanged, this, [this](int at) {
        if (!syncingUi_ && at >= 0) {
            const auto mode = locale_->itemData(at).toString();
            settings_.setValue(QStringLiteral("languageMode"), mode);
            setLanguage(mode);
        }
    });
    connect(currency_, &QComboBox::currentIndexChanged, this, [this](int at) {
        if (at < 0)
            return;
        currencyMode_ = currency_->itemData(at).toString();
        settings_.setValue(QStringLiteral("currencyMode"), currencyMode_);
        refreshCurrency();
    });
    connect(defaultDisplayControl_, &QComboBox::currentIndexChanged, this, [this](int at) {
        if (!syncingUi_ && at >= 0) {
            defaultDisplay_ = Display(at);
            settings_.setValue(QStringLiteral("displayMode"), at);
        }
    });
    connect(assumedUnit_, &QComboBox::currentIndexChanged, this, [this](int at) {
        if (!syncingUi_ && at >= 0) {
            defaultUnit_ = units[at];
            settings_.setValue(QStringLiteral("defaultUnit"), defaultUnit_);
            refreshUi();
            refreshDimensions();
        }
    });
    connect(resolutionControl_, &QComboBox::currentIndexChanged, this, [this](int at) {
        if (!syncingUi_ && at >= 0) {
            const int mode = resolutionControl_->itemData(at).toInt();
            resolution_ = Resolution(mode);
            settings_.setValue(QStringLiteral("resolution"), mode);
            updateRenderResolution();
        }
    });
    connect(decimals_, &QComboBox::currentIndexChanged, this, [this](int at) {
        if (!syncingUi_ && at >= 0) {
            decimalPlaces_ = at;
            settings_.setValue(QStringLiteral("decimalPlaces"), decimalPlaces_);
            refreshUi();
            refreshDimensions();
        }
    });
    connect(linked_, &QCheckBox::toggled, this, [this](bool on) {
        if (!syncingUi_) {
            settings_.setValue(QStringLiteral("linkedCameras"), on);
            view_->setLinked(on);
        }
    });
    connect(spaceMouseRotation_, &QSlider::valueChanged, this, [this](int value) {
        settings_.setValue(QStringLiteral("spaceMouseRotationPercentV2"), value);
        applySpaceMouseSettings();
    });
    connect(spaceMouseZoom_, &QSlider::valueChanged, this, [this](int value) {
        settings_.setValue(QStringLiteral("spaceMouseZoomPercent"), value);
        applySpaceMouseSettings();
    });
    connect(legacySpaceMouse_, &QCheckBox::toggled, this, [this](bool on) {
        settings_.setValue(QStringLiteral("spaceMouseLegacy"), on);
        applySpaceMouseSettings();
    });

    translateSettings();
    syncingUi_ = true;
    syncSettings();
    syncingUi_ = false;
    settingsClose_->setIcon(ui::icon(ui::Icon::Clear, colors_));
    styleSlicerControls();
    refreshUi();
}

void ViewerWindow::buildInspectors()
{
    const auto page = [&](QScrollArea *parent, const char *name, QLabel *&title) {
        auto *widget = new QWidget(parent);
        widget->setObjectName(QString::fromLatin1(name));
        widget->installEventFilter(this);
        widget->hide();
        auto *layout = new QVBoxLayout(widget);
        layout->setContentsMargins(11, 9, 11, 10);
        layout->setSpacing(8);
        title = new QLabel(widget);
        title->setProperty("heading", true);
        title->setWordWrap(true);
        layout->addWidget(title);
        return layout;
    };

    for (int side = 0; side < 2; ++side) {
        auto &ui = sectionUi_[side];
        const auto suffix = side ? QStringLiteral("B") : QString{};
        ui.inspector = makeInspector(side ? "inspectorB" : "inspector");
        auto *sectionPage = page(ui.inspector, side ? "sectionPanelB" : "sectionPanel", ui.title);
        ui.inspector->setWidget(sectionPage->parentWidget());
        sectionPage->parentWidget()->setAutoFillBackground(false);
        ui.inspector->hide();

        auto *axisRow = new QHBoxLayout;
        axisRow->setSpacing(4);
        constexpr std::array axes{"YZ", "XZ", "XY"};
        for (int i = 2; i >= 0; --i) {
            auto *axis = ui.axes[i] = button(nullptr, axes[i], true);
            const auto name = QString::fromLatin1(axes[i]);
            axis->setObjectName(name + suffix);
            axis->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            caption(axis, name);
            axisRow->addWidget(axis);
            connect(axis, &QToolButton::clicked, this, [this, side, i] {
                view_->activate(side);
                axisCut(side, i);
            });
        }
        sectionPage->addLayout(axisRow);
        auto *offsetRow = new QHBoxLayout;
        ui.offsetLabel = new QLabel;
        ui.offset = new QSlider(Qt::Horizontal);
        ui.offset->setObjectName(QStringLiteral("sectionOffset") + suffix);
        ui.offset->setRange(0, 1000);
        ui.offset->setSingleStep(5);
        ui.offsetLabel->setBuddy(ui.offset);
        offsetRow->addWidget(ui.offsetLabel, 0, Qt::AlignVCenter);
        offsetRow->addWidget(ui.offset, 1, Qt::AlignVCenter);
        sectionPage->addLayout(offsetRow);
        ui.offset->installEventFilter(this);
        connect(ui.offset, &QSlider::valueChanged, this, [this, side](int value) {
            if (!syncingUi_) {
                view_->activate(side);
                documents_[side].cutPosition = value / 1000.0f;
                updateCut(side);
            }
        });

        auto *sectionActions = new QHBoxLayout;
        ui.select = button(nullptr, "selectSectionFace", true);
        ui.invert = button(nullptr, "invertSection", true);
        ui.clear = button(nullptr, "clearSection");
        for (auto *control : {ui.select, ui.invert, ui.clear})
            control->setObjectName(control->objectName() + suffix);
        ui.clear->setToolButtonStyle(Qt::ToolButtonIconOnly);
        for (auto *control : {ui.select, ui.invert}) {
            control->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
            control->setIconSize(QSize(24, 24));
            sectionActions->addWidget(control, 1);
        }
        sectionActions->addWidget(ui.clear);
        sectionPage->addLayout(sectionActions);
        sectionPage->addStretch();
        connect(ui.select, &QToolButton::clicked, this, [this, side](bool on) {
            view_->activate(side);
            setSectionPicking(side, on);
        });
        connect(ui.invert, &QToolButton::clicked, this, [this, side](bool on) {
            view_->activate(side);
            documents_[side].flipped = on;
            updateCut(side);
        });
        connect(ui.clear, &QToolButton::clicked, this, [this, side] {
            view_->activate(side);
            clearCut(side);
            if (split_) {
                setSectionPicking(side, true);
                refreshUi();
                refreshDimensions();
            } else {
                setPanel(Panel::None);
            }
        });
    }

    for (int side = 0; side < 2; ++side) {
        auto &stats = statsUi_[side];
        stats.inspector = makeInspector(side == 0 ? "statsInspectorA" : "statsInspectorB");
        auto *statsWidget = new QWidget;
        statsWidget->setObjectName(side == 0 ? QStringLiteral("statsPanel") : QStringLiteral("statsPanelB"));
        statsWidget->installEventFilter(this);
        auto *statsPage = new QVBoxLayout(statsWidget);
        statsPage->setContentsMargins(11, 9, 11, 10);
        statsPage->setSpacing(8);
        stats.title = new QLabel;
        stats.title->setObjectName(side == 0 ? QStringLiteral("statisticsTitle") : QStringLiteral("statisticsTitleB"));
        stats.title->setProperty("heading", true);
        stats.title->setWordWrap(true);
        statsPage->addWidget(stats.title);
        stats.status = new QLabel;
        stats.status->setWordWrap(true);
        statsPage->addWidget(stats.status);
        auto *statsGrid = new QGridLayout;
        statsGrid->setHorizontalSpacing(7);
        statsGrid->setVerticalSpacing(3);
        statsGrid->setColumnStretch(0, 1);
        constexpr std::array statNames{"statsBounds", "statsDiagonal", "statsArea", "statsVolume",
            "statsVisibleParts", "statsSolids", "statsFaces", "statsMeshes", "statsUniqueMeshes", "statsVertices",
            "statsTriangles", "statsOpenMeshes", "statsBoundaryEdges", "statsMeshesWithErrors",
            "statsNonManifold", "statsWinding", "statsDegenerate"};
        constexpr std::array firstRows{BoxSize, Parts, OpenMeshes};
        for (int i = 0, line = 0; i < StatCount; ++i, ++line) {
            const auto group = std::ranges::find(firstRows, i);
            if (group != firstRows.end()) {
                auto *heading = new QLabel;
                heading->setProperty("statsHeading", true);
                heading->setWordWrap(true);
                stats.headings[group - firstRows.begin()] = heading;
                statsGrid->addWidget(heading, line++, 0, 1, 3);
            }
            auto &row = stats.rows[i];
            row.label = new QLabel;
            row.label->setWordWrap(true);
            row.value = new QLabel;
            row.value->setWordWrap(true);
            row.value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            row.value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
            const auto id = QString::fromLatin1(statNames[i]) + (side == 0 ? QString{} : QStringLiteral("B"));
            row.value->setObjectName(id);
            row.copy = button(nullptr, "copyStat");
            row.copy->setObjectName(id + QStringLiteral("Copy"));
            row.copy->setToolButtonStyle(Qt::ToolButtonIconOnly);
            row.copy->setIconSize(QSize(16, 16));
            statsGrid->addWidget(row.label, line, 0);
            statsGrid->addWidget(row.value, line, 1);
            statsGrid->addWidget(row.copy, line, 2, Qt::AlignVCenter);
            auto *glow = new QGraphicsDropShadowEffect(row.copy);
            glow->setOffset(0, 0);
            glow->setBlurRadius(9);
            glow->setColor(Qt::transparent);
            glow->setEnabled(false);
            row.copy->setGraphicsEffect(glow);
            auto *pulse = new QVariantAnimation(row.copy);
            pulse->setDuration(300);
            pulse->setEasingCurve(QEasingCurve::InOutSine);
            pulse->setStartValue(0.0);
            pulse->setKeyValueAt(0.2, 1.0);
            pulse->setEndValue(0.0);
            connect(pulse, &QVariantAnimation::valueChanged, glow, [glow](const QVariant &strength) {
                auto color = ui::accent;
                color.setAlphaF(strength.toDouble());
                glow->setColor(color);
            });
            connect(pulse, &QVariantAnimation::finished, glow, [glow] { glow->setEnabled(false); });
            connect(row.copy, &QToolButton::clicked, this, [value = row.value, pulse, glow] {
                QApplication::clipboard()->setText(value->text());
                pulse->stop();
                glow->setEnabled(true);
                pulse->start();
            });
        }
        statsPage->addLayout(statsGrid);
        statsPage->addStretch();
        stats.inspector->setWidget(statsWidget);
        statsWidget->setAutoFillBackground(false);
    }

    for (int side : {0, 1}) {
        auto &ui = measureUi_[side];
        const auto suffix = side ? QStringLiteral("B") : QString();
        ui.inspector = makeInspector(side ? "measureInspectorB" : "measureInspector");
        auto *layout = page(ui.inspector, side ? "measurePanelB" : "measurePanel", ui.title);
        layout->setSizeConstraint(QLayout::SetNoConstraint);
        ui.inspector->setWidgetResizable(false);
        ui.inspector->setWidget(layout->parentWidget());
        layout->parentWidget()->setAutoFillBackground(false);
        ui.inspector->hide();

        auto *form = new QGridLayout;
        form->setHorizontalSpacing(8);
        form->setVerticalSpacing(4);
        form->setColumnStretch(1, 1);
        layout->addLayout(form);
        const auto input = [&](int row, const char *name, QLabel *&label, QComboBox *&combo) {
            label = new QLabel;
            label->setWordWrap(true);
            combo = new OverlayComboBox;
            combo->setObjectName(QString::fromLatin1(name) + suffix);
            combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            combo->setMinimumContentsLength(4);
            combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            label->setBuddy(combo);
            form->addWidget(label, row, 0);
            form->addWidget(combo, row, 1);
        };
        input(0, "measurementFilter", ui.filterLabel, ui.filter);
        input(1, "measurementUnit", ui.unitLabel, ui.unit);
        input(2, "measurementDecimals", ui.decimalsLabel, ui.decimals);
        const auto addLabel = [&](const char *name) {
            auto *label = new QLabel;
            label->setObjectName(QString::fromLatin1(name) + suffix);
            label->setWordWrap(true);
            label->setTextFormat(Qt::PlainText);
            layout->addWidget(label);
            return label;
        };
        ui.target = addLabel("measurementTarget");
        ui.features = addLabel("measurementFeatures");
        ui.value = addLabel("measurementValue");
        ui.value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        ui.value->setProperty("heading", true);
        ui.actions = new QBoxLayout(QBoxLayout::LeftToRight);
        ui.actions->setSpacing(4);
        ui.finish = button(nullptr, side ? "finishMeasurementB" : "finishMeasurement");
        ui.clear = button(nullptr, side ? "clearMeasurementB" : "clearMeasurement");
        ui.clear->setToolButtonStyle(Qt::ToolButtonIconOnly);
        ui.actions->addWidget(ui.finish, 1);
        ui.actions->addWidget(ui.clear, 0, Qt::AlignRight);
        layout->addLayout(ui.actions);

        connect(ui.filter, &QComboBox::currentIndexChanged, this, [this, side](int index) {
            if (index < 0 || syncingUi_)
                return;
            auto &state = documents_[side].measure;
            state.filter = MeasureFilter(measureUi_[side].filter->itemData(index).toInt());
            state.notice = MeasureNotice::None;
            state.circlePoints.clear();
            invalidatePick(side);
            updateMeasureLines(side);
            refreshUi();
            refreshDimensions();
        });
        connect(ui.unit, &QComboBox::currentIndexChanged, this, [this, side](int index) {
            if (index >= 0 && !syncingUi_) {
                documents_[side].measure.unit = measureUi_[side].unit->itemData(index).toString();
                refreshUi();
                refreshDimensions();
            }
        });
        connect(ui.decimals, &QComboBox::currentIndexChanged, this, [this, side](int index) {
            if (index >= 0 && !syncingUi_) {
                documents_[side].measure.decimals = measureUi_[side].decimals->itemData(index).toInt();
                refreshUi();
                refreshDimensions();
            }
        });
        for (auto *control : std::array<QWidget *, 6>{ui.filter, ui.unit, ui.decimals, ui.finish, ui.clear, ui.value})
            control->installEventFilter(this);
        connect(ui.finish, &QToolButton::clicked, this, [this, side] {
            view_->activate(side);
            if (const auto &first = documents_[side].measure.first)
                if (const auto result = measure(*first))
                    completeMeasurement(side, *result);
        });
        connect(ui.clear, &QToolButton::clicked, this, [this, side] {
            view_->activate(side);
            resetMeasurement(side, true);
            refreshUi();
        });
    }

    for (int side : {0, 1}) {
        auto *scroll = costInspectors_[side] = makeInspector(side ? "costInspectorB" : "costInspector");
        scroll->setWidgetResizable(false);
        scroll->hide();
    }

    for (int side = 0; side < 2; ++side) {
        auto &pane = panes_[side];
        const auto id = QString(QChar('A' + side));
        pane.identity = new QLabel(stage_);
        pane.identity->setObjectName(QStringLiteral("modelIdentity") + id);
        pane.identity->setAttribute(Qt::WA_TransparentForMouseEvents);
        pane.identity->setTextFormat(Qt::PlainText);
        pane.identity->hide();
        pane.selectModel = button(stage_, "selectModel");
        pane.selectModel->setObjectName(QStringLiteral("selectModel") + id);
        pane.selectModel->setToolButtonStyle(Qt::ToolButtonTextOnly);
        pane.selectModel->setProperty("modelSelection", true);
        surface(pane.selectModel);
        pane.selectModel->hide();
        connect(pane.selectModel, &QToolButton::clicked, this, [this, side] {
            if (pendingModelAction_)
                useModel(side, *pendingModelAction_);
        });
        pane.parts = new QFrame(stage_);
        pane.parts->setObjectName(QStringLiteral("parts") + id);
        surface(pane.parts);
        auto *partsLayout = new QVBoxLayout(pane.parts);
        partsLayout->setContentsMargins(4, 3, 4, 4);
        partsLayout->setSpacing(2);
        auto *partsHeader = new QHBoxLayout;
        pane.partsTitle = new QLabel(pane.parts);
        pane.partsTitle->setProperty("heading", true);
        pane.partsTitle->setContentsMargins(5, 0, 0, 0);
        partsHeader->addWidget(pane.partsTitle, 1);
        pane.collapse = button(pane.parts, "collapseParts");
        pane.collapse->setToolButtonStyle(Qt::ToolButtonIconOnly);
        pane.collapse->setIconSize(QSize(17, 17));
        partsHeader->addWidget(pane.collapse);
        partsLayout->addLayout(partsHeader);
        pane.tree = new PartsTree(pane.parts);
        pane.tree->setObjectName(QStringLiteral("partTree") + id);
        pane.tree->setColumnCount(2);
        pane.tree->setHeaderHidden(true);
        pane.tree->setSelectionMode(QAbstractItemView::NoSelection);
        pane.tree->setUniformRowHeights(true);
        pane.tree->setIconSize(QSize(20, 20));
        pane.tree->setFrameShape(QFrame::NoFrame);
        pane.tree->setIndentation(16);
        pane.tree->setMinimumSize(0, 0);
        pane.tree->header()->setStretchLastSection(false);
        pane.tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        pane.tree->header()->setSectionResizeMode(visibilityColumn, QHeaderView::Fixed);
        pane.tree->setColumnWidth(visibilityColumn, 34);
        pane.tree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        pane.tree->installEventFilter(this);
        connect(pane.tree, &QTreeWidget::itemExpanded, this, [this, side](QTreeWidgetItem *item) {
            if (!item->childCount()) {
                rebuildParts(side, item);
                refreshParts(side);
            }
            layoutOverlays();
        });
        connect(pane.tree, &QTreeWidget::itemCollapsed, this, &ViewerWindow::layoutOverlays);
        partsLayout->addWidget(pane.tree, 1);
        connect(pane.collapse, &QToolButton::clicked, this, [this, side] {
            auto &pane = panes_[side];
            pane.collapsed = !pane.collapsed;
            refreshParts(side);
            layoutOverlays();
        });
        connect(pane.tree, &QTreeWidget::itemClicked, this, [this, side](QTreeWidgetItem *item, int column) {
            if (column == visibilityColumn)
                togglePartVisibility(side, *item);
            else
                view_->activate(side);
        });

        pane.placeholder = new QFrame(stage_);
        pane.placeholder->setObjectName(QStringLiteral("placeholder") + id);
        surface(pane.placeholder);
        auto *placeholderLayout = new QVBoxLayout(pane.placeholder);
        placeholderLayout->setContentsMargins(10, 7, 10, 7);
        placeholderLayout->setSpacing(5);
        pane.open = button(pane.placeholder, "openModel");
        pane.open->setObjectName(QStringLiteral("openModel") + id);
        pane.status = new QLabel(pane.placeholder);
        pane.status->setObjectName(QStringLiteral("loadStatus") + id);
        pane.status->setWordWrap(true);
        pane.status->setAlignment(Qt::AlignCenter);
        pane.status->setTextFormat(Qt::PlainText);
        pane.progress = new ui::ProgressBar(view_);
        pane.progress->setObjectName(QStringLiteral("loadProgress") + id);
        pane.progress->hide();
        placeholderLayout->addWidget(pane.open, 0, Qt::AlignHCenter);
        placeholderLayout->addWidget(pane.status);
        connect(pane.open, &QToolButton::clicked, this, [this, side] { chooseFile(side); });
        pane.dimension = new ui::Dimension(stage_);
        pane.dimension->setObjectName(QStringLiteral("dimension") + id);
    }
    notice_ = new QLabel(stage_);
    notice_->setObjectName(QStringLiteral("notice"));
    surface(notice_);
    notice_->setAttribute(Qt::WA_TransparentForMouseEvents);
    notice_->setAlignment(Qt::AlignCenter);
    notice_->setTextFormat(Qt::PlainText);
    notice_->setWordWrap(true);
    notice_->hide();
    noticeTimer_.setSingleShot(true);
    connect(&noticeTimer_, &QTimer::timeout, this, [this] {
        notice_->hide();
        layoutOverlays();
    });
    new OverlayTooltip(stage_);
    translateUi();
}

void ViewerWindow::buildCostPanels()
{
    if (costPanels_[0] || !costEstimatorAvailable_)
        return;
    for (int side : {0, 1}) {
        auto *scroll = costInspectors_[side];
        auto *panel = costPanels_[side] = new CostEstimatorPanel(settings_, side, std::nullopt, scroll, detectInstalled_);
        panel->setBackgroundReady([this, side] {
            const auto &doc = documents_[side];
            return (side == 0 || split_) && doc.firstFrame && !doc.loading && !view_->isNavigating();
        });
        panel->installEventFilter(this);
        scroll->setWidget(panel);
        panel->setAutoFillBackground(false);
        panel->setColors(colors_);
        connect(panel, &CostEstimatorPanel::inputsChanged, this, [this, side] {
            costPanels_[1 - side]->syncInputsFrom(*costPanels_[side]);
        });
    }
    refreshCurrency();
}

void ViewerWindow::translateSettings()
{
    currency_->setPopupSearch(tr("Search currencies…"), tr("No matching currencies"));
    refreshCurrency();
    translateSlicerControls();
    settingsTitle_->setText(tr("Settings"));
    caption(settingsClose_, tr("Close settings"));
    const auto cards = std::array{tr("Appearance"), tr("SpaceMouse"), tr("Models"), tr("Slicers")};
    for (std::size_t i = 0; i < cards.size(); ++i)
        settingsCardTitles_[i]->setText(cards[i]);
    noInstalledSlicers_->setText(tr("No installed slicers found."));
    fileAssociationsLabel_->setText(tr("File associations"));
    caption(fileAssociationsButton_, tr("Manage file associations"));
    fileAssociationsButton_->setText(tr("Manage"));
    const auto settings = std::array{tr("Language"), tr("Currency"), tr("Theme"), tr("Default Display"),
                                     tr("Default surface color"), tr("Default unit"), tr("Resolution"),
                                     tr("Show original model colors"), tr("Decimal places"), tr("Link cameras"),
                                     tr("Rotation speed"), tr("Zoom speed"), tr("Legacy mode"),
                                     tr("Show textures"), tr("Studio lighting"), tr("Anti-aliasing (4× MSAA)")};
    for (std::size_t i = 0; i < settings.size(); ++i) {
        settingLabels_[i]->setText(settings[i]);
        settingLabels_[i]->buddy()->setAccessibleName(settings[i]);
    }
    legacySpaceMouse_->setToolTip(tr("Reduces accidental zoom on older SpaceMouse devices."));
    spaceMouseZoom_->setToolTip(tr("Set to 0% to disable SpaceMouse zoom."));
    const auto locale = QLocale();
    spaceMouseValues_[0]->setText(locale.toString(spaceMouseRotation_->value()) + locale.percent());
    spaceMouseValues_[1]->setText(locale.toString(spaceMouseZoom_->value()) + locale.percent());
    theme_->setItemText(0, tr("Dark"));
    theme_->setItemText(1, tr("Light"));
    theme_->setItemText(2, tr("System"));
    locale_->setItemText(locale_->findData(QStringLiteral("system")), tr("System"));
    const auto displayNames = std::array{tr("Solid"), tr("Mesh"), tr("X-ray")};
    for (std::size_t i = 0; i < displayModes_.size(); ++i) {
        defaultDisplayControl_->setItemText(int(i), displayNames[i]);
    }
    resolutionControl_->setItemText(resolutionControl_->findData(int(Resolution::Adaptive)), tr("Adaptive"));
    resolutionControl_->setItemText(resolutionControl_->findData(int(Resolution::Low)), tr("Low"));
    resolutionControl_->setItemText(resolutionControl_->findData(int(Resolution::Medium)), tr("Medium"));
    resolutionControl_->setItemText(resolutionControl_->findData(int(Resolution::High)), tr("High"));
    resolutionControl_->setItemText(resolutionControl_->findData(int(Resolution::ExtraHigh)), tr("Extra High"));
    for (int places = 0; places <= maxDecimalPlaces; ++places)
        decimals_->setItemText(places, QLocale().toString(places));
}

void ViewerWindow::syncSettings()
{
    theme_->setCurrentIndex(int(themeMode_));
    locale_->setCurrentIndex(std::max(0, locale_->findData(language_)));
    defaultDisplayControl_->setCurrentIndex(int(defaultDisplay_));
    assumedUnit_->setCurrentIndex(std::max(0, assumedUnit_->findData(defaultUnit_)));
    resolutionControl_->setCurrentIndex(resolutionControl_->findData(int(resolution_)));
    decimals_->setCurrentIndex(decimalPlaces_);
    linked_->setChecked(settings_.value(QStringLiteral("linkedCameras"), true).toBool());
}

void ViewerWindow::discoverSlicers()
{
    // Give both comparison panes priority over shell and registry lookups.
    for (int side = 0; side < (split_ ? 2 : 1); ++side) {
        const auto &doc = documents_[side];
        if ((doc.loading && doc.pendingLoadClock.elapsed() < 2000)
            || (doc.scene && !doc.firstFrame && doc.uploadError.isEmpty() && isVisible() && doc.loadClock.elapsed() < 2000)) {
            QTimer::singleShot(150, this, &ViewerWindow::discoverSlicers);
            return;
        }
    }
    workers_.start([this] {
        auto apps = slicerCandidates(&cancelDiscovery_);
        if (cancelDiscovery_)
            return;
        QMetaObject::invokeMethod(this, [this, apps = std::move(apps)]() mutable {
            discoveryPending_ = false;
            // A settings dialog may already be open when discovery completes.
            const auto savedNames = settings_.value(QStringLiteral("slicerNames")).toMap();
            for (auto &app : apps) {
                if (slicerById(app.id))
                    continue;
                app.loadIcon();
                costEstimatorAvailable_ |= app.id == QStringLiteral("apium") && app.development;
                const auto name = savedNames.value(app.id).toString().trimmed();
                if (!name.isEmpty())
                    app.name = name;
                slicers_.push_back(std::move(app));
                if (settingsTitle_)
                    addSlicerControls(slicers_.back());
            }
            if (!settingsTitle_) {
                ensureSettings();
            } else {
                sortSlicerControls();
                restoreShownSlicers();
                for (std::size_t i = 0; i < slicerControls_.size(); ++i) {
                    const QSignalBlocker blocker(slicerControls_[i].option);
                    slicerControls_[i].option->setChecked(shownSlicers_.contains(slicers_[i].id));
                }
                layoutSlicerSettings(settingsColumns_);
                styleSlicerControls();
            }
            buildCostPanels();
            translateUi();
        }, Qt::QueuedConnection);
    }, -1);
}

void ViewerWindow::addSlicerControls(const SlicerApplication &app)
{
    auto *tool = button(toolbar_, "slicerTool", true);
    tool->setObjectName(QStringLiteral("slicerTool") + app.id);
    tool->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    tool->setIconSize(toolbarIconSize);
    tool->setIcon(toolbarLogo(app.icon));
    auto *toolsLayout = static_cast<QBoxLayout *>(toolbar_->layout());
    toolsLayout->insertWidget(toolsLayout->indexOf(slicerOverflow_), tool);
    connect(tool, &QToolButton::clicked, this, [this, id = app.id] { requestModelAction({id}); });

    auto *row = new QWidget(slicerSettingsLayout_->parentWidget());
    row->setAttribute(Qt::WA_StyledBackground);
    row->setProperty("slicerRow", true);
    auto *rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(4, 2, 4, 2);
    rowLayout->setSpacing(8);
    auto *logo = new QLabel;
    logo->setProperty("slicerLogo", true);
    logo->setFixedSize(30, 30);
    logo->setAlignment(Qt::AlignCenter);
    auto *name = new EditableSlicerName(app.name);
    name->setObjectName(QStringLiteral("slicerName") + app.id);
    name->setTextFormat(Qt::PlainText);
    name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    name->setWordWrap(true);
    name->setToolTip(app.customPath);
    name->setCursor(Qt::IBeamCursor);
    name->edit = [this, id = app.id] {
        auto slicer = std::ranges::find(slicers_, id, &SlicerApplication::id);
        if (slicer == slicers_.end())
            return;
        bool accepted = false;
        const auto entered = QInputDialog::getText(this, tr("Rename slicer"), tr("Display name"),
                                                    QLineEdit::Normal, slicer->name, &accepted).trimmed();
        // The modal editor may have processed the result of asynchronous discovery.
        slicer = std::ranges::find(slicers_, id, &SlicerApplication::id);
        if (slicer == slicers_.end() || !accepted || entered.isEmpty() || entered == slicer->name)
            return;
        slicer->name = entered;
        auto names = settings_.value(QStringLiteral("slicerNames")).toMap();
        names.insert(id, entered);
        settings_.setValue(QStringLiteral("slicerNames"), names);
        sortSlicerControls();
        translateSlicerControls();
        layoutSlicerSettings(settingsColumns_);
        refreshUi();
    };
    auto *option = new SettingsSwitch;
    option->setObjectName(QStringLiteral("slicerSetting") + app.id);
    option->setAccessibleName(app.name);
    option->setChecked(shownSlicers_.contains(app.id));
    name->setBuddy(option);
    rowLayout->addWidget(logo);
    rowLayout->addWidget(name, 1);
    QToolButton *remove = nullptr;
    if (!app.customPath.isEmpty()) {
        remove = slicerSettingsButton(row, "removeSlicer");
        remove->setObjectName(QStringLiteral("removeSlicer") + app.id);
        remove->setVisible(manageSlicers_->isChecked());
        rowLayout->addWidget(remove);
        connect(remove, &QToolButton::clicked, this, [this, id = app.id] { removeCustomSlicer(id); });
    }
    rowLayout->addWidget(option);
    slicerControls_.push_back({tool, row, logo, name, option, remove});
    connect(option, &QCheckBox::toggled, this, [this, id = app.id](bool shown) {
        if (shown) {
            shownSlicers_.append(id);
        } else {
            shownSlicers_.removeAll(id);
            if (pendingModelAction_ && pendingModelAction_->slicerId == id)
                setPendingModelAction(std::nullopt);
        }
        settings_.setValue(QStringLiteral("shownSlicers"), shownSlicers_);
        refreshUi();
    });
}

void ViewerWindow::sortSlicerControls()
{
    std::vector<std::size_t> order(slicers_.size());
    std::iota(order.begin(), order.end(), 0);
    std::ranges::stable_sort(order, [this](std::size_t first, std::size_t second) {
        return slicers_[first].name.compare(slicers_[second].name, Qt::CaseInsensitive) < 0;
    });
    std::vector<SlicerApplication> sortedSlicers;
    std::vector<SlicerControls> sortedControls;
    sortedSlicers.reserve(order.size());
    sortedControls.reserve(order.size());
    for (const auto index : order) {
        sortedSlicers.push_back(std::move(slicers_[index]));
        sortedControls.push_back(slicerControls_[index]);
    }
    slicers_ = std::move(sortedSlicers);
    slicerControls_ = std::move(sortedControls);
    auto *layout = static_cast<QBoxLayout *>(toolbar_->layout());
    for (const auto &controls : slicerControls_)
        layout->insertWidget(layout->indexOf(slicerOverflow_), controls.tool);
}

void ViewerWindow::removeCustomSlicer(const QString &id)
{
    const auto app = std::ranges::find(slicers_, id, &SlicerApplication::id);
    if (app == slicers_.end() || app->customPath.isEmpty())
        return;
    if (pendingModelAction_ && pendingModelAction_->slicerId == id)
        setPendingModelAction(std::nullopt);
    shownSlicers_.removeAll(id);
    auto names = settings_.value(QStringLiteral("slicerNames")).toMap();
    names.remove(id);
    settings_.setValue(QStringLiteral("slicerNames"), names);
    const auto controls = slicerControls_.begin() + (app - slicers_.begin());
    toolbar_->layout()->removeWidget(controls->tool);
    slicerSettingsLayout_->removeWidget(controls->row);
    controls->tool->hide();
    controls->row->hide();
    controls->tool->deleteLater();
    controls->row->deleteLater();
    slicerControls_.erase(controls);
    slicers_.erase(app);
    saveSlicerSettings();
    updateSlicerRemovalControls();
    (manageSlicers_->isEnabled() ? manageSlicers_ : addSlicer_)->setFocus(Qt::OtherFocusReason);
    layoutSlicerSettings(settingsColumns_);
    refreshUi();
}

void ViewerWindow::saveSlicerSettings()
{
    QStringList paths;
    for (const auto &app : slicers_)
        if (!app.customPath.isEmpty())
            paths.append(app.customPath);
    settings_.setValue(QStringLiteral("customSlicers"), paths);
    settings_.setValue(QStringLiteral("shownSlicers"), shownSlicers_);
}

void ViewerWindow::updateSlicerRemovalControls()
{
    const bool hasCustom = std::ranges::any_of(slicerControls_, [](const auto &controls) { return controls.remove; });
    manageSlicers_->setEnabled(hasCustom);
    if (!hasCustom) {
        const QSignalBlocker blocker(manageSlicers_);
        manageSlicers_->setChecked(false);
    }
    for (const auto &controls : slicerControls_)
        if (controls.remove)
            controls.remove->setVisible(manageSlicers_->isChecked());
}

void ViewerWindow::layoutSlicerSettings(int columns)
{
    noInstalledSlicers_->setVisible(slicers_.empty());
    // A slicer needs only its icon, name and switch, so one more fits per row.
    const int slicerColumns = std::clamp(int(slicers_.size()), 1, columns + 1);
    for (int i = 0; i < int(slicerControls_.size()); ++i) {
        auto *row = slicerControls_[i].row;
        slicerSettingsLayout_->removeWidget(row);
        slicerSettingsLayout_->addWidget(row, i / slicerColumns, i % slicerColumns);
    }
    for (int i = 0; i < 3; ++i)
        slicerSettingsLayout_->setColumnStretch(i, i < slicerColumns ? 1 : 0);
    settingsCards_[3]->updateGeometry();
}

void ViewerWindow::translateSlicerControls()
{
    caption(addSlicer_, tr("Add slicer"));
    caption(manageSlicers_, tr("Remove custom slicers"));
    for (std::size_t i = 0; i < slicerControls_.size(); ++i) {
        const auto &controls = slicerControls_[i];
        const auto &name = slicers_[i].name;
        controls.name->setText(name);
        controls.option->setAccessibleName(name);
        const auto action = tr("Open in %1").arg(name);
        controls.tool->setText(name);
        controls.tool->setAccessibleName(action);
        controls.tool->setToolTip(action);
        if (controls.remove)
            caption(controls.remove, tr("Remove %1").arg(name));
    }
}

void ViewerWindow::styleSlicerControls()
{
    const auto globe = ui::icon(ui::Icon::Globe, colors_, locale_->iconSize().width());
    for (int i = 0; i < locale_->count(); ++i)
        locale_->setItemIcon(i, globe);
    const int size = addSlicer_->iconSize().width();
    addSlicer_->setIcon(ui::icon(ui::Icon::Plus, colors_, size));
    manageSlicers_->setIcon(ui::icon(ui::Icon::Trash, colors_, size, true));
    const auto trash = ui::icon(ui::Icon::Trash, colors_, size);
    const auto open = ui::icon(ui::Icon::Open, colors_);
    for (std::size_t i = 0; i < slicerControls_.size(); ++i) {
        const auto &controls = slicerControls_[i];
        if (slicers_[i].icon.isNull() || controls.tool->icon().isNull())
            controls.tool->setIcon(open);
        controls.logo->setPixmap(controls.tool->icon().pixmap(QSize(20, 20), controls.logo->devicePixelRatioF()));
        if (controls.remove)
            controls.remove->setIcon(trash);
    }
}

void ViewerWindow::translateUi()
{
    if (!notice_)
        return;
    const auto names = std::array{tr("Settings"), tr("Section"), tr("Compare"), tr("Stats"),
                                  tr("Measure"), tr("Align view"), tr("Export"), tr("Print cost")};
    for (std::size_t i = 0; i < tools_.size(); ++i)
        caption(tools_[i], names[i]);
    tools_[7]->setAccessibleDescription({});
    if (!costEstimatorAvailable_) {
        const auto requirement = tr("Requires ApiumSlicer DEV.");
        tools_[7]->setToolTip(requirement);
        tools_[7]->setAccessibleDescription(requirement);
    }
    caption(slicerOverflow_, tr("More slicers"));
    const auto displayNames = std::array{tr("Solid"), tr("Mesh"), tr("X-ray")};
    for (std::size_t i = 0; i < displayModes_.size(); ++i)
        caption(displayModes_[i], displayNames[i]);
    if (settingsTitle_)
        translateSettings();
    const std::array labels{tr("Bounding box"), tr("Box diagonal"), tr("Area"), tr("Volume"), tr("Visible parts"),
        tr("Solids"), tr("Faces"), tr("Mesh instances"), tr("Unique meshes"), tr("Vertices"), tr("Triangles"),
        tr("Open meshes"), tr("Open edges"), tr("Meshes with errors"),
        tr("Non-manifold edges"), tr("Winding errors"), tr("Degenerate triangles")};
    for (auto &stats : statsUi_) {
        stats.headings[0]->setText(tr("Dimensions"));
        stats.headings[2]->setText(tr("Mesh diagnostics"));
        for (int i = 0; i < StatCount; ++i) {
            auto &row = stats.rows[i];
            row.label->setText(labels[i]);
            row.value->setAccessibleName(labels[i]);
            caption(row.copy, tr("Copy %1").arg(labels[i]));
        }
    }
    for (auto &section : sectionUi_) {
        section.title->setText(tr("Section"));
        section.offsetLabel->setText(tr("Offset"));
        section.offset->setAccessibleName(section.offsetLabel->text());
        caption(section.select, tr("Select"));
        caption(section.invert, tr("Invert"));
        caption(section.clear, tr("Close section"));
    }
    for (auto &ui : measureUi_) {
        const QSignalBlocker filterSignals(ui.filter), unitSignals(ui.unit), decimalsSignals(ui.decimals);
        ui.filterLabel->setText(tr("Feature"));
        ui.unitLabel->setText(tr("Unit"));
        ui.decimalsLabel->setText(tr("Decimal places"));
        ui.filter->setAccessibleName(ui.filterLabel->text());
        ui.unit->setAccessibleName(ui.unitLabel->text());
        ui.decimals->setAccessibleName(ui.decimalsLabel->text());
        const std::array filters{tr("Auto"), tr("Point"), tr("Edge"), tr("Circle"), tr("Plane"), tr("3-point circle")};
        ui.filter->clear();
        for (int i = 0; i < int(filters.size()); ++i)
            ui.filter->addItem(filters[i], i);
        ui.unit->clear();
        ui.unit->addItem(tr("Viewer default"), QString());
        for (const auto &unit : units)
            if (!unit.isEmpty())
                ui.unit->addItem(unit, unit);
        ui.decimals->clear();
        ui.decimals->addItem(tr("Viewer default"), -1);
        for (int i = 0; i <= maxDecimalPlaces; ++i)
            ui.decimals->addItem(QLocale().toString(i), i);
        caption(ui.finish, tr("Apply"));
        caption(ui.clear, tr("Clear measurement"));
    }
    cube_->retranslate();
    for (auto &pane : panes_) {
        caption(pane.selectModel, tr("Select"));
        pane.partsTitle->setText(tr("Parts"));
        pane.tree->setAccessibleName(tr("Parts"));
        pane.tree->setAccessibleDescription(tr("Press Space to toggle visibility."));
        caption(pane.open, tr("Open model"));
    }
    refreshParts(0);
    refreshParts(1);
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::refreshCurrency()
{
    QStringList currencies{QStringLiteral("AED"), QStringLiteral("AUD"), QStringLiteral("BRL"),
        QStringLiteral("CAD"), QStringLiteral("CHF"), QStringLiteral("CLP"), QStringLiteral("CNY"),
        QStringLiteral("CZK"), QStringLiteral("DKK"), QStringLiteral("EGP"), QStringLiteral("EUR"),
        QStringLiteral("GBP"), QStringLiteral("HKD"), QStringLiteral("HUF"), QStringLiteral("IDR"),
        QStringLiteral("INR"), QStringLiteral("JPY"), QStringLiteral("KRW"), QStringLiteral("MXN"),
        QStringLiteral("NOK"), QStringLiteral("NZD"), QStringLiteral("PLN"), QStringLiteral("SAR"),
        QStringLiteral("SEK"), QStringLiteral("SGD"), QStringLiteral("THB"), QStringLiteral("TRY"),
        QStringLiteral("TWD"), QStringLiteral("USD"), QStringLiteral("VND"), QStringLiteral("ZAR")};
    currencies.append(languageCurrency_);
    if (currencyMode_.size() == 3 && std::ranges::all_of(currencyMode_, [](QChar c) { return c >= 'A' && c <= 'Z'; }))
        currencies.append(currencyMode_);
    currencies.removeDuplicates();
    currencies.sort();
    const QSignalBlocker blocker(currency_);
    currency_->clear();
    currency_->addItem(tr("Automatic (%1)").arg(languageCurrency_), QString{});
    for (const auto &code : currencies)
        currency_->addItem(code, code);
    currency_->setCurrentIndex(std::max(0, currency_->findData(currencyMode_)));
    currency_->setMinimumWidth(currency_->fontMetrics().horizontalAdvance(currency_->itemText(0)) + 58);
    const auto manual = currency_->currentData().toString();
    for (auto *panel : costPanels_)
        if (panel)
            panel->retranslate(manual.isEmpty() ? languageCurrency_ : manual);
}

void ViewerWindow::styleUi()
{
    QPalette palette;
    palette.setColor(QPalette::Window, colors_.scene);
    palette.setColor(QPalette::Base, colors_.panel);
    palette.setColor(QPalette::AlternateBase, colors_.scene);
    palette.setColor(QPalette::Button, colors_.panel);
    palette.setColor(QPalette::Mid, colors_.border);
    palette.setColor(QPalette::WindowText, colors_.text);
    palette.setColor(QPalette::Text, colors_.text);
    palette.setColor(QPalette::PlaceholderText, colors_.secondary);
    palette.setColor(QPalette::ButtonText, colors_.text);
    palette.setColor(QPalette::ToolTipBase, colors_.panel);
    palette.setColor(QPalette::ToolTipText, colors_.text);
    palette.setColor(QPalette::Highlight, colors_.selection);
    palette.setColor(QPalette::HighlightedText, colors_.text);
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        palette.setColor(QPalette::Disabled, role, colors_.secondary);
    qApp->setPalette(palette);
    stage_->setStyleSheet(QStringLiteral(R"(
        QWidget#compareDivider { background: %2; }
        QWidget[surface="true"] { background: %1; border: 1px solid %2; border-radius: 9px; }
        QWidget#settingsBackdrop { background: rgba(9, 13, 19, 125); }
        QScrollArea#settingsOverlay { border: 1px solid %2; border-radius: 14px; }
        QLabel#settingsTitle { font-size: 20px; font-weight: 600; }
        QFrame[settingsCard="true"] { background: %6; border: 1px solid %2; border-radius: 11px; }
        QFrame[settingsCard="true"] QComboBox, QToolButton#defaultSurfaceColorSetting { background: %1; }
        QToolButton#defaultSurfaceColorSetting { border-radius: 7px; padding: 3px 8px; }
        QToolButton#defaultSurfaceColorSetting:hover, QToolButton#defaultSurfaceColorSetting:focus { border-color: %4; }
        QToolButton#fileAssociationsButton { background: %1; border: 1px solid %2; border-radius: 7px; padding: 3px 8px; }
        QToolButton#fileAssociationsButton:hover, QToolButton#fileAssociationsButton:focus { border-color: %4; }
        QToolButton#settingsClose { padding: 4px; }
        QToolButton#settingsClose:hover { border-color: %2; }
        QFrame#slicerSettingsHeader { border-bottom: 1px solid %2; }
        QFrame#slicerSettingsHeader QLabel[heading="true"] { border: none; padding: 0; }
        QToolButton[slicerSettingsAction="true"] { padding: 3px; }
        QToolButton[slicerSettingsAction="true"]:hover:enabled { background: %1; border-color: %2; }
        QWidget[slicerRow="true"] { border-radius: 6px; }
        QWidget[slicerRow="true"]:hover { background: %1; }
        QWidget[dropdown="true"] { color: %3; background: %1; border: 1px solid %2; border-radius: 9px; padding: 4px; }
        QLabel { border: none; background: transparent; color: %3; }
        QLabel[heading="true"] { font-weight: 600; }
        QFrame[settingsCard="true"] QLabel[heading="true"] {
            font-size: 14px; padding-bottom: 4px; border-bottom: 1px solid %2;
        }
        QLabel[secondary="true"] { color: %4; }
        QLabel[slicerLogo="true"] { background: %1; border: 1px solid %2; border-radius: 7px; }
        QLabel[statsHeading="true"] { color: %7; font-weight: 600; padding: 6px 0 4px;
                                      border-bottom: 1px solid %2; }
        QFrame[costResults="true"] { background: %6; border: 1px solid %2; border-radius: 8px; }
        QLabel[costPrimary="true"] { font-size: 15pt; font-weight: 600; }
        QAbstractSpinBox[costField="true"], QLineEdit[costField="true"] {
            color: %3; background: %6; border: 1px solid %2; border-radius: 7px; padding: 4px 7px;
        }
        QAbstractSpinBox[costField="true"]:focus, QLineEdit[costField="true"]:focus { border-color: %8; }
        QToolButton[costChoice="true"] { background: %6; border: 1px solid %2; padding: 3px 4px; }
        QToolButton[costChoice="true"]:hover:enabled, QToolButton[costChoice="true"]:focus { border-color: %4; }
        QToolButton[costChoice="true"]:checked { background: %5; border-color: %8; font-weight: 600; }
        QPushButton[costAction="true"] { color: white; background: %8; border: 1px solid %8;
            border-radius: 7px; padding: 6px 12px; font-weight: 600; }
        QPushButton[costAction="true"]:hover, QPushButton[costAction="true"]:focus { border-color: %3; }
        QPushButton[costAction="true"]:pressed { background: %7; }
        QPushButton[costAction="true"]:disabled { color: %4; background: %6; border-color: %2; }
        QLabel#notice { padding: 5px 10px; }
        QLabel#overlayTooltip { background: %1; border: 1px solid %2; border-radius: 7px; padding: 4px 8px; }
        QToolButton { color: %3; background: transparent; border: 1px solid transparent;
                      border-radius: 6px; padding: 3px 6px; }
        QToolButton:hover { background: %6; }
        QToolButton:checked, QTreeView::item:selected { background: %5; color: %3; }
        QToolButton[modelSelection="true"] { background: %1; border-color: %2; border-radius: 9px; }
        QToolButton[modelSelection="true"]:hover:enabled { color: %8; }
        QWidget#toolbar QToolButton:checked, QWidget#displayTools QToolButton:checked { background: transparent; }
        QToolButton:focus { border-color: %2; }
        QTreeWidget:focus { border: 1px solid %7; }
        QToolButton:disabled { color: %4; }
        QWidget#displayTools QToolButton { padding: 2px; }
        QComboBox { color: %3; border: 1px solid %2; border-radius: 7px; padding: 5px 25px 5px 8px; background: %6; }
        QFrame[settingsCard="true"] QComboBox { padding: 3px 25px 3px 8px; }
        QComboBox[costSpeedField="true"] { padding-right: 1px; }
        QComboBox:hover, QComboBox:focus { border-color: %4; }
        QComboBox::drop-down { subcontrol-origin: border; subcontrol-position: center right; width: 23px; border: none; }
        QComboBox::down-arrow { image: none; }
        QMenu[dropdown="true"] { menu-scrollable: 1; }
        QMenu[dropdown="true"]::item { border-radius: 5px; padding: 6px 24px 6px 10px; }
        QMenu[dropdown="true"]::item:selected { background: %5; color: %3; }
        QFrame#comboPopup { padding: 0; }
        QLineEdit#comboSearch { color: %3; background: %6; border: 1px solid %2; border-radius: 7px; padding: 6px 8px; }
        QLineEdit#comboSearch:focus { border-color: %8; }
        QListView#comboOptions { color: %3; border: none; background: transparent; outline: 0; }
        QListView#comboOptions::item { border: 1px solid transparent; border-radius: 6px; padding: 0 8px; }
        QListView#comboOptions::item:hover:!selected { background: %6; border-color: %2; }
        QListView#comboOptions::item:selected { background: %5; color: %3; }
        QListView#comboOptions::item:selected:hover { border-color: %7; }
        QTreeView { color: %3; border: 1px solid transparent; background: transparent; }
        QTreeView::item { min-height: 27px; }
        QTreeView::item:hover { background: %6; }
        QSlider::groove:horizontal { height: 4px; border-radius: 2px; background: %2; }
        QSlider::sub-page:horizontal { background: %8; border-radius: 2px; }
        QSlider::handle:horizontal { width: 12px; margin: -4px 0; background: %8; border: none; border-radius: 6px; }
        QSlider::handle:horizontal:disabled { background: %2; }
        QScrollBar:vertical { width: 7px; background: transparent; margin: 3px 1px; }
        QScrollBar::handle:vertical { background: %2; min-height: 18px; border-radius: 2px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
        QScrollArea#settingsOverlay QScrollBar:vertical { margin: 20px 1px; }
        QScrollArea#settingsOverlay QScrollBar::handle:vertical { background: %8; }
    )").arg(colors_.panel.name(), colors_.border.name(), colors_.text.name(), colors_.secondary.name(),
           colors_.selection.name(), colors_.scene.name(), colors_.active.name(), ui::accent.name()));
    constexpr std::array shapes{ui::Icon::Settings, ui::Icon::Section, ui::Icon::Compare, ui::Icon::Stats,
                                ui::Icon::Measure, ui::Icon::Align, ui::Icon::Export, ui::Icon::Calculator};
    for (std::size_t i = 0; i < tools_.size(); ++i)
        tools_[i]->setIcon(ui::icon(shapes[i], colors_, toolbarIconSize.width(), tools_[i]->isCheckable()));
    slicerOverflow_->setIcon(ui::icon(ui::Icon::More, colors_, slicerOverflow_->iconSize().width(), true));
    constexpr std::array displayShapes{ui::Icon::SolidModel, ui::Icon::MeshModel, ui::Icon::XrayModel};
    for (std::size_t i = 0; i < displayModes_.size(); ++i)
        displayModes_[i]->setIcon(ui::icon(displayShapes[i], colors_, displayModes_[i]->iconSize().width(), true));
    unit_->setIcon(ui::icon(ui::Icon::ChevronDown, colors_));
    const auto clear = ui::icon(ui::Icon::Clear, colors_);
    for (auto &section : sectionUi_) {
        section.select->setIcon(ui::icon(ui::Icon::Select, colors_));
        section.invert->setIcon(ui::icon(ui::Icon::Invert, colors_));
        section.clear->setIcon(clear);
    }
    for (auto &ui : measureUi_) {
        ui.clear->setIcon(clear);
        ui.finish->setIcon(ui::icon(ui::Icon::Check, colors_));
    }
    if (settingsClose_)
        settingsClose_->setIcon(clear);
    for (auto *panel : costPanels_)
        if (panel)
            panel->setColors(colors_);
    const auto copy = ui::icon(ui::Icon::Copy, colors_);
    for (auto &stats : statsUi_)
        for (auto &row : stats.rows)
            row.copy->setIcon(copy);
    if (settingsTitle_)
        styleSlicerControls();
    const auto dropIcon = ui::icon(ui::Icon::Open, colors_, dropIconSourceSize, false, dropIconSidePadding(dropIconSourceSize));
    for (auto &pane : panes_) {
        pane.open->setIcon(dropIcon);
        pane.status->setProperty("secondary", true);
        updateStyle(pane.status);
    }
    refreshParts(0);
    refreshParts(1);
}

void ViewerWindow::layoutOverlays()
{
    if (!notice_ || stage_->width() < 2 * margin || stage_->height() < 2 * margin)
        return;
    const auto size = stage_->size();
    view_->setGeometry(stage_->rect());

    displayTools_->adjustSize();
    displayTools_->move(margin, margin);
    const int unitWidth = std::max(44, unit_->fontMetrics().horizontalAdvance(unit_->text()) + 32);
    unit_->setGeometry(size.width() - margin - unitWidth, margin, unitWidth, displayTools_->height());
    const int toolbarLeft = displayTools_->geometry().right() + 1 + margin;
    const int toolbarRight = unit_->x() - margin;
    const int toolbarSpace = std::max(1, toolbarRight - toolbarLeft);
    const auto expandedWidth = [](const QToolButton *tool) {
        return std::max(tool->fontMetrics().horizontalAdvance(tool->text()) + 23, 58);
    };
    constexpr int minToolWidth = 22;
    constexpr int toolSpacing = 4;
    constexpr int toolbarPadding = 12;
    const int availableSlots = (toolbarSpace - toolbarPadding + toolSpacing) / (minToolWidth + toolSpacing);
    const int availableSlicerSlots = std::max(0, availableSlots - int(tools_.size()));
    const int selectedSlicers = int(std::ranges::count_if(slicers_, [this](const auto &slicer) {
        return shownSlicers_.contains(slicer.id);
    }));
    const bool overflow = selectedSlicers > availableSlicerSlots;
    const int visibleSlicers = overflow ? std::max(0, availableSlicerSlots - 1) : selectedSlicers;
    slicerOverflow_->setVisible(overflow);
    bool overflowEnabled = false, overflowChecked = false;
    int remainingSlots = visibleSlicers;
    int slicerWidth = 0;
    for (std::size_t i = 0; i < slicerControls_.size(); ++i) {
        auto *tool = slicerControls_[i].tool;
        const bool selected = shownSlicers_.contains(slicers_[i].id);
        const bool visible = selected && remainingSlots > 0;
        tool->setVisible(visible);
        if (visible) {
            --remainingSlots;
            slicerWidth += expandedWidth(tool);
        }
        overflowEnabled |= selected && !visible && tool->isEnabled();
        overflowChecked |= selected && !visible && tool->isChecked();
    }
    slicerOverflow_->setEnabled(overflowEnabled);
    slicerOverflow_->setChecked(overflowChecked);
    const int toolCount = int(tools_.size()) + visibleSlicers + int(overflow);
    const int toolbarMargins = toolbarPadding + (toolCount - 1) * toolSpacing;
    int fullWidth = toolbarMargins + slicerWidth;
    for (const auto *tool : tools_)
        fullWidth += expandedWidth(tool);
    if (overflow)
        fullWidth += expandedWidth(slicerOverflow_);
    compact_ = toolbarSpace < fullWidth;
    const int compactWidth = std::clamp((toolbarSpace - toolbarMargins) / toolCount, minToolWidth, 37);
    const auto style = compact_ ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextUnderIcon;
    const auto sizeTool = [&](QToolButton *tool) {
        if (tool->toolButtonStyle() != style)
            tool->setToolButtonStyle(style);
        tool->setFixedSize(compact_ ? compactWidth : expandedWidth(tool), compact_ ? 36 : 58);
    };
    for (auto *tool : tools_)
        sizeTool(tool);
    for (const auto &controls : slicerControls_)
        sizeTool(controls.tool);
    if (overflow)
        sizeTool(slicerOverflow_);
    toolbar_->adjustSize();
    toolbar_->move(std::clamp((size.width() - toolbar_->width()) / 2,
                              toolbarLeft, std::max(toolbarLeft, toolbarRight - toolbar_->width())), margin);

    const int panelTop = toolbar_->geometry().bottom() + margin;
    if (split_) {
        const auto first = view_->paneRect(0);
        const auto second = view_->paneRect(1);
        divider_->setGeometry(second.top() == 0
            ? QRect(first.right() + 1, panelTop, 1, size.height() - panelTop)
            : QRect(0, first.bottom() + 1, size.width(), 1));
    }

    const int cubeSize = size.height() < 480 ? 100 : 122;
    cube_->setGeometry(size.width() - cubeSize - margin, size.height() - cubeSize - margin, cubeSize, cubeSize);
    constexpr int measureWidth = 280;
    constexpr int costWidth = 300;
    const auto measureLeft = [&](const QRect &bounds, int width, int maxWidth, int top) {
        const int right = bounds.right() + 1 - margin;
        const int left = right - width;
        const int besideCube = cube_->x() - margin - width;
        if (cube_->y() - margin - top < 155 && besideCube >= right - maxWidth
            && cube_->geometry().intersects(QRect(left, top, width, bounds.bottom() + 1 - margin - top)))
            return besideCube;
        return left;
    };
    const int paneCount = split_ ? 2 : 1;
    std::array<int, 2> paneTop{};
    std::array<QRect, 2> emptyCards;
    for (int side = 0; side < paneCount; ++side) {
        const auto &pane = panes_[side];
        const auto rect = view_->paneRect(side);
        auto &top = paneTop[side];
        top = std::max(rect.top() + margin, panelTop);
        if (!pane.selectModel->isHidden()) {
            const int height = std::max(30, pane.selectModel->sizeHint().height());
            const int bottomMargin = std::max(margin, rect.height() / 20);
            const int y = rect.bottom() + 1 - bottomMargin - height;
            const int center = rect.x() + rect.width() / 2;
            int available = rect.width() - 2 * margin;
            if (y + height > cube_->y() && y <= cube_->geometry().bottom())
                available = std::min(available, 2 * (cube_->x() - margin - center));
            constexpr int padding = 18;
            const auto label = pane.selectModel->toolTip();
            const auto metrics = pane.selectModel->fontMetrics();
            const int width = std::min(std::max(76, metrics.horizontalAdvance(label) + padding), available);
            pane.selectModel->setText(metrics.elidedText(label, Qt::ElideRight, width - padding));
            pane.selectModel->setGeometry(rect.x() + (rect.width() - width) / 2, y, width, height);
        }
        if (pane.placeholder->isHidden())
            continue;

        const bool canOpen = !pane.open->isHidden();
        const double scale = canOpen
            ? std::clamp(std::sqrt(double(rect.width()) * rect.height() / (1080.0 * 730.0)), 0.55, 1.65)
            : 1.0;
        auto cardFont = font();
        if (canOpen) {
            const double textScale = std::max(1.0, 1.55 * scale);
            if (cardFont.pixelSize() > 0)
                cardFont.setPixelSize(qRound(cardFont.pixelSize() * textScale));
            else if (cardFont.pointSizeF() > 0)
                cardFont.setPointSizeF(cardFont.pointSizeF() * textScale);
            auto openFont = font();
            const double openTextScale = std::clamp(1.6 * scale, 1.25, 2.0);
            if (openFont.pixelSize() > 0)
                openFont.setPixelSize(qRound(openFont.pixelSize() * openTextScale));
            else if (openFont.pointSizeF() > 0)
                openFont.setPointSizeF(openFont.pointSizeF() * openTextScale);
            pane.open->setFont(openFont);
            const int iconSize = qRound(40 * scale);
            pane.open->setIconSize(QSize(iconSize + 2 * dropIconSidePadding(iconSize), iconSize));
            pane.open->setMinimumHeight(qRound(50 * scale));
        }
        pane.placeholder->setFont(cardFont);
        auto *layout = pane.placeholder->layout();
        const int horizontal = canOpen ? qRound(20 * scale) : 10;
        const int vertical = canOpen ? qRound(14 * scale) : 7;
        layout->setContentsMargins(horizontal, vertical, horizontal, vertical);
        layout->setSpacing(canOpen ? qRound(10 * scale) : 5);
        if (documents_[side].scene)
            continue;

        const int bottom = pane.selectModel->isHidden() ? rect.bottom() + 1 - margin : pane.selectModel->y() - margin;
        const int preferredWidth = std::max(pane.placeholder->sizeHint().width(), canOpen ? qRound(300 * scale) : 0);
        const int space = rect.width() - 2 * margin;
        const int cardSpace = panel_ == Panel::Measure
            ? measureLeft(rect, std::min(measureWidth, space), space, top) - rect.x() - 2 * margin : space;
        const int width = std::clamp(preferredWidth, 1, std::max(1, cardSpace));
        const int preferredHeight = std::max(layout->totalHeightForWidth(width), canOpen ? qRound(124 * scale) : 1);
        const int height = std::min(preferredHeight, std::max(1, bottom - top));
        emptyCards[side] = QRect(rect.x() + margin + (std::max(width, cardSpace) - width) / 2,
            std::clamp(rect.y() + (rect.height() - height) / 2, top, std::max(top, bottom - height)),
            width, height);
    }
    // Leave room for the inspector in narrow side-by-side comparisons.
    const int explorerWidth = panel_ == Panel::None ? 250
        : std::clamp(view_->paneRect(0).width() - 3 * margin - measureWidth, 207, 250);
    const auto paneWidth = [&](int side) {
        const int available = view_->paneRect(side).width() - 2 * margin;
        return panes_[side].parts->isHidden() ? available : available - explorerWidth - margin;
    };
    std::array<QRect, 4> obstacles{emptyCards[0], emptyCards[1]};
    for (int side = 0; side < paneCount; ++side)
        if (!panes_[side].selectModel->isHidden())
            obstacles[side + 2] = panes_[side].selectModel->geometry();
    std::ranges::sort(obstacles, {}, &QRect::top);
    const auto placeInspector = [&](QScrollArea *scroll, const QRect &bounds, int maxWidth, int top, int targetWidth = 0) {
        const auto *page = scroll->widget();
        page->layout()->activate();
        const int frame = 2 * scroll->frameWidth();
        const int naturalWidth = std::clamp(targetWidth ? targetWidth : page->sizeHint().width() + frame, 1, std::max(1, maxWidth));
        const auto heightFor = [&](int width) {
            return std::max(page->minimumSizeHint().height(),
                page->layout()->hasHeightForWidth() ? page->layout()->totalHeightForWidth(std::max(1, width - frame))
                                                    : page->sizeHint().height()) + frame;
        };
        int preferredHeight = heightFor(naturalWidth);
        const auto position = [&](int width) {
            const int left = targetWidth ? measureLeft(bounds, width, maxWidth, top) : bounds.right() + 1 - width - margin;
            int bottom = bounds.bottom() + 1 - margin;
            if (cube_->geometry().intersects(QRect(left, top, width, bottom - top)))
                bottom = std::max(top, cube_->y() - margin);
            int nextTop = top;
            QRect best(left, top, width, 0);
            const auto consider = [&](int end) {
                const int height = std::clamp(end - nextTop, 0, preferredHeight);
                if (height > best.height())
                    best = QRect(left, nextTop, width, height);
            };
            for (const auto &obstacle : obstacles) {
                if (obstacle.isEmpty() || !obstacle.intersects(bounds) || obstacle.right() + margin < left)
                    continue;
                consider(std::min(bottom, obstacle.top() - margin));
                nextTop = std::max(nextTop, obstacle.bottom() + 1 + margin);
            }
            consider(bottom);
            return best;
        };
        auto geometry = position(naturalWidth);
        const bool needsScroll = geometry.height() < preferredHeight;
        if (needsScroll) {
            const int scrollBar = scroll->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, scroll);
            const int width = targetWidth ? naturalWidth : std::min(naturalWidth + scrollBar, maxWidth);
            preferredHeight = heightFor(width - scrollBar);
            geometry = position(width);
        }
        const auto scrollPolicy = targetWidth ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAsNeeded;
        scroll->setVerticalScrollBarPolicy(needsScroll ? scrollPolicy : Qt::ScrollBarAlwaysOff);
        geometry.setHeight(std::max(1, geometry.height()));
        scroll->setGeometry(geometry);
        if (targetWidth || panel_ == Panel::Section) {
            const int contentWidth = std::max(1, scroll->viewport()->width());
            scroll->widget()->resize(contentWidth, heightFor(contentWidth + frame) - frame);
            scroll->widget()->layout()->setGeometry(scroll->widget()->rect());
        }
    };
    if (panel_ == Panel::Stats) {
        for (int side = 0; side < paneCount; ++side)
            placeInspector(statsUi_[side].inspector, view_->paneRect(side), paneWidth(side), paneTop[side]);
    } else if (panel_ == Panel::Measure) {
        for (int side = 0; side < paneCount; ++side) {
            const int width = paneWidth(side);
            auto &ui = measureUi_[side];
            const auto direction = width >= 225 ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
            if (ui.actions->direction() != direction)
                ui.actions->setDirection(direction);
            placeInspector(ui.inspector, view_->paneRect(side), width, paneTop[side], measureWidth);
        }
    } else if (panel_ == Panel::Section) {
        for (int side = 0; side < paneCount; ++side)
            placeInspector(sectionUi_[side].inspector, view_->paneRect(side), paneWidth(side), paneTop[side]);
    } else if (panel_ == Panel::CostEstimator) {
        for (int side = 0; side < paneCount; ++side) {
            const auto rect = view_->paneRect(side);
            const int width = std::max(paneWidth(side), std::min(rect.width() - 2 * margin, 230));
            placeInspector(costInspectors_[side], rect, width, paneTop[side], costWidth);
        }
    }
    if (settingsOpen_) {
        settingsBackdrop_->setGeometry(stage_->rect());
        auto *page = settingsOverlay_->widget();
        const int frame = 2 * settingsOverlay_->frameWidth();
        const int toolbarBottom = toolbar_->geometry().bottom() + 1;
        const int availableHeight = size.height() - toolbarBottom;
        const int controlWidth = std::max(152, currency_->minimumWidth());
        const int minimumWide = std::max(720, 2 * (controlWidth + 180));
        const int wideWidth = std::min(std::max(800, minimumWide), size.width() * 4 / 5);
        const int columns = wideWidth >= minimumWide ? 2 : 1;
        const int width = columns == 2 ? wideWidth : std::min(500, size.width() - 4 * margin);
        if (settingsVersion_) {
            // Reserve equal space on both sides, even with long localized titles.
            const auto margins = page->layout()->contentsMargins();
            const int available = width - frame - margins.left() - margins.right()
                - settingsOverlay_->verticalScrollBar()->sizeHint().width();
            const int sideWidth = std::max(settingsTitle_->sizeHint().width(), settingsClose_->width());
            const bool inlineVersion = 2 * (sideWidth + settingsHeader_->horizontalSpacing())
                + settingsVersion_->sizeHint().width() <= available;
            if (inlineVersion != (settingsHeader_->itemAtPosition(0, 1) != nullptr)) {
                settingsHeader_->removeWidget(settingsVersion_);
                if (inlineVersion)
                    settingsHeader_->addWidget(settingsVersion_, 0, 1, Qt::AlignCenter);
                else
                    settingsHeader_->addWidget(settingsVersion_, 1, 0, 1, 3, Qt::AlignCenter);
            }
        }
        if (settingsColumns_ != columns) {
            for (auto *card : settingsCards_)
                settingsCardsLayout_->removeWidget(card);
            if (columns == 2) {
                // Place both shorter forms beside the taller appearance form.
                settingsCardsLayout_->addWidget(settingsCards_[0], 0, 0, 2, 1);
                settingsCardsLayout_->addWidget(settingsCards_[1], 0, 1);
                settingsCardsLayout_->addWidget(settingsCards_[2], 1, 1);
                settingsCardsLayout_->addWidget(settingsCards_[3], 2, 0, 1, 2);
            } else {
                for (int i = 0; i < int(settingsCards_.size()); ++i)
                    settingsCardsLayout_->addWidget(settingsCards_[i], i, 0);
            }
            settingsCardsLayout_->setColumnStretch(0, 1);
            settingsCardsLayout_->setColumnStretch(1, columns == 2 ? 1 : 0);
            layoutSlicerSettings(columns);
            settingsColumns_ = columns;
        }
        const std::array<QWidget *, 6> appearanceControls{
            locale_, currency_, theme_, defaultDisplayControl_, resolutionControl_, surfaceColorSetting_};
        int appearanceHeight = settingRowHeight;
        for (const auto *control : appearanceControls)
            appearanceHeight = std::max(appearanceHeight, control->sizeHint().height());
        for (auto *control : appearanceControls)
            control->setFixedHeight(appearanceHeight);
        page->layout()->activate();
        const int contentHeight = page->layout()->hasHeightForWidth()
            ? page->layout()->totalHeightForWidth(width - frame) : page->sizeHint().height();
        const int preferredHeight = std::max(page->minimumSizeHint().height(), contentHeight) + frame;
        settingsOverlay_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        const int height = std::min(preferredHeight, availableHeight - 2 * margin);
        const int y = toolbarBottom + (availableHeight - height) / 2;
        settingsOverlay_->setGeometry((size.width() - width) / 2, y, width, height);
    }
    const int noticeWidth = std::clamp(notice_->sizeHint().width(), 1,
                                       std::max(1, size.width() - 4 * margin - 2 * cubeSize));
    const int noticeHeight = std::max(31, notice_->heightForWidth(noticeWidth));
    notice_->setGeometry((size.width() - noticeWidth) / 2, size.height() - margin - noticeHeight,
                         noticeWidth, noticeHeight);
    for (int side = 0; side < paneCount; ++side) {
        auto &pane = panes_[side];
        const auto rect = view_->paneRect(side);
        pane.dimension->setGeometry(rect);
        pane.dimension->raise();
        const int left = rect.left() + margin;
        const int top = paneTop[side];
        int bottom = rect.bottom() - margin + 1;
        if (!pane.selectModel->isHidden()) {
            const auto selector = pane.selectModel->geometry();
            if (selector.intersects(notice_->geometry()))
                notice_->move(notice_->x(), selector.top() - margin - noticeHeight);
            if (selector.left() < left + explorerWidth)
                bottom = selector.top() - margin;
        }
        const int right = rect.right() - margin + 1;

        int usableRight = right;
        const auto *overlay = panel_ == Panel::Stats ? statsUi_[side].inspector
            : panel_ == Panel::Measure ? measureUi_[side].inspector
            : panel_ == Panel::CostEstimator ? costInspectors_[side] : sectionUi_[side].inspector;
        if (panel_ != Panel::None && overlay->geometry().intersects(rect))
            usableRight = std::min(usableRight, overlay->x() - margin);
        if (!pane.identity->isHidden()) {
            const int limit = cube_->geometry().intersects(rect) ? std::min(usableRight, cube_->x() - margin) : usableRight;
            const int available = std::max(0, limit - left);
            const auto label = pane.identity->accessibleName();
            pane.identity->setText(pane.identity->fontMetrics().elidedText(label, Qt::ElideMiddle,
                                                                         std::max(0, available - 20)));
            const int h = pane.identity->sizeHint().height();
            pane.identity->setGeometry(left, bottom - h, std::min(available, pane.identity->sizeHint().width()), h);
            pane.identity->raise();
            bottom -= h + margin;
        }
        int partsBottom = bottom;
        if (!emptyCards[side].isEmpty()) {
            pane.placeholder->setGeometry(emptyCards[side]);
            pane.placeholder->raise();
        } else if (!pane.placeholder->isHidden()) {
            const int placeholderRight = std::min(usableRight,
                cube_->geometry().intersects(rect) ? cube_->x() - margin : right);
            const int width = std::clamp(pane.placeholder->sizeHint().width(), 1, std::max(1, placeholderRight - left));
            const int height = std::min(pane.placeholder->layout()->totalHeightForWidth(width), std::max(1, bottom - top - 8));
            int y = bottom - height;
            if (!notice_->isHidden() && notice_->geometry().intersects(QRect(left, y, width, height))) {
                if (notice_->y() - margin - height >= top + 38)
                    y = notice_->y() - margin - height;
                else
                    notice_->hide();
            }
            pane.placeholder->setGeometry(left, y, width, height);
            pane.placeholder->raise();
            partsBottom = std::min(partsBottom, y - margin);
        }
        const auto *partsLayout = pane.parts->layout();
        const auto insets = pane.parts->contentsMargins() + partsLayout->contentsMargins();
        const int headerHeight = insets.top() + partsLayout->itemAt(0)->sizeHint().height() + insets.bottom();
        int partsHeight = headerHeight;
        if (!pane.collapsed && !pane.parts->isHidden()) {
            int rows = 0;
            for (auto *item = pane.tree->topLevelItem(0); item && rows < 11; item = pane.tree->itemBelow(item))
                ++rows;
            // Fit complete rows so even a short tree doesn't gain a scrollbar
            // that moves the eye column as items expand or receive focus.
            const int desired = headerHeight + partsLayout->spacing() + 2 * pane.tree->frameWidth()
                + rows * std::max(0, pane.tree->sizeHintForRow(0));
            partsHeight = std::clamp(partsBottom - top, headerHeight, desired);
        }
        pane.parts->setGeometry(left, top, explorerWidth, partsHeight);
        pane.parts->raise();
        QRect content;
        if (panel_ == Panel::Stats && !sceneFullscreen_ && !overlay->isHidden()) {
            content = QRect(left, top, usableRight - left, bottom - top);
            if (!pane.parts->isHidden()) {
                auto beside = content;
                beside.setLeft(pane.parts->geometry().right() + margin);
                content.setTop(pane.parts->geometry().bottom() + margin);
                if (std::min(beside.width(), beside.height()) > std::min(content.width(), content.height()))
                    content = beside;
            }
            if (std::min(content.width(), content.height()) < 80)
                content = {};
        }
        view_->setContentRect(side, content);
        pane.selectModel->raise();
        if (!pane.progress->isHidden()) {
            const int width = std::min(420, std::max(1, rect.width() - 2 * margin));
            pane.progress->setGeometry(rect.x() + (rect.width() - width) / 2,
                rect.y() + (rect.height() - pane.progress->height()) / 2, width, pane.progress->height());
            pane.progress->raise();
        }
    }
    notice_->raise();
    for (auto &section : sectionUi_)
        section.inspector->raise();
    for (auto &stats : statsUi_)
        stats.inspector->raise();
    for (auto &measure : measureUi_)
        measure.inspector->raise();
    for (auto *inspector : costInspectors_)
        inspector->raise();
    displayTools_->raise();
    unit_->raise();
    cube_->raise();
    settingsBackdrop_->raise();
    toolbar_->raise();
    settingsOverlay_->raise();
}

void ViewerWindow::refreshUi()
{
    if (!notice_)
        return;
    view_->setModelSelection(pendingModelAction_.has_value());
    view_->setPicking({pickFor(0) != Pick::None, pickFor(1) != Pick::None});
    for (int side : {0, 1})
        updateFaceTargets(side);
    const int side = view_->activeSide();
    const bool hasModel = hasVisibleModel();
    cube_->setVisible(hasModel);
    cube_->setSectionPicking(pickFor(side) == Pick::Section);
    const auto &doc = documents_[side];
    syncingUi_ = true;
    const bool exportPending = pendingModelAction_ && pendingModelAction_->slicerId.isEmpty();
    const std::array checked{settingsOpen_, panel_ == Panel::Section, split_, panel_ == Panel::Stats,
                             panel_ == Panel::Measure, pick_ == Pick::Align, exportPending,
                             panel_ == Panel::CostEstimator};
    for (std::size_t i = 0; i < tools_.size(); ++i)
        tools_[i]->setChecked(checked[i]);
    const auto modelReady = [this](int pane) {
        return documents_[pane].scene && !documents_[pane].loading;
    };
    for (const int index : {1, 3, 4})
        tools_[index]->setEnabled(hasModel);
    tools_[5]->setEnabled(pick_ == Pick::Align || modelReady(0) || (split_ && modelReady(1)));
    tools_[6]->setEnabled(exportPending || canUseModel(0, {}) || (split_ && canUseModel(1, {})));
    tools_[7]->setEnabled(costEstimatorAvailable_ && (checked[7] || modelReady(0) || (split_ && modelReady(1))));
    for (std::size_t i = 0; i < slicerControls_.size(); ++i) {
        const ModelAction action{slicers_[i].id};
        const bool pending = pendingModelAction_ && pendingModelAction_->slicerId == action.slicerId;
        auto *tool = slicerControls_[i].tool;
        tool->setChecked(pending);
        tool->setEnabled(pending || canUseModel(0, action) || (split_ && canUseModel(1, action)));
    }
    divider_->setVisible(split_);
    if (settingsTitle_)
        syncSettings();
    for (std::size_t i = 0; i < displayModes_.size(); ++i) {
        displayModes_[i]->setChecked(i == std::size_t(view_->display()));
        displayModes_[i]->setEnabled(hasModel);
    }
    for (int pane = 0; pane < 2; ++pane) {
        auto &section = sectionUi_[pane];
        const auto &model = documents_[pane];
        const bool ready = modelReady(pane);
        const bool hasCut = ready && model.basePlane.has_value();
        section.select->setChecked(pickFor(pane) == Pick::Section);
        section.select->setEnabled(ready);
        section.clear->setEnabled(!model.loading && (!split_ || ready));
        section.invert->setChecked(model.flipped);
        section.offset->setValue(qRound(model.cutPosition * 1000));
        section.invert->setEnabled(hasCut);
        section.offset->setEnabled(hasCut && model.cutRange.second > model.cutRange.first);
        for (int axis = 0; axis < 3; ++axis) {
            section.axes[axis]->setEnabled(ready);
            section.axes[axis]->setChecked(model.basePlane && std::abs(model.basePlane->normal[axis]) > 0.99999f);
        }
        section.inspector->setVisible(panel_ == Panel::Section && (pane == 0 || split_));
    }
    for (int i = 0; i < int(measureUi_.size()); ++i) {
        const bool shown = panel_ == Panel::Measure && (i == 0 || split_);
        measureUi_[i].inspector->setVisible(shown);
        if (shown)
            refreshMeasureUi(i);
    }

    auto unit = effectiveUnit(side);
    if (!unit.isEmpty() && doc.scene && doc.scene->unit.isEmpty())
        unit += QLatin1Char('*');
    unit_->setText(unit.isEmpty() ? QStringLiteral("--") : unit);
    unit_->setToolTip(unitHint(side));
    unit_->setAccessibleName(tr("Unit") + QStringLiteral(" · ") + unitHint(side));
    unit_->setEnabled(doc.scene && !doc.loading);

    for (int i = 0; i < 2; ++i) {
        auto &pane = panes_[i];
        const auto &model = documents_[i];
        const bool show = split_ || i == 0;
        pane.identity->setVisible(split_ && model.scene && !model.loading && !pendingModelAction_
                                  && model.error.isEmpty() && model.uploadError.isEmpty());
        if (!pane.identity->isHidden()) {
            auto display = effectiveUnit(i);
            if (display.isEmpty())
                display = QStringLiteral("—");
            else if (model.scene->unit.isEmpty())
                display += u'*';
            const auto source = model.scene->fileUnit;
            if (!source.isEmpty() && source != display)
                display = source + QStringLiteral(" → ") + display;
            const auto text = QStringLiteral("%1  ·  %2  ·  %3").arg(i ? "B" : "A",
                QFileInfo(model.path).fileName(), display);
            pane.identity->setAccessibleName(text);
            const auto style = QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %3; "
                                              "border-radius: 7px; padding: 3px 8px; }")
                .arg(colors_.panel.name(), (side == i ? colors_.text : colors_.secondary).name(),
                     (side == i ? colors_.active : colors_.border).name());
            if (pane.identity->styleSheet() != style)
                pane.identity->setStyleSheet(style);
        }
        pane.selectModel->setVisible(split_ && pendingModelAction_.has_value());
        if (pendingModelAction_) {
            pane.selectModel->setEnabled(canUseModel(i, *pendingModelAction_));
            const auto *slicer = slicerById(pendingModelAction_->slicerId);
            const auto action = slicer ? tr("Open in %1").arg(slicer->name) : tr("Export");
            caption(pane.selectModel, action);
        }
        if (show && panel_ == Panel::Stats)
            refreshStats(i);
        statsUi_[i].inspector->setVisible(show && panel_ == Panel::Stats);
        const bool showCost = show && panel_ == Panel::CostEstimator;
        auto *cost = costPanels_[i];
        if (cost) {
            const auto scene = model.refinement ? model.refinement : model.scene;
            const auto unit = effectiveUnit(i);
            const auto scale = scene && scene->unit.isEmpty() ? unitToMillimeters(unit) : 1.0;
            const bool meshReady = scene && scene->quality == Scene::Quality::Final && !model.loading && (!model.preview || model.refinement);
            const bool pending = model.loading || (scene && ((!model.stats && !model.statsFailed)
                || (model.preview && !model.refinement)));
            const bool failed = scene && (model.statsFailed || scene->quality != Scene::Quality::Final) && !pending;
            cost->setModel(failed ? nullptr : scene, model.visibility, scale, model.stats ? &*model.stats : nullptr, pending,
                meshReady, QFileInfo(model.path).fileName(), unit, displayUnitScale(i));
            cost->setActive(showCost);
        }
        costInspectors_[i]->setVisible(showCost);
        pane.parts->setVisible(show && model.scene && model.scene->parts && !pane.partsPending);
        pane.parts->setEnabled(!model.loading);
        const bool loadingVisible = model.loading && model.pendingLoadClock.elapsed() >= 250;
        pane.progress->setValue(model.loadProgress ? model.loadProgress->load(std::memory_order_relaxed) : 0);
        pane.progress->setVisible(show && loadingVisible);
        pane.progress->setAccessibleName(tr("Opening…"));
        const auto &error = model.error.isEmpty() ? model.uploadError : model.error;
        pane.placeholder->setVisible(show && !model.loading && (!model.scene || !error.isEmpty()));
        pane.open->setVisible(!model.scene && !model.loading);
        const auto status = model.loading ? QString{} : !error.isEmpty() ? error
                                           : !model.scene ? tr("Drop a model here") : QString{};
        pane.status->setText(pane.status->fontMetrics().elidedText(status.simplified(), Qt::ElideMiddle, 453));
        pane.status->setToolTip(status);
        pane.status->setVisible(!status.isEmpty());
    }
    syncingUi_ = false;
    layoutOverlays();
    if (sceneFullscreen_)
        for (auto *widget : stage_->findChildren<QWidget *>(QString{}, Qt::FindDirectChildrenOnly))
            if (widget != view_)
                widget->hide();
}

void ViewerWindow::setSceneFullscreen(bool enabled)
{
    if (sceneFullscreen_ == enabled)
        return;
    if (enabled) {
        wasMaximized_ = isMaximized();
        if (settingsOpen_)
            setSettingsOpen(false);
        fullscreenVisible_.clear();
        for (auto *widget : stage_->findChildren<QWidget *>(QString{}, Qt::FindDirectChildrenOnly))
            if (widget != view_ && widget->isVisible())
                fullscreenVisible_.push_back(widget);
        sceneFullscreen_ = true;
        showFullScreen();
        for (auto *widget : stage_->findChildren<QWidget *>(QString{}, Qt::FindDirectChildrenOnly))
            if (widget != view_)
                widget->hide();
        view_->setFocus(Qt::OtherFocusReason);
    } else {
        sceneFullscreen_ = false;
        if (wasMaximized_)
            showMaximized();
        else
            showNormal();
        for (auto *widget : fullscreenVisible_)
            if (widget != notice_ || noticeTimer_.isActive())
                widget->show();
        fullscreenVisible_.clear();
        refreshUi();
    }
}

void ViewerWindow::refreshStats(int side)
{
    const auto &doc = documents_[side];
    auto &ui = statsUi_[side];
    const bool ready = !doc.loading && doc.stats.has_value();
    const bool showMesh = ready && !doc.stats->cad;
    ui.title->setText(split_ ? tr("Model Statistics") :
        doc.scene && !doc.scene->isCad ? tr("Mesh Statistics") : tr("3D Model Statistics"));
    ui.status->setVisible(!ready);
    if (!ready)
        ui.status->setText(doc.loading ? tr("Loading…") : doc.statsFailed ? tr("Statistics unavailable")
                          : doc.scene ? tr("Calculating…") : tr("No model"));
    ui.headings[0]->setVisible(ready);
    ui.headings[1]->setVisible(ready);
    ui.headings[2]->setVisible(showMesh);
    ui.headings[1]->setText(showMesh ? tr("Mesh geometry") : tr("CAD structure"));
    for (int i = 0; i < StatCount; ++i) {
        const bool visible = ready && (i < Parts || (showMesh ? i >= Meshes : i < Meshes));
        const auto &row = ui.rows[i];
        row.label->setVisible(visible);
        row.value->setVisible(visible);
        row.copy->setVisible(visible);
    }
    if (!ready)
        return;

    const auto &stats = *doc.stats;
    const auto unit = effectiveUnit(side);
    const auto suffix = unit.isEmpty() ? QString{} : QStringLiteral(" ") + unit;
    const double scale = displayUnitScale(side);
    const auto size = stats.bounds.high - stats.bounds.low;
    const auto quantity = [&](double value, QChar power) {
        return number(value) + (suffix.isEmpty() ? suffix : suffix + power);
    };
    const auto set = [&](Stat stat, const QString &value) {
        auto &row = ui.rows[stat];
        row.value->setText(value.isEmpty() ? QStringLiteral("—") : value);
        row.copy->setEnabled(!value.isEmpty());
    };
    const auto count = [&](Stat stat, std::uint64_t value) { set(stat, QLocale().toString(qulonglong(value))); };
    set(BoxSize, stats.bounds.valid ? QStringLiteral("X %1%4\nY %2%4\nZ %3%4").arg(
        number(size.x() / scale), number(size.y() / scale), number(size.z() / scale), suffix) : QString());
    set(BoxDiagonal, stats.bounds.valid ? number(size.length() / scale) + suffix : QString());
    set(Area, quantity(stats.area / (scale*scale), QChar(0x00b2)));
    set(Volume, stats.volume ? quantity(*stats.volume / (scale*scale*scale), QChar(0x00b3)) : QString());
    if (showMesh) {
        count(Meshes, stats.mesh.meshes);
        count(UniqueMeshes, stats.mesh.uniqueMeshes);
        count(Vertices, stats.mesh.vertices);
        count(Triangles, stats.mesh.triangles);
        count(OpenMeshes, stats.mesh.openMeshes);
        count(BoundaryEdges, stats.mesh.boundaryEdges);
        count(MeshesWithErrors, stats.mesh.meshesWithErrors);
        count(NonManifold, stats.mesh.nonManifoldEdges);
        count(Winding, stats.mesh.windingErrors);
        count(Degenerate, stats.mesh.degenerateTriangles);
    } else {
        count(Parts, doc.visibleCount);
        count(CadSolids, stats.cad->solids);
        count(CadFaces, stats.cad->faces);
    }
}

void ViewerWindow::setPanel(Panel panel)
{
    if (panel == Panel::CostEstimator && !costEstimatorAvailable_)
        return;
    setPendingModelAction(std::nullopt);
    if (settingsOpen_)
        setSettingsOpen(false);
    if (panel != panel_) {
        if (panel_ == Panel::Section)
            for (int side : {0, 1})
                clearCut(side);
        panel_ = panel;
        if (panel == Panel::Section) {
            for (int side = 0; side < 2; ++side) {
                documents_[side].sectionPicking = true;
                sectionUi_[side].inspector->verticalScrollBar()->setValue(0);
            }
        }
        if (panel == Panel::Measure)
            for (auto &ui : measureUi_)
                ui.inspector->verticalScrollBar()->setValue(0);
        if (panel == Panel::CostEstimator) {
            for (auto *inspector : costInspectors_)
                inspector->verticalScrollBar()->setValue(0);
            for (int side = 0; side < (split_ ? 2 : 1); ++side)
                computeStats(side);
        }
        if (panel == Panel::Stats) {
            for (int side = 0; side < (split_ ? 2 : 1); ++side) {
                statsUi_[side].inspector->verticalScrollBar()->setValue(0);
                computeStats(side);
            }
        }
    }
    setPick(panel == Panel::Measure ? Pick::Measure : panel == Panel::Section ? Pick::Section : Pick::None);
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::applySpaceMouseSettings()
{
    const auto locale = QLocale();
    const int rotation = spaceMouseRotation_->value(), zoom = spaceMouseZoom_->value();
    const bool legacy = legacySpaceMouse_->isChecked();
    spaceMouseValues_[0]->setText(locale.toString(rotation) + locale.percent());
    spaceMouseValues_[1]->setText(locale.toString(zoom) + locale.percent());
    view_->setSpaceMouseOptions(rotation, zoom, legacy);
    if (mouse_)
        mouse_->setLegacyMode(legacy);
}

void ViewerWindow::chooseSurfaceColor()
{
    QDialog picker(this);
    picker.setObjectName(QStringLiteral("surfaceColorPicker"));
    picker.setWindowTitle(tr("Default surface color"));
    picker.setLayoutDirection(Qt::LeftToRight);
    picker.setStyleSheet(QStringLiteral(R"(
        QDialog#surfaceColorPicker { background: %1; }
        QDialog#surfaceColorPicker QLineEdit, QDialog#surfaceColorPicker QPushButton {
            background: %2; color: %3; border: 1px solid %4; border-radius: 7px; padding: 5px 10px;
        }
        QDialog#surfaceColorPicker QLineEdit:focus, QDialog#surfaceColorPicker QPushButton:hover,
        QDialog#surfaceColorPicker QPushButton:focus { border-color: %5; }
        QDialog#surfaceColorPicker QPushButton:default { background: %6; }
        QDialog#surfaceColorPicker QPushButton:disabled { color: %5; }
    )").arg(colors_.panel.name(), colors_.scene.name(), colors_.text.name(), colors_.border.name(),
           colors_.secondary.name(), colors_.selection.name()));
    auto *layout = new QVBoxLayout(&picker);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    auto *field = new SaturationValueField;
    field->setAccessibleName(tr("Saturation and brightness"));
    layout->addWidget(field);
    auto *hueLabel = new QLabel(tr("Hue"));
    auto *hue = new QSlider(Qt::Horizontal);
    hue->setRange(0, 359);
    hue->setAccessibleName(hueLabel->text());
    hueLabel->setBuddy(hue);
    hue->setStyleSheet(QStringLiteral(R"(
        QSlider::groove:horizontal { height: 10px; border-radius: 5px;
            background: qlineargradient(x1:0, y1:0, x2:1, y2:0,
                stop:0 #f00, stop:0.167 #ff0, stop:0.333 #0f0, stop:0.5 #0ff,
                stop:0.667 #00f, stop:0.833 #f0f, stop:1 #f00); }
        QSlider::handle:horizontal { width: 14px; margin: -3px 0; border-radius: 7px;
            background: #fff; border: 1px solid #555; }
    )"));
    auto *controls = new QGridLayout;
    controls->setColumnStretch(1, 1);
    controls->addWidget(hueLabel, 0, 0);
    controls->addWidget(hue, 0, 1, 1, 2);
    auto *hexLabel = new QLabel(tr("Hex"));
    auto *hex = new QLineEdit;
    hex->setObjectName(QStringLiteral("surfaceColorHex"));
    hex->setMaxLength(7);
    hex->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("#?[0-9A-Fa-f]{6}")), hex));
    hex->setAccessibleName(hexLabel->text());
    hexLabel->setBuddy(hex);
    auto *preview = new QLabel;
    controls->addWidget(hexLabel, 1, 0);
    controls->addWidget(hex, 1, 1);
    controls->addWidget(preview, 1, 2);
    layout->addLayout(controls);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Reset);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &picker, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &picker, &QDialog::reject);

    QColor color = defaultSurfaceColor_;
    const auto refresh = [&](bool writeHex) {
        const QSignalBlocker block(hue);
        if (color.hsvHue() >= 0)
            hue->setValue(color.hsvHue());
        field->setChannels(hue->value() / 360.0, color.hsvSaturationF(), color.valueF());
        if (writeHex)
            hex->setText(color.name().toUpper());
        buttons->button(QDialogButtonBox::Ok)->setEnabled(true);
        preview->setPixmap(colorSwatch(color).pixmap(QSize(26, 26), devicePixelRatioF()));
        view_->setDefaultSurfaceColor(color);
    };
    field->changed = [&](qreal saturation, qreal value) {
        color = QColor::fromHsvF(hue->value() / 360.0, saturation, value);
        refresh(true);
    };
    connect(hue, &QSlider::valueChanged, &picker, [&](int value) {
        color = QColor::fromHsvF(value / 360.0, color.hsvSaturationF(), color.valueF());
        refresh(true);
    });
    connect(hex, &QLineEdit::textEdited, &picker, [&](const QString &text) {
        if (!hex->hasAcceptableInput()) {
            buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
            return;
        }
        color = QColor::fromString(text.startsWith(u'#') ? text : u'#' + text);
        refresh(false);
    });
    connect(buttons->button(QDialogButtonBox::Reset), &QPushButton::clicked, &picker, [&] {
        color = ui::accent;
        refresh(true);
    });
    refresh(true);
    picker.adjustSize();
    const auto stageRect = QRect(stage_->mapToGlobal(QPoint()), stage_->size());
    picker.move(stageRect.left() + 16, stageRect.center().y() - picker.height() / 2);
    settingsBackdrop_->hide();
    settingsOverlay_->hide();
    if (picker.exec() == QDialog::Accepted) {
        defaultSurfaceColor_ = color.toRgb();
        settings_.setValue(QStringLiteral("defaultSurfaceColor"), defaultSurfaceColor_.name());
        surfaceColorSetting_->setIcon(colorSwatch(defaultSurfaceColor_));
        surfaceColorSetting_->setText(defaultSurfaceColor_.name().toUpper());
    }
    view_->setDefaultSurfaceColor(defaultSurfaceColor_);
    refreshDimensions();
    settingsBackdrop_->show();
    settingsOverlay_->show();
    surfaceColorSetting_->setFocus(Qt::OtherFocusReason);
}

void ViewerWindow::setSettingsOpen(bool open)
{
    if (settingsOpen_ == open) {
        refreshUi();
        return;
    }
    if (open) {
        ensureSettings();
        setPanel(Panel::None);
    }
    settingsOpen_ = open;
    settingsBackdrop_->setVisible(open);
    settingsOverlay_->setVisible(open);
    if (open) {
        settingsOverlay_->verticalScrollBar()->setValue(0);
        view_->clearSpaceMouseMotion();
        settingsClose_->setFocus(Qt::OtherFocusReason);
    } else {
        manageSlicers_->setChecked(false);
        tools_[0]->setFocus(Qt::OtherFocusReason);
    }
    refreshUi();
}

void ViewerWindow::offerFileAssociationsOnFirstRun()
{
    if (settings_.value(QStringLiteral("fileAssociationsPromptShown"), false).toBool())
        return;
    settings_.setValue(QStringLiteral("fileAssociationsPromptShown"), true);
    showFileAssociations();
}

void ViewerWindow::showFileAssociations()
{
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("fileAssociationsDialog"));
    dialog.setWindowTitle(tr("File associations"));
    dialog.resize(510, 610);
    dialog.setStyleSheet(QStringLiteral(R"(
        QDialog#fileAssociationsDialog { background: %1; color: %2; }
        QFrame[associationRow="true"] { background: %3; border: 1px solid %4; border-radius: 8px; }
        QLabel { border: none; background: transparent; color: %2; }
        QLabel[secondary="true"] { color: %5; }
        QScrollArea { border: none; background: transparent; }
        QPushButton { background: %3; color: %2; border: 1px solid %4;
                      border-radius: 7px; padding: 6px 12px; }
        QPushButton:hover, QPushButton:focus { border-color: %5; }
    )").arg(colors_.panel.name(), colors_.text.name(), colors_.scene.name(),
           colors_.border.name(), colors_.secondary.name()));
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(18, 16, 18, 16);
    layout->setSpacing(10);
    auto *title = new QLabel(tr("File associations"));
    title->setProperty("heading", true);
    auto heading = title->font();
    heading.setPointSizeF(heading.pointSizeF() * 1.3);
    heading.setBold(true);
    title->setFont(heading);
    layout->addWidget(title);
#ifdef Q_OS_WIN
    const bool installerRegistered = installerFileAssociationsRegistered();
    auto *explanation = new QLabel(installerRegistered
        ? tr("The installer registered all supported model types. Choose your defaults in Windows Default apps.")
        : tr("Choose which model types appear under Open with. Windows controls the default app for each type separately."));
#else
    constexpr bool installerRegistered = false;
    auto *explanation = new QLabel(tr("Choose which model types open in Apium 3D Viewer. "
        "Turning a type off restores its previous app when available."));
#endif
    explanation->setWordWrap(true);
    explanation->setProperty("secondary", true);
    layout->addWidget(explanation);
    auto *bulkActions = new QHBoxLayout;
    auto *enableAll = new QPushButton(tr("Enable all"));
    enableAll->setObjectName(QStringLiteral("fileAssociationsEnableAll"));
    auto *disableAll = new QPushButton(tr("Disable all"));
    disableAll->setObjectName(QStringLiteral("fileAssociationsDisableAll"));
    bulkActions->addWidget(enableAll);
    bulkActions->addWidget(disableAll);
    bulkActions->addStretch();
    layout->addLayout(bulkActions);
    enableAll->setVisible(!installerRegistered);
    disableAll->setVisible(!installerRegistered);
#ifdef Q_OS_MACOS
    auto *restoreStatus = new QLabel;
    restoreStatus->setProperty("secondary", true);
    restoreStatus->setWordWrap(true);
    restoreStatus->hide();
    layout->addWidget(restoreStatus);
    QStringList unavailableRestorations;
#endif
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    auto *list = new QWidget;
    auto *rows = new QVBoxLayout(list);
    rows->setContentsMargins(0, 0, 4, 0);
    rows->setSpacing(6);
    struct AssociationRow {
        QString extension;
        SettingsSwitch *toggle;
        QLabel *detail;
    };
    std::vector<AssociationRow> associationRows;
    QStringList pendingChanges;
    QString activeExtension;
#ifdef Q_OS_WIN
    bool batchChange = false;
#endif
    bool enableChanges = false;
    QStringList batchErrors;
    const auto refreshRows = [this, &associationRows] {
        for (const auto &row : associationRows) {
            const QSignalBlocker block(row.toggle);
            row.toggle->setChecked(fileAssociationRegistered(row.extension));
            const auto current = currentFileAssociation(row.extension);
#ifdef Q_OS_WIN
            const bool viewerDefault = isViewerFileAssociation(current);
#else
            const bool viewerDefault = row.toggle->isChecked();
#endif
            auto description = viewerDefault ? tr("Current default: Apium 3D Viewer")
                : current.isEmpty() ? tr("Current default: none")
                                    : tr("Current default: %1").arg(current);
            QStringList shared;
            const auto group = fileAssociationGroup(row.extension);
            for (const auto &other : associationRows)
                if (other.extension != row.extension && fileAssociationGroup(other.extension) == group)
                    shared.push_back(other.extension);
            if (!shared.isEmpty())
                description += QStringLiteral(" · ") + tr("Also affects %1").arg(shared.join(QStringLiteral(", ")));
            row.detail->setText(description);
        }
    };
    std::function<void()> startNextChange;
    const auto changeFinished = [&](const QString &error) {
        if (!error.isEmpty())
            batchErrors.push_back(tr("Could not update %1: %2").arg(activeExtension, error));
#ifdef Q_OS_WIN
        if (error.isEmpty() && !batchChange && !enableChanges
            && isViewerFileAssociation(currentFileAssociation(activeExtension))) {
            QMessageBox notice(&dialog);
            notice.setWindowTitle(tr("Restore the previous default"));
            notice.setText(tr("Windows still uses Apium 3D Viewer for %1. "
                "To restore the previous app, choose it in Windows Default apps.").arg(activeExtension));
            const auto previous = settings_.value(QStringLiteral("fileAssociations/previous/")
                                                  + fileAssociationGroup(activeExtension)).toString();
            if (!previous.isEmpty())
                notice.setInformativeText(tr("Previous default: %1").arg(previous));
            auto *open = notice.addButton(tr("Open Windows settings"), QMessageBox::AcceptRole);
            notice.addButton(QMessageBox::Close);
            notice.exec();
            if (notice.clickedButton() == open)
                QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:defaultapps")));
        }
#endif
        startNextChange();
    };
    startNextChange = [&] {
        while (!pendingChanges.isEmpty()) {
            activeExtension = pendingChanges.takeFirst();
            if (fileAssociationRegistered(activeExtension) == enableChanges)
                continue;
            const auto previousKey = QStringLiteral("fileAssociations/previous/") + fileAssociationGroup(activeExtension);
            if (enableChanges)
                settings_.setValue(previousKey, currentFileAssociation(activeExtension));
            const auto previous = settings_.value(previousKey).toString();
            const auto completed = [guard = QPointer(&dialog), changeFinished](const QString &error) {
                if (guard)
                    QTimer::singleShot(0, guard.data(), [changeFinished, error] { changeFinished(error); });
            };
#ifdef Q_OS_MACOS
            const auto request = setFileAssociationRegistered(activeExtension, enableChanges, previous, completed);
            if (request == FileAssociationRequest::PreviousAppUnavailable) {
                unavailableRestorations.push_back(fileAssociationGroup(activeExtension));
                continue;
            }
            if (request == FileAssociationRequest::UnsupportedType) {
                batchErrors.push_back(tr("The file type %1 is unavailable.").arg(activeExtension));
                continue;
            }
#else
            QString error;
            if (!setFileAssociationRegistered(activeExtension, enableChanges, previous, &error) && error.isEmpty())
                error = tr("The system did not apply the change.");
            completed(error);
#endif
            return;
        }
        activeExtension.clear();
        refreshRows();
        list->setEnabled(true);
        enableAll->setEnabled(true);
        disableAll->setEnabled(true);
#ifdef Q_OS_MACOS
        if (!unavailableRestorations.isEmpty()) {
            QStringList blockedExtensions;
            for (const auto &row : associationRows) {
                if (row.toggle->isChecked()
                    && unavailableRestorations.contains(fileAssociationGroup(row.extension)))
                    blockedExtensions.push_back(row.extension);
            }
            if (!blockedExtensions.isEmpty()) {
                restoreStatus->setText(tr("No previous app is available for %1. macOS requires an app when changing "
                    "the default. To stop macOS from using the viewer without choosing another app, remove its "
                    "installed copies.").arg(blockedExtensions.join(QStringLiteral(", "))));
                restoreStatus->show();
            }
        }
#endif
        if (!batchErrors.isEmpty()) {
#ifdef Q_OS_MACOS
            qWarning().noquote() << batchErrors.join(u'\n');
#else
            QMessageBox::warning(&dialog, tr("File associations"), batchErrors.join(u'\n'));
#endif
        }
    };
    const auto requestChanges = [&](const QStringList &extensions, bool enabled) {
        if (installerRegistered || !activeExtension.isEmpty() || !pendingChanges.isEmpty())
            return;
        QStringList groups;
        for (const auto &extension : extensions) {
            const auto group = fileAssociationGroup(extension);
            if (group.isEmpty() || groups.contains(group) || fileAssociationRegistered(extension) == enabled)
                continue;
            groups.push_back(group);
            pendingChanges.push_back(extension);
        }
        if (pendingChanges.isEmpty()) {
            refreshRows();
            return;
        }
#ifdef Q_OS_LINUX
        const auto prompt = enabled ? tr("Set Apium 3D Viewer as the default app for the selected file types?")
                                    : tr("Restore the previous default apps for the selected file types?");
        if (QMessageBox::question(&dialog, tr("File associations"), prompt,
                                  QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
            pendingChanges.clear();
            refreshRows();
            return;
        }
#endif
#ifdef Q_OS_WIN
        batchChange = extensions.size() > 1;
#endif
        enableChanges = enabled;
        batchErrors.clear();
#ifdef Q_OS_MACOS
        unavailableRestorations.clear();
        restoreStatus->hide();
#endif
        list->setEnabled(false);
        enableAll->setEnabled(false);
        disableAll->setEnabled(false);
        startNextChange();
    };
    const auto patterns = modelFilePatterns().split(u' ', Qt::SkipEmptyParts);
    QStringList extensions;
    for (const auto &pattern : patterns) {
        const auto extension = pattern.mid(1);
        extensions.push_back(extension);
        auto *row = new QFrame;
        row->setProperty("associationRow", true);
        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(12, 8, 12, 8);
        auto *label = new QLabel(extension);
        auto labelFont = label->font();
        labelFont.setBold(true);
        label->setFont(labelFont);
        auto *detail = new QLabel;
        detail->setProperty("secondary", true);
        detail->setWordWrap(true);
        auto *text = new QVBoxLayout;
        text->setSpacing(1);
        text->addWidget(label);
        text->addWidget(detail);
        rowLayout->addLayout(text, 1);
        auto *toggle = new SettingsSwitch;
        toggle->setObjectName(QStringLiteral("fileAssociationSwitch") + extension);
        toggle->setAccessibleName(tr("Open %1 with Apium 3D Viewer").arg(extension));
        toggle->setVisible(!installerRegistered);
        rowLayout->addWidget(toggle);
        associationRows.push_back({extension, toggle, detail});
        connect(toggle, &QCheckBox::toggled, &dialog, [&requestChanges, extension](bool enabled) {
            requestChanges({extension}, enabled);
        });
        rows->addWidget(row);
    }
    connect(enableAll, &QPushButton::clicked, &dialog, [&] { requestChanges(extensions, true); });
    connect(disableAll, &QPushButton::clicked, &dialog, [&] { requestChanges(extensions, false); });
    refreshRows();
    rows->addStretch();
    scroll->setWidget(list);
    layout->addWidget(scroll, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
#ifdef Q_OS_WIN
    auto *windowsSettings = buttons->addButton(tr("Windows Default apps"), QDialogButtonBox::ActionRole);
    connect(windowsSettings, &QPushButton::clicked, &dialog, [installerRegistered, &associationRows] {
        const auto registeredForUser = std::ranges::any_of(associationRows, [](const auto &row) {
            return row.toggle->isChecked();
        });
        auto url = QStringLiteral("ms-settings:defaultapps");
        if (installerRegistered)
            url += QStringLiteral("?registeredAppMachine=Apium%203D%20Viewer");
        else if (registeredForUser)
            url += QStringLiteral("?registeredAppUser=Apium%203D%20Viewer");
        QDesktopServices::openUrl(QUrl(url));
    });
    connect(qApp, &QGuiApplication::applicationStateChanged, &dialog, [&](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive && activeExtension.isEmpty())
            refreshRows();
    });
#endif
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}

void ViewerWindow::setDisplay(Display mode)
{
    view_->setDisplay(mode);
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::showNotice(const QString &message)
{
    notice_->setText(notice_->fontMetrics().elidedText(message, Qt::ElideMiddle, 560));
    notice_->setToolTip(message);
    notice_->show();
    layoutOverlays();
    noticeTimer_.start(3400);
}

void ViewerWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::LanguageChange)
        translateUi();
    if (event->type() == QEvent::FontChange)
        layoutOverlays();
}

bool ViewerWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == stage_ && event->type() == QEvent::Resize) {
        layoutOverlays();
        refreshDimensions();
    }
    if (event->type() == QEvent::LayoutRequest && notice_
        && (watched == sectionUi_[0].inspector->widget() || watched == sectionUi_[1].inspector->widget()
            || watched == statsUi_[0].inspector->widget()
            || watched == statsUi_[1].inspector->widget() || watched == settingsOverlay_->widget()
            || watched == measureUi_[0].inspector->widget() || watched == measureUi_[1].inspector->widget()
            || watched == costPanels_[0] || watched == costPanels_[1])
        && static_cast<QWidget *>(watched)->isVisible() && !overlayLayoutTimer_.isActive())
        overlayLayoutTimer_.start();
    if (panel_ == Panel::Section && event->type() == QEvent::MouseButtonPress)
        for (int side = 0; side < (split_ ? 2 : 1); ++side)
            if (watched == sectionUi_[side].offset || watched == sectionUi_[side].inspector->widget())
                view_->activate(side);
    if (panel_ == Panel::Measure && (event->type() == QEvent::FocusIn || event->type() == QEvent::MouseButtonPress))
        for (int side = 0; side < (split_ ? 2 : 1); ++side) {
            const auto &ui = measureUi_[side];
            if (watched == ui.filter || watched == ui.unit || watched == ui.decimals || watched == ui.finish
                || watched == ui.clear || watched == ui.value || watched == ui.inspector->widget())
                view_->activate(side);
        }
    if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Space)
        for (int side = 0; side < 2; ++side)
            if (watched == panes_[side].tree) {
                if (auto *selected = panes_[side].tree->currentItem())
                    togglePartVisibility(side, *selected);
                return true;
            }
    return QMainWindow::eventFilter(watched, event);
}

bool ViewerWindow::sharedUnits() const
{
    // Do not change the physical scale of a unitless mesh when comparing it.
    return split_ && documents_[0].scene && documents_[1].scene
        && !documents_[0].scene->unit.isEmpty() && !documents_[1].scene->unit.isEmpty();
}

QString ViewerWindow::effectiveUnit(int side) const
{
    const auto &doc = documents_[side];
    if (!doc.scene)
        return {};
    if (sharedUnits()) {
        if (!comparisonUnit_.isEmpty())
            return comparisonUnit_;
        const auto &a = documents_[0].scene->fileUnit;
        const auto &b = documents_[1].scene->fileUnit;
        return !a.isEmpty() && a == b ? a : QStringLiteral("mm");
    }
    if (!doc.unitOverride.isEmpty())
        return doc.unitOverride;
    if (!doc.scene->unit.isEmpty())
        return doc.scene->fileUnit.isEmpty() ? doc.scene->unit : doc.scene->fileUnit;
    return defaultUnit_.isEmpty() ? doc.scene->inferredUnit : defaultUnit_;
}

double ViewerWindow::displayUnitScale(int side) const
{
    const auto &doc = documents_[side];
    if (!doc.scene || doc.scene->unit.isEmpty())
        return 1;
    if (sharedUnits())
        return unitToMillimeters(effectiveUnit(side));
    return doc.unitOverride.isEmpty() ? doc.scene->millimetersPerUnit : unitToMillimeters(doc.unitOverride);
}

QString ViewerWindow::unitHint(int side) const
{
    const auto &doc = documents_[side];
    const auto unit = effectiveUnit(side);
    if (unit.isEmpty())
        return tr("Unknown model unit");
    if (sharedUnits())
        return tr("%1 · Both models").arg(unit);
    if (!doc.scene->unit.isEmpty()) {
        if (!doc.unitOverride.isEmpty())
            return tr("%1 · Display unit").arg(unit);
        return doc.scene->fileUnit.isEmpty() ? tr("File units converted to %1").arg(unit)
                                             : tr("%1 · From file").arg(unit);
    }
    if (!doc.unitOverride.isEmpty())
        return tr("%1* · Assigned to document").arg(unit);
    if (defaultUnit_.isEmpty())
        return tr("%1* · Estimated from geometry").arg(unit);
    return tr("%1* · Assumed from settings").arg(unit);
}

void ViewerWindow::showUnits()
{
    const auto side = view_->activeSide();
    const auto &doc = documents_[side];
    if (!doc.scene || doc.loading)
        return;
    const bool unitless = doc.scene->unit.isEmpty();
    const auto token = doc.modelLoad;
    QMenu menu(stage_);
    menu.setObjectName(QStringLiteral("unitDropdown"));
    ui::prepareDropdown(menu);
    auto *group = new QActionGroup(&menu);
    group->setExclusive(true);
    for (const auto &u : units) {
        const auto defaultName = sharedUnits() ? tr("Automatic (both models)")
            : unitless ? tr("Use default unit") : tr("Use file unit");
        auto *action = menu.addAction(u.isEmpty() ? defaultName : u);
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(u == (sharedUnits() ? comparisonUnit_ : doc.unitOverride));
        connect(action, &QAction::triggered, this, [this, side, token, u] {
            if (documents_[side].modelLoad != token || documents_[side].loading || (side == 1 && !split_))
                return;
            if (sharedUnits())
                comparisonUnit_ = u;
            else
                documents_[side].unitOverride = u;
            refreshUi();
            refreshDimensions();
        });
    }
    menu.ensurePolished();
    menu.exec(unit_->mapToGlobal(QPoint(unit_->width() - menu.sizeHint().width(), unit_->height() + 4)));
}

static QString formattedQuantity(double value, int decimals)
{
    const auto locale = QLocale();
    if (value != 0 && std::abs(value) < 0.5 * std::pow(10.0, -decimals))
        return locale.toString(value, 'g', std::max(3, decimals));
    return locale.toString(value, 'f', decimals);
}

QString ViewerWindow::number(double value) const
{
    return formattedQuantity(value, decimalPlaces_);
}

QString ViewerWindow::measurementFeatureName(const MeasureFeature &feature) const
{
    switch (feature.kind) {
    case FeatureKind::Point: return feature.surfacePoint ? tr("Surface point") : tr("Point");
    case FeatureKind::Edge: return tr("Edge");
    case FeatureKind::Circle: return tr("Circle");
    case FeatureKind::Plane: return tr("Plane");
    }
    return {};
}

QString ViewerWindow::measurementText(int side, MeasureKind kind, double value, bool approximate) const
{
    const auto &doc = documents_[side];
    const auto &state = doc.measure;
    const bool angle = kind == MeasureKind::Angle;
    const auto viewerUnit = effectiveUnit(side);
    const auto unit = state.unit.isEmpty() ? viewerUnit : state.unit;
    const bool unitless = doc.scene && doc.scene->unit.isEmpty();
    const double scale = angle || unit.isEmpty() ? 1 : unitless
        ? unitToMillimeters(unit) / unitToMillimeters(viewerUnit.isEmpty() ? unit : viewerUnit)
        : state.unit.isEmpty() ? displayUnitScale(side) : unitToMillimeters(unit);
    const auto suffix = angle ? QStringLiteral("°") : unit.isEmpty() ? QString()
        : QStringLiteral(" ") + unit + (unitless ? QStringLiteral("*") : QString());
    const int decimals = state.decimals < 0 ? decimalPlaces_ : state.decimals;
    return (approximate ? QStringLiteral("≈ ") : QString())
        + (kind == MeasureKind::Diameter ? QStringLiteral("⌀ ") : QString())
        + formattedQuantity(value / scale, decimals) + suffix;
}

void ViewerWindow::refreshMeasureUi(int side)
{
    const auto &doc = documents_[side];
    const auto &state = doc.measure;
    auto &ui = measureUi_[side];
    const QSignalBlocker filterSignals(ui.filter), unitSignals(ui.unit), decimalsSignals(ui.decimals);
    ui.title->setText(tr("Measure"));
    ui.filter->setCurrentIndex(ui.filter->findData(int(state.filter)));
    ui.unit->setCurrentIndex(ui.unit->findData(state.unit));
    ui.decimals->setCurrentIndex(ui.decimals->findData(state.decimals));

    const auto single = state.first ? measure(*state.first) : std::nullopt;
    const bool assembling = !state.circlePoints.empty();
    const auto result = state.first ? single : assembling || doc.loading ? std::nullopt : state.result;
    QString prompt;
    if (doc.loading)
        prompt = tr("Loading…");
    else if (!doc.scene)
        prompt = tr("No model");
    else if (state.notice == MeasureNotice::NoMatch)
        prompt = tr("No matching feature here.");
    else if (state.notice == MeasureNotice::Incompatible)
        prompt = tr("Choose a compatible feature.");
    else if (state.notice == MeasureNotice::InvalidCircle)
        prompt = tr("Choose a different point to form a circle.");
    else if (state.filter == MeasureFilter::ThreePointCircle)
        prompt = tr("Select circle point %1 of 3").arg(state.circlePoints.size() + 1);
    else if (state.first)
        prompt = single ? tr("Select another feature or apply") : tr("Select second feature");
    else
        prompt = tr("Select a feature");
    ui.target->setText(prompt);

    QStringList features;
    if (state.first)
        features << measurementFeatureName(*state.first);
    else if (!assembling && !doc.loading)
        for (const auto &feature : state.completed)
            if (feature)
                features << measurementFeatureName(*feature);
    ui.features->setText(features.join(QStringLiteral(" · ")));
    ui.features->setVisible(!features.isEmpty());

    QStringList values;
    if (result) {
        QString label;
        switch (result->kind) {
        case MeasureKind::Length: label = tr("Length"); break;
        case MeasureKind::Diameter: label = tr("Diameter"); break;
        case MeasureKind::Angle: label = tr("Angle"); break;
        case MeasureKind::Distance:
            switch (result->reference) {
            case DistanceReference::Points: label = tr("Distance"); break;
            case DistanceReference::Centers:
                label = state.completed[0] && state.completed[1] && state.completed[0]->kind == FeatureKind::Circle
                    && state.completed[1]->kind == FeatureKind::Circle ? tr("Center distance") : tr("Distance to center");
                break;
            case DistanceReference::Line: label = tr("Distance to line"); break;
            case DistanceReference::Plane: label = tr("Perpendicular distance"); break;
            }
            break;
        }
        values << label + QStringLiteral("  ") + measurementText(side, result->kind, result->value, result->approximate);
        if (result->angleDegrees)
            values << tr("Angle") + QStringLiteral("  ") + measurementText(side, MeasureKind::Angle, *result->angleDegrees, result->approximate);
        if (result->kind != MeasureKind::Angle && doc.scene && doc.scene->unit.isEmpty()) {
            const auto unit = effectiveUnit(side);
            const auto source = unit.isEmpty() ? state.unit : unit;
            if (!source.isEmpty())
                values << tr("* Assumed source unit %1").arg(source);
        }
    }
    ui.value->setText(values.join(QLatin1Char('\n')));
    ui.value->setVisible(!values.isEmpty());
    ui.finish->setVisible(single.has_value() && !assembling);
    ui.finish->setEnabled(single.has_value() && !assembling);
    ui.clear->setVisible(!doc.loading && (state.first || assembling || state.result));
}

void ViewerWindow::refreshDimensions()
{
    if (!notice_)
        return;
    for (int side : {0, 1}) {
        auto &overlay = *panes_[side].dimension;
        if ((panel_ != Panel::Measure || (side == 1 && !split_)) && overlay.isHidden())
            continue;
        const auto &doc = documents_[side];
        const auto &state = doc.measure;
        const auto rect = view_->paneRect(side);
        const auto at = [&](QVector3D point) { return view_->project(side, point) - rect.topLeft(); };
        std::vector<ui::Dimension::Path> paths;
        std::vector<ui::Dimension::Marker> markers;
        std::vector<ui::Dimension::Label> labels;
        if (panel_ == Panel::Measure && (side == 0 || split_) && !doc.loading) {
            const auto clip = currentPlane(side);
            const auto visible = [&](const MeasureFeature &feature) {
                return std::ranges::all_of(feature.sources, [&](const auto &source) {
                    return visibleInstance(doc.visibility.get(), source.instance) && (!clip || clip->distance(source.position) <= 0);
                });
            };
            const auto mark = [&](const MeasureFeature &feature, bool hover = false) {
                if (visible(feature))
                    markers.push_back({at(hover ? feature.snapPoint.value_or(feature.anchor) : feature.anchor),
                                       view_->measurementInk(side, feature.sources), hover});
            };
            const bool assembling = !state.circlePoints.empty();
            for (const auto &p : state.circlePoints)
                mark(p);
            if (state.hover)
                mark(*state.hover, true);
            std::optional<Measurement> result;
            const MeasureFeature *first = nullptr;
            if (state.first) {
                mark(*state.first);
                if (!assembling && visible(*state.first)) {
                    first = &*state.first;
                    result = measure(*first);
                }
            } else if (!assembling) {
                for (const auto &f : state.completed)
                    if (f)
                        mark(*f);
                if (state.completed[0] && visible(*state.completed[0]) && (!state.completed[1] || visible(*state.completed[1]))) {
                    first = &*state.completed[0];
                    result = state.result;
                }
            }
            if (result) {
                const auto ink = view_->measurementInk(side, first->sources);
                const auto text = [&](MeasureKind kind, double value) {
                    return measurementText(side, kind, value, result->approximate);
                };
                if (const auto &angle = result->angleGeometry) {
                    const auto size = view_->pickTolerance(side) * 5;
                    const auto anchor = at(angle->anchor);
                    const auto end = [&](QVector3D direction, float fraction) { return at(angle->anchor + direction * (fraction * size)); };
                    paths.push_back({QPolygonF{end(angle->first, 1), anchor, end(angle->second, 1)}, ink});
                    QPolygonF arc;
                    for (int i = 0; i <= 24; ++i) {
                        const auto t = i / 24.f;
                        arc.push_back(end(((1 - t) * angle->first + t * angle->second).normalized(), 0.65f));
                    }
                    paths.push_back({std::move(arc), ink});
                    labels.push_back({end((angle->first + angle->second).normalized(), 0.65f),
                                      text(MeasureKind::Angle, result->angleDegrees.value_or(result->value)), anchor});
                }
                if (result->kind != MeasureKind::Angle) {
                    const auto from = at(result->first), to = at(result->second);
                    const auto gap = to - from;
                    if (!result->angleGeometry || QPointF::dotProduct(gap, gap) >= 0.25) {
                        if (from != to)
                            paths.push_back({QPolygonF{from, to}, ink});
                        markers.push_back({from, ink});
                        if (from != to)
                            markers.push_back({to, ink});
                        labels.push_back({(from + to) * 0.5, text(result->kind, result->value)});
                    }
                }
            }
            if (state.hover && visible(*state.hover))
                if (const auto preview = measure(*state.hover))
                    labels.push_back({at(state.hover->snapPoint.value_or(state.hover->anchor)),
                                      measurementText(side, preview->kind, preview->value, preview->approximate)});
        }
        const auto inspector = measureUi_[side].inspector->geometry().translated(-rect.topLeft());
        overlay.setData(colors_, std::move(paths), std::move(markers), std::move(labels), inspector);
    }
}


void ViewerWindow::rebuildParts(int side, QTreeWidgetItem *parent)
{
    auto &pane = panes_[side];
    auto *tree = pane.tree;
    const auto &doc = documents_[side];
    const auto &scene = doc.scene;
    const QSignalBlocker blocker(tree);
    if (!parent) {
        tree->clear();
        // Keep large trees out of the first frame. A new load resets this flag.
        pane.partsPending = scene && scene->parts && scene->instances.size() > 256 && !doc.firstFrame;
        if (pane.partsPending || !scene || !scene->parts)
            return;
    }
    const auto *parts = scene->parts.get();
    std::vector<std::size_t> path;
    for (auto *item = parent; item; item = item->parent())
        path.push_back(item->data(0, partIndexRole).toULongLong());
    for (auto it = path.rbegin(); it != path.rend(); ++it)
        parts = &parts->at(*it).children;
    for (std::size_t i = 0; i < parts->size(); ++i) {
        const auto &part = (*parts)[i];
        auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree);
        item->setData(0, partIndexRole, qulonglong(i));
        item->setData(0, firstRole, qulonglong(part.firstInstance));
        item->setData(0, endRole, qulonglong(part.endInstance));
        if (part.name.isEmpty())
            item->setData(0, unnamedRole, unsigned(i + 1));
        else
            item->setText(0, part.name);
        if (!part.children.empty())
            item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    }
    if (!parent && scene->instances.size() <= 256) {
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            auto *item = tree->topLevelItem(i);
            if (!parts->at(i).children.empty()) {
                rebuildParts(side, item);
                item->setExpanded(true);
            }
        }
    }
    if (!parent)
        refreshParts(side);
}

void ViewerWindow::refreshParts(int side)
{
    auto &pane = panes_[side];
    const auto &doc = documents_[side];
    pane.tree->setVisible(!pane.collapsed);
    caption(pane.collapse, pane.collapsed ? tr("Expand parts") : tr("Collapse parts"));
    pane.collapse->setIcon(ui::icon(pane.collapsed ? ui::Icon::Right : ui::Icon::Left, colors_));
    if (!pane.tree->topLevelItemCount())
        return;
    const auto part = ui::icon(ui::Icon::Part, colors_);
    const auto visible = ui::icon(ui::Icon::Eye, colors_);
    const auto hidden = ui::icon(ui::Icon::Hidden, colors_);
    const QSignalBlocker blocker(pane.tree);
    const auto refresh = [&](auto &&self, QTreeWidgetItem &item) -> std::pair<bool, bool> {
        bool any = false, all = true;
        if (item.childCount()) {
            for (int i = 0; i < item.childCount(); ++i) {
                const auto [shown, included] = self(self, *item.child(i));
                any |= shown;
                all &= included;
            }
        } else {
            const auto [first, end] = range(item);
            for (auto i = first; i < end; ++i) {
                const auto shown = visibleInstance(doc.visibility.get(), i);
                any |= shown;
                all &= shown;
            }
        }
        if (const auto index = item.data(0, unnamedRole); index.isValid())
            item.setText(0, tr("Part %1").arg(index.toUInt()));
        item.setIcon(0, part);
        item.setForeground(0, any ? colors_.text : colors_.secondary);
        item.setToolTip(0, item.text(0));
        item.setIcon(visibilityColumn, all ? visible : hidden);
        item.setToolTip(visibilityColumn, all ? tr("Hide part") : tr("Show part"));
        return {any, all};
    };
    for (int i = 0; i < pane.tree->topLevelItemCount(); ++i)
        refresh(refresh, *pane.tree->topLevelItem(i));
}

void ViewerWindow::togglePartVisibility(int side, const QTreeWidgetItem &item)
{
    view_->activate(side);
    auto &doc = documents_[side];
    if (!doc.scene)
        return;
    auto mask = doc.visibility ? std::make_shared<InstanceMask>(*doc.visibility)
                               : std::make_shared<InstanceMask>(doc.scene->instances.size(), 1);
    const auto [first, end] = range(item);
    const auto begin = mask->begin() + first;
    const auto last = mask->begin() + end;
    const bool show = std::find(begin, last, 0) != last;
    std::fill(begin, last, show ? 1 : 0);
    doc.visibility = std::move(mask);
    const auto &state = doc.measure;
    const auto hidden = [&](const MeasureFeature &feature) {
        if (feature.kind == FeatureKind::Plane && feature.sources.empty())
            return true;
        return std::ranges::any_of(feature.sources, [&](const auto &source) {
            return !visibleInstance(doc.visibility.get(), source.instance);
        });
    };
    const bool clearResult = std::ranges::any_of(state.completed, [&](const auto &feature) { return feature && hidden(*feature); });
    if (clearResult || (state.first && hidden(*state.first)) || std::ranges::any_of(state.circlePoints, hidden))
        resetMeasurement(side, clearResult);
    else
        invalidatePick(side);
    resetFaceTargets(side);
    view_->setVisibility(side, doc.visibility);
    if (doc.basePlane) {
        doc.cutRange = planeRange(*doc.scene, *doc.basePlane, doc.visibility.get()).value_or(std::pair{0.0f, 0.0f});
        updateCut(side);
    }
    invalidateStats(side);
    updateRenderResolution();
    refreshParts(side);
    refreshUi();
    refreshDimensions();
}

}
