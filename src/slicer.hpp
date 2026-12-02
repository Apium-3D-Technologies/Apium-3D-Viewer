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

    bool open(const QString &model) const;
};

std::vector<SlicerApplication> installedSlicers();

}
