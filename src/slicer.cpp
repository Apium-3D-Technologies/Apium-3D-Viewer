#include "slicer.hpp"

#include <QDir>
#include <QFile>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>
#include <QVersionNumber>
#include <array>
#include <optional>
#include <utility>

#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
#include <QDirListing>
#include <QRegularExpression>
#endif
#if defined(Q_OS_MACOS)
#include <CoreServices/CoreServices.h>
#elif defined(Q_OS_LINUX)
#include <QSet>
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
           {u"orca-slicer"_s, u"OrcaSlicer"_s}, {u"OrcaSlicer"_s, u"OrcaSlicer *"_s, u"OrcaSlicer-*"_s},
           {u"OrcaSlicer/OrcaSlicer"_s, u"OrcaSlicer"_s}, {}},
    Slicer{u"prusa"_s, u"PrusaSlicer"_s, {u"PrusaSlicer"_s, u"Original Prusa Drivers/PrusaSlicer"_s},
           {u"com.prusa3d.slic3r"_s, u"com.prusa3d.slic3r/"_s, u"com.prusa3d.PrusaSlicer"_s},
           {u"PrusaSlicer"_s, u"prusa-slicer"_s, u"com.prusa3d.PrusaSlicer"_s},
           {u"prusa-slicer"_s, u"PrusaSlicer"_s},
           {u"Prusa3D/PrusaSlicer"_s, u"Prusa3D"_s, u"PrusaSlicer"_s, u"PrusaSlicer-*"_s},
           {u"Prusa3D/PrusaSlicer"_s, u"PrusaSlicer/PrusaSlicer"_s, u"PrusaSlicer"_s}, {}},
    Slicer{u"bambu"_s, u"Bambu Studio"_s, {u"BambuStudio"_s, u"Bambu Studio"_s},
           {u"com.bbl.slic3r/"_s, u"com.bambulab.BambuStudio"_s},
           {u"BambuStudio"_s, u"bambu-studio"_s, u"com.bambulab.BambuStudio"_s},
           {u"bambu-studio"_s, u"BambuStudio"_s}, {u"Bambu Studio"_s, u"BambuStudio"_s, u"Bambu Studio *"_s},
           {u"Bambu Studio/Bambu Studio"_s, u"Bambu Studio"_s}, {}},
    Slicer{u"cura"_s, u"UltiMaker Cura"_s, {u"UltiMaker Cura"_s, u"Ultimaker Cura"_s, u"Cura"_s}, {u"com.ultimaker.cura"_s},
           {u"cura"_s, u"ultimaker-cura"_s, u"com.ultimaker.cura"_s},
           {u"UltiMaker-Cura"_s, u"Ultimaker Cura"_s, u"cura"_s},
           {u"UltiMaker Cura"_s, u"Cura"_s, u"UltiMaker Cura *"_s, u"Cura *"_s},
           {u"UltiMaker Cura"_s, u"Cura"_s}, {}},
    Slicer{u"ideamaker"_s, u"ideaMaker"_s, {u"ideaMaker"_s}, {u"com.raise3d.ideaMaker"_s},
           {u"ideaMaker"_s, u"ideamaker"_s, u"com.raise3d.ideaMaker"_s},
           {u"ideaMaker"_s, u"ideamaker"_s}, {u"Raise3D/ideaMaker"_s, u"Raise3D/ideaMaker-App"_s, u"Raise3D"_s, u"ideaMaker"_s},
           {u"Raise3D/ideaMaker"_s, u"ideaMaker/ideaMaker"_s, u"ideaMaker"_s, u"Raise3D ideaMaker"_s}, {}},
    Slicer{u"simplify3d"_s, u"Simplify3D"_s, {u"Simplify3D"_s, u"Simplify3D/Simplify3D"_s}, {u"com.Simplify3D.S3D-Software"_s},
           {u"Simplify3D"_s, u"simplify3d"_s},
           {u"Simplify3D"_s}, {u"Simplify3D"_s, u"Simplify3D-*"_s, u"Simplify3D *"_s},
           {u"Simplify3D Software/Simplify3D Software"_s, u"Simplify3D/Simplify3D"_s, u"Simplify3D"_s}, {}},
    Slicer{u"flashprint"_s, u"FlashPrint"_s, {u"FlashPrint 5"_s, u"FlashPrint"_s, u"FlashPrint5"_s}, {u"FlashForge.FlashPrint5"_s},
           {u"FlashPrint"_s, u"flashprint"_s, u"FlashPrint 5"_s, u"FlashPrint5"_s, u"FlashForge 3D Printer Control Software"_s},
           {u"FlashPrint"_s, u"flashprint"_s, u"FlashPrint 5"_s, u"FlashPrint5"_s},
           {u"FlashForge/FlashPrint"_s, u"FlashForge/FlashPrint 5"_s, u"FlashPrint 5"_s, u"FlashPrint"_s, u"FlashPrint *"_s},
           {u"FlashPrint 5/FlashPrint 5"_s, u"FlashPrint/FlashPrint"_s, u"FlashPrint 5"_s, u"FlashPrint"_s}, {}},
    Slicer{u"superslicer"_s, u"SuperSlicer"_s, {u"SuperSlicer"_s}, {u"org.SuperSlicer/"_s},
           {u"SuperSlicer"_s, u"superslicer"_s, u"super-slicer"_s, u"org.superslicer.SuperSlicer"_s},
           {u"superslicer"_s, u"SuperSlicer"_s, u"super-slicer"_s}, {u"SuperSlicer"_s, u"SuperSlicer_*"_s},
           {u"SuperSlicer/SuperSlicer"_s, u"SuperSlicer"_s}, {}},
    Slicer{u"slic3r"_s, u"Slic3r"_s, {u"Slic3r"_s}, {},
           {u"slic3r"_s, u"Slic3r"_s, u"org.slic3r.Slic3r"_s},
           {u"slic3r"_s, u"Slic3r"_s}, {u"Slic3r"_s},
           {u"Slic3r/Slic3r"_s, u"Slic3r"_s}, {}},
    Slicer{u"slicr3d"_s, u"SliCR-3D"_s, {u"SliCR-3D"_s}, {u"org.SliCR-3D/"_s},
           {u"SliCR-3D"_s, u"slicr-3d"_s}, {u"SliCR-3D"_s, u"slicr-3d"_s}, {u"SliCR-3D"_s},
           {u"SliCR-3D/SliCR-3D"_s, u"SliCR-3D"_s}, {}},
    Slicer{u"preflight"_s, u"preFlight"_s, {u"preFlight"_s, u"preFlight Slicer"_s}, {u"com.oozebot.preFlight"_s},
           {u"preFlight"_s, u"preflight"_s, u"preflight-slicer"_s},
           {u"preflight"_s, u"preFlight"_s}, {u"preFlight"_s, u"oozebot/preFlight"_s, u"preFlight-*"_s},
           {u"preFlight/preFlight"_s, u"preFlight"_s}, {}},
    Slicer{u"crealityprint"_s, u"Creality Print"_s, {u"CrealityPrint"_s, u"Creality Print"_s}, {u"com.creality.crealityprint"_s},
           {u"CrealityPrint"_s, u"creality-print"_s, u"com.creality.crealityprint"_s},
           {u"CrealityPrint"_s, u"creality-print"_s, u"Creality Print"_s},
           {u"CrealityPrint"_s, u"Creality Print"_s, u"Creality/Creality Print *"_s},
           {u"Creality Print/CrealityPrint"_s, u"Creality Print/Creality Print"_s,
            u"CrealityPrint/CrealityPrint"_s, u"Creality Print"_s}, {}},
    Slicer{u"crealityslicer"_s, u"Creality Slicer"_s, {u"Creality Slicer"_s, u"Creality_Slicer"_s}, {},
           {u"Creality_Slicer"_s, u"creality-slicer"_s},
           {u"Creality_Slicer"_s, u"creality-slicer"_s, u"Creality Slicer"_s}, {u"Creality Slicer"_s, u"Creality3D"_s},
           {u"Creality Slicer/Creality Slicer"_s, u"Creality Slicer"_s}, {}},
    Slicer{u"intamsuiteneo"_s, u"INTAMSUITE NEO"_s, {u"INTAMSUITE NEO"_s, u"INTAMSUITE_NEO"_s, u"INTAMSUITE-NEO"_s}, {},
           {u"INTAMSUITE_NEO"_s, u"intamsuite-neo"_s},
           {u"INTAMSUITE NEO"_s, u"INTAMSUITE_NEO"_s, u"intamsuite-neo"_s}, {u"INTAMSYS/INTAMSUITE NEO"_s, u"INTAMSUITE NEO"_s},
           {u"INTAMSUITE NEO/INTAMSUITE NEO"_s, u"INTAMSUITE NEO"_s, u"INTAMSUITE_NEO"_s, u"INTAMSUITE-NEO"_s}, {}},
    Slicer{u"intamsuite"_s, u"INTAMSUITE"_s, {u"INTAMSUITE"_s}, {}, {u"intamsuite"_s}, {u"INTAMSUITE"_s},
           {u"INTAMSYS/INTAMSUITE"_s, u"INTAMSUITE"_s, u"INTAMSUITE *"_s},
           {u"INTAMSUITE/INTAMSUITE"_s, u"INTAMSUITE"_s}, {}},
    Slicer{u"orcapff"_s, u"Orca-Flashforge"_s, {u"Orca-Flashforge"_s, u"Orca Flashforge"_s}, {},
           {u"Orca-Flashforge"_s, u"orca-flashforge"_s},
           {u"Orca-Flashforge"_s, u"orca-flashforge"_s}, {u"Orca-Flashforge"_s},
           {u"Orca-Flashforge/Orca-Flashforge"_s, u"Orca-Flashforge"_s}, {}},
    Slicer{u"anycubicnext"_s, u"Anycubic Slicer Next"_s, {u"Anycubic Slicer Next"_s, u"AnycubicSlicerNext"_s},
           {u"com.softfever3d.orca-slicer"_s},
           {u"AnycubicSlicerNext"_s, u"anycubic-slicer-next"_s, u"AnycubicSlicer"_s, u"com.anycubic.AnycubicSlicer"_s,
            u"io.github.minetech13.AnycubicSlicer"_s, u"io.github.roccorakete.AnycubicSlicerNext"_s},
           {u"AnycubicSlicerNext"_s, u"Anycubic Slicer Next"_s, u"anycubic-slicer-next"_s}, {u"AnycubicSlicerNext"_s, u"Anycubic Slicer Next"_s},
           {u"Anycubic Slicer Next/Anycubic Slicer Next"_s, u"Anycubic Slicer Next"_s, u"AnycubicSlicerNext"_s}, {}},
    Slicer{u"anycubic"_s, u"Anycubic Slicer"_s, {u"AnycubicSlicer"_s, u"Anycubic Slicer"_s}, {},
           {}, {u"AnycubicSlicer"_s, u"Anycubic Slicer"_s, u"anycubic-slicer"_s},
           {u"AnycubicSlicer"_s, u"Anycubic Slicer"_s}, {u"AnycubicSlicer/AnycubicSlicer"_s, u"AnycubicSlicer"_s}, {}},
    Slicer{u"qidistudio"_s, u"QIDI Studio"_s, {u"QIDIStudio"_s, u"QIDI Studio"_s},
           {u"com.qiditech.qidi-studio"_s, u"com.qdt.slic3r/"_s},
           {u"QIDIStudio"_s, u"qidi-studio"_s, u"com.qiditech.qidi-studio"_s}, {u"qidi-studio"_s, u"QIDIStudio"_s},
           {u"QIDIStudio"_s, u"QIDI Studio"_s}, {u"QIDIStudio/QIDIStudio"_s, u"QIDIStudio"_s}, {}},
    Slicer{u"qidislicer"_s, u"QIDI Slicer"_s, {u"QIDISlicer"_s, u"QIDI Slicer"_s}, {u"com.qidi3d.slic3r/"_s},
           {u"QIDISlicer"_s, u"qidi-slicer"_s}, {u"qidi-slicer"_s, u"QIDISlicer"_s},
           {u"QIDISlicer"_s, u"QIDI Slicer"_s}, {u"QIDISlicer/QIDISlicer"_s, u"QIDISlicer"_s}, {}},
    Slicer{u"elegoo"_s, u"ElegooSlicer"_s, {u"ElegooSlicer"_s, u"Elegoo Slicer"_s},
           {u"com.elegoo3d.elegoo-slicer"_s, u"com.elegoo3d.elegoo-slicer/"_s},
           {u"ElegooSlicer"_s, u"elegoo-slicer"_s, u"com.elegoo3d.elegoo-slicer"_s}, {u"elegoo-slicer"_s, u"ElegooSlicer"_s},
           {u"ElegooSlicer"_s, u"Elegoo Slicer"_s}, {u"ElegooSlicer/ElegooSlicer"_s, u"ElegooSlicer"_s, u"Elegoo Slicer"_s}, {}},
    Slicer{u"snapmakerorca"_s, u"Snapmaker Orca"_s, {u"Snapmaker Orca"_s, u"Snapmaker_Orca"_s}, {u"com.snapmaker.snapmaker-orca"_s},
           {u"Snapmaker_Orca"_s, u"snapmaker-orca"_s, u"com.snapmaker.snapmaker-orca"_s}, {u"snapmaker-orca"_s, u"Snapmaker_Orca"_s},
           {u"Snapmaker Orca"_s, u"Snapmaker_Orca"_s}, {u"Snapmaker Orca/Snapmaker Orca"_s, u"Snapmaker Orca"_s}, {}},
    Slicer{u"chitubox"_s, u"CHITUBOX"_s,
           {u"CHITUBOX Basic"_s, u"CHITUBOX"_s, u"CHITUBOX Pro"_s, u"CHITUBOX_Basic"_s, u"CHITUBOX_Pro"_s}, {},
           {u"CHITUBOX_Basic"_s, u"CHITUBOX_Pro"_s, u"CHITUBOX"_s, u"chitubox"_s},
           {u"CHITUBOX_Basic"_s, u"CHITUBOX Basic"_s, u"CHITUBOX"_s, u"chitubox"_s, u"CHITUBOX_Pro"_s, u"CHITUBOX Pro"_s},
           {u"CHITUBOX Basic"_s, u"CHITUBOX"_s, u"CHITUBOX Pro"_s, u"CHITUBOX Basic V*"_s, u"CHITUBOX V*"_s, u"CHITUBOX Pro V*"_s},
           {u"CHITUBOX Basic/CHITUBOX Basic"_s, u"CHITUBOX Basic"_s, u"CHITUBOX"_s, u"CHITUBOX Pro"_s}, {}},
    Slicer{u"lychee"_s, u"Lychee Slicer"_s, {u"Lychee Slicer 8"_s, u"Lychee Slicer"_s, u"LycheeSlicer"_s}, {},
           {u"LycheeSlicer8"_s, u"lychee-slicer-8"_s, u"lychee-slicer"_s, u"LycheeSlicer"_s, u"Lychee_Slicer"_s},
           {u"LycheeSlicer"_s, u"lychee-slicer"_s, u"Lychee Slicer"_s}, {u"LycheeSlicer"_s, u"Lychee Slicer"_s, u"Lychee Slicer *"_s},
           {u"Lychee Slicer/Lychee Slicer"_s, u"Lychee Slicer"_s}, {}},
    Slicer{u"photonworkshop"_s, u"Anycubic Photon Workshop"_s,
           {u"Anycubic Photon Workshop"_s, u"AnycubicPhotonWorkshop"_s, u"Photon Workshop"_s, u"PhotonWorkshop"_s, u"Photon_Workshop"_s}, {}, {},
           {u"Anycubic Photon Workshop"_s, u"Photon Workshop"_s, u"PhotonWorkshop"_s, u"Photon_Workshop"_s},
           {u"Anycubic Photon Workshop"_s, u"Photon Workshop"_s, u"PhotonWorkshop"_s, u"Photon_Workshop"_s, u"Photon_Workshop_V*"_s},
           {u"Anycubic Photon Workshop/Anycubic Photon Workshop"_s, u"Photon Workshop"_s, u"Photon_Workshop"_s}, {}},
    Slicer{u"satellite"_s, u"ELEGOO SatelLite"_s, {u"ELEGOO SatelLite"_s, u"SatelLite"_s}, {}, {}, {u"ELEGOO SatelLite"_s},
           {u"ELEGOO SatelLite"_s}, {u"ELEGOO SatelLite/ELEGOO SatelLite"_s, u"ELEGOO SatelLite"_s}, {}},
    Slicer{u"preform"_s, u"Formlabs PreForm"_s, {u"PreForm"_s, u"Formlabs/PreForm"_s}, {}, {}, {u"PreForm"_s},
           {u"Formlabs/PreForm"_s, u"PreForm"_s, u"Formlabs/PreForm *"_s}, {u"Formlabs/PreForm"_s, u"PreForm"_s}, {}},
    Slicer{u"zsuite"_s, u"Z-SUITE"_s, {u"Z-SUITE"_s, u"ZSuite"_s, u"Zortrax/Z-SUITE"_s}, {}, {}, {u"Z-SUITE"_s, u"ZSuite"_s},
           {u"Zortrax/Z-SUITE"_s, u"Zortrax/ZSuite"_s, u"Z-SUITE"_s, u"ZSuite"_s}, {u"Z-SUITE/Z-SUITE"_s, u"Z-SUITE"_s, u"ZSuite"_s}, {}}
};

QIcon nativeIcon(const QString &path)
{
    return QFileIconProvider().icon(QFileInfo(path));
}

std::optional<QStringView> productSuffix(QStringView name, QStringView product)
{
    if (!name.startsWith(product, Qt::CaseInsensitive))
        return std::nullopt;
    const auto suffix = name.sliced(product.size());
    if (suffix.isEmpty() || suffix.front().isSpace() || suffix.front() == u'-' || suffix.front() == u'_')
        return suffix;
    return std::nullopt;
}

QVersionNumber versionNumber(QStringView suffix)
{
    if (suffix.startsWith(u'v') || suffix.startsWith(u'V'))
        suffix = suffix.sliced(1);
    return QVersionNumber::fromString(suffix);
}

std::optional<QVersionNumber> productVersion(QStringView displayName, const QStringList &names)
{
    for (const auto &name : names) {
        const auto suffix = productSuffix(displayName, name);
        if (!suffix)
            continue;
        if (suffix->isEmpty())
            return QVersionNumber{};
        const auto version = versionNumber(suffix->sliced(1).trimmed());
        if (!version.isNull())
            return version;
    }
    return std::nullopt;
}

#if defined(Q_OS_MACOS)
bool matchesBundle(const QString &path, const Slicer &slicer)
{
    if (path.isEmpty())
        return false;
    const QDir contents(QDir(path).filePath(u"Contents"_s));
    if (!QFileInfo(contents.filePath(u"Info.plist"_s)).isFile()
        || QDir(contents.filePath(u"MacOS"_s)).entryList(QDir::Files | QDir::Executable).isEmpty())
        return false;
    if (slicer.id != u"apium"_s)
        return true;
    const bool dev = QFileInfo(path).fileName() == u"ApiumSlicerDEV.app"_s
        || contents.exists(u"Resources/ApiumSlicer_dev.icns"_s);
    return dev == slicer.development;
}

QString findVersionedBundle(const Slicer &slicer, const QStringList &directories)
{
    for (const auto &name : slicer.bundles) {
        const QFileInfo bundleName(name);
        const auto product = bundleName.fileName();
        for (const auto &directory : directories) {
            const QDir parent(QDir(directory).filePath(bundleName.path()));
            QString best;
            QVersionNumber bestVersion;
            for (const auto &folder : parent.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                const bool app = folder.suffix().compare(u"app"_s, Qt::CaseInsensitive) == 0;
                const auto version = productVersion(app ? folder.completeBaseName() : folder.fileName(), {product});
                if (!version || (!best.isEmpty() && *version <= bestVersion))
                    continue;
                const auto candidate = app ? folder.filePath() : QDir(folder.filePath()).filePath(product + u".app"_s);
                if (matchesBundle(candidate, slicer)) {
                    best = candidate;
                    bestVersion = *version;
                }
            }
            if (!best.isEmpty())
                return best;
        }
    }
    return {};
}

QString findBundle(const Slicer &slicer, const QStringList &directories)
{
    for (const auto &name : slicer.bundles) {
        for (const auto &dir : directories) {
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
    return findVersionedBundle(slicer, directories);
}

#elif defined(Q_OS_WIN)
struct WindowsRegistration {
    QString displayName, installLocation, displayIcon;
    QVersionNumber version;
};

std::vector<WindowsRegistration> windowsRegistrations(const std::atomic_bool *cancel)
{
    const auto uninstallKey = u"\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"_s;
    std::vector<WindowsRegistration> entries;
    for (const auto &[hive, view] : {std::pair{u"HKEY_CURRENT_USER"_s, QSettings::NativeFormat},
                                     std::pair{u"HKEY_LOCAL_MACHINE"_s, QSettings::Registry64Format},
                                     std::pair{u"HKEY_LOCAL_MACHINE"_s, QSettings::Registry32Format}}) {
        QSettings registry(hive + uninstallKey, view);
        for (const auto &key : registry.childGroups()) {
            if (cancel && *cancel)
                return {};
            registry.beginGroup(key);
            const auto name = registry.value(u"DisplayName"_s).toString().trimmed();
            const auto location = registry.value(u"InstallLocation"_s).toString().trimmed();
            const auto icon = registry.value(u"DisplayIcon"_s).toString().trimmed();
            if (!name.isEmpty() && (!location.isEmpty() || !icon.isEmpty())) {
                const auto version = QVersionNumber::fromString(registry.value(u"DisplayVersion"_s).toString());
                entries.push_back({name, location, icon, version});
            }
            registry.endGroup();
        }
    }
    return entries;
}

QFileInfoList windowsShortcuts(const QStringList &menus, const std::atomic_bool *cancel)
{
    QFileInfoList shortcuts;
    using Flag = QDirListing::IteratorFlag;
    for (const auto &menu : menus) {
        // Qt treats Windows shortcuts as links, so the file-only filter would skip them.
        for (const auto &entry : QDirListing(menu, {u"*.lnk"_s}, Flag::Recursive)) {
            if (cancel && *cancel)
                return {};
            shortcuts.append(entry.fileInfo());
        }
    }
    return shortcuts;
}

bool isWindowsExecutable(const QFileInfo &file)
{
    return file.isAbsolute() && file.suffix().compare(u"exe"_s, Qt::CaseInsensitive) == 0
        && file.isFile() && file.isExecutable();
}

QString windowsExecutableIn(const QDir &install, const QStringList &names)
{
    for (const auto &name : names) {
        for (const auto &prefix : {QString{}, u"bin/"_s}) {
            const QFileInfo executable(install.filePath(prefix + name + u".exe"_s));
            if (isWindowsExecutable(executable))
                return executable.filePath();
        }
    }
    return {};
}

QString windowsExecutableInVersionedFolder(const QFileInfo &pattern, const QStringList &names)
{
    const auto parent = pattern.dir();
    const auto filter = pattern.fileName();
    const auto prefixLength = filter.size() - 1;
    QString newestExecutable;
    QVersionNumber newestVersion;
    for (const auto &folder : parent.entryList({filter}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const auto version = QVersionNumber::fromString(QStringView(folder).mid(prefixLength));
        if (version.isNull() || version <= newestVersion)
            continue;
        const auto executable = windowsExecutableIn(QDir(parent.filePath(folder)), names);
        if (!executable.isEmpty()) {
            newestVersion = version;
            newestExecutable = executable;
        }
    }
    return newestExecutable;
}

QString unquoteWindowsPath(QString path)
{
    if (path.size() >= 2 && path.startsWith(u'"') && path.endsWith(u'"'))
        return path.sliced(1, path.size() - 2);
    return path;
}

QString registeredWindowsExecutable(const WindowsRegistration &entry, const QStringList &names)
{
    // DisplayIcon may point to a separate icon or an uninstaller. Accept only a known GUI executable.
    static const QRegularExpression iconIndex(u",\\s*-?\\d+\\s*$"_s);
    const QFileInfo icon(unquoteWindowsPath(QString(entry.displayIcon).remove(iconIndex).trimmed()));
    if (names.contains(icon.completeBaseName(), Qt::CaseInsensitive) && isWindowsExecutable(icon))
        return icon.filePath();
    const auto location = unquoteWindowsPath(entry.installLocation);
    if (QDir::isAbsolutePath(location))
        return windowsExecutableIn(QDir(location), names);
    return {};
}

QString findWindowsExecutable(const Slicer &slicer, const QStringList &menus, const QFileInfoList &shortcuts,
                              const std::vector<WindowsRegistration> &registrations)
{
    for (const auto &menu : menus) {
        for (const auto &shortcut : slicer.shortcuts) {
            const QFileInfo executable(QFileInfo(QDir(menu).filePath(shortcut + u".lnk"_s)).symLinkTarget());
            if (isWindowsExecutable(executable))
                return executable.filePath();
        }
    }

    QStringList names{slicer.name};
    for (const auto &shortcut : slicer.shortcuts)
        names.append(shortcut.section(u'/', -1));

    QString newestExecutable;
    QVersionNumber newestVersion;
    for (const auto &shortcut : shortcuts) {
        const auto version = productVersion(shortcut.completeBaseName(), names);
        if (!version || (!newestExecutable.isEmpty() && *version <= newestVersion))
            continue;
        const QFileInfo executable(shortcut.symLinkTarget());
        if (slicer.executables.contains(executable.completeBaseName(), Qt::CaseInsensitive) && isWindowsExecutable(executable)) {
            newestVersion = *version;
            newestExecutable = executable.filePath();
        }
    }
    if (!newestExecutable.isEmpty())
        return newestExecutable;

    for (const auto &entry : registrations) {
        const auto nameVersion = productVersion(entry.displayName, names);
        if (!nameVersion)
            continue;
        const auto version = entry.version.isNull() ? *nameVersion : entry.version;
        if (!newestExecutable.isEmpty() && version <= newestVersion)
            continue;
        const auto executable = registeredWindowsExecutable(entry, slicer.executables);
        if (!executable.isEmpty()) {
            newestVersion = version;
            newestExecutable = executable;
        }
    }
    if (!newestExecutable.isEmpty())
        return newestExecutable;

    const auto local = qEnvironmentVariable("LOCALAPPDATA");
    for (const auto &dir : {qEnvironmentVariable("ProgramFiles"), qEnvironmentVariable("ProgramFiles(x86)"),
                           local.isEmpty() ? QString{} : QDir(local).filePath(u"Programs"_s)}) {
        if (dir.isEmpty())
            continue;
        for (const auto &folder : slicer.installFolders) {
            const auto path = QDir(dir).filePath(folder);
            // A trailing wildcard matches install folders whose suffix starts with a version.
            const auto executable = folder.endsWith(u'*')
                ? windowsExecutableInVersionedFolder(QFileInfo(path), slicer.executables)
                : windowsExecutableIn(QDir(path), slicer.executables);
            if (!executable.isEmpty())
                return executable;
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
struct LinuxDesktopEntry {
    QString id, name, path;
};

QStringList linuxDataDirectories()
{
    auto directories = QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
    const QDir home = QDir::home();
    directories << home.filePath(u".local/share/flatpak/exports/share"_s)
                << u"/var/lib/flatpak/exports/share"_s << u"/var/lib/snapd/desktop"_s;
    directories.removeDuplicates();
    return directories;
}

std::vector<LinuxDesktopEntry> linuxDesktopEntries(const QStringList &dataDirectories, const std::atomic_bool *cancel)
{
    std::vector<LinuxDesktopEntry> entries;
    QSet<QString> seen;
    using Flag = QDirListing::IteratorFlag;
    for (const auto &directory : dataDirectories) {
        const QDir applications(QDir(directory).filePath(u"applications"_s));
        for (const auto &file : QDirListing(applications.path(), {u"*.desktop"_s}, Flag::Recursive)) {
            if (cancel && *cancel)
                return {};
            if (file.isDir())
                continue;
            const auto path = file.filePath();
            auto id = applications.relativeFilePath(path);
            id.chop(8);  // .desktop
            id.replace(u'/', u'-');
            if (seen.contains(id))
                continue;
            seen.insert(id);
            QSettings entry(path, QSettings::IniFormat);
            entry.beginGroup(u"Desktop Entry"_s);
            if (entry.value(u"Hidden"_s).toBool() || entry.value(u"Type"_s, u"Application"_s).toString() != u"Application"_s)
                continue;
            entries.push_back({id, entry.value(u"Name"_s).toString(), path});
        }
    }
    return entries;
}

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

QIcon linuxIcon(const QString &name, const QStringList &dataDirectories)
{
    if (name.isEmpty())
        return {};
    if (QFileInfo(name).isAbsolute())
        return QIcon(name);
    auto icon = QIcon::fromTheme(name);
    if (!icon.isNull())
        return icon;
    for (const auto &directory : dataDirectories) {
        const QDir dir(directory);
        for (const auto &folder : {u"icons/hicolor/128x128/apps/"_s, u"icons/hicolor/256x256/apps/"_s,
                                   u"icons/hicolor/scalable/apps/"_s, u"pixmaps/"_s}) {
            for (const auto &extension : {u".png"_s, u".svg"_s}) {
                const auto path = dir.filePath(folder + name + extension);
                if (QFileInfo(path).isFile())
                    return QIcon(path);
            }
        }
    }
    return {};
}

std::optional<SlicerApplication> linuxAppFromDesktop(const Slicer &slicer, const LinuxDesktopEntry &desktop)
{
    QSettings entry(desktop.path, QSettings::IniFormat);
    entry.beginGroup(u"Desktop Entry"_s);
    const auto tryExec = entry.value(u"TryExec"_s).toString();
    if (!tryExec.isEmpty() && QStandardPaths::findExecutable(tryExec).isEmpty())
        return std::nullopt;
    auto command = desktopCommand(desktop.path);
    if (command.isEmpty())
        return std::nullopt;
    const auto executable = QStandardPaths::findExecutable(command.takeFirst());
    if (executable.isEmpty())
        return std::nullopt;
    const auto iconName = entry.value(u"Icon"_s).toString();
    static const QStringList deprecatedCodes{u"%d"_s, u"%D"_s, u"%n"_s, u"%N"_s, u"%v"_s, u"%m"_s};
    QStringList args;
    for (auto &arg : command) {
        if (arg == u"%i"_s) {
            if (!iconName.isEmpty())
                args << u"--icon"_s << iconName;
        } else if (arg == u"%c"_s) {
            args << desktop.name;
        } else if (arg == u"%k"_s) {
            args << desktop.path;
        } else if (!deprecatedCodes.contains(arg)) {
            args << std::move(arg);
        }
    }
    const auto path = entry.value(u"Path"_s).toString();
    const auto workingDirectory = QDir::isAbsolutePath(path) && QFileInfo(path).isDir() ? path : QString{};
    SlicerApplication app{slicer.id, slicer.name, executable, args, {}, workingDirectory};
    app.iconName = iconName;
    return app;
}

std::optional<QVersionNumber> linuxPackageVersion(QStringView filename, const QStringList &names)
{
    static const QRegularExpression platformTags(
        u"^(?:(?:linux|appimage|(?:ubuntu|ubu)(?:[-_ ]?(?:[0-9]{4}|[0-9]{2}(?:\\.[0-9]{2})?))?"
        u"|gtk[23]|x86_64|linux64|x64|amd64|arm64|aarch64)(?:[-_ +]+|$))+"_s,
        QRegularExpression::CaseInsensitiveOption);
    for (const auto &name : names) {
        auto suffix = productSuffix(filename, name);
        if (!suffix)
            continue;
        while (!suffix->isEmpty() && (suffix->front().isSpace() || suffix->front() == u'-' || suffix->front() == u'_'))
            *suffix = suffix->sliced(1);
        const auto platform = platformTags.matchView(*suffix);
        if (platform.hasMatch())
            *suffix = suffix->sliced(platform.capturedLength());
        if (suffix->isEmpty())
            return QVersionNumber{};
        const auto version = versionNumber(*suffix);
        if (!version.isNull())
            return version;
    }
    return std::nullopt;
}

QString linuxProgramIn(const QDir &install, const Slicer &slicer)
{
    auto programs = slicer.executables;
    if (slicer.id == u"simplify3d"_s)
        programs.prepend(u"LaunchScript.sh"_s);
    if (slicer.id == u"chitubox"_s)
        programs.prepend(u"CHITUBOX_Basic.sh"_s);
    for (const auto &program : programs) {
        for (const auto &prefix : {QString{}, u"bin/"_s}) {
            const auto executable = QStandardPaths::findExecutable(install.filePath(prefix + program));
            if (!executable.isEmpty())
                return executable;
        }
    }
    return {};
}

std::pair<QString, QString> linuxPortableProgram(const Slicer &slicer, const QStringList &names,
                                                 const std::vector<QFileInfoList> &programs)
{
    for (const auto &directory : programs) {
        QString executable, workingDirectory;
        QVersionNumber bestVersion;
        for (const auto &entry : directory) {
            const auto version = linuxPackageVersion(entry.isDir() ? entry.fileName() : entry.completeBaseName(), names);
            if (!version || (!executable.isEmpty() && *version <= bestVersion))
                continue;
            if (!entry.isDir() && !entry.isExecutable())
                continue;
            const auto candidate = entry.isDir() ? linuxProgramIn(QDir(entry.filePath()), slicer) : entry.filePath();
            if (!candidate.isEmpty()) {
                executable = candidate;
                workingDirectory = entry.isDir() ? entry.filePath() : entry.path();
                bestVersion = *version;
            }
        }
        if (!executable.isEmpty())
            return {executable, workingDirectory};
    }
    return {};
}

std::optional<SlicerApplication> findLinuxApplication(const Slicer &slicer, const std::vector<LinuxDesktopEntry> &entries,
                                                      const std::vector<QFileInfoList> &programs)
{
    if (slicer.desktops.isEmpty())
        return std::nullopt;
    for (const auto &id : slicer.desktops) {
        for (const auto &entry : entries) {
            if (entry.id == id) {
                if (auto app = linuxAppFromDesktop(slicer, entry))
                    return app;
            }
        }
    }
    QStringList names{slicer.name};
    for (const auto &bundle : slicer.bundles)
        names.append(bundle.section(u'/', -1));
    names << slicer.desktops;
    for (const auto &entry : entries) {
        if (productVersion(entry.name, names)) {
            if (auto app = linuxAppFromDesktop(slicer, entry))
                return app;
        }
    }
    for (const auto &name : slicer.executables) {
        if (slicer.development && name == u"apium-slicer"_s)
            continue;
        const auto executable = QStandardPaths::findExecutable(name);
        if (executable.isEmpty())
            continue;
        SlicerApplication app{slicer.id, slicer.name, executable, {}, {}};
        app.iconName = name;
        return app;
    }
    names << slicer.executables;
    if (slicer.development)
        names.removeAll(u"apium-slicer"_s);
    const auto [executable, workingDirectory] = linuxPortableProgram(slicer, names, programs);
    if (!executable.isEmpty())
        return SlicerApplication{slicer.id, slicer.name, executable, {}, {}, workingDirectory};
    return std::nullopt;
}
#endif
}

static std::vector<SlicerApplication> discoverSlicers(bool apiumOnly, const std::atomic_bool *cancel = nullptr)
{
    if (cancel && *cancel)
        return {};
    std::vector<SlicerApplication> result;
#if defined(Q_OS_MACOS)
    const auto directories = QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation);
#elif defined(Q_OS_WIN)
    const auto menus = QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation);
    const auto shortcuts = windowsShortcuts(menus, cancel);
    const auto registrations = windowsRegistrations(cancel);
#elif defined(Q_OS_LINUX)
    const auto dataDirectories = linuxDataDirectories();
    const auto desktopEntries = linuxDesktopEntries(dataDirectories, cancel);
    const QDir home = QDir::home();
    const QStringList portableDirectories{home.filePath(u"Applications"_s), home.filePath(u"AppImages"_s),
        home.filePath(u".local/bin"_s), home.filePath(u".local/opt"_s), u"/opt"_s, u"/usr/local/bin"_s, u"/usr/share"_s};
    std::vector<QFileInfoList> portablePrograms;
    for (const auto &directory : portableDirectories) {
        portablePrograms.push_back(QDir(directory).entryInfoList({u"*.AppImage"_s},
            QDir::Dirs | QDir::AllDirs | QDir::Files | QDir::NoDotAndDotDot));
    }
#endif
    for (const auto &slicer : slicers) {
        if (cancel && *cancel)
            return {};
        if (apiumOnly)
            break;
        if (!result.empty() && result.back().id == slicer.id)
            continue;  // The Apium development build precedes the release.
        std::optional<SlicerApplication> app;
#if defined(Q_OS_MACOS)
        const auto bundle = findBundle(slicer, directories);
        if (!bundle.isEmpty())
            app = SlicerApplication{slicer.id, slicer.name, u"/usr/bin/open"_s, {u"-a"_s, bundle}, {}};
#elif defined(Q_OS_WIN)
        const auto executable = findWindowsExecutable(slicer, menus, shortcuts, registrations);
        if (!executable.isEmpty())
            app = SlicerApplication{slicer.id, slicer.name, executable, {}, {}};
#elif defined(Q_OS_LINUX)
        app = findLinuxApplication(slicer, desktopEntries, portablePrograms);
#endif
        if (!app)
            continue;
        app->development = slicer.development;
        app->fallbackIcon = slicer.fallbackIcon;
        result.push_back(std::move(*app));
    }
    if (apiumOnly) {
        const auto append = [&](const QString &program, QStringList args = {}) {
            if (!program.isEmpty())
                result.push_back({u"apium"_s, u"ApiumSlicer"_s, program, std::move(args), {}});
        };
#if defined(Q_OS_WIN)
        const QStringList names{u"apium-slicer"_s, u"apium-slicer-dev"_s, u"apium-slicer-console"_s};
        for (const auto &entry : registrations)
            if (productSuffix(entry.displayName, u"ApiumSlicer"))
                append(registeredWindowsExecutable(entry, names));
        for (const auto &shortcut : shortcuts) {
            const QFileInfo target(shortcut.symLinkTarget());
            if (names.contains(target.completeBaseName(), Qt::CaseInsensitive) && isWindowsExecutable(target))
                append(target.filePath());
        }
        const auto local = qEnvironmentVariable("LOCALAPPDATA");
        for (const auto &root : {qEnvironmentVariable("ProgramFiles"), qEnvironmentVariable("ProgramFiles(x86)"),
                                 local.isEmpty() ? QString{} : QDir(local).filePath(u"Programs"_s)}) {
            if (root.isEmpty())
                continue;
            for (const auto &entry : QDir(root).entryInfoList({u"ApiumSlicer*"_s}, QDir::Dirs))
                if (productSuffix(entry.fileName(), u"ApiumSlicer"))
                    append(windowsExecutableIn(QDir(entry.filePath()), names));
        }
        for (const auto &root : qEnvironmentVariable("PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts))
            if (QDir::isAbsolutePath(root))
                append(windowsExecutableIn(QDir(root), names));
#elif defined(Q_OS_MACOS)
        for (const auto &root : directories) {
            for (const auto &entry : QDir(root).entryInfoList({u"ApiumSlicer*.app"_s}, QDir::Dirs))
                if (matchesBundle(entry.filePath(), slicers[0]) || matchesBundle(entry.filePath(), slicers[1]))
                    append(u"/usr/bin/open"_s, {u"-a"_s, entry.filePath()});
        }
        const auto identifier = slicers[0].bundleIds.front().toCFString();
        const auto urls = LSCopyApplicationURLsForBundleIdentifier(identifier, nullptr);
        CFRelease(identifier);
        if (urls) {
            for (CFIndex i = 0; i < CFArrayGetCount(urls); ++i) {
                const auto url = static_cast<CFURLRef>(CFArrayGetValueAtIndex(urls, i));
                const auto bundle = QUrl::fromCFURL(url).toLocalFile();
                if (matchesBundle(bundle, slicers[0]) || matchesBundle(bundle, slicers[1]))
                    append(u"/usr/bin/open"_s, {u"-a"_s, bundle});
            }
            CFRelease(urls);
        }
#elif defined(Q_OS_LINUX)
        for (const auto &entry : desktopEntries) {
            for (const auto *variant : {&slicers[0], &slicers[1]}) {
                if (variant->desktops.contains(entry.id) || productVersion(entry.name, {variant->name}))
                    if (auto app = linuxAppFromDesktop(*variant, entry))
                        result.push_back(std::move(*app));
            }
        }
        for (const auto &entries : portablePrograms) {
            for (const auto &entry : entries) {
                if (!linuxPackageVersion(entry.isDir() ? entry.fileName() : entry.completeBaseName(),
                        {u"ApiumSlicer"_s, u"ApiumSlicerDEV"_s, u"apium-slicer"_s}))
                    continue;
                append(entry.isDir() ? linuxProgramIn(QDir(entry.filePath()), slicers[1]) : entry.filePath());
            }
        }
        for (const auto &root : qEnvironmentVariable("PATH").split(QDir::listSeparator(), Qt::SkipEmptyParts)) {
            if (!QDir::isAbsolutePath(root))
                continue;
            for (const auto &name : {u"apium-slicer"_s, u"apium-slicer-dev"_s})
                append(QStandardPaths::findExecutable(QDir(root).filePath(name)));
        }
#endif
    }
    return result;
}

void SlicerApplication::loadIcon()
{
#if defined(Q_OS_LINUX)
    const auto directories = linuxDataDirectories();
    icon = linuxIcon(iconName.isEmpty() ? name : iconName, directories);
    if (icon.isNull())
        icon = linuxIcon(name, directories);
#elif defined(Q_OS_MACOS)
    icon = nativeIcon(arguments.value(1));
#else
    icon = nativeIcon(executable);
#endif
    if (icon.isNull())
        icon = fallbackIcon.isEmpty() ? nativeIcon(executable) : QIcon(fallbackIcon);
}

std::vector<SlicerApplication> slicerCandidates(const std::atomic_bool *cancel)
{
    return discoverSlicers(false, cancel);
}

std::vector<SlicerApplication> installedSlicers()
{
    auto apps = slicerCandidates();
    for (auto &app : apps)
        app.loadIcon();
    return apps;
}

std::vector<SlicerApplication> installedApiumSlicers() { return discoverSlicers(true); }

SlicerApplication SlicerApplication::fromCustomPath(const QString &path)
{
    const QFileInfo file(QDir::cleanPath(path));
    const auto absolutePath = file.absoluteFilePath();
    const auto name = file.suffix().compare(u"app"_s, Qt::CaseInsensitive) == 0
        || file.suffix().compare(u"exe"_s, Qt::CaseInsensitive) == 0
        || file.suffix().compare(u"appimage"_s, Qt::CaseInsensitive) == 0
        ? file.completeBaseName() : file.fileName();
#if defined(Q_OS_MACOS)
    return {u"custom:"_s + absolutePath, name, u"/usr/bin/open"_s, {u"-a"_s, absolutePath},
            nativeIcon(absolutePath), {}, absolutePath};
#elif defined(Q_OS_WIN)
    return {u"custom:"_s + absolutePath.toCaseFolded(), name, absolutePath, {},
            nativeIcon(absolutePath), file.absolutePath(), absolutePath};
#else
    return {u"custom:"_s + absolutePath, name, absolutePath, {},
            nativeIcon(absolutePath), file.absolutePath(), absolutePath};
#endif
}

bool SlicerApplication::isAvailable() const
{
    if (customPath.isEmpty())
        return true;
    const QFileInfo file(customPath);
#if defined(Q_OS_MACOS)
    return file.isDir() && file.isBundle() && file.suffix().compare(u"app"_s, Qt::CaseInsensitive) == 0;
#elif defined(Q_OS_WIN)
    return file.isFile() && file.suffix().compare(u"exe"_s, Qt::CaseInsensitive) == 0;
#else
    return file.isFile() && file.isExecutable();
#endif
}

bool SlicerApplication::open(const QString &model) const
{
    const QFileInfo file(model);
    if (!file.isFile() || !isAvailable())
        return false;
    const auto path = file.absoluteFilePath();
    auto args = arguments;
    bool placed = false;
    for (auto &argument : args) {
        if (argument == u"%f"_s || argument == u"%F"_s) {
            argument = path;
            placed = true;
        } else if (argument == u"%u"_s || argument == u"%U"_s) {
            argument = QUrl::fromLocalFile(path).toString();
            placed = true;
        }
    }
    if (!placed)
        args.push_back(path);
    return QProcess::startDetached(executable, args, workingDirectory);
}
}
