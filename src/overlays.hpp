#pragma once

#include "ui_colors.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QIcon>
#include <QPolygonF>
#include <QPointer>
#include <QProgressBar>
#include <QQuaternion>
#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>
#include <QVariantAnimation>
#include <functional>
#include <optional>
#include <vector>

namespace apium::ui {

enum class Icon { Settings, Globe, Section, Compare, Stats, Measure, Align, Select, Invert, Eye, Hidden, Plus, Trash,
                  Part, Left, Right, Open, Check, Clear, Copy, Export, SolidModel, MeshModel, XrayModel,
                  ChevronDown, More, Calculator, Search };

QIcon icon(Icon shape, const Colors &colors, int size = 24, bool accentWhenChecked = false, int sidePadding = 0);
void prepareDropdown(QWidget &popup);

class ProgressBar final : public QProgressBar {
public:
    enum class Fill { Progress, Bounce };
    explicit ProgressBar(QWidget *parent, Fill fill = Fill::Progress);
    void setProgress(int percent);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    const Fill fill_;
    QElapsedTimer motion_;
    QTimer animation_;
    bool isAnimated() const;
    void updateAnimation();
};

class OverlayComboBox final : public QComboBox {
public:
    using QComboBox::QComboBox;
    ~OverlayComboBox() override;
    void setPopupSearch(const QString &placeholder, const QString &emptyMessage);
    void showPopup() override;
    void hidePopup() override;

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    QPointer<QWidget> popup_;
    QString searchPlaceholder_, emptyMessage_;
};

class SettingsSwitch final : public QCheckBox {
public:
    explicit SettingsSwitch(QWidget *parent = nullptr);

protected:
    bool hitButton(const QPoint &position) const override;
    void paintEvent(QPaintEvent *event) override;

private:
    QVariantAnimation slide_;
    qreal position_ = 0;
};

class OrientationCube final : public QWidget {
    Q_OBJECT
public:
    explicit OrientationCube(QWidget *parent);
    void setOrientation(QQuaternion value);
    void setColors(const Colors &colors);
    void setSectionPicking(bool enabled);
    void retranslate();
    std::function<void(QVector3D)> chosen;
    std::function<void(QPointF)> dragged;

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void leaveEvent(QEvent *) override;

private:
    struct Tile { QPolygonF polygon; QVector3D direction, normal; bool alternate; };
    std::vector<Tile> tiles_;
    QQuaternion orientation_;
    Colors colors_ = dark;
    std::optional<QPointF> hovered_;
    std::optional<QVector3D> pressed_;
    QPointF pressPosition_, lastPosition_;
    bool moving_ = false, sectionPicking_ = false;
    void hoverAt(QPointF position);
    int tileAt(QPointF position) const;
    void showViews(const QPoint &global);
};

class Dimension final : public QWidget {
public:
    explicit Dimension(QWidget *parent);
    struct Path { QPolygonF points; MeasurementInk ink; };
    struct Marker { QPointF position; MeasurementInk ink; bool hover = false; };
    struct Label { QPointF position; QString text; std::optional<QPointF> awayFrom; };
    void setData(const Colors &colors, std::vector<Path> paths, std::vector<Marker> markers, std::vector<Label> labels,
                 QRect inspector);
protected:
    void paintEvent(QPaintEvent *) override;
private:
    Colors colors_ = dark;
    std::vector<Path> paths_;
    std::vector<Marker> markers_;
    std::vector<Label> labels_;
    QRect inspector_;
};
}
