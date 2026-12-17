// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#if THL_PLATFORM_MACOS
#import <AppKit/AppKit.h>
#elif THL_PLATFORM_IOS
#import <Foundation/Foundation.h>
#elif defined(_WIN32)
// clang-format off
#include <windows.h>
#include <shlobj.h>
// clang-format on
#elif THL_PLATFORM_LINUX
#include <gio/gio.h>
#endif
#if THL_PLATFORM_LINUX || defined(_WIN32)
#include <choc/gui/choc_MessageLoop.h>
#endif
namespace thl::inline THL_ABI_NAMESPACE::platform {
namespace fs = std::filesystem;
#if THL_PLATFORM_ANDROID || THL_PLATFORM_EMSCRIPTEN
namespace {
AppServices services;
}
void initialize_ui(AppServices s) {
    services = std::move(s);
}
#endif
fs::path directory(Directory d) {
#if THL_PLATFORM_ANDROID || THL_PLATFORM_EMSCRIPTEN
    if (services.directory) { return services.directory(d); }
#endif
    if (d == Directory::Temporary) {
        std::error_code ec;
        return fs::temp_directory_path(ec);
    }
#if defined(__APPLE__)
    if (d == Directory::Home) { return NSHomeDirectory().fileSystemRepresentation; }
#if THL_PLATFORM_IOS
    if (d != Directory::ApplicationData) { return {}; }
#endif
    const auto type = d == Directory::Music     ? NSMusicDirectory
                      : d == Directory::Desktop ? NSDesktopDirectory
                                                : NSApplicationSupportDirectory;
    auto* const url =
        [[NSFileManager defaultManager] URLsForDirectory:type inDomains:NSUserDomainMask]
            .firstObject;
    if (url) { return url.fileSystemRepresentation; }
#elif defined(_WIN32)
    PWSTR path = nullptr;
    auto& id = d == Directory::Home      ? FOLDERID_Profile
               : d == Directory::Music   ? FOLDERID_Music
               : d == Directory::Desktop ? FOLDERID_Desktop
                                         : FOLDERID_RoamingAppData;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path))) {
        fs::path result(path);
        CoTaskMemFree(path);
        return result;
    }
#elif THL_PLATFORM_LINUX
    if (d == Directory::ApplicationData) { return g_get_user_data_dir(); }
    if (d == Directory::Home) { return g_get_home_dir(); }
    if (auto* path = g_get_user_special_dir(d == Directory::Desktop ? G_USER_DIRECTORY_DESKTOP
                                                                    : G_USER_DIRECTORY_MUSIC)) {
        return path;
    }
#else
    if (d == Directory::Home) {
        if (auto* home = std::getenv("HOME")) { return home; }
    }
#endif
    return {};
}
fs::path shared_container(const std::string& identifier) {
#if defined(__APPLE__)
    NSString* const group = [NSString stringWithUTF8String:identifier.c_str()];
    if (!group) { return {}; }
    NSURL* const url =
        [[NSFileManager defaultManager] containerURLForSecurityApplicationGroupIdentifier:group];
    if (url) { return url.fileSystemRepresentation; }
#else
    (void)identifier;
#endif
    return {};
}
bool reveal(const fs::path& path) {
    if (path.empty()) { return false; }
#if THL_PLATFORM_MACOS
    NSString* const name = [NSString stringWithUTF8String:path.c_str()];
    return name && [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:name]];
#elif defined(_WIN32)
    return reinterpret_cast<intptr_t>(
               ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOW)) > 32;
#elif THL_PLATFORM_LINUX
    auto* uri = g_filename_to_uri(path.c_str(), nullptr, nullptr);
    if (!uri) { return false; }
    bool ok = g_app_info_launch_default_for_uri(uri, nullptr, nullptr);
    g_free(uri);
    return ok;
#else
    return false;
#endif
}
#if !THL_PLATFORM_ANDROID && !THL_PLATFORM_EMSCRIPTEN
void initialize_ui() {
#if THL_PLATFORM_LINUX || defined(_WIN32)
    choc::messageloop::initialise();
#endif
}
#endif
bool post(Task task, unsigned delay_ms) {
    if (!task) { return false; }
#if defined(__APPLE__)
    // Transfer ownership to the asynchronous block, as on other platforms.
    const auto callback = std::move(task);
    dispatch_after(
        dispatch_time(DISPATCH_TIME_NOW,
                      static_cast<int64_t>(delay_ms) * static_cast<int64_t>(NSEC_PER_MSEC)),
        dispatch_get_main_queue(),
        ^{ callback(); });
#elif THL_PLATFORM_LINUX || defined(_WIN32)
    choc::messageloop::postMessage([delay_ms, task = std::move(task)]() mutable {
        if (delay_ms) {
            choc::messageloop::setTimeout(delay_ms, std::move(task));
        } else {
            task();
        }
    });
#elif THL_PLATFORM_ANDROID || THL_PLATFORM_EMSCRIPTEN
    return services.post && services.post(std::move(task), delay_ms);
#else
    return false;
#endif
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
