#pragma once

#include "cost_estimator.hpp"

#include <QJsonObject>
#include <QSharedMemory>
#include <QTemporaryDir>
#include <QStringList>

namespace apium {

struct SlicerApplication;

struct SlicedPrint {
    double filamentMillimeters, grams, seconds;
    std::optional<double> partGrams{};
    bool approximate = false;
};

enum class EstimatePhase { Validate, LoadModel, Arrange, Slice, Simulate, Finalize, Done,
                           Mesh, Perimeters, Infill, Supports, ExportGcode };
using EstimateProgress = std::function<void(EstimatePhase, int)>;

struct SlicerEstimate {
    std::optional<SlicedPrint> print;
    QString errorCode, diagnostic, timings{};
    std::optional<double> loadModelMs{};
};

class PreparedPrintPlate {
public:
    static std::shared_ptr<const PreparedPrintPlate> create(const Scene &scene, const InstanceMask *visibility,
        double scale, const Cancel &cancel, bool preferSharedMemory = false);
    QString path() const;
    std::size_t instanceCount() const { return instances_; }
    bool usesSharedMemory() const { return bool(sharedMemory_); }
    QJsonObject modelRequest() const;
    double preparationMs() const { return preparationMs_; }

private:
    bool prepareSharedMesh(const Scene &scene, const InstanceMask *visibility, double scale, const Cancel &cancel);
    std::unique_ptr<QTemporaryDir> directory_;
    std::unique_ptr<QSharedMemory> sharedMemory_;
    QJsonObject sharedMesh_;
    std::size_t instances_ = 0;
    double preparationMs_ = 0;
};

struct ApiumSlicerCli {
    QString executable, profileBundle;
    QString version{};

    static std::optional<ApiumSlicerCli> fromApplication(const SlicerApplication &application);
    static std::optional<ApiumSlicerCli> latestInstalled();
    QString fingerprint() const;
    bool supportsSharedMesh(const Cancel &cancel) const;
    SlicerEstimate estimate(const PreparedPrintPlate &plate, const PrintSettings &settings,
        const Cancel &cancel, const EstimateProgress &progress = {}, bool background = false) const;

private:
    std::optional<SlicedPrint> sliceLegacy(const PreparedPrintPlate &plate, const PrintSettings &settings,
        const Cancel &cancel, const EstimateProgress &progress, QStringList &timings, bool background) const;
};

}
