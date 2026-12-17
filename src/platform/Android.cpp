// SPDX-License-Identifier: Apache-2.0
#include "Android.h"

#include <jni.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <utility>

#include "tanh/core/AbiNamespace.h"
#include "tanh/platform/Platform.h"
namespace thl::inline THL_ABI_NAMESPACE::platform {
namespace {
android::Bridge bridge;
android::Registry<Task> tasks;
void tick(JNIEnv*, jclass, jlong id) {
    if (auto const task = tasks.get(id, true)) { task(); }
}
bool enqueue(Task task, unsigned delay) {
    android::Call call(bridge);
    if (!call.env || delay > INT32_MAX) { return false; }
    auto const id = tasks.insert(std::move(task));
    auto const ok = call.env->CallStaticBooleanMethod(bridge.type,
                                                      call.method("post", "(JI)Z"),
                                                      id,
                                                      static_cast<jint>(delay));
    if (!call.failed() && ok) { return true; }
    tasks.get(id, true);
    return false;
}
}  // namespace
bool initialize_android(JNIEnv* env, jobject activity) {
    std::array methods{JNINativeMethod{.name = "tick",
                                       .signature = "(J)V",
                                       .fnPtr = reinterpret_cast<void*>(tick)}};
    if (!env || !activity || !bridge.bind(env, methods.data(), methods.size())) { return false; }
    android::Call call(bridge);
    if (!call.env) { return false; }
    const auto init = call.method("init", "(Landroid/app/Activity;)[Ljava/lang/String;");
    if (call.failed() || !init) { return false; }
    auto paths =
        static_cast<jobjectArray>(call.env->CallStaticObjectMethod(bridge.type, init, activity));
    if (call.failed() || !paths) { return false; }
    // init refreshes the weak Activity on recreation. Publish the immutable
    // service callbacks only once, before background threads can post.
    static std::once_flag installed;
    std::call_once(installed, [&] {
        auto const path = [&](int i) {
            return std::filesystem::path(
                android::utf8(env, static_cast<jstring>(env->GetObjectArrayElement(paths, i))));
        };
        initialize_ui(
            {.directory = [files = path(0), cache = path(1)](Directory d) -> std::filesystem::path {
                 if (d == Directory::Home || d == Directory::ApplicationData) { return files; }
                 if (d == Directory::Temporary) { return cache; }
                 return {};
             },
             .post = enqueue});
    });
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
