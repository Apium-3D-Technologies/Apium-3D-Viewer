#pragma once

#include "model.hpp"

#include <array>

namespace apium {

inline constexpr std::array printNozzles{0.1, 0.2, 0.4, 0.6, 0.8, 1.0};
inline constexpr std::array printSpeeds{15, 50, 150};
inline constexpr int minPrintSpeed = 1;
inline constexpr int maxPrintSpeed = 200;

struct PrintMaterial {
    const char *name;
    double density; // g/cm³
    double euroPerKg;
    double flowLimit; // mm³/s, zero when the profile supplies no limit
    double coolingLayerTime; // seconds
    double minimumPrintSpeed; // mm/s
    std::array<double, 3> motionOverhead{}; // additional motion time per second of extrusion
    std::array<double, 3> enclosedGapMotionOverhead{};
};

// Print limits and most densities come from ApiumSlicer vendor profiles (Apium, Creality and RatRig).
// A zero layer time disables cooling slowdown.
// Prices are rounded EUR/kg estimates based on vendor profiles and manufacturer catalogs.
// Keep the first five indices for the headless benchmarks. The panel sorts by name.
inline constexpr std::array printMaterials{
    PrintMaterial{"PLA", 1.24, 25, 15, 15, 15},
    PrintMaterial{"PETG", 1.27, 25, 15, 40, 15},
    // P400 T0 PEEK (Glass), fitted by speed and footprint in the real-part benchmark.
    PrintMaterial{"PEEK", 1.32, 550, 8, 0, 8, {0, 0.13, 0.18}, {0.02, 0.50, 0.94}},
    PrintMaterial{"PEEK-CFR", 1.40, 620, 8, 0, 8},
    PrintMaterial{"PEEK-GFR", 1.50, 680, 8, 0, 8},
    PrintMaterial{"ABS", 1.04, 25, 40, 3, 30},
    PrintMaterial{"HT-PLA", 1.24, 50, 18, 8, 20},
    PrintMaterial{"PA-CFR", 1.24, 100, 15, 0, 15},
    PrintMaterial{"PA-CFR (Creality)", 1.06, 95, 8, 8, 10},
    PrintMaterial{"PETG-CF", 1.27, 48, 20, 12, 20},
    PrintMaterial{"POM", 1.42, 48, 8, 0, 15},
    PrintMaterial{"PVDF", 1.78, 165, 8, 10, 8},
    PrintMaterial{"ULTEM-9085", 1.34, 260, 15, 0, 8},
    // Print limits from the Apium development preset, density from the Xioneer VXL data sheet.
    PrintMaterial{"VXL", 1.10, 400, 0, 15, 15},
};

struct PrintSettings {
    double nozzle = 0.4;
    double layerHeight = 0.2;
    int shells = 2;
    double infill = 0.20;
    bool support = false;
    int speed = printSpeeds[1]; // mm/s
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
