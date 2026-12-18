// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <jni.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>

#include <map>
#include <mutex>
#include <string>
#include <vector>
namespace thl::inline THL_ABI_NAMESPACE::android {
// Each component retains the Java class resolved by the embedding app's class loader.
struct Bridge {
    JavaVM* vm = nullptr;
    jclass type = nullptr;
    bool bind(JNIEnv* env, JNINativeMethod* methods, int count) {
        if (type) { return true; }
        auto local = env->FindClass("tanhlab/tanhlib/ui/UiBridge");
        if (!local || env->RegisterNatives(local, methods, count) != JNI_OK ||
            env->GetJavaVM(&vm) != JNI_OK) {
            return false;
        }
        type = static_cast<jclass>(env->NewGlobalRef(local));
        env->DeleteLocalRef(local);
        return type != nullptr;
    }
};
class Call {
public:
    explicit Call(Bridge& bridge) : m_bridge(bridge) {
        auto* vm = bridge.vm;
        if (!vm) { return; }
        if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED) {
            m_attached = vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
        }
        if (env && env->PushLocalFrame(32) != JNI_OK) { env = nullptr; }
    }
    ~Call() {
        if (env) { env->PopLocalFrame(nullptr); }
        if (m_attached) { m_bridge.vm->DetachCurrentThread(); }
    }
    jmethodID method(const char* name, const char* signature) {
        return env->GetStaticMethodID(m_bridge.type, name, signature);
    }
    bool failed() {
        if (!env->ExceptionCheck()) { return false; }
        env->ExceptionDescribe();
        env->ExceptionClear();
        return true;
    }
    JNIEnv* env = nullptr;

private:
    Bridge& m_bridge;
    bool m_attached = false;
};
// JNI's modified UTF-8 would corrupt supplementary characters in paths and JSON.
inline jbyteArray bytes(JNIEnv* env, const std::string& value) {
    auto array = env->NewByteArray(static_cast<jsize>(value.size()));
    if (array) {
        env->SetByteArrayRegion(array,
                                0,
                                static_cast<jsize>(value.size()),
                                reinterpret_cast<const jbyte*>(value.data()));
    }
    return array;
}
inline jstring string(JNIEnv* env, const std::string& value) {
    auto type = env->FindClass("java/lang/String");
    auto init = env->GetMethodID(type, "<init>", "([BLjava/lang/String;)V");
    auto encoding = env->NewStringUTF("UTF-8");
    auto data = bytes(env, value);
    auto result = static_cast<jstring>(env->NewObject(type, init, data, encoding));
    env->DeleteLocalRef(type);
    env->DeleteLocalRef(data);
    env->DeleteLocalRef(encoding);
    return result;
}
inline std::string utf8(JNIEnv* env, jstring value) {
    if (!value) { return {}; }
    auto type = env->FindClass("java/lang/String");
    auto method = env->GetMethodID(type, "getBytes", "(Ljava/lang/String;)[B");
    auto encoding = env->NewStringUTF("UTF-8");
    auto data = static_cast<jbyteArray>(env->CallObjectMethod(value, method, encoding));
    std::string result(env->GetArrayLength(data), '\0');
    env->GetByteArrayRegion(data,
                            0,
                            static_cast<jsize>(result.size()),
                            reinterpret_cast<jbyte*>(result.data()));
    env->DeleteLocalRef(type);
    env->DeleteLocalRef(data);
    env->DeleteLocalRef(encoding);
    return result;
}
inline jobjectArray strings(JNIEnv* env, const std::vector<std::string>& values) {
    auto array = env->NewObjectArray(static_cast<jsize>(values.size()),
                                     env->FindClass("java/lang/String"),
                                     nullptr);
    jsize i = 0;
    for (auto& value : values) {
        auto str = string(env, value);
        env->SetObjectArrayElement(array, i++, str);
        env->DeleteLocalRef(str);
    }
    return array;
}
// Late or duplicate Java callbacks never dereference a native address.
template <class T>
class Registry {
public:
    jlong insert(T item) {
        std::lock_guard lock(m_mutex);
        m_items.emplace(++m_next, std::move(item));
        return m_next;
    }
    T get(jlong id, bool remove = false) {
        std::lock_guard lock(m_mutex);
        auto it = m_items.find(id);
        if (it == m_items.end()) { return {}; }
        T result = it->second;
        if (remove) { m_items.erase(it); }
        return result;
    }

private:
    std::mutex m_mutex;
    std::map<jlong, T> m_items;
    jlong m_next = 0;
};
}  // namespace thl::inline THL_ABI_NAMESPACE::android
