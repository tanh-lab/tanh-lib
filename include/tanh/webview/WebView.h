// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>

#include <optional>
namespace thl::inline THL_ABI_NAMESPACE::gui {
struct Resource {
    std::string bytes, mime;
};
// Android invokes fetch on WebView resource threads. Capture owned, immutable
// data. A request already in flight can complete after the view is closed.
using Fetch = std::function<std::optional<Resource>(const std::string&)>;
using Binding = std::function<std::string(std::string_view)>;
struct WebOptions {
    Fetch fetch;
    std::vector<std::pair<std::string, Binding>> bindings;
};
#if THL_PLATFORM_ANDROID || THL_PLATFORM_EMSCRIPTEN
// Optional custom surface for Java WebView or DOM hosts.
struct AppView {
    void* handle;
    std::function<bool(const std::string&)> evaluate;
    std::function<void()> close;
};
TANH_API void set_view_factory(std::function<AppView(WebOptions)>);
#endif
class TANH_API WebView {
public:
    explicit WebView(WebOptions);
    ~WebView();
    void* handle() const;
    bool evaluate(const std::string&);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
// The host retains ownership of its parent. Detach before destroying the view.
// Android takes a ViewGroup jobject. The browser takes a UTF-8 CSS selector.
TANH_API bool attach_view(void* view, void* parent);
TANH_API void detach_view(void* view);
TANH_API void resize_view(void* view, unsigned width, unsigned height);
TANH_API void show_view(void* view, bool visible);
TANH_API void* dialog_parent(void* view);
#if THL_PLATFORM_ANDROID
TANH_API bool initialize_android_webview(JNIEnv* env, jobject activity);
#endif
#if THL_PLATFORM_EMSCRIPTEN
TANH_API void initialize_browser_webview();
#endif
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
