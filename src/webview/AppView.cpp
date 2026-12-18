// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/webview/WebView.h>

#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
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
