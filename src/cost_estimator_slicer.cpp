#include "cost_estimator_slicer.hpp"
#include "export.hpp"
#include "slicer.hpp"

#include <QDir>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QMutex>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <QUrl>
#include <QUuid>
#include <QVersionNumber>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <numbers>
#include <filesystem>
#include <span>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <winver.h>
#elif defined(Q_OS_MACOS)
#include <CoreFoundation/CoreFoundation.h>
#elif defined(Q_OS_LINUX)
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif
#ifdef Q_OS_UNIX
#include <sys/resource.h>
#endif

namespace apium {
namespace {
using namespace Qt::StringLiterals;
using Settings = QMap<QByteArray, QByteArray>;

const std::array phaseNames{u"validate"_s, u"load_model"_s, u"arrange"_s, u"slice"_s, u"simulate"_s,
    u"finalize"_s, u"done"_s, u"mesh"_s, u"perimeters"_s, u"infill"_s, u"supports"_s, u"gcode_export"_s};

QString binaryVersion(const QFileInfo &program, const SlicerApplication &application)
{
#ifdef Q_OS_WIN
    Q_UNUSED(application);
    const auto path = QDir::toNativeSeparators(program.absoluteFilePath()).toStdWString();
    DWORD unused = 0;
    const auto size = GetFileVersionInfoSizeW(path.c_str(), &unused);
    QByteArray data(size, Qt::Uninitialized);
    if (size && GetFileVersionInfoW(path.c_str(), 0, size, data.data())) {
        void *values = nullptr;
        UINT length = 0;
        if (VerQueryValueW(data.constData(), L"\\VarFileInfo\\Translation", &values, &length) && length >= 2 * sizeof(WORD)) {
            const auto *translation = static_cast<const WORD *>(values);
            const auto query = u"\\StringFileInfo\\%1%2\\ProductVersion"_s
                .arg(translation[0], 4, 16, u'0').arg(translation[1], 4, 16, u'0').toStdWString();
            if (VerQueryValueW(data.constData(), query.c_str(), &values, &length) && length > 1)
                return QString::fromWCharArray(static_cast<const wchar_t *>(values), length - 1);
        }
    }
#elif defined(Q_OS_MACOS)
    const auto url = QUrl::fromLocalFile(application.arguments.value(1)).toCFURL();
    const auto bundle = CFBundleCreate(kCFAllocatorDefault, url);
    CFRelease(url);
    if (bundle) {
        const auto value = CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("CFBundleShortVersionString"));
        const auto version = value && CFGetTypeID(value) == CFStringGetTypeID()
            ? QString::fromCFString(static_cast<CFStringRef>(value)) : QString{};
        CFRelease(bundle);
        if (!version.isEmpty())
            return version;
    }
#else
    Q_UNUSED(application);
#endif
    return program.fileName() + u' ' + program.dir().dirName();
}

struct ReleaseVersion {
    QVersionNumber number;
    int stage = 0, revision = 0;
    auto operator<=>(const ReleaseVersion &) const = default;
};

ReleaseVersion releaseVersion(const QString &name)
{
    static const QRegularExpression pattern(u"(\\d+(?:\\.\\d+){1,3})(?:[-_.]?(dev|alpha|beta|preview|rc)[-_.]?(\\d*))?"_s,
        QRegularExpression::CaseInsensitiveOption);
    const auto match = pattern.match(name);
    if (!match.hasMatch())
        return {};
    static const QStringList stages{u"dev"_s, u"alpha"_s, u"beta"_s, u"preview"_s, u"rc"_s};
    const auto stage = stages.indexOf(match.captured(2).toLower());
    return {QVersionNumber::fromString(match.capturedView(1)).normalized(),
        stage < 0 ? int(stages.size()) : int(stage), match.capturedView(3).toInt()};
}

void recordTiming(QStringList &timings, QStringView stage, qint64 milliseconds)
{
    timings.append(u"%1: %2 ms"_s.arg(stage).arg(milliseconds));
}

QString filamentPreset(const PrintSettings &settings)
{
    const auto name = QString::fromLatin1(printMaterials[settings.material].name);
    if (name == u"PA-CFR"_s)
        return u"Apium PA-CFR (Textured PEI)"_s;
    if (name == u"POM"_s)
        return u"Apium POM (POM Plate)"_s;
    if (name == u"PEI (ULTEM 9085)"_s)
        return u"Apium ULTEM 9085 (Glass)"_s;
    if (name == u"PLA"_s || name == u"PETG"_s || name == u"PEEK"_s || name == u"PEEK-CFR"_s
        || name == u"PEEK-GFR"_s || name == u"ABS"_s || name == u"PVDF"_s)
        return u"Apium "_s + name + u" (Glass)"_s;
    return {};
}

std::optional<Settings> slicingSettings(const QString &bundle, const PrintSettings &settings)
{
    QFile file(bundle);
    if (!file.open(QIODevice::ReadOnly))
        return {};

    QMap<QByteArray, Settings> profiles;
    QByteArray section;
    while (!file.atEnd()) {
        const auto line = file.readLine().trimmed();
        if (line.startsWith('[') && line.endsWith(']')) {
            section = line.sliced(1, line.size() - 2);
        } else if (!line.isEmpty() && !line.startsWith('#') && !line.startsWith(';')) {
            const auto equals = line.indexOf('=');
            if (equals > 0)
                profiles[section].insert(line.first(equals).trimmed(), line.sliced(equals + 1).trimmed());
        }
    }

    const QByteArray material(printMaterials[settings.material].name);
    const auto filament = filamentPreset(settings).toLatin1();
    if (filament.isEmpty())
        return {};
    const bool lowTemperature = material == "PLA" || material == "PETG" || material == "POM";
    // P400 has no stock 0.1 mm preset. Use the 0.2 mm machine limits with the requested nozzle diameter.
    const auto nozzle = QByteArray::number(std::max(0.2, settings.nozzle), 'f', 1);
    const std::array keys{std::pair{QByteArray("printer:"), "Apium P400 T0 (" + nozzle + " mm nozzle)"},
        std::pair{QByteArray("print:"), QByteArray(lowTemperature ? "P400 LowTemp Medium" : "P400 HighTemp Medium")},
        std::pair{QByteArray("filament:"), filament}};
    Settings config;
    for (const auto &[kind, name] : keys) {
        const auto specific = profiles.constFind(kind + name);
        if (specific == profiles.cend())
            return {};
        const auto parent = specific->value("inherits");
        if (!parent.isEmpty()) {
            const auto base = profiles.constFind(kind + parent);
            if (base == profiles.cend() || !base->value("inherits").isEmpty())
                return {};
            config.insert(*base);
        }
        config.insert(*specific);
    }
    config.remove("inherits");

    const auto speed = QByteArray::number(settings.speed);
    const auto height = QByteArray::number(settings.layerHeight, 'g', 12);
    const auto shells = QByteArray::number(settings.shells);
    const auto width = QByteArray::number(settings.nozzle * 1.12, 'g', 12);
    config.insert(Settings{
        {"nozzle_diameter", QByteArray::number(settings.nozzle)}, {"layer_height", height},
        {"first_layer_height", height}, {"min_layer_height", QByteArray::number(minLayerHeightRatio * settings.nozzle)},
        {"max_layer_height", QByteArray::number(maxLayerHeightRatio * settings.nozzle)},
        {"use_relative_layer_heights", "0"}, {"use_relative_min_max_layer_heights", "0"},
        {"perimeters", shells}, {"bottom_solid_layers", shells}, {"top_solid_layers", shells},
        {"bottom_solid_min_thickness", "0"}, {"top_solid_min_thickness", "0"},
        {"fill_density", QByteArray::number(settings.infill * 100, 'g', 12) + '%'},
        {"fill_pattern", settings.infill == 1 ? "rectilinear" : "grid"},
        {"infill_every_layers", "1"}, {"automatic_infill_combination", "0"},
        {"support_material", settings.support ? "1" : "0"}, {"support_material_auto", "1"},
        {"support_material_threshold", "55"}, {"support_material_spacing", "2"}, {"raft_layers", "0"},
        {"max_print_speed", speed}, {"infill_speed", speed}, {"perimeter_speed", speed},
        {"first_layer_speed", QByteArray::number(std::min(25, settings.speed))},
        {"external_perimeter_speed", "85%"}, {"solid_infill_speed", "85%"},
        {"top_solid_infill_speed", "65%"}, {"support_material_speed", speed},
        {"automatic_extrusion_widths", "0"}, {"skirts", "0"}, {"brim_width", "0"},
        {"enable_purge_line", "0"}, {"start_gcode", ""}, {"end_gcode", ""},
        {"before_layer_gcode", ""}, {"layer_gcode", ""}, {"post_process", ""},
        {"binary_gcode", "0"}, {"gcode_label_objects", "octoprint"}, {"thumbnails", ""},
        {"gcode_substitutions", ""}, {"filament_print_overrides", "\"\""},
    });
    for (const auto *prefix : {"", "first_layer_", "external_perimeter_", "perimeter_", "infill_",
                               "solid_infill_", "top_infill_", "support_material_"})
        config.insert(QByteArray(prefix) + "extrusion_width", width);
    return config;
}

bool writeSettings(const QString &path, const Settings &settings)
{
    QByteArray contents;
    for (auto it = settings.cbegin(); it != settings.cend(); ++it)
        contents += it.key() + " = " + it.value() + '\n';
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size() && file.flush();
}

void configureProcess(QProcess &process, const QDir &directory, bool background)
{
    process.setWorkingDirectory(directory.path());
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier([background](QProcess::CreateProcessArguments *args) {
        args->flags |= CREATE_NO_WINDOW;
        if (background)
            args->flags |= BELOW_NORMAL_PRIORITY_CLASS;
    });
#elif defined(Q_OS_UNIX)
    if (background)
        process.setChildProcessModifier([] { setpriority(PRIO_PROCESS, 0, 10); });
#endif
}

bool runSlicer(const QString &executable, const QDir &directory, const QStringList &arguments,
               const Cancel &cancel, int timeoutMilliseconds, const EstimateProgress &progress = {}, bool background = false)
{
    QProcess process;
    configureProcess(process, directory, background);
    process.setProcessChannelMode(QProcess::MergedChannels);
    bool exported = false;
    QByteArray diagnostic, partial;
    const auto reportPhase = [&](const QByteArray &line) {
        const auto arrow = line.indexOf(" => ");
        if (arrow < 1)
            return;
        bool ok = false;
        const auto percent = line.first(arrow).toInt(&ok);
        if (!ok || percent < 0 || percent > 100)
            return;
        const auto phase = percent >= 90 ? EstimatePhase::ExportGcode : percent >= 80 ? EstimatePhase::Slice
            : percent >= 60 ? EstimatePhase::Supports : percent >= 30 ? EstimatePhase::Infill
            : percent >= 20 ? EstimatePhase::Perimeters : EstimatePhase::Mesh;
        progress(phase, -1);
    };
    const auto readLog = [&] {
        const auto chunk = process.readAll();
        diagnostic += chunk;
        exported |= diagnostic.contains("Slicing result exported to ");
        diagnostic = diagnostic.last(std::min<qsizetype>(diagnostic.size(), 4096));
        if (!progress)
            return;
        partial += chunk;
        qsizetype start = 0;
        for (auto end = partial.indexOf('\n'); end >= 0; end = partial.indexOf('\n', start)) {
            reportPhase(partial.sliced(start, end - start));
            start = end + 1;
        }
        partial.remove(0, start);
        if (partial.size() > 4096)
            partial.clear();
    };
    QObject::connect(&process, &QProcess::readyRead, &process, readLog);
    process.start(executable, arguments, QIODevice::ReadOnly);
    if (!process.waitForStarted(3000))
        return false;

    QElapsedTimer timer;
    timer.start();
    while (process.state() != QProcess::NotRunning) {
        if ((cancel && *cancel) || timer.hasExpired(timeoutMilliseconds)) {
            process.kill();
            process.waitForFinished();
            return false;
        }
        process.waitForFinished(100);
    }
    readLog();
#ifdef Q_OS_WIN
    // RC5 can fail during shutdown after writing the complete G-code.
    if (const auto code = quint32(process.exitCode()); exported && (code == 0xc0000008 || code == 0xc0000409))
        return true;
#endif
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

struct JsonProcessResult {
    QJsonObject response;
    QByteArray diagnostics;
    std::optional<int> exitCode;
};

JsonProcessResult runJsonProcess(const QString &executable, const QDir &directory, const QStringList &arguments,
    const Cancel &cancel, int timeoutMilliseconds, const EstimateProgress &progress = {}, bool background = false)
{
    QProcess process;
    configureProcess(process, directory, background);
    process.setProcessChannelMode(QProcess::SeparateChannels);
    QByteArray output, partial, diagnostics;
    constexpr qsizetype outputLimit = 64 * 1024;
    bool overflow = false;
    int lastPercent = -1;
    const auto readOutput = [&] {
        const auto data = process.readAllStandardOutput();
        if (output.size() + data.size() > outputLimit)
            overflow = true;
        if (!overflow)
            output += data;
    };
    const auto log = [&](const QByteArray &line) {
        diagnostics += line + '\n';
        if (diagnostics.size() > outputLimit)
            diagnostics = diagnostics.last(outputLimit);
    };
    const auto readError = [&] {
        partial += process.readAllStandardError();
        constexpr QByteArrayView prefix("APIUM_ESTIMATE_PROGRESS ");
        const auto jsonPhases = std::span(phaseNames).first(std::size_t(EstimatePhase::Done) + 1);
        qsizetype start = 0;
        for (auto end = partial.indexOf('\n'); end >= 0; end = partial.indexOf('\n', start)) {
            const auto line = partial.sliced(start, end - start);
            start = end + 1;
            if (!progress || !line.startsWith(prefix)) {
                log(line);
                continue;
            }
            const auto event = QJsonDocument::fromJson(line.sliced(prefix.size())).object();
            const auto phase = std::ranges::find(jsonPhases, event.value(u"phase"_s).toString());
            const auto percent = event.value(u"percent"_s).toInt(-1);
            if (event.value(u"schema_version"_s).toInt() != 1 || phase == jsonPhases.end()
                || percent < 0 || percent < lastPercent || percent > 100) {
                log(line);
                continue;
            }
            lastPercent = percent;
            progress(static_cast<EstimatePhase>(phase - jsonPhases.begin()), percent);
        }
        partial.remove(0, start);
        if (partial.size() > outputLimit) {
            log(partial);
            partial.clear();
        }
    };
    QObject::connect(&process, &QProcess::readyReadStandardOutput, &process, readOutput);
    QObject::connect(&process, &QProcess::readyReadStandardError, &process, readError);
    QElapsedTimer timer;
    timer.start();
    process.start(executable, arguments, QIODevice::ReadOnly);
    if (!process.waitForStarted(std::min(timeoutMilliseconds, 3000)))
        return {{}, process.errorString().toUtf8(), {}};
    while (process.state() != QProcess::NotRunning) {
        const auto remaining = timeoutMilliseconds - timer.elapsed();
        if ((cancel && *cancel) || remaining <= 0) {
            process.kill();
            process.waitForFinished();
            readError();
            if (!partial.isEmpty())
                log(partial);
            return {{}, std::move(diagnostics), {}};
        }
        process.waitForFinished(int(std::min<qint64>(50, remaining)));
    }
    readOutput();
    readError();
    if (!partial.isEmpty())
        log(partial);
    const auto response = !overflow && output.endsWith('\n') ? QJsonDocument::fromJson(output).object() : QJsonObject{};
    return {response, std::move(diagnostics),
        process.exitStatus() == QProcess::NormalExit ? std::optional(process.exitCode()) : std::nullopt};
}

struct BinaryStamp {
    QDateTime modified;
    qint64 size;
    bool operator==(const BinaryStamp &) const = default;
};

struct EstimateCapabilities {
    bool json = false;
    bool sharedMesh = false;
};

EstimateCapabilities capabilities(const QString &executable, const QDir &directory, const Cancel &cancel)
{
    struct Capability { std::vector<BinaryStamp> files; EstimateCapabilities support; };
    static QMutex mutex;
    static QMap<QString, Capability> cache;
    const QFileInfo program(executable);
    auto key = program.canonicalFilePath();
    if (key.isEmpty())
        key = program.absoluteFilePath();
    std::vector<BinaryStamp> files{{program.lastModified(), program.size()}};
#ifdef Q_OS_WIN
    const QFileInfo dll(program.dir().filePath(u"ApiumSlicer.dll"_s));
    files.push_back({dll.lastModified(), dll.size()});
#endif
    if (cancel && *cancel)
        return {};
    {
        const QMutexLocker lock(&mutex);
        const auto cached = cache.constFind(key);
        if (cached != cache.cend() && cached->files == files)
            return cached->support;
    }
    const auto probe = runJsonProcess(executable, directory, {u"--capabilities-json"_s}, cancel, 3000);
    const auto versions = probe.response.value(u"estimate_schema_versions"_s).toArray();
    const bool json = probe.exitCode == 0 && versions.contains(QJsonValue(1))
        && std::ranges::all_of(versions, [](QJsonValue version) { return version.toInt(-1) > 0; });
    const EstimateCapabilities support{json, json &&
        probe.response.value(u"estimate_shared_mesh_versions"_s).toArray().contains(QJsonValue(1))};
    if (!cancel || !*cancel) {
        const QMutexLocker lock(&mutex);
        cache.insert(key, {std::move(files), support});
    }
    return support;
}

SlicerEstimate estimateJson(const QString &executable, const QDir &directory, const PreparedPrintPlate &plate,
    const PrintSettings &settings, const QString &filament, const Cancel &cancel, const EstimateProgress &progress,
    QStringList &timings, bool background)
{
    QElapsedTimer timer;
    timer.start();
    if (!plate.usesSharedMemory()) {
        const auto platePath = directory.filePath(u"plate.3mf"_s);
        std::error_code linkError;
        std::filesystem::create_hard_link(plate.path().toStdU16String(), platePath.toStdU16String(), linkError);
        if (linkError && !QFile::copy(plate.path(), platePath))
            return {{}, u"ESTIMATE_UNAVAILABLE"_s, {}};
    }

    const auto instances = qint64(plate.instanceCount());
    QJsonObject request{{u"schema_version"_s, 1},
        {u"model"_s, plate.modelRequest()},
        {u"placement"_s, u"auto_arrange_single_plate"_s},
        {u"print_settings"_s, QJsonObject{{u"nozzle_diameter_mm"_s, settings.nozzle},
            {u"layer_height_mm"_s, settings.layerHeight}, {u"shell_count"_s, settings.shells},
            {u"infill_percent"_s, settings.infill * 100}, {u"support_enabled"_s, settings.support},
            {u"speed_mm_s"_s, settings.speed}}}};
    if (filament != u"Apium PEEK (Glass)"_s)
        request.insert(u"profiles"_s, QJsonObject{{u"filament"_s, filament}});

    const auto path = directory.absoluteFilePath(u"request.json"_s);
    QFile file(path);
    const auto data = QJsonDocument(request).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.flush())
        return {{}, u"ESTIMATE_UNAVAILABLE"_s, {}};
    file.close();
    recordTiming(timings, u"JSON request", timer.restart());
    if (cancel && *cancel)
        return {};
    bool firstUpdate = true;
    const auto run = runJsonProcess(executable, directory, {u"--estimate-json"_s, u"--request"_s, path},
        cancel, 600'000, [&](EstimatePhase phase, int percent) {
            if (firstUpdate) {
                recordTiming(timings, u"JSON startup / first update", timer.elapsed());
                firstUpdate = false;
            }
            progress(phase, percent);
        }, background);
    recordTiming(timings, u"JSON CLI", timer.elapsed());
    if (cancel && *cancel)
        return {};
    if (!run.diagnostics.trimmed().isEmpty())
        qDebug().noquote() << "ApiumSlicer:" << QString::fromUtf8(run.diagnostics).trimmed();

    const auto &response = run.response;
    const auto status = response.value(u"status"_s).toString();
    if (response.value(u"schema_version"_s).toInt() == 1) {
        if (run.exitCode && *run.exitCode != 0 && status == u"error"_s) {
            const auto error = response.value(u"error"_s).toObject();
            const auto code = error.value(u"code"_s).toString();
            if (!code.isEmpty())
                return {{}, code, error.value(u"message"_s).toString()};
        }
        if (run.exitCode == 0 && status == u"ok"_s) {
            const auto counts = response.value(u"instances"_s).toObject();
            const auto method = response.value(u"method"_s).toString();
            const bool approximate = method == u"approximation"_s;
            const auto length = response.value(u"filament_length_mm"_s).toDouble();
            const auto grams = response.value(u"filament_mass_g"_s).toDouble();
            const auto seconds = response.value(u"print_time_s"_s).toDouble();
            const auto partGrams = response.value(u"part_mass_g"_s).toDouble();
            if (counts.value(u"input"_s).toInteger(-1) == instances && counts.value(u"estimated"_s).toInteger(-1) == instances
                && (approximate || method == u"toolpath"_s) && length > 0 && std::isfinite(length)
                && grams > 0 && std::isfinite(grams) && seconds > 0 && std::isfinite(seconds)) {
                const auto part = partGrams > 0 && std::isfinite(partGrams) ? std::optional(partGrams) : std::nullopt;
                const double loadMs = response.value(u"timings_ms"_s).toObject().value(u"load_model"_s).toDouble(-1);
                SlicerEstimate result{SlicedPrint{length, grams, seconds, part, approximate}, {}, {}};
                if (loadMs >= 0 && std::isfinite(loadMs)) {
                    result.loadModelMs = loadMs;
                    timings.append(u"Slicer model load: %1 ms"_s.arg(loadMs, 0, 'f', 2));
                }
                return result;
            }
        }
    }
    return {{}, run.exitCode ? u"INVALID_RESPONSE"_s : u"ESTIMATE_UNAVAILABLE"_s,
        QString::fromUtf8(run.diagnostics).trimmed()};
}

std::optional<SlicedPrint> readSlice(const QString &path, std::size_t instances, const Settings &expected)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(std::max<qint64>(0, file.size() - 1024 * 1024)))
        return {};

    Settings fields;
    while (!file.atEnd()) {
        const auto line = file.readLine().trimmed();
        if (!line.startsWith("; "))
            continue;
        const auto separator = line.indexOf(" = ");
        if (separator > 2)
            fields.insert(line.sliced(2, separator - 2), line.sliced(separator + 3));
    }
    if (fields.value("apiumslicer_config") != "end")
        return {};
    for (const auto *key : {"nozzle_diameter", "layer_height", "first_layer_height", "perimeters", "top_solid_layers",
                            "bottom_solid_layers", "fill_pattern", "fill_density", "support_material", "perimeter_speed",
                            "infill_speed", "support_material_speed", "filament_type", "printer_model"}) {
        if (!expected.contains(key) || fields.value(key) != expected.value(key))
            return {};
    }
    const auto objects = QJsonDocument::fromJson(fields.value("objects_info")).object().value(u"objects"_s).toArray();
    // The CLI can successfully export just plate 1 after assigning some parts to another plate.
    if (std::size_t(objects.size()) != instances)
        return {};

    const auto length = fields.value("filament used [mm]").toDouble();
    const auto diameter = fields.value("filament_diameter").toDouble();
    const auto density = fields.value("filament_density").toDouble();
    static const QRegularExpression duration(u"^(?:(\\d+)d\\s*)?(?:(\\d+)h\\s*)?(?:(\\d+)m\\s*)?(?:(\\d+)s)?$"_s);
    const auto match = duration.match(QString::fromLatin1(fields.value("estimated printing time (normal mode)")));
    if (!match.hasMatch())
        return {};
    const double seconds = 86400 * match.capturedView(1).toDouble() + 3600 * match.capturedView(2).toDouble()
        + 60 * match.capturedView(3).toDouble() + match.capturedView(4).toDouble();
    const double grams = length * std::numbers::pi * diameter * diameter * density / 4000;
    if (length <= 0 || diameter <= 0 || density <= 0 || seconds <= 0 || grams <= 0
        || !std::isfinite(grams) || !std::isfinite(seconds))
        return {};
    return SlicedPrint{length, grams, seconds};
}

}

std::optional<ApiumSlicerCli> ApiumSlicerCli::fromApplication(const SlicerApplication &application)
{
    if (application.id != u"apium"_s)
        return {};
    QFileInfo program(application.executable);
    QStringList profileFolders;
#if defined(Q_OS_WIN)
    profileFolders << program.dir().filePath(u"resources/profiles"_s);
    program.setFile(program.dir().filePath(u"apium-slicer-console.exe"_s));
#elif defined(Q_OS_MACOS)
    const QDir bundle(application.arguments.value(1));
    profileFolders << bundle.filePath(u"Contents/Resources/profiles"_s);
    program.setFile(bundle.filePath(u"Contents/MacOS/ApiumSlicer"_s));
#else
    if (const auto canonical = program.canonicalFilePath(); !canonical.isEmpty())
        program.setFile(canonical);
    const auto bin = program.dir();
    profileFolders << bin.filePath(u"../resources/profiles"_s) << bin.filePath(u"resources/profiles"_s)
                   << bin.filePath(u"../share/PrusaSlicer/profiles"_s);
#endif
    if (!program.isFile() || !program.isExecutable())
        return {};
    const auto reportedVersion = binaryVersion(program, application);
    auto cli = ApiumSlicerCli{program.absoluteFilePath(), {}, reportedVersion};
#if defined(Q_OS_LINUX)
    if (program.suffix().compare(u"AppImage"_s, Qt::CaseInsensitive) == 0)
        return cli;
#endif
    for (const auto &folder : profileFolders) {
        const QFileInfo bundle(QDir(folder).filePath(u"Apium.ini"_s));
        if (bundle.isFile() && bundle.isReadable()) {
            cli.profileBundle = bundle.absoluteFilePath();
            break;
        }
    }
    return cli;
}

std::optional<ApiumSlicerCli> ApiumSlicerCli::latestInstalled()
{
    std::optional<ApiumSlicerCli> latest;
    ReleaseVersion latestVersion;
    QDateTime latestTime;
    QSet<QString> seen;
    for (const auto &application : installedApiumSlicers()) {
        auto candidate = fromApplication(application);
        if (!candidate)
            continue;
        const QFileInfo program(candidate->executable);
        if (seen.contains(program.canonicalFilePath()))
            continue;
        seen.insert(program.canonicalFilePath());
        const auto version = releaseVersion(candidate->version);
        auto time = program.lastModified();
#ifdef Q_OS_WIN
        time = std::max(time, QFileInfo(program.dir().filePath(u"ApiumSlicer.dll"_s)).lastModified());
#endif
        if (!latest || version > latestVersion || (version == latestVersion && time > latestTime)) {
            latest = std::move(candidate);
            latestVersion = version;
            latestTime = time;
        }
    }
    return latest;
}

QString ApiumSlicerCli::fingerprint() const
{
    const QFileInfo file(executable);
    auto identity = u"%1\n%2\n%3"_s.arg(file.absoluteFilePath()).arg(file.lastModified().toMSecsSinceEpoch()).arg(file.size());
#ifdef Q_OS_WIN
    const QFileInfo dll(file.dir().filePath(u"ApiumSlicer.dll"_s));
    identity += u"\n%1\n%2"_s.arg(dll.lastModified().toMSecsSinceEpoch()).arg(dll.size());
#endif
    return identity;
}

bool PreparedPrintPlate::prepareSharedMesh(const Scene &scene, const InstanceMask *visibility,
                                          double scale, const Cancel &cancel)
{
    static_assert(std::endian::native == std::endian::little && sizeof(Vertex) == 16 &&
                  offsetof(Vertex, y) == 4 && offsetof(Vertex, z) == 8 && sizeof(Index) == 4);
    constexpr qsizetype limit = 512 * 1024 * 1024;
    constexpr qsizetype chunk = 1024 * 1024;
#ifdef Q_OS_WIN
    constexpr auto keyType = QNativeIpcKey::Type::Windows;
    const auto prefix = u"apium-shm-"_s;
#else
    constexpr auto keyType = QNativeIpcKey::Type::PosixRealtime;
    const auto prefix = u"/apium-shm-"_s;
#endif
    if (!QSharedMemory::isKeyTypeSupported(keyType) || !std::isfinite(scale) || scale <= 0 ||
        (visibility && visibility->size() != scene.instances.size()))
        return false;
    QJsonArray meshes, instances;
    std::vector<std::size_t> order;
    std::vector<qsizetype> meshIds(scene.meshes.size(), -1);
    qsizetype size = 0;
    QMatrix4x4 units;
    units.scale(float(scale));
    for (std::size_t i = 0; i < scene.instances.size(); ++i) {
        if (cancel && *cancel)
            return false;
        if (visibility && !(*visibility)[i])
            continue;
        const auto &instance = scene.instances[i];
        if (instance.mesh >= scene.meshes.size())
            return false;
        const auto &mesh = scene.meshes[instance.mesh];
        if (mesh.triangles.empty())
            continue;
        auto &meshId = meshIds[instance.mesh];
        if (meshId < 0) {
            const auto vertices = mesh.vertices.size();
            const auto indices = mesh.triangles.size();
            if (!vertices || indices % 3 || vertices > std::size_t((limit - size) / sizeof(Vertex)))
                return false;
            const auto vertexOffset = size;
            size += qsizetype(vertices * sizeof(Vertex));
            if (indices > std::size_t((limit - size) / sizeof(Index)))
                return false;
            meshes.append(QJsonObject{{u"vertex_offset"_s, vertexOffset}, {u"vertex_count"_s, qint64(vertices)},
                {u"index_offset"_s, size}, {u"index_count"_s, qint64(indices)}});
            size += qsizetype(indices * sizeof(Index));
            meshId = qsizetype(order.size());
            order.push_back(instance.mesh);
        }
        const auto matrix = units * instance.transform;
        QJsonArray transform;
        for (int row = 0; row < 3; ++row)
            for (int column = 0; column < 4; ++column)
                transform.append(double(matrix(row, column)));
        instances.append(QJsonObject{{u"mesh"_s, meshId}, {u"transform"_s, transform}});
    }
    if (order.empty())
        return false;

    const auto name = prefix + QString::fromLatin1(QUuid::createUuid().toRfc4122().toHex().last(16));
    auto memory = std::make_unique<QSharedMemory>(QNativeIpcKey(name, keyType), nullptr);
    if (!memory->create(size))
        return false;
#ifdef Q_OS_LINUX
    // Reserve the tmpfs pages before writing so an exhausted /dev/shm can fall back to 3MF.
    const int fd = shm_open(name.toLatin1().constData(), O_RDWR, 0);
    if (fd < 0)
        return false;
    const int allocated = posix_fallocate(fd, 0, size);
    close(fd);
    if (allocated != 0)
        return false;
#endif
    auto *destination = static_cast<char *>(memory->data());
    const auto copy = [&](std::span<const std::byte> bytes) {
        while (!bytes.empty()) {
            if (cancel && *cancel)
                return false;
            const auto length = std::min<std::size_t>(bytes.size(), chunk);
            std::memcpy(destination, bytes.data(), length);
            destination += length;
            bytes = bytes.subspan(length);
        }
        return true;
    };
    for (const auto i : order) {
        const auto &mesh = scene.meshes[i];
        if (!copy(std::as_bytes(std::span(mesh.vertices))) || !copy(std::as_bytes(std::span(mesh.triangles))))
            return false;
    }
    instances_ = std::size_t(instances.size());
    sharedMesh_ = {{u"version"_s, 1}, {u"name"_s, name}, {u"size"_s, size},
        {u"meshes"_s, meshes}, {u"instances"_s, instances}};
    sharedMemory_ = std::move(memory);
    return true;
}

std::shared_ptr<const PreparedPrintPlate> PreparedPrintPlate::create(const Scene &scene,
    const InstanceMask *visibility, double scale, const Cancel &cancel, bool preferSharedMemory)
{
    if (scene.quality != Scene::Quality::Final || (cancel && *cancel))
        return {};
    QElapsedTimer clock;
    clock.start();
    auto plate = std::shared_ptr<PreparedPrintPlate>(new PreparedPrintPlate);
    if (!preferSharedMemory || !plate->prepareSharedMesh(scene, visibility, scale, cancel)) {
        if (cancel && *cancel)
            return {};
        plate->directory_ = std::make_unique<QTemporaryDir>(QDir::temp().filePath(u"apium-print-plate-XXXXXX"_s));
        if (!plate->directory_->isValid())
            return {};
        plate->instances_ = exportPrintPlate(scene, visibility, plate->path(), scale, cancel);
    }
    plate->preparationMs_ = clock.nsecsElapsed() / 1e6;
    return plate->instances_ > 0 ? plate : nullptr;
}

QString PreparedPrintPlate::path() const
{
    return directory_ ? directory_->filePath(u"plate.3mf"_s) : QString{};
}

QJsonObject PreparedPrintPlate::modelRequest() const
{
    QJsonObject model{{u"instance_count"_s, qint64(instances_)}};
    if (sharedMemory_)
        model.insert(u"shared_mesh"_s, sharedMesh_);
    else
        model.insert(u"path"_s, u"plate.3mf"_s);
    return model;
}

bool ApiumSlicerCli::supportsSharedMesh(const Cancel &cancel) const
{
    return capabilities(executable, QFileInfo(executable).dir(), cancel).sharedMesh;
}

SlicerEstimate ApiumSlicerCli::estimate(const PreparedPrintPlate &plate, const PrintSettings &settings,
    const Cancel &cancel, const EstimateProgress &progress, bool background) const
{
    if (!validPrintSettings(settings) || (cancel && *cancel))
        return {};
    const auto filament = filamentPreset(settings);
    if (filament.isEmpty())
        return {};

    const QTemporaryDir temporary;
    if (!temporary.isValid())
        return {};
    const QDir directory(temporary.path());
    QElapsedTimer job, phaseClock;
    job.start();
    QStringList timings{version.isEmpty() ? executable : version + u"\n"_s + executable};
    timings.append(u"Transport: %1"_s.arg(plate.usesSharedMemory() ? u"Shared memory"_s : u"3MF"_s));
    timings.append(u"Viewer model preparation: %1 ms"_s.arg(plate.preparationMs(), 0, 'f', 2));
    std::optional<EstimatePhase> currentPhase;
    const auto finishPhase = [&] {
        if (currentPhase)
            recordTiming(timings, phaseNames[std::size_t(*currentPhase)], phaseClock.elapsed());
        currentPhase.reset();
    };
    const auto onProgress = [&](EstimatePhase phase, int percent) {
        if (currentPhase != phase) {
            finishPhase();
            currentPhase = phase;
            phaseClock.start();
        }
        if (progress)
            progress(phase, percent);
    };
    const auto support = capabilities(executable, directory, cancel);
    recordTiming(timings, u"CLI detection", job.elapsed());
    SlicerEstimate result;
    if (plate.usesSharedMemory() && !support.sharedMesh)
        result.errorCode = u"UNSUPPORTED_SHARED_MESH"_s;
    else if (support.json && (!cancel || !*cancel)) {
        result = estimateJson(executable, directory, plate, settings, filament, cancel, onProgress, timings, background);
        finishPhase();
    }
    if (!plate.usesSharedMemory() && (!support.json || result.errorCode == u"UNSUPPORTED_SCHEMA_VERSION"_s)) {
        result = {sliceLegacy(plate, settings, cancel, onProgress, timings, background), {}, {}};
        finishPhase();
    }
    recordTiming(timings, u"Total", job.elapsed());
    result.timings = timings.join(u'\n');
    qInfo().noquote() << "ApiumSlicer estimate timings\n" + result.timings;
    return result;
}

std::optional<SlicedPrint> ApiumSlicerCli::sliceLegacy(const PreparedPrintPlate &plate, const PrintSettings &settings,
    const Cancel &cancel, const EstimateProgress &progress, QStringList &timings, bool background) const
{
    if (!validPrintSettings(settings) || (cancel && *cancel))
        return {};
    const QTemporaryDir temporary;
    const QDir directory(temporary.path());
    if (!temporary.isValid() || !directory.mkdir(u"data"_s))
        return {};
    QElapsedTimer timer;
    timer.start();
    auto bundle = profileBundle;
#if defined(Q_OS_LINUX)
    if (bundle.isEmpty() && QFileInfo(executable).suffix().compare(u"AppImage"_s, Qt::CaseInsensitive) == 0) {
        const auto bundledProfile = u"usr/resources/profiles/Apium.ini"_s;
        if (!runSlicer(executable, directory, {u"--appimage-extract"_s, bundledProfile}, cancel, 15'000, {}, background))
            return {};
        bundle = directory.filePath(u"squashfs-root/"_s + bundledProfile);
    }
#endif
    const auto configPath = directory.filePath(u"settings.ini"_s);
    const auto config = slicingSettings(bundle, settings);
    if (!config || !writeSettings(configPath, *config))
        return {};

    if (cancel && *cancel)
        return {};
    recordTiming(timings, u"RC5 INI preparation", timer.restart());
    const auto output = directory.filePath(u"estimate.gcode"_s);
    // RC5 normally preserves 3MF placements. One copy explicitly runs its plate arranger.
    const QStringList arguments{u"--datadir"_s, directory.filePath(u"data"_s), u"--threads"_s, u"2"_s,
        u"--config-compatibility=enable_silent"_s, u"--load"_s, configPath, u"--duplicate"_s, u"1"_s,
        u"--export-gcode"_s, u"--output"_s, output, plate.path()};
    progress(EstimatePhase::LoadModel, -1);
    const bool finished = runSlicer(executable, directory, arguments, cancel, 600'000, progress, background);
    recordTiming(timings, u"Standard CLI", timer.restart());
    if (!finished || (cancel && *cancel))
        return {};
    progress(EstimatePhase::Finalize, -1);
    const auto result = readSlice(output, plate.instanceCount(), *config);
    recordTiming(timings, u"G-code statistics", timer.elapsed());
    return result;
}

}
