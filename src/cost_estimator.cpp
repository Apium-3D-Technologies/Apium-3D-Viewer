#include "cost_estimator.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>

namespace apium {
namespace {

constexpr int sampleResolution = 64;
constexpr double supportNormal = 0.573576436; // cos(55° above the bed)

constexpr double beadArea(double width, double layerHeight)
{
    return layerHeight * (width - layerHeight) + std::numbers::pi * layerHeight * layerHeight / 4;
}

struct BodySource {
    const Mesh *mesh;
    QMatrix4x4 inverse, normals;
    Bounds bounds;
    std::size_t body;
    double projectedSupport, supportMoment;
};

struct Interval {
    double bottom, top, bottomNormal;
};

std::optional<PrintGeometry::PathFeatures> measurePaths(const std::vector<std::vector<Interval>> &columns,
    int samplesX, int samplesY, double stepX, double stepY, double bed, double bandHeight, std::size_t bands,
    const Cancel &cancel)
{
    double roadLength = 0, shortRoadLength = 0, gapLength = 0;
    std::vector<std::uint8_t> occupied(columns.size());
    const auto scan = [&](int lines, int cells, int lineStride, int cellStride, double step) {
        for (int line = 0; line < lines; ++line) {
            int run = 0, lastOccupied = -1;
            for (int cell = 0; cell <= cells; ++cell) {
                if (cell < cells && occupied[std::size_t(line * lineStride + cell * cellStride)]) {
                    if (run == 0 && lastOccupied >= 0)
                        gapLength += (cell - lastOccupied - 1) * step;
                    ++run;
                    lastOccupied = cell;
                } else if (run > 0) {
                    const double length = run * step;
                    // Soft weighting avoids a discontinuity when a sampled run crosses 8 mm.
                    const double shortWeight = 8.0 / (8.0 + length);
                    roadLength += length;
                    shortRoadLength += length * shortWeight * shortWeight;
                    run = 0;
                }
            }
        }
    };
    for (std::size_t band = 0; band < bands; ++band) {
        if (cancel && *cancel)
            return {};
        const double z = bed + (double(band) + 0.5) * bandHeight;
        for (std::size_t i = 0; i < columns.size(); ++i)
            occupied[i] = std::ranges::any_of(columns[i], [z](const Interval &interval) {
                return z >= interval.bottom && z < interval.top;
            });
        scan(samplesY, samplesX, samplesX, 1, stepX);
        scan(samplesX, samplesY, 1, samplesX, stepY);
    }
    if (roadLength == 0)
        return {};
    return PrintGeometry::PathFeatures{shortRoadLength / roadLength, gapLength / (roadLength + gapLength)};
}

bool hasEnclosedGap(const std::vector<std::vector<Interval>> &columns, int samplesX, int samplesY)
{
    const int stride = samplesX + 2;
    const int height = samplesY + 2;
    std::vector<std::uint8_t> footprint(std::size_t(stride * height));
    for (int y = 0; y < samplesY; ++y)
        for (int x = 0; x < samplesX; ++x)
            footprint[(y + 1) * stride + x + 1] = !columns[y * samplesX + x].empty();
    std::vector<int> outside{0};
    footprint.front() = 2;
    const auto visit = [&](int next) {
        if (footprint[next] == 0) {
            footprint[next] = 2;
            outside.push_back(next);
        }
    };
    for (std::size_t i = 0; i < outside.size(); ++i) {
        const int at = outside[i], x = at % stride, y = at / stride;
        if (x > 0) visit(at - 1);
        if (x + 1 < stride) visit(at + 1);
        if (y > 0) visit(at - stride);
        if (y + 1 < height) visit(at + stride);
    }
    return std::ranges::count(footprint, std::uint8_t{0}) * 100 >= samplesX * samplesY;
}

double dotCross(QVector3D a, QVector3D b, QVector3D c)
{
    return double(a.x()) * (double(b.y()) * c.z() - double(b.z()) * c.y())
         + double(a.y()) * (double(b.z()) * c.x() - double(b.x()) * c.z())
         + double(a.z()) * (double(b.x()) * c.y() - double(b.y()) * c.x());
}

bool blocked(const Cancel &cancel)
{
    return cancel && *cancel;
}

double skinFraction(const PrintGeometry::Body &body, double skinDepth)
{
    if (body.verticalChords.empty())
        return std::min(1.0, skinDepth * body.projectedSkinArea / body.volume);
    double full = 0, skin = 0;
    for (const double chord : body.verticalChords) {
        full += chord;
        skin += std::min(chord, 2 * skinDepth);
    }
    return full > 0 ? skin / full : 0;
}

double motionTime(double length, double segment, double speed)
{
    constexpr double acceleration = 2500; // Apium P400 XY machine limit
    const auto accelerationDistance = speed * speed / acceleration;
    const auto segmentTime = segment <= accelerationDistance
        ? 2 * std::sqrt(segment / acceleration) : segment / speed + speed / acceleration;
    return length * segmentTime / segment;
}

double segmentDuration(double length, double speed, double cornerSpeed, double acceleration, double cruiseRatio)
{
    const double junction = std::min(speed, cornerSpeed);
    const double cruise = std::min(speed, std::sqrt(junction * junction + acceleration * length * (1 - cruiseRatio)));
    const double rampDistance = (cruise * cruise - junction * junction) / acceleration;
    return 2 * (cruise - junction) / acceleration + (length - rampDistance) / cruise;
}

}

std::optional<PrintGeometry> analyzePrintGeometry(const Scene &scene, const InstanceMask *visibility,
    double scale, double solidVolume, const Cancel &cancel)
{
    if (!(scale > 0 && solidVolume > 0) || !std::isfinite(scale * scale * scale * solidVolume))
        return {};
    PrintGeometry geometry;
    std::vector<BodySource> sources;
    Bounds bounds;
    double meshVolume = 0;
    for (std::size_t i = 0; i < scene.instances.size(); ++i) {
        if (blocked(cancel))
            return {};
        if (!visibleInstance(visibility, i))
            continue;
        const auto &instance = scene.instances[i];
        const auto &mesh = scene.meshes[instance.mesh];
        bool invertible = false;
        const auto inverse = instance.transform.inverted(&invertible);
        if (!invertible || !mesh.bounds.valid || mesh.triangles.empty())
            continue;
        const auto origin = instance.transform.map(mesh.bounds.center());
        PrintGeometry::Body body;
        Bounds bodyBounds;
        double signedVolume = 0;
        std::array<double, 2> supportArea{}, supportMoment{};
        for (std::size_t tri = 0; tri + 2 < mesh.triangles.size(); tri += 3) {
            if (tri % 3072 == 0 && blocked(cancel))
                return {};
            std::array<QVector3D, 3> point;
            for (std::size_t corner = 0; corner < point.size(); ++corner) {
                point[corner] = instance.transform.map(mesh.vertices[mesh.triangles[tri + corner]].point());
                bodyBounds.add(point[corner]);
            }
            const auto normal = QVector3D::crossProduct(point[1] - point[0], point[2] - point[0]);
            const double wallArea = std::hypot(double(normal.x()), double(normal.y())) / 2;
            const double skinArea = std::abs(double(normal.z())) / 2;
            body.wallArea += wallArea;
            body.projectedSkinArea += skinArea;
            if (skinArea > supportNormal * std::hypot(wallArea, skinArea)) {
                const int face = normal.z() > 0;
                supportArea[face] += skinArea;
                supportMoment[face] += skinArea * (double(point[0].z()) + point[1].z() + point[2].z()) / 3;
            }
            signedVolume += dotCross(point[0] - origin, point[1] - origin, point[2] - origin) / 6;
        }
        if (!scene.isCad) {
            if (const auto volume = meshSolidVolume(mesh, cancel))
                signedVolume = std::copysign(*volume * std::abs(instance.transform.determinant()), signedVolume);
            if (blocked(cancel))
                return {};
        }
        if (signedVolume == 0 || !std::isfinite(signedVolume))
            continue;
        bounds.add(bodyBounds.low);
        bounds.add(bodyBounds.high);
        const auto size = bodyBounds.high - bodyBounds.low;
        body.shortestWidth = std::min(size.x(), size.y()) * scale;
        body.height = size.z() * scale;
        geometry.longestDimension = std::max(geometry.longestDimension, std::max({size.x(), size.y(), size.z()}) * scale);
        body.volume = std::abs(signedVolume) * scale * scale * scale;
        body.wallArea *= scale * scale;
        body.projectedSkinArea *= scale * scale;
        meshVolume += std::abs(signedVolume);
        sources.push_back({&mesh, inverse, inverse.transposed(), bodyBounds, geometry.bodies.size(),
            supportArea[signedVolume < 0], supportMoment[signedVolume < 0]});
        geometry.bodies.push_back(std::move(body));
    }
    if (!bounds.valid || !(meshVolume > 0) || !std::isfinite(meshVolume))
        return {};
    const double normalization = solidVolume / meshVolume;
    geometry.approximate = std::abs(normalization - 1) > 0.10;
    for (auto &body : geometry.bodies)
        body.volume *= normalization;
    const auto size = bounds.high - bounds.low;
    if (!(size.x() > 0 && size.y() > 0 && size.z() > 0))
        return {};
    geometry.height = size.z() * scale;
    const auto longest = std::max(size.x(), size.y());
    const auto samplesX = std::max(8, int(std::ceil(sampleResolution * size.x() / longest)));
    const auto samplesY = std::max(8, int(std::ceil(sampleResolution * size.y() / longest)));
    const double stepX = double(size.x()) / samplesX, stepY = double(size.y()) / samplesY;
    geometry.supportCellArea = stepX * stepY * scale * scale;
    const double bed = bounds.low.z();
    const float startZ = float(bed - std::max(double(size.z()), 1e-4));
    const double bedTolerance = size.z() * 1e-6;
    const double mergeTolerance = size.z() * 1e-7;
    std::vector<std::vector<Interval>> columns(std::size_t(samplesX * samplesY));
    std::vector<detail::PrintRayHit> hits;
    std::size_t budget = 3'000'000;
    bool exhausted = false;
    int irregularRays = 0;
    const auto fallbackSupport = [&](const BodySource &source) {
        return std::max(0.0, source.supportMoment - bed * source.projectedSupport) * scale * scale * scale;
    };
    for (const auto &source : sources) {
        if (blocked(cancel))
            return {};
        auto &body = geometry.bodies[source.body];
        const auto gridIndex = [](double position, double low, double step, int count) {
            return std::clamp(int((position - low) / step), 0, count - 1);
        };
        const auto firstX = gridIndex(source.bounds.low.x(), bounds.low.x(), stepX, samplesX);
        const auto lastX = gridIndex(source.bounds.high.x(), bounds.low.x(), stepX, samplesX);
        const auto firstY = gridIndex(source.bounds.low.y(), bounds.low.y(), stepY, samplesY);
        const auto lastY = gridIndex(source.bounds.high.y(), bounds.low.y(), stepY, samplesY);
        for (int iy = firstY; iy <= lastY && !exhausted; ++iy) {
            if (blocked(cancel))
                return {};
            for (int ix = firstX; ix <= lastX; ++ix) {
                // Offset the midpoints so samples avoid common tessellation edges.
                const double dx = iy % 2 == 0 ? 0.37 : 0.63;
                const double dy = ix % 2 == 0 ? 0.43 : 0.57;
                const QVector3D start(float(bounds.low.x() + (ix + dx) * stepX),
                                      float(bounds.low.y() + (iy + dy) * stepY), startZ);
                hits.clear();
                if (!budget) {
                    exhausted = true;
                    break;
                }
                --budget;
                if (!detail::printRayHits(*source.mesh, source.inverse, source.normals,
                        start, {0, 0, 1}, hits, budget)) {
                    exhausted = true;
                    break;
                }
                std::ranges::sort(hits, {}, &detail::PrintRayHit::distance);
                auto uniqueEnd = std::ranges::unique(hits, [mergeTolerance](const auto &a, const auto &b) {
                    return std::abs(a.distance - b.distance) <= mergeTolerance;
                }).begin();
                hits.erase(uniqueEnd, hits.end());
                if (hits.size() % 2 != 0) {
                    ++irregularRays;
                    continue;
                }
                auto &column = columns[std::size_t(iy * samplesX + ix)];
                for (std::size_t hit = 0; hit < hits.size(); hit += 2) {
                    const auto &bottom = hits[hit];
                    const auto &top = hits[hit + 1];
                    body.verticalChords.push_back((top.distance - bottom.distance) * scale);
                    column.push_back({startZ + bottom.distance, startZ + top.distance, bottom.verticalNormal});
                }
            }
        }
        if (exhausted)
            break;
        if (body.verticalChords.empty()) {
            geometry.approximate = true;
            geometry.supportFallbackVolume += fallbackSupport(source);
        } else {
            const auto sampledVolume = geometry.supportCellArea
                * std::accumulate(body.verticalChords.begin(), body.verticalChords.end(), 0.0);
            geometry.approximate |= std::abs(sampledVolume - body.volume) > 0.15 * body.volume;
        }
    }
    if (exhausted) {
        geometry.approximate = true;
        for (auto &body : geometry.bodies)
            body.verticalChords.clear();
        geometry.heightFractions.fill(1.0 / geometry.heightFractions.size());
        // The entire ray grid is incomplete. Use the projected underside volume
        // to the bed, including overhangs on bodies that themselves touch the bed.
        geometry.supportFallbackVolume = 0;
        for (const auto &source : sources)
            geometry.supportFallbackVolume += fallbackSupport(source);
        return geometry;
    }
    geometry.approximate |= irregularRays > 8;
    geometry.enclosedFootprintGap = hasEnclosedGap(columns, samplesX, samplesY);
    const double bandHeight = double(size.z()) / geometry.heightFractions.size();
    for (auto &column : columns) {
        std::ranges::sort(column, {}, &Interval::bottom);
        double supportedBy = bed;
        for (const auto &interval : column) {
            const double gap = interval.bottom - supportedBy;
            if (gap > bedTolerance && interval.bottomNormal >= supportNormal)
                geometry.supportGaps.push_back(gap * scale);
            geometry.overlapping |= gap < -bedTolerance && supportedBy > bed;
            supportedBy = std::max(supportedBy, interval.top);
            for (std::size_t band = 0; band < geometry.heightFractions.size(); ++band) {
                const double bottom = bed + band * bandHeight;
                const double overlap = std::min(bottom + bandHeight, interval.top) - std::max(bottom, interval.bottom);
                geometry.heightFractions[band] += std::max(0.0, overlap);
            }
        }
    }
    const auto sampledHeight = std::accumulate(geometry.heightFractions.begin(), geometry.heightFractions.end(), 0.0);
    if (sampledHeight > 0) {
        for (auto &fraction : geometry.heightFractions)
            fraction /= sampledHeight;
    } else {
        geometry.heightFractions.fill(1.0 / geometry.heightFractions.size());
    }
    geometry.approximate |= geometry.overlapping;
    if (!geometry.approximate)
        geometry.paths = measurePaths(columns, samplesX, samplesY, stepX * scale, stepY * scale,
            bed, bandHeight, geometry.heightFractions.size(), cancel);
    if (blocked(cancel))
        return {};
    return geometry;
}

bool validPrintSettings(const PrintSettings &settings)
{
    return std::ranges::find(printNozzles, settings.nozzle) != printNozzles.end()
        && settings.layerHeight >= minLayerHeightRatio * settings.nozzle - 1e-9
        && settings.layerHeight <= maxLayerHeightRatio * settings.nozzle + 1e-9
        && settings.shells >= 0 && settings.infill >= 0 && settings.infill <= 1
        && (settings.shells > 0 || settings.infill > 0)
        && settings.speed >= minPrintSpeed && settings.speed <= maxPrintSpeed
        && settings.material >= 0 && std::size_t(settings.material) < printMaterials.size();
}

QString formatPrintDuration(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0)
        return {};
    constexpr int minutesPerDay = 24 * 60;
    const double minutes = std::floor(seconds / 60);
    const double days = std::floor(minutes / minutesPerDay);
    const auto minutesInDay = int(std::fmod(minutes, minutesPerDay));
    const int hours = minutesInDay / 60;

    QString duration;
    if (days > 0)
        duration += QString::number(days, 'f', 0) + u'd';
    if (days > 0 || hours > 0)
        duration += QString::number(hours) + u'h';
    return duration + QString::number(minutesInDay % 60) + u'm';
}

static std::optional<PrintEstimate> estimatePrintImpl(const PrintGeometry &geometry, const PrintSettings &settings,
    const detail::PrintMotionLimits *limits, detail::PrintMotionTime *centralMotion = nullptr,
    detail::PrintTimeAdjustment *adjustment = nullptr)
{
    if (!validPrintSettings(settings) || geometry.bodies.empty() || !(geometry.height > 0))
        return {};
    const auto &material = printMaterials[std::size_t(settings.material)];
    const double height = settings.layerHeight;
    const double width = 1.12 * settings.nozzle;
    const double bead = beadArea(width, height);
    const double spacing = bead / height;
    const double wallDepth = settings.shells * spacing;
    const double skinDepth = settings.shells * height;
    // Fit a small grid fill allowance for crossings and infill anchors. At both
    // endpoints the requested density remains exact.
    const double gridDensity = settings.infill + 0.20 * settings.infill * (1 - settings.infill);
    double walls = 0, skins = 0, infill = 0, segmentWeight = 0;
    for (const auto &body : geometry.bodies) {
        const auto radialCore = std::max(0.0, 1 - wallDepth * body.wallArea / (2 * body.volume));
        const auto wallCore = wallDepth * 2 >= body.shortestWidth ? 0 : radialCore * radialCore;
        const double core = body.volume * wallCore;
        const double wall = body.volume - core;
        const double skin = core * skinFraction(body, skinDepth);
        const double grid = (core - skin) * gridDensity;
        walls += wall;
        skins += skin;
        infill += grid;
        // 4A/P for the average horizontal footprint.
        const double segment = 4 * body.volume / std::max(body.wallArea, spacing * body.height);
        segmentWeight += std::max(width, segment) * (wall + skin + grid);
    }
    double support = 0;
    if (settings.support) {
        const double supportDensity = spacing / (spacing + 2); // 2 mm Apium profile gap
        support = geometry.supportFallbackVolume * supportDensity;
        for (const double gap : geometry.supportGaps) {
            const double usable = std::max(0.0, gap - height);
            const double interface = std::min(usable, 2 * height);
            support += geometry.supportCellArea * (interface * 0.40 + (usable - interface) * supportDensity);
        }
    }
    const double part = walls + skins + infill;
    const double grams = (part + support) * material.density / 1000;
    if (!(part > 0 && grams > 0) || !std::isfinite(grams))
        return {};
    const double segment = segmentWeight / part;
    if (!std::isfinite(segment))
        return {};
    constexpr std::array calibrationSpeeds{15, 50, 150};
    const auto atSpeed = [&](const std::array<double, 3> &values, int speed) {
        const std::size_t high = speed <= calibrationSpeeds[1] ? 1 : 2;
        const auto low = high - 1;
        const auto fraction = double(speed - calibrationSpeeds[low]) / (calibrationSpeeds[high] - calibrationSpeeds[low]);
        return std::lerp(values[low], values[high], fraction);
    };
    constexpr std::array flowBySpeed{1.8, 5.0, 10.0};
    // Follow the calibrated flow trend at custom speeds. The hotend ceiling still applies.
    const double flowScale = std::max(1.0, bead / beadArea(0.4 * 1.12, 0.2));
    double flow = atSpeed(flowBySpeed, settings.speed) * flowScale;
    if (material.flowLimit > 0)
        flow = std::min(flow, material.flowLimit * 0.93);
    const double nominalSpeed = settings.speed;
    const auto &motionOverhead = geometry.enclosedFootprintGap ? material.enclosedGapMotionOverhead
                                                              : material.motionOverhead;
    const double priorTravel = atSpeed(motionOverhead,
        std::clamp(settings.speed, calibrationSpeeds.front(), calibrationSpeeds.back()));
    const double motionMultiplier = 1.10 + priorTravel;
    const double layers = std::ceil(geometry.height / height - 1e-8);
    const double layerChangeSeconds = 0.35 * layers;
    const auto time = [&](detail::PrintMotionTime *breakdown) {
        const auto extrude = [&](double volume, double factor, double chord) {
            return motionTime(volume / bead, chord, std::min(nominalSpeed * factor, flow / bead));
        };
        double extrusion = 0, travel = 0;
        if (limits) {
            const auto timePerMm = [&](double length, double speed, double corner) {
                return segmentDuration(length, std::min(speed, limits->xySpeed), corner,
                    limits->xyAcceleration, limits->minimumCruiseRatio) / length;
            };
            const auto deposit = [&](double volume, double speedFactor, double length, double shortShare) {
                const double speed = std::min(nominalSpeed * speedFactor, flow / bead);
                const double shortLength = std::max(width, length / 4);
                return volume / bead * (shortShare * timePerMm(shortLength, speed, limits->cornerSpeed)
                    + (1 - shortShare) * timePerMm(length, speed, limits->cornerSpeed));
            };
            const double wallLength = std::max(width, segment / 2);
            const double supportLength = std::max(width, segment / 4);
            extrusion = deposit(walls, 0.85, wallLength, 0.25) + deposit(skins, 0.75, segment, 0.15)
                + deposit(infill, 1.0, segment, 0.15) + deposit(support, 0.85, supportLength, 0.25);

            // Approximate repositioning between runs and across the footprint without generating paths.
            const double rowChanges = (skins + infill) / (bead * segment * 2)
                + support / (bead * supportLength * 2);
            const double rowHop = spacing + 2 * settings.infill * spacing;
            const double travelSpeed = std::min(125.0, limits->xySpeed);
            const double transitions = layers * double(geometry.bodies.size()) * (1.0 + settings.shells);
            const double transitionLength = geometry.enclosedFootprintGap ? segment : wallLength;
            travel = rowChanges * rowHop * timePerMm(rowHop, travelSpeed, 0)
                + transitions * transitionLength * timePerMm(transitionLength, travelSpeed, 0)
                + geometry.height / limits->zSpeed;
        } else {
            extrusion = extrude(walls, 0.85, segment) + extrude(skins, 0.75, segment)
                + extrude(infill, 1.0, segment) + extrude(support, 0.85, segment);
        }
        double cooled = extrusion;
        if (material.coolingLayerTime > 0) {
            const double coolingFloor = material.coolingLayerTime * layers;
            const double slowest = (part + support) / bead / std::min(nominalSpeed, material.minimumPrintSpeed);
            const double bandFloor = coolingFloor / geometry.heightFractions.size();
            for (const double fraction : geometry.heightFractions)
                cooled += std::max(0.0, std::min(bandFloor, slowest * fraction) - extrusion * fraction);
        }
        if (breakdown)
            *breakdown = {cooled, travel};
        return limits ? cooled + travel : cooled * motionMultiplier + layerChangeSeconds;
    };
    const double baseline = time(centralMotion);
    if (!std::isfinite(baseline))
        return {};
    detail::PrintTimeAdjustment inputs{baseline};
    double correction = 1;
    if (!limits && settings.material == 2 && geometry.paths) {
        const double secondsPerLayer = (baseline - layerChangeSeconds) / (motionMultiplier * std::max(1.0, layers));
        const double speedFraction = std::min(nominalSpeed, flow / bead) / printSpeeds.back();
        const auto &paths = *geometry.paths;
        // Short layers amplify starts and corners. The squared speed term follows the braking distance.
        inputs.shortRoadExposure = (0.75 + 0.25 * paths.shortRoadWeight) * speedFraction * speedFraction
            / (1 + secondsPerLayer / 5);
        // Attenuate the existing footprint allowance on fragmented cross-sections to avoid counting travel twice.
        inputs.travelGapExposure = paths.travelGapWeight * priorTravel / motionMultiplier;
        // Rounded coefficients fitted on 12 diversity models by scripts/cost-estimator/fit_hybrid_time.py.
        correction += std::clamp(0.3603 * inputs.shortRoadExposure - 0.5086 * inputs.travelGapExposure,
            -0.25, 0.40);
        // Short PEEK jobs with small, interrupted footprints need extra motion time in the benchmark.
        // Very sparse footprints already get a travel allowance.
        const double compact = std::clamp((60 - geometry.longestDimension) / 35, 0.0, 1.0);
        const double shortJob = std::clamp((2 * 3600 - baseline) / (90 * 60), 0.0, 1.0);
        const double interruptions = std::min(1.0, paths.travelGapWeight / 0.12);
        const double occupied = std::max(0.0, 1 - paths.travelGapWeight / 0.35);
        inputs.baselineSeconds *= 1 + 0.40 * compact * shortJob * interruptions * occupied;
    }
    if (adjustment)
        *adjustment = inputs;
    const double central = inputs.baselineSeconds * correction;
    const bool hasSupport = settings.support && support > 0;
    const double materialError = geometry.approximate ? 0.35 : hasSupport ? 0.25 : 0.17;
    const double supportShare = support / (part + support);
    const double gapShare = geometry.paths ? geometry.paths->travelGapWeight : 0;
    const double timeError = 0.22 + 0.10 * geometry.approximate + 0.20 * supportShare;
    const double detourError = geometry.enclosedFootprintGap && settings.infill > 0 ? 0.08 : 0;
    const double early = central * timeError;
    const double late = central * (timeError + 0.12 * gapShare + detourError);
    // Keep the displayed band useful even for slow profiles on a small part.
    const double partSize = std::clamp((geometry.longestDimension - 25) / 75, 0.0, 1.0);
    const double maxSpan = std::lerp(30 * 60.0, 60 * 60.0, partSize);
    const bool limited = early + late > maxSpan;
    const double spanScale = limited ? maxSpan / (early + late) : 1;
    return PrintEstimate{
        {grams * (1 - materialError), grams, grams * (1 + materialError)},
        {central - early * spanScale, central, central + late * spanScale},
        part, support, geometry.approximate, limited
    };
}

std::optional<PrintEstimate> estimatePrint(const PrintGeometry &geometry, const PrintSettings &settings)
{
    return estimatePrintImpl(geometry, settings, nullptr);
}

std::optional<PrintEstimate> detail::estimatePrintForBenchmark(const PrintGeometry &geometry,
    const PrintSettings &settings, PrintTimeAdjustment &adjustment)
{
    return estimatePrintImpl(geometry, settings, nullptr, nullptr, &adjustment);
}

std::optional<detail::PrintMotionTime> detail::estimatePrintWithMotionModel(const PrintGeometry &geometry,
    const PrintSettings &settings, const PrintMotionLimits &limits)
{
    if (!(std::isfinite(limits.xySpeed) && limits.xySpeed > 0
        && std::isfinite(limits.xyAcceleration) && limits.xyAcceleration > 0
        && std::isfinite(limits.cornerSpeed) && limits.cornerSpeed >= 0
        && limits.minimumCruiseRatio >= 0 && limits.minimumCruiseRatio < 1
        && std::isfinite(limits.zSpeed) && limits.zSpeed > 0))
        return {};
    PrintMotionTime breakdown{};
    if (!estimatePrintImpl(geometry, settings, &limits, &breakdown))
        return {};
    return breakdown;
}

PrintRange printCost(const PrintEstimate &estimate, double pricePerKg, double pricePerHour)
{
    const auto cost = [&](double grams, double seconds) {
        return grams * pricePerKg / 1000 + seconds * pricePerHour / 3600;
    };
    return {cost(estimate.grams.low, estimate.seconds.low), cost(estimate.grams.central, estimate.seconds.central),
            cost(estimate.grams.high, estimate.seconds.high)};
}

}
