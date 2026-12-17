// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/webview/WebView.h>

#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#if defined(__APPLE__)
#include "../platform/AppleHandle.h"
#endif
#if THL_PLATFORM_MACOS
#import <AppKit/AppKit.h>
using NativeView = NSView;
#elif THL_PLATFORM_IOS
#import <UIKit/UIKit.h>
using NativeView = UIView;
#elif THL_PLATFORM_LINUX
#include <gtk/gtkx.h>
#endif
#if THL_PLATFORM_ANDROID || THL_PLATFORM_EMSCRIPTEN
namespace thl::inline THL_ABI_NAMESPACE::gui {
namespace {
std::function<AppView(WebOptions)> factory;
}
void set_view_factory(std::function<AppView(WebOptions)> f) {
    factory = std::move(f);
}
struct WebView::Impl {
    AppView m_view;
    ~Impl() {
        if (!m_view.close) { return; }
        try {
            m_view.close();
        } catch (...) {
            // A user-provided close callback cannot propagate through destruction.
            return;
        }
    }
};
WebView::WebView(WebOptions options) : m_impl(std::make_unique<Impl>()) {
    if (!factory) {
        throw std::logic_error("Initialize the platform WebView backend before creating a view");
    }
    m_impl->m_view = factory(std::move(options));
}
WebView::~WebView() = default;
void* WebView::handle() const {
    return m_impl->m_view.handle;
}
bool WebView::evaluate(const std::string& js) {
    return m_impl->m_view.evaluate && m_impl->m_view.evaluate(js);
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
#elif THL_PLATFORM_MACOS || THL_PLATFORM_LINUX || defined(_WIN32)
#include <choc/gui/choc_WebView.h>
namespace thl::inline THL_ABI_NAMESPACE::gui {
struct WebView::Impl {
    using Browser = choc::ui::WebView;
    Browser m_browser;
    explicit Impl(WebOptions options) : m_browser(make_options(std::move(options))) {}
    static Browser::Options make_options(WebOptions options) {
        Browser::Options result;
        if (options.fetch) {
            result.fetchResource =
                [fetch = std::move(options.fetch)](
                    const std::string& path) -> std::optional<Browser::Options::Resource> {
                if (auto r = fetch(path)) { return Browser::Options::Resource(r->bytes, r->mime); }
                return {};
            };
        }
        result.webviewIsReady = [bindings = std::move(options.bindings)](Browser& view) {
            for (auto& [name, fn] : bindings) {
                view.bind(name, [callback = fn](const auto& args) {
                    try {
                        return choc::json::parseValue(callback(choc::json::toString(args)));
                    } catch (...) { return choc::value::Value(); }
                });
            }
        };
        return result;
    }
};
WebView::WebView(WebOptions options) : m_impl(std::make_unique<Impl>(std::move(options))) {}
WebView::~WebView() = default;
void* WebView::handle() const {
    return m_impl->m_browser.getViewHandle();
}
bool WebView::evaluate(const std::string& js) {
    return m_impl->m_browser.evaluateJavascript(js);
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
#endif
#if !THL_PLATFORM_ANDROID && !THL_PLATFORM_EMSCRIPTEN
namespace thl::inline THL_ABI_NAMESPACE::gui {
bool attach_view(void* view, void* parent) {
    if (!view || !parent) { return false; }
#if defined(__APPLE__)
    auto* const v = platform::borrow_object<NativeView>(view);
    auto* const p = platform::borrow_object<NativeView>(parent);
    v.frame = p.bounds;
#if THL_PLATFORM_MACOS
    v.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
#else
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
#endif
    [p addSubview:v];
#elif defined(_WIN32)
    auto hwnd = static_cast<HWND>(view);
    SetWindowLongPtr(hwnd, GWL_STYLE, (GetWindowLongPtr(hwnd, GWL_STYLE) & ~WS_POPUP) | WS_CHILD);
    SetLastError(0);
    if (!SetParent(hwnd, static_cast<HWND>(parent)) && GetLastError()) { return false; }
#elif THL_PLATFORM_LINUX
    auto* plug = gtk_plug_new(reinterpret_cast<uintptr_t>(parent));
    gtk_container_add(GTK_CONTAINER(plug), GTK_WIDGET(view));
    gtk_widget_show_all(plug);
#else
    return false;
#endif
    return true;
}
void detach_view(void* view) {
    if (!view) { return; }
#if defined(__APPLE__)
    [platform::borrow_object<NativeView>(view) removeFromSuperview];
#elif defined(_WIN32)
    SetParent(static_cast<HWND>(view), nullptr);
#elif THL_PLATFORM_LINUX
    auto* parent = gtk_widget_get_parent(GTK_WIDGET(view));
    if (parent && GTK_IS_PLUG(parent)) {
        gtk_container_remove(GTK_CONTAINER(parent), GTK_WIDGET(view));
        gtk_widget_destroy(parent);
    }
#endif
}
void resize_view(void* view, unsigned width, unsigned height) {
    if (!view) { return; }
#if defined(__APPLE__)
    (platform::borrow_object<NativeView>(view)).frame = CGRectMake(0, 0, width, height);
#elif defined(_WIN32)
    MoveWindow(static_cast<HWND>(view), 0, 0, width, height, TRUE);
#elif THL_PLATFORM_LINUX
    gtk_widget_set_size_request(GTK_WIDGET(view), width, height);
#endif
}
void show_view(void* view, bool visible) {
    if (!view) { return; }
#if defined(__APPLE__)
    (platform::borrow_object<NativeView>(view)).hidden = !visible;
#elif defined(_WIN32)
    ShowWindow(static_cast<HWND>(view), visible ? SW_SHOW : SW_HIDE);
#elif THL_PLATFORM_LINUX
    gtk_widget_set_visible(GTK_WIDGET(view), visible);
#endif
}
void* dialog_parent(void* view) {
#if THL_PLATFORM_MACOS
    return (__bridge void*)(platform::borrow_object<NSView>(view)).window;
#elif THL_PLATFORM_IOS
    UIResponder* responder = platform::borrow_object<UIView>(view);
    while (responder && ![responder isKindOfClass:UIViewController.class]) {
        responder = responder.nextResponder;
    }
    return (__bridge void*)responder;
#elif THL_PLATFORM_LINUX
    return gtk_widget_get_toplevel(GTK_WIDGET(view));
#else
    return view;
#endif
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui

#endif
