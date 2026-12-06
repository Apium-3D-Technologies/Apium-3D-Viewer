#include "file_associations.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

#include <qt_windows.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace apium {
namespace {

constexpr auto progId = L"Apium3DViewer.Model";
constexpr auto capabilities = L"Software\\Apium\\Apium3DViewer\\Capabilities";

QString extensionKey(const QString &extension)
{
    return QStringLiteral("Software\\Classes\\") + extension + QStringLiteral("\\OpenWithProgids");
}

bool writeValue(const QString &key, const wchar_t *name, const QString &value, QString *error)
{
    HKEY handle = nullptr;
    auto result = RegCreateKeyExW(HKEY_CURRENT_USER, reinterpret_cast<LPCWSTR>(key.utf16()),
                                  0, nullptr, 0, KEY_SET_VALUE, nullptr, &handle, nullptr);
    if (result == ERROR_SUCCESS) {
        result = RegSetValueExW(handle, name, 0, REG_SZ,
            reinterpret_cast<const BYTE *>(value.utf16()), DWORD((value.size() + 1) * sizeof(char16_t)));
        RegCloseKey(handle);
    }
    if (result != ERROR_SUCCESS && error)
        *error = QStringLiteral("Windows registry error %1").arg(result);
    return result == ERROR_SUCCESS;
}

bool removeValue(const QString &key, const wchar_t *name, QString *error)
{
    HKEY handle = nullptr;
    auto result = RegOpenKeyExW(HKEY_CURRENT_USER, reinterpret_cast<LPCWSTR>(key.utf16()),
                                0, KEY_SET_VALUE, &handle);
    if (result == ERROR_FILE_NOT_FOUND)
        return true;
    if (result == ERROR_SUCCESS) {
        result = RegDeleteValueW(handle, name);
        RegCloseKey(handle);
    }
    if (result == ERROR_FILE_NOT_FOUND)
        return true;
    if (result != ERROR_SUCCESS && error)
        *error = QStringLiteral("Windows registry error %1").arg(result);
    return result == ERROR_SUCCESS;
}

bool validExtension(const QString &extension)
{
    if (extension.size() < 2 || extension.front() != u'.')
        return false;
    for (const auto character : extension.mid(1))
        if (!character.isLetterOrNumber())
            return false;
    return true;
}

}

bool installerFileAssociationsRegistered()
{
    wchar_t path[256]{};
    DWORD size = sizeof(path);
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\RegisteredApplications", L"Apium 3D Viewer",
                        RRF_RT_REG_SZ, nullptr, path, &size) == ERROR_SUCCESS
        && QString::fromWCharArray(path) == QString::fromWCharArray(capabilities);
}

bool isViewerFileAssociation(const QString &handler)
{
    return handler.compare(QString::fromWCharArray(progId), Qt::CaseInsensitive) == 0
        || handler.compare(QLatin1StringView("Apium3DViewer.InstalledModel"), Qt::CaseInsensitive) == 0;
}

bool fileAssociationRegistered(const QString &extension)
{
    if (!validExtension(extension))
        return false;
    HKEY handle = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, reinterpret_cast<LPCWSTR>(extensionKey(extension).utf16()),
                      0, KEY_QUERY_VALUE, &handle) != ERROR_SUCCESS)
        return false;
    const auto result = RegQueryValueExW(handle, progId, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(handle);
    return result == ERROR_SUCCESS;
}

QString fileAssociationGroup(const QString &extension)
{
    return validExtension(extension) ? extension : QString{};
}

bool setFileAssociationRegistered(const QString &extension, bool enabled,
                                  const QString &, QString *error)
{
    if (!validExtension(extension)) {
        if (error)
            *error = QStringLiteral("Invalid file extension");
        return false;
    }
    const auto extKey = extensionKey(extension);
    const auto capabilityKey = QString::fromWCharArray(capabilities) + QStringLiteral("\\FileAssociations");
    if (enabled) {
        const auto executable = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
        if (!writeValue(QStringLiteral("Software\\Classes\\Apium3DViewer.Model"), nullptr,
                        QStringLiteral("Apium 3D model"), error)
            || !writeValue(QStringLiteral("Software\\Classes\\Apium3DViewer.Model\\shell\\open\\command"),
                           nullptr, QStringLiteral("\"%1\" \"%2\"").arg(executable, QStringLiteral("%1")), error)
            || !writeValue(QStringLiteral("Software\\Classes\\Apium3DViewer.Model\\DefaultIcon"), nullptr,
                           executable + QStringLiteral(",0"), error)
            || !writeValue(QString::fromWCharArray(capabilities), L"ApplicationName",
                           QStringLiteral("Apium 3D Viewer"), error)
            || !writeValue(QString::fromWCharArray(capabilities), L"ApplicationDescription",
                           QStringLiteral("Inspect 3D models."), error)
            || !writeValue(QStringLiteral("Software\\RegisteredApplications"), L"Apium 3D Viewer",
                           QString::fromWCharArray(capabilities), error)
            || !writeValue(extKey, progId, QString(), error)
            || !writeValue(capabilityKey, reinterpret_cast<LPCWSTR>(extension.utf16()),
                           QString::fromWCharArray(progId), error))
            return false;
    } else if (!removeValue(extKey, progId, error)
               || !removeValue(capabilityKey, reinterpret_cast<LPCWSTR>(extension.utf16()), error)) {
        return false;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

QString currentFileAssociation(const QString &extension)
{
    if (!validExtension(extension))
        return {};
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IApplicationAssociationRegistration *registration = nullptr;
    const auto created = CoCreateInstance(CLSID_ApplicationAssociationRegistration, nullptr,
        CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&registration));
    LPWSTR current = nullptr;
    QString result;
    if (SUCCEEDED(created)) {
        if (SUCCEEDED(registration->QueryCurrentDefault(
                reinterpret_cast<LPCWSTR>(extension.utf16()), AT_FILEEXTENSION, AL_EFFECTIVE, &current)) && current)
            result = QString::fromWCharArray(current);
        CoTaskMemFree(current);
        registration->Release();
    }
    if (SUCCEEDED(initialized))
        CoUninitialize();
    return result;
}

}
