#include "cost_estimator.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <stdexcept>

using namespace apium;

namespace {

void check(bool condition, const char *message)
{
    if (!condition)
        throw std::runtime_error(message);
}

bool near(double actual, double expected, double tolerance = 0.001)
{
    return std::abs(actual - expected) <= tolerance;
}

// The benchmark scripts send a preset index for their calibrated speed cases.
int benchmarkSpeed(int index)
{
    return index >= 0 && std::size_t(index) < printSpeeds.size() ? printSpeeds[index] : 0;
}

Scene fixture()
{
    Scene scene;
    auto &mesh = scene.meshes.emplace_back();
    mesh.vertices = {{0,0,0},{20,0,0},{20,20,0},{0,20,0},{0,0,20},{20,0,20},{20,20,20},{0,20,20}};
    mesh.triangles = {0,2,1,0,3,2,4,5,6,4,6,7,0,1,5,0,5,4,1,2,6,1,6,5,
                      2,3,7,2,7,6,3,0,4,3,4,7};
    scene.instances.push_back({0, {}});
    finalize(scene);
    return scene;
}

void exercise()
{
    auto scene = fixture();
    const auto stats = statistics(scene);
    check(stats.volume && near(*stats.volume, 8000), "cube is defined in scene units");
    const auto geometry = analyzePrintGeometry(scene, nullptr, 1, *stats.volume);
    check(geometry && !geometry->approximate && geometry->supportGaps.empty()
        && !geometry->enclosedFootprintGap, "cube has no support or footprint gap");
    check(geometry->paths && geometry->paths->shortRoadWeight > 0 && geometry->paths->travelGapWeight == 0,
        "cube has contiguous roads");
    PrintSettings settings;
    const auto defaultEstimate = estimatePrint(*geometry, settings);
    check(defaultEstimate && defaultEstimate->grams.low > 0
        && defaultEstimate->grams.high > defaultEstimate->grams.central, "ordered filament span");
    check(defaultEstimate->seconds.low < defaultEstimate->seconds.central
        && defaultEstimate->seconds.central < defaultEstimate->seconds.high
        && !defaultEstimate->timeRangeLimited
        && defaultEstimate->seconds.high - defaultEstimate->seconds.low < 15 * 60,
        "ordinary small prints have a range measured in minutes");
    const PrintSettings fine{0.1, 0.05, 2, 1, false, printSpeeds.front(), 0};
    const auto fineEstimate = estimatePrint(*geometry, fine);
    check(fineEstimate && fineEstimate->timeRangeLimited && near(geometry->longestDimension, 20)
        && near(fineEstimate->seconds.high - fineEstimate->seconds.low, 30 * 60),
        "a long job on a small part keeps the small-part range limit");
    const auto large = analyzePrintGeometry(scene, nullptr, 5, *stats.volume);
    check(large && near(large->longestDimension, 100), "range limits use physical dimensions");
    const auto largeEstimate = estimatePrint(*large, settings);
    check(largeEstimate && largeEstimate->timeRangeLimited
        && near(largeEstimate->seconds.high - largeEstimate->seconds.low, 60 * 60),
        "long large prints use the one-hour range limit");
    settings.infill = 0;
    const auto shell = estimatePrint(*geometry, settings);
    check(shell && shell->partVolume > 0 && shell->partVolume < defaultEstimate->partVolume, "0% prints shells");
    settings.infill = 1;
    const auto solid = estimatePrint(*geometry, settings);
    check(solid && near(solid->partVolume, 8000) && near(solid->grams.central, 9.92), "100% prints the full solid");
    settings.shells = 0;
    settings.infill = 0;
    check(!estimatePrint(*geometry, settings), "empty print settings are invalid");
    settings = {};
    for (const auto nozzle : printNozzles) {
        settings.nozzle = nozzle;
        settings.layerHeight = 0.25 * nozzle;
        check(validPrintSettings(settings), "25% layer height is valid");
        settings.layerHeight -= 0.001;
        check(!validPrintSettings(settings), "layer height below 25% is rejected");
        settings.layerHeight = 0.75 * nozzle;
        check(validPrintSettings(settings), "75% layer height is valid");
        settings.layerHeight += 0.001;
        check(!validPrintSettings(settings), "layer height above 75% is rejected");
    }
    check(formatPrintDuration(59) == QStringLiteral("0m") && formatPrintDuration(420) == QStringLiteral("7m")
        && formatPrintDuration(3600) == QStringLiteral("1h0m") && formatPrintDuration(7380) == QStringLiteral("2h3m")
        && formatPrintDuration(86400 + 420) == QStringLiteral("1d0h7m")
        && formatPrintDuration(86400 + 7380) == QStringLiteral("1d2h3m"), "print time omits leading zero units");
    settings = {};
    settings.speed = printSpeeds.front();
    const auto slow = estimatePrint(*geometry, settings);
    settings.speed = printSpeeds.back();
    const auto fast = estimatePrint(*geometry, settings);
    check(slow && fast && slow->seconds.central > fast->seconds.central
        && near(slow->grams.central, fast->grams.central), "speed affects time independently of mass");
    auto customSettings = settings;
    const auto largeFast = estimatePrint(*large, customSettings);
    customSettings.speed = 100;
    const auto custom = estimatePrint(*large, customSettings);
    check(custom && largeFast && custom->seconds.central > largeFast->seconds.central
        && custom->seconds.central < largeEstimate->seconds.central
        && near(custom->grams.central, largeFast->grams.central), "custom speed is used for print time");
    customSettings.speed = 200;
    const auto fastest = estimatePrint(*large, customSettings);
    check(fastest && fastest->seconds.central < largeFast->seconds.central, "200 mm/s is accepted and can shorten the estimate");
    customSettings.speed = 201;
    check(!validPrintSettings(customSettings), "speeds above 200 mm/s are rejected");
    customSettings.speed = 0;
    check(!validPrintSettings(customSettings), "zero speed is rejected");
    auto motionSettings = settings;
    motionSettings.material = 2; // The PEEK profile has no cooling floor.
    detail::PrintMotionLimits motion{150, 650, 5, 0.5, 30};
    const auto motionFast = detail::estimatePrintWithMotionModel(*geometry, motionSettings, motion);
    motion.xyAcceleration = 325;
    const auto motionSlower = detail::estimatePrintWithMotionModel(*geometry, motionSettings, motion);
    check(motionFast && motionSlower && motionSlower->depositionSeconds > motionFast->depositionSeconds
        && motionSlower->travelSeconds > motionFast->travelSeconds, "lower acceleration makes both motion types slower");
    motion.xyAcceleration = 0;
    check(!detail::estimatePrintWithMotionModel(*geometry, settings, motion), "invalid motion limits are rejected");
    settings.material = 4;
    const auto heavy = estimatePrint(*geometry, settings);
    check(heavy && heavy->grams.central > fast->grams.central, "material density affects mass");
    const auto cost = printCost(*fast, 40, 8);
    check(near(cost.central, fast->grams.central / 1000 * 40 + fast->seconds.central / 3600 * 8)
        && cost.low <= cost.central && cost.high >= cost.central, "cost combines rates and ranges");
    const auto zero = printCost(*fast, 0, 0);
    check(zero.low == 0 && zero.high == 0, "zero rates are valid");

    auto detour = *geometry;
    detour.enclosedFootprintGap = true;
    settings = {};
    settings.material = 2;
    const auto openPeek = estimatePrint(*geometry, settings);
    const auto detourPeek = estimatePrint(detour, settings);
    check(openPeek && detourPeek && detourPeek->seconds.central > openPeek->seconds.central
        && near(detourPeek->grams.central, openPeek->grams.central), "PEEK travel detours affect time only");

    auto frame = fixture();
    frame.instances.clear();
    constexpr std::array footprints{
        std::array{0, 0, 20, 5}, std::array{0, 15, 20, 5},
        std::array{0, 5, 5, 10}, std::array{15, 5, 5, 10}
    };
    for (const auto &box : footprints) {
        QMatrix4x4 matrix;
        matrix.translate(box[0], box[1], 0);
        matrix.scale(box[2] / 20.0f, box[3] / 20.0f, 1);
        frame.instances.push_back({0, matrix});
    }
    const auto frameGeometry = analyzePrintGeometry(frame, nullptr, 1, 6000);
    check(frameGeometry && frameGeometry->enclosedFootprintGap && !frameGeometry->overlapping,
        "a hole in the footprint can add travel uncertainty");
    check(frameGeometry->paths && frameGeometry->paths->travelGapWeight > 0
        && frameGeometry->paths->shortRoadWeight > geometry->paths->shortRoadWeight,
        "the opening interrupts sampled print roads");
    settings.speed = printSpeeds.back();
    detail::PrintTimeAdjustment hybrid;
    const auto benchmarkFrame = detail::estimatePrintForBenchmark(*frameGeometry, settings, hybrid);
    const auto viewerFrame = estimatePrint(*frameGeometry, settings);
    check(benchmarkFrame && viewerFrame && hybrid.shortRoadExposure > 0 && hybrid.travelGapExposure > 0
        && near(viewerFrame->seconds.central, benchmarkFrame->seconds.central)
        && !near(viewerFrame->seconds.central, hybrid.baselineSeconds), "viewer uses both calibrated motion inputs");

    QMatrix4x4 transform;
    transform.translate(0, 0, 30);
    transform.scale(0.5);
    scene.instances.push_back({0, transform});
    const auto assembly = analyzePrintGeometry(scene, nullptr, 1, 9000);
    check(assembly && !assembly->supportGaps.empty(), "overhang above a separate solid");
    settings = {};
    settings.speed = printSpeeds.front();
    const auto unsupported = estimatePrint(*assembly, settings);
    settings.support = true;
    const auto supported = estimatePrint(*assembly, settings);
    check(unsupported && supported && unsupported->supportVolume == 0 && supported->supportVolume > 0
        && supported->grams.central > unsupported->grams.central
        && supported->seconds.central > unsupported->seconds.central, "support consumes both filament and time");
    const InstanceMask onlySecond{0, 1};
    const auto moved = analyzePrintGeometry(scene, &onlySecond, 2, 1000);
    check(moved && moved->bodies.size() == 1 && moved->supportGaps.empty() && near(moved->height, 20)
        && near(moved->bodies.front().volume, 8000), "visibility, physical scale and bed placement");
    const InstanceMask hidden{0, 0};
    check(!analyzePrintGeometry(scene, &hidden, 1, 0), "hidden parts have no estimate");
    check(!analyzePrintGeometry(scene, nullptr, 1, 9000, std::make_shared<std::atomic_bool>(true)),
        "cancel the calculation");
}

int reference(const QStringList &args)
{
    std::shared_ptr<const Scene> scene;
    loadModel(args[2], std::make_shared<std::atomic_bool>(false),
        [&](LoadResult loaded) { scene = std::move(loaded.scene); }, false);
    if (!scene)
        return 2;
    const auto stats = statistics(*scene);
    if (!stats.volume)
        return 3;
    const PrintSettings settings{args[3].toDouble(), args[4].toDouble(), args[5].toInt(),
        args[6].toDouble() / 100, args[7].toInt() != 0, benchmarkSpeed(args[8].toInt()), args[9].toInt()};
    QElapsedTimer clock;
    clock.start();
    const auto geometry = analyzePrintGeometry(*scene, nullptr, 1, *stats.volume);
    if (!geometry)
        return 4;
    const auto coldMs = clock.nsecsElapsed() / 1e6;
    clock.restart();
    const auto estimate = estimatePrint(*geometry, settings);
    const auto warmMs = clock.nsecsElapsed() / 1e6;
    if (!estimate)
        return 5;
    std::cout << std::setprecision(9) << estimate->grams.low << ' ' << estimate->grams.central << ' '
              << estimate->grams.high << ' ' << estimate->seconds.low << ' ' << estimate->seconds.central << ' '
              << estimate->seconds.high << ' ' << coldMs << ' ' << warmMs << ' ' << *stats.volume << ' '
              << estimate->partVolume << ' ' << estimate->supportVolume << ' ' << int(estimate->approximate) << '\n';
    return 0;
}

int referenceBatch(const QString &path)
{
    std::string input;
    std::getline(std::cin, input);
    const auto request = QJsonDocument::fromJson(QByteArray::fromStdString(input));
    if (!request.isArray())
        throw std::runtime_error("Expected a JSON array of print settings on stdin.");

    std::shared_ptr<const Scene> scene;
    loadModel(path, std::make_shared<std::atomic_bool>(false),
        [&](LoadResult loaded) { scene = std::move(loaded.scene); }, false);
    if (!scene)
        throw std::runtime_error("Could not import the benchmark model.");
    const auto stats = statistics(*scene);
    if (!stats.volume || !stats.bounds.valid || *stats.volume <= 0)
        throw std::runtime_error("Benchmark model has no closed solid volume.");
    const auto size = stats.bounds.high - stats.bounds.low;
    QElapsedTimer clock;
    clock.start();
    const auto geometry = analyzePrintGeometry(*scene, nullptr, 1, *stats.volume);
    if (!geometry)
        throw std::runtime_error("Could not analyze the benchmark model.");
    const double coldMs = clock.nsecsElapsed() / 1e6;

    QJsonArray rows;
    for (const auto raw : request.array()) {
        const auto row = raw.toObject();
        const auto id = row.value(QStringLiteral("id")).toString();
        const PrintSettings settings{
            row.value(QStringLiteral("nozzle")).toDouble(),
            row.value(QStringLiteral("height")).toDouble(),
            row.value(QStringLiteral("shells")).toInt(-1),
            row.value(QStringLiteral("infill")).toDouble(-1) / 100,
            row.value(QStringLiteral("support")).toBool(),
            benchmarkSpeed(row.value(QStringLiteral("speed")).toInt(-1)),
            row.value(QStringLiteral("material")).toInt(-1)
        };
        detail::PrintTimeAdjustment adjustment;
        clock.restart();
        const auto estimate = detail::estimatePrintForBenchmark(*geometry, settings, adjustment);
        const double warmMs = clock.nsecsElapsed() / 1e6;
        if (id.isEmpty() || !estimate)
            throw std::runtime_error("Cannot estimate requested case " + id.toStdString());
        const auto &material = printMaterials[std::size_t(settings.material)];
        const double gramsToMm3 = 1000 / material.density;
        QJsonObject result{
            {QStringLiteral("id"), id},
            {QStringLiteral("volume_low_mm3"), estimate->grams.low * gramsToMm3},
            {QStringLiteral("volume_mm3"), estimate->partVolume + estimate->supportVolume},
            {QStringLiteral("volume_high_mm3"), estimate->grams.high * gramsToMm3},
            {QStringLiteral("part_mm3"), estimate->partVolume},
            {QStringLiteral("support_mm3"), estimate->supportVolume},
            {QStringLiteral("time_low_s"), estimate->seconds.low},
            {QStringLiteral("time_s"), estimate->seconds.central},
            {QStringLiteral("time_high_s"), estimate->seconds.high},
            {QStringLiteral("prior_time_s"), adjustment.baselineSeconds},
            {QStringLiteral("hybrid_short_exposure"), adjustment.shortRoadExposure},
            {QStringLiteral("hybrid_travel_exposure"), adjustment.travelGapExposure},
            {QStringLiteral("estimate_ms"), warmMs}
        };
        if (geometry->paths) {
            result.insert(QStringLiteral("short_road_weight"), geometry->paths->shortRoadWeight);
            result.insert(QStringLiteral("travel_gap_weight"), geometry->paths->travelGapWeight);
        }
        if (row.contains(QStringLiteral("motion_limits"))) {
            const auto motion = row.value(QStringLiteral("motion_limits")).toObject();
            const detail::PrintMotionLimits limits{motion.value(QStringLiteral("xy_speed")).toDouble(),
                motion.value(QStringLiteral("xy_acceleration")).toDouble(),
                motion.value(QStringLiteral("corner_speed")).toDouble(-1),
                motion.value(QStringLiteral("minimum_cruise_ratio")).toDouble(-1),
                motion.value(QStringLiteral("z_speed")).toDouble()};
            clock.restart();
            const auto experimental = detail::estimatePrintWithMotionModel(*geometry, settings, limits);
            if (!experimental)
                throw std::runtime_error("Cannot estimate experimental motion for case " + id.toStdString());
            const double experimentalMs = clock.nsecsElapsed() / 1e6;
            result.insert(QStringLiteral("motion_time_s"), experimental->depositionSeconds + experimental->travelSeconds);
            result.insert(QStringLiteral("motion_deposition_s"), experimental->depositionSeconds);
            result.insert(QStringLiteral("motion_travel_s"), experimental->travelSeconds);
            result.insert(QStringLiteral("motion_estimate_ms"), experimentalMs);
        }
        rows.append(result);
    }
    const QJsonObject response{
        {QStringLiteral("triangles"), double(stats.mesh.triangles)},
        {QStringLiteral("model_volume_mm3"), *stats.volume},
        {QStringLiteral("size_mm"), QJsonArray{size.x(), size.y(), size.z()}},
        {QStringLiteral("geometry_ms"), coldMs},
        {QStringLiteral("approximate"), geometry->approximate},
        {QStringLiteral("enclosed_footprint_gap"), geometry->enclosedFootprintGap},
        {QStringLiteral("cases"), rows}
    };
    std::cout << QJsonDocument(response).toJson(QJsonDocument::Compact).constData() << '\n';
    return 0;
}

int benchmark()
{
    constexpr int divisions = 91;
    for (int attempt = 0; attempt < 5; ++attempt) {
        Scene scene;
        auto &mesh = scene.meshes.emplace_back();
        for (int axis = 0; axis < 3; ++axis) {
            const int u = (axis + 1) % 3, v = (axis + 2) % 3;
            for (const int high : {0, 1}) {
                for (int y = 0; y <= divisions; ++y)
                    for (int x = 0; x <= divisions; ++x) {
                        std::array<float, 3> point{};
                        point[axis] = 20.0f * high;
                        point[u] = 20.0f * x / divisions;
                        point[v] = 20.0f * y / divisions;
                        mesh.vertices.push_back({point[0], point[1], point[2]});
                    }
                constexpr Index stride = divisions + 1;
                const Index start = Index(mesh.vertices.size()) - stride * stride;
                for (int y = 0; y < divisions; ++y)
                    for (int x = 0; x < divisions; ++x) {
                        const Index a = start + y * stride + x;
                        const Index b = a + 1, c = b + stride, d = a + stride;
                        if (high)
                            mesh.triangles.insert(mesh.triangles.end(), {a,b,c,a,c,d});
                        else
                            mesh.triangles.insert(mesh.triangles.end(), {a,c,b,a,d,c});
                    }
            }
        }
        scene.instances.push_back({0, {}});
        finalize(scene);
        const auto stats = statistics(scene);
        check(stats.volume.has_value(), "dense fixture is closed");
        QElapsedTimer clock;
        clock.start();
        const auto geometry = analyzePrintGeometry(scene, nullptr, 1, *stats.volume);
        check(geometry && !geometry->approximate, "dense fixture preserves sampled geometry");
        const auto coldMs = clock.nsecsElapsed() / 1e6;
        clock.restart();
        const auto estimate = estimatePrint(*geometry, {});
        const auto warmMs = clock.nsecsElapsed() / 1e6;
        check(estimate && estimate->grams.central > 0, "dense fixture has a material estimate");
        std::cout << scene.triangles << " triangles, cold_ms=" << coldMs << " warm_ms=" << warmMs << '\n';
    }
    return 0;
}

}

int main(int argc, char **argv)
{
    const QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 10 && args[1] == QStringLiteral("--reference"))
        return reference(args);
    try {
        if (args.size() == 3 && args[1] == QStringLiteral("--reference-batch"))
            return referenceBatch(args[2]);
        if (args.size() == 2 && args[1] == QStringLiteral("--benchmark"))
            return benchmark();
        exercise();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
