// SPDX-License-Identifier: Apache-2.0
#include <choc/gui/choc_WebView.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/webview/WebView.h>

#include <memory>
#include <string>
#include <utility>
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
