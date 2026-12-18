// SPDX-License-Identifier: Apache-2.0
#include <tanh/webview/WebView.h>

#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>
#if THL_PLATFORM_MACOS
#import <AppKit/AppKit.h>
#elif THL_PLATFORM_LINUX
#include <gtk/gtk.h>
#elif defined(_WIN32)
#include <windows.h>
#elif THL_PLATFORM_EMSCRIPTEN
#include <emscripten/emscripten.h>
#endif
namespace {
namespace gui = thl::gui;
namespace platform = thl::platform;
void check(bool value) {
    if (!value) { throw std::runtime_error("UI lifecycle check failed"); }
}
bool loaded = false;
int ticks = 0;
platform::Timer repeating;
std::unique_ptr<gui::WebView> browser;
void begin() {
    check(!platform::post({}));
    check(!repeating.start(0, [] {}));
    check(!gui::choose({}, {}));
    gui::FileRequest invalid;
    invalid.save = true;
    invalid.multiple = true;
    check(!gui::choose(invalid, [](auto) { throw std::runtime_error("unexpected callback"); }));
    platform::Timer destroyed;
    check(destroyed.start(1, [] { throw std::runtime_error("destroyed timer fired"); }));
    check(repeating.start(1, [] { throw std::runtime_error("stale timer fired"); }));
    check(repeating.start(10, [] {
        if (++ticks == 2) {
            check(repeating.start(5, [] {
                ++ticks;
                repeating.stop();
            }));
        }
    }));
    gui::WebOptions options;
    options.fetch = [](const std::string& path) -> std::optional<gui::Resource> {
        if (path == "/") {
            return gui::Resource{
                "<!doctype html><html><head></head><body><script "
                "src='/test.js'></script></body></html>",
                "text/html"};
        }
        if (path == "/test.js") {
            return gui::Resource{"echoValue(42).then(v=>finishTest(v))", "text/javascript"};
        }
        return {};
    };
    options.bindings.emplace_back("echoValue", [](std::string_view args) {
        return args == "[42]" ? "42" : "0";
    });
    options.bindings.emplace_back("finishTest", [](std::string_view args) {
        loaded = args == "[42]";
        return "null";
    });
    browser = std::make_unique<gui::WebView>(std::move(options));
}
#if THL_PLATFORM_MACOS || THL_PLATFORM_LINUX
void test_picker(void* parent, bool save) {
    gui::FileRequest request;
    request.parent = parent;
    request.title = "tanh-lib cancellation test";
    request.save = save;
    request.multiple = !save;
    request.extensions = {"wav"};
    if (save) { request.path = platform::directory(platform::Directory::Temporary) / "test.wav"; }
    int calls = 0;
    bool empty = false;
    platform::Timer cancel;
    check(cancel.start(100, [&] {
#if THL_PLATFORM_MACOS
        auto* sheet = ((__bridge NSWindow*)parent).attachedSheet;
        if ([sheet isKindOfClass:NSSavePanel.class]) [(NSSavePanel*)sheet cancel:nil];
#else
        auto* windows=gtk_window_list_toplevels();
        for(auto* item=windows;item;item=item->next){
            auto* dialog=GTK_WINDOW(item->data);
            if(GTK_IS_FILE_CHOOSER(dialog)&&gtk_window_get_transient_for(dialog)==parent)
                gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);
        }
        g_list_free(windows);
#endif
    }));
    check(gui::choose(request, [&](gui::Paths files) {
        ++calls;
        empty = files.empty();
    }));
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!calls && std::chrono::steady_clock::now() < deadline) {
#if THL_PLATFORM_MACOS
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.01]];
#else
        g_main_context_iteration(nullptr, false);
#endif
    }
    cancel.stop();
    check(calls == 1 && empty);
}
#endif
void finish() {
    check(loaded && ticks == 3 && !repeating.running());
    browser.reset();
    std::puts("UI lifecycle passed");
}
}  // namespace
int main() {
#if THL_PLATFORM_EMSCRIPTEN
    gui::initialize_browser_webview();
    begin();
    EM_ASM({
        const host = document.createElement("section");
        document.body.appendChild(host);
    });
    char selector[] = "section";
    check(gui::attach_view(browser->handle(), selector));
    gui::resize_view(browser->handle(), 320, 200);
    static platform::Timer poll;
    static auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    check(poll.start(25, [] {
        if ((!loaded || ticks < 3) && std::chrono::steady_clock::now() < deadline) { return; }
        poll.stop();
        std::printf("WebView loaded=%d, timer ticks=%d\n", int(loaded), ticks);
        finish();
        EM_ASM({ document.body.textContent = "UI lifecycle passed"; });
    }));
    emscripten_exit_with_live_runtime();
#else
#if THL_PLATFORM_MACOS
    @autoreleasepool {
        [NSApplication sharedApplication];
#elif THL_PLATFORM_LINUX
    gtk_init(nullptr, nullptr);
#endif
        platform::initialize_ui();
        check(!platform::directory(platform::Directory::Home).empty());
        {
            gui::Window first({0, 0, 320, 200}, "First");
            gui::Window second({0, 0, 320, 200}, "Second");
            check(first.handle() && second.handle() && first.handle() != second.handle());
            second.visible(false);
            begin();
            bool attached = false;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
            while (std::chrono::steady_clock::now() < deadline &&
                   (!loaded || ticks < 3 || !attached)) {
                if (!attached && browser->handle()) {
                    first.content(browser->handle());
                    attached = true;
                }
#if THL_PLATFORM_MACOS
                [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.01]];
#elif THL_PLATFORM_LINUX
            while (gtk_events_pending()) { gtk_main_iteration(); }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
#elif defined(_WIN32)
            MSG msg;
            while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
            }
            Sleep(2);
#endif
            }
            check(attached);
#if THL_PLATFORM_MACOS || THL_PLATFORM_LINUX
            test_picker(first.handle(), false);
            test_picker(first.handle(), true);
#endif
            first.visible(false);
        }
        finish();
#if THL_PLATFORM_MACOS
    }
#endif
#endif
}
