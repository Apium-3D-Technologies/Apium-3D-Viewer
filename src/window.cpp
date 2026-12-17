#include "window.hpp"
#include "export.hpp"
#include "overlays.hpp"

#include <QApplication>
#include <QCloseEvent>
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
#include <utility>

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

ViewerWindow::ViewerWindow(QElapsedTimer started, QString report, QStringList initialFiles)
    : started_(started), report_(std::move(report)), detectInstalled_(true)
{
    discoveryPending_ = true;
    initializeWindow(initialFiles, true);
    QTimer::singleShot(0, this, &ViewerWindow::discoverSlicers);
}

ViewerWindow::ViewerWindow(QElapsedTimer started, QString report, std::vector<SlicerApplication> slicers,
                           bool detectInstalled)
    : started_(started), report_(std::move(report)), slicers_(std::move(slicers)), detectInstalled_(detectInstalled)
{
    costEstimatorAvailable_ = std::ranges::any_of(slicers_, [](const SlicerApplication &slicer) {
        return slicer.id == QStringLiteral("apium") && slicer.development;
    });
    initializeWindow({}, false);
}

void ViewerWindow::initializeWindow(const QStringList &initialFiles, bool deferred)
{
    setWindowTitle(QStringLiteral("Apium 3D Viewer"));
    resize(1080, 730);
    setMinimumSize(600, 390);
    setAcceptDrops(true);
    workers_.setMaxThreadCount(std::clamp(QThread::idealThreadCount() / 2, 2, 4));
    statsWorkers_.setMaxThreadCount(1);
    statsWorkers_.setThreadPriority(QThread::LowPriority);
    // Queue command-line files before building widgets. Results are delivered
    // through the GUI event loop, just like subsequent drag-and-drop loads.
    const bool preload = !initialFiles.isEmpty() && initialFiles.size() <= 2
        && std::ranges::all_of(initialFiles, supportsModel);
    if (preload)
        for (int i = 0; i < initialFiles.size(); ++i)
            startLoad(i, initialFiles[i]);
    defaultUnit_ = settings_.value(QStringLiteral("defaultUnit")).toString();
    resolution_ = Resolution(std::clamp(settings_.value(QStringLiteral("resolution"), 0).toInt(),
                                        int(Resolution::Adaptive), int(Resolution::ExtraHigh)));
    decimalPlaces_ = std::clamp(settings_.value(QStringLiteral("decimalPlaces"), 3).toInt(), 0, maxDecimalPlaces);
    defaultDisplay_ = Display(std::clamp(settings_.value(QStringLiteral("displayMode"), 0).toInt(), 0, 2));
    const auto surfaceColor = QColor::fromString(settings_.value(QStringLiteral("defaultSurfaceColor")).toString());
    if (surfaceColor.isValid())
        defaultSurfaceColor_ = QColor::fromRgb(surfaceColor.rgb());
    buildUi();
    if (!deferred) {
        ensureSettings();
        buildCostPanels();
    }
    if (preload && initialFiles.size() == 2)
        setSplit(true);
    setDisplay(defaultDisplay_);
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
    mouse_->motion = [this](auto translation, auto rotation) {
        if (!settingsOpen_)
            view_->queueSpaceMouseMotion(translation, rotation);
    };
    mouse_->button = [this](int button) {
        if (!settingsOpen_)
            view_->queueSpaceMouseButton(button);
    };
    mouse_->motionCancelled = [this] { view_->clearSpaceMouseMotion(); };
    if (settingsTitle_)
        applySpaceMouseSettings();
    if (!preload)
        openFiles(initialFiles);
    reportTimer_.setSingleShot(true);
    connect(&reportTimer_, &QTimer::timeout, this, &ViewerWindow::writeReport);
    for (int side = 0; side < 2; ++side) {
        auto &loadingTimer = documents_[side].loadingTimer;
        loadingTimer.setInterval(50);
        loadingTimer.setTimerType(Qt::PreciseTimer);
        connect(&loadingTimer, &QTimer::timeout, this, [this] { refreshUi(); });
        auto &timer = documents_[side].refinementTimer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, this, [this, side] { applyRefinement(side); });
    }
}

ViewerWindow::~ViewerWindow()
{
    cancelDiscovery_ = true;
    writeReport();
    for (auto &document : documents_) {
        if (document.modelLoad)
            *document.modelLoad = true;
        if (document.pendingLoad)
            *document.pendingLoad = true;
        if (document.faceTargetCancel)
            *document.faceTargetCancel = true;
        if (document.statsCancel)
            *document.statsCancel = true;
    }
    workers_.clear();
    workers_.waitForDone();
    statsWorkers_.clear();
    statsWorkers_.waitForDone();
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
    view_->setStudioLighting(settings_.value(QStringLiteral("studioLighting"), false).toBool());
    view_->setTextures(settings_.value(QStringLiteral("textures"), true).toBool());
    if (settings_.value(QStringLiteral("antialiasing"), false).toBool())
        view_->setSampleCount(4);
    view_->setShowOriginalModelColors(settings_.value(QStringLiteral("showOriginalModelColors"), false).toBool());
    view_->setParent(stage_);
    view_->setObjectName(QStringLiteral("viewport"));
    view_->setFocusPolicy(Qt::StrongFocus);
    overlayLayoutTimer_.setSingleShot(true);
    connect(&overlayLayoutTimer_, &QTimer::timeout, this, &ViewerWindow::layoutOverlays);
    buildOverlays();
    stage_->installEventFilter(this);

    new QShortcut(QKeySequence::Open, this, [this] { chooseFile(view_->activeSide()); });
    new QShortcut(QKeySequence(Qt::Key_F12), this, [this] { setSceneFullscreen(!sceneFullscreen_); });
    new QShortcut(QKeySequence(Qt::Key_F), this, [this] {
        if (!settingsOpen_ && hasVisibleModel())
            view_->fit(view_->activeSide());
    });
    const std::array views{
        QVector3D{}, QVector3D{0,-1,0}, QVector3D{0,1,0}, QVector3D{-1,0,0}, QVector3D{1,0,0},
        QVector3D{0,0,1}, QVector3D{0,0,-1}, QVector3D{1,-1,1}, QVector3D{-1,1,1}, QVector3D{1,1,1}
    };
    for (std::size_t i = 0; i < views.size(); ++i) {
        const auto key = Qt::Key(Qt::Key_0 + i);
        auto *shortcut = new QShortcut(this);
        shortcut->setKeys({QKeySequence(key), QKeySequence(QKeyCombination(Qt::KeypadModifier, key))});
        connect(shortcut, &QShortcut::activated, this, [this, direction = views[i]] {
            if (settingsOpen_ || !hasVisibleModel())
                return;
            if (direction.isNull())
                view_->fit(view_->activeSide(), true);
            else
                view_->orientActive(direction);
        });
    }
    new QShortcut(QKeySequence(Qt::Key_Escape), this, [this] {
        if (sceneFullscreen_) {
            setSceneFullscreen(false);
        } else if (settingsOpen_) {
            setSettingsOpen(false);
        } else if (pendingModelAction_) {
            setPendingModelAction(std::nullopt);
            refreshUi();
        } else if (panel_ == Panel::Measure && measurementPending(view_->activeSide())) {
            resetMeasurement(view_->activeSide());
            refreshUi();
        } else if (pickFor(view_->activeSide()) == Pick::Section) {
            setSectionPicking(view_->activeSide(), false);
        } else if (pick_ == Pick::Align) {
            setPick(Pick::None);
        } else {
            setPanel(Panel::None);
        }
    });
    view_->activated = [this](int side) {
        cube_->setOrientation(view_->orientation(side));
        if (panel_ == Panel::Stats)
            computeStats(side);
        refreshUi();
    };
    view_->cameraUpdated = [this] {
        cube_->setOrientation(view_->orientation(view_->activeSide()));
        if (pendingModelAction_)
            for (int side : {0, 1})
                clearHover(side);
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
    view_->modelUploadFailed = [this](int side) {
        auto &doc = documents_[side];
        if (!doc.scene)
            return;
        doc.uploadError = tr("Could not upload %1 to graphics memory.").arg(QFileInfo(doc.path).fileName());
        if (doc.preview && doc.refinement)
            applyRefinement(side);
        updateRenderResolution();
        refreshUi();
        if (!doc.uploadError.isEmpty())
            Q_EMIT modelLoadFailed(side, doc.path, doc.uploadError);
    };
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
        for (const auto &code : {QStringLiteral("en"), QStringLiteral("de"), QStringLiteral("zh_CN"),
                                 QStringLiteral("hi"), QStringLiteral("es"), QStringLiteral("fr"), QStringLiteral("ar")}) {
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
    const QLocale locale(code);
    const QLocale system = QLocale::system();
    const bool useSystemRegion = followSystem && locale.language() == system.language() && locale.script() == system.script();
    languageCurrency_ = (useSystemRegion ? system : locale).currencySymbol(QLocale::CurrencyIsoCode);
    if (languageCurrency_.isEmpty())
        languageCurrency_ = QStringLiteral("USD");
    qApp->removeTranslator(&translator_);
    qApp->removeTranslator(&qtTranslator_);
    if (code != QStringLiteral("en")) {
        if (translator_.load(QStringLiteral(":/i18n/apium_") + code))
            qApp->installTranslator(&translator_);
        if (qtTranslator_.load(QLocale(code), QStringLiteral("qtbase"), QStringLiteral("_"),
                               QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
            qApp->installTranslator(&qtTranslator_);
    }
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
        tr("3D models") + QStringLiteral(" (") + modelFilePatterns() + QStringLiteral(" *.step.zip *.stp.zip)"));
    if (!path.isEmpty())
        open(side, path);
}

void ViewerWindow::chooseSlicer()
{
#if defined(Q_OS_MACOS)
    const auto directory = QStringLiteral("/Applications");
    const auto filter = tr("Applications") + QStringLiteral(" (*.app)");
#elif defined(Q_OS_WIN)
    const auto directory = QDir::homePath();
    const auto filter = tr("Applications") + QStringLiteral(" (*.exe)");
#else
    const auto directory = QDir::homePath();
    const auto filter = QString{};
#endif
    auto *dialog = new QFileDialog(this, tr("Choose a slicer application"), directory, filter);
    dialog->setObjectName(QStringLiteral("slicerFileDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setFileMode(QFileDialog::ExistingFile);
    connect(dialog, &QFileDialog::fileSelected, this, [this](const QString &path) {
        auto app = SlicerApplication::fromCustomPath(path);
        if (!app.isAvailable()) {
            showNotice(tr("Select an executable slicer application."));
            return;
        }
        const auto canonicalPath = QFileInfo(app.customPath).canonicalFilePath();
        const bool duplicate = std::ranges::any_of(slicers_, [&](const auto &existing) {
#if defined(Q_OS_MACOS)
            const auto existingPath = existing.arguments.value(1);
#else
            const auto &existingPath = existing.executable;
#endif
            return existing.id == app.id || (!canonicalPath.isEmpty()
                && QFileInfo(existingPath).canonicalFilePath() == canonicalPath);
        });
        if (duplicate) {
            showNotice(tr("%1 is already in the slicer list.").arg(app.name));
            return;
        }
        shownSlicers_.append(app.id);
        slicers_.push_back(std::move(app));
        addSlicerControls(slicers_.back());
        sortSlicerControls();
        translateSlicerControls();
        styleSlicerControls();
        saveSlicerSettings();
        updateSlicerRemovalControls();
        layoutSlicerSettings(settingsColumns_);
        refreshUi();
    });
    dialog->open();
}

const SlicerApplication *ViewerWindow::slicerById(const QString &id) const
{
    const auto app = std::ranges::find(slicers_, id, &SlicerApplication::id);
    return app == slicers_.end() ? nullptr : &*app;
}

bool ViewerWindow::canUseModel(int side, ModelAction action) const
{
    const auto &doc = documents_[side];
    if (!doc.scene || doc.loading)
        return false;
    if (!action.slicerId.isEmpty())
        return !doc.path.isEmpty() && shownSlicers_.contains(action.slicerId);
    return !exporting_ && (!doc.preview || doc.refinement);
}

void ViewerWindow::setPendingModelAction(std::optional<ModelAction> action)
{
    if (pendingModelAction_ || action)
        for (int side : {0, 1})
            invalidatePick(side);
    pendingModelAction_ = action;
}

void ViewerWindow::requestModelAction(ModelAction action)
{
    if (pendingModelAction_ && pendingModelAction_->slicerId == action.slicerId) {
        setPendingModelAction(std::nullopt);
        refreshUi();
        return;
    }
    if (!canUseModel(0, action) && (!split_ || !canUseModel(1, action)))
        return;
    setPanel(Panel::None);
    if (!split_) {
        useModel(0, action);
        return;
    }
    setPendingModelAction(action);
    refreshUi();
    const int active = view_->activeSide();
    const int side = canUseModel(active, action) ? active : 1 - active;
    panes_[side].selectModel->setFocus(Qt::OtherFocusReason);
}

void ViewerWindow::useModel(int side, ModelAction action)
{
    if (!canUseModel(side, action))
        return;
    setPendingModelAction(std::nullopt);
    view_->activate(side);
    refreshUi();
    if (action.slicerId.isEmpty()) {
        chooseExport(side);
        return;
    }
    const auto &path = documents_[side].path;
    if (const auto *app = slicerById(action.slicerId); app && !app->open(path))
        showNotice(tr("Could not open %1 in %2.").arg(QFileInfo(path).fileName(), app->name));
}

void ViewerWindow::chooseExport(int side)
{
    const auto &doc = documents_[side];
    const auto scene = doc.refinement ? doc.refinement : doc.scene;

    const auto visibility = doc.visibility;
    const auto scale = unitToMillimeters(effectiveUnit(side));
    const QFileInfo source(doc.path);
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
        if (path.isEmpty() || exporting_)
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
                const bool closeRequested = std::exchange(closeAfterExport_, false);
                refreshUi();
                if (result == ExportResult::Success) {
                    settings_.setValue(QStringLiteral("exportDirectory"), QFileInfo(path).absolutePath());
                    if (closeRequested) {
                        close();
                        return;
                    }
                }
                showNotice((result == ExportResult::Success ? tr("Exported %1.") : tr("Could not export %1."))
                    .arg(QFileInfo(path).fileName()));
            }, Qt::QueuedConnection);
        }, 1);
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
    startLoad(side, path);
    invalidatePick(side);
    updateMeasureLines(side);
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::startLoad(int side, const QString &path)
{
    auto &doc = documents_[side];
    if (doc.pendingLoad)
        *doc.pendingLoad = true;
    const auto token = doc.pendingLoad = std::make_shared<std::atomic_bool>(false);
    const auto progress = doc.loadProgress = std::make_shared<std::atomic_int>(0);
    doc.pendingPath = QFileInfo(path).absoluteFilePath();
    doc.pendingLoadClock.start();
    doc.loading = true;
    doc.error.clear();
    doc.loadingTimer.stop();
    QTimer::singleShot(250, Qt::PreciseTimer, this, [this, side, token] {
        if (documents_[side].loading && documents_[side].pendingLoad == token) {
            documents_[side].loadingTimer.start();
            refreshUi();
        }
    });
    // Keep the displayed model and its refinement until the replacement succeeds.
    doc.refinementTimer.stop();
    // Display resolution controls the render buffer, not the availability of a CAD preview.
    workers_.start([this, side, token, progress, path = doc.pendingPath] {
        loadModel(path, token, [this, side, token](LoadResult result) {
            if (!*token)
                QMetaObject::invokeMethod(this, [this, side, token, result = std::move(result)]() mutable {
                    applyLoad(side, token, std::move(result));
                }, Qt::QueuedConnection);
        }, true, [progress, token](double value) {
            if (*token || !std::isfinite(value))
                return;
            const int next = std::clamp(int(value * 100), 0, 100);
            int previous = progress->load(std::memory_order_relaxed);
            while (next > previous && !progress->compare_exchange_weak(previous, next, std::memory_order_relaxed)) {}
        });
    }, 1);
}

void ViewerWindow::applyLoad(int side, const Cancel &token, LoadResult result)
{
    auto &doc = documents_[side];
    const bool replacing = doc.pendingLoad == token;
    if (*token || (!replacing && doc.modelLoad != token))
        return;
    if (!result.scene) {
        if (!replacing)
            return;
        const auto failedPath = std::exchange(doc.pendingPath, {});
        const auto file = QFileInfo(failedPath).fileName();
        QString error;
        switch (result.error) {
        case Error::Unsupported: error = tr("Unsupported file type: %1").arg(file); break;
        case Error::Unreadable: error = tr("Could not open %1.").arg(file); break;
        case Error::Empty: error = tr("%1 contains no displayable geometry.").arg(file); break;
        case Error::ConverterUnavailable: error = tr("Could not start cadmpeg for %1.").arg(file); break;
        case Error::ConversionFailed: error = tr("cadmpeg could not convert %1.").arg(file); break;
        default: error = tr("Could not read model data in %1.").arg(file); break;
        }
        doc.pendingLoad.reset();
        doc.loading = false;
        doc.loadingTimer.stop();
        doc.error = error;
        qWarning().noquote() << error;
        applyRefinement(side);
        updateRenderResolution();
        updateMeasureLines(side);
        refreshUi();
        refreshDimensions();
        Q_EMIT modelLoadFailed(side, failedPath, error);
        return;
    }
    const bool waitForPreview = (split_ || side == 0) && doc.uploadError.isEmpty() && !doc.firstFrame;
    if (!replacing && (doc.loading || waitForPreview)) {
        doc.refinement = std::move(result.scene);
        refreshUi();
        return;
    }
    invalidatePick(side);
    resetFaceTargets(side);
    if (doc.scene != result.scene)
        doc.uploadError.clear();
    doc.scene = std::move(result.scene);
    doc.preview = result.preview;
    if (!doc.preview && doc.scene->quality != Scene::Quality::Final)
        showNotice(tr("Incomplete CAD mesh. Only STEP export is available."));
    if (replacing) {
        if (doc.modelLoad)
            *doc.modelLoad = true;
        doc.modelLoad = std::exchange(doc.pendingLoad, {});
        doc.path = std::exchange(doc.pendingPath, {});
        doc.loading = false;
        doc.loadingTimer.stop();
        doc.firstFrame = false;
        doc.frameTimes.clear();
        doc.gpuTimes.clear();
        doc.loadClock = doc.pendingLoadClock;
        doc.refinementTimer.stop();
        doc.refinement.reset();
        settings_.setValue(QStringLiteral("lastDirectory"), QFileInfo(doc.path).absolutePath());
        doc.importMs = doc.scene->importMs;
        doc.tessellationMs = doc.scene->tessellationMs;
        doc.visibility.reset();
        doc.unitOverride.clear();
        resetMeasurement(side, true);
        panes_[side].collapsed = false;
        clearCut(side);
        doc.sectionPicking = panel_ == Panel::Section;
        rebuildParts(side);
    }
    view_->setScene(side, doc.scene, !replacing);
    if (!replacing && doc.basePlane) {
        doc.cutRange = planeRange(*doc.scene, *doc.basePlane, doc.visibility.get()).value_or(std::pair{0.0f, 0.0f});
        updateCut(side);
    }
    // Both tessellations share the same analytic CAD geometry and visibility.
    // Keep completed or running statistics when only the display mesh changes.
    if (replacing)
        invalidateStats(side);
    updateRenderResolution();
    updateMeasurementProjection();
    cube_->setOrientation(view_->orientation(view_->activeSide()));
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::updateRenderResolution()
{
    switch (resolution_) {
    case Resolution::Low: view_->setRenderScale(0.5f); return;
    case Resolution::Medium: view_->setRenderScale(0.75f); return;
    case Resolution::High: view_->setRenderScale(1.0f); return;
    case Resolution::ExtraHigh: view_->setRenderScale(1.5f); return;
    case Resolution::Adaptive: break;
    }

    // Both panes share a buffer. Once either model has been presented, keep
    // native resolution even while the other pane loads its first frame.
    bool awaitingFirstFrame = false;
    for (int side = 0; side < (split_ ? 2 : 1); ++side) {
        const auto &doc = documents_[side];
        if (!doc.scene || !doc.uploadError.isEmpty())
            continue;
        if (doc.firstFrame) {
            view_->setRenderScale(1.0f);
            return;
        }
        awaitingFirstFrame |= !doc.visibility || std::ranges::any_of(*doc.visibility, [](auto entry) { return entry != 0; });
    }
    view_->setRenderScale(awaitingFirstFrame ? 0.5f : 1.0f);
}

void ViewerWindow::applyRefinement(int side)
{
    auto &doc = documents_[side];
    if (doc.refinement && !doc.loading)
        applyLoad(side, doc.modelLoad, {std::move(doc.refinement)});
}

bool ViewerWindow::hasVisibleModel() const
{
    return documents_[0].scene || (split_ && documents_[1].scene);
}

void ViewerWindow::setSplit(bool value)
{
    if (split_ == value)
        return;
    setPendingModelAction(std::nullopt);
    split_ = value;
    if (!value)
        resetMeasurement(1);
    view_->setSplit(value);
    if (!value)
        applyRefinement(1);
    if (!hasVisibleModel() && (panel_ != Panel::None || pick_ != Pick::None))
        setPanel(Panel::None);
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
        // Keep the slider's direction independent of which side is discarded.
        if (doc.cutPositiveSide == doc.flipped)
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
    doc.cutPositiveSide = false;
    doc.flipped = false;
    ++doc.cutVersion;
    doc.contourTimer.stop();
    doc.cutPending = false;
    invalidatePick(side);
    view_->setClip(side, {});
    view_->setContour(side, {});
}

void ViewerWindow::axisCut(int side, int axis)
{
    const auto &doc = documents_[side];
    if (!doc.scene)
        return;
    QVector3D normal;
    normal[axis] = 1;
    setCutPlane(side, {doc.scene->bounds.center(), normal});
}

void ViewerWindow::setCutPlane(int side, Plane plane)
{
    auto &doc = documents_[side];
    if (!doc.scene || doc.loading)
        return;
    plane.normal.normalize();
    const auto towardCamera = view_->orientation(side).rotatedVector({0,0,1});
    doc.cutPositiveSide = QVector3D::dotProduct(plane.normal, towardCamera) > 1e-6f;
    doc.flipped = false;
    doc.sectionPicking = false;
    doc.basePlane = plane;
    doc.cutRange = planeRange(*doc.scene, plane, doc.visibility.get()).value_or(std::pair{0.0f, 0.0f});
    doc.cutPosition = 0.5f;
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
    updateMeasurementProjection();
    refreshUi();
    refreshDimensions();
}

void ViewerWindow::updateMeasurementProjection()
{
    for (int side : {0, 1}) {
        documents_[side].measure.projection = view_->paneProjection(side);
        updateMeasureLines(side);
    }
}

ViewerWindow::Pick ViewerWindow::pickFor(int side) const
{
    const auto &doc = documents_[side];
    if ((side == 1 && !split_) || !doc.scene || doc.loading)
        return Pick::None;
    if (pendingModelAction_)
        return canUseModel(side, *pendingModelAction_) ? Pick::Model : Pick::None;
    return pick_ == Pick::Section && !doc.sectionPicking ? Pick::None : pick_;
}

void ViewerWindow::resetFaceTargets(int side)
{
    auto &doc = documents_[side];
    if (doc.faceTargetCancel)
        *doc.faceTargetCancel = true;
    doc.faceTargetCancel.reset();
    doc.faceTargets.reset();
    view_->setFaceTargets(side, {});
}

void ViewerWindow::updateFaceTargets(int side)
{
    auto &doc = documents_[side];
    const auto tool = pickFor(side);
    const bool visible = tool == Pick::Section || tool == Pick::Align
        || (tool == Pick::Measure && doc.measure.filter == MeasureFilter::Plane);
    view_->setFaceTargets(side, visible ? doc.faceTargets : nullptr);
    if (!visible || doc.faceTargets || doc.faceTargetCancel)
        return;
    const auto token = doc.faceTargetCancel = std::make_shared<std::atomic_bool>(false);
    workers_.start([this, side, token, scene = doc.scene, mask = doc.visibility] {
        auto targets = std::make_shared<const std::vector<FaceTarget>>(faceTargets(*scene, mask.get(), token));
        if (!*token)
            QMetaObject::invokeMethod(this, [this, side, token, targets = std::move(targets)] {
                auto &doc = documents_[side];
                if (doc.faceTargetCancel != token)
                    return;
                doc.faceTargetCancel.reset();
                doc.faceTargets = targets;
                updateFaceTargets(side);
            }, Qt::QueuedConnection);
    });
}

void ViewerWindow::acceptFace(int side, Plane plane, Pick tool)
{
    if (tool == Pick::Section) {
        setCutPlane(side, plane);
    } else if (tool == Pick::Align) {
        view_->orient(side, plane.normal);
        setPick(Pick::None);
    }
}

void ViewerWindow::setSectionPicking(int side, bool enabled)
{
    if (documents_[side].sectionPicking == enabled)
        return;
    documents_[side].sectionPicking = enabled;
    invalidatePick(side);
    refreshUi();
}

void ViewerWindow::invalidatePick(int side)
{
    auto &doc = documents_[side];
    ++doc.pickVersion;
    doc.pickCommitting = false;
    doc.pickTimer.stop();
    doc.pendingPick.reset();
    clearHover(side);
}

void ViewerWindow::clearHover(int side)
{
    auto &doc = documents_[side];
    ++doc.hoverVersion;
    if (doc.pendingPick && !doc.pendingPick->commit)
        doc.pendingPick.reset();
    view_->setModelHover(side, false);
    view_->setFaceTargetHover(side, {});
    const bool hadMeasureHover = doc.measure.hover.has_value();
    doc.measure.hover.reset();
    doc.measure.previewRay.reset();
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
    if (panel_ == Panel::Measure && (side == 0 || split_) && !doc.loading) {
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
    const auto tool = pickFor(side);
    if (tool == Pick::None || doc.pickCommitting || (doc.pendingPick && doc.pendingPick->commit))
        return;
    auto &state = doc.measure;
    const auto hit = tool == Pick::Model ? std::nullopt : view_->faceTargetAt(side, ray);
    if (tool != Pick::Model)
        view_->setFaceTargetHover(side, hit ? std::optional(hit->first) : std::nullopt);
    if (hit && tool != Pick::Measure) {
        if (commit)
            acceptFace(side, (*doc.faceTargets)[hit->first].plane, tool);
        return;
    }
    if (!commit && tool != Pick::Measure && tool != Pick::Model)
        return;
    if (tool == Pick::Measure && commit && state.previewRay == ray && state.hover) {
        auto feature = std::move(*state.hover);
        invalidatePick(side);
        acceptMeasure(side, std::move(feature));
        return;
    }
    if (tool == Pick::Measure && commit && state.hover)
        clearHover(side);
    PickRequest request{ray, tool, view_->pickTolerance(side), commit, doc.pickVersion, ++doc.hoverVersion};
    if (tool == Pick::Measure) {
        state.projection = view_->paneProjection(side);
        request.filter = state.filter;
        request.faceTarget = hit;
        if (state.first) {
            const auto &f = *state.first;
            request.reference = MeasureFeature{f.kind, f.anchor, f.direction, f.size, f.approximate, f.exactAnchor, f.exactDirection};
        }
    }
    doc.pendingPick = std::move(request);
    if (commit) {
        computePick(side);
    } else if (!doc.pickTimer.isActive()) {
        doc.pickTimer.start(16);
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
    workers_.start([this, side, scene = doc.scene, mask = doc.visibility, targets = doc.faceTargets, request, clip] {
        std::optional<FaceSelection> face;
        std::optional<MeasureFeature> feature;
        bool modelHit = false;
        if (request.tool == Pick::Model) {
            modelHit = pickSurface(*scene, request.ray.origin, request.ray.direction, clip, mask.get()).has_value();
        } else if (request.tool == Pick::Measure) {
            feature = pickMeasureFeature(*scene, request.ray.origin, request.ray.direction, clip, mask.get(),
                                         request.tolerance, request.filter, request.reference ? &*request.reference : nullptr);
            if (request.faceTarget && targets) {
                const auto &[index, point] = *request.faceTarget;
                const auto &target = (*targets)[index];
                const auto backingPlane = feature && feature->kind == FeatureKind::Plane
                    && std::abs(QVector3D::dotProduct(feature->direction, target.plane.normal)) > 0.999f
                    && std::abs(target.plane.distance(feature->anchor)) < scene->bounds.radius() * 0.0005f;
                if (!backingPlane) {
                    feature = MeasureFeature{FeatureKind::Plane, point, target.plane.normal, 0, true};
                    for (std::size_t i = 0; i < target.polygon.size(); ++i) {
                        feature->lines.push_back(target.polygon[i]);
                        feature->lines.push_back(target.polygon[(i + 1) % target.polygon.size()]);
                    }
                }
            }
        } else {
            face = pickFace(*scene, request.ray.origin, request.ray.direction, clip, mask.get());
        }
        QMetaObject::invokeMethod(this, [this, side, request, scene, modelHit, face = std::move(face),
                                        feature = std::move(feature)]() mutable {
            auto &doc = documents_[side];
            doc.pickRunning = false;
            doc.pickCommitting = false;
            const bool allowed = pickFor(side) == request.tool && doc.scene == scene && request.version == doc.pickVersion
                && (request.commit || request.hoverVersion == doc.hoverVersion)
                && (side == 0 || split_);
            if (allowed && request.tool == Pick::Model) {
                if (request.commit && modelHit)
                    useModel(side, *pendingModelAction_);
                else if (request.hoverVersion == doc.hoverVersion)
                    view_->setModelHover(side, modelHit);
            } else if (allowed && request.commit) {
                if (feature)
                    acceptMeasure(side, std::move(*feature));
                else if (request.tool == Pick::Measure) {
                    doc.measure.notice = MeasureNotice::NoMatch;
                    clearHover(side);
                    refreshUi();
                }
                if (face)
                    acceptFace(side, face->plane, request.tool);
            } else if (allowed) {
                doc.measure.hover = std::move(feature);
                doc.measure.previewRay = request.ray;
                updateMeasureLines(side);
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
    return pickFor(side) == Pick::Measure && (doc.measure.first || !doc.measure.circlePoints.empty()
        || (doc.pendingPick && doc.pendingPick->commit) || doc.pickCommitting);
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

void ViewerWindow::invalidateStats(int side)
{
    auto &doc = documents_[side];
    if (doc.statsCancel)
        *doc.statsCancel = true;
    ++doc.statsVersion;
    doc.stats.reset();
    doc.statsFailed = false;
    doc.statsPending = false;
    if (!doc.scene)
        return;
    if (!doc.scene->isCad && doc.scene->triangles > 100'000
        && panel_ != Panel::Stats && panel_ != Panel::CostEstimator) {
        // Debounce large meshes during rapid file changes. Opening Stats or
        // Print cost bypasses the delay, even on a hidden/minimal surface.
        QTimer::singleShot(150, this, [this, side, version = doc.statsVersion] {
            if (documents_[side].statsVersion == version)
                computeStats(side);
        });
    } else {
        computeStats(side);
    }
}

void ViewerWindow::computeStats(int side)
{
    auto &doc = documents_[side];
    if (!doc.scene || doc.stats || doc.statsFailed)
        return;
    if (doc.statsRunning) {
        doc.statsPending = true;
        return;
    }
    doc.statsRunning = true;
    doc.statsPending = false;
    const auto cancel = doc.statsCancel = std::make_shared<std::atomic_bool>(false);
    statsWorkers_.start([this, side, scene = doc.scene, mask = doc.visibility, version = doc.statsVersion, cancel] {
        std::optional<Statistics> values;
        try {
            values = statistics(*scene, mask.get(), cancel);
        } catch (const std::exception &error) {
            qWarning() << "Statistics failed:" << error.what();
        }
        std::size_t count = 0;
        for (std::size_t i = 0; i < scene->instances.size() && !*cancel; ++i)
            count += visibleInstance(mask.get(), i) && scene->meshes[scene->instances[i].mesh].bounds.valid;
        QMetaObject::invokeMethod(this, [this, side, values, version, count] {
            auto &doc = documents_[side];
            doc.statsRunning = false;
            if (doc.statsVersion == version) {
                doc.stats = values;
                doc.statsFailed = !values;
                doc.visibleCount = count;
                refreshStats(side);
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
    if (!doc.scene)
        return;
    Q_EMIT modelFramePresented(side, doc.path);
    if (!doc.preview && doc.scene->quality == Scene::Quality::Final)
        Q_EMIT finalModelFramePresented(side, doc.path);
    if (!report_.isEmpty() && doc.frameTimes.size() < 240)
        doc.frameTimes.push_back(submitMs);
    if (gpuMs > 0 && doc.gpuTimes.size() < 240)
        doc.gpuTimes.push_back(gpuMs);
    if (doc.firstFrame)
        return;
    doc.firstFrame = true;
    if (panes_[side].partsPending)
        QTimer::singleShot(0, this, [this, side, token = doc.modelLoad] {
            if (documents_[side].modelLoad == token && panes_[side].partsPending) {
                rebuildParts(side);
                refreshUi();
            }
        });
    updateRenderResolution();
    doc.firstFrameMs = doc.loadClock.nsecsElapsed() / 1e6;
    doc.processFrameMs = started_.nsecsElapsed() / 1e6;
    doc.uploadMs = uploadMs;
    doc.gpuSetupMs = gpuSetupMs;
    if (!report_.isEmpty())
        reportTimer_.start(0);
    if (!mouseStarted_) {
        mouseStarted_ = true;
        QTimer::singleShot(0, this, [this] {
            ensureSettings();
            applySpaceMouseSettings();
            mouse_->start(winId());
        });
    }
    if (doc.refinement && !doc.loading)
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

void ViewerWindow::closeEvent(QCloseEvent *event)
{
    if (exporting_) {
        closeAfterExport_ = true;
        event->ignore();
        showNotice(tr("Exporting…"));
        return;
    }
    QMainWindow::closeEvent(event);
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
