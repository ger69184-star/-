// jni_bridge.cpp — JNI к классу com.example.overlaypanel.memhook.MemHook.
// Имена экспортов обязаны совпадать с native-методами в MemHook.java.

#include <jni.h>

#include "memhook.hpp"

#include <cinttypes>

#include <string>
#include <vector>

namespace {

std::string jstringToStd(JNIEnv* env, jstring value, bool* ok) {
    *ok = false;
    if (value == nullptr) {
        memhook::setError("null string argument");
        return std::string();
    }
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr) {
        memhook::setError("invalid string argument");
        return std::string();
    }
    std::string out(chars);
    env->ReleaseStringUTFChars(value, chars);
    *ok = true;
    return out;
}

jstring toJavaString(JNIEnv* env, const std::string& s) {
    return env->NewStringUTF(s.c_str());
}

}  // namespace

extern "C" {

JNIEXPORT jlong JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeFindPattern(JNIEnv* env, jclass /*clazz*/,
                                                                jstring pattern,
                                                                jstring moduleName,
                                                                jint occurrence) {
    bool okPattern = false, okModule = true;
    std::string pat = jstringToStd(env, pattern, &okPattern);
    if (!okPattern) return 0;
    std::string mod;
    const char* moduleArg = nullptr;
    if (moduleName != nullptr) {
        mod = jstringToStd(env, moduleName, &okModule);
        if (!okModule) return 0;
        moduleArg = mod.c_str();  // nullptr/"": искать по всем областям
    }
    memhook::Pattern parsed;
    std::string error;
    if (!memhook::parsePattern(pat.c_str(), parsed, error)) {
        memhook::setError("find_pattern: " + error);
        return 0;
    }
    return static_cast<jlong>(
        memhook::findPatternInModule(moduleArg, parsed, occurrence));
}

JNIEXPORT jlong JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeFindPatternInRange(JNIEnv* env,
                                                                       jclass /*clazz*/,
                                                                       jlong start, jlong len,
                                                                       jstring pattern) {
    bool okPattern = false;
    std::string pat = jstringToStd(env, pattern, &okPattern);
    if (!okPattern) return 0;
    return static_cast<jlong>(find_pattern_in_range(static_cast<uintptr_t>(start),
                                                    static_cast<size_t>(len), pat.c_str()));
}

JNIEXPORT jbyteArray JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeReadMem(JNIEnv* env, jclass /*clazz*/,
                                                            jlong addr, jlong len) {
    if (len <= 0 || len > (64 << 20)) {
        memhook::setError("read_mem: bad length (max 64MB)");
        return nullptr;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(len));
    if (!memhook::readMem(static_cast<uintptr_t>(addr), buf.data(), buf.size())) {
        return nullptr;  // lastError уже выставлена
    }
    jbyteArray out = env->NewByteArray(static_cast<jsize>(buf.size()));
    if (out != nullptr && !buf.empty()) {
        env->SetByteArrayRegion(out, 0, static_cast<jsize>(buf.size()),
                                reinterpret_cast<const jbyte*>(buf.data()));
    }
    return out;
}

JNIEXPORT jboolean JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeWriteMem(JNIEnv* env, jclass /*clazz*/,
                                                             jlong addr, jbyteArray data) {
    if (data == nullptr) {
        memhook::setError("write_mem: null data");
        return JNI_FALSE;
    }
    jsize len = env->GetArrayLength(data);
    if (len <= 0) {
        memhook::setError("write_mem: empty data");
        return JNI_FALSE;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(len));
    env->GetByteArrayRegion(data, 0, len, reinterpret_cast<jbyte*>(buf.data()));
    if (env->ExceptionCheck() != JNI_FALSE) {
        memhook::setError("write_mem: failed to copy Java array");
        return JNI_FALSE;
    }
    bool ok = memhook::writeMem(static_cast<uintptr_t>(addr), buf.data(), buf.size());
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeInstallHook(JNIEnv* /*env*/, jclass /*clazz*/,
                                                                jlong target, jlong replacement) {
    bool ok = memhook::installHook(static_cast<uintptr_t>(target),
                                   static_cast<uintptr_t>(replacement));
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeRemoveHook(JNIEnv* /*env*/, jclass /*clazz*/,
                                                               jlong target) {
    bool ok = memhook::removeHook(static_cast<uintptr_t>(target));
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jlong JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeHookTrampoline(JNIEnv* /*env*/,
                                                                   jclass /*clazz*/,
                                                                   jlong target) {
    return static_cast<jlong>(memhook::hookTrampoline(static_cast<uintptr_t>(target)));
}

JNIEXPORT jboolean JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeIsHooked(JNIEnv* /*env*/, jclass /*clazz*/,
                                                             jlong target) {
    return memhook::isHooked(static_cast<uintptr_t>(target)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jlong JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeModuleBase(JNIEnv* env, jclass /*clazz*/,
                                                               jstring moduleName) {
    bool ok = false;
    std::string mod = jstringToStd(env, moduleName, &ok);
    if (!ok) return 0;
    return static_cast<jlong>(memhook::moduleBase(mod.c_str()));
}

JNIEXPORT jstring JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeLastError(JNIEnv* env, jclass /*clazz*/) {
    return toJavaString(env, memhook::lastError());
}

JNIEXPORT jlong JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeDemoTargetAddress(JNIEnv* /*env*/,
                                                                    jclass /*clazz*/) {
    return static_cast<jlong>(memhook::demoTargetAddress());
}

JNIEXPORT jlong JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeDemoReplacementAddress(JNIEnv* /*env*/,
                                                                               jclass /*clazz*/) {
    return static_cast<jlong>(memhook::demoReplacementAddress());
}

JNIEXPORT jint JNICALL
Java_com_example_overlaypanel_memhook_MemHook_nativeCallIntFunction(JNIEnv* /*env*/, jclass /*clazz*/,
                                                                 jlong fnAddr, jint x) {
    if (fnAddr == 0) {
        memhook::setError("call_int_function: null function address");
        return 0;
    }
    memhook::RangeInfo info = memhook::findRange(static_cast<uintptr_t>(fnAddr), 1);
    if (!info.ok || !info.x) {
        memhook::setError("call_int_function: address is not in an executable mapping");
        return 0;
    }
    using TestFn = int (*)(int);
    TestFn fn = reinterpret_cast<TestFn>(static_cast<uintptr_t>(fnAddr));
    memhook::logInfo("call_int_function fn=0x%" PRIxPTR " x=%d", static_cast<uintptr_t>(fnAddr), x);
    return fn(x);
}

}  // extern "C"
