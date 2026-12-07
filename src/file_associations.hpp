#pragma once

#include <QString>
#ifdef Q_OS_MACOS
#include <functional>
#endif

namespace apium {

bool fileAssociationRegistered(const QString &extension);
QString fileAssociationGroup(const QString &extension);
#ifdef Q_OS_MACOS
enum class FileAssociationRequest { Submitted, UnsupportedType, PreviousAppUnavailable };

FileAssociationRequest setFileAssociationRegistered(const QString &extension, bool enabled,
                                                    const QString &previous,
                                                    const std::function<void(QString)> &completed);
#else
bool setFileAssociationRegistered(const QString &extension, bool enabled,
                                  const QString &previous, QString *error);
#endif
#ifdef Q_OS_WIN
bool installerFileAssociationsRegistered();
bool isViewerFileAssociation(const QString &handler);
#endif
QString currentFileAssociation(const QString &extension);

}
