// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>
#include <utility>
#include "Paths.h"
#if THL_PLATFORM_MACOS
#import <AppKit/AppKit.h>
#elif THL_PLATFORM_IOS
#import <Foundation/Foundation.h>
#endif

namespace thl::inline THL_ABI_NAMESPACE::platform {
namespace fs = std::filesystem;
fs::path directory(Directory d) {
    if (d == Directory::Temporary) { return temporary_directory(); }
    if (d == Directory::Home) { return NSHomeDirectory().fileSystemRepresentation; }
#if THL_PLATFORM_IOS
    if (d != Directory::ApplicationData) { return {}; }
#endif
    const auto type = d == Directory::Music     ? NSMusicDirectory
                      : d == Directory::Desktop ? NSDesktopDirectory
                                                : NSApplicationSupportDirectory;
    auto* const url = [[NSFileManager defaultManager] URLsForDirectory:type
                                                             inDomains:NSUserDomainMask]
                          .firstObject;
    if (url) { return url.fileSystemRepresentation; }
    return {};
}
fs::path shared_container(const std::string& identifier) {
    NSString* const group = [NSString stringWithUTF8String:identifier.c_str()];
    if (!group) { return {}; }
    NSURL* const url =
        [[NSFileManager defaultManager] containerURLForSecurityApplicationGroupIdentifier:group];
    if (url) { return url.fileSystemRepresentation; }
    return {};
}
bool reveal(const fs::path& path) {
    if (path.empty()) { return false; }
#if THL_PLATFORM_MACOS
    NSString* const name = [NSString stringWithUTF8String:path.c_str()];
    return name && [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:name]];
#else
    return false;
#endif
}
void initialize_ui() {}
bool post(Task task, unsigned delay_ms) {
    if (!task) { return false; }
    // Transfer ownership to the asynchronous block, as on other platforms.
    const auto callback = std::move(task);
    dispatch_after(
        dispatch_time(DISPATCH_TIME_NOW,
                      static_cast<int64_t>(delay_ms) * static_cast<int64_t>(NSEC_PER_MSEC)),
        dispatch_get_main_queue(),
        ^{ callback(); });
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
