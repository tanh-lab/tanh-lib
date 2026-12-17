// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>

#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#if defined(__APPLE__)
#include "../platform/AppleHandle.h"
#endif
#if THL_PLATFORM_MACOS
#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#elif THL_PLATFORM_IOS
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <objc/runtime.h>
@interface THLFileDelegate : NSObject <UIDocumentPickerDelegate>
@property(nonatomic, copy) void (^finish)(NSArray<NSURL*>*);
@end
@implementation THLFileDelegate
- (void)documentPicker:(UIDocumentPickerViewController*)picker
    didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    self.finish(urls);
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)picker {
    self.finish(@[]);
}
@end
#elif defined(_WIN32)
// clang-format off
#include <windows.h>
#include <commdlg.h>
// clang-format on
#elif THL_PLATFORM_LINUX
#include <gtk/gtk.h>
#endif
#if THL_PLATFORM_MACOS || THL_PLATFORM_LINUX || defined(_WIN32)
#define THL_DESKTOP_WINDOW 1
#include <choc/gui/choc_DesktopWindow.h>
#endif
namespace thl::inline THL_ABI_NAMESPACE::gui {
#if THL_DESKTOP_WINDOW
struct Window::Impl {
    choc::ui::DesktopWindow m_window;
    explicit Impl(Bounds b)
        : m_window({.x = b.x, .y = b.y, .width = b.width, .height = b.height}) {}
};
bool Window::supported() noexcept {
    return true;
}
Window::Window(Bounds b, const std::string& title) : m_impl(std::make_unique<Impl>(b)) {
    m_impl->m_window.setWindowTitle(title);
}
void* Window::handle() const {
    return m_impl->m_window.getWindowHandle();
}
void Window::content(void* view) {
    m_impl->m_window.setContent(view);
}
void Window::visible(bool show) {
    m_impl->m_window.setVisible(show);
}
void Window::on_close(const std::function<void()>& fn) {
    m_impl->m_window.windowClosed = fn;
}
#else
struct Window::Impl {};
bool Window::supported() noexcept {
    return false;
}
Window::Window(Bounds, const std::string&) {
    throw std::runtime_error("No desktop window on this platform");
}
void* Window::handle() const {
    return nullptr;
}
void Window::content(void*) {}
void Window::visible(bool) {}
void Window::on_close(const std::function<void()>&) {}
#endif
Window::~Window() = default;
#if defined(__APPLE__)
namespace {
NSString* string(const std::string& value) {
    return [NSString stringWithUTF8String:value.c_str()] ?: @"";
}
}  // namespace
#endif
#if THL_PLATFORM_ANDROID || THL_PLATFORM_EMSCRIPTEN
namespace {
Dialogs dialogs;
}
void set_dialogs(Dialogs d) {
    dialogs = std::move(d);
}
#endif
bool choose(const FileRequest& r, std::function<void(Paths)> done) {
    if (!done || (r.save && r.multiple)) { return false; }
#if defined(__APPLE__)
    NSMutableArray<UTType*>* const types = [NSMutableArray array];
    for (const auto& ext : r.extensions) {
        if (auto* const type = [UTType typeWithFilenameExtension:string(ext)]) {
            [types addObject:type];
        }
    }
    const auto callback = std::move(done);
    const auto finish = ^(NSArray<NSURL*>* urls) {
        Paths files;
        for (NSURL* url in urls) {
            if (url.fileURL) { files.emplace_back(url.fileSystemRepresentation); }
        }
        callback(std::move(files));
    };
#if THL_PLATFORM_MACOS
    NSSavePanel* const panel = r.save ? [NSSavePanel savePanel] : [NSOpenPanel openPanel];
    if (!r.save) { ((NSOpenPanel*)panel).allowsMultipleSelection = r.multiple; }
    panel.title = string(r.title);
    if (types.count) { panel.allowedContentTypes = types; }
    if (!r.path.empty()) {
        panel.directoryURL = [NSURL fileURLWithPath:string(r.save ? r.path.parent_path() : r.path)];
        if (r.save) { panel.nameFieldStringValue = string(r.path.filename()); }
    }
    const bool save = r.save;
    const auto complete = ^(NSModalResponse result) {
        if (result != NSModalResponseOK) {
            finish(@[]);
        } else if (save) {
            NSURL* const url = panel.URL;
            finish(url ? @[url] : @[]);
        } else {
            finish(((NSOpenPanel*)panel).URLs);
        }
    };
    if (r.parent) {
        [panel beginSheetModalForWindow:platform::borrow_object<NSWindow>(r.parent)
                      completionHandler:complete];
    } else {
        [panel beginWithCompletionHandler:complete];
    }
#else
    if (!r.parent || (r.save && r.path.empty())) { return false; }
    if (!types.count) { [types addObject:UTTypeData]; }
    UIDocumentPickerViewController* picker =
        r.save
            ? [[UIDocumentPickerViewController alloc]
                  initForExportingURLs:@[[NSURL fileURLWithPath:string(r.path)]]
                                asCopy:YES]
            : [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:YES];
    picker.allowsMultipleSelection = r.multiple;
    auto* delegate = [THLFileDelegate new];
    delegate.finish = finish;
    objc_setAssociatedObject(picker,
                             @selector(delegate),
                             delegate,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    picker.delegate = delegate;
    [platform::borrow_object<UIViewController>(r.parent) presentViewController:picker
                                                                      animated:YES
                                                                    completion:nil];
#endif
    return true;
#elif defined(_WIN32)
    return platform::post([r, done = std::move(done)] {
        std::vector<wchar_t> buf(65536);
        auto title = std::filesystem::u8path(r.title).wstring();
        auto path = r.save ? r.path.parent_path() : r.path;
        if (r.save) { wcsncpy_s(buf.data(), buf.size(), r.path.filename().c_str(), _TRUNCATE); }
        OPENFILENAMEW dialog{sizeof(OPENFILENAMEW)};
        dialog.hwndOwner = static_cast<HWND>(r.parent);
        dialog.lpstrTitle = title.c_str();
        dialog.lpstrInitialDir = path.c_str();
        dialog.lpstrFile = buf.data();
        dialog.nMaxFile = DWORD(buf.size());
        dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR |
                       (r.save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST) |
                       (r.multiple ? OFN_ALLOWMULTISELECT : 0);
        std::wstring filter;
        for (auto& ext : r.extensions) {
            if (!filter.empty()) { filter += L";"; }
            filter += L"*." + std::filesystem::u8path(ext).wstring();
        }
        if (!filter.empty()) {
            filter += L'\0';
            filter += filter;
            dialog.lpstrFilter = filter.c_str();
        }
        Paths files;
        if (r.save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog)) {
            std::filesystem::path first = buf.data();
            auto* next = buf.data() + first.native().size() + 1;
            if (!r.multiple || !*next) {
                files.push_back(first);
            } else {
                while (*next) {
                    files.push_back(first / next);
                    next += wcslen(next) + 1;
                }
            }
        }
        done(std::move(files));
    });
#elif THL_PLATFORM_LINUX
    return platform::post([r, done = std::move(done)] {
        auto* dialog = gtk_file_chooser_dialog_new(
            r.title.c_str(),
            static_cast<GtkWindow*>(r.parent),
            r.save ? GTK_FILE_CHOOSER_ACTION_SAVE : GTK_FILE_CHOOSER_ACTION_OPEN,
            "Cancel",
            GTK_RESPONSE_CANCEL,
            r.save ? "Save" : "Open",
            GTK_RESPONSE_ACCEPT,
            nullptr);
        auto* chooser = GTK_FILE_CHOOSER(dialog);
        gtk_file_chooser_set_select_multiple(chooser, r.multiple);
        if (!r.path.empty()) {
            gtk_file_chooser_set_current_folder(chooser,
                                                (r.save ? r.path.parent_path() : r.path).c_str());
        }
        if (r.save) {
            gtk_file_chooser_set_do_overwrite_confirmation(chooser, true);
            gtk_file_chooser_set_current_name(chooser, r.path.filename().c_str());
        }
        if (!r.extensions.empty()) {
            auto* filter = gtk_file_filter_new();
            for (auto& ext : r.extensions) {
                gtk_file_filter_add_pattern(filter, ("*." + ext).c_str());
            }
            gtk_file_chooser_add_filter(chooser, filter);
        }
        Paths files;
        if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
            auto* names = gtk_file_chooser_get_filenames(chooser);
            for (auto* item = names; item; item = item->next) {
                files.emplace_back(static_cast<char*>(item->data));
            }
            g_slist_free_full(names, g_free);
        }
        gtk_widget_destroy(dialog);
        done(std::move(files));
    });
#elif THL_PLATFORM_ANDROID || THL_PLATFORM_EMSCRIPTEN
    return dialogs.choose && dialogs.choose(r, std::move(done));
#else
    return false;
#endif
}
bool message(void* parent, const std::string& title, const std::string& text) {
#if THL_PLATFORM_MACOS
    auto* const alert = [NSAlert new];
    alert.messageText = string(title);
    alert.informativeText = string(text);
    if (parent) {
        [alert beginSheetModalForWindow:platform::borrow_object<NSWindow>(parent)
                      completionHandler:nil];
    } else {
        [alert runModal];
    }
#elif THL_PLATFORM_IOS
    if (!parent) { return false; }
    auto* const alert = [UIAlertController alertControllerWithTitle:string(title)
                                                            message:string(text)
                                                     preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"OK"
                                              style:UIAlertActionStyleDefault
                                            handler:nil]];
    [platform::borrow_object<UIViewController>(parent) presentViewController:alert
                                                                    animated:YES
                                                                  completion:nil];
#elif defined(_WIN32)
    MessageBoxW(static_cast<HWND>(parent),
                std::filesystem::u8path(text).c_str(),
                std::filesystem::u8path(title).c_str(),
                MB_OK);
#elif THL_PLATFORM_LINUX
    auto* d = gtk_message_dialog_new(static_cast<GtkWindow*>(parent),
                                     GTK_DIALOG_MODAL,
                                     GTK_MESSAGE_INFO,
                                     GTK_BUTTONS_OK,
                                     "%s",
                                     text.c_str());
    gtk_window_set_title(GTK_WINDOW(d), title.c_str());
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
#elif THL_PLATFORM_ANDROID || THL_PLATFORM_EMSCRIPTEN
    return dialogs.message && dialogs.message(parent, title, text);
#else
    return false;
#endif
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
