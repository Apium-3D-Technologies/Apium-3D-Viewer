#include "window.hpp"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLibraryInfo>
#include <QLocale>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPalette>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSlider>
#include <QStandardPaths>
#include <QToolBar>
#include <QToolButton>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace apium {
namespace {
constexpr std::array locales{"en", "de", "zh_CN", "es", "fr"};
constexpr std::array localeNames{"English", "Deutsch", "简体中文", "Español", "Français"};

QString number(double value)
{
    return QLocale().toString(value, 'g', 6);
}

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
    mouse_->motion = [this](auto translation, auto rotation) { view_->moveSpaceMouse(translation, rotation); };
    mouse_->button = [this](int button) { if (button == 0 || button == 1) view_->fit(view_->activeSide()); };
    reportTimer_.setSingleShot(true);
    connect(&reportTimer_, &QTimer::timeout, this, &ViewerWindow::writeReport);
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
    auto *central = new QWidget(this);
    auto *layout = new QVBoxLayout(central);
    layout->setContentsMargins(12, 8, 12, 10);
    layout->setSpacing(6);

    auto *captions = new QHBoxLayout;
    for (auto &caption : captions_) {
        caption = new QLabel(central);
        caption->setTextFormat(Qt::PlainText);
        caption->setMinimumWidth(0);
        caption->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        captions->addWidget(caption, 1);
    }
    layout->addLayout(captions);
    view_ = new Viewport(!report_.isEmpty());
    auto *container = QWidget::createWindowContainer(view_, central);
    container->setMinimumSize(1, 1);
    container->setFocusPolicy(Qt::StrongFocus);
    layout->addWidget(container, 1);

    offset_ = new QSlider(Qt::Horizontal, central);
    offset_->setRange(-1000, 1000);
    layout->addWidget(offset_);
    stats_ = new QLabel(central);
    stats_->setWordWrap(true);
    stats_->setTextFormat(Qt::PlainText);
    layout->addWidget(stats_);
    status_ = new QLabel(central);
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::PlainText);
    layout->addWidget(status_);
    setCentralWidget(central);

    toolbar_ = addToolBar(QStringLiteral("Viewer"));
    toolbar_->setMovable(false);
    toolbar_->setFloatable(false);
    toolbar_->setIconSize({18, 18});
    toolbar_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    const auto action = [&](const char *icon = nullptr) {
        auto *a = new QAction(this);
        if (icon)
            a->setIcon(QIcon(QStringLiteral(":/icons/") + QString::fromLatin1(icon) + QStringLiteral(".svg")));
        return a;
    };
    open_ = action("open");
    fit_ = action("fit");
    display_ = action("display");
    section_ = action("section");
    compare_ = action("compare");
    statistics_ = action("statistics");
    statistics_->setCheckable(true);
    open_->setShortcut(QKeySequence::Open);
    fit_->setShortcut(QKeySequence(Qt::Key_F));
    for (auto *a : {open_, fit_, display_, section_, compare_, statistics_})
        toolbar_->addAction(a);

    fileMenu_ = menuBar()->addMenu(QString());
    viewMenu_ = menuBar()->addMenu(QString());
    settingsMenu_ = menuBar()->addMenu(QString());
    helpMenu_ = menuBar()->addMenu(QString());
    displayMenu_ = new QMenu(this);
    sectionMenu_ = new QMenu(this);
    compareMenu_ = new QMenu(this);
    themeMenu_ = settingsMenu_->addMenu(QString());
    languageMenu_ = settingsMenu_->addMenu(QString());
    fileMenu_->addAction(open_);
    viewMenu_->addAction(fit_);
    viewMenu_->addMenu(displayMenu_);
    viewMenu_->addMenu(sectionMenu_);
    viewMenu_->addMenu(compareMenu_);
    viewMenu_->addAction(statistics_);

    for (const auto &[a, menu] : {std::pair(display_, displayMenu_), std::pair(section_, sectionMenu_),
                                  std::pair(compare_, compareMenu_)}) {
        a->setMenu(menu);
        auto *button = qobject_cast<QToolButton *>(toolbar_->widgetForAction(a));
        button->setPopupMode(QToolButton::InstantPopup);
    }
    auto *displayGroup = new QActionGroup(this);
    for (int i = 0; i < 3; ++i) {
        displayActions_[i] = action();
        displayActions_[i]->setCheckable(true);
        displayGroup->addAction(displayActions_[i]);
        displayMenu_->addAction(displayActions_[i]);
        connect(displayActions_[i], &QAction::triggered, this, [this, i] {
            const int side = view_->activeSide();
            documents_[side].display = Display(i);
            view_->setDisplay(side, Display(i));
        });
        axes_[i] = action();
        sectionMenu_->addAction(axes_[i]);
        connect(axes_[i], &QAction::triggered, this, [this, i] { axisCut(i); });
    }
    pickAction_ = action();
    pickAction_->setCheckable(true);
    flipAction_ = action();
    clearAction_ = action();
    for (auto *a : {pickAction_, flipAction_, clearAction_})
        sectionMenu_->addAction(a);

    splitAction_ = action();
    linkAction_ = action();
    rightAction_ = action();
    splitAction_->setCheckable(true);
    linkAction_->setCheckable(true);
    linkAction_->setChecked(true);
    for (auto *a : {splitAction_, rightAction_, linkAction_})
        compareMenu_->addAction(a);

    auto *theme = new QActionGroup(this);
    darkAction_ = action();
    lightAction_ = action();
    for (auto *a : {darkAction_, lightAction_}) {
        a->setCheckable(true);
        theme->addAction(a);
        themeMenu_->addAction(a);
    }
    auto *language = new QActionGroup(this);
    for (int i = 0; i < int(languages_.size()); ++i) {
        auto *a = languages_[i] = action();
        a->setCheckable(true);
        a->setText(QString::fromUtf8(localeNames[i]));
        language->addAction(a);
        languageMenu_->addAction(a);
        connect(a, &QAction::triggered, this, [this, i] { setLanguage(QString::fromLatin1(locales[i])); });
    }
    aboutAction_ = action();
    helpMenu_->addAction(aboutAction_);
    connect(aboutAction_, &QAction::triggered, this, [this] {
        QMessageBox::about(this, tr("About Apium 3D Viewer"),
            tr("Apium 3D Viewer %1\nLicensed under GNU GPL version 3.").arg(QStringLiteral(A3DV_VERSION)));
    });
    connect(darkAction_, &QAction::triggered, this, [this] { setTheme(true); });
    connect(lightAction_, &QAction::triggered, this, [this] { setTheme(false); });
    connect(open_, &QAction::triggered, this, [this] { chooseFile(view_->activeSide()); });
    connect(fit_, &QAction::triggered, this, [this] { view_->fit(view_->activeSide()); });
    connect(statistics_, &QAction::toggled, this, [this](bool on) {
        if (on)
            computeStats(view_->activeSide());
        refresh();
    });
    connect(pickAction_, &QAction::toggled, this, &ViewerWindow::setPicking);
    connect(clearAction_, &QAction::triggered, this, [this] { clearCut(view_->activeSide()); refresh(); });
    connect(flipAction_, &QAction::triggered, this, [this] {
        const int side = view_->activeSide();
        documents_[side].flipped = !documents_[side].flipped;
        updateCut(side);
    });
    connect(offset_, &QSlider::valueChanged, this, [this](int value) {
        const int side = view_->activeSide();
        documents_[side].offset = value;
        updateCut(side);
    });
    connect(splitAction_, &QAction::toggled, this, &ViewerWindow::setSplit);
    connect(linkAction_, &QAction::toggled, this, [this](bool value) { linked_ = value; view_->setLinked(value); });
    connect(rightAction_, &QAction::triggered, this, [this] { chooseFile(1); });
    view_->activated = [this](int side) {
        if (statistics_->isChecked())
            computeStats(side);
        refresh();
    };
    view_->faceRequested = [this](int side, Ray ray, bool commit) { requestPick(side, ray, commit); };
    view_->hoverEnded = [this](int side) { clearHover(side); };
    view_->presented = [this](int side, double ms, double upload, double gpu, double setup) {
        presented(side, ms, upload, gpu, setup);
    };
    view_->graphicsFailed = [this] { error_ = tr("The graphics device could not be initialized."); refresh(); };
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

void ViewerWindow::retranslate()
{
    fileMenu_->setTitle(tr("File"));
    viewMenu_->setTitle(tr("View"));
    settingsMenu_->setTitle(tr("Settings"));
    helpMenu_->setTitle(tr("Help"));
    displayMenu_->setTitle(tr("Display"));
    sectionMenu_->setTitle(tr("Section"));
    compareMenu_->setTitle(tr("Compare"));
    themeMenu_->setTitle(tr("Theme"));
    languageMenu_->setTitle(tr("Language"));
    toolbar_->setWindowTitle(tr("Viewer tools"));
    const auto label = [](QAction *action, const QString &text) {
        action->setText(text);
        action->setToolTip(text);
    };
    label(open_, tr("Open"));
    label(fit_, tr("Fit"));
    label(display_, displayMenu_->title());
    label(section_, sectionMenu_->title());
    label(compare_, compareMenu_->title());
    label(statistics_, tr("Statistics"));
    label(displayActions_[0], tr("Solid"));
    label(displayActions_[1], tr("Mesh"));
    label(displayActions_[2], tr("X-Ray"));
    label(axes_[0], tr("X Plane"));
    label(axes_[1], tr("Y Plane"));
    label(axes_[2], tr("Z Plane"));
    label(pickAction_, tr("Pick Face"));
    label(flipAction_, tr("Flip"));
    label(clearAction_, tr("Clear Section"));
    label(splitAction_, tr("Side by Side"));
    label(linkAction_, tr("Link Cameras"));
    label(rightAction_, tr("Open Right Model…"));
    label(darkAction_, tr("Dark"));
    label(lightAction_, tr("Light"));
    label(aboutAction_, tr("About Apium 3D Viewer"));
    offset_->setAccessibleName(tr("Section offset"));
    offset_->setToolTip(tr("Section offset"));
    refresh();
}

void ViewerWindow::setLanguage(const QString &code)
{
    qApp->removeTranslator(&translator_);
    qApp->removeTranslator(&qtTranslator_);
    language_ = code;
    if (code != QStringLiteral("en")) {
        if (translator_.load(QStringLiteral(":/i18n/apium_") + code))
            qApp->installTranslator(&translator_);
        if (qtTranslator_.load(QLocale(code), QStringLiteral("qtbase"), QStringLiteral("_"),
                               QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
            qApp->installTranslator(&qtTranslator_);
    }
    QLocale::setDefault(QLocale(code));
    settings_.setValue(QStringLiteral("language"), code);
    for (int i = 0; i < int(languages_.size()); ++i)
        languages_[i]->setChecked(code == QString::fromLatin1(locales[i]));
    retranslate();
}

void ViewerWindow::setTheme(bool dark)
{
    dark_ = dark;
    darkAction_->setChecked(dark);
    lightAction_->setChecked(!dark);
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
    toolbar_->setStyleSheet(QStringLiteral("QToolBar { spacing: 4px; padding: 5px; border: 0; }"
        "QToolButton { min-height: 25px; padding: 2px 6px; border-radius: 4px; }"
        "QToolButton:hover, QToolButton:checked { background: palette(midlight); }"));
    view_->setBackground(dark ? QColor(32, 32, 32) : QColor(Qt::white));
    refresh();
}

void ViewerWindow::refresh()
{
    const int side = view_->activeSide();
    const auto &doc = documents_[side];
    for (int i = 0; i < 2; ++i) {
        const auto &item = documents_[i];
        const auto file = QFileInfo(item.path).fileName();
        captions_[i]->setText(file.isEmpty() ? (i == 0 ? tr("No model") : tr("No comparison model")) : file);
        captions_[i]->setToolTip(item.path);
        captions_[i]->setVisible(i == 0 || split_);
        auto font = captions_[i]->font();
        font.setBold(i == side);
        captions_[i]->setFont(font);
    }
    displayActions_[int(doc.display)]->setChecked(true);
    fit_->setEnabled(bool(doc.scene));
    display_->setEnabled(bool(doc.scene));
    section_->setEnabled(bool(doc.scene));
    displayMenu_->menuAction()->setEnabled(bool(doc.scene));
    sectionMenu_->menuAction()->setEnabled(bool(doc.scene));
    linkAction_->setEnabled(split_);
    flipAction_->setEnabled(doc.basePlane.has_value());
    clearAction_->setEnabled(doc.basePlane.has_value());
    offset_->setVisible(doc.basePlane.has_value());
    const QSignalBlocker noOffset(offset_);
    offset_->setValue(doc.offset);

    if (!error_.isEmpty())
        status_->setText(error_);
    else if (picking_)
        status_->setText(tr("Hover over a flat face and click to set the section plane."));
    else if (doc.loading)
        status_->setText(tr("Loading %1…").arg(QFileInfo(doc.pendingPath).fileName()));
    else if (!doc.scene)
        status_->setText(tr("Open or drop an OBJ, STL, 3MF, or STEP model."));
    else
        status_->clear();
    status_->setVisible(!status_->text().isEmpty());

    stats_->setVisible(statistics_->isChecked() && bool(doc.scene));
    if (!doc.scene || !statistics_->isChecked())
        return;
    const auto &scene = *doc.scene;
    const auto dims = scene.bounds.high - scene.bounds.low;
    const QString unit = scene.unit.isEmpty() ? tr("model units") : scene.unit;
    QStringList rows{
        tr("Size: %1 × %2 × %3 %4").arg(number(dims.x()), number(dims.y()), number(dims.z()), unit),
        tr("Triangles: %1").arg(QLocale().toString(qulonglong(scene.triangles))),
        tr("Parts: %1").arg(QLocale().toString(qulonglong(scene.meshes.size()))),
        tr("Instances: %1").arg(QLocale().toString(qulonglong(scene.instances.size())))
    };
    if (doc.stats) {
        rows << tr("Area: %1 (%2)²").arg(number(doc.stats->area), unit);
        rows << (doc.stats->volume ? tr("Volume: %1 (%2)³").arg(number(*doc.stats->volume), unit)
                                  : tr("Volume unavailable"));
    } else {
        rows << tr("Calculating area and volume…");
    }
    stats_->setText(rows.join(QStringLiteral("    ·    ")));
}

void ViewerWindow::chooseFile(int side)
{
    const auto directory = settings_.value(QStringLiteral("lastDirectory"),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString();
    const auto path = QFileDialog::getOpenFileName(this, tr("Open model"), directory,
        tr("3D models") + QStringLiteral(" (*.obj *.stl *.3mf *.stp *.step)"), nullptr,
        QFileDialog::DontUseNativeDialog);
    if (!path.isEmpty())
        open(side, path);
}

void ViewerWindow::openFiles(const QStringList &files)
{
    if (files.size() > 2) {
        error_ = tr("Choose one model or two models to compare.");
        refresh();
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
    doc.loading = true;
    doc.firstFrame = false;
    doc.displayingLoad = false;
    doc.firstFrameMs = 0;
    doc.processFrameMs = 0;
    doc.frameTimes.clear();
    doc.gpuTimes.clear();
    doc.refinement.reset();
    doc.loadClock.start();
    error_.clear();
    refresh();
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
        doc.loading = false;
        const auto file = QFileInfo(doc.pendingPath).fileName();
        switch (result.error) {
        case Error::Unsupported: error_ = tr("Unsupported file type: %1").arg(file); break;
        case Error::Unreadable: error_ = tr("Could not open %1.").arg(file); break;
        case Error::Empty: error_ = tr("%1 contains no displayable geometry.").arg(file); break;
        default: error_ = tr("Could not read model data in %1.").arg(file); break;
        }
        refresh();
        return;
    }
    const bool sameLoad = doc.displayingLoad;
    if (sameLoad && !result.preview && !doc.firstFrame && (split_ || side == 0)) {
        doc.refinement = std::move(result.scene);
        return;
    }
    const bool keepCamera = sameLoad && !result.preview;
    doc.scene = std::move(result.scene);
    doc.displayingLoad = true;
    doc.path = doc.pendingPath;
    doc.loading = result.preview;
    if (!keepCamera) {
        settings_.setValue(QStringLiteral("lastDirectory"), QFileInfo(doc.path).absolutePath());
        doc.importMs = doc.scene->importMs;
        doc.tessellationMs = doc.scene->tessellationMs;
        clearCut(side);
    }
    doc.stats.reset();
    doc.computingStats = false;
    view_->setScene(side, doc.scene, keepCamera);
    if (keepCamera && doc.basePlane)
        updateCut(side);
    if (statistics_->isChecked() && side == view_->activeSide())
        computeStats(side);
    refresh();
}

void ViewerWindow::setSplit(bool value)
{
    split_ = value;
    const QSignalBlocker block(splitAction_);
    splitAction_->setChecked(value);
    view_->setSplit(value);
    view_->setLinked(linked_);
    if (!value && documents_[1].refinement)
        applyLoad(1, documents_[1].cancel, {std::move(documents_[1].refinement)});
    refresh();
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
    refresh();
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
    const QSignalBlocker block(pickAction_);
    pickAction_->setChecked(value);
    view_->setPicking(value);
    if (!value)
        for (int i = 0; i < 2; ++i)
            clearHover(i);
    refresh();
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

void ViewerWindow::computeStats(int side)
{
    auto &doc = documents_[side];
    if (!doc.scene || doc.stats || doc.computingStats)
        return;
    doc.computingStats = true;
    workers_.start([this, side, scene = doc.scene] {
        const auto value = statistics(*scene);
        QMetaObject::invokeMethod(this, [this, side, scene, value] {
            auto &doc = documents_[side];
            if (doc.scene != scene)
                return;
            doc.stats = value;
            doc.computingStats = false;
            refresh();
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
        QTimer::singleShot(0, this, [this, side] {
            auto &doc = documents_[side];
            if (doc.refinement)
                applyLoad(side, doc.cancel, {std::move(doc.refinement)});
        });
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
