#include "file_associations.hpp"

#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <dispatch/dispatch.h>

namespace apium {
namespace {

constexpr auto viewerBundleId = "org.apium.Viewer";

UTType *contentType(const QString &extension)
{
    if (!extension.startsWith(u'.'))
        return nil;
    return [UTType typeWithFilenameExtension:extension.mid(1).toNSString() conformingToType:UTTypeData];
}

QString bundleId(NSURL *url)
{
    if (!url)
        return {};
    const auto identifier = [NSBundle bundleWithURL:url].bundleIdentifier;
    return identifier ? QString::fromNSString(identifier) : QString{};
}

}

QString currentFileAssociation(const QString &extension)
{
    const auto type = contentType(extension);
    return type ? bundleId([NSWorkspace.sharedWorkspace URLForApplicationToOpenContentType:type]) : QString{};
}

QString fileAssociationGroup(const QString &extension)
{
    const auto type = contentType(extension);
    return type ? QString::fromNSString(type.identifier) : QString{};
}

bool fileAssociationRegistered(const QString &extension)
{
    return currentFileAssociation(extension) == QLatin1StringView(viewerBundleId);
}

void setFileAssociationRegistered(const QString &extension, bool enabled, const QString &previous,
                                  const std::function<void(QString)> &completed)
{
    const auto type = contentType(extension);
    if (!type) {
        completed(QStringLiteral("The file type is unavailable"));
        return;
    }

    const auto workspace = NSWorkspace.sharedWorkspace;
    NSURL *target = nil;
    if (enabled) {
        target = NSBundle.mainBundle.bundleURL;
    } else {
        if (!previous.isEmpty() && previous != QLatin1StringView(viewerBundleId))
            target = [workspace URLForApplicationWithBundleIdentifier:previous.toNSString()];
        if (!target) {
            for (NSURL *candidate in [workspace URLsForApplicationsToOpenContentType:type]) {
                const auto identifier = bundleId(candidate);
                if (!identifier.isEmpty() && identifier != QLatin1StringView(viewerBundleId)) {
                    target = candidate;
                    break;
                }
            }
        }
    }
    if (!target) {
        completed(QStringLiteral("No previous default application is available"));
        return;
    }

    const auto finish = completed;
    [workspace setDefaultApplicationAtURL:target toOpenContentType:type completionHandler:^(NSError *error) {
        const auto message = error ? QString::fromNSString(error.localizedDescription) : QString{};
        dispatch_async(dispatch_get_main_queue(), ^{ finish(message); });
    }];
}

}
