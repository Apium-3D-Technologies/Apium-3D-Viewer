#include "window.hpp"
#include "overlays.hpp"

#include <QApplication>
#include <QActionGroup>
#include <QBoxLayout>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFont>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGridLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionComboBox>
#include <QToolButton>
#include <QTreeWidget>
#include <QVariantAnimation>
#include <algorithm>
#include <cmath>

namespace apium {
namespace {
constexpr int margin = 10;
constexpr int explorerWidth = 207;
constexpr QSize toolbarIconSize(25, 25);
constexpr int firstRole = Qt::UserRole;
constexpr int endRole = Qt::UserRole + 1;
constexpr int unnamedRole = Qt::UserRole + 2;
const std::array units{QString{}, QStringLiteral("µm"), QStringLiteral("mm"), QStringLiteral("cm"),
                       QStringLiteral("m"), QStringLiteral("in"), QStringLiteral("ft")};

class OverlayComboBox final : public QComboBox {
public:
    void showPopup() override
    {
        if (!count())
            return;
        QMenu options(this);
        ui::prepareDropdown(options);
        options.setMinimumWidth(width());
        QActionGroup group(&options);
        group.setExclusive(true);
        for (int i = 0; i < count(); ++i) {
            auto *action = options.addAction(itemText(i));
            group.addAction(action);
            action->setData(i);
            action->setCheckable(true);
            if (i == currentIndex()) {
                action->setChecked(true);
                options.setActiveAction(action);
            }
        }
        const auto *selected = options.exec(mapToGlobal(QPoint(0, height() + 4)));
        hidePopup();
        if (selected) {
            const int index = selected->data().toInt();
            setCurrentIndex(index);
            emit activated(index);
            emit textActivated(itemText(index));
        }
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QComboBox::paintEvent(event);
        QStyleOptionComboBox option;
        initStyleOption(&option);
        const auto button = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
        const QPointF center = button.center();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(option.palette.color(QPalette::ButtonText), 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(QPolygonF{center + QPointF(-3.5, -1.5), center + QPointF(0, 2),
                                       center + QPointF(3.5, -1.5)});
    }
};

class SettingsSwitch final : public QCheckBox {
public:
    SettingsSwitch()
    {
        setFixedSize(46, 28);
        setCursor(Qt::PointingHandCursor);
        slide_.setDuration(140);
        slide_.setEasingCurve(QEasingCurve::OutCubic);
        connect(&slide_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
            position_ = value.toReal();
            update();
        });
        connect(this, &QCheckBox::toggled, this, [this](bool on) {
            slide_.stop();
            const qreal target = on ? 1 : 0;
            if (isVisible()) {
                slide_.setStartValue(position_);
                slide_.setEndValue(target);
                slide_.start();
            } else {
                position_ = target;
            }
        });
    }

protected:
    bool hitButton(const QPoint &position) const override { return rect().contains(position); }

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto border = palette().color(QPalette::Mid);
        const auto focus = palette().color(QPalette::WindowText);
        const QRectF track = QRectF(rect()).adjusted(2, 2, -2, -2);
        painter.setPen(hasFocus() ? focus : isChecked() ? ui::accent : border);
        painter.setBrush(isChecked() ? ui::accent : border);
        painter.drawRoundedRect(track, track.height() / 2, track.height() / 2);
        const qreal diameter = track.height() - 6;
        const qreal offset = 3 + position_ * (track.width() - diameter - 6);
        painter.setPen(Qt::NoPen);
        painter.setBrush(ui::switchThumb);
        painter.drawEllipse(QRectF(track.x() + offset, track.y() + 3, diameter, diameter));
    }

private:
    QVariantAnimation slide_;
    qreal position_ = 0;
};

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
        setCursor(Qt::CrossCursor);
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
    constexpr std::array names{"settingsTool", "sectionTool", "compareTool", "statsTool", "measureTool", "alignTool", "exportTool"};
    for (std::size_t i = 0; i < tools_.size(); ++i) {
        tools_[i] = button(toolbar_, names[i], i < names.size() - 1);
        tools_[i]->setIconSize(toolbarIconSize);
        tools_[i]->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        toolsLayout->addWidget(tools_[i]);
    }
    connect(tools_[0], &QToolButton::clicked, this, [this] { setSettingsOpen(!settingsOpen_); });
    connect(tools_[1], &QToolButton::clicked, this, [this] { setPanel(Panel::Section); });
    connect(tools_[2], &QToolButton::clicked, this, &ViewerWindow::setSplit);
    connect(tools_[3], &QToolButton::clicked, this, [this] { setPanel(Panel::Stats); });
    connect(tools_[4], &QToolButton::clicked, this, [this] { setPanel(Panel::Measure); });
    connect(tools_[5], &QToolButton::clicked, this, [this] {
        const auto next = pick_ == Pick::Align ? Pick::None : Pick::Align;
        if (panel_ != Panel::None)
            setPanel(Panel::None);
        setPick(next);
    });

    connect(tools_[6], &QToolButton::clicked, this, [this] { requestModelAction({}); });
    slicers_ = installedSlicers();
    std::ranges::stable_sort(slicers_, [](const auto &first, const auto &second) {
        return first.name.compare(second.name, Qt::CaseInsensitive) < 0;
    });
    if (settings_.contains(QStringLiteral("shownSlicers"))) {
        shownSlicers_ = settings_.value(QStringLiteral("shownSlicers")).toStringList();
    } else if (settings_.contains(QStringLiteral("hiddenSlicers"))) {
        const auto hidden = settings_.value(QStringLiteral("hiddenSlicers")).toStringList();
        for (const auto &app : slicers_)
            if (!hidden.contains(app.id))
                shownSlicers_.append(app.id);
        settings_.setValue(QStringLiteral("shownSlicers"), shownSlicers_);
    } else if (!slicers_.empty()) {
        shownSlicers_.append(slicers_.front().id);
    }
    for (std::size_t i = 0; i < slicers_.size(); ++i) {
        const auto &app = slicers_[i];
        auto *tool = button(toolbar_, "slicerTool");
        tool->setObjectName(QStringLiteral("slicerTool") + app.id);
        tool->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        tool->setIconSize(toolbarIconSize);
        tool->setIcon(toolbarLogo(app.icon));
        toolsLayout->addWidget(tool);
        slicerTools_.push_back(tool);
        connect(tool, &QToolButton::clicked, this, [this, i] { requestModelAction({i}); });
    }
    slicerOverflow_ = button(toolbar_, "slicerOverflow");
    slicerOverflow_->setIconSize(toolbarIconSize);
    toolsLayout->addWidget(slicerOverflow_);
    slicerOverflow_->hide();
    connect(slicerOverflow_, &QToolButton::clicked, this, [this] {
        QMenu menu(stage_);
        menu.setObjectName(QStringLiteral("slicerOverflowMenu"));
        ui::prepareDropdown(menu);
        for (std::size_t i = 0; i < slicerTools_.size(); ++i) {
            const auto *tool = slicerTools_[i];
            if (tool->isHidden() && shownSlicers_.contains(slicers_[i].id)) {
                auto *action = menu.addAction(tool->icon(), tool->text());
                action->setEnabled(tool->isEnabled());
                action->setData(int(i));
            }
        }
        menu.ensurePolished();
        const auto anchor = slicerOverflow_->mapToGlobal(QPoint(slicerOverflow_->width(), slicerOverflow_->height() + 8));
        if (const auto *selected = menu.exec(anchor - QPoint(menu.sizeHint().width(), 0)))
            requestModelAction({std::size_t(selected->data().toInt())});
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
        if (pick_ == Pick::Section) {
            const int side = view_->activeSide();
            const auto &scene = documents_[side].scene;
            if (!scene)
                return;
            documents_[side].flipped = false;
            setPick(Pick::None);
            setCutPlane(side, {scene->bounds.center(), direction.normalized()});
            return;
        }
        view_->orient(0, direction, true);
        if (split_)
            view_->orient(1, direction, true);
    };

    const auto makeInspector = [&](const char *name) {
        auto *scroll = new QScrollArea(stage_);
        scroll->setObjectName(QString::fromLatin1(name));
        surface(scroll);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->viewport()->setAutoFillBackground(false);
        return scroll;
    };
    inspector_ = makeInspector("inspector");
    settingsBackdrop_ = new QWidget(stage_);
    settingsBackdrop_->setObjectName(QStringLiteral("settingsBackdrop"));
    settingsBackdrop_->setAttribute(Qt::WA_StyledBackground);
    settingsBackdrop_->setAttribute(Qt::WA_TransparentForMouseEvents);
    settingsBackdrop_->hide();
    settingsOverlay_ = makeInspector("settingsOverlay");
    auto *settingsShadow = new QGraphicsDropShadowEffect(settingsOverlay_);
    settingsShadow->setBlurRadius(36);
    settingsShadow->setOffset(0, 10);
    settingsShadow->setColor(QColor(0, 0, 0, 135));
    settingsOverlay_->setGraphicsEffect(settingsShadow);
    settingsOverlay_->hide();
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

    auto *settingsPage = page(settingsOverlay_, "settingsPanel", settingsTitle_);
    settingsPage->setContentsMargins(20, 16, 20, 16);
    settingsPage->setSpacing(10);
    settingsOverlay_->setWidget(settingsPage->parentWidget());
    settingsPage->parentWidget()->setAutoFillBackground(false);
    settingsTitle_->setObjectName(QStringLiteral("settingsTitle"));
    settingsPage->removeWidget(settingsTitle_);
    auto *settingsHeader = new QHBoxLayout;
    settingsHeader->addWidget(settingsTitle_, 1);
    settingsClose_ = button(nullptr, "settingsClose");
    settingsClose_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    settingsClose_->setFixedSize(32, 32);
    settingsHeader->addWidget(settingsClose_, 0, Qt::AlignVCenter);
    settingsPage->addLayout(settingsHeader);
    connect(settingsClose_, &QToolButton::clicked, this, [this] { setSettingsOpen(false); });
    settingsCardsLayout_ = new QGridLayout;
    settingsCardsLayout_->setSpacing(12);
    settingsPage->addLayout(settingsCardsLayout_);
    std::array<QGridLayout *, 4> forms{};
    constexpr std::array cardNames{"settingsAppearance", "settingsSpaceMouse", "settingsModels", "settingsSlicers"};
    for (std::size_t i = 0; i < forms.size(); ++i) {
        auto *card = new QFrame(settingsPage->parentWidget());
        card->setObjectName(QString::fromLatin1(cardNames[i]));
        card->setProperty("settingsCard", true);
        auto *form = new QGridLayout(card);
        form->setContentsMargins(16, 12, 16, 12);
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(8);
        form->setColumnStretch(0, 1);
        auto *title = new QLabel;
        title->setProperty("heading", true);
        form->addWidget(title, 0, 0, 1, 2);
        settingsCards_[i] = card;
        settingsCardTitles_[i] = title;
        forms[i] = form;
    }
    forms[0]->setColumnMinimumWidth(1, 152);
    modelSettingsLayout_ = new QHBoxLayout;
    modelSettingsLayout_->setSpacing(12);
    forms[2]->addLayout(modelSettingsLayout_, 1, 0, 1, 2);
    theme_ = new OverlayComboBox;
    locale_ = new OverlayComboBox;
    locale_->setObjectName(QStringLiteral("languageSetting"));
    locale_->setIconSize(QSize(16, 16));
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
    const auto speedPercent = [this](const QString &key, const QString &oldKey, float baseline) {
        const auto oldValue = settings_.value(oldKey);
        const int initial = oldValue.isValid() ? qRound(oldValue.toInt() / baseline) : 100;
        return settings_.value(key, initial).toInt();
    };
    spaceMouseRotation_ = new QSlider(Qt::Horizontal);
    spaceMouseRotation_->setObjectName(QStringLiteral("spaceMouseRotationSetting"));
    spaceMouseRotation_->setRange(0, 200);
    spaceMouseRotation_->setValue(speedPercent(QStringLiteral("spaceMouseRotationPercent"),
        QStringLiteral("spaceMouseRotation"), spaceMouseRotationAt100Percent));
    spaceMouseZoom_ = new QSlider(Qt::Horizontal);
    spaceMouseZoom_->setObjectName(QStringLiteral("spaceMouseZoomSetting"));
    spaceMouseZoom_->setRange(0, 200);
    spaceMouseZoom_->setValue(speedPercent(QStringLiteral("spaceMouseZoomPercent"),
        QStringLiteral("spaceMouseZoom"), spaceMouseZoomAt100Percent));
    surfaceColorSetting_ = button(nullptr, "defaultSurfaceColorSetting");
    surface(surfaceColorSetting_);
    surfaceColorSetting_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    surfaceColorSetting_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    surfaceColorSetting_->setIcon(colorSwatch(defaultSurfaceColor_));
    surfaceColorSetting_->setText(defaultSurfaceColor_.name().toUpper());
    connect(surfaceColorSetting_, &QToolButton::clicked, this, &ViewerWindow::chooseSurfaceColor);
    const std::array<QWidget *, 11> settingControls{
        locale_, theme_, defaultDisplayControl_, surfaceColorSetting_, assumedUnit_, resolutionControl_, decimals_, linked_,
        spaceMouseRotation_, spaceMouseZoom_, legacySpaceMouse_};
    constexpr std::array cardFor{0, 0, 0, 0, 2, 0, 2, 2, 1, 1, 1};
    std::array<int, 2> nextRow{1, 1};
    constexpr int settingRowHeight = 32;
    for (std::size_t i = 0; i < settingControls.size(); ++i) {
        auto *control = settingControls[i];
        auto *combo = qobject_cast<QComboBox *>(control);
        if (combo) {
            combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
            combo->setMinimumHeight(settingRowHeight);
        }
        auto *label = settingLabels_[i] = new QLabel;
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        label->setWordWrap(true);
        label->setBuddy(control);
        if (cardFor[i] == 2) {
            auto *field = new QFrame;
            field->setProperty("modelSetting", true);
            auto *fieldLayout = new QGridLayout(field);
            fieldLayout->setContentsMargins(10, 8, 10, 8);
            fieldLayout->setVerticalSpacing(6);
            fieldLayout->setRowStretch(0, 1);
            fieldLayout->setRowMinimumHeight(1, settingRowHeight);
            fieldLayout->addWidget(label, 0, 0, Qt::AlignTop);
            fieldLayout->addWidget(control, 1, 0, combo ? Qt::Alignment{} : Qt::AlignLeading | Qt::AlignVCenter);
            modelSettingsLayout_->addWidget(field, 1);
            continue;
        }
        const int card = cardFor[i];
        auto *form = forms[card];
        const int row = nextRow[card]++;
        form->setRowMinimumHeight(row, settingRowHeight);
        form->addWidget(label, row, 0);
        if (auto *slider = qobject_cast<QSlider *>(control)) {
            auto *value = new QLabel;
            value->setProperty("secondary", true);
            value->setAlignment(Qt::AlignTrailing | Qt::AlignVCenter);
            form->addWidget(value, row, 1);
            const int sliderRow = nextRow[card]++;
            form->setRowMinimumHeight(sliderRow, settingRowHeight);
            form->addWidget(slider, sliderRow, 0, 1, 2, Qt::AlignTop);
            slider->setSingleStep(5);
            slider->setPageStep(25);
            spaceMouseValues_[slider == spaceMouseRotation_ ? 0 : 1] = value;
        } else {
            form->addWidget(control, row, 1, card == 1 ? Qt::AlignTrailing : Qt::Alignment{});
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
    resolutionControl_->addItems({QString(), QString(), QString()});
    for (int places = 0; places <= maxDecimalPlaces; ++places)
        decimals_->addItem(QString::number(places));
    for (const auto &unit : units)
        assumedUnit_->addItem(unit.isEmpty() ? QStringLiteral("—") : unit, unit);
    auto *slicerList = new QFrame;
    slicerList->setObjectName(QStringLiteral("slicerSettingsList"));
    slicerSettingsLayout_ = new QGridLayout(slicerList);
    slicerSettingsLayout_->setContentsMargins(0, 0, 0, 0);
    slicerSettingsLayout_->setHorizontalSpacing(16);
    slicerSettingsLayout_->setVerticalSpacing(4);
    forms[3]->addWidget(slicerList, 1, 0, 1, 2);
    if (slicers_.empty()) {
        noInstalledSlicers_ = new QLabel;
        noInstalledSlicers_->setProperty("secondary", true);
        noInstalledSlicers_->setWordWrap(true);
        slicerSettingsLayout_->addWidget(noInstalledSlicers_, 0, 0);
    }
    for (std::size_t i = 0; i < slicers_.size(); ++i) {
        const auto &app = slicers_[i];
        auto *row = new QWidget;
        row->setAttribute(Qt::WA_StyledBackground);
        row->setProperty("slicerRow", true);
        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(8, 4, 8, 4);
        rowLayout->setSpacing(10);
        auto *logo = new QLabel;
        logo->setProperty("slicerLogo", true);
        logo->setFixedSize(30, 30);
        logo->setAlignment(Qt::AlignCenter);
        auto *name = new QLabel(app.name);
        name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        name->setWordWrap(true);
        auto *option = new SettingsSwitch;
        option->setObjectName(QStringLiteral("slicerSetting") + app.id);
        option->setAccessibleName(app.name);
        option->setChecked(shownSlicers_.contains(app.id));
        name->setBuddy(option);
        rowLayout->addWidget(logo);
        rowLayout->addWidget(name, 1);
        rowLayout->addWidget(option);
        slicerSettingsLayout_->addWidget(row, int(i), 0);
        slicerLogos_.push_back(logo);
        connect(option, &QCheckBox::toggled, this, [this, i](bool shown) {
            const auto &id = slicers_[i].id;
            if (shown) {
                shownSlicers_.append(id);
            } else {
                shownSlicers_.removeAll(id);
                if (pendingModelAction_ && pendingModelAction_->slicer == i)
                    pendingModelAction_.reset();
            }
            settings_.setValue(QStringLiteral("shownSlicers"), shownSlicers_);
            refreshUi();
        });
    }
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
            resolution_ = Resolution(at);
            settings_.setValue(QStringLiteral("resolution"), at);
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
        settings_.setValue(QStringLiteral("spaceMouseRotationPercent"), value);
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

    auto *sectionPage = page(inspector_, "sectionPanel", panelTitles_[0]);
    pages_[0] = sectionPage->parentWidget();
    auto *axisRow = new QHBoxLayout;
    axisRow->setSpacing(4);
    const auto axes = std::array{"YZ", "XZ", "XY"};
    for (int i = 2; i >= 0; --i) {
        cutAxes_[i] = button(nullptr, axes[i], true);
        cutAxes_[i]->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        caption(cutAxes_[i], QString::fromLatin1(axes[i]));
        axisRow->addWidget(cutAxes_[i]);
        connect(cutAxes_[i], &QToolButton::clicked, this, [this, i] { axisCut(i); });
    }
    sectionPage->addLayout(axisRow);
    auto *offsetRow = new QHBoxLayout;
    offsetLabel_ = new QLabel;
    offset_ = new QSlider(Qt::Horizontal);
    offset_->setObjectName(QStringLiteral("sectionOffset"));
    offset_->setRange(0, 1000);
    offset_->setSingleStep(5);
    offsetLabel_->setBuddy(offset_);
    offsetRow->addWidget(offsetLabel_);
    offsetRow->addWidget(offset_, 1);
    sectionPage->addLayout(offsetRow);
    connect(offset_, &QSlider::valueChanged, this, [this](int value) {
        if (!syncingUi_) {
            const auto side = view_->activeSide();
            documents_[side].cutPosition = value / 1000.0f;
            updateCut(side);
        }
    });
    auto *sectionActions = new QHBoxLayout;
    select_ = button(nullptr, "selectSectionFace", true);
    invert_ = button(nullptr, "invertSection", true);
    clearSection_ = button(nullptr, "clearSection");
    clearSection_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    for (auto *control : {select_, invert_}) {
        control->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        control->setIconSize(QSize(24, 24));
        sectionActions->addWidget(control, 1);
    }
    sectionActions->addWidget(clearSection_);
    sectionPage->addLayout(sectionActions);
    sectionPage->addStretch();
    connect(select_, &QToolButton::clicked, this, [this](bool on) { setPick(on ? Pick::Section : Pick::None); });
    connect(invert_, &QToolButton::clicked, this, [this](bool on) {
        const auto side = view_->activeSide();
        documents_[side].flipped = on;
        updateCut(side);
    });
    connect(clearSection_, &QToolButton::clicked, this, [this] {
        clearCut(view_->activeSide());
        setPanel(Panel::None);
    });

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

    auto *measurePage = page(inspector_, "measurePanel", panelTitles_[1]);
    pages_[1] = measurePage->parentWidget();
    measureInfo_ = new QLabel;
    measureInfo_->setObjectName(QStringLiteral("measurementTarget"));
    measureInfo_->setWordWrap(true);
    measureValue_ = new QLabel;
    measureValue_->setObjectName(QStringLiteral("measurementValue"));
    measureValue_->setWordWrap(true);
    measureValue_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    measureValue_->setProperty("heading", true);
    measurePage->addWidget(measureInfo_);
    measurePage->addWidget(measureValue_);
    auto *measureActions = new QHBoxLayout;
    finishMeasure_ = button(nullptr, "finishMeasurement");
    clearMeasure_ = button(nullptr, "clearMeasurement");
    clearMeasure_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    measureActions->addWidget(finishMeasure_, 1);
    measureActions->addWidget(clearMeasure_);
    measurePage->addLayout(measureActions);
    connect(finishMeasure_, &QToolButton::clicked, this, [this] {
        if (measureOwner_ < 0)
            return;
        if (const auto result = measure(*documents_[measureOwner_].first)) {
            completeMeasurement(measureOwner_, *result);
        } else {
            setPick(Pick::None);
            setPick(Pick::Measure);
        }
    });
    connect(clearMeasure_, &QToolButton::clicked, this, [this] {
        const auto side = measureOwner_ >= 0 ? measureOwner_ : view_->activeSide();
        documents_[side].measurement.reset();
        documents_[side].measuredFeature.reset();
        setPick(Pick::None);
        setPick(Pick::Measure);
    });

    for (int side = 0; side < 2; ++side) {
        auto &pane = panes_[side];
        const auto id = QString(QChar('A' + side));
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
        pane.tree = new QTreeWidget(pane.parts);
        pane.tree->setObjectName(QStringLiteral("partTree") + id);
        pane.tree->setColumnCount(2);
        pane.tree->setHeaderHidden(true);
        pane.tree->setUniformRowHeights(true);
        pane.tree->setIconSize(QSize(16, 16));
        pane.tree->setFrameShape(QFrame::NoFrame);
        pane.tree->setIndentation(13);
        pane.tree->setMinimumSize(0, 0);
        pane.tree->header()->setStretchLastSection(false);
        pane.tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        pane.tree->header()->setSectionResizeMode(1, QHeaderView::Fixed);
        pane.tree->setColumnWidth(1, 29);
        pane.tree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        pane.tree->installEventFilter(this);
        connect(pane.tree, &QTreeWidget::itemExpanded, this, &ViewerWindow::layoutOverlays);
        connect(pane.tree, &QTreeWidget::itemCollapsed, this, &ViewerWindow::layoutOverlays);
        partsLayout->addWidget(pane.tree, 1);
        connect(pane.collapse, &QToolButton::clicked, this, [this, side] {
            auto &pane = panes_[side];
            pane.collapsed = !pane.collapsed;
            refreshParts(side);
            layoutOverlays();
        });
        connect(pane.tree, &QTreeWidget::itemSelectionChanged, this, [this, side] {
            const auto selected = panes_[side].tree->selectedItems();
            selectPart(side, selected.empty() ? nullptr : selected.front());
        });
        connect(pane.tree, &QTreeWidget::itemClicked, this, [this, side](QTreeWidgetItem *item, int column) {
            if (column == 1) {
                const auto [first, end] = range(*item);
                const auto mask = documents_[side].visibility.get();
                bool all = true;
                for (auto i = first; i < end; ++i)
                    all &= visibleInstance(mask, i);
                setPartVisible(side, *item, !all);
            }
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

void ViewerWindow::translateUi()
{
    if (!notice_)
        return;
    const auto names = std::array{tr("Settings"), tr("Section"), tr("Compare"), tr("Stats"),
                                  tr("Measure"), tr("Align view"), tr("Export")};
    for (std::size_t i = 0; i < tools_.size(); ++i)
        caption(tools_[i], names[i]);
    for (std::size_t i = 0; i < slicerTools_.size(); ++i) {
        auto *tool = slicerTools_[i];
        const auto &name = slicers_[i].name;
        const auto action = tr("Open in %1").arg(name);
        tool->setText(name);
        tool->setAccessibleName(action);
        tool->setToolTip(action);
    }
    caption(slicerOverflow_, tr("More slicers"));
    settingsTitle_->setText(names[0]);
    caption(settingsClose_, tr("Close settings"));
    const auto cards = std::array{tr("Appearance"), tr("SpaceMouse"), tr("Models"), tr("Slicers")};
    for (std::size_t i = 0; i < cards.size(); ++i)
        settingsCardTitles_[i]->setText(cards[i]);
    if (noInstalledSlicers_)
        noInstalledSlicers_->setText(tr("No installed slicers found."));
    const auto settings = std::array{tr("Language"), tr("Theme"), tr("Default Display"), tr("Default surface color"), tr("Default unit"),
                                     tr("Resolution"), tr("Decimal places"), tr("Link cameras"),
                                     tr("Rotation speed"), tr("Zoom speed"), tr("Legacy mode")};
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
        caption(displayModes_[i], displayNames[i]);
    }
    resolutionControl_->setItemText(0, tr("Adaptive"));
    resolutionControl_->setItemText(1, tr("Medium"));
    resolutionControl_->setItemText(2, tr("High"));
    for (int places = 0; places <= maxDecimalPlaces; ++places)
        decimals_->setItemText(places, QLocale().toString(places));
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
    offsetLabel_->setText(tr("Offset"));
    offset_->setAccessibleName(offsetLabel_->text());
    caption(select_, tr("Select"));
    caption(invert_, tr("Invert"));
    caption(clearSection_, tr("Close section"));
    caption(finishMeasure_, tr("Finish"));
    caption(clearMeasure_, tr("Clear measurement"));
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
        QLabel#settingsTitle { font-size: 15pt; font-weight: 600; padding: 3px 0; }
        QFrame[settingsCard="true"] { background: %6; border: 1px solid %2; border-radius: 11px; }
        QFrame[settingsCard="true"] QComboBox, QToolButton#defaultSurfaceColorSetting { background: %1; }
        QToolButton#defaultSurfaceColorSetting { border-radius: 7px; padding: 3px 8px; }
        QToolButton#defaultSurfaceColorSetting:hover, QToolButton#defaultSurfaceColorSetting:focus { border-color: %4; }
        QFrame[modelSetting="true"] { background: %1; border: 1px solid %2; border-radius: 8px; }
        QFrame[modelSetting="true"] QComboBox { background: %6; }
        QToolButton#settingsClose { padding: 4px; }
        QToolButton#settingsClose:hover { border-color: %2; }
        QWidget[slicerRow="true"] { border-radius: 6px; }
        QWidget[slicerRow="true"]:hover { background: %1; }
        QWidget[dropdown="true"] { color: %3; background: %1; border: 1px solid %2; border-radius: 9px; padding: 4px; }
        QLabel { border: none; background: transparent; color: %3; }
        QLabel[heading="true"] { font-weight: 600; }
        QFrame[settingsCard="true"] QLabel[heading="true"] {
            font-size: 14px; padding-bottom: 6px; border-bottom: 1px solid %2;
        }
        QLabel[secondary="true"] { color: %4; }
        QLabel[slicerLogo="true"] { background: %1; border: 1px solid %2; border-radius: 7px; }
        QLabel[statsHeading="true"] { color: %8; font-weight: 600; padding: 6px 0 4px;
                                      border-bottom: 1px solid %2; }
        QLabel#notice { padding: 5px 10px; }
        QLabel#overlayTooltip { background: %1; border: 1px solid %2; border-radius: 7px; padding: 4px 8px; }
        QToolButton { color: %3; background: transparent; border: 1px solid transparent;
                      border-radius: 6px; padding: 3px 6px; }
        QToolButton:hover { background: %6; }
        QToolButton:checked, QTreeView::item:selected { background: %5; color: %3; }
        QToolButton[modelSelection="true"]:enabled { background: %5; }
        QToolButton[modelSelection="true"]:hover:enabled { border-color: %7; }
        QWidget#toolbar QToolButton:checked, QWidget#displayTools QToolButton:checked { background: transparent; }
        QToolButton:focus { border-color: %2; }
        QTreeWidget:focus { border: 1px solid %7; }
        QToolButton:disabled { color: %4; }
        QWidget#displayTools QToolButton { padding: 2px; }
        QComboBox { color: %3; border: 1px solid %2; border-radius: 7px; padding: 5px 25px 5px 8px; background: %6; }
        QComboBox:hover, QComboBox:focus { border-color: %4; }
        QComboBox::drop-down { subcontrol-origin: border; subcontrol-position: center right; width: 23px; border: none; }
        QComboBox::down-arrow { image: none; }
        QMenu[dropdown="true"]::item { border-radius: 5px; padding: 6px 24px 6px 10px; }
        QMenu[dropdown="true"]::item:selected { background: %5; color: %3; }
        QTreeView { color: %3; border: 1px solid transparent; background: transparent; }
        QTreeView::item { min-height: 23px; }
        QTreeView::item:hover { background: %6; }
        QSlider::groove:horizontal { height: 4px; border-radius: 2px; background: %2; }
        QSlider::sub-page:horizontal { background: %8; border-radius: 2px; }
        QSlider::handle:horizontal { width: 12px; margin: -4px 0; background: %8; border: none; border-radius: 6px; }
        QSlider::handle:horizontal:disabled { background: %2; }
        QScrollBar:vertical { width: 7px; background: transparent; margin: 3px 1px; }
        QScrollBar::handle:vertical { background: %2; min-height: 18px; border-radius: 2px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
    )").arg(colors_.panel.name(), colors_.border.name(), colors_.text.name(), colors_.secondary.name(),
           colors_.selection.name(), colors_.scene.name(), colors_.active.name(), ui::accent.name()));
    constexpr std::array shapes{ui::Icon::Settings, ui::Icon::Section, ui::Icon::Compare, ui::Icon::Stats,
                                ui::Icon::Measure, ui::Icon::Align, ui::Icon::Export};
    for (std::size_t i = 0; i < tools_.size(); ++i)
        tools_[i]->setIcon(ui::icon(shapes[i], colors_, toolbarIconSize.width(), tools_[i]->isCheckable()));
    const auto globe = ui::icon(ui::Icon::Globe, colors_, locale_->iconSize().width());
    for (int i = 0; i < locale_->count(); ++i)
        locale_->setItemIcon(i, globe);
    slicerOverflow_->setIcon(ui::icon(ui::Icon::More, colors_));
    constexpr std::array displayShapes{ui::Icon::SolidModel, ui::Icon::MeshModel, ui::Icon::XrayModel};
    for (std::size_t i = 0; i < displayModes_.size(); ++i)
        displayModes_[i]->setIcon(ui::icon(displayShapes[i], colors_, displayModes_[i]->iconSize().width(), true));
    unit_->setIcon(ui::icon(ui::Icon::ChevronDown, colors_));
    select_->setIcon(ui::icon(ui::Icon::Select, colors_));
    invert_->setIcon(ui::icon(ui::Icon::Invert, colors_));
    const auto clear = ui::icon(ui::Icon::Clear, colors_);
    clearSection_->setIcon(clear);
    clearMeasure_->setIcon(clear);
    finishMeasure_->setIcon(ui::icon(ui::Icon::Check, colors_));
    settingsClose_->setIcon(clear);
    const auto copy = ui::icon(ui::Icon::Copy, colors_);
    for (auto &stats : statsUi_)
        for (auto &row : stats.rows)
            row.copy->setIcon(copy);
    const auto open = ui::icon(ui::Icon::Open, colors_);
    for (std::size_t i = 0; i < slicerTools_.size(); ++i) {
        auto *tool = slicerTools_[i];
        if (slicers_[i].icon.isNull() || tool->icon().isNull())
            tool->setIcon(open);
        auto *logo = slicerLogos_[i];
        logo->setPixmap(tool->icon().pixmap(QSize(20, 20), logo->devicePixelRatioF()));
    }
    const auto dropIcon = ui::icon(ui::Icon::Open, colors_, 66);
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
    bool overflowEnabled = false;
    int remainingSlots = visibleSlicers;
    int slicerWidth = 0;
    for (std::size_t i = 0; i < slicerTools_.size(); ++i) {
        auto *tool = slicerTools_[i];
        const bool selected = shownSlicers_.contains(slicers_[i].id);
        const bool visible = selected && remainingSlots > 0;
        tool->setVisible(visible);
        if (visible) {
            --remainingSlots;
            slicerWidth += expandedWidth(tool);
        }
        overflowEnabled |= selected && !visible && tool->isEnabled();
    }
    slicerOverflow_->setEnabled(overflowEnabled);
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
        tool->setFixedSize(compact_ ? compactWidth : expandedWidth(tool), compact_ ? 36 : 52);
    };
    for (auto *tool : tools_)
        sizeTool(tool);
    for (auto *tool : slicerTools_)
        sizeTool(tool);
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
    const int paneCount = split_ ? 2 : 1;
    std::array<int, 2> paneTop{};
    std::array<QRect, 2> emptyCards;
    for (int side = 0; side < paneCount; ++side) {
        const auto &pane = panes_[side];
        const auto rect = view_->paneRect(side);
        auto &top = paneTop[side];
        top = std::max(rect.top() + margin, panelTop);
        if (!pane.selectModel->isHidden()) {
            const auto size = pane.selectModel->sizeHint().expandedTo(QSize(76, 30));
            pane.selectModel->setGeometry(rect.x() + (rect.width() - size.width()) / 2,
                                          top, size.width(), size.height());
            top += size.height() + margin;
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
            const int iconSize = qRound(40 * scale);
            pane.open->setIconSize(QSize(iconSize, iconSize));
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

        const int bottom = rect.y() + rect.height() - margin;
        const int preferredWidth = std::max(pane.placeholder->sizeHint().width(), canOpen ? qRound(300 * scale) : 0);
        const int width = std::clamp(preferredWidth, 1, rect.width() - 2 * margin);
        const int preferredHeight = std::max(layout->totalHeightForWidth(width), canOpen ? qRound(124 * scale) : 1);
        const int height = std::min(preferredHeight, std::max(1, bottom - top));
        emptyCards[side] = QRect(rect.x() + (rect.width() - width) / 2,
            std::clamp(rect.y() + (rect.height() - height) / 2, top, std::max(top, bottom - height)),
            width, height);
    }
    const auto paneWidth = [&](int side) {
        const int available = view_->paneRect(side).width() - 2 * margin;
        return panes_[side].parts->isHidden() ? available : available - explorerWidth - margin;
    };
    std::array<QRect, 4> obstacles{emptyCards[0], emptyCards[1]};
    for (int side = 0; side < paneCount; ++side)
        if (!panes_[side].selectModel->isHidden())
            obstacles[side + 2] = panes_[side].selectModel->geometry();
    std::ranges::sort(obstacles, {}, &QRect::top);
    const auto placeInspector = [&](QScrollArea *scroll, const QRect &bounds, int maxWidth, int top) {
        const auto *page = scroll->widget();
        page->layout()->activate();
        const int frame = 2 * scroll->frameWidth();
        const int naturalWidth = std::min(page->sizeHint().width() + frame, maxWidth);
        const int preferredHeight = std::max(page->minimumSizeHint().height(),
            page->layout()->hasHeightForWidth() ? page->layout()->totalHeightForWidth(naturalWidth - frame)
                                                : page->sizeHint().height()) + frame;
        const auto position = [&](int width) {
            const int left = bounds.right() + 1 - width - margin;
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
            geometry = position(std::min(naturalWidth + scrollBar, maxWidth));
        }
        scroll->setVerticalScrollBarPolicy(needsScroll ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
        geometry.setHeight(std::max(1, geometry.height()));
        scroll->setGeometry(geometry);
    };
    if (panel_ == Panel::Stats) {
        for (int side = 0; side < paneCount; ++side)
            placeInspector(statsUi_[side].inspector, view_->paneRect(side), paneWidth(side), paneTop[side]);
    } else if (panel_ == Panel::Section || panel_ == Panel::Measure) {
        const int side = panel_ == Panel::Measure && measureOwner_ >= 0 ? measureOwner_ : view_->activeSide();
        placeInspector(inspector_, view_->paneRect(side), paneWidth(side), paneTop[side]);
    }
    if (settingsOpen_) {
        settingsBackdrop_->setGeometry(stage_->rect());
        auto *page = settingsOverlay_->widget();
        const int frame = 2 * settingsOverlay_->frameWidth();
        const int inset = std::clamp(size.height() / 15, 16, 40);
        const int maxHeight = size.height() - 2 * inset;
        const int width = std::min(std::clamp(size.width() * 4 / 5, 600, 1120), size.width() - 4 * margin);
        const int columns = width >= 720 ? 2 : 1;
        if (settingsColumns_ != columns) {
            for (auto *card : settingsCards_)
                settingsCardsLayout_->removeWidget(card);
            for (int i = 0; i < int(settingsCards_.size()); ++i) {
                if (columns == 2 && i >= 2)
                    settingsCardsLayout_->addWidget(settingsCards_[i], i - 1, 0, 1, columns);
                else
                    settingsCardsLayout_->addWidget(settingsCards_[i], i / columns, i % columns);
            }
            settingsCardsLayout_->setColumnStretch(0, 1);
            settingsCardsLayout_->setColumnStretch(1, columns == 2 ? 1 : 0);
            modelSettingsLayout_->setDirection(columns == 2 ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
            const int slicerColumns = slicers_.size() > 1 ? columns : 1;
            for (int i = 0; i < int(slicers_.size()); ++i) {
                auto *item = slicerSettingsLayout_->takeAt(0);
                slicerSettingsLayout_->addItem(item, i / slicerColumns, i % slicerColumns);
            }
            slicerSettingsLayout_->setColumnStretch(0, 1);
            slicerSettingsLayout_->setColumnStretch(1, slicerColumns == 2 ? 1 : 0);
            settingsCards_[2]->updateGeometry();
            settingsCards_[3]->updateGeometry();
            settingsColumns_ = columns;
        }
        page->layout()->activate();
        const int contentHeight = page->layout()->hasHeightForWidth()
            ? page->layout()->totalHeightForWidth(width - frame) : page->sizeHint().height();
        const int preferredHeight = std::max(page->minimumSizeHint().height(), contentHeight) + frame;
        settingsOverlay_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        const int height = std::min(preferredHeight, maxHeight);
        settingsOverlay_->setGeometry((size.width() - width) / 2, (size.height() - height) / 2, width, height);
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
        const int bottom = rect.bottom() - margin + 1;
        const int right = rect.right() - margin + 1;

        int usableRight = right;
        const auto *overlay = panel_ == Panel::Stats ? statsUi_[side].inspector : inspector_;
        if (panel_ != Panel::None && overlay->geometry().intersects(rect))
            usableRight = std::min(usableRight, overlay->x() - margin);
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
        int partsHeight = std::clamp(partsBottom - top, 32, 258);
        int rows = 0;
        for (auto *item = pane.tree->topLevelItem(0); item && rows < 10; item = pane.tree->itemBelow(item))
            ++rows;
        partsHeight = pane.collapsed ? 32 : std::min(partsHeight, 34 + rows * 24);
        pane.parts->setGeometry(left, top, explorerWidth, partsHeight);
        pane.parts->raise();
        pane.selectModel->raise();
    }
    notice_->raise();
    inspector_->raise();
    for (auto &stats : statsUi_)
        stats.inspector->raise();
    toolbar_->raise();
    displayTools_->raise();
    unit_->raise();
    cube_->raise();
    settingsBackdrop_->raise();
    settingsOverlay_->raise();
}

void ViewerWindow::refreshUi()
{
    if (!notice_)
        return;
    const int side = view_->activeSide();
    const auto &doc = documents_[side];
    const int measureSide = measureOwner_ >= 0 ? measureOwner_ : side;
    const auto &measurementDoc = documents_[measureSide];
    syncingUi_ = true;
    const std::array checked{settingsOpen_, panel_ == Panel::Section, split_, panel_ == Panel::Stats,
                             panel_ == Panel::Measure, pick_ == Pick::Align, false};
    for (std::size_t i = 0; i < tools_.size(); ++i)
        tools_[i]->setChecked(checked[i]);
    tools_[5]->setEnabled(doc.scene || (split_ && documents_[1-side].scene));
    tools_[6]->setEnabled(canUseModel(0, {}) || (split_ && canUseModel(1, {})));
    for (std::size_t i = 0; i < slicerTools_.size(); ++i)
        slicerTools_[i]->setEnabled(canUseModel(0, {i}) || (split_ && canUseModel(1, {i})));
    divider_->setVisible(split_);
    theme_->setCurrentIndex(int(themeMode_));
    locale_->setCurrentIndex(std::max(0, locale_->findData(language_)));
    defaultDisplayControl_->setCurrentIndex(int(defaultDisplay_));
    for (std::size_t i = 0; i < displayModes_.size(); ++i)
        displayModes_[i]->setChecked(i == std::size_t(view_->display()));
    assumedUnit_->setCurrentIndex(std::max(0, assumedUnit_->findData(defaultUnit_)));
    resolutionControl_->setCurrentIndex(int(resolution_));
    decimals_->setCurrentIndex(decimalPlaces_);
    linked_->setChecked(settings_.value(QStringLiteral("linkedCameras"), true).toBool());
    panelTitles_[0]->setText(tr("Section"));
    panelTitles_[1]->setText(tr("Measure"));
    select_->setChecked(pick_ == Pick::Section);
    select_->setEnabled(doc.scene || (split_ && documents_[1-side].scene));
    invert_->setChecked(doc.flipped);
    offset_->setValue(qRound(doc.cutPosition * 1000));
    invert_->setEnabled(doc.basePlane.has_value());
    offset_->setEnabled(doc.basePlane.has_value() && doc.cutRange.second > doc.cutRange.first);
    for (int i = 0; i < 3; ++i) {
        cutAxes_[i]->setEnabled(doc.scene != nullptr);
        cutAxes_[i]->setChecked(doc.basePlane && std::abs(doc.basePlane->normal[i]) > 0.99999f);
    }

    if (panel_ == Panel::Measure) {
        const auto single = measurementDoc.first ? measure(*measurementDoc.first) : std::nullopt;
        const auto result = measurementDoc.measurement ? measurementDoc.measurement : single;
        measureInfo_->setText(!measurementDoc.scene ? tr("No model") : measureOwner_ >= 0
            ? (single ? tr("Second feature or Finish") : tr("Select second feature")) : tr("Select a feature"));
        auto value = result ? measurementText(measureSide, *result) : QString();
        if (result && result->angleDegrees) {
            value = tr("Distance") + QLatin1Char(' ') + value + QLatin1Char('\n')
                + tr("Angle") + QLatin1Char(' ') + number(*result->angleDegrees) + QChar(0xb0);
        } else if (result && result->kind != MeasureKind::Diameter) {
            const auto name = result->kind == MeasureKind::Length ? tr("Length")
                : result->kind == MeasureKind::Distance ? tr("Distance") : tr("Angle");
            value = name + QLatin1Char(' ') + value;
        }
        measureValue_->setText(value);
        measureValue_->setVisible(result.has_value());
        finishMeasure_->setVisible(measureOwner_ >= 0);
        finishMeasure_->setEnabled(measureOwner_ >= 0);
        clearMeasure_->setVisible(measureOwner_ >= 0 || measurementDoc.measurement.has_value());
    }
    const bool sharedInspector = panel_ != Panel::None && panel_ != Panel::Stats;
    if (sharedInspector) {
        auto *page = pages_[int(panel_) - 1];
        if (inspector_->widget() != page) {
            if (auto *previous = inspector_->widget()) {
                previous->hide();
                previous->removeEventFilter(inspector_);
                inspector_->takeWidget();
                previous->setParent(inspector_);
            }
            inspector_->setWidget(page);
            page->setAutoFillBackground(false);
        }
    }
    inspector_->setVisible(sharedInspector);
    auto unit = effectiveUnit(side);
    if (!unit.isEmpty() && doc.scene && doc.scene->unit.isEmpty())
        unit += QLatin1Char('*');
    unit_->setText(unit.isEmpty() ? QStringLiteral("—") : unit);
    unit_->setToolTip(unitHint(side));
    unit_->setAccessibleName(tr("Unit") + QStringLiteral(" · ") + unitHint(side));
    unit_->setEnabled(doc.scene != nullptr);

    for (int i = 0; i < 2; ++i) {
        auto &pane = panes_[i];
        const auto &model = documents_[i];
        const bool show = split_ || i == 0;
        pane.selectModel->setVisible(split_ && pendingModelAction_.has_value());
        if (pendingModelAction_) {
            pane.selectModel->setEnabled(canUseModel(i, *pendingModelAction_));
            const auto slicer = pendingModelAction_->slicer;
            pane.selectModel->setToolTip(slicer ? tr("Open in %1").arg(slicers_[*slicer].name) : tr("Export model"));
        }
        if (show && panel_ == Panel::Stats)
            refreshStats(i);
        statsUi_[i].inspector->setVisible(show && panel_ == Panel::Stats);
        pane.parts->setVisible(show && model.scene && model.scene->parts);
        pane.placeholder->setVisible(show && (!model.scene || model.loading || !model.error.isEmpty()));
        pane.open->setVisible(!model.scene && !model.loading);
        const auto status = model.loading ? tr("Opening…") : !model.error.isEmpty() ? model.error
                                           : !model.scene ? tr("Drop a model here") : QString{};
        pane.status->setText(pane.status->fontMetrics().elidedText(status.simplified(), Qt::ElideMiddle, 453));
        pane.status->setToolTip(status);
        pane.status->setVisible(!status.isEmpty());
    }
    syncingUi_ = false;
    layoutOverlays();
}

void ViewerWindow::refreshStats(int side)
{
    const auto &doc = documents_[side];
    auto &ui = statsUi_[side];
    const bool ready = doc.scene && doc.stats;
    const bool showMesh = ready && !doc.stats->cad;
    ui.title->setText(split_ ? tr("Model Statistics") :
        doc.scene && !doc.scene->isCad ? tr("Mesh Statistics") : tr("3D Model Statistics"));
    ui.status->setVisible(!ready);
    if (!ready)
        ui.status->setText(doc.scene ? tr("Calculating…") : tr("No model"));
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
    pendingModelAction_.reset();
    const auto next = panel_ == panel ? Panel::None : panel;
    if (next != panel_) {
        panel_ = next;
        inspector_->verticalScrollBar()->setValue(0);
        setPick(next == Panel::Measure ? Pick::Measure : next == Panel::Section ? Pick::Section : Pick::None);
        if (next == Panel::Stats) {
            for (int side = 0; side < (split_ ? 2 : 1); ++side) {
                statsUi_[side].inspector->verticalScrollBar()->setValue(0);
                computeStats(side);
            }
        }
    }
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
    settingsOpen_ = open;
    settingsBackdrop_->setVisible(open);
    settingsOverlay_->setVisible(open);
    if (open)
        settingsOverlay_->verticalScrollBar()->setValue(0);
    else
        tools_[0]->setFocus(Qt::OtherFocusReason);
    refreshUi();
}

void ViewerWindow::setDisplay(Display mode)
{
    view_->setDisplay(mode);
    refreshUi();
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
        && (watched == inspector_->widget() || watched == statsUi_[0].inspector->widget()
            || watched == statsUi_[1].inspector->widget() || watched == settingsOverlay_->widget())
        && static_cast<QWidget *>(watched)->isVisible() && !overlayLayoutTimer_.isActive())
        overlayLayoutTimer_.start();
    if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Space)
        for (int side = 0; side < 2; ++side)
            if (watched == panes_[side].tree) {
                if (auto *selected = panes_[side].tree->currentItem()) {
                    const auto [first, end] = range(*selected);
                    bool all = true;
                    for (auto i = first; i < end; ++i)
                        all &= visibleInstance(documents_[side].visibility.get(), i);
                    setPartVisible(side, *selected, !all);
                }
                return true;
            }
    return QMainWindow::eventFilter(watched, event);
}

QString ViewerWindow::effectiveUnit(int side) const
{
    const auto &doc = documents_[side];
    if (!doc.scene)
        return {};
    if (!doc.unitOverride.isEmpty())
        return doc.unitOverride;
    if (!doc.scene->unit.isEmpty())
        return doc.scene->fileUnit.isEmpty() ? doc.scene->unit : doc.scene->fileUnit;
    return defaultUnit_;
}

double ViewerWindow::displayUnitScale(int side) const
{
    const auto &doc = documents_[side];
    if (!doc.scene || doc.scene->unit.isEmpty())
        return 1;
    return doc.unitOverride.isEmpty() ? doc.scene->millimetersPerUnit : unitToMillimeters(doc.unitOverride);
}

QString ViewerWindow::unitHint(int side) const
{
    const auto &doc = documents_[side];
    const auto unit = effectiveUnit(side);
    if (unit.isEmpty())
        return tr("Model units");
    if (!doc.scene->unit.isEmpty()) {
        if (!doc.unitOverride.isEmpty())
            return tr("%1 · Display unit").arg(unit);
        return doc.scene->fileUnit.isEmpty() ? tr("File units converted to %1").arg(unit)
                                             : tr("%1 · From file").arg(unit);
    }
    if (!doc.unitOverride.isEmpty())
        return tr("%1* · Assigned to document").arg(unit);
    return tr("%1* · Assumed from settings").arg(unit);
}

void ViewerWindow::showUnits()
{
    const auto side = view_->activeSide();
    const auto &doc = documents_[side];
    if (!doc.scene)
        return;
    const bool unitless = doc.scene->unit.isEmpty();
    const auto token = doc.cancel;
    QMenu menu(stage_);
    menu.setObjectName(QStringLiteral("unitDropdown"));
    ui::prepareDropdown(menu);
    auto *group = new QActionGroup(&menu);
    group->setExclusive(true);
    for (const auto &u : units) {
        auto *action = menu.addAction(u.isEmpty() ? (unitless ? tr("Use default unit") : tr("Use file unit")) : u);
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(u == doc.unitOverride);
        connect(action, &QAction::triggered, this, [this, side, token, u] {
            if (documents_[side].cancel != token)
                return;
            documents_[side].unitOverride = u;
            refreshUi();
            refreshDimensions();
        });
    }
    menu.ensurePolished();
    menu.exec(unit_->mapToGlobal(QPoint(unit_->width() - menu.sizeHint().width(), unit_->height() + 4)));
}

QString ViewerWindow::number(double value) const
{
    return QLocale().toString(value, 'f', decimalPlaces_);
}

QString ViewerWindow::measurementText(int side, const Measurement &measurement) const
{
    const bool angle = measurement.kind == MeasureKind::Angle;
    const auto scale = angle ? 1 : displayUnitScale(side);
    const auto unit = effectiveUnit(side);
    const auto suffix = angle ? QStringLiteral("°") : unit.isEmpty() ? QString() : QStringLiteral(" ") + unit;
    return (measurement.approximate ? QStringLiteral("≈ ") : QString())
        + (measurement.kind == MeasureKind::Diameter ? QStringLiteral("⌀ ") : QString())
        + number(measurement.value / scale) + suffix;
}

void ViewerWindow::refreshDimensions()
{
    if (!notice_ || (panel_ != Panel::Measure && panes_[0].dimension->isHidden() && panes_[1].dimension->isHidden()))
        return;
    for (int side = 0; side < 2; ++side) {
        const auto &doc = documents_[side];
        auto &overlay = *panes_[side].dimension;
        const auto rect = view_->paneRect(side);
        const auto at = [&](QVector3D point) { return view_->project(side, point) - rect.topLeft(); };
        std::optional<QPointF> first, hover, end;
        QString label;
        if (panel_ == Panel::Measure && (split_ || side == 0) && (measureOwner_ < 0 || side == measureOwner_)) {
            if (doc.hoverFeature)
                hover = at(doc.hoverFeature->anchor);
            if (doc.first) {
                first = at(doc.first->anchor);
                if (const auto result = measure(*doc.first))
                    label = measurementText(side, *result);
            } else if (doc.measurement) {
                const auto &result = *doc.measurement;
                first = at(result.first);
                if (result.first != result.second)
                    end = at(result.second);
                label = measurementText(side, result);
            }
        }
        overlay.setData(colors_, first, hover, end, label);
    }
}

void ViewerWindow::rebuildParts(int side)
{
    auto *tree = panes_[side].tree;
    const auto &scene = documents_[side].scene;
    const QSignalBlocker blocker(tree);
    tree->clear();
    if (!scene || !scene->parts)
        return;
    const auto append = [&](auto &&self, const Part &part, QTreeWidgetItem *parent, unsigned index) -> void {
        auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree);
        item->setData(0, firstRole, qulonglong(part.firstInstance));
        item->setData(0, endRole, qulonglong(part.endInstance));
        if (part.name.isEmpty())
            item->setData(0, unnamedRole, index);
        else
            item->setText(0, part.name);
        for (std::size_t i = 0; i < part.children.size(); ++i)
            self(self, part.children[i], item, unsigned(i + 1));
        item->setExpanded(parent == nullptr);
    };
    for (std::size_t i = 0; i < scene->parts->size(); ++i)
        append(append, (*scene->parts)[i], nullptr, unsigned(i + 1));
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
        item.setIcon(1, all ? visible : hidden);
        item.setToolTip(1, all ? tr("Hide part") : tr("Show part"));
        return {any, all};
    };
    for (int i = 0; i < pane.tree->topLevelItemCount(); ++i)
        refresh(refresh, *pane.tree->topLevelItem(i));
}

void ViewerWindow::setPartVisible(int side, const QTreeWidgetItem &item, bool visible)
{
    auto &doc = documents_[side];
    if (!doc.scene)
        return;
    auto mask = doc.visibility ? std::make_shared<InstanceMask>(*doc.visibility)
                               : std::make_shared<InstanceMask>(doc.scene->instances.size(), 1);
    const auto [first, end] = range(item);
    std::fill(mask->begin() + first, mask->begin() + end, visible ? 1 : 0);
    doc.visibility = std::move(mask);
    if (side == measureOwner_) {
        setPick(Pick::None);
        setPick(Pick::Measure);
    }
    doc.measurement.reset();
    doc.measuredFeature.reset();
    invalidatePick(side);
    view_->setInstances(side, doc.visibility, doc.selected);
    if (doc.basePlane)
        updateCut(side);
    invalidateStats(side);
    updateRenderResolution();
    refreshParts(side);
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::selectPart(int side, const QTreeWidgetItem *item)
{
    auto &doc = documents_[side];
    if (item && doc.scene) {
        const auto [first, end] = range(*item);
        auto mask = std::make_shared<InstanceMask>(doc.scene->instances.size(), 0);
        std::fill(mask->begin() + first, mask->begin() + end, 1);
        doc.selected = std::move(mask);
        view_->activate(side);
    } else {
        doc.selected.reset();
    }
    view_->setInstances(side, doc.visibility, doc.selected);
}
}
