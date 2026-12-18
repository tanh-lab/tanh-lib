// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>

#include <functional>
#include <stdexcept>
#include <string>

namespace thl::inline THL_ABI_NAMESPACE::gui {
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
Window::~Window() = default;
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
