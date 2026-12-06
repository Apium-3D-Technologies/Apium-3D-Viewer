#include "overlays.hpp"

#include <QApplication>
#include <QFrame>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QScreen>
#include <QSortFilterProxyModel>
#include <QStackedWidget>
#include <QStyleOptionComboBox>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace apium::ui {

ProgressBar::ProgressBar(QWidget *parent, Fill fill) : QProgressBar(parent), fill_(fill)
{
    setRange(0, 100);
    setValue(0);
    setTextVisible(false);
    setFixedHeight(14);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    animation_.setInterval(32);
    connect(&animation_, &QTimer::timeout, this, QOverload<>::of(&QWidget::update));
    connect(this, &QProgressBar::valueChanged, this, QOverload<>::of(&QWidget::update));
}

QSize ProgressBar::sizeHint() const { return {420, 14}; }
QSize ProgressBar::minimumSizeHint() const { return {0, 14}; }

void ProgressBar::setProgress(int percent)
{
    setRange(0, percent < 0 ? 0 : 100);
    if (percent >= 0)
        setValue(percent);
    updateAnimation();
    update();
}

void ProgressBar::showEvent(QShowEvent *event)
{
    QProgressBar::showEvent(event);
    updateAnimation();
}

void ProgressBar::hideEvent(QHideEvent *event)
{
    animation_.stop();
    QProgressBar::hideEvent(event);
}

bool ProgressBar::isAnimated() const
{
    return fill_ == Fill::Bounce || maximum() == minimum();
}

void ProgressBar::updateAnimation()
{
    if (isVisible() && isAnimated()) {
        if (!animation_.isActive()) {
            motion_.start();
            animation_.start();
        }
    } else {
        animation_.stop();
    }
}

void ProgressBar::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF track = rect();
    const auto radius = track.height() / 2;
    QPainterPath clip;
    clip.addRoundedRect(track, radius, radius);
    painter.fillPath(clip, palette().color(QPalette::Mid));
    painter.setClipPath(clip);
    const bool animated = isAnimated();
    const qreal fraction = animated ? 0.30 : std::clamp(qreal(value() - minimum()) / (maximum() - minimum()), 0., 1.);
    const qreal width = track.width() * fraction;
    constexpr int roundTripMs = 1800;
    const qreal phase = animated && motion_.isValid() ? qreal(motion_.elapsed() % roundTripMs) / roundTripMs : 0;
    const qreal offset = (track.width() - width) * (1 - std::cos(2 * std::numbers::pi_v<qreal> * phase)) / 2;
    const bool reverse = isRightToLeft() != invertedAppearance();
    const QRectF fill(reverse ? track.right() - offset - width : track.left() + offset, track.top(), width, track.height());
    painter.setPen(Qt::NoPen);
    painter.setBrush(accent);
    painter.drawRoundedRect(fill, radius, radius);
}

namespace {

class ComboResultDelegate final : public QStyledItemDelegate {
public:
    ComboResultDelegate(QListView *view, const QLineEdit *search)
        : QStyledItemDelegate(view), search_(search)
    {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(std::max(size.height(), 32));
        return size;
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const auto query = search_ ? search_->text().trimmed() : QString{};
        if (query.isEmpty())
            return QStyledItemDelegate::paint(painter, option, index);

        auto item = option;
        initStyleOption(&item, index);
        const auto *style = item.widget->style();
        const auto bounds = style->subElementRect(QStyle::SE_ItemViewItemText, &item, item.widget);
        const auto label = item.fontMetrics.elidedText(item.text, Qt::ElideRight, bounds.width());
        const auto start = label.indexOf(query, 0, Qt::CaseInsensitive);
        if (start < 0)
            return QStyledItemDelegate::paint(painter, option, index);

        item.text.clear();
        style->drawControl(QStyle::CE_ItemViewItem, &item, painter, item.widget);
        QTextLayout text(label, item.font);
        QTextOption direction;
        direction.setTextDirection(item.direction);
        direction.setAlignment(Qt::AlignLeading);
        text.setTextOption(direction);
        QTextCharFormat match;
        match.setFontWeight(QFont::Bold);
        text.setFormats({{int(start), int(query.size()), match}});
        text.beginLayout();
        auto line = text.createLine();
        line.setLineWidth(bounds.width());
        text.endLayout();
        painter->save();
        painter->setClipRect(bounds);
        painter->setPen(item.palette.color(item.state.testFlag(QStyle::State_Selected)
            ? QPalette::HighlightedText : QPalette::Text));
        text.draw(painter, QPointF(bounds.x(), bounds.center().y() - line.height() / 2));
        painter->restore();
    }

private:
    const QLineEdit *search_;
};

class ComboPopup final : public QFrame {
public:
    ComboPopup(QComboBox &combo, const QString &placeholder, const QString &emptyMessage,
               std::function<void(int)> activate, std::function<void()> dismiss)
        : QFrame(&combo, Qt::Popup), combo_(combo), activate_(std::move(activate)), dismiss_(std::move(dismiss))
    {
        ui::prepareDropdown(*this);
        setObjectName(QStringLiteral("comboPopup"));
        setAttribute(Qt::WA_DeleteOnClose);
        setAccessibleName(combo.accessibleName());
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(6, 6, 6, 6);
        layout->setSpacing(6);
        layout->setSizeConstraint(QLayout::SetNoConstraint);

        if (!placeholder.isEmpty()) {
            search_ = new QLineEdit(this);
            search_->setObjectName(QStringLiteral("comboSearch"));
            search_->setPlaceholderText(placeholder);
            search_->setAccessibleName(placeholder);
            const auto ink = search_->palette().color(QPalette::PlaceholderText);
            search_->addAction(ui::icon(Icon::Search, {.text = ink, .secondary = ink}, 16),
                QLineEdit::LeadingPosition)->setEnabled(false);
            search_->setClearButtonEnabled(true);
            search_->installEventFilter(this);
            layout->addWidget(search_);
        }

        auto *pages = new QStackedWidget(this);
        layout->addWidget(pages, 1);
        options_ = new QListView(pages);
        options_->setObjectName(QStringLiteral("comboOptions"));
        options_->setAccessibleName(combo.accessibleName());
        options_->setUniformItemSizes(true);
        options_->setWrapping(false);
        options_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        options_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        options_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        options_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        options_->setMouseTracking(true);
        options_->viewport()->setAttribute(Qt::WA_Hover);
        options_->viewport()->setCursor(Qt::PointingHandCursor);
        options_->installEventFilter(this);
        options_->setItemDelegate(new ComboResultDelegate(options_, search_));
        pages->addWidget(options_);

        auto *filter = new QSortFilterProxyModel(this);
        filter->setSourceModel(combo.model());
        filter->setFilterKeyColumn(combo.modelColumn());
        filter->setFilterCaseSensitivity(Qt::CaseInsensitive);
        options_->setModel(filter);
        options_->setModelColumn(combo.modelColumn());
        options_->setRootIndex(filter->mapFromSource(combo.rootModelIndex()));
        options_->setCurrentIndex(filter->mapFromSource(combo.model()->index(
            std::max(0, combo.currentIndex()), combo.modelColumn(), combo.rootModelIndex())));
        connect(options_, &QListView::clicked, this, [this] { choose(); });

        if (search_) {
            auto *empty = new QLabel(emptyMessage, pages);
            empty->setObjectName(QStringLiteral("comboEmpty"));
            empty->setProperty("secondary", true);
            empty->setWordWrap(true);
            empty->setAlignment(Qt::AlignCenter);
            empty->setMargin(8);
            pages->addWidget(empty);
            connect(search_, &QLineEdit::textChanged, this, [this, filter, pages, empty](const QString &text) {
                filter->setFilterFixedString(text.trimmed());
                const auto root = options_->rootIndex();
                const auto first = filter->index(0, options_->modelColumn(), root);
                options_->setCurrentIndex(first);
                options_->scrollToTop();
                pages->setCurrentWidget(first.isValid() ? static_cast<QWidget *>(options_) : empty);
                positionPopup(filter->rowCount(root));
                options_->viewport()->update();
            });
        }

        ensurePolished();
        rowHeight_ = std::max(32, options_->sizeHintForRow(0));
        int contentWidth = 0;
        for (int i = 0; i < combo.count(); ++i)
            contentWidth = std::max(contentWidth, options_->fontMetrics().horizontalAdvance(combo.itemText(i)));
        preferredWidth_ = std::max({combo.width(), search_ ? 246 : 0, std::min(400, contentWidth + 48)});
        positionPopup(combo.count());
    }

    void showForInput()
    {
        show();
        options_->scrollTo(options_->currentIndex(), QAbstractItemView::EnsureVisible);
        (search_ ? static_cast<QWidget *>(search_) : options_)->setFocus(Qt::PopupFocusReason);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const auto colors = QApplication::palette();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(colors.color(QPalette::Mid));
        painter.setBrush(colors.color(QPalette::Base));
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() != QEvent::KeyPress)
            return QFrame::eventFilter(watched, event);
        switch (static_cast<QKeyEvent *>(event)->key()) {
        case Qt::Key_Escape: close(); return true;
        case Qt::Key_Enter:
        case Qt::Key_Return: choose(); return true;
        case Qt::Key_Up:
        case Qt::Key_Down:
            if (watched == search_) {
                const auto root = options_->rootIndex();
                const int count = options_->model()->rowCount(root);
                if (count > 0) {
                    const int step = static_cast<QKeyEvent *>(event)->key() == Qt::Key_Down ? 1 : -1;
                    const int row = std::clamp(options_->currentIndex().row() + step, 0, count - 1);
                    options_->setCurrentIndex(options_->model()->index(row, options_->modelColumn(), root));
                    options_->scrollTo(options_->currentIndex());
                }
                return true;
            }
            break;
        default: break;
        }
        return QFrame::eventFilter(watched, event);
    }

    void hideEvent(QHideEvent *event) override
    {
        QFrame::hideEvent(event);
        dismiss_();
    }

private:
    QComboBox &combo_;
    QListView *options_ = nullptr;
    QLineEdit *search_ = nullptr;
    int rowHeight_ = 32;
    int preferredWidth_ = 0;
    std::function<void(int)> activate_;
    std::function<void()> dismiss_;

    void positionPopup(int resultCount)
    {
        const auto screen = combo_.screen()->availableGeometry();
        const QRect anchor(combo_.mapToGlobal(QPoint()), combo_.size());
        constexpr int gap = 4;
        const int below = screen.bottom() - anchor.bottom() - gap;
        const int above = anchor.top() - screen.top() - gap;
        const int maxRows = std::max(1, std::min({combo_.count(), combo_.maxVisibleItems(), 7}));
        const auto margins = layout()->contentsMargins();
        const int fixedHeight = margins.top() + margins.bottom() + 2 * frameWidth()
            + (search_ ? layout()->itemAt(0)->sizeHint().height() + layout()->spacing() : 0);
        const bool openBelow = below >= fixedHeight + rowHeight_ * maxRows || below >= above;
        const int wanted = fixedHeight + rowHeight_ * std::clamp(resultCount, 1, maxRows);
        const int height = std::max(1, std::min({wanted, openBelow ? below : above, screen.height()}));
        const int width = std::min(screen.width(), preferredWidth_);
        const int x = combo_.isRightToLeft() ? anchor.right() + 1 - width : anchor.left();
        const int y = openBelow ? anchor.bottom() + 1 + gap : anchor.top() - height - gap;
        setGeometry(std::clamp(x, screen.left(), screen.right() + 1 - width),
            std::clamp(y, screen.top(), screen.bottom() + 1 - height), width, height);
    }

    void choose()
    {
        const auto index = options_->currentIndex();
        if (index.isValid() && index.flags().testFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable))
            activate_(static_cast<QSortFilterProxyModel *>(options_->model())->mapToSource(index).row());
    }
};

}

OverlayComboBox::~OverlayComboBox()
{
    hidePopup();
}

void OverlayComboBox::setPopupSearch(const QString &placeholder, const QString &emptyMessage)
{
    searchPlaceholder_ = placeholder;
    emptyMessage_ = emptyMessage;
}

void OverlayComboBox::showPopup()
{
    if (!count() || (popup_ && popup_->isVisible()))
        return;
    auto *popup = new ComboPopup(*this, searchPlaceholder_, emptyMessage_, [this](int index) {
        hidePopup();
        setCurrentIndex(index);
        emit activated(index);
        emit textActivated(itemText(index));
    }, [this] { QComboBox::hidePopup(); });
    popup_ = popup;
    popup->showForInput();
}

void OverlayComboBox::hidePopup()
{
    if (popup_ && popup_->isVisible())
        popup_->close();
    else
        QComboBox::hidePopup();
}

void OverlayComboBox::keyPressEvent(QKeyEvent *event)
{
    const auto text = event->text();
    if (!searchPlaceholder_.isEmpty() && !text.trimmed().isEmpty() && text.front().isPrint() &&
        !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
        showPopup();
        if (auto *search = popup_ ? popup_->findChild<QLineEdit *>(QStringLiteral("comboSearch")) : nullptr)
            search->insert(text);
        event->accept();
        return;
    }
    QComboBox::keyPressEvent(event);
}

void OverlayComboBox::paintEvent(QPaintEvent *event)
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

SettingsSwitch::SettingsSwitch(QWidget *parent) : QCheckBox(parent)
{
    setFixedSize(46, 28);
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

bool SettingsSwitch::hitButton(const QPoint &position) const { return rect().contains(position); }

void SettingsSwitch::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const auto border = palette().color(QPalette::Mid);
    const QRectF track = QRectF(rect()).adjusted(2, 2, -2, -2);
    painter.setPen(isChecked() ? ui::accent : border);
    painter.setBrush(isChecked() ? ui::accent : border);
    painter.drawRoundedRect(track, track.height() / 2, track.height() / 2);
    const qreal diameter = track.height() - 6;
    const qreal position = slide_.state() == QAbstractAnimation::Running ? position_ : isChecked();
    const qreal offset = 3 + position * (track.width() - diameter - 6);
    painter.setPen(Qt::NoPen);
    painter.setBrush(ui::switchThumb);
    painter.drawEllipse(QRectF(track.x() + offset, track.y() + 3, diameter, diameter));
}

namespace {
void drawIcon(QPainter &p, Icon shape)
{
    const auto line = [&](qreal x, qreal y, qreal u, qreal v) { p.drawLine(QPointF(x,y), QPointF(u,v)); };
    const auto poly = [&](std::initializer_list<QPointF> points) { p.drawPolyline(QPolygonF(points)); };
    const auto ellipse = [&](qreal x, qreal y, qreal width, qreal height) { p.drawEllipse(QRectF(x,y,width,height)); };
    const auto rect = [&](qreal x, qreal y, qreal width, qreal height) {
        p.drawRoundedRect(QRectF(x,y,width,height), 1.1, 1.1);
    };
    const auto cube = [&] {
        poly({{12,2},{21,7},{21,17},{12,22},{3,17},{3,7},{12,2}});
        poly({{3,7},{12,12},{21,7}});
        line(12,12,12,22);
    };
    switch (shape) {
    case Icon::Settings: {
        QPolygonF cog;
        for (int i = 0; i < 32; ++i) {
            const double a = (i - 0.5) * 0.19634954;
            const double r = (i % 4 == 1 || i % 4 == 2) ? 10 : 8;
            cog << QPointF(12 + std::cos(a)*r, 12 + std::sin(a)*r);
        }
        p.drawPolygon(cog);
        ellipse(8.5,8.5,7,7);
        break;
    }
    case Icon::Globe:
        ellipse(2,2,20,20);
        ellipse(7.5,2,9,20);
        line(2,12,22,12);
        break;
    case Icon::Section:
        poly({{12,2},{21,6},{12,10},{3,6},{12,2}});
        poly({{3,6},{3,10},{1,11},{12,16},{23,11},{21,10},{21,6}});
        line(12,10,12,16);
        poly({{3,15},{3,18},{12,22},{21,18},{21,15}});
        poly({{3,15},{12,19},{21,15}});
        line(12,19,12,22);
        break;
    case Icon::Compare:
        rect(2,5,8,14);
        rect(14,5,8,14);
        break;
    case Icon::SolidModel:
        cube();
        break;
    case Icon::MeshModel:
        poly({{12,2},{23,21},{1,21},{12,2}});
        poly({{6.5,11.5},{17.5,11.5},{12,21},{6.5,11.5}});
        break;
    case Icon::XrayModel:
        p.save();
        p.setPen(QPen(p.pen().color(), 1.3, Qt::DotLine, Qt::RoundCap, Qt::RoundJoin));
        cube();
        p.restore();
        break;
    case Icon::ChevronDown:
        poly({{5,9},{12,16},{19,9}});
        break;
    case Icon::Search:
        ellipse(3,3,13,13);
        line(14,14,21,21);
        break;
    case Icon::More:
        for (const int x : {6, 12, 18})
            ellipse(x - 1, 11, 2, 2);
        break;
    case Icon::Stats:
        rect(3,13,4,8);
        rect(10,8,4,13);
        rect(17,3,4,18);
        break;
    case Icon::Measure:
        rect(2,7,20,10);
        for (int x = 5; x <= 20; x += 3)
            line(x,7,x,x % 2 ? 11 : 9.5);
        break;
    case Icon::Align:
        poly({{12,2},{12,14},{17,9}});
        line(12,14,7,9);
        poly({{7,13},{2,16},{12,21},{22,16},{17,13}});
        break;
    case Icon::Select: {
        cube();
        p.save();
        const auto ink = p.pen().color();
        QColor fill = ink;
        fill.setAlpha(110);
        p.setBrush(fill);
        p.drawPolygon(QPolygonF{{12,12},{21,7},{21,17},{12,22}});
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(ink, 1.8, Qt::SolidLine, Qt::RoundCap));
        line(14,15,19,15);
        line(16.5,12.5,16.5,17.5);
        p.restore();
        break;
    }
    case Icon::Invert: {
        p.save();
        QColor fill = p.pen().color();
        fill.setAlpha(110);
        p.setBrush(fill);
        p.drawPolygon(QPolygonF{{10,4},{14,2},{14,20},{10,22}});
        p.restore();
        poly({{21,5},{23,8},{21,11}});
        line(16,8,23,8);
        poly({{3,13},{1,16},{3,19}});
        line(1,16,8,16);
        break;
    }
    case Icon::Eye:
    case Icon::Hidden: {
        QPainterPath eye({2,12});
        eye.quadTo({12,-0.5},{22,12});
        eye.quadTo({12,24.5},{2,12});
        p.drawPath(eye);
        ellipse(9,9,6,6);
        if (shape == Icon::Hidden)
            line(4,4,20,20);
        break;
    }
    case Icon::Part:
        cube();
        break;
    case Icon::Left: poly({{15,5},{8,12},{15,19}}); break;
    case Icon::Right: poly({{9,5},{16,12},{9,19}}); break;
    case Icon::Open:
        poly({{2,19.5},{2,4.5},{9,4.5},{12,7.5},{21,7.5},{21,9.5}});
        poly({{2,19.5},{6,10.5},{23,10.5},{19,19.5},{2,19.5}});
        break;
    case Icon::Check: poly({{4,12},{9,17},{20,6}}); break;
    case Icon::Clear: line(5,5,19,19); line(19,5,5,19); break;
    case Icon::Plus: line(5,12,19,12); line(12,5,12,19); break;
    case Icon::Trash:
        line(4,6,20,6); poly({{9,6},{9,3},{15,3},{15,6}});
        poly({{6,6},{7,21},{17,21},{18,6}});
        line(10,10,10,17); line(14,10,14,17);
        break;
    case Icon::Export:
        poly({{3,12},{3,21},{21,21},{21,12}});
        line(12,15,12,3);
        poly({{7,8},{12,3},{17,8}});
        break;
    case Icon::Calculator:
        rect(5,2,14,20);
        rect(8,5,8,4);
        for (const int y : {13, 17}) {
            line(8,y,10,y);
            line(14,y,16,y);
        }
        break;
    case Icon::Copy:
        rect(8,7,12,14);
        poly({{5,17},{4,17},{4,3},{16,3},{16,4}});
        break;
    }
}

struct Face {
    QVector3D normal, u, v;
};
const std::array<Face, 6> faces{{
    {{1,0,0},{0,1,0},{0,0,1}}, {{-1,0,0},{0,-1,0},{0,0,1}},
    {{0,-1,0},{1,0,0},{0,0,1}}, {{0,1,0},{-1,0,0},{0,0,1}},
    {{0,0,1},{1,0,0},{0,1,0}}, {{0,0,-1},{1,0,0},{0,-1,0}}
}};
}

QIcon icon(Icon shape, const Colors &colors, int size, bool accentWhenChecked, int sidePadding)
{
    QIcon result;
    for (const int scale : {1, 2}) {
        for (const auto mode : {QIcon::Normal, QIcon::Disabled, QIcon::Active}) {
            for (const auto state : {QIcon::Off, QIcon::On}) {
                QPixmap pixmap((size + 2 * sidePadding) * scale, size * scale);
                pixmap.setDevicePixelRatio(scale);
                pixmap.fill(Qt::transparent);
                QPainter painter(&pixmap);
                painter.setRenderHint(QPainter::Antialiasing);
                painter.translate(sidePadding, 0);
                painter.scale(size / 24.0, size / 24.0);
                const auto baseColor = mode == QIcon::Disabled ? colors.secondary : colors.text;
                const bool accented = mode != QIcon::Disabled && accentWhenChecked && state == QIcon::On;
                painter.setPen(QPen(accented ? accent : baseColor, 1.55, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                drawIcon(painter, shape);
                painter.end();
                result.addPixmap(pixmap, mode, state);
            }
        }
    }
    return result;
}

OrientationCube::OrientationCube(QWidget *parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("orientationCube"));
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    retranslate();
}

void prepareDropdown(QWidget &popup)
{
    popup.setProperty("dropdown", true);
    popup.setWindowFlags(popup.windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    popup.setAttribute(Qt::WA_TranslucentBackground);
    popup.setAttribute(Qt::WA_StyledBackground);
}

void OrientationCube::retranslate()
{
    setAccessibleName(tr("Orientation cube"));
    setToolTip(tr("Orientation cube"));
    update();
}

void OrientationCube::setOrientation(QQuaternion value)
{
    if (orientation_ != value) {
        orientation_ = value;
        update();
    }
}

void OrientationCube::setColors(const Colors &colors)
{
    colors_ = colors;
    update();
}

void OrientationCube::setSectionPicking(bool enabled)
{
    if (sectionPicking_ == enabled)
        return;
    sectionPicking_ = enabled;
    pressed_.reset();
    moving_ = false;
    if (hovered_)
        hoverAt(*hovered_);
    update();
}

void OrientationCube::paintEvent(QPaintEvent *)
{
    const auto names = std::array{tr("Right"), tr("Left"), tr("Front"), tr("Back"), tr("Top"), tr("Bottom")};
    const auto view = orientation_.conjugated();
    const QPointF center(width() * 0.5, height() * 0.52);
    const auto scale = std::min(width(), height()) * 0.216;
    const auto project = [&](QVector3D p) {
        const auto v = view.rotatedVector(p);
        return center + QPointF(v.x(), -v.y()) * scale;
    };
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    auto font = p.font();
    font.setPixelSize(std::clamp(int(scale * 0.43), 9, 12));
    font.setWeight(QFont::Normal);
    p.setFont(font);
    constexpr std::array<float, 4> stops{-1, -0.5f, 0.5f, 1};
    tiles_.clear();
    for (std::size_t i = 0; i < faces.size(); ++i) {
        const auto &[normal, u, v] = faces[i];
        if (view.rotatedVector(normal).z() <= 0.01f)
            continue;
        for (int y = 0; y < 3; ++y) {
            for (int x = 0; x < 3; ++x) {
                QPolygonF quad{project(normal + u*stops[x] + v*stops[y]),
                    project(normal + u*stops[x+1] + v*stops[y]),
                    project(normal + u*stops[x+1] + v*stops[y+1]),
                    project(normal + u*stops[x] + v*stops[y+1])};
                tiles_.push_back({quad, (normal + u*float(x-1) + v*float(y-1)).normalized(),
                                  normal, (i + x + y) % 2 != 0});
            }
        }
    }

    p.setPen(QPen(cube.grid, 0.65));
    for (const auto &tile : tiles_) {
        p.setBrush(tile.alternate ? cube.alternateFace : cube.face);
        p.drawPolygon(tile.polygon);
    }
    const int hoveredTile = hovered_ && !moving_ ? tileAt(*hovered_) : -1;
    if (hoveredTile >= 0) {
        p.setPen(Qt::NoPen);
        p.setBrush(sectionPicking_ ? faceHighlight : cube.hover);
        for (const auto &tile : tiles_)
            if (sectionPicking_ ? tile.normal == tiles_[hoveredTile].normal
                                : tile.direction == tiles_[hoveredTile].direction)
                p.drawPolygon(tile.polygon);
    }

    for (std::size_t i = 0; i < faces.size(); ++i) {
        const auto &[normal, u, v] = faces[i];
        if (view.rotatedVector(normal).z() <= 0.12f)
            continue;
        const auto origin = project(normal);
        const auto right = (project(normal + u) - origin) / scale;
        const auto down = (project(normal - v) - origin) / scale;
        auto faceFont = font;
        const auto textWidth = p.fontMetrics().horizontalAdvance(names[i]);
        if (textWidth > scale * 1.6)
            faceFont.setPixelSize(std::max(7, int(font.pixelSize() * scale * 1.6 / textWidth)));
        p.save();
        // Map the glyphs onto the same plane as the face grid.
        p.setTransform(QTransform(right.x(), right.y(), down.x(), down.y(), origin.x(), origin.y()), true);
        p.setFont(faceFont);
        p.setPen(cube.label);
        p.drawText(QRectF(-scale,-scale,2*scale,2*scale), Qt::AlignCenter, names[i]);
        p.restore();
    }

    const std::array axes{QVector3D(1,0,0), QVector3D(0,1,0), QVector3D(0,0,1)};
    const QVector3D corner(-1, -1, -1);
    const auto base = project(corner);
    for (int i = 0; i < 3; ++i) {
        const auto axis = axes[i];
        const auto tip = project(corner + axis * 2.12f);
        const QLineF shaft(base, tip);
        if (shaft.length() < 3)
            continue;
        const auto direction = (tip - base) / shaft.length();
        const QPointF cross(-direction.y(), direction.x());
        auto ink = cube.axes[i];
        if (view.rotatedVector(-axes[(i+1)%3]).z() <= 0 && view.rotatedVector(-axes[(i+2)%3]).z() <= 0)
            ink.setAlphaF(0.55);
        p.setPen(QPen(ink, 1.5));
        p.drawLine(base, tip);
        p.setBrush(ink);
        p.drawPolygon(QPolygonF{tip, tip - 4*direction + 1.8*cross, tip - 4*direction - 1.8*cross});
    }
}

int OrientationCube::tileAt(QPointF point) const
{
    for (std::size_t i = 0; i < tiles_.size(); ++i)
        if (tiles_[i].polygon.containsPoint(point, Qt::OddEvenFill))
            return int(i);
    return -1;
}

void OrientationCube::hoverAt(QPointF position)
{
    hovered_ = position;
    update();
}

void OrientationCube::mouseMoveEvent(QMouseEvent *event)
{
    const auto position = event->position();
    if (!pressed_ || !event->buttons().testFlag(Qt::LeftButton)) {
        pressed_.reset();
        moving_ = false;
        hoverAt(position);
        return;
    }
    if (!moving_ && (position - pressPosition_).manhattanLength() < QApplication::startDragDistance())
        return;
    moving_ = true;
    const auto delta = position - lastPosition_;
    lastPosition_ = position;
    if (dragged && !delta.isNull())
        dragged(delta);
}

void OrientationCube::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::RightButton) {
        showViews(event->globalPosition().toPoint());
        return;
    }
    const auto at = tileAt(event->position());
    if (event->button() == Qt::LeftButton && at >= 0) {
        pressed_ = sectionPicking_ ? tiles_[at].normal : tiles_[at].direction;
        pressPosition_ = lastPosition_ = event->position();
        moving_ = false;
    }
}

void OrientationCube::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !pressed_)
        return;
    const auto direction = *pressed_;
    const bool snap = !moving_ && rect().contains(event->position().toPoint());
    pressed_.reset();
    moving_ = false;
    hoverAt(event->position());
    if (snap && chosen)
        chosen(direction);
}

void OrientationCube::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Space || event->key() == Qt::Key_Return)
        showViews(mapToGlobal(rect().center()));
    else
        QWidget::keyPressEvent(event);
}

void OrientationCube::leaveEvent(QEvent *)
{
    hovered_.reset();
    update();
}

void OrientationCube::showViews(const QPoint &global)
{
    QMenu menu(this);
    prepareDropdown(menu);
    const auto names = std::array{tr("Right"), tr("Left"), tr("Front"), tr("Back"), tr("Top"), tr("Bottom")};
    const auto add = [&](QMenu &menu, const QString &text, QVector3D direction) {
        menu.addAction(text, this, [this, direction] { if (chosen) chosen(direction); });
    };
    for (std::size_t i = 0; i < faces.size(); ++i)
        add(menu, names[i], faces[i].normal);
    auto *edges = menu.addMenu(tr("45° views"));
    auto *corners = menu.addMenu(tr("Corner views"));
    prepareDropdown(*edges);
    prepareDropdown(*corners);
    for (std::size_t i = 0; i < faces.size(); ++i) {
        for (std::size_t j = i + 1; j < faces.size(); ++j) {
            const auto a = faces[i].normal, b = faces[j].normal;
            if (QVector3D::dotProduct(a, b) != 0)
                continue;
            const auto label = names[i] + QStringLiteral(" / ") + names[j];
            add(*edges, label, a+b);
            for (std::size_t k = j + 1; k < faces.size(); ++k) {
                const auto c = faces[k].normal;
                if (QVector3D::dotProduct(a, c) == 0 && QVector3D::dotProduct(b, c) == 0)
                    add(*corners, label + QStringLiteral(" / ") + names[k], a+b+c);
            }
        }
    }
    menu.exec(global);
}

Dimension::Dimension(QWidget *parent) : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    hide();
}

void Dimension::setData(const Colors &colors, std::vector<Path> paths, std::vector<Marker> markers,
                        std::vector<Label> labels, QRect inspector)
{
    colors_ = colors;
    paths_ = std::move(paths);
    markers_ = std::move(markers);
    labels_ = std::move(labels);
    inspector_ = inspector;
    setVisible(!paths_.empty() || !markers_.empty() || !labels_.empty());
    if (!isHidden())
        update();
}

void Dimension::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    for (const auto &path : paths_) {
        p.setPen(QPen(path.ink.outline, 4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(path.points);
        p.setPen(QPen(path.ink.stroke, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(path.points);
    }
    for (const auto &marker : markers_) {
        if (marker.hover) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(marker.ink.outline, 4));
            p.drawEllipse(marker.position, 4.5, 4.5);
            p.setPen(QPen(marker.ink.stroke, 1.8, Qt::DashLine));
            p.drawEllipse(marker.position, 4.5, 4.5);
        } else {
            p.setBrush(marker.ink.stroke);
            p.setPen(QPen(marker.ink.outline, 1.5));
            p.drawEllipse(marker.position, 3.7, 3.7);
        }
    }
    const auto metrics = p.fontMetrics();
    const int h = metrics.height() + 8;
    std::vector<QRect> occupied{inspector_.adjusted(-4, -4, 4, 4)};
    for (const auto &label : labels_) {
        const auto at = label.position;
        if (!rect().contains(at.toPoint()))
            continue;
        const int w = std::min(width(), metrics.horizontalAdvance(label.text) + 18);
        const int x = std::clamp(qRound(at.x() - w/2.0), 0, std::max(0, width()-w));
        const auto boxAt = [&](int left, double y) {
            return QRect(std::clamp(left, 0, std::max(0, width()-w)),
                         std::clamp(qRound(y), 0, std::max(0, height()-h)), w, h);
        };
        auto box = boxAt(x, at.y() - h - 9);
        if (label.awayFrom) {
            const auto offset = at - *label.awayFrom;
            const auto length = std::hypot(offset.x(), offset.y());
            if (length >= 1) {
                const auto outward = offset / length;
                const auto margin = (w * std::abs(outward.x()) + h * std::abs(outward.y())) * 0.5 + 5;
                const auto center = at + outward * margin;
                box = boxAt(qRound(center.x() - w * 0.5), center.y() - h * 0.5);
            }
        }
        const auto overlaps = [&](const QRect &candidate) {
            return std::ranges::any_of(occupied, [&](const QRect &seen) { return seen.intersects(candidate); });
        };
        if (overlaps(box))
            box = boxAt(x, at.y() + 9);
        if (overlaps(box))
            box = boxAt(inspector_.left() - w - 6, at.y() - h - 9);
        if (overlaps(box))
            continue;
        occupied.push_back(box);
        p.setBrush(colors_.panel);
        p.setPen(colors_.border);
        p.drawRoundedRect(box, 6, 6);
        p.setPen(colors_.text);
        p.drawText(box, Qt::AlignCenter, metrics.elidedText(label.text, Qt::ElideRight, std::max(0, w - 10)));
    }
}
}
