#pragma once

#include <QString>

namespace apium {

bool fileAssociationRegistered(const QString &extension);
QString fileAssociationGroup(const QString &extension);
bool setFileAssociationRegistered(const QString &extension, bool enabled,
                                  const QString &previous, QString *error);
#ifdef Q_OS_WIN
bool installerFileAssociationsRegistered();
bool isViewerFileAssociation(const QString &handler);
#endif
QString currentFileAssociation(const QString &extension);

}
