#include "file_associations.hpp"
#include "windows_model_types.hpp"

#include <QCoreApplication>
#include <QDir>

#include <qt_windows.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace apium {
namespace {

constexpr auto userModelProgId = L"Apium3DViewer.Model";
constexpr auto capabilities = L"Software\\Apium\\Apium3DViewer\\Capabilities";

const WindowsModelType *modelType(const QString &extension)
{
    for (const auto &type : windowsModelTypes)
        if (extension.compare(QString::fromWCharArray(type.extension), Qt::CaseInsensitive) == 0)
            return &type;
    return nullptr;
}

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
    for (const auto prefix : {userModelProgId, installedModelProgId}) {
        const auto base = QString::fromWCharArray(prefix);
        if (handler.startsWith(base, Qt::CaseInsensitive)
            && (handler.size() == base.size() || modelType(handler.mid(base.size()))))
            return true;
    }
    return false;
}

bool fileAssociationRegistered(const QString &extension)
{
    const auto *type = modelType(extension);
    if (!type)
        return false;
    const auto id = QString::fromWCharArray(userModelProgId) + QString::fromWCharArray(type->extension);
    HKEY handle = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, reinterpret_cast<LPCWSTR>(extensionKey(extension).utf16()),
                      0, KEY_QUERY_VALUE, &handle) != ERROR_SUCCESS)
        return false;
    const bool registered = RegQueryValueExW(handle, reinterpret_cast<LPCWSTR>(id.utf16()),
                                             nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS
        || RegQueryValueExW(handle, userModelProgId, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(handle);
    return registered;
}

QString fileAssociationGroup(const QString &extension)
{
    const auto *type = modelType(extension);
    return type ? QString::fromWCharArray(type->extension) : QString{};
}

bool setFileAssociationRegistered(const QString &extension, bool enabled,
                                  const QString &, QString *error)
{
    const auto *type = modelType(extension);
    if (!type) {
        if (error)
            *error = QStringLiteral("Invalid file extension");
        return false;
    }
    const auto id = QString::fromWCharArray(userModelProgId) + QString::fromWCharArray(type->extension);
    const auto *idName = reinterpret_cast<LPCWSTR>(id.utf16());
    const auto extKey = extensionKey(extension);
    const auto capabilityKey = QString::fromWCharArray(capabilities) + QStringLiteral("\\FileAssociations");
    if (enabled) {
        const auto executable = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
        const auto classKey = QStringLiteral("Software\\Classes\\") + id;
        if (!writeValue(classKey, nullptr, QString::fromWCharArray(type->description), error)
            || !writeValue(classKey + QStringLiteral("\\shell\\open\\command"),
                           nullptr, QStringLiteral("\"%1\" \"%2\"").arg(executable, QStringLiteral("%1")), error)
            || !writeValue(classKey + QStringLiteral("\\DefaultIcon"), nullptr,
                           QStringLiteral("\"%1\",0").arg(executable), error)
            || !writeValue(QString::fromWCharArray(capabilities), L"ApplicationName",
                           QStringLiteral("Apium 3D Viewer"), error)
            || !writeValue(QString::fromWCharArray(capabilities), L"ApplicationDescription",
                           QStringLiteral("Inspect 3D models."), error)
            || !writeValue(QStringLiteral("Software\\RegisteredApplications"), L"Apium 3D Viewer",
                           QString::fromWCharArray(capabilities), error)
            || !writeValue(extKey, idName, QString(), error)
            || !writeValue(capabilityKey, type->extension, id, error)
            || !removeValue(extKey, userModelProgId, error))
            return false;
    } else if (!removeValue(extKey, idName, error)
               || !removeValue(extKey, userModelProgId, error)
               || !removeValue(capabilityKey, type->extension, error)) {
        return false;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

QString currentFileAssociation(const QString &extension)
{
    if (!modelType(extension))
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
