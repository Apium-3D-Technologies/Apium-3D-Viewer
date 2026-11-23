#include "window.hpp"

#include <QApplication>
#include <QDebug>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibraryInfo>
#include <QLocale>
#include <QMimeData>
#include <QPalette>
#include <QSaveFile>
#include <QShortcut>
#include <QStandardPaths>
#include <QThread>
#include <QUrl>
#include <algorithm>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace apium {
namespace {
double p95(std::vector<double> times)
{
    if (times.empty())
        return 0;
    std::ranges::sort(times);
    return times[(times.size() * 95 + 99) / 100 - 1];
}

qint64 peakResidentBytes()
{
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS counters{};
    return K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))
        ? qint64(counters.PeakWorkingSetSize) : 0;
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0)
        return 0;
#ifdef Q_OS_MACOS
    return usage.ru_maxrss;
#else
    return qint64(usage.ru_maxrss) * 1024;
#endif
#endif
}

QStringList paths(const QMimeData &data)
{
    QStringList list;
    for (const auto &url : data.urls())
        if (url.isLocalFile())
            list.push_back(url.toLocalFile());
    return list;
}
}

ViewerWindow::ViewerWindow(QElapsedTimer started, QString report)
    : started_(started), report_(std::move(report))
{
    setWindowTitle(QStringLiteral("Apium 3D Viewer"));
    resize(1080, 730);
    setMinimumSize(600, 390);
    setAcceptDrops(true);
    workers_.setMaxThreadCount(std::clamp(QThread::idealThreadCount() / 2, 2, 4));
    buildUi();
    setTheme(settings_.value(QStringLiteral("theme"), QStringLiteral("dark")).toString() != QStringLiteral("light"));
    setLanguage(settings_.value(QStringLiteral("language"), QStringLiteral("en")).toString());
    mouse_ = new SpaceMouse(this);
    mouse_->motion = [this](auto translation, auto rotation) { view_->setSpaceMouseMotion(translation, rotation); };
    mouse_->button = [this](int button) { if (button == 0 || button == 1) view_->fit(view_->activeSide()); };
    reportTimer_.setSingleShot(true);
    connect(&reportTimer_, &QTimer::timeout, this, &ViewerWindow::writeReport);
    for (int side = 0; side < 2; ++side) {
        auto &timer = documents_[side].refinementTimer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, this, [this, side] { applyRefinement(side); });
    }
}

ViewerWindow::~ViewerWindow()
{
    writeReport();
    for (auto &document : documents_)
        if (document.cancel)
            *document.cancel = true;
    workers_.clear();
    workers_.waitForDone();
    qApp->removeTranslator(&translator_);
    qApp->removeTranslator(&qtTranslator_);
}

void ViewerWindow::buildUi()
{
    view_ = new Viewport(!report_.isEmpty());
    auto *container = QWidget::createWindowContainer(view_, this);
    container->setFocusPolicy(Qt::StrongFocus);
    setCentralWidget(container);

    new QShortcut(QKeySequence::Open, this, [this] { chooseFile(view_->activeSide()); });
    new QShortcut(QKeySequence(Qt::Key_F), this, [this] { view_->fit(view_->activeSide()); });
    view_->faceRequested = [this](int side, Ray ray, bool commit) { requestPick(side, ray, commit); };
    view_->hoverEnded = [this](int side) { clearHover(side); };
    view_->presented = [this](int side, double ms, double upload, double gpu, double setup) {
        presented(side, ms, upload, gpu, setup);
    };
    view_->graphicsFailed = [this] { qWarning("The graphics device could not be initialized."); };
    view_->filesDropped = [this](int side, const QStringList &files) {
        if (files.size() == 1)
            open(side, files.front());
        else
            openFiles(files);
    };
    for (int i = 0; i < 2; ++i) {
        auto &doc = documents_[i];
        doc.contourTimer.setSingleShot(true);
        doc.contourTimer.setInterval(85);
        connect(&doc.contourTimer, &QTimer::timeout, this, [this, i] { computeCut(i); });
        doc.pickTimer.setSingleShot(true);
        doc.pickTimer.setInterval(35);
        connect(&doc.pickTimer, &QTimer::timeout, this, [this, i] { computePick(i); });
    }
}

void ViewerWindow::setLanguage(const QString &code)
{
    qApp->removeTranslator(&translator_);
    qApp->removeTranslator(&qtTranslator_);
    if (code != QStringLiteral("en")) {
        if (translator_.load(QStringLiteral(":/i18n/apium_") + code))
            qApp->installTranslator(&translator_);
        if (qtTranslator_.load(QLocale(code), QStringLiteral("qtbase"), QStringLiteral("_"),
                               QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
            qApp->installTranslator(&qtTranslator_);
    }
    QLocale::setDefault(QLocale(code));
    settings_.setValue(QStringLiteral("language"), code);
}

void ViewerWindow::setTheme(bool dark)
{
    settings_.setValue(QStringLiteral("theme"), dark ? QStringLiteral("dark") : QStringLiteral("light"));
    const QColor text(dark ? "#ECEEF2" : "#24272C");
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(dark ? "#27292E" : "#F5F6F8"));
    palette.setColor(QPalette::Base, QColor(dark ? "#202126" : "#FFFFFF"));
    palette.setColor(QPalette::AlternateBase, QColor(dark ? "#2E3137" : "#EDF0F4"));
    palette.setColor(QPalette::Button, QColor(dark ? "#353941" : "#E9ECF1"));
    palette.setColor(QPalette::WindowText, text);
    palette.setColor(QPalette::Text, text);
    palette.setColor(QPalette::ButtonText, text);
    palette.setColor(QPalette::ToolTipBase, QColor(dark ? "#30333A" : "#FFFFFF"));
    palette.setColor(QPalette::ToolTipText, text);
    palette.setColor(QPalette::Highlight, QColor(dark ? "#3976BD" : "#275F9E"));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        palette.setColor(QPalette::Disabled, role, QColor(dark ? "#858992" : "#777C85"));
    qApp->setPalette(palette);
    view_->setBackground(dark ? QColor(32, 32, 32) : QColor(Qt::white));
}

void ViewerWindow::chooseFile(int side)
{
    const auto directory = settings_.value(QStringLiteral("lastDirectory"),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString();
    const auto path = QFileDialog::getOpenFileName(this, tr("Open model"), directory,
        tr("3D models") + QStringLiteral(" (") + modelFilePatterns() + QLatin1Char(')'), nullptr,
        QFileDialog::DontUseNativeDialog);
    if (!path.isEmpty())
        open(side, path);
}

void ViewerWindow::openFiles(const QStringList &files)
{
    if (files.size() > 2) {
        qWarning("Choose one model or two models to compare.");
        return;
    }
    if (!files.isEmpty())
        open(0, files[0]);
    if (files.size() == 2)
        open(1, files[1]);
}
void ViewerWindow::openSystemFile(const QString &path) { open(0, path); }

void ViewerWindow::open(int side, const QString &path)
{
    if (side == 1)
        setSplit(true);
    auto &doc = documents_[side];
    if (doc.cancel)
        *doc.cancel = true;
    const auto token = doc.cancel = std::make_shared<std::atomic_bool>(false);
    doc.pendingPath = QFileInfo(path).absoluteFilePath();
    doc.firstFrame = false;
    doc.displayingLoad = false;
    doc.firstFrameMs = 0;
    doc.processFrameMs = 0;
    doc.frameTimes.clear();
    doc.gpuTimes.clear();
    doc.refinementTimer.stop();
    doc.refinement.reset();
    doc.loadClock.start();
    workers_.start([this, side, token, path = doc.pendingPath] {
        loadModel(path, token, [this, side, token](LoadResult result) {
            if (!*token)
                QMetaObject::invokeMethod(this, [this, side, token, result = std::move(result)]() mutable {
                    applyLoad(side, token, std::move(result));
                }, Qt::QueuedConnection);
        });
    });
}

void ViewerWindow::applyLoad(int side, const Cancel &token, LoadResult result)
{
    auto &doc = documents_[side];
    if (doc.cancel != token || *token)
        return;
    if (!result.scene) {
        const auto file = QFileInfo(doc.pendingPath).fileName();
        QString error;
        switch (result.error) {
        case Error::Unsupported: error = tr("Unsupported file type: %1").arg(file); break;
        case Error::Unreadable: error = tr("Could not open %1.").arg(file); break;
        case Error::Empty: error = tr("%1 contains no displayable geometry.").arg(file); break;
        default: error = tr("Could not read model data in %1.").arg(file); break;
        }
        qWarning().noquote() << error;
        return;
    }
    const bool keepCamera = doc.displayingLoad && !result.preview;
    if (keepCamera && (split_ || side == 0) && (!doc.firstFrame || view_->isNavigating())) {
        doc.refinement = std::move(result.scene);
        if (doc.firstFrame)
            doc.refinementTimer.start(150);
        return;
    }
    doc.scene = std::move(result.scene);
    doc.displayingLoad = true;
    doc.path = doc.pendingPath;
    if (!keepCamera) {
        settings_.setValue(QStringLiteral("lastDirectory"), QFileInfo(doc.path).absolutePath());
        doc.importMs = doc.scene->importMs;
        doc.tessellationMs = doc.scene->tessellationMs;
        clearCut(side);
    }
    view_->setScene(side, doc.scene, keepCamera);
    if (keepCamera && doc.basePlane)
        updateCut(side);
}

void ViewerWindow::applyRefinement(int side)
{
    auto &doc = documents_[side];
    if (doc.refinement)
        applyLoad(side, doc.cancel, {std::move(doc.refinement)});
}

void ViewerWindow::setSplit(bool value)
{
    split_ = value;
    view_->setSplit(value);
    if (!value)
        applyRefinement(1);
}

std::optional<Plane> ViewerWindow::currentPlane(int side) const
{
    const auto &doc = documents_[side];
    auto plane = doc.basePlane;
    if (plane && doc.scene) {
        plane->point += plane->normal * (doc.scene->bounds.radius() * doc.offset / 1000.0f);
        if (doc.flipped)
            plane->normal = -plane->normal;
    }
    return plane;
}

void ViewerWindow::clearCut(int side)
{
    auto &doc = documents_[side];
    doc.basePlane.reset();
    doc.offset = 0;
    doc.flipped = false;
    ++doc.cutVersion;
    doc.contourTimer.stop();
    doc.cutPending = false;
    clearHover(side);
    view_->setClip(side, {});
    view_->setContour(side, {});
}

void ViewerWindow::axisCut(int axis)
{
    const int side = view_->activeSide();
    auto &doc = documents_[side];
    if (!doc.scene)
        return;
    setPicking(false);
    QVector3D normal;
    normal[axis] = 1;
    doc.basePlane = Plane{doc.scene->bounds.center(), normal};
    doc.offset = 0;
    doc.flipped = false;
    updateCut(side);
}

void ViewerWindow::updateCut(int side)
{
    auto &doc = documents_[side];
    ++doc.cutVersion;
    view_->setClip(side, currentPlane(side));
    view_->setContour(side, {});
    doc.contourTimer.start();
}

void ViewerWindow::computeCut(int side)
{
    auto &doc = documents_[side];
    const auto plane = currentPlane(side);
    if (!plane || !doc.scene)
        return;
    if (doc.cutRunning) {
        doc.cutPending = true;
        return;
    }
    doc.cutRunning = true;
    doc.cutPending = false;
    workers_.start([this, side, scene = doc.scene, plane = *plane, version = doc.cutVersion] {
        auto lines = section(*scene, plane);
        QMetaObject::invokeMethod(this, [this, side, version, lines = std::move(lines)]() mutable {
            auto &doc = documents_[side];
            doc.cutRunning = false;
            if (doc.cutVersion == version)
                view_->setContour(side, std::move(lines));
            if (doc.cutPending)
                computeCut(side);
        }, Qt::QueuedConnection);
    });
}

void ViewerWindow::setPicking(bool value)
{
    picking_ = value;
    view_->setPicking(value);
    if (!value)
        for (int i = 0; i < 2; ++i)
            clearHover(i);
}

void ViewerWindow::clearHover(int side)
{
    auto &doc = documents_[side];
    ++doc.pickVersion;
    doc.pendingPick.reset();
    view_->setHover(side, {});
}

void ViewerWindow::requestPick(int side, Ray ray, bool commit)
{
    auto &doc = documents_[side];
    if (!picking_ || !doc.scene || (!commit && (doc.pickCommitting || (doc.pendingPick && doc.pendingPick->commit))))
        return;
    doc.pendingPick = PickRequest{ray, commit, ++doc.pickVersion};
    if (commit)
        computePick(side);
    else if (!doc.pickTimer.isActive())
        doc.pickTimer.start();
}

void ViewerWindow::computePick(int side)
{
    auto &doc = documents_[side];
    if (!picking_ || !doc.pendingPick || doc.pickRunning || !doc.scene)
        return;
    const auto request = *doc.pendingPick;
    doc.pendingPick.reset();
    doc.pickRunning = true;
    doc.pickCommitting = request.commit;
    const auto plane = currentPlane(side);
    workers_.start([this, side, scene = doc.scene, request, plane] {
        auto result = pickFace(*scene, request.ray.origin, request.ray.direction, plane);
        QMetaObject::invokeMethod(this, [this, side, request, scene, result = std::move(result)]() mutable {
            auto &doc = documents_[side];
            doc.pickRunning = false;
            doc.pickCommitting = false;
            if (picking_ && doc.scene == scene && request.version == doc.pickVersion) {
                if (request.commit && result) {
                    doc.basePlane = result->plane;
                    doc.offset = 0;
                    doc.flipped = false;
                    setPicking(false);
                    updateCut(side);
                } else if (result) {
                    view_->setHover(side, std::move(result->outline));
                } else {
                    view_->setHover(side, {});
                }
            }
            if (doc.pendingPick)
                computePick(side);
        }, Qt::QueuedConnection);
    });
}

void ViewerWindow::presented(int side, double submitMs, double uploadMs, double gpuMs, double gpuSetupMs)
{
    auto &doc = documents_[side];
    if (!doc.displayingLoad)
        return;
    if (!report_.isEmpty() && doc.frameTimes.size() < 240)
        doc.frameTimes.push_back(submitMs);
    if (gpuMs > 0 && doc.gpuTimes.size() < 240)
        doc.gpuTimes.push_back(gpuMs);
    if (doc.firstFrame)
        return;
    doc.firstFrame = true;
    doc.firstFrameMs = doc.loadClock.nsecsElapsed() / 1e6;
    doc.processFrameMs = started_.nsecsElapsed() / 1e6;
    doc.uploadMs = uploadMs;
    doc.gpuSetupMs = gpuSetupMs;
    if (!report_.isEmpty())
        reportTimer_.start(0);
    if (!mouseStarted_) {
        mouseStarted_ = true;
        QTimer::singleShot(0, this, [this] { mouse_->start(winId()); });
    }
    if (doc.refinement)
        doc.refinementTimer.start(0);
}

void ViewerWindow::writeReport() const
{
    if (report_.isEmpty())
        return;
    QJsonArray models;
    for (const auto &doc : documents_) {
        if (!doc.firstFrame)
            continue;
        models.append(QJsonObject{{QStringLiteral("path"), doc.path},
                                  {QStringLiteral("processToFirstPresentMs"), doc.processFrameMs},
                                  {QStringLiteral("openToFirstPresentMs"), doc.firstFrameMs},
                                  {QStringLiteral("importMs"), doc.importMs},
                                  {QStringLiteral("tessellationMs"), doc.tessellationMs},
                                  {QStringLiteral("uploadPreparationMs"), doc.uploadMs},
                                  {QStringLiteral("graphicsSetupMs"), doc.gpuSetupMs},
                                  {QStringLiteral("submitP95Ms"), p95(doc.frameTimes)},
                                  {QStringLiteral("gpuP95Ms"), p95(doc.gpuTimes)},
                                  {QStringLiteral("frameSamples"), int(doc.frameTimes.size())}});
    }
    QSaveFile file(report_);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(QJsonObject{{QStringLiteral("models"), models},
            {QStringLiteral("peakResidentBytes"), peakResidentBytes()}}).toJson());
        file.commit();
    }
}

void ViewerWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (!paths(*event->mimeData()).isEmpty())
        event->acceptProposedAction();
}
void ViewerWindow::dropEvent(QDropEvent *event)
{
    const auto files = paths(*event->mimeData());
    if (files.isEmpty())
        return;
    if (files.size() == 1)
        open(view_->activeSide(), files[0]);
    else
        openFiles(files);
    event->acceptProposedAction();
}

}
