// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>

#if THL_PLATFORM_ANDROID
#include <jni.h>
#endif
#include <filesystem>
#include <functional>
#include <memory>
namespace thl::inline THL_ABI_NAMESPACE::platform {
enum class Directory { Home, ApplicationData, Music, Desktop, Temporary };
// Empty if unavailable. Does not create directories.
TANH_API std::filesystem::path directory(Directory);
TANH_API std::filesystem::path shared_container(const std::string& identifier);
TANH_API bool reveal(const std::filesystem::path&);
using Task = std::function<void()>;
#if THL_PLATFORM_ANDROID || THL_PLATFORM_EMSCRIPTEN
// Install once during app startup, before starting worker threads. The app owns the
// Activity/browser event loop and provides storage roots in its accessible filesystem.
struct AppServices {
    std::function<std::filesystem::path(Directory)> directory;
    std::function<bool(Task, unsigned)> post;
};
TANH_API void initialize_ui(AppServices);
#else
TANH_API void initialize_ui();
#endif
TANH_API bool post(Task task, unsigned delay_ms = 0);
/// Construct, start, stop and destroy on the UI thread. The next interval starts
/// after the callback returns. Stopping or restarting inside the callback is safe.
class TANH_API Timer {
public:
    Timer();
    ~Timer();
    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;
    bool start(unsigned interval_ms, Task);
    void stop() noexcept;
    [[nodiscard]] bool running() const noexcept;

private:
    struct State;
    std::shared_ptr<State> m_state;
};
#if THL_PLATFORM_ANDROID
TANH_API bool initialize_android(JNIEnv* env, jobject activity);
#endif
#if THL_PLATFORM_EMSCRIPTEN
TANH_API void initialize_browser();
#endif
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
