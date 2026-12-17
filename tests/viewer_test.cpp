#include "viewport.hpp"
#include "window.hpp"
#include "cost_estimator_slicer.hpp"
#include "cost_estimator_panel.hpp"
#include "overlays.hpp"

#include <BRepPrimAPI_MakeBox.hxx>
#include <IGESControl_Writer.hxx>
#include <STEPControl_Writer.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <TDocStd_Document.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <lib3mf_implicit.hpp>
#include <QAbstractItemView>
#include <QApplication>
#include <QBoxLayout>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGraphicsEffect>
#include <QHelpEvent>
#include <QInputDialog>
#include <QLabel>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListView>
#include <QLocale>
#include <QUrl>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QShortcut>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QSlider>
#include <QSpinBox>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QWheelEvent>
#include <algorithm>
#include <iostream>
#include <cmath>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <tuple>

using namespace apium;
namespace {
std::vector<SlicerApplication> testSlicers()
{
    return {{QStringLiteral("alpha"), QStringLiteral("Alpha"), QCoreApplication::applicationFilePath(), {}, {}},
            {QStringLiteral("beta"), QStringLiteral("Beta"), QCoreApplication::applicationFilePath(), {}, {}}};
}

void check(bool condition, const char *description)
{
    if (!condition)
        throw std::runtime_error(description);
}

void waitFor(const std::function<bool()> &predicate, const char *description, int timeoutMs = 5000)
{
    QElapsedTimer clock;
    clock.start();
    while (!predicate() && clock.elapsed() < timeoutMs) {
        QApplication::processEvents();
        QThread::msleep(3);
    }
    check(predicate(), description);
}

void settle()
{
    QElapsedTimer clock;
    clock.start();
    waitFor([&] { return clock.elapsed() >= 120; }, "settle input");
}

template<class T>
T &control(QWidget &window, const char *name)
{
    auto *widget = window.findChild<T *>(QString::fromLatin1(name));
    check(widget != nullptr, name);
    return *widget;
}

bool modelReady(QWidget &window, const char *side)
{
    // The placeholder also stays hidden during the first 250 ms of an import.
    const auto suffix = QString::fromLatin1(side);
    const auto *placeholder = window.findChild<QWidget *>(QStringLiteral("placeholder") + suffix);
    const auto *parts = window.findChild<QWidget *>(QStringLiteral("parts") + suffix);
    return placeholder && parts && placeholder->isHidden() && parts->isEnabled();
}

void exerciseLanguageSelection(const QElapsedTimer &timer)
{
    QSettings settings;
    const auto languageMode = QStringLiteral("languageMode");
    const auto system = QStringLiteral("system");
    {
        ViewerWindow window(timer, {}, testSlicers());
        auto &language = control<QComboBox>(window, "languageSetting");
        check(language.currentData().toString() == system && !settings.contains(languageMode),
              "a fresh viewer follows the system without saving the detected language");
        const QLocale primaryUiLocale(QLocale::system().uiLanguages().value(0));
        if (primaryUiLocale.language() == QLocale::English)
            check(control<QToolButton>(window, "settingsTool").text() == QStringLiteral("Settings"),
                  "an English system display language starts the viewer in English");
        if (primaryUiLocale.language() == QLocale::German)
            check(control<QToolButton>(window, "settingsTool").text() == QStringLiteral("Einstellungen"),
                  "a German system display language starts the viewer in German");
        language.setCurrentIndex(language.findData(QStringLiteral("en")));
        check(settings.value(languageMode).toString() == QStringLiteral("en"),
              "manually selecting English saves a language override");
    }
    {
        ViewerWindow window(timer, {}, testSlicers());
        auto &language = control<QComboBox>(window, "languageSetting");
        check(language.currentData().toString() == QStringLiteral("en"),
              "a manual English override persists across restarts");
        language.setCurrentIndex(language.findData(system));
        check(settings.value(languageMode).toString() == system,
              "selecting System clears the manual language override");
    }
    settings.remove(languageMode);
    for (const auto &[saved, expected] : {
             std::pair{"en", "system"}, {"de", "de"}, {"en-US", "en"}, {"en-GB", "en"},
             {"de-CH", "de"}, {"fr-CA", "fr"}, {"es-MX", "es"}, {"ar-EG", "ar"},
             {"hi-IN", "hi"}, {"zh-Hans-SG", "zh_CN"}, {"zh-TW", "en"}, {"ja-JP", "en"}}) {
        settings.setValue(QStringLiteral("language"), QString::fromLatin1(saved));
        ViewerWindow window(timer, {}, testSlicers());
        check(control<QComboBox>(window, "languageSetting").currentData().toString() == QString::fromLatin1(expected),
              saved);
    }
    settings.remove(QStringLiteral("language"));
    settings.setValue(languageMode, QStringLiteral("en"));
}

void drop(Viewport &viewport, int side, const QStringList &paths)
{
    const auto position = QPoint(viewport.paneRect(side).center());
    QMimeData mime;
    QList<QUrl> urls;
    for (const auto &path : paths)
        urls.push_back(QUrl::fromLocalFile(path));
    mime.setUrls(urls);
    QDragEnterEvent enter(position, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &enter);
    QDropEvent event(position, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &event);
    check(event.isAccepted(), "local drag event routed to the viewport");
}

void mouse(QWidget &widget, QEvent::Type type, QPointF position, Qt::MouseButton trigger = Qt::NoButton,
           Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QMouseEvent event(type, position, widget.mapToGlobal(position), trigger, trigger, modifiers);
    QApplication::sendEvent(&widget, &event);
}

void click(QWidget &widget, QPointF position)
{
    mouse(widget, QEvent::MouseButtonPress, position, Qt::LeftButton);
    mouse(widget, QEvent::MouseButtonRelease, position, Qt::LeftButton);
}

void escape(QWidget &widget)
{
    QKeyEvent key(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&widget, &key);
}

bool comparableEstimates(const SlicerEstimate &file, const SlicerEstimate &shared)
{
    check(file.print && shared.print, "both transports return a print estimate");
    const auto closeEnough = [](double a, double b) { return std::abs(a - b) <= 0.005 * std::abs(a); };
    return closeEnough(file.print->filamentMillimeters, shared.print->filamentMillimeters)
        && closeEnough(file.print->grams, shared.print->grams) && closeEnough(file.print->seconds, shared.print->seconds)
        && file.print->partGrams.has_value() == shared.print->partGrams.has_value()
        && (!file.print->partGrams || closeEnough(*file.print->partGrams, *shared.print->partGrams));
}

void benchmarkEstimateTransport(const QString &executable, const QStringList &paths)
{
    const auto cancel = std::make_shared<std::atomic_bool>(false);
    const ApiumSlicerCli slicer{QFileInfo(executable).absoluteFilePath(), {}};
    check(!paths.isEmpty() && slicer.supportsSharedMesh(cancel), "provide models and a shared-mesh-capable Slicer");
    std::cout << "model,triangles,run,transport,prepare_ms,load_ms,calculate_ms,filament_mm,mass_g,print_s,part_g\n";
    bool comparable = true;
    for (const auto &path : paths) {
        std::shared_ptr<const Scene> scene;
        loadModel(path, cancel, [&](LoadResult loaded) { scene = std::move(loaded.scene); }, false);
        check(bool(scene), "benchmark model is loaded");
        std::size_t triangles = 0;
        for (const auto &mesh : scene->meshes)
            triangles += mesh.triangles.size() / 3;
        for (int run = 0; run < 3; ++run) {
            std::array<SlicerEstimate, 2> estimates;
            for (int j = 0; j < 2; ++j) {
                const bool shared = (j + run) % 2;
                const auto plate = PreparedPrintPlate::create(*scene, nullptr, 1, cancel, shared);
                check(plate && plate->usesSharedMemory() == shared, "requested benchmark transport is available");
                QElapsedTimer clock;
                clock.start();
                auto &estimate = estimates[shared];
                estimate = slicer.estimate(*plate, {}, cancel);
                const double calculateMs = clock.nsecsElapsed() / 1e6;
                if (!estimate.print || !estimate.loadModelMs)
                    throw std::runtime_error((path + u' ' + estimate.errorCode + u' ' + estimate.diagnostic).toStdString());
                std::cout << QFileInfo(path).fileName().toStdString() << ',' << triangles << ',' << run + 1 << ','
                    << (shared ? "shared" : "3mf") << ',' << plate->preparationMs() << ','
                    << *estimate.loadModelMs << ',' << calculateMs << ',' << estimate.print->filamentMillimeters << ','
                    << estimate.print->grams << ',' << estimate.print->seconds << ','
                    << estimate.print->partGrams.value_or(0) << std::endl;
            }
            if (!comparableEstimates(estimates[0], estimates[1])) {
                comparable = false;
                std::cerr << "Estimates differ by more than 0.5%: " << path.toStdString() << ", run " << run + 1 << '\n';
            }
        }
    }
    check(comparable, "filament, duration and part mass agree within 0.5% between transports");
}

void exerciseMeasurementPerformance(const QElapsedTimer &timer, const QDir &fixtures, bool native)
{
    QSettings().setValue(QStringLiteral("languageMode"), QStringLiteral("en"));
    QSettings().setValue(QStringLiteral("resolution"), 2);
    for (const auto *name : {"large.stl", "large.step"}) {
        const auto path = fixtures.absoluteFilePath(QString::fromLatin1(name));
        std::shared_ptr<const Scene> scene;
        loadModel(path, std::make_shared<std::atomic_bool>(), [&](LoadResult result) { scene = std::move(result.scene); }, false);
        check(bool(scene), "load measurement performance fixture");

        ViewerWindow window(timer, {}, testSlicers());
        auto *viewportWidget = dynamic_cast<Viewport *>(&control<QWidget>(window, "viewport"));
        check(viewportWidget != nullptr, "performance viewport");
        auto &view = *viewportWidget;
        if (!native)
            view.setApi(QRhiWidget::Api::Null);
        window.resize(1200, 735);
        window.show();
        bool presented = false;
        QObject::connect(&window, &ViewerWindow::modelFramePresented, &window, [&](int, const QString &file) {
            presented |= file == path;
        });
        window.openFiles({path});
        waitFor([&] { return presented; }, "present measurement performance fixture");
        view.orient(0, {0,0,1});
        control<QToolButton>(window, "measureTool").click();
        auto &dimension = control<QWidget>(window, "dimensionA");
        auto &target = control<QLabel>(window, "measurementTarget");
        auto &clear = control<QToolButton>(window, "clearMeasurement");
        waitFor([&] { return target.text() == QStringLiteral("Select a feature"); }, "start performance measurement");

        const auto viewport = view.paneRect(0);
        const auto inverse = view.paneProjection(0).inverted();
        std::vector<QPointF> positions;
        for (int row = -6; row <= 6; ++row)
            for (int column = -8; column <= 8; ++column) {
                const float x = column * 0.045f, y = row * 0.065f;
                const auto rayStart = inverse.map(QVector3D(x, y, -1));
                const auto rayEnd = inverse.map(QVector3D(x, y, 1));
                if (pickSurface(*scene, rayStart, (rayEnd - rayStart).normalized(), {}, nullptr))
                    positions.emplace_back(viewport.x() + viewport.width() * (x + 1) * 0.5,
                                           viewport.y() + viewport.height() * (1 - y) * 0.5);
            }
        check(positions.size() >= 24, "performance fixture covers enough sampling points");
        std::vector<double> hover, clickTimes;
        QEvent leave(QEvent::Leave);
        for (std::size_t sample = 0; sample < 40; ++sample) {
            const auto &position = positions[sample * (positions.size() - 1) / 39];
            QElapsedTimer latency;
            latency.start();
            mouse(view, QEvent::MouseMove, position);
            waitFor([&] { return dimension.isVisible(); }, "performance hover produces visible feedback");
            const auto hoverMs = latency.nsecsElapsed() / 1e6;
            QApplication::sendEvent(&view, &leave);
            check(dimension.isHidden(), "performance click starts with no cached hover");
            latency.restart();
            click(view, position);
            waitFor([&] { return clear.isVisible(); }, "performance click commits a measurement feature");
            const auto clickMs = latency.nsecsElapsed() / 1e6;
            clear.click();
            if (sample >= 8) {
                hover.push_back(hoverMs);
                clickTimes.push_back(clickMs);
            }
        }
        const auto percentile95 = [](std::vector<double> &times) {
            std::ranges::sort(times);
            return times[std::size_t(std::ceil(times.size() * 0.95)) - 1];
        };
        const auto hover95 = percentile95(hover), click95 = percentile95(clickTimes);
        std::cout << name << " p95 hover " << hover95 << " ms, p95 click " << click95 << " ms\n";
        check(hover95 <= 100 && click95 <= 150, "measurement exceeds the p95 release latency targets");
    }
}

void write(const QString &path, const QByteArray &contents)
{
    QFile file(path);
    check(file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size(), "write fixture");
}

QStringList fixtures(QTemporaryDir &dir)
{
    const auto stl = dir.filePath(QStringLiteral("plate.stl"));
    const auto obj = dir.filePath(QStringLiteral("plate.obj"));
    const auto step = dir.filePath(QStringLiteral("box.step"));
    const auto mf = dir.filePath(QStringLiteral("tetra.3mf"));
    write(stl, "solid plate\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\nvertex 2 0 0\nvertex 2 3 0\n"
          "endloop\nendfacet\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\nvertex 2 3 0\nvertex 0 3 0\n"
          "endloop\nendfacet\nendsolid plate\n");
    write(dir.filePath(QStringLiteral("plate.mtl")), "newmtl green\nKd 0.1 0.7 0.2\n");
    write(obj, "mtllib plate.mtl\nusemtl green\nv 0 0 0\nv 2 0 0\nv 2 3 0\nv 0 3 0\nf 1 2 3 4\n");
    STEPControl_Writer writer;
    check(writer.Transfer(BRepPrimAPI_MakeBox(2, 3, 4).Shape(), STEPControl_AsIs) == IFSelect_RetDone,
          "transfer test STEP");
    std::ostringstream stream;
    check(writer.WriteStream(stream) == IFSelect_RetDone, "write STEP fixture");
    write(step, QByteArray::fromStdString(stream.str()));
    const auto library = Lib3MF::CWrapper::loadLibrary();
    const auto model = library->CreateModel();
    model->SetUnit(Lib3MF::eModelUnit::Inch);
    const auto mesh = model->AddMeshObject();
    const std::vector<Lib3MF::sPosition> points{{{0,0,0}},{{1,0,0}},{{0,1,0}},{{0,0,1}}};
    const std::vector<Lib3MF::sTriangle> faces{{{0,2,1}},{{0,1,3}},{{0,3,2}},{{1,2,3}}};
    mesh->SetGeometry(points, faces);
    model->AddBuildItem(mesh.get(), library->GetIdentityTransform());
    std::vector<Lib3MF_uint8> archive;
    model->QueryWriter("3mf")->WriteToBuffer(archive);
    write(mf, QByteArray(reinterpret_cast<const char *>(archive.data()), qsizetype(archive.size())));
    const auto gltf = dir.filePath(QStringLiteral("asset.gltf"));
    write(gltf, R"({
        "asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
        "nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],
        "buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA"}],
        "bufferViews":[{"buffer":0,"byteLength":36}],
        "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",
                     "min":[0,0,0],"max":[1,1,0]}]
    })");
    const auto iges = dir.filePath(QStringLiteral("Gehäuse.IGES"));
    const auto igs = dir.filePath(QStringLiteral("second.igs"));
    IGESControl_Writer igesWriter("MM", 1);
    std::ostringstream igesStream;
    check(igesWriter.AddShape(BRepPrimAPI_MakeBox(2, 3, 4).Shape()) && igesWriter.Write(igesStream),
          "write IGES fixture");
    const auto igesBytes = QByteArray::fromStdString(igesStream.str());
    write(iges, igesBytes);
    write(igs, igesBytes);
    const auto off = dir.filePath(QStringLiteral("Platte.OFF"));
    write(off, "OFF\n4 1 0\n0 0 0\n2 0 0\n2 3 0\n0 3 0\n4 0 1 2 3\n");
    const auto groove = dir.filePath(QStringLiteral("groove.obj"));
    write(groove, "v -2 -1 0\nv -2 1 0\nv -1 -1 0\nv -1 1 0\nv 0 -1 -0.05\nv 0 1 -0.05\n"
                  "v 1 -1 0\nv 1 1 0\nv 2 -1 0\nv 2 1 0\n"
                  "f 1 3 4 2\nf 3 5 6 4\nf 5 7 8 6\nf 7 9 10 8\n");
    const auto disk = dir.filePath(QStringLiteral("disk.obj"));
    std::ostringstream diskMesh;
    diskMesh << "v 0 0 0\n";
    constexpr int vertices = 48;
    for (int i = 0; i < vertices; ++i) {
        const auto angle = i * 2 * std::numbers::pi / vertices;
        diskMesh << "v " << 2 * std::cos(angle) << ' ' << 2 * std::sin(angle) << " 0\n";
    }
    for (int i = 0; i < vertices; ++i)
        diskMesh << "f 1 " << i + 2 << ' ' << (i + 1) % vertices + 2 << '\n';
    write(disk, QByteArray::fromStdString(diskMesh.str()));
    return {step, stl, obj, mf, gltf, iges, igs, off, groove, disk};
}

void checkLayout(ViewerWindow &window)
{
    auto &stage = control<QWidget>(window, "stage");
    std::vector<const QWidget *> visible;
    for (const auto *name : {"toolbar", "displayTools", "unitBadge", "orientationCube", "inspector", "measureInspector", "measureInspectorB", "statsInspectorA",
                             "statsInspectorB", "partsA", "partsB", "placeholderA", "placeholderB",
                             "selectModelA", "selectModelB", "modelIdentityA", "modelIdentityB"}) {
        const auto &widget = control<QWidget>(window, name);
        if (!widget.isVisible())
            continue;
        check(stage.rect().contains(widget.geometry()), "layout keeps overlays inside the stage");
        for (const auto *other : visible)
            if (widget.geometry().intersects(other->geometry()))
                throw std::runtime_error(QStringLiteral("%1 at %2 width %3 overlaps %4 at %5 width %6 in stage %7")
                    .arg(widget.objectName()).arg(widget.x()).arg(widget.width())
                    .arg(other->objectName()).arg(other->x()).arg(other->width()).arg(stage.width()).toStdString());
        visible.push_back(&widget);
    }
    const auto &unit = control<QWidget>(window, "unitBadge");
    const auto &displayTools = control<QWidget>(window, "displayTools");
    const auto &settingsOverlay = control<QWidget>(window, "settingsOverlay");
    const auto &cube = control<QWidget>(window, "orientationCube");
    const auto &divider = control<QWidget>(window, "compareDivider");
    const auto &toolbar = control<QWidget>(window, "toolbar");
    check(unit.x() > stage.width() / 2 && unit.y() <= 12, "unit is top-right");
    check(unit.height() == displayTools.height() && unit.y() == displayTools.y(), "unit and display controls match");
    if (settingsOverlay.isVisible()) {
        const int topGap = settingsOverlay.y() - toolbar.geometry().bottom() - 1;
        const int bottomGap = stage.rect().bottom() - settingsOverlay.geometry().bottom();
        check(stage.rect().contains(settingsOverlay.geometry())
                  && std::abs(settingsOverlay.geometry().center().x() - stage.rect().center().x()) <= 1
                  && topGap > 0 && std::abs(topGap - bottomGap) <= 1,
              "settings is centered between the toolbar and the bottom edge");
    }
    check(cube.x() > stage.width() / 2 && cube.y() > stage.height() / 2, "cube is bottom-right");
    if (divider.isVisible() && stage.width() >= 960)
        check(divider.width() == 1 && divider.y() == toolbar.geometry().bottom() + 10,
              "vertical compare divider starts below toolbar with a gap");
}

QPoint eyeCenter(QTreeWidget &tree, QTreeWidgetItem *item)
{
    const auto rect = tree.visualRect(tree.indexFromItem(item, 1));
    check(rect.isValid() && tree.viewport()->rect().contains(rect.center()), "part eye is on screen");
    return rect.center();
}

void secondClick(QWidget &widget, QPoint at)
{
    // Qt replaces the second press of a rapid pair with MouseButtonDblClick.
    mouse(widget, QEvent::MouseButtonDblClick, at, Qt::LeftButton);
    mouse(widget, QEvent::MouseButtonRelease, at, Qt::LeftButton);
}

void checkDeferredParts(ViewerWindow &window, Viewport &viewport, const QTemporaryDir &directory)
{
    occ::handle<TDocStd_Document> document = new TDocStd_Document(TCollection_ExtendedString("BinXCAF"));
    const auto tool = XCAFDoc_DocumentTool::ShapeTool(document->Main());
    const auto leaf = tool->AddShape(BRepPrimAPI_MakeBox(1, 1, 1).Shape(), false);
    const auto root = tool->NewShape();
    for (int i = 0; i < 257; ++i) {
        gp_Trsf move;
        move.SetTranslation(gp_Vec(i * 2, 0, 0));
        tool->AddComponent(root, leaf, TopLoc_Location(move));
    }
    tool->UpdateAssemblies();
    STEPCAFControl_Writer writer;
    check(writer.Transfer(document), "transfer repeated STEP fixture");
    std::ostringstream stream;
    check(writer.WriteStream(stream) == IFSelect_RetDone, "write repeated STEP fixture");
    const auto path = directory.filePath(QStringLiteral("repeated.step"));
    write(path, QByteArray::fromStdString(stream.str()));
    window.openFiles({path});
    waitFor([&] { return control<QLabel>(window, "statsSolids").text() == QStringLiteral("257"); },
            "large STEP statistics can finish before the first frame", 15000);
    auto &tree = control<QTreeWidget>(window, "partTreeA");
    check(!tree.topLevelItemCount(), "defer the large tree until the first frame");
    viewport.presented(0, 0, 0, 0, 0);
    waitFor([&] { return tree.topLevelItemCount() == 1; }, "create the root after presentation");
    auto *item = tree.topLevelItem(0);
    check(!item->childCount(), "collapsed nodes have no materialized children");
    item->setExpanded(true);
    check(item->childCount() == 257, "expand all repeated instances on demand");
    item->setExpanded(false);
    item->setExpanded(true);
    check(item->childCount() == 257, "reopening the branch does not duplicate its children");
    // The prefetch checks above deliberately kept the window hidden.
    if (QApplication::platformName() == QStringLiteral("minimal"))
        viewport.setApi(QRhiWidget::Api::Null);
    window.show();
    settle();
    const auto eye = eyeCenter(tree, item);
    const auto hide = item->toolTip(1);
    click(*tree.viewport(), eye);
    check(item->toolTip(1) != hide && item->child(256)->toolTip(1) != hide, "first click hides the entire branch");
    secondClick(*tree.viewport(), eye);
    check(item->isExpanded() && item->toolTip(1) == hide && item->child(256)->toolTip(1) == hide,
          "second eye click restores the branch without collapsing it");
    const auto childEye = eyeCenter(tree, item->child(0));
    mouse(*tree.viewport(), QEvent::MouseButtonPress, eye, Qt::LeftButton);
    mouse(*tree.viewport(), QEvent::MouseButtonRelease, childEye, Qt::LeftButton);
    check(item->toolTip(1) == hide, "releasing over another eye cancels the click");
    click(*tree.viewport(), childEye);
    check(item->child(0)->toolTip(1) != hide && item->child(1)->toolTip(1) == hide,
          "a child eye changes only its own instance");
    click(*tree.viewport(), eye);
    check(item->child(0)->toolTip(1) == hide && item->isExpanded(), "restore a partially hidden branch");
}

void checkAngleCorner(ViewerWindow &window, Viewport &viewport, int side, bool native)
{
    auto &filter = control<QComboBox>(window, side ? "measurementFilterB" : "measurementFilter");
    auto &finish = control<QToolButton>(window, side ? "finishMeasurementB" : "finishMeasurement");
    auto &value = control<QLabel>(window, side ? "measurementValueB" : "measurementValue");
    filter.setCurrentIndex(filter.findData(int(MeasureFilter::Edge)));
    click(viewport, viewport.project(side, {1,0.005f,0}));
    waitFor([&] { return finish.isVisible(); }, "start measuring a right-angle corner");
    click(viewport, viewport.project(side, {1.995f,1.5f,0}));
    waitFor([&] { return value.text().contains(QStringLiteral("Angle  90.000°")); }, "measure the corner from two edge interiors");
    if (!native)
        return;
    const auto image = control<QWidget>(window, side ? "dimensionB" : "dimensionA").grab().toImage();
    const auto diagonal = viewport.pickTolerance(side) * 3.25f / std::sqrt(2.f);
    const auto arcPoint = viewport.project(side, {2 - diagonal, diagonal, 0}) - viewport.paneRect(side).topLeft();
    const auto pixel = (arcPoint * image.devicePixelRatio()).toPoint();
    bool stroke = false;
    const int radius = int(std::ceil(2 * image.devicePixelRatio()));
    for (int dy = -radius; dy <= radius; ++dy)
        for (int dx = -radius; dx <= radius; ++dx) {
            const auto at = pixel + QPoint(dx, dy);
            if (image.rect().contains(at)) {
                const auto color = image.pixelColor(at);
                stroke |= color.red() > 235 && color.green() > 235 && color.blue() > 235;
            }
        }
    check(stroke, "the native angle arc follows the corner between the two selected edges");
}

void checkResolutionSettings(ViewerWindow &window, Viewport &viewport)
{
    auto &resolution = control<QComboBox>(window, "resolutionSetting");
    check(resolution.count() == 5 && resolution.currentText() == QStringLiteral("Adaptive"),
          "Adaptive remains the default among the five resolution presets");
    const std::array presets{
        std::tuple{"Low", 3, 0.5f},
        std::tuple{"Medium", 1, 0.75f},
        std::tuple{"High", 2, 1.0f},
        std::tuple{"Extra High", 4, 1.5f}
    };
    for (std::size_t n = 0; n < presets.size(); ++n) {
        const auto [name, setting, scale] = presets[n];
        resolution.setCurrentIndex(int(n) + 1);
        const auto pixels = viewport.size() * (viewport.devicePixelRatioF() * scale);
        check(resolution.currentText() == QString::fromLatin1(name)
                  && viewport.renderScale() == scale
                  && (scale == 1.0f ? viewport.fixedColorBufferSize().isEmpty() : viewport.fixedColorBufferSize() == pixels)
                  && QSettings().value(QStringLiteral("resolution")).toInt() == setting,
              "each resolution preset uses the expected buffer size and persisted value");
    }
    resolution.setCurrentIndex(resolution.findText(QStringLiteral("High")));
    resolution.setCurrentIndex(0);
}

void panAndZoom(Viewport &view)
{
    const QPointF center = view.paneRect(0).center();
    const auto to = center + QPointF(16, 8);
    const auto before = view.paneProjection(0);
    mouse(view, QEvent::MouseButtonPress, center, Qt::RightButton);
    mouse(view, QEvent::MouseMove, to, Qt::RightButton);
    mouse(view, QEvent::MouseButtonRelease, to, Qt::RightButton);
    const auto panned = view.paneProjection(0);
    check(panned != before, "pan changes the camera");
    QWheelEvent wheel(center, view.mapToGlobal(center), {}, {0, 120}, Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
    QApplication::sendEvent(&view, &wheel);
    check(view.paneProjection(0) != panned, "wheel zoom changes the camera");
}

void exerciseResolution(QElapsedTimer timer, bool native)
{
    QSettings().setValue(QStringLiteral("languageMode"), QStringLiteral("en"));
    {
        ViewerWindow window(timer, {}, testSlicers());
        auto *viewport = dynamic_cast<Viewport *>(window.findChild<QWidget *>(QStringLiteral("viewport")));
        check(viewport != nullptr, "viewport");
        if (!native)
            viewport->setApi(QRhiWidget::Api::Null);
        window.show();
        settle();
        checkResolutionSettings(window, *viewport);
        QTemporaryDir models;
        const auto modelPath = models.filePath(QStringLiteral("adaptive.obj"));
        write(modelPath, "v 0 0 0\nv 2 0 0\nv 0 3 0\nf 1 2 3\n");
        std::vector<float> scales;
        const auto bufferChanged = QObject::connect(viewport, &QRhiWidget::fixedColorBufferSizeChanged, &window,
            [&](QSize) { scales.push_back(viewport->renderScale()); });
        window.openFiles({modelPath});
        waitFor([&] { return modelReady(window, "A"); }, "load the adaptive resolution fixture");
        if (!native)
            viewport->presented(0, 0, 0, 0, 0); // The minimal platform has no rendered frames.
        waitFor([&] {
            viewport->orbitFromCube({1, 0});
            return viewport->renderScale() == 1.0f;
        }, "adaptive reaches High while the model is continuously rotating");
        check(!scales.empty() && scales.front() == 0.5f && scales.back() == 1.f
              && std::ranges::count(scales, 1.f) == 1 && std::ranges::count(scales, 0.75f) == 0,
              "adaptive goes directly from the first preview to native resolution");
        scales.clear();
        for (int i = 0; i < 10; ++i)
            viewport->orbitFromCube({2, 1});
        panAndZoom(*viewport);
        settle();
        check(scales.empty() && viewport->renderScale() == 1.0f && viewport->fixedColorBufferSize().isEmpty(),
              "rotation, pan and wheel zoom leave the native buffer unchanged");
        control<QToolButton>(window, "compareTool").click();
        const auto otherPath = models.filePath(QStringLiteral("second.obj"));
        write(otherPath, "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
        drop(*viewport, 1, {otherPath});
        waitFor([&] { return modelReady(window, "B"); }, "load another model in comparison");
        check(scales.empty() && viewport->renderScale() == 1.f, "the second pane preserves the first pane's resolution");
        QObject::disconnect(bufferChanged);
        auto &resolution = control<QComboBox>(window, "resolutionSetting");
        resolution.setCurrentIndex(resolution.findText(QStringLiteral("Extra High")));
        if (native)
            check(viewport->grabFramebuffer().size() == viewport->fixedColorBufferSize(),
                  "Extra High renders to the supersampled buffer");
    }
    ViewerWindow restarted(timer, {}, testSlicers());
    check(control<QComboBox>(restarted, "resolutionSetting").currentText() == QStringLiteral("Extra High"),
          "a new viewer restores the saved Extra High resolution");
    for (const auto &[setting, label] : {std::pair{1, "Medium"}, std::pair{2, "High"}}) {
        QSettings().setValue(QStringLiteral("resolution"), setting);
        ViewerWindow previous(timer, {}, testSlicers());
        check(control<QComboBox>(previous, "resolutionSetting").currentText() == QString::fromLatin1(label),
              "previously stored resolution values still select the same preset");
    }
}

void exerciseCustomSlicers(QElapsedTimer timer, const QTemporaryDir &directory)
{
#if defined(Q_OS_MACOS)
    const auto path = directory.filePath(QStringLiteral("Custom Slicer.app"));
    check(QDir().mkpath(path + QStringLiteral("/Contents/MacOS")), "create custom slicer bundle");
    QFile plist(path + QStringLiteral("/Contents/Info.plist"));
    check(plist.open(QIODevice::WriteOnly) && plist.write(R"(
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>slicer</string>
<key>CFBundleIdentifier</key><string>com.apium.test-slicer</string>
<key>CFBundlePackageType</key><string>APPL</string>
</dict></plist>)") > 0, "write custom slicer bundle metadata");
    plist.close();
    QFile executable(path + QStringLiteral("/Contents/MacOS/slicer"));
#elif defined(Q_OS_WIN)
    const auto path = directory.filePath(QStringLiteral("Custom Slicer.exe"));
    QFile executable(path);
#else
    const auto path = directory.filePath(QStringLiteral("Custom Slicer"));
    QFile executable(path);
#endif
    check(executable.open(QIODevice::WriteOnly), "create a custom slicer fixture");
    executable.close();
#ifndef Q_OS_WIN
    check(executable.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner),
          "the custom slicer fixture is executable");
#endif
    const auto slicer = SlicerApplication::fromCustomPath(path);
    check(slicer.isAvailable() && slicer.name == QStringLiteral("Custom Slicer"), "recognize the custom slicer");
    const auto optionName = QStringLiteral("slicerSetting") + slicer.id;
    const auto toolName = QStringLiteral("slicerTool") + slicer.id;
    const auto removeName = QStringLiteral("removeSlicer") + slicer.id;
    const auto openSettings = [](ViewerWindow &window) {
        auto *viewport = dynamic_cast<Viewport *>(&control<QWidget>(window, "viewport"));
        check(viewport != nullptr, "viewport");
        viewport->setApi(QRhiWidget::Api::Null);
        window.show();
        control<QToolButton>(window, "settingsTool").click();
    };
    {
        ViewerWindow window(timer, {}, testSlicers());
        openSettings(window);
        auto &add = control<QToolButton>(window, "addSlicer");
        auto &manage = control<QToolButton>(window, "manageSlicers");
        check(add.isVisible() && manage.isVisible() && !manage.isEnabled()
                  && !add.icon().isNull() && !manage.icon().isNull(),
              "settings shows an add button and disables removal for an empty custom list");
        const auto choose = [&] {
            add.click();
            auto &dialog = control<QFileDialog>(window, "slicerFileDialog");
#if defined(Q_OS_MACOS)
            // The minimal platform lacks the Cocoa picker that selects app bundles as files.
            Q_EMIT dialog.fileSelected(path);
            dialog.reject();
#else
            auto &fileName = control<QLineEdit>(dialog, "fileNameEdit");
            fileName.setText(QDir::toNativeSeparators(path));
            QMetaObject::invokeMethod(&dialog, "accept", Qt::DirectConnection);
#endif
            check(!dialog.isVisible(), "the slicer picker accepts the selected application");
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            check(!window.findChild<QFileDialog *>(QStringLiteral("slicerFileDialog")), "the slicer picker closes");
            QApplication::processEvents();
        };
        choose();
        auto *option = window.findChild<QCheckBox *>(optionName);
        auto *tool = window.findChild<QToolButton *>(toolName);
        auto *remove = window.findChild<QToolButton *>(removeName);
        check(option && option->isChecked() && tool && tool->text() == slicer.name && !tool->isHidden()
                  && remove && remove->isHidden() && manage.isEnabled(),
              "the selected slicer is enabled immediately with its row and toolbar action");
        auto *label = window.findChild<QLabel *>(QStringLiteral("slicerName") + slicer.id);
        check(label && label->text() == slicer.name, "the slicer settings show its display name");
        QTimer::singleShot(0, &window, [&window] {
            auto *dialog = window.findChild<QInputDialog *>();
            check(dialog != nullptr, "double-click opens the slicer name editor");
            dialog->setTextValue(QStringLiteral("AAA Custom Slicer"));
            dialog->accept();
        });
        QMouseEvent doubleClick(QEvent::MouseButtonDblClick, QPointF(5, 5),
                                Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(label, &doubleClick);
        check(label->text() == QStringLiteral("AAA Custom Slicer")
                  && tool->text() == label->text()
                  && QSettings().value(QStringLiteral("slicerNames")).toMap().value(slicer.id).toString() == label->text(),
              "renaming a slicer updates the settings, toolbar, and saved display name");
        choose();
        check(window.findChildren<QCheckBox *>(optionName).size() == 1
                  && QSettings().value(QStringLiteral("customSlicers")).toStringList() == QStringList{path},
              "the same application can only be added once");
        manage.click();
        check(remove->isVisible(), "the header trash shows the custom row's removal action");
        for (const auto &installed : testSlicers())
            check(!window.findChild<QToolButton *>(QStringLiteral("removeSlicer") + installed.id),
                  "detected slicers stay outside removal mode");
        control<QToolButton>(window, "settingsClose").click();
        const auto shortcut = [&window](Qt::Key key) {
            for (auto *candidate : window.findChildren<QShortcut *>())
                if (candidate->keys().contains(QKeySequence(key)))
                    return candidate;
            return static_cast<QShortcut *>(nullptr);
        };
        auto *fullscreen = shortcut(Qt::Key_F12);
        auto *escape = shortcut(Qt::Key_Escape);
        check(fullscreen && escape, "fullscreen and Escape shortcuts exist");
        QMetaObject::invokeMethod(fullscreen, "activated", Qt::DirectConnection);
        check(window.isFullScreen() && control<QWidget>(window, "viewport").isVisible()
                  && !control<QToolButton>(window, "settingsTool").isVisible()
                  && !control<QToolButton>(window, "costEstimatorTool").isVisible()
                  && control<QWidget>(window, "displayTools").isHidden(),
              "F12 shows only the scene in fullscreen");
        QMetaObject::invokeMethod(escape, "activated", Qt::DirectConnection);
        check(!window.isFullScreen() && control<QToolButton>(window, "settingsTool").isVisible(),
              "Escape restores the viewer interface");
        QMetaObject::invokeMethod(fullscreen, "activated", Qt::DirectConnection);
        QMetaObject::invokeMethod(fullscreen, "activated", Qt::DirectConnection);
        check(!window.isFullScreen() && control<QToolButton>(window, "settingsTool").isVisible(),
              "pressing F12 again restores the viewer interface");
        control<QToolButton>(window, "settingsTool").click();
        check(!manage.isChecked() && remove->isHidden(), "reopening settings resets removal mode");
        option->setChecked(false);
    }
    {
        ViewerWindow window(timer, {}, testSlicers());
        openSettings(window);
        auto *option = window.findChild<QCheckBox *>(optionName);
        const auto *tool = window.findChild<QToolButton *>(toolName);
        check(option && !option->isChecked() && tool && tool->isHidden()
                  && tool->text() == QStringLiteral("AAA Custom Slicer"),
              "a new viewer restores the custom slicer name and toolbar preference");
        option->setChecked(true);
        auto &manage = control<QToolButton>(window, "manageSlicers");
        manage.click();
        auto *remove = window.findChild<QToolButton *>(removeName);
        check(remove && remove->isVisible(), "the restored slicer can be removed");
        remove->click();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        check(!window.findChild<QCheckBox *>(optionName) && !window.findChild<QToolButton *>(toolName)
                  && !manage.isEnabled() && !manage.isChecked() && QFileInfo::exists(path)
                  && QSettings().value(QStringLiteral("customSlicers")).toStringList().isEmpty()
                  && !QSettings().value(QStringLiteral("slicerNames")).toMap().contains(slicer.id)
                  && !QSettings().value(QStringLiteral("shownSlicers")).toStringList().contains(slicer.id),
              "removing the custom slicer updates the settings and leaves the application on disk");
    }
    ViewerWindow restarted(timer, {}, testSlicers());
    check(!restarted.findChild<QCheckBox *>(optionName), "the deleted entry stays removed after restart");
    const auto secondPath = directory.filePath(QStringLiteral("Another Slicer.exe"));
    QFile secondExecutable(secondPath);
    check(secondExecutable.open(QIODevice::WriteOnly), "create a second custom slicer fixture");
    secondExecutable.close();
    QSettings().setValue(QStringLiteral("customSlicers"), QStringList{path, secondPath});
    QSettings().setValue(QStringLiteral("shownSlicers"), QStringList{slicer.id,
        SlicerApplication::fromCustomPath(secondPath).id});
    QSettings().setValue(QStringLiteral("slicerNames"), QVariantMap{
        {slicer.id, QStringLiteral("Zulu Slicer")},
        {SlicerApplication::fromCustomPath(secondPath).id, QStringLiteral("Alpha Slicer")}});
    ViewerWindow sorted(timer, {}, testSlicers());
    auto *toolbarLayout = control<QWidget>(sorted, "toolbar").layout();
    auto *firstTool = sorted.findChild<QToolButton *>(toolName);
    auto *secondTool = sorted.findChild<QToolButton *>(QStringLiteral("slicerTool")
        + SlicerApplication::fromCustomPath(secondPath).id);
    check(firstTool && secondTool && toolbarLayout->indexOf(secondTool) < toolbarLayout->indexOf(firstTool),
          "slicer toolbar order follows saved display names across custom applications");
}

void exercise(ViewerWindow &window, Viewport &viewport, const QStringList &paths, bool native, bool measurementOnly)
{
    auto &compare = control<QToolButton>(window, "compareTool");
    auto &exportTool = control<QToolButton>(window, "exportTool");
    const auto checkEmptyTools = [&] {
        check(compare.isEnabled() && control<QToolButton>(window, "settingsTool").isEnabled(),
              "Compare and Settings are available without a model");
        for (const auto *name : {"sectionTool", "statsTool", "measureTool", "alignTool", "exportTool",
                                 "solidDisplay", "meshDisplay", "xrayDisplay", "unitBadge", "slicerOverflow"})
            check(!control<QToolButton>(window, name).isEnabled(), name);
        check(control<QWidget>(window, "orientationCube").isHidden(), "the orientation cube requires a model");
    };
    checkEmptyTools();
    for (const auto *name : {"settingsTool", "sectionTool", "compareTool", "statsTool", "measureTool", "alignTool",
                             "solidDisplay", "meshDisplay", "xrayDisplay"}) {
        auto &tool = control<QToolButton>(window, name);
        const bool wasChecked = tool.isChecked();
        const bool wasEnabled = tool.isEnabled();
        tool.setEnabled(true);
        for (const bool checked : {false, true}) {
            tool.setChecked(checked);
            const auto picture = tool.grab().toImage();
            bool hasRedIcon = false;
            bool hasSelectionBackground = false;
            for (int y = 0; y < picture.height(); ++y)
                for (int x = 0; x < picture.width(); ++x) {
                    const auto color = picture.pixelColor(x, y);
                    hasRedIcon |= color.red() > 150 && color.green() < 55 && color.blue() < 55;
                    hasSelectionBackground |= color == ui::dark.selection;
                }
            check(hasRedIcon == checked && !hasSelectionBackground,
                  "top toolbar uses red icons for checked tools without a selection background");
        }
        tool.setChecked(wasChecked);
        tool.setEnabled(wasEnabled);
    }
    for (const auto *name : {"solidDisplay", "xrayDisplay"}) {
        const auto &tool = control<QToolButton>(window, name);
        for (const auto state : {QIcon::Off, QIcon::On}) {
            const auto image = tool.icon().pixmap(tool.iconSize(), QIcon::Normal, state).toImage();
            check(image.pixelColor(image.width() / 3, image.height() * 7 / 24).alpha() == 0,
                  "display cube faces stay transparent");
        }
    }
    auto slicers = testSlicers();
    std::ranges::stable_sort(slicers, [](const auto &first, const auto &second) {
        return first.name.compare(second.name, Qt::CaseInsensitive) < 0;
    });
    std::vector<QCheckBox *> slicerOptions;
    std::vector<QToolButton *> slicerButtons;
    for (const auto &slicer : slicers) {
        auto *tool = window.findChild<QToolButton *>(QStringLiteral("slicerTool") + slicer.id);
        auto *option = window.findChild<QCheckBox *>(QStringLiteral("slicerSetting") + slicer.id);
        const bool first = slicerButtons.empty();
        check(option && option->isChecked() == first && option->accessibleName() == slicer.name,
              "only the alphabetically first slicer is selected by default");
        slicerOptions.push_back(option);
        check(tool && tool->iconSize() == exportTool.iconSize() && !tool->isEnabled(),
              "installed slicer matches the toolbar icon size and needs an active file");
        check(tool->isHidden() != first, "only the default slicer appears in the toolbar");
        check(tool->text() == slicer.name && tool->toolTip().contains(slicer.name), "installed slicer displays its name");
        slicerButtons.push_back(tool);
        if (native)
            check(!tool->icon().isNull(), "installed slicer shows its logo");
    }
    auto &selectFirstModel = control<QToolButton>(window, "selectModelA");
    auto &selectSecondModel = control<QToolButton>(window, "selectModelB");
    const auto checkModelSelection = [&] {
        const std::array buttons{&selectFirstModel, &selectSecondModel};
        for (int side : {0, 1}) {
            const auto *button = buttons[side];
            const auto pane = viewport.paneRect(side);
            check(button->isVisible() && (button->text() == QStringLiteral("Export")
                      || button->text().startsWith(QStringLiteral("Open in ")))
                      && pane.contains(button->geometry())
                      && std::abs(button->geometry().center().x() - pane.center().x()) <= 1
                      && pane.bottom() - button->geometry().bottom() <= pane.height() / 10,
                  "model selectors are centered near the bottom of their panes");
        }
        checkLayout(window);
    };
    const auto exportMenu = [&](int side = -1, bool chooseWithButton = false) {
        if (side >= 0) {
            exportTool.click();
            checkModelSelection();
            check(QApplication::activePopupWidget() == nullptr, "compare waits for model selection before choosing the format");
            waitFor([&] { return (side == 0 ? selectFirstModel : selectSecondModel).isEnabled(); },
                    "selected model becomes ready for export");
        }
        QStringList options;
        bool correctlyPositioned = false;
        QTimer probe;
        QObject::connect(&probe, &QTimer::timeout, &window, [&] {
            if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                probe.stop();
                const auto &toolbar = control<QWidget>(window, "toolbar");
                const auto belowToolbar = toolbar.mapToGlobal(QPoint(0, toolbar.height() + 4));
                if (menu->objectName() != QStringLiteral("exportFormats") || menu->y() != belowToolbar.y()) {
                    menu->close();
                    return;
                }
                const auto &stage = control<QWidget>(window, "stage");
                const int left = stage.mapToGlobal(QPoint()).x();
                const int center = exportTool.mapToGlobal(QPoint(exportTool.width() / 2, 0)).x();
                int expected = std::clamp(center - menu->width() / 2, left,
                                          left + std::max(0, stage.width() - menu->width()));
                const auto screen = menu->screen()->availableGeometry();
                expected = std::clamp(expected, screen.left(), std::max(screen.left(), screen.right() + 1 - menu->width()));
                correctlyPositioned = std::abs(menu->x() - expected) <= 1;
                for (const auto *action : menu->actions())
                    options.push_back(action->text());
                menu->close();
            }
        });
        probe.start(5);
        if (side == 0) {
            const auto pane = viewport.paneRect(side);
            click(viewport, QPoint(pane.right() - 15, pane.center().y()));
            settle();
            check(options.isEmpty() && selectFirstModel.isVisible(),
                  "clicking the Compare background keeps model selection open");
        }
        if (side < 0)
            exportTool.click();
        else if (chooseWithButton)
            (side == 0 ? selectFirstModel : selectSecondModel).click();
        else
            click(viewport, viewport.paneRect(side).center());
        waitFor([&] { return correctlyPositioned; },
                "export menu centers below the toolbar button within the available width");
        check(!selectFirstModel.isVisible() && !selectSecondModel.isVisible(), "selection hides after choosing a model");
        return options;
    };
    auto &settingsTool = control<QToolButton>(window, "settingsTool");
    auto &settingsClose = control<QToolButton>(window, "settingsClose");
    auto &emptyCard = control<QWidget>(window, "placeholderA");
    const auto &openModel = control<QToolButton>(window, "openModelA");
    const auto &settingsOverlay = control<QScrollArea>(window, "settingsOverlay");
    const auto &settingsBackdrop = control<QWidget>(window, "settingsBackdrop");
    const auto &stage = control<QWidget>(window, "stage");
    check(settingsClose.accessibleName() == QStringLiteral("Close settings") && !settingsClose.icon().isNull()
              && !window.findChild<QToolButton *>(QStringLiteral("settingsOk")),
          "settings has a named close icon and requires no confirmation");
    check(openModel.isEnabled() && openModel.focusPolicy() == Qt::TabFocus,
          "the empty pane can open a model using keyboard focus");
    auto &tooltip = control<QLabel>(window, "overlayTooltip");
    const auto cursor = settingsTool.mapToGlobal(settingsTool.rect().center());
    QHelpEvent help(QEvent::ToolTip, settingsTool.rect().center(), cursor);
    QApplication::sendEvent(&settingsTool, &help);
    check(tooltip.isVisible() && tooltip.text() == settingsTool.toolTip(), "toolbar uses the viewer tooltip");
    check(tooltip.mapToGlobal(QPoint()) == cursor + QPoint(8, 12) && tooltip.height() > 0,
          "tooltip appears close to the cursor");
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&settingsTool, &leave);
    check(!tooltip.isVisible(), "tooltip hides on leaving its control");
    QSize desktopCard, desktopIcon;
    for (const auto size : {QSize(1080, 730), QSize(600, 390)}) {
        window.resize(size);
        QApplication::processEvents();
        if (size.width() == 1080) {
            desktopCard = emptyCard.size();
            desktopIcon = openModel.iconSize();
            check(desktopCard.width() >= 300 && desktopCard.height() >= 124 && desktopIcon.width() >= 40,
                  "desktop drop card and open icon are enlarged");
        } else {
            check(emptyCard.width() < desktopCard.width() && emptyCard.height() < desktopCard.height()
                      && openModel.iconSize().width() < desktopIcon.width(),
                  "drop card and open icon scale down with the window");
        }
        for (const auto *tool : slicerButtons) {
            check(tool->toolButtonStyle() == exportTool.toolButtonStyle() && tool->height() == exportTool.height(),
                  "slicer labels follow the responsive toolbar layout");
            if (size.width() == 600)
                check(tool->toolButtonStyle() == Qt::ToolButtonIconOnly, "narrow toolbar shows slicer icons");
        }
        const auto center = emptyCard.geometry().center();
        check((center - viewport.paneRect(0).center()).manhattanLength() <= 2, "empty pane card is centered");
        settingsTool.click();
        check(settingsBackdrop.isVisible() && settingsBackdrop.geometry() == stage.rect()
                  && stage.children().indexOf(&settingsBackdrop) > stage.children().indexOf(&viewport)
                  && stage.children().indexOf(&settingsBackdrop) < stage.children().indexOf(&settingsOverlay)
                  && settingsOverlay.graphicsEffect(),
              "settings dims the scene and appears above it with a shadow");
        const auto &version = control<QLabel>(window, "settingsVersion");
        const auto &title = control<QLabel>(window, "settingsTitle");
        check(version.isVisible() && version.text() == QStringLiteral("v") + QCoreApplication::applicationVersion()
                  && !version.geometry().intersects(title.geometry())
                  && !version.geometry().intersects(settingsClose.geometry())
                  && std::abs(version.geometry().center().x() - settingsOverlay.widget()->rect().center().x()) <= 1,
              "the settings header centers the full application version");
        check(settingsOverlay.width() <= (size.width() == 600 ? 500 : 800)
                  && settingsOverlay.viewport()->width() >= settingsOverlay.widget()->minimumSizeHint().width(),
              "compact settings fit all controls horizontally");
        check(stage.childAt(settingsTool.mapTo(&stage, settingsTool.rect().center())) == &settingsTool,
              "settings leaves its toolbar button accessible to the pointer");
        check(stage.childAt(QPoint(5, stage.height() / 2)) == &settingsBackdrop,
              "settings intercepts input outside the panel before it reaches the scene");
        check(emptyCard.geometry().center() == center, "Settings leaves the empty card centered");
        checkLayout(window);
        if (size.width() == 600) {
            window.activateWindow();
            QApplication::processEvents();
            escape(settingsClose);
        } else {
            settingsTool.click();
        }
        check(!settingsTool.isChecked() && settingsBackdrop.isHidden(), "the Settings tool and Escape dismiss settings");
    }
    check(!window.findChild<QToolButton *>(QStringLiteral("paneA"))
          && !window.findChild<QToolButton *>(QStringLiteral("paneB")), "compare uses no pane badges");
    auto &measureTool = control<QToolButton>(window, "measureTool");
    auto &measurePanel = control<QWidget>(window, "measurePanel");
    auto &target = control<QLabel>(window, "measurementTarget");
    auto &value = control<QLabel>(window, "measurementValue");
    auto &partsA = control<QWidget>(window, "partsA");
    auto &partsB = control<QWidget>(window, "partsB");
    auto &notice = control<QLabel>(window, "notice");
    auto &unit = control<QToolButton>(window, "unitBadge");
    const auto chooseUnit = [&](const QString &label) {
        bool selected = false;
        QTimer::singleShot(0, &window, [&] {
            if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                for (auto *action : menu->actions()) {
                    if (menu->objectName() == QStringLiteral("unitDropdown") && action->text() == label) {
                        selected = true;
                        action->trigger();
                        break;
                    }
                }
                menu->close();
            }
        });
        unit.click();
        check(selected, "units can be changed directly from the badge");
    };
    auto &dimensionA = control<QWidget>(window, "dimensionA");
    auto &dimensionB = control<QWidget>(window, "dimensionB");
    auto &sectionTool = control<QToolButton>(window, "sectionTool");
    auto &selectSectionA = control<QToolButton>(window, "selectSectionFace");
    auto &selectSectionB = control<QToolButton>(window, "selectSectionFaceB");

    compare.click();
    check(control<QWidget>(window, "openModelB").isVisible(), "manual compare has an empty B slot");
    checkEmptyTools();
    window.resize(600, 390);
    settle();
    checkLayout(window);
    const auto emptyB = control<QWidget>(window, "placeholderB").geometry();
    const auto emptyA = emptyCard.geometry();
    check(emptyA.width() < desktopCard.width() && emptyB.width() < desktopCard.width(),
          "compare cards use their own pane sizes");
    measureTool.click();
    sectionTool.click();
    check(!measureTool.isChecked() && !measurePanel.isVisible()
          && !control<QWidget>(window, "measurePanelB").isVisible() && !sectionTool.isChecked(),
          "model inspectors stay closed while both Compare panes are empty");
    settingsTool.click();
    checkLayout(window);
    check(control<QWidget>(window, "placeholderB").geometry() == emptyB && emptyCard.geometry() == emptyA,
          "Settings leaves both stacked drop cards in place");
    settingsClose.click();
    drop(viewport, 0, {paths[0]});
    checkEmptyTools();
    waitFor([&] { return partsA.isVisible(); }, "load only A in Compare");
    check(sectionTool.isEnabled() && measureTool.isEnabled() && control<QToolButton>(window, "statsTool").isEnabled()
              && control<QToolButton>(window, "meshDisplay").isEnabled()
              && control<QWidget>(window, "orientationCube").isVisible(),
          "model tools are available when one Compare pane has a model");
    sectionTool.click();
    auto &offsetA = control<QSlider>(window, "sectionOffset");
    check(selectSectionA.isChecked() && !selectSectionB.isEnabled() && offsetA.value() == 500,
          "Section enables only the loaded pane and initializes the offset at 50 percent");
    viewport.orient(0, {0,0,1});
    click(viewport, viewport.project(0, {1,1.5f,4}));
    waitFor([&] { return viewport.clipPlane(0).has_value(); }, "pick the front face in A");
    check(offsetA.value() == 500 && viewport.clipPlane(0)->normal == QVector3D(0,0,1)
          && std::abs(viewport.clipPlane(0)->point.z() - 2) < 1e-5,
          "a picked face cuts halfway through the model from the camera side");
    viewport.orient(0, {0,0,-1});
    check(viewport.clipPlane(0)->normal == QVector3D(0,0,1), "view changes preserve the chosen cut direction");
    control<QToolButton>(window, "XY").click();
    check(offsetA.value() == 500 && viewport.clipPlane(0)->normal == QVector3D(0,0,-1)
          && std::abs(viewport.clipPlane(0)->point.z() - 2) < 1e-5,
          "a new axis cut uses the opposite side when viewed from behind");
    viewport.activate(1);
    sectionTool.click();
    check(!sectionTool.isChecked() && !viewport.clipPlane(0)
          && !control<QWidget>(window, "sectionPanelB").isVisible(),
          "the Section toolbar button closes both inspectors and clears the cut with B empty");

    measureTool.click();
    measureTool.click();
    check(!measureTool.isChecked() && !measurePanel.isVisible(), "Measure toggles off with only one model loaded");
    measureTool.click();
    viewport.orient(0, {0,0,1});
    click(viewport, viewport.project(0, {0.005f,0.005f,4}));
    waitFor([&] { return dimensionA.isVisible(); }, "start a measurement with B empty");
    const auto missingCad = paths[0] + QStringLiteral(".step");
    drop(viewport, 0, {missingCad});
    check(!dimensionA.isVisible() && !unit.isEnabled(), "staged replacement suspends the old model's controls");
    auto &loadStatusA = control<QLabel>(window, "loadStatusA");
    waitFor([&] { return loadStatusA.toolTip().startsWith(QStringLiteral("Could not open")); },
            "a failed replacement is reported in A");
    waitFor([&] { return dimensionA.isVisible() && unit.isEnabled() && exportTool.isEnabled(); },
            "failed replacement restores the CAD refinement, export and unfinished measurement");
    viewport.activate(1);
    escape(viewport);
    check(!measureTool.isChecked() && !measurePanel.isVisible() && !dimensionA.isVisible(),
          "Escape closes Measure from the empty pane even when A has an unfinished measurement");

    viewport.activate(0);
    viewport.fit(0);
    drop(viewport, 0, {missingCad});
    drop(viewport, 0, {paths[0]});
    waitFor([&] { return modelReady(window, "A"); },
            "a newer load supersedes the pending replacement and clears its error");
    drop(viewport, 1, {paths[1]});
    waitFor([&] { return partsA.isVisible() && modelReady(window, "B"); }, "STEP + STL loaded");
    check(compare.isChecked() && !partsB.isVisible() && unit.text() == QStringLiteral("mm"),
          "drop order and format-specific explorer");
    waitFor([&] { return exportTool.isEnabled(); }, "loaded CAD enables export after tessellation");
    const auto expanded = partsA.size();
    auto *collapse = partsA.findChild<QToolButton *>(QStringLiteral("collapseParts"));
    check(collapse != nullptr, "parts collapse control");
    collapse->click();
    check(partsA.width() == expanded.width() && partsA.height() < expanded.height(), "parts collapse vertically");
    collapse->click();
    check(partsA.size() == expanded, "parts restore expanded height");
    auto &statsTool = control<QToolButton>(window, "statsTool");
    auto &statistics = control<QLabel>(window, "statsVisibleParts");
    auto &tree = control<QTreeWidget>(window, "partTreeA");
    statsTool.click();
    waitFor([&] { return statistics.isVisible() && statistics.text() == QStringLiteral("1"); }, "one visible STEP part");
    check(control<QLabel>(window, "statsSolids").text() == QStringLiteral("1")
          && control<QLabel>(window, "statsFaces").text() == QStringLiteral("6"), "STEP solids and faces");
    auto &statsA = control<QScrollArea>(window, "statsInspectorA");
    auto &statsB = control<QScrollArea>(window, "statsInspectorB");
    check(statsA.isVisible() && statsB.isVisible() && viewport.paneRect(0).contains(statsA.geometry())
          && viewport.paneRect(1).contains(statsB.geometry()), "stacked comparison shows stats in both panes");
    check(control<QLabel>(window, "statisticsTitle").text() == QStringLiteral("Model Statistics")
          && control<QLabel>(window, "statisticsTitleB").text() == QStringLiteral("Model Statistics"), "shared compare stats title");
    waitFor([&] { return control<QLabel>(window, "statsMeshesB").text() == QStringLiteral("1"); }, "compare B mesh stats");
    checkLayout(window);
    tree.setCurrentItem(tree.topLevelItem(0));
    const auto toggle = [&] {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
        QApplication::sendEvent(&tree, &key);
    };
    toggle();
    waitFor([&] { return statistics.isVisible() && statistics.text() == QStringLiteral("0"); }, "hidden part leaves stats");
    toggle();
    waitFor([&] { return statistics.isVisible() && statistics.text() == QStringLiteral("1"); }, "part restored to stats");
    statsTool.click();
    check(!statsTool.isChecked() && !statsA.isVisible() && !statsB.isVisible(), "clicking Stats again closes both inspectors");
    drop(viewport, 0, {paths[0], paths[1], paths[2]});
    check(notice.isVisible() && partsA.isVisible(), "three-file drop gives feedback without replacement");
    checkLayout(window);
    drop(viewport, 1, {paths[2] + QStringLiteral(".txt")});
    check(notice.text().contains(QStringLiteral(".txt")) && partsA.isVisible(), "unsupported-file feedback");

    window.resize(1080, 730);
    settle();
    check(viewport.paneRect(1).top() == 0, "wide comparison is horizontal");
    statsTool.click();
    check(viewport.paneRect(0).contains(statsA.geometry()) && viewport.paneRect(1).contains(statsB.geometry()),
          "horizontal comparison keeps stats in both panes");
    waitFor([&] { return control<QLabel>(window, "statisticsTitle").height() <= 40; },
            "CAD statistics title stays compact");
    checkLayout(window);
    viewport.orient(0, {0,0,1});
    viewport.orient(1, {0,0,1});
    measureTool.click();
    check(measurePanel.isVisible() && !statsA.isVisible() && !statsB.isVisible(), "Measure replaces Stats");
    const auto dragModel = [&](QPointF from, QPointF to, Qt::MouseButton button, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        mouse(viewport, QEvent::MouseButtonPress, from, button, modifiers);
        mouse(viewport, QEvent::MouseMove, to, button, modifiers);
        mouse(viewport, QEvent::MouseButtonRelease, to, button, modifiers);
    };
    const auto modelCenter = viewport.project(0, {1,1.5f,4});
    const auto beforeOrbit = viewport.orientation(0);
    dragModel(modelCenter, modelCenter + QPointF(42, 22), Qt::LeftButton);
    check(viewport.orientation(0) != beforeOrbit && target.text() == QStringLiteral("Select a feature"),
          "drag rotates without selecting during measurement");
    viewport.orient(0, {0,0,1});
    auto &finish = control<QToolButton>(window, "finishMeasurement");
    auto &finishB = control<QToolButton>(window, "finishMeasurementB");
    auto &measureInspector = control<QScrollArea>(window, "measureInspector");
    auto &measureInspectorB = control<QScrollArea>(window, "measureInspectorB");
    auto &targetB = control<QLabel>(window, "measurementTargetB");
    auto &valueB = control<QLabel>(window, "measurementValueB");
    auto &filterA = control<QComboBox>(window, "measurementFilter");
    auto &filterB = control<QComboBox>(window, "measurementFilterB");
    auto &decimalsA = control<QComboBox>(window, "measurementDecimals");
    auto &unitA = control<QComboBox>(window, "measurementUnit");
    auto &unitB = control<QComboBox>(window, "measurementUnitB");
    const auto selectFilter = [&](QComboBox &combo, MeasureFilter filter) { combo.setCurrentIndex(combo.findData(int(filter))); };
    const auto inspectorsFit = [&] {
        return measureInspector.isVisible() && measureInspectorB.isVisible()
            && viewport.paneRect(0).contains(measureInspector.geometry())
            && viewport.paneRect(1).contains(measureInspectorB.geometry())
            && measureInspector.height() > 45 && measureInspectorB.height() > 45;
    };
    check(inspectorsFit() && measureInspector.width() == 280 && measureInspectorB.width() == 280,
          "both inspectors use a stable width in horizontal Compare");
    const MeasureSource darkSurface{0, {}, {0,0,1}, {0,0,0}};
    const MeasureSource lightSurface{0, {}, {0,0,1}, {1,1,1}};
    const MeasureSource redSurface{1, {}, {0,0,1}, {0.83f,0.016f,0.043f}};
    check(viewport.measurementInk(1, {lightSurface}).stroke == Qt::white,
          "measurement contrast uses the red surface when original colors are off");
    viewport.setShowOriginalModelColors(true);
    check(viewport.measurementInk(0, {darkSurface}).stroke == Qt::white
          && viewport.measurementInk(1, {lightSurface}).stroke == Qt::black
          && viewport.measurementInk(0, {redSurface}).stroke == Qt::white,
          "measurement contrast follows each surface independently");
    viewport.setShowOriginalModelColors(false);
    checkLayout(window);
    auto &clearB = control<QToolButton>(window, "clearMeasurementB");
    const auto edgeHover = viewport.project(1, {1,-0.01f,0});
    check(filterB.currentData() == int(MeasureFilter::Auto), "measurement defaults to automatic snapping");
    mouse(viewport, QEvent::MouseMove, edgeHover);
    waitFor([&] { return dimensionB.isVisible(); }, "Auto previews the nearby mesh edge before a click");
    check(targetB.text() == QStringLiteral("Select a feature") && valueB.isHidden(), "edge hover leaves the selection empty");
    click(viewport, edgeHover);
    waitFor([&] { return valueB.text().contains(QStringLiteral("Length")) && valueB.text().contains(QStringLiteral("2.000")); },
            "click commits the automatically previewed edge");
    clearB.click();
    selectFilter(filterA, MeasureFilter::Plane);
    selectFilter(filterB, MeasureFilter::Point);
    click(viewport, viewport.project(0, {1,1.5f,4}));
    waitFor([&] { return target.text() == QStringLiteral("Select second feature") && dimensionA.isVisible(); },
            "first STEP plane starts a measurement on A");
    const auto beforePan = viewport.project(0, {1,1.5f,4});
    dragModel(beforePan, beforePan + QPointF(28, -24), Qt::LeftButton, Qt::ShiftModifier);
    check(viewport.project(0, {1,1.5f,4}) != beforePan && target.text() == QStringLiteral("Select second feature"),
          "shift drag pans and preserves the selected feature");
    check(finish.isHidden() && measureInspector.verticalScrollBar()->maximum() == 0,
          "the inspector fits and Apply is reserved for a valid result");

    viewport.fit(0);
    viewport.orient(0, {0,0,1});
    click(viewport, viewport.project(1, {0.005f,0.005f,0}));
    // Leave B before the first pick reaches the UI.
    mouse(viewport, QEvent::MouseMove, viewport.project(0, {1,1.5f,4}));
    waitFor([&] {
        return targetB.text() == QStringLiteral("Select second feature") && dimensionB.isVisible()
            && dimensionA.isVisible() && target.text() == QStringLiteral("Select second feature");
    }, "both panes retain an independent partial measurement");

    window.resize(935, 550);
    settle();
    check(viewport.paneRect(1).left() == 0 && viewport.paneRect(1).top() > 0 && inspectorsFit(),
          "narrow comparison stacks both inspectors within their panes");
    checkLayout(window);
    window.resize(600, 390);
    settle();
    check(inspectorsFit(), "both inspectors fit at minimum window size");
    check(measureInspectorB.horizontalScrollBar()->maximum() == 0,
          "the measurement panel fits its contents horizontally at minimum window size");
    auto &languageChoice = control<QComboBox>(window, "languageSetting");
    languageChoice.setCurrentIndex(languageChoice.findData(QStringLiteral("fr")));
    settle();
    check(inspectorsFit() && measureInspector.horizontalScrollBar()->maximum() == 0
          && measureInspectorB.horizontalScrollBar()->maximum() == 0,
          "longer translated labels remain usable at minimum window size");
    languageChoice.setCurrentIndex(languageChoice.findData(QStringLiteral("en")));
    window.resize(935, 550);
    settle();

    viewport.activate(1);
    escape(viewport);
    waitFor([&] { return targetB.text() == QStringLiteral("Select a feature") && !dimensionB.isVisible(); },
            "Escape resets the active pane");
    check(target.text() == QStringLiteral("Select second feature") && dimensionA.isVisible(),
          "Escape in B preserves the partial measurement in A");
    click(viewport, viewport.project(1, {0.005f,0.005f,0}));
    waitFor([&] { return targetB.text() == QStringLiteral("Select second feature"); }, "restart B point measurement");
    click(viewport, viewport.project(1, {1.995f,2.995f,0}));
    waitFor([&] { return valueB.isVisible() && valueB.text().contains(QStringLiteral("3.606")); },
            "mesh corners snap to the point distance");

    viewport.orient(0, {0,0,-1});
    click(viewport, viewport.project(0, {1,1.5f,0}));
    waitFor([&] { return value.isVisible() && value.text().contains(QStringLiteral("4.000 mm")); },
            "A resumes independently and measures between planes");
    unitA.setCurrentIndex(unitA.findData(QStringLiteral("cm")));
    decimalsA.setCurrentIndex(decimalsA.findData(2));
    check(value.text().contains(QStringLiteral("0.40 cm")) && valueB.text().contains(QStringLiteral("3.606")),
          "local units and precision reformat only the owning result");
    viewport.orient(1, {0,0,1});

    checkAngleCorner(window, viewport, 1, native);
    click(viewport, viewport.project(1, {0.45f,0.005f,0}));
    waitFor([&] { return finishB.isVisible() && valueB.text().contains(QStringLiteral("2.000")); },
            "first straight edge previews a length immediately");
    click(viewport, viewport.project(1, {1.55f,2.995f,0}));
    waitFor([&] { return valueB.text() == QStringLiteral("Distance to line  3.000\nAngle  0.000°"); },
            "parallel-line distance is independent of the hit positions");
    auto &decimalPlaces = control<QComboBox>(window, "decimalPlacesSetting");
    settingsTool.click();
    check(settingsOverlay.isVisible() && !measureTool.isChecked() && !measureInspector.isVisible()
          && !measureInspectorB.isVisible(), "Settings replaces both measurement inspectors");
    const auto settingsFile = QSettings().fileName();
    decimalPlaces.setCurrentIndex(1);
    measureTool.click();
    check(!settingsOverlay.isVisible() && valueB.text() == QStringLiteral("Distance to line  3.0\nAngle  0.0°")
          && value.text().contains(QStringLiteral("0.40 cm")), "only an inherited precision follows the viewer setting");
    waitFor([&] {
        QFile persisted(settingsFile);
        return persisted.open(QIODevice::ReadOnly | QIODevice::Text) && persisted.readAll().contains("decimalPlaces=1\n");
    }, "the measurement precision is automatically written to disk");
    settingsTool.click();
    decimalPlaces.setCurrentIndex(3);
    settingsClose.click();

    measureTool.click();
    click(viewport, viewport.project(1, {1,0.005f,0}));
    waitFor([&] { return finishB.isVisible(); }, "one edge allows Apply");
    settingsTool.click();
    measureTool.click();
    check(!finishB.isVisible() && targetB.text() == QStringLiteral("Select a feature"),
          "switching tools clears the pending measurement");
    click(viewport, viewport.project(1, {1,0.005f,0}));
    waitFor([&] { return finishB.isVisible(); }, "the edge can be applied after reopening Measure");
    finishB.click();
    check(finishB.isHidden() && targetB.text() == QStringLiteral("Select a feature")
          && valueB.text().contains(QStringLiteral("2.000")), "Apply keeps a single-feature result");
    unitB.setCurrentIndex(unitB.findData(QStringLiteral("in")));
    check(valueB.text().contains(QStringLiteral("2.000 in*")) && valueB.text().contains(QStringLiteral("Assumed source unit in")),
          "unitless mesh explains the assumed source unit");

    selectFilter(filterB, MeasureFilter::ThreePointCircle);
    const auto circlePoint = [&](QVector3D point) { click(viewport, viewport.project(1, point)); };
    circlePoint({0.25f,0.25f,0});
    waitFor([&] { return targetB.text() == QStringLiteral("Select circle point 2 of 3"); }, "manual circle first point");
    circlePoint({1.75f,0.25f,0});
    waitFor([&] { return targetB.text() == QStringLiteral("Select circle point 3 of 3"); }, "manual circle second point");
    circlePoint({1,0.25f,0});
    waitFor([&] { return targetB.text().contains(QStringLiteral("different point")); }, "reject collinear third point");
    circlePoint({0.25f,1.75f,0});
    waitFor([&] { return finishB.isVisible() && valueB.text().contains(QStringLiteral("2.121")); },
            "replacement point produces an approximate circle");
    check(valueB.text().contains(QStringLiteral("≈")), "manual reconstruction is marked as approximate");
    finishB.click();
    circlePoint({0.25f,0.25f,0});
    waitFor([&] { return targetB.text() == QStringLiteral("Select circle point 2 of 3"); }, "B starts another circle");

    compare.click();
    check(!compare.isChecked() && measureInspectorB.isHidden() && !dimensionB.isVisible() && value.isVisible(),
          "closing B cancels its pending selection and preserves A");
    compare.click();
    check(modelReady(window, "B") && inspectorsFit()
          && targetB.text() == QStringLiteral("Select circle point 1 of 3") && valueB.text().contains(QStringLiteral("2.121"))
          && filterB.currentData() == int(MeasureFilter::ThreePointCircle) && unitB.currentData() == QStringLiteral("in"),
          "reopening Compare restores B result and settings");
    const auto measureCapture = qEnvironmentVariable("APIUM_MEASURE_CAPTURE");
    if (native && !measureCapture.isEmpty()) {
        notice.hide();
        window.resize(1200, 735);
        settle();
        check(window.grab().save(measureCapture), "capture the native measurement inspector");
    }

    viewport.orient(0, {0,0,1});
    click(viewport, viewport.project(0, {1,1.5f,4}));
    waitFor([&] { return target.text() == QStringLiteral("Select second feature"); }, "A starts measuring again");
    drop(viewport, 0, {paths[2]});
    waitFor([&] { return partsA.isHidden() && modelReady(window, "A"); },
            "single drop replaces hovered pane and hides STEP explorer");
    check(target.text() == QStringLiteral("Select a feature") && value.isHidden() && valueB.isVisible(),
          "replacement clears geometry on A and preserves B");
    drop(viewport, 1, {paths[9]});
    waitFor([&] { return modelReady(window, "B") && valueB.isHidden(); },
            "load mesh disk for automatic circle hover");
    selectFilter(filterB, MeasureFilter::Auto);
    viewport.orient(1, {0,0,1});
    const auto circleHover = viewport.project(1, {2.01f,0,0});
    mouse(viewport, QEvent::MouseMove, circleHover);
    waitFor([&] { return dimensionB.isVisible(); }, "Auto previews the mesh circle before a click");
    check(targetB.text() == QStringLiteral("Select a feature") && valueB.isHidden(), "circle hover leaves the selection empty");
    click(viewport, circleHover);
    waitFor([&] { return valueB.text().contains(QStringLiteral("Diameter")) && valueB.text().contains(QStringLiteral("4.000")); },
            "click commits the automatically previewed circle");
    if (measurementOnly)
        return;


    window.resize(1080, 730);
    settle();
    drop(viewport, 1, {paths[2], paths[3]});
    waitFor([&] { return modelReady(window, "A")
                      && modelReady(window, "B"); }, "OBJ + 3MF loaded");
    viewport.activate(1);
    check(unit.text() == QStringLiteral("in"), "3MF unit follows the active pane");
    viewport.activate(0);
    if (native) {
        waitFor([&] { return viewport.renderScale() == 1.0f; }, "adaptive restores native display resolution");
        settle();
    }
    statsTool.click();
    auto &openEdges = control<QLabel>(window, "statsBoundaryEdges");
    if (native)
        check(openEdges.isVisible() && openEdges.text() == QStringLiteral("4"), "mesh stats are ready on first open");
    waitFor([&] { return openEdges.isVisible() && openEdges.text() == QStringLiteral("4"); }, "mesh open edges");
    check(control<QLabel>(window, "statsMeshes").text() == QStringLiteral("1"), "mesh count");
    check(control<QLabel>(window, "statsUniqueMeshes").text() == QStringLiteral("1")
          && control<QLabel>(window, "statsDiagonal").text() == QStringLiteral("3.606"), "mesh counts and diagonal");
    auto &bounds = control<QLabel>(window, "statsBounds");
    check(bounds.text() == QStringLiteral("X 2.000\nY 3.000\nZ 0.000"), "complete mesh bounding box");
    chooseUnit(QStringLiteral("cm"));
    check(unit.text() == QStringLiteral("cm*") && bounds.text().startsWith(QStringLiteral("X 2.000 cm")),
          "unitless mesh keeps its numeric dimensions in the assigned unit");
    chooseUnit(QStringLiteral("Use default unit"));
    viewport.activate(1);
    auto &fileBounds = control<QLabel>(window, "statsBoundsB");
    waitFor([&] { return fileBounds.text().startsWith(QStringLiteral("X 1.000 in")); }, "3MF reports its file unit");
    chooseUnit(QStringLiteral("cm"));
    check(unit.text() == QStringLiteral("cm") && fileBounds.text().startsWith(QStringLiteral("X 2.540 cm")),
          "changing the display unit converts dimensions from the file units");
    chooseUnit(QStringLiteral("Use file unit"));
    check(unit.text() == QStringLiteral("in"), "the original file unit can be restored");
    viewport.activate(0);
    auto &copyBounds = control<QToolButton>(window, "statsBoundsCopy");
    copyBounds.click();
    check(QApplication::clipboard()->text() == bounds.text(), "bounding box copies directly to the clipboard");
    check(copyBounds.graphicsEffect() && copyBounds.graphicsEffect()->isEnabled(), "copy briefly lights the icon");
    waitFor([&] { return !copyBounds.graphicsEffect()->isEnabled(); }, "copy glow ends automatically");
    statsTool.click();
    if (native) {
        viewport.orient(0, {0,0,1});
        waitFor([&] { return viewport.renderScale() == 1.0f; }, "mesh reaches native resolution");
        const auto onFace = viewport.project(0, {0.7f,1.5f,0});
        const auto onDiagonal = viewport.project(0, {1,1.5f,0});
        const auto sample = [&](const QImage &image, QPointF point) {
            return image.pixelColor((point * viewport.devicePixelRatioF()).toPoint());
        };
        const auto solid = sample(viewport.grabFramebuffer(), onFace);
        control<QToolButton>(window, "xrayDisplay").click();
        const auto xray = viewport.grabFramebuffer();
        const auto translucent = sample(xray, onFace);
        check(translucent.red() > ui::dark.scene.red() && translucent.red() < solid.red(),
              "X-ray shows a translucent surface");
        const auto pixel = (onDiagonal * viewport.devicePixelRatioF()).toPoint();
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx)
                check(xray.pixelColor(pixel + QPoint(dx,dy)) == translucent, "X-ray omits triangle edges");
        control<QToolButton>(window, "solidDisplay").click();
    }
    viewport.activate(1);
    drop(viewport, 1, {paths[1] + QStringLiteral(".stl")});
    auto &errorB = control<QLabel>(window, "loadStatusB");
    waitFor([&] { return errorB.isVisible() && errorB.toolTip().startsWith(QStringLiteral("Could not open")); },
            "file error appears in the target pane");
    check(unit.text() == QStringLiteral("in") && modelReady(window, "A"),
          "a failed replacement keeps both loaded models");
    checkLayout(window);
    drop(viewport, 1, {paths[3]});
    waitFor([&] { return modelReady(window, "B"); }, "replacement clears pane error");
    const auto origin = viewport.paneRect(1).center();
    const auto pan = QPointF(20000, 20000);
    viewport.fit(1);
    dragModel(origin, origin + pan, Qt::RightButton);
    const auto standardLimit = viewport.project(1, {});
    viewport.fit(1);
    sectionTool.click();
    check(selectSectionA.isChecked() && selectSectionB.isChecked()
          && control<QWidget>(window, "sectionPanel").isVisible()
          && control<QWidget>(window, "sectionPanelB").isVisible(),
          "Section opens both panels ready to pick a face");
    dragModel(origin, origin + pan, Qt::LeftButton, Qt::ShiftModifier);
    check((viewport.project(1, {}) - standardLimit).manhattanLength() < 0.1 && selectSectionB.isChecked(),
          "Section navigation preserves normal pan limits and face selection");
    const auto faceCenter3mf = 25.4f / 3;
    const std::array surfacePoints{QVector3D(faceCenter3mf,faceCenter3mf,0), QVector3D(faceCenter3mf,0,faceCenter3mf),
        QVector3D(0,faceCenter3mf,faceCenter3mf), QVector3D(faceCenter3mf,faceCenter3mf,faceCenter3mf)};
    check(std::ranges::any_of(surfacePoints, [&](QVector3D point) {
        return viewport.paneRect(1).contains(viewport.project(1, point).toPoint());
    }), "compare and tool panning keeps model geometry within the viewport");
    viewport.fit(1);
    viewport.activate(0);
    viewport.orient(1, {0,0,1});
    control<QToolButton>(window, "XYB").click();
    auto &offset = control<QSlider>(window, "sectionOffsetB");
    const auto *sectionViewport = control<QScrollArea>(window, "inspectorB").viewport();
    const auto fitsSection = [&](const QWidget &child) {
        return sectionViewport->rect().contains(QRect(child.mapTo(sectionViewport, QPoint{}), child.size()));
    };
    waitFor([&] {
        return fitsSection(offset) && fitsSection(control<QToolButton>(window, "YZB"))
            && fitsSection(control<QToolButton>(window, "clearSectionB"));
    }, "the section slider, third axis and clear button fit inside the panel");
    const auto labels = offset.parentWidget()->findChildren<QLabel *>();
    const auto sliderLabel = std::ranges::find_if(labels, [&](const QLabel *label) { return label->buddy() == &offset; });
    check(sliderLabel != labels.end()
          && std::abs((*sliderLabel)->geometry().center().y() - offset.geometry().center().y()) <= 1,
          "the section offset slider aligns vertically with its label");
    check(offset.value() == 500 && offset.isEnabled() && viewport.clipPlane(1)->normal == QVector3D(0,0,1),
          "axis section starts at 50 percent and clips toward the active camera");
    offset.setValue(offset.minimum());
    check(std::abs(viewport.clipPlane(1)->point.z()) < 1e-5,
          "minimum section offset reaches the first model surface");
    offset.setValue(offset.maximum());
    check(std::abs(viewport.clipPlane(1)->point.z() - 25.4f) < 1e-4,
          "maximum section offset reaches the last model surface");
    offset.setValue(offset.maximum() - 1);
    check(viewport.clipPlane(1)->point.z() < 25.4f && viewport.clipPlane(1)->point.z() > 25.3f,
          "section moves immediately inside the end of the slider without a dead range");
    offset.setValue(200);
    auto &invert = control<QToolButton>(window, "invertSectionB");
    invert.click();
    check(invert.isChecked() && offset.value() == 200 && viewport.clipPlane(1)->normal == QVector3D(0,0,-1),
          "invert reverses the normal and preserves the offset");
    viewport.activate(0);
    check(!control<QToolButton>(window, "invertSection").isChecked()
          && !control<QSlider>(window, "sectionOffset").isEnabled()
          && !viewport.clipPlane(0) && selectSectionA.isChecked() && !selectSectionB.isChecked(),
          "the axis action in B leaves A unchanged");
    viewport.activate(1);
    check(invert.isChecked() && offset.value() == 200, "section state follows B");

    control<QToolButton>(window, "clearSectionB").click();
    check(sectionTool.isChecked() && selectSectionB.isChecked() && !viewport.clipPlane(1)
          && control<QWidget>(window, "sectionPanelB").isVisible(),
          "clearing the cut in B leaves both Section panels open");
    viewport.orient(1, {1,-1,1});
    auto &cube = control<QWidget>(window, "orientationCube");
    settle();
    const auto cubePoint = [&](QVector3D point) {
        const auto view = viewport.orientation(1).conjugated().rotatedVector(point);
        return QPointF(cube.width()*0.5, cube.height()*0.52)
            + QPointF(view.x(), -view.y()) * (cube.width()*0.216);
    };
    mouse(cube, QEvent::MouseMove, cubePoint({0,0,1}));
    const auto faceImage = cube.grab().toImage();
    for (const auto point : {QVector3D(-0.75f,0,1), QVector3D(0.75f,0,1)})
        check(faceImage.pixelColor((cubePoint(point) * faceImage.devicePixelRatio()).toPoint()) == ui::faceHighlight,
              "section hover fills the entire cube face");
    const auto sectionCamera = viewport.orientation(1);
    // An outer tile still selects the flat face, rather than an edge view.
    click(cube, cubePoint({0.75f,0,1}));
    check(!selectSectionB.isChecked() && viewport.clipPlane(1)
          && viewport.clipPlane(1)->normal == QVector3D(0,0,1)
          && std::abs(viewport.clipPlane(1)->point.z() - 12.7f) < 1e-4
          && viewport.orientation(1) == sectionCamera && !viewport.clipPlane(0),
          "cube face sets the active pane's centered section without rotating the camera");
    control<QToolButton>(window, "clearSectionB").click();
    viewport.orient(0, {0,0,1});
    viewport.orient(1, {0,1,1});
    const auto otherCamera = viewport.orientation(1);
    viewport.activate(0);
    const auto faceCenter = viewport.project(0, {1,1.5f,0});
    waitFor([&] { return viewport.faceTargetAt(0, {{1,1.5f,10}, {0,0,-1}}).has_value(); },
            "Section offers the rounded target on the flat model");
    if (native) {
        waitFor([&] { return viewport.renderScale() == 1.0f; }, "adaptive resolution reaches native scale");
        const auto pixel = (faceCenter * viewport.devicePixelRatioF()).toPoint();
        const auto surface = viewport.grabFramebuffer().pixelColor(pixel);
        mouse(viewport, QEvent::MouseMove, faceCenter);
        settle();
        check(viewport.grabFramebuffer().pixelColor(pixel) != surface,
              "section hover brightens the selectable region");
        const auto capture = qEnvironmentVariable("APIUM_TEST_CAPTURE");
        if (!capture.isEmpty())
            check(window.grab().save(capture), "save native viewer capture");
    }
    click(viewport, faceCenter);
    waitFor([&] { return !selectSectionA.isChecked() && viewport.clipPlane(0).has_value(); },
            "Section accepts the clicked model face");
    check(!control<QSlider>(window, "sectionOffset").isEnabled() && std::abs(viewport.clipPlane(0)->point.z()) < 1e-5,
          "flat model keeps the selected face plane and disables its zero-width offset range");
    control<QToolButton>(window, "clearSection").click();
    auto &alignTool = control<QToolButton>(window, "alignTool");
    alignTool.click();
    alignTool.click();
    check(!alignTool.isChecked(), "clicking Align view again cancels face picking");
    alignTool.click();
    click(viewport, viewport.project(0, {1,1.5f,0}));
    waitFor([&] { return !control<QToolButton>(window, "alignTool").isChecked(); }, "Align accepts the clicked planar face");
    check(viewport.orientation(0).rotatedVector({0,0,1}).z() > 0.999f && viewport.orientation(1) == otherCamera,
          "Align changes only its picked pane");
    viewport.setLinked(false);
    viewport.orient(0, {0,0,1});
    viewport.orient(1, {0,-1,0});
    viewport.activate(0);
    settle();
    const auto beforeSnap = viewport.orientation(0);
    // With Top square-on, the right middle tile chooses the +X,+Z edge view.
    click(cube, cube.rect().center() + QPoint(cube.width() * 16 / 100, 2));
    const auto axis = QVector3D(1,0,1).normalized();
    check(viewport.orientation(0) == beforeSnap, "cube click starts animation without an immediate jump");
    QElapsedTimer snapClock;
    snapClock.start();
    waitFor([&] {
        return viewport.orientation(0) != beforeSnap
            && QVector3D::dotProduct(viewport.orientation(0).rotatedVector({0,0,1}), axis) < 0.9999f;
    }, "cube snap passes through an intermediate angle");
    waitFor([&] {
        return snapClock.elapsed() >= 180
            && QVector3D::dotProduct(viewport.orientation(0).rotatedVector({0,0,1}), axis) > 0.99999f;
    }, "fast cube snap finishes");
    for (int side : {0, 1})
        check(QVector3D::dotProduct(viewport.orientation(side).rotatedVector({0,0,1}), axis) > 0.999f,
              "45 degree cube tile sets both cameras when unlinked");
    const auto from = QPointF(cube.rect().center());
    const auto startOrientation = viewport.orientation(0);
    const auto pivot = viewport.project(0, {1,1.5f,0});
    mouse(cube, QEvent::MouseButtonPress, from, Qt::LeftButton);
    check(viewport.orientation(0) == startOrientation, "mouse press does not snap before dragging");
    const auto to = from + QPointF(25, 16);
    QMouseEvent drag(QEvent::MouseMove, to, cube.mapToGlobal(to), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&cube, &drag);
    const auto draggedOrientation = viewport.orientation(0);
    check(draggedOrientation != startOrientation, "gimbal drag rotates the active pane");
    check(std::abs(QQuaternion::dotProduct(viewport.orientation(1), draggedOrientation)) > 0.99999f,
          "gimbal drag rotates the other pane to the same angle");
    check((viewport.project(0, {1,1.5f,0}) - pivot).manhattanLength() < 0.1, "gimbal drag keeps the model centered");
    mouse(cube, QEvent::MouseButtonRelease, to, Qt::LeftButton);
    check(viewport.orientation(0) == draggedOrientation, "releasing a drag keeps the angled view");
    viewport.orient(0, {0,0,-1}, true);
    viewport.orient(1, {0,0,-1}, true);
    snapClock.restart();
    waitFor([&] { return snapClock.elapsed() >= 40; }, "advance interrupted snap");
    viewport.orbitFromCube({8,4});
    const std::array interrupted{viewport.orientation(0), viewport.orientation(1)};
    snapClock.restart();
    waitFor([&] { return snapClock.elapsed() >= 200; }, "wait past interrupted snap duration");
    check(viewport.orientation(0) == interrupted[0] && viewport.orientation(1) == interrupted[1],
          "manual orbit cancels the snap immediately and keeps control after its previous end time");

    viewport.orient(0, {1,-1,1});
    settle();
    const auto project = [&](QVector3D point) {
        const auto view = viewport.orientation(0).conjugated().rotatedVector(point);
        return QPointF(cube.width()*0.5, cube.height()*0.52)
            + QPointF(view.x(), -view.y()) * (cube.width()*0.216);
    };
    const auto front = project({0.75f,-1,0.75f});
    mouse(cube, QEvent::MouseMove, front);
    const auto highlight = cube.grab().toImage();
    for (const auto p : {front, project({1,-0.75f,0.75f}), project({0.75f,-0.75f,1})}) {
        const auto pixel = (p * highlight.devicePixelRatio()).toPoint();
        bool filled = false;
        const int radius = qRound(2 * highlight.devicePixelRatio());
        for (int dy = -radius; dy <= radius; ++dy)
            for (int dx = -radius; dx <= radius; ++dx)
                filled |= highlight.pixelColor(pixel + QPoint(dx, dy)) == ui::cube.hover;
        check(filled, "hover highlights all visible corner tiles");
    }

    viewport.orient(viewport.activeSide(), {0,0,1});
    const auto beforeSettings = viewport.orientation(viewport.activeSide());
    control<QToolButton>(window, "settingsTool").click();
    settle();
    check(settingsOverlay.isVisible() && viewport.orientation(viewport.activeSide()) == beforeSettings,
          "Settings opens and preserves the camera");
    QKeyEvent viewKey(QEvent::KeyPress, Qt::Key_1, Qt::NoModifier);
    QApplication::sendEvent(&settingsClose, &viewKey);
    settle();
    check(viewport.orientation(viewport.activeSide()) == beforeSettings,
          "camera shortcuts do not move the view behind Settings");
    auto &settings = control<QWidget>(window, "settingsPanel");
    check(settings.findChildren<QCheckBox *>().size() == qsizetype(slicers.size()) + 6,
          "settings offers the rendering, camera, legacy and installed slicer switches");
    const auto combos = settings.findChildren<QComboBox *>();
    check(combos.size() == 7, "settings controls include currency");
    auto *language = &control<QComboBox>(window, "languageSetting");
    auto *currency = &control<QComboBox>(window, "currencySetting");
    auto *theme = &control<QComboBox>(window, "themeSetting");
    check(language == combos.front() && language->y() < currency->y() && currency->y() < theme->y(),
          "language and currency are the first settings");
    const QStringList languageCodes{QStringLiteral("en"), QStringLiteral("de"), QStringLiteral("zh_CN"),
        QStringLiteral("hi"), QStringLiteral("es"), QStringLiteral("fr"), QStringLiteral("ar"), QStringLiteral("system")};
    const QStringList settingsCaptions{QStringLiteral("Settings"), QStringLiteral("Einstellungen"), QStringLiteral("设置"),
        QStringLiteral("सेटिंग्स"), QStringLiteral("Ajustes"), QStringLiteral("Paramètres"), QStringLiteral("الإعدادات")};
    check(language->count() == languageCodes.size(), "settings offers all supported languages");
    for (int i = 0; i < language->count(); ++i) {
        check(language->itemData(i).toString() == languageCodes[i], "languages appear in the requested order");
        check(!language->itemIcon(i).isNull(), "language selector keeps its icon for every selected language");
    }
    auto &linked = control<QCheckBox>(window, "linkedCamerasSwitch");
    check(linked.isChecked() && linked.accessibleName() == QStringLiteral("Link cameras"),
          "camera switch defaults to on and has a name");
    linked.click();
    check(!linked.isChecked() && !QSettings().value(QStringLiteral("linkedCameras")).toBool(),
          "camera switch saves the disabled state");
    QKeyEvent spaceDown(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
    QKeyEvent spaceUp(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
    QApplication::sendEvent(&linked, &spaceDown);
    QApplication::sendEvent(&linked, &spaceUp);
    check(linked.isChecked() && QSettings().value(QStringLiteral("linkedCameras")).toBool(),
          "camera switch supports the Space key");
    auto *appearance = QApplication::styleHints();
    check(theme->count() == 3 && theme->itemText(2) == QStringLiteral("System"), "settings offers the system theme");
    theme->setCurrentIndex(2);
    const auto checkTheme = [&](const ui::Colors &colors) { return qApp->palette().color(QPalette::Base) == colors.panel; };
    check(checkTheme(appearance->colorScheme() == Qt::ColorScheme::Light ? ui::light : ui::dark)
              && QSettings().value(QStringLiteral("theme")).toString() == QStringLiteral("system"),
          "system theme applies the current appearance and persists the selection");
    for (const auto scheme : {Qt::ColorScheme::Dark, Qt::ColorScheme::Light}) {
        appearance->setColorScheme(scheme);
        if (appearance->colorScheme() == scheme)
            check(checkTheme(scheme == Qt::ColorScheme::Light ? ui::light : ui::dark), "system theme follows appearance changes");
    }
    appearance->unsetColorScheme();
    theme->setCurrentIndex(0);
    auto &meshDisplay = control<QToolButton>(window, "meshDisplay");
    auto &defaultDisplay = control<QComboBox>(window, "defaultDisplaySetting");
    meshDisplay.click();
    viewport.activate(1);
    check(viewport.display() == Display::Mesh && meshDisplay.isChecked()
              && defaultDisplay.accessibleName() == QStringLiteral("Default Display")
              && defaultDisplay.currentIndex() == int(Display::Solid),
          "quick display mode applies to both panels and leaves the startup mode selected");
    defaultDisplay.showPopup();
    auto &displayPopup = control<QWidget>(defaultDisplay, "comboPopup");
    auto &displayChoices = control<QListView>(displayPopup, "comboOptions");
    check(displayPopup.isVisible() && displayPopup.property("dropdown").toBool()
        && displayChoices.model()->rowCount() == 3, "display settings uses the shared styled dropdown");
    displayChoices.setCurrentIndex(displayChoices.model()->index(2, 0));
    QKeyEvent chooseDisplay(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(&displayChoices, &chooseDisplay);
    check(viewport.display() == Display::Mesh && defaultDisplay.currentIndex() == int(Display::Xray),
          "choosing a startup mode leaves the current display active");
    control<QToolButton>(window, "solidDisplay").click();
    check(viewport.display() == Display::Solid && QSettings().value(QStringLiteral("displayMode")).toInt() == int(Display::Xray),
          "changing the current display preserves the saved startup mode");
    auto &decimals = control<QComboBox>(window, "decimalPlacesSetting");
    check(decimals.currentIndex() == 3, "three decimal places by default");
    decimals.setCurrentIndex(2);
    check(QSettings().value(QStringLiteral("decimalPlaces")).toInt() == 2, "decimal precision is persisted");
    checkResolutionSettings(window, viewport);
    viewport.activate(0);
    check(unit.text() == QStringLiteral("--"), "inconclusive OBJ unit remains unknown");
    const auto unitCombo = std::ranges::find_if(combos, [](const QComboBox *combo) {
        return combo->findData(QStringLiteral("mm")) >= 0;
    });
    check(unitCombo != combos.end(), "settings offers the default model unit");
    check((*unitCombo)->currentText() == QStringLiteral("Auto"), "default unit starts in Auto mode");
    (*unitCombo)->setCurrentIndex((*unitCombo)->findData(QStringLiteral("mm")));
    check(unit.text() == QStringLiteral("mm*"), "assumed units are marked");
    viewport.activate(1);
    check(unit.text() == QStringLiteral("in"), "assumed unit leaves 3MF source unit intact");
    for (const auto extent : {QSize(600,390), QSize(959,450), QSize(960,450), QSize(1440,840)}) {
        window.resize(extent);
        QApplication::processEvents();
        const auto &appearanceCard = control<QFrame>(window, "settingsAppearance");
        const auto &spaceMouseCard = control<QFrame>(window, "settingsSpaceMouse");
        const auto &modelsCard = control<QFrame>(window, "settingsModels");
        const auto &slicersCard = control<QFrame>(window, "settingsSlicers");
        const bool stacked = spaceMouseCard.y() > appearanceCard.y();
        check((extent.width() > 600 || stacked) && (extent.width() < 1440 || !stacked),
              "settings stack at minimum width and share a row on wide windows");
        check(currency->width() >= currency->fontMetrics().horizontalAdvance(currency->itemText(0)) + 40,
              "automatic currency has space for its translated text and arrow");
        check(stacked
                ? appearanceCard.geometry().bottom() < spaceMouseCard.y() && appearanceCard.x() == spaceMouseCard.x()
                : appearanceCard.y() == spaceMouseCard.y() && appearanceCard.geometry().right() < spaceMouseCard.x()
                  && std::abs(appearanceCard.width() - spaceMouseCard.width()) <= 1
                  && appearanceCard.geometry().bottom() == modelsCard.geometry().bottom(),
              "the two shorter forms share the height of Appearance on wide windows");
        check(modelsCard.geometry().left() == spaceMouseCard.geometry().left()
                  && modelsCard.geometry().right() == spaceMouseCard.geometry().right()
                  && spaceMouseCard.geometry().bottom() < modelsCard.y()
                  && modelsCard.geometry().bottom() < slicersCard.y()
                  && slicersCard.x() == appearanceCard.x()
                  && slicersCard.geometry().right() == modelsCard.geometry().right(),
              "Models sits under SpaceMouse and Slicers spans the grid");
        const std::array<QWidget *, 4> modelControls{
            &control<QToolButton>(window, "fileAssociationsButton"), *unitCombo, &decimalPlaces, &linked};
        const auto labels = modelsCard.findChildren<QLabel *>();
        int bottom = 0;
        for (auto *modelControl : modelControls) {
            const auto label = std::ranges::find(labels, modelControl, &QLabel::buddy);
            check(label != labels.end() && (*label)->geometry().right() < modelControl->x()
                      && (*label)->y() > bottom && modelControl->y() > bottom
                      && modelsCard.rect().contains(modelControl->geometry()),
                  "each model setting fits beside its label in a separate row");
            bottom = std::max((*label)->geometry().bottom(), modelControl->geometry().bottom());
        }
        const auto &colorSetting = control<QToolButton>(window, "defaultSurfaceColorSetting");
        check(currency->x() == language->x() && currency->size() == language->size(),
              "currency aligns with the other appearance controls");
        if (colorSetting.x() != language->x() || colorSetting.size() != language->size())
            throw std::runtime_error(QStringLiteral("appearance controls differ: color x=%1, %2×%3; language x=%4, %5×%6")
                .arg(colorSetting.x()).arg(colorSetting.width()).arg(colorSetting.height())
                .arg(language->x()).arg(language->width()).arg(language->height()).toStdString());
        if (slicerOptions.size() >= 2) {
            const auto *first = slicerOptions[0]->parentWidget();
            const auto *second = slicerOptions[1]->parentWidget();
            check(first->geometry().right() < second->x() && first->y() == second->y(),
                  "slicer rows fit side by side even in compact settings");
        }
        const int maxWidth = stacked ? 500 : std::max(800, 2 * (currency->minimumWidth() + 180));
        check(settingsOverlay.width() <= maxWidth && settingsOverlay.horizontalScrollBar()->maximum() == 0,
              "settings stop growing beyond the compact width");
        for (int lang : {1, 2, 3, 4, 5, 6, 0}) {
            language->setCurrentIndex(lang);
            check(settingsTool.text() == settingsCaptions[lang], "language applies immediately");
            check(settings.layoutDirection() == (lang == 6 ? Qt::RightToLeft : Qt::LeftToRight),
                  "settings switches layout direction for Arabic");
            for (int themeIndex : {0, 1}) {
                theme->setCurrentIndex(themeIndex);
                QApplication::processEvents();
                checkLayout(window);
                const auto &version = control<QLabel>(window, "settingsVersion");
                const auto &title = control<QLabel>(window, "settingsTitle");
                check(settingsOverlay.horizontalScrollBar()->maximum() == 0
                          && std::abs(version.geometry().center().x() - settings.rect().center().x()) <= 1
                          && version.width() >= version.fontMetrics().horizontalAdvance(version.text())
                          && !version.geometry().intersects(settingsClose.geometry())
                          && !version.geometry().intersects(title.geometry()),
                      "translated settings keep the version centered and readable");
                const auto heading = [](const QFrame &card) {
                    const auto labels = card.findChildren<QLabel *>();
                    const auto it = std::ranges::find_if(labels, [](const QLabel *label) {
                        return label->property("heading").toBool();
                    });
                    check(it != labels.end(), "settings card has a heading");
                    return *it;
                };
                const auto *appearance = heading(appearanceCard);
                check(title.font().pixelSize() > appearance->font().pixelSize(),
                      "the main settings title is larger than the card headings");
                for (const auto *card : {&spaceMouseCard, &modelsCard}) {
                    const auto *label = heading(*card);
                    check(label->font() == appearance->font() && label->x() == appearance->x()
                              && label->y() == appearance->y() && label->height() == appearance->height()
                              && card->width() - label->width() == appearanceCard.width() - appearance->width(),
                          "card headings and their bottom borders have matching insets");
                }
                if (native && extent.width() == 1440 && lang == 0)
                    for (const auto *tool : slicerButtons)
                        check(tool->toolButtonStyle() == Qt::ToolButtonTextUnderIcon,
                              "wide toolbar shows names below the slicer logos");
            }
        }
    }
    settingsClose.click();
    compare.click();
    drop(viewport, 0, {paths[4], paths[1]});
    waitFor([&] { return compare.isChecked() && modelReady(window, "A")
                      && modelReady(window, "B") && unit.text() == QStringLiteral("m"); },
            "dropping glTF and STL reopens Compare with the glTF in A");
    check(partsA.isHidden() && partsB.isHidden(), "imported assets use mesh overlays");
    if (native) {
        waitFor([&] { return viewport.renderScale() == 1.0f; }, "imported assets reach native resolution");
        const auto picture = viewport.grabFramebuffer();
        check(!picture.isNull() && picture.width() >= viewport.width(), "native renderer produces a full-resolution frame");
    }

    drop(viewport, 0, {paths[5], paths[6]});
    waitFor([&] { return partsA.isVisible() && partsB.isVisible()
                      && modelReady(window, "A")
                      && modelReady(window, "B"); },
            "two IGES files load concurrently in Compare");
    drop(viewport, 1, {paths[7]});
    waitFor([&] { return partsA.isVisible() && partsB.isHidden()
                      && modelReady(window, "B"); },
            "OFF drops into a pane and loads as a mesh");

    drop(viewport, 0, {paths[0], paths[1]});
    waitFor([&] { return partsA.isVisible() && modelReady(window, "B")
                      && exportTool.isEnabled(); }, "STEP and STL ready in compare");
    viewport.activate(1);
    const auto cadTargets = exportMenu(0);
    check(cadTargets.contains(QStringLiteral("STL (*.stl)"))
          && cadTargets.contains(QStringLiteral("STEP (*.step *.stp)")), "CAD toolbar export offers STEP and STL");
    viewport.activate(0);
    const auto meshTargets = exportMenu(1, true);
    check(meshTargets.contains(QStringLiteral("STL (*.stl)"))
          && !meshTargets.contains(QStringLiteral("STEP (*.step *.stp)")), "mesh toolbar export omits STEP");
    window.resize(600, 450);
    if (!slicerButtons.empty()) {
        slicerButtons.front()->click();
        checkModelSelection();
        check(selectSecondModel.toolTip() == slicerButtons.front()->toolTip(), "selection belongs to the chosen slicer");
        slicerButtons.front()->click();
        check(!slicerButtons.front()->isChecked() && !selectSecondModel.isVisible(),
              "clicking the same slicer again cancels Compare selection");
        slicerButtons.front()->click();
        window.activateWindow();
        QApplication::processEvents();
        escape(selectFirstModel);
        check(!selectSecondModel.isVisible(), "Escape cancels the model selection");
        slicerButtons.front()->click();
        settingsTool.click();
        waitFor([&] { return settingsOverlay.isVisible(); }, "Settings opens for slicer selection");
        for (auto *option : slicerOptions)
            if (option->isChecked())
                option->click();
        check(slicerButtons.front()->isHidden() && !slicerButtons.front()->isEnabled()
                  && control<QToolButton>(window, "slicerOverflow").isHidden() && !selectSecondModel.isVisible(),
              "deselecting all slicers hides the tools and cancels pending slicer selection");
        window.resize(1440, 840);
        slicerOptions.front()->click();
        check(slicerButtons.front()->isVisible() && slicerButtons.front()->isEnabled(),
              "reselecting a slicer restores its toolbar action");
        slicerOptions.front()->click();
        settingsClose.click();
    }
    exportTool.click();
    checkModelSelection();
    exportTool.click();
    check(!exportTool.isChecked() && !selectFirstModel.isVisible() && !selectSecondModel.isVisible(),
          "clicking Export again cancels Compare selection");
    exportTool.click();
    checkModelSelection();
    statsTool.click();
    check(!selectFirstModel.isVisible(), "another tool dismisses the Export action");
    waitFor([&] { return control<QLabel>(window, "statsDiagonalB").text() == QStringLiteral("3.61 mm"); },
        "stats use the configured precision");
    compare.click();
    check(control<QLabel>(window, "statisticsTitle").text() == QStringLiteral("3D Model Statistics")
          && !statsB.isVisible(), "single model CAD statistics title");
    statsTool.click();
    viewport.activate(0);
    const auto singleTargets = exportMenu();
    check(singleTargets.contains(QStringLiteral("STEP (*.step *.stp)")), "single model export opens the formats directly");

    window.activateWindow();
    viewport.setFocus();
    QApplication::processEvents();
    const auto pressNumber = [&](Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        QKeyEvent event(QEvent::KeyPress, key, modifiers);
        QApplication::sendEvent(&viewport, &event);
    };
    viewport.fit(0);
    const auto center = QVector3D(1, 1.5f, 2);
    const auto fitted = viewport.project(0, {2,3,4});
    pressNumber(Qt::Key_5, Qt::KeypadModifier);
    waitFor([&] { return viewport.orientation(0).rotatedVector({0,0,1}).z() > 0.99999f; },
            "keypad 5 selects the top view");
    const QPointF middle = viewport.paneRect(0).center();
    dragModel(middle, middle + QPointF(72, 35), Qt::RightButton);
    QWheelEvent wheel(middle, viewport.mapToGlobal(middle), {}, {0, 360}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&viewport, &wheel);
    const auto defaultDirection = QVector3D(-1,-1,1).normalized();
    const auto direction = [&] { return viewport.orientation(0).rotatedVector({0,0,1}); };
    const auto beforeReset = direction();
    const auto positionBeforeReset = viewport.project(0, center);
    pressNumber(Qt::Key_0);
    check(QVector3D::dotProduct(direction(), beforeReset) > 0.99999f
              && (viewport.project(0, center) - positionBeforeReset).manhattanLength() < 0.1,
          "0 begins the transition at the current orientation and position");
    waitFor([&] { return QVector3D::dotProduct(direction(), defaultDirection) > 0.99999f
                      && (viewport.project(0, center) - middle).manhattanLength() <= 2
                      && (viewport.project(0, {2,3,4}) - fitted).manhattanLength() < 0.1; },
            "0 animates to the default orientation, centered model and fitted zoom");
#ifdef Q_OS_WIN
    const auto output = QFileInfo(paths[0]).dir().filePath(QStringLiteral("export-on-close.stl"));
    const bool nativeDialogsDisabled = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QTimer::singleShot(0, &window, [] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        const auto actions = menu->actions();
        if (actions.empty()) {
            menu->close();
            return;
        }
        menu->setActiveAction(actions.front());
        QKeyEvent key(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(menu, &key);
    });
    exportTool.click();
    auto *saveDialog = window.findChild<QFileDialog *>();
    check(saveDialog, "export opens a save dialog");
    auto &fileName = control<QLineEdit>(*saveDialog, "fileNameEdit");
    fileName.setText(QDir::toNativeSeparators(output));
    QString selectedOutput;
    QObject::connect(saveDialog, &QFileDialog::fileSelected, &window,
                     [&](const QString &path) { selectedOutput = path; });
    QMetaObject::invokeMethod(saveDialog, "accept", Qt::DirectConnection);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nativeDialogsDisabled);
    check(QDir::fromNativeSeparators(selectedOutput) == QDir::fromNativeSeparators(output),
          "the file dialog confirms the requested export path");
    check(!window.close() && window.isVisible(), "closing waits for the confirmed export");
    waitFor([&] { return !window.isVisible() || notice.text().startsWith(QStringLiteral("Could not export")); },
            "the export completes after closing is requested");
    check(!window.isVisible() && QFileInfo(output).size() > 0, "a confirmed export finishes before closing the viewer");
#endif
}

void exerciseSurfaceAndSpaceMouse(ViewerWindow &window, Viewport &viewport, const QStringList &paths, bool native)
{
    drop(viewport, 0, {paths[0], paths[2]});
    auto &tree = control<QTreeWidget>(window, "partTreeA");
    waitFor([&] { return tree.isVisible() && tree.topLevelItemCount() > 0
                      && modelReady(window, "B"); }, "STEP and colored OBJ load");
    const auto surfaces = [&] {
        const auto frame = viewport.grabFramebuffer();
        const auto pixel = [&](int side, QVector3D point) {
            return frame.pixelColor((viewport.project(side, point) * viewport.devicePixelRatioF()).toPoint());
        };
        return std::pair{pixel(0, {1,1.5f,4}), pixel(1, {1,1.5f,0})};
    };
    std::pair<QColor, QColor> initial;
    auto *part = tree.topLevelItem(0);
    tree.setCurrentItem(part);
    tree.setFocus(Qt::TabFocusReason);
    settle();
    check(tree.frameWidth() == 0, "the parts explorer stays frameless on keyboard focus");
    const auto eye = eyeCenter(tree, part);
    check(tree.viewport()->width() >= 220 && tree.columnWidth(1) >= 32
              && tree.visualItemRect(part).height() >= 27 && tree.verticalScrollBar()->maximum() == 0,
          "the enlarged explorer fits a whole row and a wider eye target without scrolling");
    const auto hide = part->toolTip(1);
    click(*tree.viewport(), eye);
    check(part->toolTip(1) != hide && viewport.activeSide() == 0, "a single eye click hides the part");
    if (native)
        check(!viewport.grabFramebuffer().isNull() && viewport.renderStats().instances == 1,
              "only the second pane renders after hiding the first");
    secondClick(*tree.viewport(), eye);
    check(part->toolTip(1) == hide, "a rapid second eye click shows the part again");
    if (native) {
        check(!viewport.grabFramebuffer().isNull() && viewport.renderStats().instances == 2,
              "both panes render after restoring the part");
        viewport.activate(0);
        viewport.fit(0);
        const auto beforeReports = viewport.orientation(0);
        viewport.queueSpaceMouseMotion({}, {1,0,0});
        viewport.queueSpaceMouseMotion({}, {1,0,0});
        viewport.setSpaceMouseOptions(100, 100, false);
        const auto expected = beforeReports * QQuaternion::fromAxisAndAngle(1,0,0,-3.75f);
        waitFor([&] { return std::abs(QQuaternion::dotProduct(viewport.orientation(0), expected)) > 0.999999f; },
                "two identical SpaceMouse reports contribute two rotation steps");
        settle();
        check(std::abs(QQuaternion::dotProduct(viewport.orientation(0), expected)) > 0.999999f,
              "SpaceMouse stops moving after the last report");
        viewport.fit(0);
        const auto center = QVector3D(1,1.5f,2);
        const auto pane = viewport.paneRect(0);
        const float panStep = std::min(pane.width(), pane.height()) * 0.0033f;
        const std::array panReports{
            std::pair{QVector3D(2,0,0), QPointF(-panStep,0)},
            std::pair{QVector3D(0,1,0), QPointF(0,panStep)}
        };
        for (const auto &[report, expectedShift] : panReports) {
            const auto start = viewport.project(0, center);
            viewport.queueSpaceMouseMotion(report, {});
            waitFor([&] { return (viewport.project(0, center) - start - expectedShift).manhattanLength() < 0.02; },
                    "SpaceMouse pan is slower and limits over-range input on both screen axes");
            viewport.fit(0);
        }
        const auto span = [&] {
            return QVector2D(viewport.project(0, {2,3,4}) - viewport.project(0, center)).length();
        };
        const float initialSpan = span();
        const float fullZoom = std::exp(0.04f);
        bool intermediateZoom = false;
        const auto zoomFrames = QObject::connect(&viewport, &QRhiWidget::frameSubmitted, &viewport, [&] {
            const float factor = span() / initialSpan;
            intermediateZoom |= factor > 1.001f && factor < fullZoom - 0.001f;
        });
        viewport.queueSpaceMouseMotion({0,0,1}, {});
        waitFor([&] { return std::abs(span() / initialSpan - fullZoom) < 0.0001f; },
                "smoothed zoom reaches the configured displacement");
        QObject::disconnect(zoomFrames);
        check(intermediateZoom, "a zoom report is spread over multiple frames");
        viewport.queueSpaceMouseMotion({0,0,-1}, {});
        waitFor([&] { return std::abs(span() / initialSpan - 1.0f) < 0.0001f; },
                "reverse zoom settles at the starting scale");
        viewport.fit(0);
        viewport.setSpaceMouseOptions(80, 25, true);
        const auto beforeLegacy = viewport.orientation(0);
        viewport.queueSpaceMouseMotion({0,0,0.12f}, {});
        viewport.queueSpaceMouseMotion({}, {0,0,1});
        waitFor([&] { return viewport.orientation(0) != beforeLegacy; }, "legacy split report rotates");
        check(std::abs(span() - initialSpan) < 0.02f, "legacy mode rejects zoom from a separate report during rotation");
        settle();
        viewport.queueSpaceMouseMotion({0,0,1}, {});
        waitFor([&] { return span() > initialSpan + 0.2f; }, "legacy mode still responds to deliberate zoom");
        viewport.fit(0);
        for (int i = 0; i < 5; ++i)
            viewport.queueSpaceMouseMotion({0,0,0.075f}, {});
        waitFor([&] { return span() / initialSpan > 1.0008f; }, "legacy mode recognizes gentle zoom pressure");
        viewport.fit(0);
        viewport.orient(0, {0,0,1});
        viewport.orient(1, {0,0,1});
        waitFor([&] { return viewport.renderScale() == 1; }, "Compare reaches native resolution");
        initial = surfaces();
        const auto red = [](QColor color) { return color.red() > color.green() + 40 && color.red() > color.blue() + 40; };
        check(red(initial.first) && red(initial.second), "both models appear in Apium red by default");
        tree.setCurrentItem(tree.topLevelItem(0));
        check(surfaces() == initial, "selecting a part in Compare preserves surface colors");

        control<QToolButton>(window, "exportTool").click();
        const auto gray = [](QColor color) {
            return std::abs(color.red() - color.green()) <= 1 && std::abs(color.red() - color.blue()) <= 1;
        };
        waitFor([&] {
            const auto [first, second] = surfaces();
            return gray(first) && gray(second) && first != initial.first && second != initial.second;
        }, "model selection grays out both models");

        mouse(viewport, QEvent::MouseMove, viewport.project(0, {1,1.5f,4}));
        waitFor([&] {
            const auto [first, second] = surfaces();
            return red(first) && gray(second);
        }, "hover highlights only the first model");
        mouse(viewport, QEvent::MouseMove, viewport.project(1, {1,1.5f,0}));
        waitFor([&] {
            const auto [first, second] = surfaces();
            return gray(first) && red(second);
        }, "hover switches the highlight to the second model");
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(&viewport, &leave);
        waitFor([&] {
            const auto [first, second] = surfaces();
            return gray(first) && gray(second);
        }, "leaving the viewport clears the model highlight");
        window.activateWindow();
        QApplication::processEvents();
        escape(control<QToolButton>(window, "selectModelA"));
        waitFor([&] { return surfaces() == initial; }, "canceling selection restores both surface colors");
    }

    control<QToolButton>(window, "settingsTool").click();
    check(control<QWidget>(window, "settingsPanel").isVisible(), "Settings opens immediately");
    auto &settings = control<QWidget>(window, "settingsPanel");
    auto &surfaceColor = control<QToolButton>(window, "defaultSurfaceColorSetting");
    auto &originalModelColors = control<QCheckBox>(window, "showOriginalModelColorsSetting");
    const auto &resolution = control<QComboBox>(window, "resolutionSetting");
    check(resolution.parentWidget() == originalModelColors.parentWidget()
              && resolution.geometry().bottom() < originalModelColors.y(),
          "the original colors setting is below resolution");
    auto &rotationSpeed = control<QSlider>(window, "spaceMouseRotationSetting");
    auto &zoomSpeed = control<QSlider>(window, "spaceMouseZoomSetting");
    auto &legacyMode = control<QCheckBox>(window, "legacySpaceMouseSetting");
    check(rotationSpeed.value() == 100 && zoomSpeed.value() == 100 && !legacyMode.isChecked(),
          "the new SpaceMouse baselines are displayed as 100%");
    check(rotationSpeed.minimum() == 0 && zoomSpeed.minimum() == 0
              && rotationSpeed.maximum() == 200 && zoomSpeed.maximum() == 200
              && rotationSpeed.x() == zoomSpeed.x() && rotationSpeed.width() == zoomSpeed.width(),
          "both SpaceMouse sliders use the same scale and horizontal track");
    rotationSpeed.setValue(125);
    zoomSpeed.setValue(65);
    legacyMode.setChecked(true);
    check(surfaceColor.text() == ui::accent.name().toUpper(), "the default surface color matches the Apium accent");
    check(!originalModelColors.isChecked(), "original model colors are disabled by default");
    const auto editSurfaceColor = [&](QString value, QDialogButtonBox::StandardButton action) {
        bool edited = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>(QStringLiteral("surfaceColorPicker"));
            if (!dialog)
                return;
            auto *hex = dialog->findChild<QLineEdit *>(QStringLiteral("surfaceColorHex"));
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            if (!hex || !buttons) {
                dialog->reject();
                return;
            }
            hex->selectAll();
            QKeyEvent edit(QEvent::KeyPress, Qt::Key_unknown, Qt::NoModifier, value);
            QApplication::sendEvent(hex, &edit);
            edited = hex->text() == value && hex->hasAcceptableInput();
            if (edited)
                buttons->button(action)->click();
            else
                dialog->reject();
        });
        surfaceColor.click();
        check(edited && settings.isVisible(), "color picker accepts a hex value and returns to Settings");
    };
    editSurfaceColor(QStringLiteral("#4586BD"), QDialogButtonBox::Ok);
    editSurfaceColor(QStringLiteral("#E95B42"), QDialogButtonBox::Cancel);
    check(surfaceColor.text() == QStringLiteral("#4586BD")
            && QSettings().value(QStringLiteral("defaultSurfaceColor")).toString() == QStringLiteral("#4586bd"),
          "the selected surface color saves immediately and cancel discards the preview");
    const auto uniformSurfaces = native ? surfaces() : std::pair<QColor, QColor>{};
    originalModelColors.setChecked(true);
    check(QSettings().value(QStringLiteral("showOriginalModelColors")).toBool(),
          "enabling original model colors saves immediately");
    if (native) {
        const auto [uncolored, imported] = surfaces();
        check(uncolored.blue() > uncolored.red() && uncolored == uniformSurfaces.first
                  && uniformSurfaces.second.blue() > uniformSurfaces.second.green()
                  && imported.green() > imported.blue() && imported.green() > imported.red(),
              "enabling original colors recolors only the model that has color data");
    }
    originalModelColors.setChecked(false);
    if (native)
        check(surfaces() == uniformSurfaces, "disabling original colors restores the configured surface color");
    originalModelColors.setChecked(true);
    control<QToolButton>(window, "settingsClose").click();
    if (native) {

        const auto hasWire = [&](QColor color) {
            const auto frame = viewport.grabFramebuffer();
            const int width = qRound(viewport.paneRect(0).width() * viewport.devicePixelRatioF());
            for (int y = 0; y < frame.height(); ++y)
                for (int x = 0; x < std::min(width, frame.width()); ++x)
                    if (frame.pixelColor(x, y) == color)
                        return true;
            return false;
        };
        viewport.setDisplay(Display::Mesh);
        waitFor([&] { return viewport.renderStats().wire > 0 && hasWire(ui::dark.wire); },
                "dark mesh mode uses white wire on a colored surface");
        viewport.setColors(ui::light);
        check(hasWire(ui::light.wire), "light mesh mode uses light gray wire on a colored surface");
        for (const auto &surface : {QColor(Qt::white), QColor("#EEEEEE"), QColor("#FFFF90")}) {
            viewport.setDefaultSurfaceColor(surface);
            check(hasWire(ui::accent), "bright surfaces switch to Apium-red wire");
        }
        viewport.setDefaultSurfaceColor(QColor("#4586BD"));
        viewport.setColors(ui::dark);
        viewport.setDisplay(Display::Solid);

        bool groovePresented = false;
        const auto connection = QObject::connect(&window, &ViewerWindow::modelFramePresented, &window,
            [&](int side, const QString &path) { groovePresented |= side == 1 && path == paths[8]; });
        drop(viewport, 1, {paths[8]});
        waitFor([&] { return groovePresented && viewport.renderScale() == 1; }, "shallow groove reaches native resolution");
        QObject::disconnect(connection);
        viewport.orient(1, {0,0,1});
        const auto frame = viewport.grabFramebuffer();
        const auto slope = [&](float x) {
            return frame.pixelColor((viewport.project(1, {x,0,-0.025f}) * viewport.devicePixelRatioF()).toPoint());
        };
        check(slope(0.5f).blue() - slope(-0.5f).blue() >= 4, "raking light separates the two shallow slopes");
    }
}
// Run on a native graphics backend with --render-features.
void exerciseRenderFeatures()
{
    auto scene = std::make_shared<Scene>();
    auto &mesh = scene->meshes.emplace_back();
    mesh.vertices = {{0,0,0}, {1,0,0}, {1,1,0}, {0,1,0}};
    mesh.uv = {{0,1}, {1,1}, {1,0}, {0,0}};
    mesh.triangles = {0,1,2, 0,2,3};
    QImage green(4,4,QImage::Format_RGBA8888);
    green.fill(Qt::green);
    mesh.textures.push_back({0, 6, green});
    QMatrix4x4 offset;
    offset.translate(2, 0, 0);
    scene->instances = {{0, {}}, {0, offset}};
    finalize(*scene);
    Viewport view(true);
    view.resize(800, 600);
    view.setScene(0, scene, false);
    view.orient(0, {0,0,1});
    view.show();
    waitFor([&] { return view.renderStats().textured > 0; }, "textured frame");
    const auto sample = [&](float x) {
        const auto frame = view.grabFramebuffer();
        check(!frame.isNull(), "read back graphics frame");
        return frame.pixelColor((view.project(0, {x,0.5f,0}) * view.devicePixelRatioF()).toPoint());
    };
    check(sample(0.5f).green() > 120 && sample(2.5f).green() > 120,
          "both transformed instances have the expected diffuse texture");
    view.setSplit(true);
    view.setScene(1, scene, false);
    view.setContentRect(0, QRect(20, 120, 200, 320));
    view.setContentRect(1, QRect(450, 160, 300, 240));
    const auto span = [&](int side) {
        return view.project(side, {3,0,0}).x() - view.project(side, {0,0,0}).x();
    };
    check(std::abs(span(0) - span(1)) < 0.1 && std::abs(view.project(0, {1.5f,0.5f,0}).x() - 120) < 0.1,
          "linked cameras fit the smaller free space and center each model");
    check(sample(0.5f).green() > 120, "pixel coordinates follow the inspector layout");
    view.setContentRect(0, {});
    view.setSplit(false);
    view.setScene(1, {}, false);
    view.setTextures(false);
    waitFor([&] { return view.renderStats().textured == 0; }, "disable textures");
    const auto red = sample(0.5f);
    check(red.red() > red.green(), "texture switch restores default surface");
    view.setStudioLighting(true);
    view.setSampleCount(4);
    settle();
    check(sample(0.5f) != red && sample(0.5f).red() > 80, "studio lighting with multisampling");
    view.setDisplay(Display::Mesh);
    waitFor([&] { return view.renderStats().wire > 0; }, "asynchronous wireframe");
    view.setVisibility(0, std::make_shared<InstanceMask>(InstanceMask{1, 0}));
    waitFor([&] { return view.renderStats().instances == 1; }, "hide second instance");
    check(sample(2.5f).red() < 80, "no stale instance after visibility change");
    view.setDisplay(Display::Solid);
    view.setSampleCount(1);
    auto grid = std::make_shared<Scene>();
    auto &surface = grid->meshes.emplace_back();
    for (Index y = 0; y <= 256; ++y)
        for (Index x = 0; x <= 256; ++x) {
            surface.vertices.push_back({float(x), float(y), 0});
            if (x != 256 && y != 256) {
                const auto a = 257 * y + x;
                surface.triangles.insert(surface.triangles.end(), {a, a+1, a+258, a, a+258, a+257});
            }
        }
    grid->instances.push_back({0, {}});
    finalize(*grid);
    view.setScene(0, grid, false);
    const auto checkDetail = [&] {
        const auto frame = view.grabFramebuffer();
        check(!frame.isNull() && frame.size() == view.size() * view.devicePixelRatioF()
              && view.renderStats().triangles == 131072 && view.renderStats().instances == 1,
              "all triangles render at native resolution throughout navigation");
    };
    checkDetail();
    QElapsedTimer navigation;
    navigation.start();
    do {
        view.orbitFromCube({0.2, 0.1});
        QApplication::processEvents();
        checkDetail();
    } while (navigation.elapsed() < 250);
    panAndZoom(view);
    checkDetail();
}
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    app.setOrganizationName(QStringLiteral("ApiumViewerTests"));
    app.setApplicationName(QStringLiteral("OverlayTests"));
    app.setApplicationVersion(QStringLiteral("2.7.3-beta.1"));
    QTemporaryDir directory;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    try {
        QElapsedTimer timer;
        timer.start();
        const bool native = app.platformName() != QStringLiteral("minimal");
        const auto args = app.arguments();
        if (args.contains(QStringLiteral("--render-features"))) {
            exerciseRenderFeatures();
            return 0;
        }
        const auto transportBenchmark = args.indexOf(QStringLiteral("--benchmark-estimate-transport"));
        if (transportBenchmark >= 0) {
            check(transportBenchmark + 2 < args.size(), "provide the Slicer executable and model paths");
            benchmarkEstimateTransport(args.at(transportBenchmark + 1), args.mid(transportBenchmark + 2));
            return 0;
        }
        if (args.contains(QStringLiteral("--file-associations"))) {
            ViewerWindow window(timer, {}, testSlicers());
            window.show();
            const auto closeAndCheck = [&window] {
                auto *dialog = window.findChild<QDialog *>(QStringLiteral("fileAssociationsDialog"));
                check(dialog && dialog->isVisible(), "file association dialog is open");
                int switches = 0;
                for (auto *toggle : dialog->findChildren<QCheckBox *>())
                    switches += toggle->objectName().startsWith(QStringLiteral("fileAssociationSwitch"));
                check(switches == modelFilePatterns().split(u' ').size(), "all supported extensions have a switch");
                dialog->reject();
            };
            QTimer::singleShot(0, &window, closeAndCheck);
            window.offerFileAssociationsOnFirstRun();
            check(QSettings().value(QStringLiteral("fileAssociationsPromptShown")).toBool(),
                  "first launch records that the dialog was shown");
            control<QToolButton>(window, "settingsTool").click();
            QTimer::singleShot(0, &window, closeAndCheck);
            control<QToolButton>(window, "fileAssociationsButton").click();
            return 0;
        }
        const auto loadPerformance = args.indexOf(QStringLiteral("--load-performance"));
        if (loadPerformance >= 0) {
            check(loadPerformance + 1 < args.size(), "provide a model path");
            QSettings().setValue(QStringLiteral("languageMode"), QStringLiteral("en"));
            QSettings().setValue(QStringLiteral("resolution"), args.contains(QStringLiteral("--high")) ? 2 : 0);
            ViewerWindow window(timer, {});
            auto &viewport = dynamic_cast<Viewport &>(control<QWidget>(window, "viewport"));
            if (!native)
                viewport.setApi(QRhiWidget::Api::Null);
            QElapsedTimer load;
            bool presented = false;
            QObject::connect(&window, &ViewerWindow::modelFramePresented, &window,
                [&](int, const QString &) {
                    if (!presented) {
                        std::cout << "first_frame_ms=" << load.elapsed() << std::endl;
                        presented = true;
                    }
                });
            window.show();
            load.start();
            window.openFiles({args.at(loadPerformance + 1)});
            waitFor([&] { return presented; }, "first model frame", 60000);
            waitFor([&] { return !control<QLabel>(window, "statsArea").text().isEmpty(); },
                    "background statistics", 60000);
            std::cout << "stats_ready_ms=" << load.elapsed() << std::endl;
            waitFor([&] { return control<QToolButton>(window, "exportTool").isEnabled(); },
                    "refined model", 60000);
            return 0;
        }
        if (args.contains(QStringLiteral("--custom-slicers"))) {
            exerciseCustomSlicers(timer, directory);
            return 0;
        }
        if (args.contains(QStringLiteral("--resolution"))) {
            exerciseResolution(timer, native);
            return 0;
        }
        const auto performance = args.indexOf(QStringLiteral("--measurement-performance"));
        if (performance >= 0) {
            check(performance + 1 < args.size(), "provide the model fixture directory");
            exerciseMeasurementPerformance(timer, QDir(args.at(performance + 1)), native);
            return 0;
        }
        const auto paths = fixtures(directory);
        if (args.contains(QStringLiteral("--cost-estimator"))) {
            QSettings().setValue(QStringLiteral("languageMode"), QStringLiteral("en"));
            QSettings().setValue(QStringLiteral("costEstimator/infill"), 19.8);
            {
                ui::ProgressBar bar(nullptr, ui::ProgressBar::Fill::Bounce);
                bar.resize(160, bar.height());
                bar.setProgress(42);
                bar.show();
                int previous = -1;
                bool movedRight = false;
                bool movedLeft = false;
                waitFor([&] {
                    const auto image = bar.grab().toImage();
                    for (int x = 0; x < image.width(); ++x) {
                        if (image.pixelColor(x, image.height() / 2) != ui::accent)
                            continue;
                        movedLeft |= movedRight && x < previous;
                        movedRight |= previous >= 0 && x > previous;
                        previous = x;
                        return movedLeft;
                    }
                    return false;
                }, "the red progress segment moves in both directions with known progress");
                check(bar.value() == 42, "the bounce preserves reported progress");
            }
            QSettings oldMaterials(directory.filePath(QStringLiteral("old-materials.ini")), QSettings::IniFormat);
            for (const auto &[saved, current] : {std::pair{"ULTEM-9085", "PEI (ULTEM 9085)"},
                    {"PA-CFR (Creality)", "PA-CFR"}}) {
                oldMaterials.setValue(QStringLiteral("costEstimator/material"), QString::fromLatin1(saved));
                CostEstimatorPanel estimator(oldMaterials, 0, std::nullopt, nullptr);
                check(control<QComboBox>(estimator, "costMaterial").currentText() == QString::fromLatin1(current),
                    "the closest available material replaces a renamed or removed preset");
            }
            const bool requireSlicing = args.contains(QStringLiteral("--require-apium-slicer"));
            const SlicerApplication stableSlicer{.id = QStringLiteral("apium"), .name = QStringLiteral("ApiumSlicer")};
            for (const auto &slicers : {std::vector<SlicerApplication>{}, std::vector{stableSlicer}}) {
                ViewerWindow window(timer, {}, slicers, requireSlicing);
                auto &viewport = dynamic_cast<Viewport &>(control<QWidget>(window, "viewport"));
                if (!native)
                    viewport.setApi(QRhiWidget::Api::Null);
                window.show();
                window.openFiles({paths[0]});
                waitFor([&] { return control<QToolButton>(window, "statsTool").isEnabled(); },
                    "the model is available without a development slicer");
                auto &tool = control<QToolButton>(window, "costEstimatorTool");
                tool.click();
                check(tool.isVisible() && !tool.isEnabled() && !tool.isChecked()
                    && tool.toolTip() == QStringLiteral("Requires ApiumSlicer DEV.")
                    && !control<QScrollArea>(window, "costInspector").isVisible(),
                    "Print cost is visible but unavailable without a development installation");
            }
            auto developmentSlicer = stableSlicer;
            developmentSlicer.name = QStringLiteral("ApiumSlicer DEV");
            developmentSlicer.development = true;
            const auto slicers = requireSlicing ? installedSlicers() : std::vector{developmentSlicer};
            if (requireSlicing) {
                const auto applications = installedSlicers();
                const auto app = std::ranges::find(applications, QStringLiteral("apium"), &SlicerApplication::id);
                check(app != applications.end(), "ApiumSlicer is installed");
                const auto slicer = ApiumSlicerCli::fromApplication(*app);
                check(slicer.has_value(), "ApiumSlicer CLI and machine profiles are available");
                const auto cancel = std::make_shared<std::atomic_bool>();
                std::shared_ptr<const Scene> solid;
                loadModel(paths[0], cancel, [&](LoadResult loaded) { solid = std::move(loaded.scene); }, false);
                check(solid && solid->instances.size() == 1, "the slicing fixture is a single solid");
                auto plate = *solid;
                plate.instances.push_back(solid->instances.front());
                const InstanceMask onlyFirst{1, 0};
                const auto onePlate = PreparedPrintPlate::create(plate, &onlyFirst, 1, cancel);
                const auto twoPlate = PreparedPrintPlate::create(plate, nullptr, 1, cancel);
                check(onePlate && onePlate->instanceCount() == 1 && twoPlate && twoPlate->instanceCount() == 2,
                    "the prepared 3MF contains one build item per visible instance");
                const auto one = slicer->estimate(*onePlate, {}, cancel).print;
                const auto two = slicer->estimate(*twoPlate, {}, cancel).print;
                check(one && two && two->filamentMillimeters > 1.8 * one->filamentMillimeters,
                    "ApiumSlicer arranges both overlapping instances and excludes hidden instances");
                PrintSettings changedSettings;
                changedSettings.layerHeight = 0.1;
                const auto updated = slicer->estimate(*twoPlate, changedSettings, cancel).print;
                check(updated && updated->seconds != two->seconds, "another calculation reuses the prepared plate");
                plate.instances.back().transform.scale(200);
                const auto oversized = PreparedPrintPlate::create(plate, nullptr, 1, cancel);
                check(oversized && !slicer->estimate(*oversized, {}, cancel).print, "a partial plate is rejected");

                const int jsonCli = args.indexOf(QStringLiteral("--estimate-json-cli"));
                if (jsonCli >= 0) {
                    check(jsonCli + 1 < args.size(), "provide the new ApiumSlicer executable");
                    const ApiumSlicerCli modern{QFileInfo(args.at(jsonCli + 1)).absoluteFilePath(), {}};
                    if (args.contains(QStringLiteral("--expect-json-discovery"))) {
                        const auto selected = ApiumSlicerCli::latestInstalled();
                        check(selected && QFileInfo(selected->executable).canonicalFilePath()
                            == QFileInfo(modern.executable).canonicalFilePath(),
                            "the newer Slicer on PATH takes precedence over the installed legacy variants");
                    }
                    std::vector<std::pair<EstimatePhase, int>> progress;
                    const auto reply = modern.estimate(*twoPlate, {}, cancel, [&](EstimatePhase phase, int percent) {
                        progress.emplace_back(phase, percent);
                    });
                    check(reply.print && reply.errorCode.isEmpty() && reply.print->partGrams
                        && reply.print->filamentMillimeters > 0 && reply.print->seconds > 0,
                        "the JSON CLI estimates the same complete plate and returns the net part mass");
                    check(!progress.empty() && progress.back() == std::pair{EstimatePhase::Done, 100}
                        && std::ranges::is_sorted(progress, {}, &std::pair<EstimatePhase, int>::second),
                        "the JSON CLI reports monotone live progress through 100 percent");
                    if (modern.supportsSharedMesh(cancel)) {
                        auto transformed = *solid;
                        transformed.instances.push_back(solid->instances.front());
                        transformed.instances.back().transform.rotate(20, 1, 0, 0);
                        transformed.instances.back().transform.scale(-1, 1, 1);
                        transformed.instances.push_back(solid->instances.front());
                        for (auto &mesh : transformed.meshes) {
                            mesh.vertices.insert(mesh.vertices.begin(), Vertex{1000, 1000, 1000});
                            mesh.vertices.push_back(Vertex{-1000, -1000, -1000});
                            for (auto &index : mesh.triangles)
                                ++index;
                        }
                        const InstanceMask shown{1, 1, 0};
                        const auto file = PreparedPrintPlate::create(transformed, &shown, 2, cancel);
                        const auto shared = PreparedPrintPlate::create(transformed, &shown, 2, cancel, true);
                        check(file && shared && shared->usesSharedMemory() && shared->instanceCount() == 2,
                            "shared mesh retains transformed instances, scale and visibility");
                        check(comparableEstimates(modern.estimate(*file, {}, cancel), modern.estimate(*shared, {}, cancel)),
                            "the transformed instances produce matching estimates for both transports");
                    }
                    const auto failed = modern.estimate(*oversized, {}, cancel);
                    check(!failed.print && failed.errorCode == QStringLiteral("DOES_NOT_FIT") && !failed.diagnostic.isEmpty(),
                        "JSON fit errors are returned directly without falling back to the standard CLI");
                    const auto cancelled = modern.estimate(*twoPlate, {}, cancel, [&](EstimatePhase phase, int) {
                        if (phase == EstimatePhase::LoadModel)
                            *cancel = true;
                    });
                    check(*cancel && !cancelled.print && cancelled.errorCode.isEmpty(), "cancellation discards the JSON result");
                    *cancel = false;

                    const auto oversizedScene = std::make_shared<Scene>(plate);
                    const auto stats = statistics(*oversizedScene);
                    QSettings panelSettings;
                    CostEstimatorPanel estimator(panelSettings, 0, modern, nullptr);
                    estimator.setModel(oversizedScene, {}, 1, &stats, false, true,
                        QStringLiteral("box.step"), QStringLiteral("mm"), 1);
                    estimator.setActive(true);
                    estimator.show();
                    auto &bar = control<QProgressBar>(estimator, "costCalculationProgress");
                    bool showedProgress = false;
                    QObject::connect(&bar, &QProgressBar::valueChanged, &estimator, [&](int value) {
                        showedProgress |= bar.isVisible() && bar.maximum() == 100 && value > 0;
                    });
                    control<QPushButton>(estimator, "costCalculate").click();
                    waitFor([&] {
                        const auto &message = control<QLabel>(estimator, "costCalculationMessage");
                        return message.isVisible() && message.text().contains(QStringLiteral("could not fit all parts"));
                    }, "the estimator displays the JSON fit error");
                    check(showedProgress && !bar.isVisible(), "the estimator displays determinate JSON progress until the error");
                    check(control<QLabel>(estimator, "costEstimateMass").text() == QStringLiteral("—"),
                        "no geometry estimate replaces the JSON fit error");
                }
            }
            const auto calculate = [](QWidget &panel, const char *result, const QString &suffix) {
                auto &button = control<QPushButton>(panel, "costCalculate");
                auto &label = control<QLabel>(panel, result);
                const auto speed = control<QComboBox>(panel, "costSpeed").currentText();
                waitFor([&] { return button.isEnabled(); }, "cost tool is ready to calculate");
                button.click();
                try {
                    waitFor([&] { return label.text().section(u'\n', 0, 0).endsWith(suffix); },
                        "calculate updates the requested cost result");
                } catch (const std::runtime_error &) {
                    throw std::runtime_error(QStringLiteral("Calculate at %1 expected %2 ending in %3, got %4 (%5)")
                        .arg(speed, QString::fromLatin1(result), suffix, label.text(), button.toolTip()).toStdString());
                }
            };
            const auto preparedPlates = [] {
                const auto temp = QDir::temp();
                QStringList plates;
                for (const auto &folder : temp.entryList({QStringLiteral("apium-print-plate-*")}, QDir::Dirs)) {
                    const auto path = temp.filePath(folder + QStringLiteral("/plate.3mf"));
                    if (QFileInfo::exists(path))
                        plates << path;
                }
                return plates;
            };
            const auto open = [&](ViewerWindow &window) {
                auto &viewport = dynamic_cast<Viewport &>(control<QWidget>(window, "viewport"));
                if (!native)
                    viewport.setApi(QRhiWidget::Api::Null);
                window.show();
                auto &tool = control<QToolButton>(window, "costEstimatorTool");
                check(!tool.isEnabled(), "cost tool needs a model");
                const auto before = requireSlicing ? preparedPlates() : QStringList{};
                const auto selected = requireSlicing ? ApiumSlicerCli::latestInstalled() : std::nullopt;
                const bool shared = selected && selected->supportsSharedMesh({});
                window.openFiles({paths[0], paths[1]});
                waitFor([&] { return tool.isEnabled(); }, "cost tool available");
                if (!native) {
                    if (requireSlicing && !shared)
                        check(preparedPlates() == before, "background preparation waits for the first frame");
                    viewport.presented(0, 0, 0, 0, 0);
                    viewport.presented(1, 0, 0, 0, 0);
                }
                if (requireSlicing && !shared) {
                    waitFor([&] {
                        return std::ranges::any_of(preparedPlates(), [&](const QString &path) { return !before.contains(path); });
                    }, "opening a model prepares a slicer mesh before the estimator is opened");
                }
                tool.click();
                auto &panel = control<QWidget>(window, "costEstimator");
                auto &left = control<QScrollArea>(window, "costInspector");
                auto &right = control<QScrollArea>(window, "costInspectorB");
                check(tool.isChecked() && left.isVisible() && right.isVisible() && left.widget() == &panel
                    && panel.window() == &window, "cost tools use the two viewer inspectors");
                check(control<QLabel>(panel, "costEstimateMass").text() == QStringLiteral("—"),
                    "opening the inspector waits for Calculate");
                check(!window.findChild<QCheckBox *>(QStringLiteral("costPreslice")), "the precalculate checkbox is absent");
                check(!control<QToolButton>(panel, "costCopyEstimate").isEnabled(),
                    "the estimate cannot be copied before calculation");
                calculate(panel, "costEstimateMass", QStringLiteral(" g"));
                if (requireSlicing) {
                    const auto &filament = control<QLabel>(panel, "costEstimateMass");
                    check(filament.text().contains(u'\n') && filament.toolTip().contains(QStringLiteral("ApiumSlicer")),
                        "Calculate displays the actual filament length and names its source");
                    check(control<QLabel>(panel, "costEstimateTime").toolTip().contains(
                        shared ? QStringLiteral("Transport: Shared memory") : QStringLiteral("Transport: 3MF")),
                        "Calculate uses the selected Slicer's supported transport");
                }
            };
            const auto selectCurrency = [](QComboBox &field, const QString &query, const QString &code) {
                QKeyEvent typed(QEvent::KeyPress, 0, Qt::NoModifier, query);
                QApplication::sendEvent(&field, &typed);
                auto *popup = QApplication::activePopupWidget();
                check(popup && popup->parentWidget() == &field, "typing opens the currency search");
                auto &search = control<QLineEdit>(*popup, "comboSearch");
                const auto &options = control<QListView>(*popup, "comboOptions");
                check(search.text() == query && options.model()->rowCount() == 1
                    && options.currentIndex().data(Qt::UserRole).toString() == code,
                    "the currency search filters to the expected choice");
                QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QApplication::sendEvent(&search, &enter);
                check(field.currentData().toString() == code && QApplication::activePopupWidget() != popup,
                    "confirming the currency applies it and closes the dropdown");
            };
            {
                ViewerWindow window(timer, {}, slicers, requireSlicing);
                open(window);
                auto &panel = control<QWidget>(window, "costEstimator");
                auto &right = control<QWidget>(window, "costEstimatorB");
                auto &cost = control<QLabel>(panel, "costEstimatePrice");
                auto &time = control<QLabel>(panel, "costEstimateTime");
                const auto &infill = control<QDoubleSpinBox>(panel, "costInfill");
                check(infill.value() == 20 && infill.text() == QStringLiteral("20"),
                    "saved fractional infill values are rounded and displayed as whole percentages");
                check(cost.text().endsWith(QStringLiteral(" USD")), "preset rates produce a cost on first calculation");
                if (const auto capture = qEnvironmentVariable("APIUM_TEST_COST_CAPTURE"); !capture.isEmpty()) {
                    window.resize(1240, 900);
                    QApplication::processEvents();
                    check(window.grab().save(capture), "capture the print cost inspectors");
                }
                auto &copy = control<QToolButton>(panel, "costCopyEstimate");
                check(copy.isEnabled() && !copy.icon().isNull(), "the calculated estimate can be copied");
                const auto buttonGeometry = copy.geometry();
                const auto idleCopy = copy.grab().toImage();
                copy.click();
                waitFor([&] { return copy.grab().toImage() != idleCopy; }, "copy feedback animates the button");
                waitFor([&] { return copy.grab().toImage() == idleCopy; }, "copy feedback restores the button");
                check(copy.geometry() == buttonGeometry, "copy feedback keeps the hit area and layout stable");
                const auto clipboardText = [] {
                    return QApplication::clipboard()->text().replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
                };
                const auto clipboard = clipboardText();
                check(QRegularExpression(QStringLiteral(R"(^\d+m(?: – \d+m)?$)")).match(time.text()).hasMatch(),
                    "the estimate preview omits leading zero hours for a short print");
                check(clipboard.startsWith(QStringLiteral(
                    "Part: box.step\n\nLenght: 2mm\nWidth: 3mm\nHeight: 4mm\nVolume: 24mm³\n\n"
                    "Printing Material: PLA\nColor : \n\nNozzle: 0.4 mm\nLayerheight: 0.2 mm\nShells: 2\n"
                    "Infill density: 20 %\nPrint speed: 50 mm/s\nSupport: no\n\nNet weight: ~ "))
                    && clipboard.contains(QRegularExpression(QStringLiteral(
                        "Net weight: ~ [0-9.]+g\nPrint time: ~ [0-9]+m\n")))
                    && clipboard.endsWith(QStringLiteral(
                        "\nHS Code: 39269097\nCountry of Origin: Federal Republic of Germany")),
                    "the clipboard contains the part data and English print estimate template");
                auto &support = control<QCheckBox>(panel, "costSupport");
                support.setChecked(true);
                calculate(panel, "costEstimatePrice", QStringLiteral(" USD"));
                copy.click();
                check(clipboardText().contains(QRegularExpression(QStringLiteral(
                    "Support: yes\n\nNet weight: ~ [0-9.]+g\n"))),
                    "the clipboard keeps the net weight field when supports are enabled");
                support.setChecked(false);
                auto &speed = control<QComboBox>(panel, "costSpeed");
                auto &otherSpeed = control<QComboBox>(right, "costSpeedB");
                check(speed.isEditable() && speed.currentText() == QStringLiteral("50") && speed.count() == 3,
                    "preset selection and free input share one speed field");
                speed.setCurrentIndex(speed.findData(20));
                check(speed.currentText() == QStringLiteral("20") && otherSpeed.currentText() == speed.currentText(),
                    "the Slow preset uses 20 mm/s in both panels");
                const auto typeSpeed = [&](const QString &text) {
                    auto *editor = speed.lineEdit();
                    editor->setFocus();
                    editor->selectAll();
                    QKeyEvent key(QEvent::KeyPress, 0, Qt::NoModifier, text);
                    QApplication::sendEvent(editor, &key);
                    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                    QApplication::sendEvent(editor, &enter);
                };
                typeSpeed(QStringLiteral("201"));
                check(!control<QPushButton>(panel, "costCalculate").isEnabled(), "speeds above 200 mm/s are rejected");
                typeSpeed(QStringLiteral("200"));
                check(speed.currentText() == QStringLiteral("200") && otherSpeed.currentText() == speed.currentText(),
                    "typing in the speed field syncs a valid custom speed");
                calculate(panel, "costEstimatePrice", QStringLiteral(" USD"));
                copy.click();
                check(clipboardText().contains(QStringLiteral("\nPrint speed: 200 mm/s\n")),
                    "the clipboard uses the custom print speed");
                if (requireSlicing)
                    check(control<QLabel>(panel, "costEstimateMass").text().contains(u'\n'),
                        "the maximum custom speed is accepted by ApiumSlicer");
                speed.setCurrentIndex(speed.findData(50));
                check(!panel.findChild<QLabel *>(QStringLiteral("costEstimatorModel")), "the panel omits the model name");
                auto &nozzle = control<QComboBox>(panel, "costNozzle");
                auto &otherNozzle = control<QComboBox>(right, "costNozzleB");
                check(nozzle.count() == 6 && nozzle.currentData().toDouble() == 0.4,
                    "the nozzle dropdown has six sizes and defaults to 0.4 mm");
                auto &height = control<QDoubleSpinBox>(panel, "costLayerHeight");
                auto &otherHeight = control<QDoubleSpinBox>(right, "costLayerHeightB");
                check(height.minimum() == 0.1 && height.maximum() == 0.3, "the 0.4 mm nozzle accepts 0.1–0.3 mm layers");
                nozzle.setCurrentIndex(nozzle.findData(0.1));
                check(height.minimum() == 0.025 && height.maximum() == 0.075 && height.value() == 0.075,
                    "the selected nozzle clamps layers above 75%");
                nozzle.setCurrentIndex(nozzle.findData(0.6));
                check(nozzle.currentData().toDouble() == 0.6 && otherNozzle.currentData() == nozzle.currentData()
                    && height.value() == 0.15 && otherHeight.minimum() == 0.15 && otherHeight.value() == height.value(),
                    "choosing a larger nozzle clamps layers below 25% in both panels");
                nozzle.setCurrentIndex(nozzle.findData(0.4));
                height.setValue(0.2);
                auto &shells = control<QSpinBox>(panel, "costShells");
                auto &moreShells = control<QToolButton>(panel, "costShellIncrease");
                auto &fewerShells = control<QToolButton>(panel, "costShellDecrease");
                for (auto *step : {&moreShells, &fewerShells}) {
                    const auto icon = step->icon().pixmap(step->iconSize()).toImage();
                    QRect ink;
                    for (int y = 0; y < icon.height(); ++y)
                        for (int x = 0; x < icon.width(); ++x)
                            if (qAlpha(icon.pixel(x, y)) > 0)
                                ink |= QRect(x, y, 1, 1);
                    check(step->text().isEmpty() && !ink.isEmpty()
                        && std::abs(ink.left() + ink.right() + 1 - icon.width()) <= 1
                        && std::abs(ink.top() + ink.bottom() + 1 - icon.height()) <= 1,
                        "each shell step uses a centered icon without text");
                }
                moreShells.click();
                check(shells.value() == 3, "plus increases the shell count");
                fewerShells.click();
                check(shells.value() == 2, "minus decreases the shell count");

                auto &rate = control<QLineEdit>(panel, "costMachineRate");
                auto &materialPrice = control<QLineEdit>(panel, "costMaterialPrice");
                check(rate.text() == QStringLiteral("10.00"), "machine cost defaults to ten per hour");
                check(materialPrice.text() == QStringLiteral("27.00"), "PLA has a default price in the panel currency");
                auto &material = control<QComboBox>(panel, "costMaterial");
                QStringList materialNames;
                for (int i = 0; i < material.count(); ++i)
                    materialNames.append(material.itemText(i));
                check(materialNames.first() == QStringLiteral("ABS")
                    && materialNames.contains(QStringLiteral("PEI (ULTEM 1010)"))
                    && materialNames.contains(QStringLiteral("PEI (ULTEM 9085)"))
                    && !materialNames.contains(QStringLiteral("PA-CFR (Creality)"))
                    && materialNames.contains(QStringLiteral("POM")) && materialNames.contains(QStringLiteral("PVDF"))
                    && materialNames.contains(QStringLiteral("PPSU")) && materialNames.contains(QStringLiteral("TPU (95A)"))
                    && std::ranges::is_sorted(materialNames),
                    "the material list contains the vendor materials in alphabetical order");
                material.showPopup();
                auto &popup = control<QWidget>(material, "comboPopup");
                auto &options = control<QListView>(popup, "comboOptions");
                auto &search = control<QLineEdit>(popup, "comboSearch");
                waitFor([&] { return options.verticalScrollBar()->maximum() > 0; },
                    "the material dropdown scrolls in a single column");
                check(popup.isVisible() && popup.height() < 370 && !options.isWrapping(),
                    "the open material list has a bounded height and one column");
                QImage popupImage(popup.size(), QImage::Format_ARGB32_Premultiplied);
                popupImage.fill(Qt::transparent);
                popup.render(&popupImage, QPoint(), QRegion(), QWidget::DrawChildren);
                check(popupImage.pixelColor(3, popup.height() / 2) == QApplication::palette().color(QPalette::Base),
                    "the material popup paints a solid panel background");
                check(options.model()->rowCount() == material.count(), "the full list remains available by scrolling");
                check(material.screen()->availableGeometry().contains(QRect(popup.mapToGlobal(QPoint()), popup.size())),
                    "the material popup stays within the screen");
                const auto typeMaterial = [](QWidget &field, const QString &query) {
                    QKeyEvent key(QEvent::KeyPress, 0, Qt::NoModifier, query);
                    QApplication::sendEvent(&field, &key);
                };
                const int fullHeight = popup.height();
                typeMaterial(search, QStringLiteral("ultem"));
                check(options.model()->rowCount() == 2 && popup.height() < fullHeight,
                    "a small set of matching materials uses a shorter popup");
                QApplication::processEvents();
                const auto secondIndex = options.model()->index(1, options.modelColumn());
                options.scrollTo(secondIndex);
                auto &list = *options.viewport();
                const auto secondResult = options.visualRect(secondIndex).intersected(list.rect());
                check(!secondResult.isEmpty(), "a matching item can be scrolled into view");
                mouse(list, QEvent::MouseMove, QPointF(-1, -1));
                const auto beforeHover = list.grab(secondResult).toImage();
                mouse(list, QEvent::MouseMove, secondResult.center());
                check(list.grab(secondResult).toImage() != beforeHover && options.currentIndex().row() == 0,
                    "hover highlights a search result without changing keyboard selection");
                search.clear();
                typeMaterial(search, QStringLiteral("gfr"));
                check(options.model()->rowCount() == 1
                    && options.currentIndex().data().toString() == QStringLiteral("PEEK-GFR"),
                    "search finds a case-insensitive substring while typing");
                QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QApplication::sendEvent(&search, &enter);
                check(material.currentText() == QStringLiteral("PEEK-GFR")
                    && materialPrice.text() == QStringLiteral("734.00")
                    && control<QLineEdit>(right, "costMaterialPriceB").text() == materialPrice.text(),
                    "selecting a search result fills the material price in both inspectors");
                QApplication::processEvents();
                typeMaterial(material, QStringLiteral("unknown"));
                auto *emptyPopup = QApplication::activePopupWidget();
                check(emptyPopup && emptyPopup->parentWidget() == &material, "keyboard search opens the material popup");
                auto &emptySearch = control<QLineEdit>(*emptyPopup, "comboSearch");
                check(emptySearch.text() == QStringLiteral("unknown")
                    && control<QLabel>(*emptyPopup, "comboEmpty").isVisible(),
                    "typing opens the material search and unmatched terms show an empty state");
                QApplication::sendEvent(&emptySearch, &enter);
                QKeyEvent dismiss(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QApplication::sendEvent(&emptySearch, &dismiss);
                check(material.currentText() == QStringLiteral("PEEK-GFR") && material.count() == materialNames.size(),
                    "dismissing an unmatched search preserves the selected material");
                material.setCurrentIndex(material.findText(QStringLiteral("PCTG")));
                check(materialPrice.text().isEmpty(), "generic materials await a material price");
                calculate(panel, "costEstimateMass", QStringLiteral(" g"));
                check(!control<QLabel>(panel, "costEstimateMass").text().contains(u'\n'),
                    "a material without a matching Slicer profile uses the geometry estimate");
                material.setCurrentIndex(material.findText(QStringLiteral("PLA")));
                for (const auto &[name, text] : {std::pair{"costLayerHeight", "mm"}, std::pair{"costInfill", "%"}}) {
                    auto &field = control<QDoubleSpinBox>(panel, name);
                    const auto *unit = field.findChild<QLabel *>(Qt::FindDirectChildrenOnly);
                    check(unit && field.suffix().isEmpty() && unit->text() == QString::fromLatin1(text)
                        && unit->property("secondary").toBool(), "print settings use the same muted inline units as rates");
                }
                const auto &speedUnit = control<QLabel>(speed, "costSpeedUnit");
                check(speedUnit.parentWidget() == speed.lineEdit() && speedUnit.text() == QStringLiteral("mm/s")
                    && speedUnit.alignment().testFlag(Qt::AlignRight) && speedUnit.property("secondary").toBool(),
                    "speed has an inline muted suffix aligned right");
                materialPrice.setText(QStringLiteral("38.5"));
                rate.setText(QStringLiteral("15"));
                check(cost.text() == QStringLiteral("—"), "rate edits wait for Calculate");
                calculate(panel, "costEstimatePrice", QStringLiteral(" USD"));
                auto &mass = control<QLabel>(panel, "costEstimateMass");
                if (!mass.text().contains(u'\n'))
                    for (auto *value : {&cost, &time, &mass})
                        check(value->text().contains(QStringLiteral(" – ")), "each numeric range has spaces around its dash");
                settle();
                check(moreShells.height() == shells.height() && fewerShells.height() == shells.height()
                    && shells.height() == control<QDoubleSpinBox>(panel, "costLayerHeight").height()
                    && shells.height() == control<QDoubleSpinBox>(panel, "costInfill").height(),
                    "shell step buttons fill the height of the numeric inputs");
                const auto edge = [&](QWidget &field) { return field.mapTo(&panel, QPoint(field.width(), 0)).x(); };
                const auto left = [&](QWidget &field) { return field.mapTo(&panel, QPoint()).x(); };
                check(materialPrice.width() == rate.width() && shells.width() < rate.width()
                    && edge(materialPrice) == edge(rate) && edge(moreShells) == edge(rate)
                    && edge(support) == edge(rate) && edge(nozzle) == edge(rate)
                    && left(shells) == left(rate) && left(nozzle) == left(rate)
                    && edge(control<QComboBox>(panel, "costMaterial")) == edge(rate),
                    "the shell field and nozzle dropdown align with the other inputs");
                check(support.mapTo(&panel, QPoint()).y() >= material.mapTo(&panel, QPoint(0, material.height())).y()
                    && support.mapTo(&panel, QPoint(0, support.height())).y() <= materialPrice.mapTo(&panel, QPoint()).y(),
                    "Support follows the material setting and precedes the rate inputs");
                const auto previousCost = cost.text();
                auto &otherInfill = control<QDoubleSpinBox>(right, "costInfillB");
                const double previousInfill = otherInfill.value();
                otherInfill.setValue(100);
                check(cost.text() == QStringLiteral("—") && time.text() == QStringLiteral("—")
                    && control<QLabel>(panel, "costEstimateMass").text() == QStringLiteral("—") && !copy.isEnabled(),
                    "changing inputs clears all results immediately");
                otherInfill.setValue(previousInfill);
                check(cost.text() == QStringLiteral("—"), "reverting an input does not restore a cleared result");
                otherInfill.setValue(100);
                control<QDoubleSpinBox>(right, "costLayerHeightB").setValue(0.10);
                check(control<QDoubleSpinBox>(panel, "costInfill").value() == 100
                    && control<QLineEdit>(right, "costMachineRateB").text() == QStringLiteral("15"),
                    "both inspectors share rates and printing settings");
                auto &calculateButton = control<QPushButton>(panel, "costCalculate");
                check(calculateButton.isEnabled() && calculateButton.toolTip().isEmpty()
                    && !panel.findChild<QLabel *>(QStringLiteral("costEstimatorStatus")),
                    "the Calculate button has no visible status label or ready prompt");
                settle();
                auto &inspector = control<QScrollArea>(window, "costInspector");
                const auto before = inspector.geometry();
                struct PanelLayoutEvents : QObject {
                    bool changed = false;
                    bool eventFilter(QObject *, QEvent *event) override
                    {
                        changed |= event->type() == QEvent::Resize || event->type() == QEvent::Move
                            || event->type() == QEvent::Hide;
                        return false;
                    }
                } layoutEvents;
                inspector.installEventFilter(&layoutEvents);
                panel.installEventFilter(&layoutEvents);
                calculateButton.click();
                check(calculateButton.isEnabled() && cost.text() == QStringLiteral("—"),
                    "a calculation leaves the displayed panel intact until new values are ready");
                const auto &bar = control<QProgressBar>(panel, "costCalculationProgress");
                check(bar.isVisible() && bar.maximum() == 0 && calculateButton.text() == QStringLiteral("Cancel"),
                    "the estimator starts with indeterminate progress and a cancel action");
                const auto &message = control<QLabel>(panel, "costCalculationMessage");
                const auto &elapsed = control<QLabel>(panel, "costCalculationElapsed");
                bar.parentWidget()->layout()->activate();
                check(message.isVisible() && elapsed.isVisible() && message.geometry().bottom() < bar.y()
                    && bar.geometry().bottom() < elapsed.y() && elapsed.alignment() == Qt::AlignCenter
                    && elapsed.text() == QStringLiteral("Elapsed time 0:00"),
                    "the centered elapsed time sits below the bar and the status sits above it");
                const auto group = message.geometry().united(elapsed.geometry());
                check(std::abs(group.center().y() - bar.parentWidget()->rect().center().y()) <= 1,
                    "the calculation status, progress bar and elapsed time are vertically centered");
                waitFor([&] { return cost.text().endsWith(QStringLiteral(" USD"))
                    && cost.text() != previousCost && time.text() != QStringLiteral("—"); },
                    "the recalculation publishes new values");
                settle();
                check(!layoutEvents.changed && inspector.geometry() == before,
                    "calculating and publishing the result leaves the panel geometry unchanged");
                auto &tree = control<QTreeWidget>(window, "partTreeA");
                tree.setCurrentItem(tree.topLevelItem(0));
                const auto toggle = [&] {
                    QKeyEvent key(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
                    QApplication::sendEvent(&tree, &key);
                };
                toggle();
                waitFor([&] {
                    return !calculateButton.isEnabled() && calculateButton.toolTip().startsWith(QStringLiteral("Show a part"));
                }, "hidden part clears the estimate");
                toggle();
                calculate(panel, "costEstimatePrice", QStringLiteral(" USD"));
                waitFor([&] {
                    return control<QPushButton>(right, "costCalculateB").toolTip().startsWith(QStringLiteral("A closed solid"));
                }, "the right inspector independently handles the open mesh");
                check(control<QLabel>(right, "costEstimatePriceB").text() == QStringLiteral("—"),
                    "no stale price for an open mesh");

                auto &tool = control<QToolButton>(window, "costEstimatorTool");
                auto &settings = control<QToolButton>(window, "settingsTool");
                auto &language = control<QComboBox>(window, "languageSetting");
                auto &currency = control<QComboBox>(window, "currencySetting");
                settings.click();
                check(!tool.isChecked() && !panel.isVisible() && currency.isVisible(), "Settings replaces the tool inspectors");
                currency.showPopup();
                auto &currencyPopup = control<QWidget>(currency, "comboPopup");
                auto &currencyOptions = control<QListView>(currencyPopup, "comboOptions");
                waitFor([&] { return currencyOptions.verticalScrollBar()->maximum() > 0; },
                    "the settings dropdown uses the shared scrollable list");
                check(!currencyOptions.isWrapping() && currencyOptions.model()->rowCount() == currency.count(),
                    "the currency list keeps all items in a single column");
                auto &currencySearch = control<QLineEdit>(currencyPopup, "comboSearch");
                check(currencySearch.placeholderText() == QStringLiteral("Search currencies…"),
                    "the currency dropdown has its own search prompt");
                currencySearch.setText(QStringLiteral("zzz"));
                const auto &noCurrencies = control<QLabel>(currencyPopup, "comboEmpty");
                check(noCurrencies.isVisible() && noCurrencies.text() == QStringLiteral("No matching currencies"),
                    "an unmatched currency search displays a useful empty state");
                currency.hidePopup();
                language.setCurrentIndex(language.findData(QStringLiteral("de")));
                check(currency.currentIndex() == 0 && currency.currentText().contains(QStringLiteral("EUR")),
                    "German changes automatic currency to EUR");
                control<QToolButton>(window, "settingsClose").click();
                tool.click();
                check(control<QLineEdit>(panel, "costMaterialPrice").text() == QStringLiteral("38,50"),
                    "locale changes preserve and reformat the numeric rate");
                calculate(panel, "costEstimatePrice", QStringLiteral(" EUR"));
                settings.click();
                selectCurrency(currency, QStringLiteral("chf"), QStringLiteral("CHF"));
                language.setCurrentIndex(language.findData(QStringLiteral("en")));
                check(currency.currentData().toString() == QStringLiteral("CHF"), "manual currency survives language changes");
                control<QToolButton>(window, "settingsClose").click();
                tool.click();
                calculate(panel, "costEstimatePrice", QStringLiteral(" CHF"));
                control<QToolButton>(window, "statsTool").click();
                check(!tool.isChecked() && !panel.isVisible(), "opening another tool closes the cost inspectors");
                typeSpeed(QStringLiteral("200"));
            }
            ViewerWindow restarted(timer, {}, slicers, requireSlicing);
            open(restarted);
            auto &panel = control<QWidget>(restarted, "costEstimator");
            check(control<QLineEdit>(panel, "costMachineRate").text() == QStringLiteral("15.00")
                && control<QDoubleSpinBox>(panel, "costInfill").value() == 100
                && control<QLabel>(panel, "costEstimatePrice").text().endsWith(QStringLiteral(" CHF")),
                "saved inputs and manual currency are restored");
            auto &restoredSpeed = control<QComboBox>(panel, "costSpeed");
            check(restoredSpeed.currentText() == QStringLiteral("200"), "the custom speed is restored on restart");
            control<QToolButton>(restarted, "settingsTool").click();
            auto &currency = control<QComboBox>(restarted, "currencySetting");
            selectCurrency(currency, QStringLiteral("auto"), QString{});
            check(currency.currentText().contains(QStringLiteral("USD")), "manual currency can be reset to automatic");
            control<QToolButton>(restarted, "settingsClose").click();
            control<QToolButton>(restarted, "costEstimatorTool").click();
            calculate(panel, "costEstimatePrice", QStringLiteral(" USD"));
            control<QToolButton>(restarted, "compareTool").click();
            check(panel.isVisible() && !control<QScrollArea>(restarted, "costInspectorB").isVisible(),
                "single-pane view keeps only its own cost inspector");
            return 0;
        }
        if (args.contains(QStringLiteral("--background-stats"))) {
            QSettings().setValue(QStringLiteral("languageMode"), QStringLiteral("en"));
            QSettings().setValue(QStringLiteral("resolution"), 4);
            ViewerWindow window(timer, {}, QStringList{paths[0], paths[1]});
            check(!window.findChild<QComboBox *>(QStringLiteral("languageSetting")),
                  "starting two imports does not construct settings synchronously");
            int frames = 0;
            QObject::connect(&window, &ViewerWindow::modelFramePresented, &window,
                [&](int, const QString &) { ++frames; });
            // Deliberately leave the window hidden: prefetch must not need a
            // presented frame or an open statistics inspector in either pane.
            waitFor([&] {
                return control<QLabel>(window, "statsSolids").text() == QStringLiteral("1")
                    && control<QLabel>(window, "statsBoundaryEdgesB").text() == QStringLiteral("4");
            }, "CAD and mesh statistics are prefetched without rendering or opening Stats");
            check(frames == 0 && !control<QToolButton>(window, "statsTool").isChecked(),
                  "statistics prefetch is independent of the first frame and Stats panel");
            window.openFiles({paths[1], paths[0]});
            waitFor([&] {
                return control<QLabel>(window, "statsBoundaryEdges").text() == QStringLiteral("4")
                    && control<QLabel>(window, "statsSolidsB").text() == QStringLiteral("1");
            }, "replacing both models refreshes the prefetched statistics");
            auto &viewport = dynamic_cast<Viewport &>(control<QWidget>(window, "viewport"));
            QString failed;
            QObject::connect(&window, &ViewerWindow::modelLoadFailed, &window,
                [&](int side, const QString &path, const QString &) { if (!side) failed = path; });
            viewport.modelUploadFailed(0);
            auto &status = control<QLabel>(window, "loadStatusA");
            check(failed == paths[1] && status.toolTip().contains(QStringLiteral("graphics memory")),
                  "GPU failure identifies the affected pane and file");
            const auto tiny = directory.filePath(QStringLiteral("tiny.obj"));
            write(tiny, "v 0 0 0\nv .01 0 0\nv 0 .01 0\nv 0 0 .01\n"
                        "f 1 3 2\nf 1 2 4\nf 1 4 3\nf 2 3 4\n");
            window.openFiles({tiny});
            waitFor([&] {
                const auto volume = control<QLabel>(window, "statsVolume").text().section(' ', 0, 0);
                return status.toolTip().isEmpty() && QLocale().toDouble(volume) > 0;
            }, "a new file clears GPU failures and small volumes do not round to zero");
            control<QToolButton>(window, "statsVolumeCopy").click();
            check(QApplication::clipboard()->text() == control<QLabel>(window, "statsVolume").text(),
                  "copy preserves significant digits for small volumes");
            control<QToolButton>(window, "settingsTool").click();
            check(window.findChild<QComboBox *>(QStringLiteral("languageSetting")),
                  "settings remain available after a deferred startup");
            control<QToolButton>(window, "settingsTool").click();
            checkDeferredParts(window, viewport, directory);
            window.openFiles({paths[0], paths[3]});
            control<QToolButton>(window, "statsTool").click();
            waitFor([&] {
                return control<QLabel>(window, "statsBoundsB").text().contains(QStringLiteral("25.400 mm"))
                    && control<QLabel>(window, "statsBounds").text().contains(QStringLiteral("2.000 mm"));
            }, "STEP and inch-based 3MF compare in common millimeters");
            check(control<QLabel>(window, "modelIdentityB").accessibleName().contains(QStringLiteral("in → mm")),
                  "compare identifies the source and converted unit");
            return 0;
        }
        exerciseLanguageSelection(timer);
        const bool surfaceTest = app.arguments().contains(QStringLiteral("--surface"));
        const bool measurementOnly = args.contains(QStringLiteral("--measurement-only"));
        {
            ViewerWindow window(timer, {}, testSlicers());
            auto *viewport = dynamic_cast<Viewport *>(window.findChild<QWidget *>(QStringLiteral("viewport")));
            check(viewport != nullptr, "viewport");
            if (!native)
                viewport->setApi(QRhiWidget::Api::Null);
            window.show();
            settle();
            if (args.contains(QStringLiteral("--measurement-angle"))) {
                window.openFiles({paths[1]});
                waitFor([&] { return modelReady(window, "A"); }, "load the angle test plate");
                viewport->orient(0, {0,0,1});
                control<QToolButton>(window, "measureTool").click();
                checkAngleCorner(window, *viewport, 0, native);
                return 0;
            }
            if (surfaceTest)
                exerciseSurfaceAndSpaceMouse(window, *viewport, paths, native);
            else
                exercise(window, *viewport, paths, native, measurementOnly);
        }
        if (measurementOnly)
            return 0;
        ViewerWindow restarted(timer, {}, testSlicers());
        if (surfaceTest) {
            check(control<QToolButton>(restarted, "defaultSurfaceColorSetting").text() == QStringLiteral("#4586BD"),
                  "a new viewer restores the saved surface color");
            check(control<QCheckBox>(restarted, "showOriginalModelColorsSetting").isChecked(),
                  "a new viewer restores the original model colors setting");
            check(control<QSlider>(restarted, "spaceMouseRotationSetting").value() == 125
                    && control<QSlider>(restarted, "spaceMouseZoomSetting").value() == 65
                    && control<QCheckBox>(restarted, "legacySpaceMouseSetting").isChecked(),
                  "a new viewer restores the SpaceMouse settings");
            QSettings oldSettings;
            oldSettings.remove(QStringLiteral("spaceMouseRotationPercentV2"));
            oldSettings.remove(QStringLiteral("spaceMouseZoomPercent"));
            oldSettings.setValue(QStringLiteral("spaceMouseRotation"), 225);
            oldSettings.setValue(QStringLiteral("spaceMouseZoom"), 160);
            ViewerWindow migrated(timer, {}, testSlicers());
            check(control<QSlider>(migrated, "spaceMouseRotationSetting").value() == 120
                    && control<QSlider>(migrated, "spaceMouseZoomSetting").value() == 40,
                  "values from the previous scale keep their effective speed");
            oldSettings.setValue(QStringLiteral("spaceMouseRotationPercent"), 75);
            ViewerWindow renormalized(timer, {}, testSlicers());
            check(control<QSlider>(renormalized, "spaceMouseRotationSetting").value() == 100,
                  "75% on the previous rotation scale maps to 100%");
            return 0;
        }
        check(control<QToolButton>(restarted, "xrayDisplay").isChecked()
                  && control<QComboBox>(restarted, "defaultDisplaySetting").currentIndex() == int(Display::Xray),
              "a new viewer opens in the saved startup display mode");
        for (const auto &slicer : testSlicers()) {
            const auto *option = restarted.findChild<QCheckBox *>(QStringLiteral("slicerSetting") + slicer.id);
            const auto *tool = restarted.findChild<QToolButton *>(QStringLiteral("slicerTool") + slicer.id);
            check(option && !option->isChecked() && tool && tool->isHidden(),
                  "deselected slicers stay hidden in a new viewer");
        }
        auto *viewport = dynamic_cast<Viewport *>(&control<QWidget>(restarted, "viewport"));
        check(viewport != nullptr, "viewport");
        if (!native)
            viewport->setApi(QRhiWidget::Api::Null);
        restarted.show();
        auto &compare = control<QToolButton>(restarted, "compareTool");
        auto &measure = control<QToolButton>(restarted, "measureTool");
        auto &measurePanel = control<QWidget>(restarted, "measurePanel");
        compare.click();
        drop(*viewport, 1, {paths[1]});
        waitFor([&] { return measure.isEnabled(); }, "a model in B enables the shared tools");
        measure.click();
        check(measure.isChecked() && measurePanel.isVisible(), "Measure opens when only B has a model");
        compare.click();
        check(compare.isEnabled() && !measure.isEnabled() && !measure.isChecked() && !measurePanel.isVisible()
                  && control<QWidget>(restarted, "orientationCube").isHidden(),
              "closing Compare disables model tools when the remaining pane is empty");
        compare.click();
        check(measure.isEnabled() && !measure.isChecked(), "reopening Compare makes B available for a new tool action");
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
