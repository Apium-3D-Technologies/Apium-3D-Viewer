#pragma once

#include <QIcon>
#include <QStringList>
#include <vector>

namespace apium {

struct SlicerApplication {
    QString id, name, executable;
    QStringList arguments;
    QIcon icon;
    QString workingDirectory{};
    QString customPath{};
    bool development = false;

    static SlicerApplication fromCustomPath(const QString &path);
    bool isAvailable() const;
    bool open(const QString &model) const;
};

std::vector<SlicerApplication> installedSlicers();
std::vector<SlicerApplication> installedApiumSlicers();

}
