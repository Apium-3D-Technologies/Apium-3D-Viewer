#pragma once

#include <QIcon>
#include <QStringList>
#include <atomic>
#include <vector>

namespace apium {

struct SlicerApplication {
    QString id, name, executable;
    QStringList arguments;
    QIcon icon;
    QString workingDirectory{};
    QString customPath{};
    bool development = false;
    QString iconName, fallbackIcon;
    void loadIcon();

    static SlicerApplication fromCustomPath(const QString &path);
    bool isAvailable() const;
    bool open(const QString &model) const;
};

// Discovery can run on a worker. Native icons must be resolved on the GUI thread.
std::vector<SlicerApplication> slicerCandidates(const std::atomic_bool *cancel = nullptr);
std::vector<SlicerApplication> installedSlicers();
std::vector<SlicerApplication> installedApiumSlicers();

}
