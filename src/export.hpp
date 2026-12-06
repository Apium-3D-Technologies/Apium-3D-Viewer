#pragma once

#include "model.hpp"
#include <QStringList>
#include <iosfwd>

namespace apium {

enum class ExportFormat { Stl, ThreeMf, Obj, Glb, Gltf, Fbx, Step };
enum class ExportResult { Success, Unsupported, Failed };

struct ExportTarget {
    ExportFormat format;
    QString name;
    QStringList extensions;

    QString filter() const;
};

std::vector<ExportTarget> exportTargets(const Scene &scene, const InstanceMask *visibility);
ExportResult exportModel(const Scene &scene, const InstanceMask *visibility, ExportFormat format,
                         const QString &path, double unitlessToMillimeters = 1);
std::size_t exportPrintPlate(const Scene &scene, const InstanceMask *visibility, const QString &path,
                            double millimetersPerCoordinate, const Cancel &cancel);

bool writeCadStep(const Scene &scene, std::ostream &stream);

}
