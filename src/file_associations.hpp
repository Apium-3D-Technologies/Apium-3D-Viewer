#pragma once

#include <QString>

namespace apium {

bool fileAssociationRegistered(const QString &extension);
QString fileAssociationGroup(const QString &extension);
bool setFileAssociationRegistered(const QString &extension, bool enabled,
                                  const QString &previous, QString *error);
QString currentFileAssociation(const QString &extension);

}
