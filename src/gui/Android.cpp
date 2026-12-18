// SPDX-License-Identifier: Apache-2.0
#include "../platform/Android.h"

#include <jni.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>

#include <array>
#include <functional>
#include <utility>

#include "tanh/platform/Platform.h"
namespace thl::inline THL_ABI_NAMESPACE::gui {
namespace {
android::Bridge bridge;
android::Registry<std::function<void(Paths)>> picks;
void picked(JNIEnv* env, jclass, jlong id, jobjectArray files) {
    auto const done = picks.get(id, true);
    if (!done) { return; }
    Paths result;
    for (jsize i = 0; i < env->GetArrayLength(files); ++i) {
        auto path = static_cast<jstring>(env->GetObjectArrayElement(files, i));
        result.emplace_back(android::utf8(env, path));
        env->DeleteLocalRef(path);
    }
    done(std::move(result));
}
bool open_picker(const FileRequest& request, std::function<void(Paths)> done) {
    if (request.save && request.path.empty()) { return false; }
    android::Call call(bridge);
    auto* env = call.env;
    if (!env) { return false; }
    auto const id = picks.insert(std::move(done));
    auto const ok = env->CallStaticBooleanMethod(
        bridge.type,
        call.method("choose", "(JLjava/lang/String;Ljava/lang/String;Z[Ljava/lang/String;)Z"),
        id,
        android::string(env, request.title),
        android::string(env, request.save ? request.path.string() : ""),
        request.multiple,
        android::strings(env, request.extensions));
    if (!call.failed() && ok) { return true; }
    picks.get(id, true);
    return false;
}
bool alert(void*, const std::string& title, const std::string& text) {
    android::Call call(bridge);
    auto* env = call.env;
    if (!env) { return false; }
    auto const ok = env->CallStaticBooleanMethod(
        bridge.type,
        call.method("message", "(Ljava/lang/String;Ljava/lang/String;)Z"),
        android::string(env, title),
        android::string(env, text));
    return !call.failed() && ok;
}
}  // namespace
bool initialize_android_gui(JNIEnv* env, jobject activity) {
    std::array methods{JNINativeMethod{.name = "picked",
                                       .signature = "(J[Ljava/lang/String;)V",
                                       .fnPtr = reinterpret_cast<void*>(picked)}};
    if (!platform::initialize_android(env, activity) ||
        !bridge.bind(env, methods.data(), methods.size())) {
        return false;
    }
    set_dialogs({.choose = open_picker, .message = alert});
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
