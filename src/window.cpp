#include "window.hpp"
#include "export.hpp"
#include "overlays.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDebug>
#include <QDir>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFrame>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibraryInfo>
#include <QLocale>
#include <QMessageBox>
#include <QMenu>
#include <QMimeData>
#include <QSaveFile>
#include <QShortcut>
#include <QStandardPaths>
#include <QStyleHints>
#if defined(Q_OS_LINUX)
#include <private/qguiapplication_p.h>
#include <qpa/qplatformdialoghelper.h>
#include <qpa/qplatformtheme.h>
#endif
#include <QToolButton>
#include <QThread>
#include <QUrl>
#include <algorithm>
#include <cmath>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace apium {
namespace {
const std::array themeKeys{QStringLiteral("dark"), QStringLiteral("light"), QStringLiteral("system")};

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
        list.push_back(url.toLocalFile());
    return list;
}

bool nativeFileDialogAvailable()
{
#if defined(Q_OS_LINUX)
    const auto *theme = QGuiApplicationPrivate::platformTheme();
    return theme->usePlatformNativeDialog(QPlatformTheme::FileDialog)
        && std::unique_ptr<QPlatformDialogHelper>(theme->createPlatformDialogHelper(QPlatformTheme::FileDialog));
#else
    return true;
#endif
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
    defaultUnit_ = settings_.value(QStringLiteral("defaultUnit")).toString();
    resolution_ = Resolution(std::clamp(settings_.value(QStringLiteral("resolution"), 0).toInt(), 0, 2));
    decimalPlaces_ = std::clamp(settings_.value(QStringLiteral("decimalPlaces"), 3).toInt(), 0, maxDecimalPlaces);
    defaultDisplay_ = Display(std::clamp(settings_.value(QStringLiteral("displayMode"), 0).toInt(), 0, 2));
    const auto surfaceColor = QColor::fromString(settings_.value(QStringLiteral("defaultSurfaceColor")).toString());
    if (surfaceColor.isValid())
        defaultSurfaceColor_ = QColor::fromRgb(surfaceColor.rgb());
    buildUi();
    setDisplay(defaultDisplay_);
    resolutionTimer_.setSingleShot(true);
    resolutionTimer_.setInterval(150);
    connect(&resolutionTimer_, &QTimer::timeout, this, [this] {
        if (view_->isNavigating())
            resolutionTimer_.start();
        else
            view_->setRenderScale(1.0f);
    });
    updateRenderResolution();
    const auto theme = std::ranges::find(themeKeys, settings_.value(QStringLiteral("theme")).toString());
    setTheme(theme == themeKeys.end() ? Theme::Dark : Theme(theme - themeKeys.begin()));
    connect(QApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        if (themeMode_ == Theme::System)
            applyTheme();
    });
    const auto previousLanguage = settings_.value(QStringLiteral("language")).toString();
    // Older versions saved English on startup even when no language was chosen.
    const auto defaultLanguage = previousLanguage.isEmpty() || previousLanguage == QStringLiteral("en")
        ? QStringLiteral("system") : previousLanguage;
    setLanguage(settings_.value(QStringLiteral("languageMode"), defaultLanguage).toString());
    mouse_ = new SpaceMouse(this);
    mouse_->motion = [this](auto translation, auto rotation) { view_->queueSpaceMouseMotion(translation, rotation); };
    mouse_->button = [this](int button) { view_->queueSpaceMouseButton(button); };
    mouse_->motionCancelled = [this] { view_->clearSpaceMouseMotion(); };
    applySpaceMouseSettings();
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
    stage_ = new QWidget(this);
    stage_->setObjectName(QStringLiteral("stage"));
    setCentralWidget(stage_);
    view_ = new Viewport(!report_.isEmpty());
    view_->setDefaultSurfaceColor(defaultSurfaceColor_);
    view_->setParent(stage_);
    view_->setObjectName(QStringLiteral("viewport"));
    view_->setFocusPolicy(Qt::StrongFocus);
    overlayLayoutTimer_.setSingleShot(true);
    connect(&overlayLayoutTimer_, &QTimer::timeout, this, &ViewerWindow::layoutOverlays);
    buildOverlays();
    stage_->installEventFilter(this);

    new QShortcut(QKeySequence::Open, this, [this] { chooseFile(view_->activeSide()); });
    new QShortcut(QKeySequence(Qt::Key_F), this, [this] { view_->fit(view_->activeSide()); });
    const std::array views{
        QVector3D{}, QVector3D{0,-1,0}, QVector3D{0,1,0}, QVector3D{-1,0,0}, QVector3D{1,0,0},
        QVector3D{0,0,1}, QVector3D{0,0,-1}, QVector3D{1,-1,1}, QVector3D{-1,1,1}, QVector3D{1,1,1}
    };
    for (std::size_t i = 0; i < views.size(); ++i) {
        const auto key = Qt::Key(Qt::Key_0 + i);
        auto *shortcut = new QShortcut(this);
        shortcut->setKeys({QKeySequence(key), QKeySequence(QKeyCombination(Qt::KeypadModifier, key))});
        connect(shortcut, &QShortcut::activated, this, [this, direction = views[i]] {
            if (direction.isNull())
                view_->fit(view_->activeSide(), true);
            else
                view_->orientActive(direction);
        });
    }
    new QShortcut(QKeySequence(Qt::Key_Escape), this, [this] {
        if (settingsOpen_) {
            setSettingsOpen(false);
        } else if (pendingModelAction_) {
            pendingModelAction_.reset();
            refreshUi();
        } else if (panel_ == Panel::Measure && measurementPending(view_->activeSide())) {
            resetMeasurement(view_->activeSide());
            refreshUi();
        } else if (panel_ == Panel::Measure && split_ && measurementPending(1 - view_->activeSide())) {
            return;
        } else if (pick_ == Pick::Section || pick_ == Pick::Align) {
            setPick(Pick::None);
        } else {
            setPanel(Panel::None);
        }
    });
    view_->activated = [this](int) {
        cube_->setOrientation(view_->orientation(view_->activeSide()));
        if (panel_ == Panel::Stats)
            computeStats(view_->activeSide());
        refreshUi();
    };
    view_->cameraUpdated = [this] {
        cube_->setOrientation(view_->orientation(view_->activeSide()));
        if (pick_ == Pick::Measure) {
            for (int side = 0; side < (split_ ? 2 : 1); ++side) {
                auto &state = documents_[side].measure;
                const auto projection = view_->paneProjection(side);
                if (state.projection != projection) {
                    state.projection = projection;
                    invalidatePick(side);
                }
            }
        }
        refreshDimensions();
    };
    view_->faceRequested = [this](int side, Ray ray, bool commit) { requestPick(side, ray, commit); };
    view_->hoverEnded = [this](int side) { clearHover(side); };
    view_->presented = [this](int side, double ms, double upload, double gpu, double setup) {
        presented(side, ms, upload, gpu, setup);
    };
    view_->graphicsFailed = [this] { showNotice(tr("Could not start the graphics renderer.")); };
    view_->filesDropped = [this](int side, const QStringList &files) { handleFiles(side, files); };
    view_->setLinked(settings_.value(QStringLiteral("linkedCameras"), true).toBool());
    cube_->setOrientation(view_->orientation(0));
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

QString ViewerWindow::matchingLanguage(const QStringList &preferences) const
{
    for (const auto &preference : preferences) {
        const QLocale requested(preference);
        for (int i = 0; i < locale_->count(); ++i) {
            const auto code = locale_->itemData(i).toString();
            if (code == QStringLiteral("system"))
                continue;
            const QLocale available(code);
            if (requested.language() == available.language() && requested.script() == available.script())
                return code;
        }
    }
    return QStringLiteral("en");
}

void ViewerWindow::setLanguage(const QString &mode)
{
    const bool followSystem = mode == QStringLiteral("system");
    const auto code = matchingLanguage(followSystem ? QLocale::system().uiLanguages() : QStringList{mode});
    language_ = followSystem ? mode : code;
    qApp->removeTranslator(&translator_);
    qApp->removeTranslator(&qtTranslator_);
    if (code != QStringLiteral("en")) {
        if (translator_.load(QStringLiteral(":/i18n/apium_") + code))
            qApp->installTranslator(&translator_);
        if (qtTranslator_.load(QLocale(code), QStringLiteral("qtbase"), QStringLiteral("_"),
                               QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
            qApp->installTranslator(&qtTranslator_);
    }
    const QLocale locale(code);
    QLocale::setDefault(locale);
    qApp->setLayoutDirection(locale.textDirection());
    translateUi();
}

void ViewerWindow::setTheme(Theme theme)
{
    themeMode_ = theme;
    settings_.setValue(QStringLiteral("theme"), themeKeys[std::size_t(theme)]);
    applyTheme();
}

void ViewerWindow::applyTheme()
{
    const bool dark = themeMode_ == Theme::Dark || (themeMode_ == Theme::System
        && QApplication::styleHints()->colorScheme() != Qt::ColorScheme::Light);
    colors_ = dark ? ui::dark : ui::light;
    styleUi();
    view_->setColors(colors_);
    cube_->setColors(colors_);
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::chooseFile(int side)
{
    if (!nativeFileDialogAvailable()) {
        showNotice(tr("No system file picker available."));
        return;
    }
    const auto directory = settings_.value(QStringLiteral("lastDirectory"),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString();
    const auto path = QFileDialog::getOpenFileName(this, tr("Open model"), directory,
        tr("3D models") + QStringLiteral(" (") + modelFilePatterns() + QLatin1Char(')'));
    if (!path.isEmpty())
        open(side, path);
}

bool ViewerWindow::canUseModel(int side, ModelAction action) const
{
    const auto &doc = documents_[side];
    if (!doc.scene || doc.loading)
        return false;
    if (action.slicer)
        return !doc.path.isEmpty() && shownSlicers_.contains(slicers_[*action.slicer].id);
    return !exporting_ && (!doc.preview || doc.refinement);
}

void ViewerWindow::requestModelAction(ModelAction action)
{
    if (!split_) {
        useModel(0, action);
        return;
    }
    if (pendingModelAction_ && pendingModelAction_->slicer == action.slicer)
        pendingModelAction_.reset();
    else
        pendingModelAction_ = action;
    refreshUi();
    if (pendingModelAction_) {
        const int active = view_->activeSide();
        const int side = canUseModel(active, action) ? active : 1 - active;
        panes_[side].selectModel->setFocus(Qt::OtherFocusReason);
    }
}

void ViewerWindow::useModel(int side, ModelAction action)
{
    if (!canUseModel(side, action))
        return;
    pendingModelAction_.reset();
    refreshUi();
    if (!action.slicer) {
        chooseExport(side);
        return;
    }
    const auto &path = documents_[side].path;
    const auto &app = slicers_[*action.slicer];
    if (!app.open(path))
        showNotice(tr("Could not open %1 in %2.").arg(QFileInfo(path).fileName(), app.name));
}

void ViewerWindow::chooseExport(int side)
{
    const auto &doc = documents_[side];
    const auto scene = doc.refinement ? doc.refinement : doc.scene;

    const auto visibility = doc.visibility;
    const auto scale = unitToMillimeters(effectiveUnit(side));
    const auto targets = exportTargets(*scene, visibility.get());
    if (targets.empty())
        return;
    QMenu formats(stage_);
    formats.setObjectName(QStringLiteral("exportFormats"));
    ui::prepareDropdown(formats);
    for (const auto &target : targets)
        formats.addAction(target.filter());
    formats.ensurePolished();
    const int width = formats.sizeHint().width();
    const auto *button = tools_[6];
    const int center = button->mapTo(stage_, QPoint(button->width() / 2, 0)).x();
    const int x = std::clamp(center - width / 2, 0, std::max(0, stage_->width() - width));
    const auto *selected = formats.exec(stage_->mapToGlobal(QPoint(x, toolbar_->geometry().bottom() + 5)));
    if (!selected)
        return;
    if (!nativeFileDialogAvailable()) {
        showNotice(tr("No system file picker available."));
        return;
    }

    const auto &target = targets[std::size_t(formats.actions().indexOf(selected))];
    const QFileInfo source(doc.path);
    const auto directory = settings_.value(QStringLiteral("exportDirectory"), source.absolutePath()).toString();
    const auto suggestion = QDir(directory).filePath(source.completeBaseName() + QStringLiteral("-export.")
                                                      + target.extensions.front());
    // The format is already selected. Let the system picker choose a path
    // without asking it to resolve custom 3D extensions to platform content types.
    auto *dialog = new QFileDialog(this, tr("Export model"), directory);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setFileMode(QFileDialog::AnyFile);
    dialog->selectFile(suggestion);
    connect(dialog, &QFileDialog::fileSelected, this, [this, scene, visibility, scale, target](QString path) {
        if (path.isEmpty())
            return;
        const auto suffix = QFileInfo(path).suffix().toLower();
        if (!target.extensions.contains(suffix)) {
            path += QLatin1Char('.') + target.extensions.front();
            if (QFileInfo::exists(path) && QMessageBox::question(this, tr("Export model"),
                    tr("Replace %1?").arg(QFileInfo(path).fileName())) != QMessageBox::Yes)
                return;
        }

        exporting_ = true;
        refreshUi();
        showNotice(tr("Exporting…"));
        workers_.start([this, scene, visibility, scale, path, format = target.format] {
            const auto result = exportModel(*scene, visibility.get(), format, path, scale);
            QMetaObject::invokeMethod(this, [this, path, result] {
                exporting_ = false;
                refreshUi();
                if (result == ExportResult::Success)
                    settings_.setValue(QStringLiteral("exportDirectory"), QFileInfo(path).absolutePath());
                showNotice((result == ExportResult::Success ? tr("Exported %1.") : tr("Could not export %1."))
                    .arg(QFileInfo(path).fileName()));
            }, Qt::QueuedConnection);
        });
    });
    dialog->open();
}

void ViewerWindow::openFiles(const QStringList &files) { handleFiles(0, files); }
void ViewerWindow::openSystemFile(const QString &path) { handleFiles(0, {path}); }

void ViewerWindow::handleFiles(int side, const QStringList &files)
{
    if (files.isEmpty())
        return;
    if (files.size() > 2) {
        showNotice(tr("Drop one model or two to compare."));
        return;
    }
    for (const auto &path : files) {
        if (!supportsModel(path)) {
            showNotice(path.isEmpty() ? tr("Drop local model files.") :
                tr("Unsupported file type: %1").arg(QFileInfo(path).fileName()));
            return;
        }
    }
    if (files.size() == 1) {
        open(side, files.front());
    } else {
        setSplit(true);
        view_->activate(0);
        open(0, files[0]);
        open(1, files[1]);
    }
}

void ViewerWindow::open(int side, const QString &path)
{
    if (side == 1)
        setSplit(true);
    auto &doc = documents_[side];
    resetMeasurement(side);
    doc.loading = true;
    doc.error.clear();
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
    refreshUi();
    workers_.start([this, side, token, path = doc.pendingPath, previewCad = resolution_ != Resolution::High] {
        loadModel(path, token, [this, side, token](LoadResult result) {
            if (!*token)
                QMetaObject::invokeMethod(this, [this, side, token, result = std::move(result)]() mutable {
                    applyLoad(side, token, std::move(result));
                }, Qt::QueuedConnection);
        }, previewCad);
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
        case Error::ConverterUnavailable: error = tr("Could not start cadmpeg for %1.").arg(file); break;
        case Error::ConversionFailed: error = tr("cadmpeg could not convert %1.").arg(file); break;
        default: error = tr("Could not read model data in %1.").arg(file); break;
        }
        doc.loading = false;
        doc.error = error;
        qWarning().noquote() << error;
        updateRenderResolution();
        refreshUi();
        Q_EMIT modelLoadFailed(side, doc.pendingPath, error);
        return;
    }
    const bool keepCamera = doc.displayingLoad && !result.preview;
    if (keepCamera && (split_ || side == 0) && (!doc.firstFrame || view_->isNavigating())) {
        doc.refinement = std::move(result.scene);
        if (doc.firstFrame)
            doc.refinementTimer.start(150);
        refreshUi();
        return;
    }
    invalidatePick(side);
    doc.scene = std::move(result.scene);
    doc.preview = result.preview;
    doc.displayingLoad = true;
    doc.loading = false;
    doc.path = doc.pendingPath;
    if (!keepCamera) {
        settings_.setValue(QStringLiteral("lastDirectory"), QFileInfo(doc.path).absolutePath());
        doc.importMs = doc.scene->importMs;
        doc.tessellationMs = doc.scene->tessellationMs;
        doc.visibility.reset();
        doc.selected.reset();
        doc.unitOverride.clear();
        resetMeasurement(side, true);
        panes_[side].collapsed = false;
        clearCut(side);
        rebuildParts(side);
    }
    view_->setScene(side, doc.scene, keepCamera);
    if (keepCamera && doc.basePlane) {
        doc.cutRange = planeRange(*doc.scene, *doc.basePlane).value_or(std::pair{0.0f, 0.0f});
        updateCut(side);
    }
    invalidateStats(side, true);
    updateRenderResolution();
    updatePickTarget();
    cube_->setOrientation(view_->orientation(view_->activeSide()));
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::updateRenderResolution()
{
    constexpr float mediumScale = 0.75f;
    if (resolution_ != Resolution::Adaptive) {
        resolutionTimer_.stop();
        view_->setRenderScale(resolution_ == Resolution::Medium ? mediumScale : 1.0f);
        return;
    }

    bool showingPreview = false;
    for (int side = 0; side < (split_ ? 2 : 1); ++side) {
        const auto &doc = documents_[side];
        const bool visible = !doc.visibility || std::ranges::any_of(*doc.visibility, [](auto entry) { return entry != 0; });
        showingPreview |= doc.displayingLoad && visible && (!doc.firstFrame || doc.preview);
    }
    if (showingPreview) {
        resolutionTimer_.stop();
        view_->setRenderScale(mediumScale);
    } else if (view_->renderScale() != 1.0f && !resolutionTimer_.isActive()) {
        resolutionTimer_.start();
    }
}

void ViewerWindow::applyRefinement(int side)
{
    auto &doc = documents_[side];
    if (doc.refinement)
        applyLoad(side, doc.cancel, {std::move(doc.refinement)});
}

void ViewerWindow::setSplit(bool value)
{
    if (split_ == value)
        return;
    pendingModelAction_.reset();
    split_ = value;
    if (!value)
        resetMeasurement(1);
    view_->setSplit(value);
    if (!value)
        applyRefinement(1);
    updateMeasureLines(1);
    updateRenderResolution();
    refreshUi();
    refreshDimensions();
}

std::optional<Plane> ViewerWindow::currentPlane(int side) const
{
    const auto &doc = documents_[side];
    auto plane = doc.basePlane;
    if (plane && doc.scene) {
        const auto [low, high] = doc.cutRange;
        plane->point += plane->normal * std::lerp(low, high, doc.cutPosition);
        if (doc.flipped)
            plane->normal = -plane->normal;
    }
    return plane;
}

void ViewerWindow::clearCut(int side)
{
    auto &doc = documents_[side];
    doc.basePlane.reset();
    doc.cutPosition = 0.5f;
    doc.cutRange = {};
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
    setPick(Pick::None);
    QVector3D normal;
    normal[axis] = 1;
    doc.flipped = false;
    setCutPlane(side, {doc.scene->bounds.center(), normal});
}

void ViewerWindow::setCutPlane(int side, Plane plane)
{
    auto &doc = documents_[side];
    if (!doc.scene)
        return;
    plane.normal.normalize();
    doc.basePlane = plane;
    doc.cutRange = planeRange(*doc.scene, plane).value_or(std::pair{0.0f, 0.0f});
    const auto [low, high] = doc.cutRange;
    doc.cutPosition = high > low ? std::clamp(-low / (high - low), 0.0f, 1.0f) : 0.5f;
    updateCut(side);
}

void ViewerWindow::updateCut(int side)
{
    auto &doc = documents_[side];
    ++doc.cutVersion;
    const auto plane = currentPlane(side);
    const auto clipped = [&](const MeasureFeature &feature) {
        return plane && std::ranges::any_of(feature.sources, [&](const auto &source) {
            return plane->distance(source.position) > 0;
        });
    };
    if ((doc.measure.first && clipped(*doc.measure.first)) || std::ranges::any_of(doc.measure.circlePoints, clipped))
        resetMeasurement(side);
    else
        invalidatePick(side);
    view_->setClip(side, plane);
    updateMeasureLines(side);
    view_->setContour(side, {});
    doc.contourTimer.start();
    refreshUi();
    refreshDimensions();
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
    workers_.start([this, side, scene = doc.scene, mask = doc.visibility, plane = *plane, version = doc.cutVersion] {
        auto lines = section(*scene, plane, mask.get());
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

void ViewerWindow::setPick(Pick tool)
{
    if (pick_ == tool)
        return;
    const bool leavingMeasure = pick_ == Pick::Measure;
    pick_ = tool;
    for (int side = 0; side < 2; ++side) {
        if (leavingMeasure)
            resetMeasurement(side);
        else
            invalidatePick(side);
    }
    updatePickTarget();
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::updatePickTarget()
{
    cube_->setSectionPicking(pick_ == Pick::Section);
    view_->setPicking(pick_ != Pick::None);
    for (int side : {0, 1}) {
        documents_[side].measure.projection = view_->paneProjection(side);
        updateMeasureLines(side);
    }
}

void ViewerWindow::invalidatePick(int side)
{
    auto &doc = documents_[side];
    ++doc.pickVersion;
    doc.pendingPick.reset();
    clearHover(side);
}

void ViewerWindow::clearHover(int side)
{
    auto &doc = documents_[side];
    ++doc.hoverVersion;
    if (doc.pendingPick && !doc.pendingPick->commit)
        doc.pendingPick.reset();
    const bool hadMeasureHover = doc.measure.hover.has_value();
    doc.measure.hover.reset();
    doc.measure.previewRay.reset();
    if (!hadMeasureHover)
        view_->setFaceHover(side, {});
    if (hadMeasureHover) {
        updateMeasureLines(side);
        refreshDimensions();
    }
}

void ViewerWindow::updateMeasureLines(int side)
{
    const auto &doc = documents_[side];
    const auto &state = doc.measure;
    std::vector<MeasureHighlight> highlights;
    if (panel_ == Panel::Measure && (side == 0 || split_)) {
        const auto clip = currentPlane(side);
        const auto append = [&](const auto &feature, bool hover = false) {
            if (feature && !feature->lines.empty() && std::ranges::all_of(feature->sources, [&](const auto &source) {
                return visibleInstance(doc.visibility.get(), source.instance) && (!clip || clip->distance(source.position) <= 0);
            }))
                highlights.push_back({feature->lines, feature->sources, hover});
        };
        if (state.first || !state.circlePoints.empty())
            append(state.first);
        else
            for (const auto &feature : state.completed)
                append(feature);
        append(state.hover, true);
    }
    view_->setMeasureHighlights(side, std::move(highlights));
}

void ViewerWindow::requestPick(int side, Ray ray, bool commit)
{
    auto &doc = documents_[side];
    if (pick_ == Pick::None || !doc.scene || doc.loading || (side == 1 && !split_)
        || doc.pickCommitting || (doc.pendingPick && doc.pendingPick->commit))
        return;
    auto &state = doc.measure;
    if (pick_ == Pick::Measure && commit && state.previewRay == ray && state.hover) {
        auto feature = std::move(*state.hover);
        invalidatePick(side);
        acceptMeasure(side, std::move(feature));
        return;
    }
    if (pick_ == Pick::Measure && commit && state.hover)
        clearHover(side);
    PickRequest request{ray, pick_, view_->pickTolerance(side), commit, doc.pickVersion, ++doc.hoverVersion};
    if (pick_ == Pick::Measure) {
        state.projection = view_->paneProjection(side);
        request.filter = state.filter;
        if (state.first) {
            const auto &f = *state.first;
            request.reference = MeasureFeature{f.kind, f.anchor, f.direction, f.size, f.approximate, f.exactAnchor, f.exactDirection};
        }
    }
    doc.pendingPick = std::move(request);
    if (commit) {
        computePick(side);
    } else if (!doc.pickTimer.isActive()) {
        doc.pickTimer.start(pick_ == Pick::Measure ? 16 : 35);
    }
}

void ViewerWindow::computePick(int side)
{
    auto &doc = documents_[side];
    if (!doc.pendingPick || doc.pickRunning || !doc.scene)
        return;
    const auto request = *doc.pendingPick;
    doc.pendingPick.reset();
    doc.pickRunning = true;
    doc.pickCommitting = request.commit;
    const auto clip = currentPlane(side);
    workers_.start([this, side, scene = doc.scene, mask = doc.visibility, request, clip,
                    fallback = defaultSurfaceColor_] {
        std::optional<FaceSelection> face;
        std::optional<MeasureFeature> feature;
        std::vector<QVector3D> triangles;
        QColor surfaceColor;
        if (request.tool == Pick::Measure)
            feature = pickMeasureFeature(*scene, request.ray.origin, request.ray.direction, clip, mask.get(),
                                         request.tolerance, request.filter, request.reference ? &*request.reference : nullptr);
        else
            face = pickFace(*scene, request.ray.origin, request.ray.direction, clip, mask.get());
        if (face && !request.commit) {
            const auto &instance = scene->instances[face->instance];
            const auto &mesh = scene->meshes[instance.mesh];
            std::array<int, 3> rgb{};
            const auto seed = std::size_t(face->triangles.front()) * 3;
            for (int k = 0; k < 3; ++k) {
                const auto color = mesh.vertices[mesh.triangles[seed + k]].color;
                if (color >> 24) {
                    for (int channel = 0; channel < 3; ++channel)
                        rgb[channel] += (color >> (8 * channel)) & 255;
                } else {
                    rgb[0] += fallback.red();
                    rgb[1] += fallback.green();
                    rgb[2] += fallback.blue();
                }
            }
            surfaceColor = QColor(rgb[0] / 3, rgb[1] / 3, rgb[2] / 3);
            triangles.reserve(face->triangles.size() * 3);
            for (const auto triangle : face->triangles)
                for (int k = 0; k < 3; ++k)
                    triangles.push_back(instance.transform.map(
                        mesh.vertices[mesh.triangles[std::size_t(triangle) * 3 + k]].point()));
        }
        QMetaObject::invokeMethod(this, [this, side, request, scene, face = std::move(face),
                                        feature = std::move(feature), triangles = std::move(triangles), surfaceColor]() mutable {
            auto &doc = documents_[side];
            doc.pickRunning = false;
            doc.pickCommitting = false;
            const bool allowed = pick_ == request.tool && doc.scene == scene && request.version == doc.pickVersion
                && (request.commit || request.hoverVersion == doc.hoverVersion)
                && (side == 0 || split_);
            if (allowed && request.commit) {
                if (feature)
                    acceptMeasure(side, std::move(*feature));
                else if (request.tool == Pick::Measure) {
                    doc.measure.notice = MeasureNotice::NoMatch;
                    clearHover(side);
                    refreshUi();
                }
                if (face && pick_ == Pick::Section) {
                    doc.flipped = false;
                    setPick(Pick::None);
                    setCutPlane(side, face->plane);
                } else if (face && pick_ == Pick::Align) {
                    view_->orient(side, face->plane.normal);
                    setPick(Pick::None);
                }
            } else if (allowed) {
                if (request.tool == Pick::Measure) {
                    doc.measure.hover = std::move(feature);
                    doc.measure.previewRay = request.ray;
                    updateMeasureLines(side);
                } else {
                    const auto color = !split_ && face && doc.selected && visibleInstance(doc.selected.get(), face->instance)
                        ? colors_.active : surfaceColor;
                    view_->setFaceHover(side, std::move(triangles),
                        color.isValid() ? ui::contrastingFaceHover(color) : ui::lightFaceHover);
                }
                refreshDimensions();
            }
            if (doc.pendingPick)
                computePick(side);
        }, Qt::QueuedConnection);
    });
}

void ViewerWindow::acceptMeasure(int side, MeasureFeature feature)
{
    auto &state = documents_[side].measure;
    state.notice = MeasureNotice::None;
    clearHover(side);
    if (state.filter == MeasureFilter::ThreePointCircle) {
        if (state.circlePoints.size() < 2) {
            const auto onePixel = view_->pickTolerance(side) * 0.125f;
            if (!state.circlePoints.empty() && (state.circlePoints.front().anchor - feature.anchor).lengthSquared()
                <= onePixel * onePixel)
                state.notice = MeasureNotice::InvalidCircle;
            else
                state.circlePoints.push_back(std::move(feature));
            updateMeasureLines(side);
            refreshUi();
            refreshDimensions();
            return;
        }
        auto circle = circleThrough({state.circlePoints[0], state.circlePoints[1], std::move(feature)});
        if (!circle) {
            state.notice = MeasureNotice::InvalidCircle;
            refreshUi();
            refreshDimensions();
            return;
        }
        state.circlePoints.clear();
        feature = std::move(*circle);
    }
    if (!state.first) {
        state.first = std::move(feature);
    } else if (auto result = measure(*state.first, &feature)) {
        completeMeasurement(side, *result, std::move(feature));
        return;
    } else {
        state.notice = MeasureNotice::Incompatible;
    }
    updateMeasureLines(side);
    refreshUi();
    refreshDimensions();
}

bool ViewerWindow::measurementPending(int side) const
{
    const auto &doc = documents_[side];
    return doc.measure.first || !doc.measure.circlePoints.empty() || (doc.pendingPick && doc.pendingPick->commit)
        || (doc.pickCommitting && pick_ == Pick::Measure);
}

void ViewerWindow::resetMeasurement(int side, bool clearResult)
{
    auto &state = documents_[side].measure;
    state.first.reset();
    state.circlePoints.clear();
    state.notice = MeasureNotice::None;
    if (clearResult) {
        state.completed = {};
        state.result.reset();
    }
    invalidatePick(side);
    updateMeasureLines(side);
    refreshDimensions();
}

void ViewerWindow::completeMeasurement(int side, Measurement result, std::optional<MeasureFeature> second)
{
    auto &state = documents_[side].measure;
    state.completed = {std::move(state.first), std::move(second)};
    state.result = std::move(result);
    resetMeasurement(side);
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::invalidateStats(int side, bool afterFrame)
{
    auto &doc = documents_[side];
    ++doc.statsVersion;
    doc.stats.reset();
    doc.statsPending = false;
    doc.statsAfterFrame = afterFrame;
    if (!afterFrame && doc.scene)
        computeStats(side);
}

void ViewerWindow::computeStats(int side)
{
    auto &doc = documents_[side];
    if (!doc.scene || doc.stats)
        return;
    if (doc.statsRunning) {
        doc.statsPending = true;
        return;
    }
    doc.statsRunning = true;
    doc.statsPending = false;
    workers_.start([this, side, scene = doc.scene, mask = doc.visibility, version = doc.statsVersion] {
        const auto values = statistics(*scene, mask.get());
        std::size_t count = 0;
        for (std::size_t i = 0; i < scene->instances.size(); ++i)
            count += visibleInstance(mask.get(), i) && scene->meshes[scene->instances[i].mesh].bounds.valid;
        QMetaObject::invokeMethod(this, [this, side, values, version, count] {
            auto &doc = documents_[side];
            doc.statsRunning = false;
            if (doc.statsVersion == version) {
                doc.stats = values;
                doc.visibleCount = count;
                refreshUi();
            }
            if (doc.statsPending)
                computeStats(side);
        }, Qt::QueuedConnection);
    }, -1);
}

void ViewerWindow::presented(int side, double submitMs, double uploadMs, double gpuMs, double gpuSetupMs)
{
    auto &doc = documents_[side];
    if (!doc.displayingLoad)
        return;
    Q_EMIT modelFramePresented(side, doc.path);
    if (doc.statsAfterFrame && !doc.preview) {
        doc.statsAfterFrame = false;
        QTimer::singleShot(0, this, [this, side, version = doc.statsVersion] {
            if (documents_[side].statsVersion == version && !documents_[side].loading)
                computeStats(side);
        });
    }
    if (!report_.isEmpty() && doc.frameTimes.size() < 240)
        doc.frameTimes.push_back(submitMs);
    if (gpuMs > 0 && doc.gpuTimes.size() < 240)
        doc.gpuTimes.push_back(gpuMs);
    if (doc.firstFrame)
        return;
    doc.firstFrame = true;
    updateRenderResolution();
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
    const auto position = stage_->mapFrom(this, event->position());
    handleFiles(stage_->rect().contains(position.toPoint()) ? view_->paneAt(position) : view_->activeSide(), files);
    event->acceptProposedAction();
}

}
