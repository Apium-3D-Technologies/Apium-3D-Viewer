#include "window.hpp"

#include <QApplication>
#include <QDebug>
#include <QDir>
#include <QDirListing>
#include <QEventLoop>
#include <QFile>
#include <QMap>
#include <QSet>
#include <QStyleFactory>
#include <QTemporaryDir>
#include <QToolButton>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
struct Fixture {
    QString path, stem, type, shape;
};

using Fixtures = QList<Fixture>;
using Rounds = QList<Fixtures>;

QString format(const QString &extension)
{
    if (extension == QStringLiteral("stp"))
        return QStringLiteral("step");
    if (extension == QStringLiteral("igs"))
        return QStringLiteral("iges");
    return extension;
}

QString shape(const QString &stem, const QString &type)
{
    const bool acis = type == QStringLiteral("sat") || type == QStringLiteral("sab");
    const bool solid = type == QStringLiteral("brep") || type == QStringLiteral("step")
        || type == QStringLiteral("iges");
    const bool fusion = type == QStringLiteral("f3d");

    // These fixture families use the same filename stem for different geometries.
    if (stem == QStringLiteral("small") && (solid || acis || fusion))
        return QStringLiteral("small:box");
    if (stem == QStringLiteral("grouped")) {
        if (solid)
            return QStringLiteral("grouped:round-caps");
        if (fusion)
            return QStringLiteral("grouped:fusion-bodies");
    }
    if (stem == QStringLiteral("large")) {
        if (solid || fusion)
            return QStringLiteral("large:perforated");
        if (acis)
            return QStringLiteral("large:raised-blocks");
    }
    return stem;
}

Fixtures readFixtures(const QDir &root)
{
    using Flag = QDirListing::IteratorFlag;
    Fixtures fixtures;
    for (const auto &entry : QDirListing(root.absolutePath(), Flag::FilesOnly | Flag::Recursive)) {
        const auto path = entry.absoluteFilePath();
        const auto extension = entry.suffix().toLower();
        const bool model = apium::supportsModel(path);
        if (!model && extension != QStringLiteral("mtl") && extension != QStringLiteral("bin"))
            continue;
        QFile file(path);
        if (file.open(QIODevice::ReadOnly) && file.peek(64).startsWith("version https://git-lfs.github.com/spec/v1")) {
            qCritical().noquote() << root.relativeFilePath(path) << "is a Git LFS pointer. Run git lfs pull.";
            return {};
        }
        if (model) {
            const auto stem = entry.completeBaseName().toCaseFolded();
            const auto type = format(extension);
            fixtures.push_back({path, stem, type, shape(stem, type)});
        }
    }
    std::ranges::sort(fixtures, {}, &Fixture::path);
    return fixtures;
}

Fixtures appendPairs(const Fixtures &fixtures, Rounds &rounds)
{
    QMap<QString, Fixtures> byType;
    for (const auto &fixture : fixtures)
        byType[fixture.type].push_back(fixture);
    auto buckets = byType.values();
    while (buckets.size() >= 2) {
        // Use the two most common types first so there are as few leftovers as possible.
        std::stable_sort(buckets.begin(), buckets.end(), [](const auto &a, const auto &b) {
            return a.size() > b.size();
        });
        rounds.push_back({buckets[0].takeFirst(), buckets[1].takeFirst()});
        buckets.removeIf([](const auto &bucket) { return bucket.isEmpty(); });
    }
    return buckets.isEmpty() ? Fixtures{} : buckets.takeFirst();
}

int match(const Fixture &a, const Fixture &b)
{
    if (a.type == b.type)
        return -1;
    if (a.shape == b.shape)
        return 2;
    return int(a.stem == b.stem);
}

Rounds makeRounds(const Fixtures &fixtures)
{
    Rounds rounds;
    QMap<QString, Fixtures> byShape, byStem;
    for (const auto &fixture : fixtures)
        byShape[fixture.shape].push_back(fixture);
    for (const auto &group : std::as_const(byShape))
        for (const auto &fixture : appendPairs(group, rounds))
            byStem[fixture.stem].push_back(fixture);
    Fixtures remaining;
    for (const auto &group : std::as_const(byStem))
        remaining.append(appendPairs(group, rounds));
    remaining = appendPairs(remaining, rounds);

    // The leftovers now share one type. Split an existing pair to use two of them
    // without repeating fixtures, while retaining as many geometry matches as possible.
    while (remaining.size() >= 2) {
        const auto &first = remaining[0];
        const auto &second = remaining[1];
        const auto score = [&](const Fixtures &pair) {
            if (pair[0].type == first.type || pair[1].type == first.type)
                return -1;
            const int forward = match(first, pair[0]) + match(second, pair[1]);
            const int reversed = match(first, pair[1]) + match(second, pair[0]);
            return 2 + std::max(forward, reversed) - match(pair[0], pair[1]);
        };
        const auto best = std::ranges::max_element(rounds, {}, score);
        if (best == rounds.end() || score(*best) < 0)
            break;
        auto pair = *best;
        if (match(first, pair[0]) + match(second, pair[1]) < match(first, pair[1]) + match(second, pair[0]))
            pair.swapItemsAt(0, 1);
        *best = {first, pair[0]};
        rounds.push_back({second, pair[1]});
        remaining.remove(0, 2);
    }

    for (const auto &fixture : std::as_const(remaining)) {
        const auto preference = [&](const Fixture &candidate) { return match(fixture, candidate); };
        const auto companion = std::ranges::max_element(fixtures, {}, preference);
        rounds.push_back(preference(*companion) >= 0 ? Fixtures{fixture, *companion} : Fixtures{fixture});
    }
    return rounds;
}

QStringList rotate(apium::ViewerWindow &window, apium::Viewport &viewport, const QStringList &paths,
                   const bool &graphicsFailed)
{
    constexpr int stepsPerTurn = 24;
    std::array<bool, 2> presented{};
    std::array<QString, 2> errors;
    QEventLoop loop;
    QTimer tick, deadline;
    int steps = 0;
    bool rotated = false;
    QObject::connect(&window, &apium::ViewerWindow::modelFramePresented, &loop, [&](int side, const QString &path) {
        if (side < paths.size() && paths[side] == path)
            presented[side] = true;
    });
    QObject::connect(&window, &apium::ViewerWindow::modelLoadFailed, &loop,
        [&](int side, const QString &path, const QString &message) {
            if (side < paths.size() && paths[side] == path)
                errors[side] = message;
        });
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(&tick, &QTimer::timeout, &loop, [&] {
        if (!window.isVisible() || graphicsFailed) {
            loop.quit();
            return;
        }
        int ready = 0;
        for (int side = 0; side < paths.size(); ++side) {
            if (!errors[side].isEmpty())
                continue;
            if (!presented[side])
                return;
            ++ready;
        }
        if (!ready || steps == stepsPerTurn) {
            rotated = ready > 0;
            loop.quit();
            return;
        }
        if (steps == 0)
            viewport.fit(0);
        const std::array before{viewport.orientation(0), viewport.orientation(1)};
        // The cube's orbit moves 0.4 degrees per pixel and updates both panes.
        viewport.orbitFromCube({360.0 / (stepsPerTurn * 0.4), steps < stepsPerTurn / 2 ? -3.0 : 3.0});
        for (int side = 0; side < paths.size(); ++side)
            if (errors[side].isEmpty() && std::abs(QQuaternion::dotProduct(before[side], viewport.orientation(side))) > 0.99999f)
                errors[side] = QStringLiteral("The camera did not rotate.");
        presented.fill(false);
        ++steps;
    });

    window.openFiles(paths);
    deadline.setSingleShot(true);
    deadline.start(30000);
    tick.start(30);
    loop.exec();

    QStringList completed;
    for (int side = 0; side < paths.size(); ++side) {
        if (rotated && errors[side].isEmpty()) {
            completed.push_back(paths[side]);
        } else {
            const auto reason = !errors[side].isEmpty() ? errors[side] : graphicsFailed
                ? QStringLiteral("Graphics renderer failed.") : !window.isVisible()
                ? QStringLiteral("Viewer window closed.") : QStringLiteral("Timed out waiting for rendered frames.");
            qCritical().noquote() << paths[side] << '-' << reason;
        }
    }
    return completed;
}
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (app.arguments().size() != 2) {
        qCritical("Usage: apium-model-smoke <models-directory>");
        return 1;
    }
    const QDir root(app.arguments().at(1));
    const auto fixtures = readFixtures(root);
    if (fixtures.isEmpty()) {
        qCritical().noquote() << "No model fixtures ready in" << root.absolutePath();
        return 1;
    }
    const auto rounds = makeRounds(fixtures);
    QTemporaryDir settings;
    if (!settings.isValid()) {
        qCritical("Could not create a temporary viewer settings directory.");
        return 1;
    }
    app.setOrganizationName(QStringLiteral("ApiumViewerTests"));
    app.setApplicationName(QStringLiteral("ModelSmoke"));
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    // High resolution loads the final CAD mesh before the orbit starts.
    QSettings().setValue(QStringLiteral("resolution"), 2);
    QElapsedTimer start;
    start.start();
    bool graphicsFailed = false;
    apium::ViewerWindow window(start, {});
    auto *viewport = dynamic_cast<apium::Viewport *>(window.findChild<QWidget *>(QStringLiteral("viewport")));
    auto *compare = window.findChild<QToolButton *>(QStringLiteral("compareTool"));
    if (!viewport || !compare) {
        qCritical("Could not find the viewer's Compare controls.");
        return 1;
    }
    viewport->graphicsFailed = [&] { graphicsFailed = true; };
    window.show();

    QSet<QString> tested;
    bool success = true;
    qsizetype attempted = 0;
    for (const auto &round : rounds) {
        QStringList paths, names;
        for (const auto &fixture : round) {
            paths.push_back(fixture.path);
            names.push_back(root.relativeFilePath(fixture.path));
        }
        if (paths.size() == 1 && compare->isChecked())
            compare->click();
        const auto title = QStringLiteral("Model smoke %1/%2 — %3").arg(++attempted).arg(rounds.size())
            .arg(names.join(QStringLiteral("  |  ")));
        window.setWindowTitle(title);
        qInfo().noquote() << title;
        const auto completed = rotate(window, *viewport, paths, graphicsFailed);
        for (const auto &path : completed)
            tested.insert(path);
        success &= completed.size() == paths.size();
        if (graphicsFailed || !window.isVisible())
            break;
    }
    qInfo().noquote() << QStringLiteral("Loaded and rotated %1/%2 distinct models in %3 rounds.")
        .arg(tested.size()).arg(fixtures.size()).arg(attempted);
    return success && tested.size() == fixtures.size() ? 0 : 1;
}
