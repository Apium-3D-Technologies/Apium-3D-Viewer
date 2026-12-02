#include "window.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDebug>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QSettings>
#include <QSlider>
#include <QStyleFactory>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

QVector3D direction(float azimuth, float elevation)
{
    const auto yaw = qDegreesToRadians(azimuth);
    const auto pitch = qDegreesToRadians(elevation);
    return {std::cos(yaw) * std::cos(pitch), std::sin(yaw) * std::cos(pitch), std::sin(pitch)};
}

float motion(int frame, int from, int to)
{
    const float t = std::clamp(float(frame - from) / (to - from), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

class Showcase {
public:
    explicit Showcase(apium::ViewerWindow &window, QDir output)
        : window_(window), output_(std::move(output)),
          view_(control<apium::Viewport>("viewport"))
    {
        view_->graphicsFailed = [this] { graphicsFailed_ = true; };
    }

    ~Showcase() { view_->graphicsFailed = {}; }

    void record(const QString &step, const QString &obj)
    {
        qInfo("Recording the STEP model");
        load({step});
        capture(85, [this](int frame) {
            if (frame == 30)
                control<QToolButton>("meshDisplay")->click();
            if (frame == 60)
                control<QToolButton>("xrayDisplay")->click();
            const auto t = motion(frame, 3, 81);
            view_->orient(0, direction(-135 + 360 * t, 44 + 10 * std::sin(2 * std::numbers::pi_v<float> * t)));
        });

        qInfo("Recording the OBJ model and section");
        control<QToolButton>("solidDisplay")->click();
        load({obj});
        auto *section = control<QToolButton>("sectionTool");
        auto *offset = control<QSlider>("sectionOffset");
        capture(51, [this, section, offset](int frame) {
            if (frame == 8) {
                section->click();
                waitFor([this] {
                    return view_->faceTargetAt(0, {{180,40,100}, {0,0,-1}}).has_value();
                }, "Could not render the selectable planes on the pipe.");
            }
            if (frame == 16) {
                control<QToolButton>("XZ")->click();
                QApplication::processEvents();
                const auto *viewport = control<QScrollArea>("inspector")->viewport();
                if (!viewport->rect().contains(QRect(offset->mapTo(viewport, QPoint{}), offset->size())))
                    throw std::runtime_error("The section offset slider is clipped.");
            }
            if (frame >= 16)
                offset->setValue(qRound(50 + 550 * motion(frame, 16, 45)));
            view_->orient(0, direction(-35 - 75 * motion(frame, 0, 50), 22));
        });
        control<QToolButton>("clearSection")->click();
        if (section->isChecked() || view_->clipPlane(0))
            throw std::runtime_error("The section is still active after closing the panel.");

        qInfo("Recording Compare and model statistics");
        load({step, obj});
        auto *stats = control<QToolButton>("statsTool");
        capture(59, [this, stats](int frame) {
            const auto t = motion(frame, 3, 55);
            const auto towardViewer = direction(-135 + 155 * t, 50 - 21 * t);
            view_->orient(0, towardViewer);
            view_->orient(1, towardViewer);
            if (frame == 16) {
                if (!stats->isChecked())
                    stats->click();
                waitFor([this] {
                    return control<QLabel>("statsBounds")->isVisible() && control<QLabel>("statsBoundsB")->isVisible();
                }, "Both Compare statistics panels must contain model data.", 60000);
            }
        });
        control<QToolButton>("compareTool")->click();

        qInfo("Recording upper and lower OBJ diameters");
        load({obj});
        const auto home = view_->orientation(0).rotatedVector({0, 0, 1});
        auto *measure = control<QToolButton>("measureTool");
        measure->click();
        auto *filter = control<QComboBox>("measurementFilter");
        filter->setCurrentIndex(filter->findData(int(apium::MeasureFilter::ThreePointCircle)));
        auto *precision = control<QComboBox>("measurementDecimals");
        precision->setCurrentIndex(precision->findData(2));
        capture(85, [this, filter](int frame) {
            if (frame <= 10)
                view_->orient(0, direction(-90, 33 + 57 * motion(frame, 0, 10)));
            if (frame == 13 || frame == 18 || frame == 23)
                pickRimPoint({180.00024f, 39.99822f, 69.25f}, 10.04f, (frame - 13) / 5);
            if (frame == 43) {
                control<QToolButton>("clearMeasurement")->click();
                filter->setCurrentIndex(filter->findData(int(apium::MeasureFilter::Circle)));
            }
            if (frame >= 43 && frame <= 60)
                view_->orient(0, direction(-90, 90 - 180 * motion(frame, 43, 60)));
            if (frame == 68)
                pickCircleFeature({200.00024f, 50.02822f, 0});
        });
        view_->setFocus(Qt::OtherFocusReason);
        QKeyEvent dismiss(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(view_, &dismiss);
        if (measure->isChecked())
            throw std::runtime_error("The measurement tool did not close.");
        const auto yaw = qRadiansToDegrees(std::atan2(home.y(), home.x()));
        const auto pitch = qRadiansToDegrees(std::atan2(home.z(), std::hypot(home.x(), home.y())));
        capture(10, [this, yaw, pitch](int frame) {
            const auto t = motion(frame, -1, 10);
            view_->orient(0, direction(std::lerp(-90.f, yaw, t), std::lerp(-90.f, pitch, t)));
        });
        view_->fit(0);
        capture(5, [](int) {});
        recordSettings();
    }

private:
    apium::ViewerWindow &window_;
    QDir output_;
    apium::Viewport *view_;
    int index_ = 0;
    bool graphicsFailed_ = false;

    template <class Widget>
    Widget *control(const char *name) const
    {
        // Viewport inherits QRhiWidget's meta-object without declaring its own.
        auto *widget = dynamic_cast<Widget *>(window_.findChild<QWidget *>(QString::fromLatin1(name)));
        if (!widget)
            throw std::runtime_error(std::string("Missing viewer control: ") + name);
        return widget;
    }

    void checkWindow() const
    {
        if (graphicsFailed_)
            throw std::runtime_error("The viewer could not start the graphics renderer.");
        if (!window_.isVisible())
            throw std::runtime_error("The viewer window was closed.");
    }

    template <class Ready>
    void waitFor(Ready ready, const char *message, int timeout = 10000) const
    {
        QEventLoop loop;
        QTimer poll;
        QTimer deadline;
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (ready() || graphicsFailed_ || !window_.isVisible())
                loop.quit();
        });
        QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
        poll.start(10);
        deadline.start(timeout);
        if (!ready())
            loop.exec();
        checkWindow();
        if (!ready())
            throw std::runtime_error(message);
    }

    void clickMeasurement(QVector3D point)
    {
        const auto pixel = view_->project(0, point);
        if (!view_->rect().contains(pixel.toPoint()))
            throw std::runtime_error("The OBJ rim is outside the viewport.");
        for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent click(type, pixel, view_->mapToGlobal(pixel), Qt::LeftButton,
                              type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(view_, &click);
        }
    }

    void finishDiameter(const char *label, const char *error)
    {
        const auto *value = control<QLabel>("measurementValue");
        auto *finish = control<QToolButton>("finishMeasurement");
        waitFor([&] { return finish->isEnabled() && value->isVisible()
                && value->text().startsWith(QStringLiteral("Diameter")); }, error);
        auto reading = value->text().section(QLatin1Char('\n'), 0, 0).mid(QStringLiteral("Diameter").size()).trimmed();
        const bool assumedUnit = reading.endsWith(QLatin1Char('*'));
        if (assumedUnit)
            reading.chop(1);
        reading.replace(QChar(0x2248), QStringLiteral("approx."));
        reading.remove(QChar(0x2300));
        qInfo().noquote() << QString::fromLatin1(label) + QStringLiteral(": ") + reading.simplified()
            + (assumedUnit ? QStringLiteral(" (assumed source unit)") : QString());
        finish->click();
    }

    void pickRimPoint(QVector3D center, float radius, int point)
    {
        // Pick three points just outside the inner rim, through the viewer's normal hit testing.
        const auto angle = qDegreesToRadians(90.0f + 120.0f * point);
        clickMeasurement(center + radius * QVector3D(std::cos(angle), std::sin(angle), 0));
        const auto *target = control<QLabel>("measurementTarget");
        if (point < 2) {
            const auto prompt = QStringLiteral("Select circle point %1 of 3").arg(point + 2);
            waitFor([&] { return target->text() == prompt; }, "Could not pick the OBJ rim point.");
        } else {
            finishDiameter("Upper diameter (3-point circle)", "The viewer did not produce the three-point diameter.");
        }
    }

    void pickCircleFeature(QVector3D rim)
    {
        const auto *filter = control<QComboBox>("measurementFilter");
        if (filter->currentData().toInt() != int(apium::MeasureFilter::Circle))
            throw std::runtime_error("The second OBJ diameter requires the Circle feature filter.");
        clickMeasurement(rim);
        finishDiameter("Lower diameter (Circle feature)", "The viewer did not detect the lower OBJ circle from one rim click.");
    }

    void recordSettings()
    {
        qInfo("Recording Settings and the language menu");
        control<QToolButton>("settingsTool")->click();
        capture(30, [](int) {});

        // The native menu has its own window and runs a nested event loop.
        QTimer captureMenu;
        captureMenu.setSingleShot(true);
        std::exception_ptr error;
        QObject::connect(&captureMenu, &QTimer::timeout, &window_, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            try {
                if (!menu || !menu->isVisible())
                    throw std::runtime_error("The language menu did not open.");
                capture(20, [](int) {}, menu);
            } catch (...) {
                error = std::current_exception();
            }
            if (menu)
                menu->close();
        });
        captureMenu.start(0);
        control<QComboBox>("languageSetting")->showPopup();
        if (error)
            std::rethrow_exception(error);
        if (captureMenu.isActive())
            throw std::runtime_error("The language menu was closed before capture.");
        control<QToolButton>("settingsClose")->click();
        capture(5, [](int) {});
    }

    void load(const QStringList &paths)
    {
        QEventLoop loop;
        QTimer poll;
        QTimer deadline;
        std::array<bool, 2> presented{};
        QString error;
        QObject::connect(&window_, &apium::ViewerWindow::modelFramePresented, &loop,
            [&](int side, const QString &path) {
                if (side < paths.size() && paths[side] == path) {
                    presented[side] = true;
                    if (paths.size() == 1 || (presented[0] && presented[1]))
                        loop.quit();
                }
            });
        QObject::connect(&window_, &apium::ViewerWindow::modelLoadFailed, &loop,
            [&](int, const QString &, const QString &message) {
                error = message;
                loop.quit();
            });
        QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (graphicsFailed_ || !window_.isVisible())
                loop.quit();
        });

        window_.openFiles(paths);
        deadline.start(60000);
        poll.start(50);
        loop.exec();
        checkWindow();
        if (!error.isEmpty())
            throw std::runtime_error(error.toStdString());
        if (!presented[0] || (paths.size() == 2 && !presented[1]))
            throw std::runtime_error("Timed out waiting for the models to render.");
    }

    template <class Update>
    void capture(int frameCount, Update update, QWidget *popup = nullptr)
    {
        for (int frame = 0; frame < frameCount; ++frame) {
            update(frame);
            QApplication::processEvents();
            checkWindow();
            auto image = window_.grab();
            const auto filename = QStringLiteral("frame-%1.png").arg(++index_, 3, 10, QLatin1Char('0'));
            if (image.isNull())
                throw std::runtime_error("The viewer capture is empty.");
            if (popup) {
                QPainter painter(&image);
                painter.drawPixmap(popup->mapToGlobal(QPoint{}) - window_.mapToGlobal(QPoint{}), popup->grab());
            }
            if (!image.save(output_.filePath(filename), "PNG", 90))
                throw std::runtime_error("Could not save " + filename.toStdString());
        }
    }
};

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 4) {
        qCritical("Usage: apium-showcase <example.step> <example.obj> <frames-directory>");
        return 1;
    }
    const QTemporaryDir settings;
    const QDir output(args[3]);
    if (!settings.isValid() || !output.exists()) {
        qCritical("The settings or frame directory is unavailable.");
        return 1;
    }
    app.setOrganizationName(QStringLiteral("Apium"));
    app.setApplicationName(QStringLiteral("Showcase"));
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QSettings().setValue(QStringLiteral("resolution"), 2);
    QSettings().setValue(QStringLiteral("languageMode"), QStringLiteral("en"));
    QSettings().setValue(QStringLiteral("theme"), QStringLiteral("dark"));
    QSettings().setValue(QStringLiteral("shownSlicers"), QStringList{QStringLiteral("orca"), QStringLiteral("prusa")});
    QSettings().setValue(QStringLiteral("defaultUnit"), QStringLiteral("mm"));

    QElapsedTimer start;
    start.start();
    try {
        apium::ViewerWindow window(start, {});
        Showcase showcase(window, output);
        window.showMaximized();
        QApplication::processEvents();
        const auto maximizedSize = window.size();
        window.showNormal();
        window.resize(maximizedSize * 0.75);
        QApplication::processEvents();
        qInfo("Capture window: %d x %d (maximized: %d x %d)", window.width(), window.height(),
              maximizedSize.width(), maximizedSize.height());
        showcase.record(QFileInfo(args[1]).absoluteFilePath(), QFileInfo(args[2]).absoluteFilePath());
    } catch (const std::exception &error) {
        qCritical("%s", error.what());
        return 1;
    }
}
