// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#if THL_PLATFORM_LINUX
#include <gtk/gtk.h>
#endif
#include <choc/gui/choc_DesktopWindow.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>

#include <functional>
#include <memory>
#include <string>

namespace thl::inline THL_ABI_NAMESPACE::gui {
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
Window::~Window() = default;
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
