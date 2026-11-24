#include "slicer.hpp"

#include <QDir>
#include <QFile>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>
#include <array>
#include <optional>
#include <utility>

#ifdef Q_OS_MACOS
#include <CoreServices/CoreServices.h>
#endif

namespace apium {
namespace {
using namespace Qt::StringLiterals;

struct Slicer {
    QString id, name;
    QStringList bundles, bundleIds, desktops, executables, installFolders, shortcuts;
    QString fallbackIcon;
    bool development = false;
};

const std::array slicers{
    Slicer{u"apium"_s, u"ApiumSlicer DEV"_s, {u"ApiumSlicerDEV"_s}, {u"com.apiumtec.ApiumSlicer"_s},
           {u"ApiumSlicerDEV"_s, u"ApiumSlicer-DEV"_s, u"ApiumSlicer-dev"_s, u"apium-slicer-dev"_s,
            u"ApiumSlicer-alpha"_s, u"ApiumSlicer-beta"_s},
           {u"apium-slicer-dev"_s, u"apium-slicer"_s}, {u"ApiumSlicer-DEV"_s},
           {u"ApiumSlicer-DEV/ApiumSlicer DEV"_s, u"ApiumSlicer DEV"_s}, u":/icons/slicer-dev.png"_s, true},
    Slicer{u"apium"_s, u"ApiumSlicer"_s, {u"ApiumSlicer"_s}, {u"com.apiumtec.ApiumSlicer"_s},
           {u"ApiumSlicer"_s, u"apium-slicer"_s}, {u"apium-slicer"_s}, {u"ApiumSlicer"_s},
           {u"ApiumSlicer/ApiumSlicer"_s, u"ApiumSlicer"_s}, u":/icons/slicer.png"_s},
    Slicer{u"orca"_s, u"OrcaSlicer"_s, {u"OrcaSlicer"_s},
           {u"com.orcaslicer.OrcaSlicer"_s, u"io.github.softfever.OrcaSlicer"_s},
           {u"OrcaSlicer"_s, u"orca-slicer"_s, u"com.orcaslicer.OrcaSlicer"_s, u"io.github.softfever.OrcaSlicer"_s},
           {u"orca-slicer"_s, u"OrcaSlicer"_s}, {u"OrcaSlicer"_s},
           {u"OrcaSlicer/OrcaSlicer"_s, u"OrcaSlicer"_s}, {}},
    Slicer{u"prusa"_s, u"PrusaSlicer"_s, {u"PrusaSlicer"_s, u"Original Prusa Drivers/PrusaSlicer"_s},
           {u"com.prusa3d.slic3r/"_s, u"com.prusa3d.PrusaSlicer"_s},
           {u"PrusaSlicer"_s, u"prusa-slicer"_s, u"com.prusa3d.PrusaSlicer"_s},
           {u"prusa-slicer"_s, u"PrusaSlicer"_s}, {u"Prusa3D/PrusaSlicer"_s, u"Prusa3D"_s, u"PrusaSlicer"_s},
           {u"Prusa3D/PrusaSlicer"_s, u"PrusaSlicer/PrusaSlicer"_s, u"PrusaSlicer"_s}, {}},
    Slicer{u"bambu"_s, u"Bambu Studio"_s, {u"BambuStudio"_s, u"Bambu Studio"_s},
           {u"com.bbl.slic3r/"_s, u"com.bambulab.BambuStudio"_s},
           {u"BambuStudio"_s, u"bambu-studio"_s, u"com.bambulab.BambuStudio"_s},
           {u"bambu-studio"_s, u"BambuStudio"_s}, {u"Bambu Studio"_s, u"BambuStudio"_s},
           {u"Bambu Studio/Bambu Studio"_s, u"Bambu Studio"_s}, {}},
    Slicer{u"cura"_s, u"UltiMaker Cura"_s, {u"UltiMaker Cura"_s, u"Ultimaker Cura"_s, u"Cura"_s}, {u"com.ultimaker.cura"_s},
           {u"cura"_s, u"ultimaker-cura"_s, u"com.ultimaker.cura"_s},
           {u"UltiMaker-Cura"_s, u"Ultimaker Cura"_s, u"cura"_s}, {u"UltiMaker Cura"_s, u"Ultimaker Cura"_s, u"Cura"_s},
           {u"UltiMaker Cura"_s, u"Ultimaker Cura"_s}, {}},
    Slicer{u"ideamaker"_s, u"ideaMaker"_s, {u"ideaMaker"_s}, {},
           {u"ideaMaker"_s, u"ideamaker"_s},
           {u"ideaMaker"_s, u"ideamaker"_s}, {u"Raise3D/ideaMaker"_s, u"Raise3D"_s, u"ideaMaker"_s},
           {u"ideaMaker/ideaMaker"_s, u"ideaMaker"_s}, {}},
    Slicer{u"simplify3d"_s, u"Simplify3D"_s, {u"Simplify3D"_s, u"Simplify3D/Simplify3D"_s}, {u"com.Simplify3D.S3D-Software"_s},
           {u"Simplify3D"_s, u"simplify3d"_s},
           {u"Simplify3D"_s}, {u"Simplify3D"_s},
           {u"Simplify3D/Simplify3D"_s, u"Simplify3D"_s}, {}},
    Slicer{u"flashprint"_s, u"FlashPrint"_s, {u"FlashPrint 5"_s, u"FlashPrint"_s, u"FlashPrint5"_s}, {},
           {u"FlashPrint"_s, u"flashprint"_s, u"FlashPrint 5"_s, u"FlashPrint5"_s},
           {u"FlashPrint"_s, u"flashprint"_s, u"FlashPrint 5"_s, u"FlashPrint5"_s}, {u"FlashForge/FlashPrint"_s, u"FlashPrint 5"_s, u"FlashPrint"_s},
           {u"FlashPrint 5/FlashPrint 5"_s, u"FlashPrint/FlashPrint"_s, u"FlashPrint 5"_s, u"FlashPrint"_s}, {}},
    Slicer{u"superslicer"_s, u"SuperSlicer"_s, {u"SuperSlicer"_s}, {},
           {u"SuperSlicer"_s, u"superslicer"_s, u"super-slicer"_s, u"org.superslicer.SuperSlicer"_s},
           {u"superslicer"_s, u"SuperSlicer"_s, u"super-slicer"_s}, {u"SuperSlicer"_s},
           {u"SuperSlicer/SuperSlicer"_s, u"SuperSlicer"_s}, {}},
    Slicer{u"slic3r"_s, u"Slic3r"_s, {u"Slic3r"_s}, {},
           {u"slic3r"_s, u"Slic3r"_s, u"org.slic3r.Slic3r"_s},
           {u"slic3r"_s, u"Slic3r"_s}, {u"Slic3r"_s},
           {u"Slic3r/Slic3r"_s, u"Slic3r"_s}, {}},
    Slicer{u"preflight"_s, u"preFlight"_s, {u"preFlight"_s, u"preFlight Slicer"_s}, {u"com.oozebot.preFlight"_s},
           {u"preFlight"_s, u"preflight"_s, u"preflight-slicer"_s},
           {u"preflight"_s, u"preFlight"_s}, {u"preFlight"_s, u"oozebot/preFlight"_s},
           {u"preFlight/preFlight"_s, u"preFlight"_s}, {}},
    Slicer{u"crealityprint"_s, u"Creality Print"_s, {u"CrealityPrint"_s, u"Creality Print"_s}, {u"com.creality.crealityprint"_s},
           {u"CrealityPrint"_s, u"creality-print"_s, u"com.creality.crealityprint"_s},
           {u"CrealityPrint"_s, u"creality-print"_s, u"Creality Print"_s}, {u"CrealityPrint"_s, u"Creality Print"_s},
           {u"Creality Print/Creality Print"_s, u"CrealityPrint/CrealityPrint"_s, u"Creality Print"_s}, {}},
    Slicer{u"crealityslicer"_s, u"Creality Slicer"_s, {u"Creality Slicer"_s, u"Creality_Slicer"_s}, {},
           {u"Creality_Slicer"_s, u"creality-slicer"_s},
           {u"Creality_Slicer"_s, u"creality-slicer"_s, u"Creality Slicer"_s}, {u"Creality Slicer"_s, u"Creality3D"_s},
           {u"Creality Slicer/Creality Slicer"_s, u"Creality Slicer"_s}, {}},
    Slicer{u"intamsuiteneo"_s, u"INTAMSUITE NEO"_s, {u"INTAMSUITE NEO"_s, u"INTAMSUITE_NEO"_s, u"INTAMSUITE-NEO"_s}, {},
           {u"INTAMSUITE_NEO"_s, u"intamsuite-neo"_s},
           {u"INTAMSUITE NEO"_s, u"INTAMSUITE_NEO"_s, u"intamsuite-neo"_s}, {u"INTAMSYS/INTAMSUITE NEO"_s, u"INTAMSUITE NEO"_s},
           {u"INTAMSUITE NEO/INTAMSUITE NEO"_s, u"INTAMSUITE NEO"_s}, {}},
    Slicer{u"orcapff"_s, u"Orca-Flashforge"_s, {u"Orca-Flashforge"_s, u"Orca Flashforge"_s}, {},
           {u"Orca-Flashforge"_s, u"orca-flashforge"_s},
           {u"Orca-Flashforge"_s, u"orca-flashforge"_s}, {u"Orca-Flashforge"_s},
           {u"Orca-Flashforge/Orca-Flashforge"_s, u"Orca-Flashforge"_s}, {}},
    Slicer{u"anycubicnext"_s, u"Anycubic Slicer Next"_s, {u"Anycubic Slicer Next"_s, u"AnycubicSlicerNext"_s}, {},
           {u"AnycubicSlicerNext"_s, u"anycubic-slicer-next"_s},
           {u"AnycubicSlicerNext"_s, u"Anycubic Slicer Next"_s, u"anycubic-slicer-next"_s}, {u"AnycubicSlicerNext"_s, u"Anycubic Slicer Next"_s},
           {u"Anycubic Slicer Next/Anycubic Slicer Next"_s, u"Anycubic Slicer Next"_s}, {}},
    Slicer{u"chitubox"_s, u"CHITUBOX"_s, {u"CHITUBOX Basic"_s, u"CHITUBOX"_s, u"CHITUBOX Pro"_s}, {},
           {u"CHITUBOX_Basic"_s, u"CHITUBOX"_s, u"chitubox"_s},
           {u"CHITUBOX_Basic"_s, u"CHITUBOX"_s, u"chitubox"_s, u"CHITUBOX_Pro"_s}, {u"CHITUBOX Basic"_s, u"CHITUBOX"_s, u"CHITUBOX Pro"_s},
           {u"CHITUBOX Basic/CHITUBOX Basic"_s, u"CHITUBOX Basic"_s, u"CHITUBOX"_s, u"CHITUBOX Pro"_s}, {}},
    Slicer{u"lychee"_s, u"Lychee Slicer"_s, {u"Lychee Slicer 8"_s, u"Lychee Slicer"_s, u"LycheeSlicer"_s}, {},
           {u"lychee-slicer"_s, u"LycheeSlicer"_s, u"Lychee_Slicer"_s},
           {u"LycheeSlicer"_s, u"lychee-slicer"_s, u"Lychee Slicer"_s}, {u"LycheeSlicer"_s, u"Lychee Slicer"_s},
           {u"Lychee Slicer/Lychee Slicer"_s, u"Lychee Slicer"_s}, {}}
};

QIcon nativeIcon(const QString &path)
{
    return QFileIconProvider().icon(QFileInfo(path));
}

#if defined(Q_OS_MACOS)
bool matchesBundle(const QString &path, const Slicer &slicer)
{
    if (path.isEmpty())
        return false;
    const QDir contents(QDir(path).filePath(u"Contents"_s));
    if (!contents.exists(u"Info.plist"_s)
        || QDir(contents.filePath(u"MacOS"_s)).entryList(QDir::Files | QDir::Executable).isEmpty())
        return false;
    if (slicer.id != u"apium"_s)
        return true;
    const bool dev = QFileInfo(path).fileName() == u"ApiumSlicerDEV.app"_s
        || contents.exists(u"Resources/ApiumSlicer_dev.icns"_s);
    return dev == slicer.development;
}

QString findBundle(const Slicer &slicer)
{
    for (const auto &name : slicer.bundles) {
        for (const auto &dir : QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation)) {
            const auto path = QDir(dir).filePath(name + u".app"_s);
            if (matchesBundle(path, slicer))
                return path;
        }
    }
    // Launch Services also locates registered bundles installed outside Applications.
    for (const auto &id : slicer.bundleIds) {
        const auto identifier = id.toCFString();
        const auto urls = LSCopyApplicationURLsForBundleIdentifier(identifier, nullptr);
        CFRelease(identifier);
        if (!urls)
            continue;
        QString path;
        for (CFIndex i = 0; i < CFArrayGetCount(urls); ++i) {
            const auto url = static_cast<CFURLRef>(CFArrayGetValueAtIndex(urls, i));
            const auto candidate = QUrl::fromCFURL(url).toLocalFile();
            if (matchesBundle(candidate, slicer)) {
                path = candidate;
                break;
            }
        }
        CFRelease(urls);
        if (!path.isEmpty())
            return path;
    }
    return {};
}

#elif defined(Q_OS_WIN)
QString findWindowsExecutable(const Slicer &slicer)
{
    for (const auto &menu : QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation)) {
        for (const auto &shortcut : slicer.shortcuts) {
            const auto executable = QFileInfo(QDir(menu).filePath(shortcut + u".lnk"_s)).symLinkTarget();
            if (QFileInfo(executable).isExecutable())
                return executable;
        }
    }
    const auto local = qEnvironmentVariable("LOCALAPPDATA");
    for (const auto &dir : {qEnvironmentVariable("ProgramFiles"), qEnvironmentVariable("ProgramFiles(x86)"),
                           local.isEmpty() ? QString{} : QDir(local).filePath(u"Programs"_s)}) {
        if (dir.isEmpty())
            continue;
        for (const auto &folder : slicer.installFolders) {
            const QDir install(QDir(dir).filePath(folder));
            for (const auto &name : slicer.executables) {
                for (const auto &prefix : {QString{}, u"bin/"_s}) {
                    const auto executable = install.filePath(prefix + name + u".exe"_s);
                    if (QFileInfo(executable).isExecutable())
                        return executable;
                }
            }
        }
    }
    for (const auto &name : slicer.executables) {
        if (slicer.development && name == u"apium-slicer"_s)
            continue;
        const auto executable = QStandardPaths::findExecutable(name + u".exe"_s);
        if (!executable.isEmpty())
            return executable;
    }
    return {};
}

#elif defined(Q_OS_LINUX)
QStringList desktopCommand(const QString &path)
{
    QFile desktop(path);
    if (!desktop.open(QIODevice::ReadOnly))
        return {};
    bool mainEntry = false;
    while (!desktop.atEnd()) {
        const auto line = desktop.readLine().trimmed();
        if (line.startsWith('['))
            mainEntry = line == "[Desktop Entry]";
        if (mainEntry && line.startsWith("Exec="))
            return QProcess::splitCommand(QString::fromUtf8(line.mid(5)));
    }
    return {};
}

QIcon linuxIcon(const QString &name)
{
    if (name.isEmpty())
        return {};
    if (QFileInfo(name).isAbsolute())
        return QIcon(name);
    auto icon = QIcon::fromTheme(name);
    if (!icon.isNull())
        return icon;
    for (const auto &folder : {u"icons/hicolor/128x128/apps/"_s, u"icons/hicolor/256x256/apps/"_s,
                               u"icons/hicolor/scalable/apps/"_s, u"pixmaps/"_s}) {
        for (const auto &extension : {u".png"_s, u".svg"_s}) {
            const auto path = QStandardPaths::locate(QStandardPaths::GenericDataLocation, folder + name + extension);
            if (!path.isEmpty())
                return QIcon(path);
        }
    }
    return {};
}

std::optional<SlicerApplication> findLinuxApplication(const Slicer &slicer)
{
    for (const auto &name : slicer.desktops) {
        const auto path = QStandardPaths::locate(QStandardPaths::ApplicationsLocation, name + u".desktop"_s);
        if (path.isEmpty())
            continue;
        QSettings entry(path, QSettings::IniFormat);
        entry.beginGroup(u"Desktop Entry"_s);
        if (entry.value(u"Hidden"_s).toBool())
            continue;
        auto args = desktopCommand(path);
        if (args.isEmpty())
            continue;
        const auto executable = QStandardPaths::findExecutable(args.takeFirst());
        if (executable.isEmpty())
            continue;
        auto icon = linuxIcon(entry.value(u"Icon"_s).toString());
        return SlicerApplication{slicer.id, slicer.name, executable, args, icon};
    }
    for (const auto &name : slicer.executables) {
        if (slicer.development && name == u"apium-slicer"_s)
            continue;
        const auto executable = QStandardPaths::findExecutable(name);
        if (executable.isEmpty())
            continue;
        auto icon = linuxIcon(slicer.name);
        if (icon.isNull())
            icon = linuxIcon(name);
        return SlicerApplication{slicer.id, slicer.name, executable, {}, icon};
    }
    return std::nullopt;
}
#endif
}

std::vector<SlicerApplication> installedSlicers()
{
    std::vector<SlicerApplication> result;
    for (const auto &slicer : slicers) {
        if (!result.empty() && result.back().id == slicer.id)
            continue;  // The Apium development build precedes the release.
        std::optional<SlicerApplication> app;
#if defined(Q_OS_MACOS)
        const auto bundle = findBundle(slicer);
        if (!bundle.isEmpty())
            app = SlicerApplication{slicer.id, slicer.name, u"/usr/bin/open"_s, {u"-a"_s, bundle}, nativeIcon(bundle)};
#elif defined(Q_OS_WIN)
        const auto executable = findWindowsExecutable(slicer);
        if (!executable.isEmpty())
            app = SlicerApplication{slicer.id, slicer.name, executable, {}, nativeIcon(executable)};
#elif defined(Q_OS_LINUX)
        app = findLinuxApplication(slicer);
#endif
        if (!app)
            continue;
        if (app->icon.isNull())
            app->icon = slicer.fallbackIcon.isEmpty() ? nativeIcon(app->executable) : QIcon(slicer.fallbackIcon);
        result.push_back(std::move(*app));
    }
    return result;
}

bool SlicerApplication::open(const QString &model) const
{
    auto args = arguments;
    bool placed = false;
    for (auto &argument : args) {
        if (argument == u"%f"_s || argument == u"%F"_s) {
            argument = model;
            placed = true;
        } else if (argument == u"%u"_s || argument == u"%U"_s) {
            argument = QUrl::fromLocalFile(model).toString();
            placed = true;
        }
    }
    if (!placed)
        args.push_back(model);
    return QFileInfo(model).isFile() && QProcess::startDetached(executable, args);
}
}
