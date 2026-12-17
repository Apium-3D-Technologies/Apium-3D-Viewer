#include "file_associations.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>

namespace apium {
namespace {

constexpr auto viewerDesktopFile = "apium-3d-viewer.desktop";

QString snapDesktopFile()
{
    const auto snapName = qEnvironmentVariable("SNAP_NAME");
    if (snapName != QStringLiteral("apium-3d-viewer"))
        return {};
    for (const auto *variable : {"SNAP_APP_DESKTOP_FILE", "BAMF_DESKTOP_FILE_HINT"}) {
        const QFileInfo entry(qEnvironmentVariable(variable));
        if (entry.isAbsolute() && entry.suffix() == QStringLiteral("desktop") && entry.isFile())
            return entry.fileName();
    }
    auto prefix = qEnvironmentVariable("SNAP_INSTANCE_NAME", snapName);
    return prefix.replace(u'_', u'+') + u'_' + QString::fromLatin1(viewerDesktopFile);
}

QString mimeType(const QString &extension)
{
    static const QHash<QString, QString> types{
        {QStringLiteral(".obj"), QStringLiteral("model/obj")},
        {QStringLiteral(".stl"), QStringLiteral("model/stl")},
        {QStringLiteral(".3mf"), QStringLiteral("model/3mf")},
        {QStringLiteral(".step"), QStringLiteral("model/step")},
        {QStringLiteral(".stp"), QStringLiteral("model/step")},
        {QStringLiteral(".fbx"), QStringLiteral("application/x-fbx")},
        {QStringLiteral(".glb"), QStringLiteral("model/gltf-binary")},
        {QStringLiteral(".gltf"), QStringLiteral("model/gltf+json")},
        {QStringLiteral(".igs"), QStringLiteral("model/iges")},
        {QStringLiteral(".iges"), QStringLiteral("model/iges")},
        {QStringLiteral(".brep"), QStringLiteral("model/x-brep")},
        {QStringLiteral(".ply"), QStringLiteral("model/x-ply")},
        {QStringLiteral(".off"), QStringLiteral("model/x-off")},
        {QStringLiteral(".dae"), QStringLiteral("model/vnd.collada+xml")},
        {QStringLiteral(".stpz"), QStringLiteral("model/step+zip")},
        {QStringLiteral(".stepz"), QStringLiteral("model/step+zip")},
        {QStringLiteral(".dxf"), QStringLiteral("image/vnd.dxf")},
        {QStringLiteral(".3ds"), QStringLiteral("application/x-3ds")},
        {QStringLiteral(".sat"), QStringLiteral("model/x-acis")},
        {QStringLiteral(".sab"), QStringLiteral("model/x-acis")},
        {QStringLiteral(".f3d"), QStringLiteral("model/x-fusion-archive")},
    };
    return types.value(extension);
}

QString runMime(const QStringList &arguments, QString *error = nullptr)
{
    const auto executable = QStandardPaths::findExecutable(QStringLiteral("xdg-mime"));
    if (executable.isEmpty()) {
        if (error)
            *error = QStringLiteral("xdg-mime is not installed");
        return {};
    }
    QProcess process;
    process.start(executable, arguments);
    if (!process.waitForFinished(10000) || process.exitStatus() != QProcess::NormalExit
        || process.exitCode() != 0) {
        if (error)
            *error = QString::fromUtf8(process.readAllStandardError()).trimmed();
        if (error && error->isEmpty())
            *error = QStringLiteral("xdg-mime failed");
        return {};
    }
    return QString::fromUtf8(process.readAllStandardOutput()).trimmed();
}

bool ensureDesktopEntry(QString *error)
{
    const auto applications = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QStringLiteral("/applications");
    const auto path = applications + QStringLiteral("/") + QString::fromLatin1(viewerDesktopFile);
    QFile existing(path);
    if (existing.exists()) {
        if (!existing.open(QIODevice::ReadOnly)) {
            if (error)
                *error = existing.errorString();
            return false;
        }
        if (!existing.readAll().contains("X-Apium-Generated=true"))
            return true;
    }
    if (!QDir().mkpath(applications)) {
        if (error)
            *error = QStringLiteral("Could not create the applications directory");
        return false;
    }
    auto executable = qEnvironmentVariable("APPIMAGE");
    if (executable.isEmpty())
        executable = QCoreApplication::applicationFilePath();
    executable.replace(u'\\', QStringLiteral("\\\\"));
    executable.replace(u'"', QStringLiteral("\\\""));
    executable.replace(u'%', QStringLiteral("%%"));
    const auto entry = QStringLiteral("[Desktop Entry]\nType=Application\nName=Apium 3D Viewer\n"
        "Exec=\"%1\" %f\nIcon=apium-3d-viewer\nTerminal=false\n"
        "Categories=Graphics;3DGraphics;Viewer;\n"
        "MimeType=model/obj;model/stl;model/3mf;model/step;application/x-fbx;"
        "model/gltf-binary;model/gltf+json;model/iges;model/x-brep;model/x-ply;"
        "model/x-off;model/vnd.collada+xml;model/x-acis;model/x-fusion-archive;\n"
        "X-Apium-Generated=true\n").arg(executable);
    QSaveFile output(path);
    const auto bytes = entry.toUtf8();
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
        if (error)
            *error = output.errorString();
        return false;
    }
    return true;
}

bool removeOurDefault(const QString &mime, const QString &desktopFile, QString *error)
{
    const auto path = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
        + QStringLiteral("/mimeapps.list");
    QFile input(path);
    if (!input.exists())
        return true;
    if (!input.open(QIODevice::ReadOnly)) {
        if (error)
            *error = input.errorString();
        return false;
    }
    const auto content = QString::fromUtf8(input.readAll());
    auto lines = content.split(u'\n');
    bool defaults = false, changed = false;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        auto &line = lines[i];
        if (line.startsWith(u'[')) {
            defaults = line.trimmed() == QStringLiteral("[Default Applications]");
        } else if (defaults && line.startsWith(mime + u'=')) {
            auto handlers = line.mid(mime.size() + 1).split(u';', Qt::SkipEmptyParts);
            if (handlers.removeAll(desktopFile)) {
                if (handlers.isEmpty()) {
                    lines.removeAt(i--);
                } else {
                    line = mime + u'=' + handlers.join(u';') + u';';
                }
                changed = true;
            }
        }
    }
    if (!changed)
        return true;
    QSaveFile output(path);
    const auto revised = lines.join(u'\n').toUtf8();
    if (!output.open(QIODevice::WriteOnly) || output.write(revised) != revised.size() || !output.commit()) {
        if (error)
            *error = output.errorString();
        return false;
    }
    return true;
}

}

QString currentFileAssociation(const QString &extension)
{
    const auto mime = mimeType(extension);
    return mime.isEmpty() ? QString{} : runMime({QStringLiteral("query"), QStringLiteral("default"), mime});
}

QString fileAssociationGroup(const QString &extension)
{
    return mimeType(extension);
}

bool fileAssociationRegistered(const QString &extension)
{
    const auto snap = snapDesktopFile();
    const auto desktopFile = snap.isEmpty() ? QString::fromLatin1(viewerDesktopFile) : snap;
    return currentFileAssociation(extension) == desktopFile;
}

bool setFileAssociationRegistered(const QString &extension, bool enabled,
                                  const QString &previous, QString *error)
{
    const auto mime = mimeType(extension);
    if (mime.isEmpty()) {
        if (error)
            *error = QStringLiteral("Unsupported file extension");
        return false;
    }
    const auto snap = snapDesktopFile();
    const auto desktopFile = snap.isEmpty() ? QString::fromLatin1(viewerDesktopFile) : snap;
    const auto target = enabled ? desktopFile : previous;
    if (!enabled && (target.isEmpty() || target == desktopFile))
        return removeOurDefault(mime, desktopFile, error) && !fileAssociationRegistered(extension);
    if (enabled && snap.isEmpty() && !ensureDesktopEntry(error))
        return false;
    QString failure;
    runMime({QStringLiteral("default"), target, mime}, &failure);
    if (!failure.isEmpty()) {
        if (error)
            *error = failure;
        return false;
    }
    return currentFileAssociation(extension) == target;
}

}
