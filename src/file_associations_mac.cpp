#include "file_associations.hpp"

#include <CoreServices/CoreServices.h>

namespace apium {
namespace {

constexpr auto viewerBundleId = "org.apium.Viewer";

CFStringRef identifier(const QString &value)
{
    return CFStringCreateWithCharacters(kCFAllocatorDefault,
        reinterpret_cast<const UniChar *>(value.utf16()), value.size());
}

QString fromIdentifier(CFStringRef value)
{
    if (!value)
        return {};
    const auto length = CFStringGetLength(value);
    QString result(length, QChar());
    CFStringGetCharacters(value, CFRangeMake(0, length), reinterpret_cast<UniChar *>(result.data()));
    return result;
}

CFStringRef contentType(const QString &extension)
{
    if (!extension.startsWith(u'.'))
        return nullptr;
    const auto tag = identifier(extension.mid(1));
    if (!tag)
        return nullptr;
    const auto type = UTTypeCreatePreferredIdentifierForTag(kUTTagClassFilenameExtension, tag, kUTTypeData);
    CFRelease(tag);
    return type;
}

}

QString currentFileAssociation(const QString &extension)
{
    const auto type = contentType(extension);
    if (!type)
        return {};
    const auto handler = LSCopyDefaultRoleHandlerForContentType(type, kLSRolesViewer);
    const auto result = fromIdentifier(handler);
    if (handler)
        CFRelease(handler);
    CFRelease(type);
    return result;
}

QString fileAssociationGroup(const QString &extension)
{
    const auto type = contentType(extension);
    const auto result = fromIdentifier(type);
    if (type)
        CFRelease(type);
    return result;
}

bool fileAssociationRegistered(const QString &extension)
{
    return currentFileAssociation(extension) == QLatin1StringView(viewerBundleId);
}

bool setFileAssociationRegistered(const QString &extension, bool enabled,
                                  const QString &previous, QString *error)
{
    const auto type = contentType(extension);
    auto target = enabled ? QString::fromLatin1(viewerBundleId) : previous;
    if (!enabled && (target.isEmpty() || target == QLatin1StringView(viewerBundleId)) && type) {
        const auto handlers = LSCopyAllRoleHandlersForContentType(type, kLSRolesViewer);
        if (handlers) {
            for (CFIndex i = 0; i < CFArrayGetCount(handlers); ++i) {
                const auto candidate = fromIdentifier(static_cast<CFStringRef>(CFArrayGetValueAtIndex(handlers, i)));
                if (!candidate.isEmpty() && candidate != QLatin1StringView(viewerBundleId)) {
                    target = candidate;
                    break;
                }
            }
            CFRelease(handlers);
        }
    }
    if (target.isEmpty() || (!enabled && target == QLatin1StringView(viewerBundleId))) {
        if (type)
            CFRelease(type);
        if (error)
            *error = QStringLiteral("No previous default application is available");
        return false;
    }
    const auto bundle = identifier(target);
    if (!type || !bundle) {
        if (type)
            CFRelease(type);
        if (bundle)
            CFRelease(bundle);
        if (error)
            *error = QStringLiteral("The file type is unavailable");
        return false;
    }
    const auto status = LSSetDefaultRoleHandlerForContentType(type, kLSRolesViewer, bundle);
    CFRelease(type);
    CFRelease(bundle);
    if (status != noErr && error)
        *error = QStringLiteral("Launch Services error %1").arg(status);
    return status == noErr && currentFileAssociation(extension) == target;
}

}
