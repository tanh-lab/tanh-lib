// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>

#include <memory>
#include <vector>
namespace thl::inline THL_ABI_NAMESPACE::gui {
struct Bounds {
    int x, y, width, height;
};
class TANH_API Window {
public:
    static bool supported() noexcept;
    Window(Bounds, const std::string& title);
    ~Window();
    void* handle() const;
    void content(void* view);
    void visible(bool);
    void on_close(const std::function<void()>&);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
using Paths = std::vector<std::filesystem::path>;
struct FileRequest {
    void* parent = nullptr;
    std::string title;
    // Desktop open: initial directory. Desktop save: suggested destination.
    // On Android, iOS and Web, save exports a file already written here.
    std::filesystem::path path;
    bool save = false, multiple = false;
    std::vector<std::string> extensions;
};
#if THL_PLATFORM_ANDROID || THL_PLATFORM_EMSCRIPTEN
// Optional overrides for the built-in mobile and browser dialogs.
struct Dialogs {
    std::function<bool(FileRequest, std::function<void(Paths)>)> choose;
    std::function<bool(void*, std::string, std::string)> message;
};
TANH_API void set_dialogs(Dialogs);
#endif
// Call on the UI thread. False means no dialog was started. Cancellation returns an empty list.
TANH_API bool choose(const FileRequest&, std::function<void(Paths)>);
TANH_API bool message(void* parent, const std::string& title, const std::string& text);
#if THL_PLATFORM_ANDROID
TANH_API bool initialize_android_gui(JNIEnv* env, jobject activity);
#endif
#if THL_PLATFORM_EMSCRIPTEN
TANH_API void initialize_browser_gui();
#endif
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
