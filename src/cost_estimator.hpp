#pragma once

#include "model.hpp"

#include <array>

namespace apium {

inline constexpr std::array printNozzles{0.1, 0.2, 0.4, 0.6, 0.8, 1.0};
inline constexpr std::array printSpeeds{15, 50, 150};

struct PrintMaterial {
    const char *name;
    double density; // g/cm³
    double flowLimit; // mm³/s, zero when the profile supplies no limit
    double coolingLayerTime; // seconds
    double minimumPrintSpeed; // mm/s
    std::array<double, 3> motionOverhead{}; // additional motion time per second of extrusion
    std::array<double, 3> enclosedGapMotionOverhead{};
};

// ApiumSlicer 1.0.0-rc5, Apium (Glass) presets. A zero layer time disables cooling slowdown.
inline constexpr std::array printMaterials{
    PrintMaterial{"PLA", 1.24, 15, 15, 15},
    PrintMaterial{"PETG", 1.27, 15, 40, 15},
    // P400 T0 PEEK (Glass), fitted by speed and footprint in the real-part benchmark.
    PrintMaterial{"PEEK", 1.32, 8, 0, 8, {0, 0.13, 0.18}, {0.02, 0.50, 0.94}},
    PrintMaterial{"PEEK-CFR", 1.40, 8, 0, 8},
    PrintMaterial{"PEEK-GFR", 1.50, 8, 0, 8},
};

struct PrintSettings {
    double nozzle = 0.4;
    double layerHeight = 0.2;
    int shells = 2;
    double infill = 0.20;
    bool support = false;
    int speed = 1;
    int material = 0;
    bool operator==(const PrintSettings &) const = default;
};

struct PrintGeometry {
    struct PathFeatures {
        double shortRoadWeight = 0;
        double travelGapWeight = 0;
    };
    struct Body {
        double volume = 0;
        double wallArea = 0;
        double projectedSkinArea = 0;
        double shortestWidth = 0;
        double height = 0;
        std::vector<double> verticalChords;
    };
    std::vector<Body> bodies;
    std::vector<double> supportGaps;
    std::array<double, 16> heightFractions{};
    std::optional<PathFeatures> paths;
    double supportCellArea = 0;
    double supportFallbackVolume = 0;
    double height = 0;
    double longestDimension = 0; // largest dimension of an individual visible body, in mm
    bool approximate = false;
    bool overlapping = false;
    bool enclosedFootprintGap = false;
};

struct PrintRange {
    double low, central, high;
};

struct PrintEstimate {
    PrintRange grams, seconds;
    double partVolume, supportVolume; // mm³ of deposited plastic
    bool approximate, timeRangeLimited;
};

std::optional<PrintGeometry> analyzePrintGeometry(const Scene &scene, const InstanceMask *visibility,
    double millimetersPerCoordinate, double solidVolumeInSceneUnits, const Cancel &cancel = {});
bool validPrintSettings(const PrintSettings &settings);
std::optional<PrintEstimate> estimatePrint(const PrintGeometry &geometry, const PrintSettings &settings);
PrintRange printCost(const PrintEstimate &estimate, double pricePerKg, double pricePerHour);

namespace detail {
struct PrintTimeAdjustment {
    double baselineSeconds = 0;
    double shortRoadExposure = 0;
    double travelGapExposure = 0;
};
std::optional<PrintEstimate> estimatePrintForBenchmark(const PrintGeometry &geometry,
    const PrintSettings &settings, PrintTimeAdjustment &adjustment);

struct PrintMotionLimits {
    double xySpeed, xyAcceleration, cornerSpeed, minimumCruiseRatio, zSpeed;
};
struct PrintMotionTime {
    double depositionSeconds, travelSeconds;
};
// Experimental movement estimate used by the headless benchmark.
std::optional<PrintMotionTime> estimatePrintWithMotionModel(const PrintGeometry &geometry,
    const PrintSettings &settings, const PrintMotionLimits &limits);

struct PrintRayHit {
    double distance, verticalNormal;
};
bool printRayHits(const Mesh &mesh, const QMatrix4x4 &inverse, const QMatrix4x4 &normalTransform,
    QVector3D start, QVector3D ray, std::vector<PrintRayHit> &hits, std::size_t &budget);
}

}
