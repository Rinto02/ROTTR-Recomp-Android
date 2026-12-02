// S27: WinHTTP/WinINet bridge to Android's HttpURLConnection.
//
// The guest network APIs run on native worker threads. Application classes are
// only visible through FindClass on a Java thread, so jni_bridge.cpp calls
// httpBridgeInitialize() from the UI-thread entry points and this file keeps
// global references to com.rottr.recomp.HttpBridge and its static methods.
//
// Every operation is a real request. There is no synthetic server or success
// path: if the Java bridge cannot be reached the caller sees a documented
// network error.
//
// A test-only fake backend (httpBridgeSetFakeBackend) may be installed on hosts
// without the Android JNI bridge so the data path can be exercised in unit
// tests. It is never installed by shipping guest code.
#include "rottr/http_bridge.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>

#if defined(__ANDROID__) && !defined(ROTTR_HOST_BUILD)
#define ROTTR_HAS_JNI_HTTP_BRIDGE 1
#include <jni.h>
extern JavaVM* g_jvm;
#else
#define ROTTR_HAS_JNI_HTTP_BRIDGE 0
#endif

namespace rottr {
namespace {

thread_local int g_lastHttpError = 0;

[[maybe_unused]] constexpr int kErrorInternetCannotConnect = 12029;
[[maybe_unused]] constexpr int kErrorInternetNotInitialized = 122;
[[maybe_unused]] constexpr int kErrorInvalidHandle = 12018;

void setError(int error) { g_lastHttpError = error; }

}  // namespace

std::optional<FakeHttpBackend> g_fakeBackend;

void httpBridgeSetFakeBackend(const FakeHttpBackend& backend) {
    g_fakeBackend = backend;
}

void httpBridgeClearFakeBackend() { g_fakeBackend.reset(); }

bool httpBridgeHasFakeBackend() { return g_fakeBackend.has_value(); }

#if ROTTR_HAS_JNI_HTTP_BRIDGE
std::mutex g_bridgeMutex;
jclass g_bridgeClass = nullptr;
jclass g_stringClass = nullptr;
jmethodID g_openMethod = nullptr;
jmethodID g_connectMethod = nullptr;
jmethodID g_openUrlMethod = nullptr;
jmethodID g_openRequestMethod = nullptr;
jmethodID g_sendMethod = nullptr;
jmethodID g_receiveMethod = nullptr;
jmethodID g_availableMethod = nullptr;
jmethodID g_readMethod = nullptr;
jmethodID g_headersMethod = nullptr;
jmethodID g_closeMethod = nullptr;

struct EnvScope {
    JNIEnv* env = nullptr;
    bool attached = false;

    bool acquire() {
        if (g_jvm == nullptr) return false;
        if (g_jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) !=
            JNI_OK) {
            if (g_jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
                env = nullptr;
                return false;
            }
            attached = true;
        }
        return env != nullptr;
    }

    ~EnvScope() {
        if (attached && g_jvm != nullptr) g_jvm->DetachCurrentThread();
    }
};

void clearException(JNIEnv* env, int error) {
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        setError(error);
    }
}

bool bridgeReady() {
    std::lock_guard<std::mutex> lock(g_bridgeMutex);
    return g_bridgeClass != nullptr && g_stringClass != nullptr &&
           g_openMethod != nullptr && g_connectMethod != nullptr &&
           g_openUrlMethod != nullptr && g_openRequestMethod != nullptr &&
           g_sendMethod != nullptr && g_receiveMethod != nullptr &&
           g_availableMethod != nullptr && g_readMethod != nullptr &&
           g_headersMethod != nullptr && g_closeMethod != nullptr;
}

jstring makeString(JNIEnv* env, const std::string& value) {
    return env->NewStringUTF(value.c_str());
}
#endif

bool httpBridgeInitialize(void* jniEnv) {
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (jniEnv == nullptr) return false;
    auto* env = reinterpret_cast<JNIEnv*>(jniEnv);
    if (g_jvm == nullptr && env->GetJavaVM(&g_jvm) != JNI_OK) return false;
    if (bridgeReady()) return true;

    std::lock_guard<std::mutex> lock(g_bridgeMutex);
    if (g_bridgeClass != nullptr) return true;

    jclass local = env->FindClass("com/rottr/recomp/HttpBridge");
    if (local == nullptr || env->ExceptionCheck()) {
        clearException(env, kErrorInternetNotInitialized);
        return false;
    }
    jclass stringClass = env->FindClass("java/lang/String");
    if (stringClass == nullptr || env->ExceptionCheck()) {
        env->DeleteLocalRef(local);
        clearException(env, kErrorInternetNotInitialized);
        return false;
    }

    g_bridgeClass = static_cast<jclass>(env->NewGlobalRef(local));
    g_stringClass = static_cast<jclass>(env->NewGlobalRef(stringClass));
    env->DeleteLocalRef(local);
    env->DeleteLocalRef(stringClass);
    if (g_bridgeClass == nullptr || g_stringClass == nullptr) {
        clearException(env, kErrorInternetNotInitialized);
        return false;
    }

    g_openMethod = env->GetStaticMethodID(
            g_bridgeClass, "open",
            "(Ljava/lang/String;ILjava/lang/String;Ljava/lang/String;I)J");
    g_connectMethod = env->GetStaticMethodID(
            g_bridgeClass, "connect", "(JLjava/lang/String;I)J");
    g_openUrlMethod = env->GetStaticMethodID(
            g_bridgeClass, "openUrl", "(JLjava/lang/String;I)J");
    g_openRequestMethod = env->GetStaticMethodID(
            g_bridgeClass, "openRequest",
            "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;"
            "Ljava/lang/String;[Ljava/lang/String;I)J");
    g_sendMethod = env->GetStaticMethodID(
            g_bridgeClass, "sendRequest", "(JLjava/lang/String;[B)Z");
    g_receiveMethod = env->GetStaticMethodID(
            g_bridgeClass, "receiveResponse", "(J)Z");
    g_availableMethod = env->GetStaticMethodID(
            g_bridgeClass, "queryDataAvailable", "(J)I");
    g_readMethod = env->GetStaticMethodID(
            g_bridgeClass, "readData", "(J[BI)I");
    g_headersMethod = env->GetStaticMethodID(
            g_bridgeClass, "queryHeaders",
            "(JILjava/lang/String;)Ljava/lang/String;");
    g_closeMethod = env->GetStaticMethodID(
            g_bridgeClass, "closeHandle", "(J)Z");
    if (g_openMethod == nullptr || g_connectMethod == nullptr ||
        g_openUrlMethod == nullptr || g_openRequestMethod == nullptr ||
        g_sendMethod == nullptr || g_receiveMethod == nullptr ||
        g_availableMethod == nullptr || g_readMethod == nullptr ||
        g_headersMethod == nullptr || g_closeMethod == nullptr) {
        clearException(env, kErrorInternetNotInitialized);
        return false;
    }
    setError(0);
    return true;
#else
    (void)jniEnv;
    return false;
#endif
}

bool httpBridgeAvailable() {
    if (g_fakeBackend.has_value()) return true;
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    return bridgeReady();
#else
    return false;
#endif
}

int httpBridgeLastError() { return g_lastHttpError; }

long long httpBridgeOpen(const std::string& userAgent, int accessType,
                         const std::string& proxy,
                         const std::string& proxyBypass, int flags) {
    if (g_fakeBackend.has_value()) {
        return g_fakeBackend->open(userAgent, accessType, proxy, proxyBypass,
                                   flags);
    }
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (!bridgeReady()) {
        setError(kErrorInternetCannotConnect);
        return 0;
    }
    EnvScope scope;
    if (!scope.acquire()) {
        setError(kErrorInternetCannotConnect);
        return 0;
    }
    jstring agent = makeString(scope.env, userAgent);
    jstring proxyText = makeString(scope.env, proxy);
    jstring bypass = makeString(scope.env, proxyBypass);
    jlong result = scope.env->CallStaticLongMethod(
            g_bridgeClass, g_openMethod, agent, static_cast<jint>(accessType),
            proxyText, bypass, static_cast<jint>(flags));
    clearException(scope.env, kErrorInternetCannotConnect);
    scope.env->DeleteLocalRef(agent);
    scope.env->DeleteLocalRef(proxyText);
    scope.env->DeleteLocalRef(bypass);
    if (result == 0) setError(kErrorInternetCannotConnect);
    return static_cast<long long>(result);
#else
    (void)userAgent;
    (void)accessType;
    (void)proxy;
    (void)proxyBypass;
    (void)flags;
    setError(kErrorInternetCannotConnect);
    return 0;
#endif
}

long long httpBridgeConnect(long long session, const std::string& serverName,
                            int port) {
    if (g_fakeBackend.has_value()) {
        return g_fakeBackend->connect(session, serverName, port);
    }
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (!bridgeReady()) {
        setError(kErrorInternetCannotConnect);
        return 0;
    }
    EnvScope scope;
    if (!scope.acquire()) {
        setError(kErrorInternetCannotConnect);
        return 0;
    }
    jstring server = makeString(scope.env, serverName);
    jlong result = scope.env->CallStaticLongMethod(
            g_bridgeClass, g_connectMethod, static_cast<jlong>(session), server,
            static_cast<jint>(port));
    clearException(scope.env, kErrorInternetCannotConnect);
    scope.env->DeleteLocalRef(server);
    if (result == 0) setError(kErrorInternetCannotConnect);
    return static_cast<long long>(result);
#else
    (void)session;
    (void)serverName;
    (void)port;
    setError(kErrorInternetCannotConnect);
    return 0;
#endif
}

long long httpBridgeOpenUrl(long long session, const std::string& url,
                            int flags) {
    if (g_fakeBackend.has_value()) {
        return g_fakeBackend->openUrl(session, url, flags);
    }
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (!bridgeReady()) {
        setError(kErrorInternetCannotConnect);
        return 0;
    }
    EnvScope scope;
    if (!scope.acquire()) {
        setError(kErrorInternetCannotConnect);
        return 0;
    }
    jstring target = makeString(scope.env, url);
    jlong result = scope.env->CallStaticLongMethod(
            g_bridgeClass, g_openUrlMethod, static_cast<jlong>(session), target,
            static_cast<jint>(flags));
    clearException(scope.env, kErrorInternetCannotConnect);
    scope.env->DeleteLocalRef(target);
    if (result == 0) setError(kErrorInternetCannotConnect);
    return static_cast<long long>(result);
#else
    (void)session;
    (void)url;
    (void)flags;
    setError(kErrorInternetCannotConnect);
    return 0;
#endif
}

long long httpBridgeOpenRequest(long long connect, const std::string& verb,
                                const std::string& objectName,
                                const std::string& version,
                                const std::string& referrer,
                                const std::vector<std::string>& acceptTypes,
                                int flags) {
    if (g_fakeBackend.has_value()) {
        return g_fakeBackend->openRequest(connect, verb, objectName, version,
                                          referrer, acceptTypes, flags);
    }
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (!bridgeReady()) {
        setError(kErrorInternetCannotConnect);
        return 0;
    }
    EnvScope scope;
    if (!scope.acquire()) {
        setError(kErrorInternetCannotConnect);
        return 0;
    }
    jstring verbText = makeString(scope.env, verb);
    jstring objectText = makeString(scope.env, objectName);
    jstring versionText = makeString(scope.env, version);
    jstring referrerText = makeString(scope.env, referrer);
    jobjectArray types = nullptr;
    if (!acceptTypes.empty()) {
        types = scope.env->NewObjectArray(
                static_cast<jsize>(acceptTypes.size()), g_stringClass, nullptr);
        for (size_t i = 0; i < acceptTypes.size(); ++i) {
            jstring value = makeString(scope.env, acceptTypes[i]);
            scope.env->SetObjectArrayElement(types, static_cast<jsize>(i),
                                             value);
            scope.env->DeleteLocalRef(value);
        }
    }
    jlong result = scope.env->CallStaticLongMethod(
            g_bridgeClass, g_openRequestMethod, static_cast<jlong>(connect),
            verbText, objectText, versionText, referrerText, types,
            static_cast<jint>(flags));
    clearException(scope.env, kErrorInternetCannotConnect);
    scope.env->DeleteLocalRef(verbText);
    scope.env->DeleteLocalRef(objectText);
    scope.env->DeleteLocalRef(versionText);
    scope.env->DeleteLocalRef(referrerText);
    if (types != nullptr) scope.env->DeleteLocalRef(types);
    if (result == 0) setError(kErrorInternetCannotConnect);
    return static_cast<long long>(result);
#else
    (void)connect;
    (void)verb;
    (void)objectName;
    (void)version;
    (void)referrer;
    (void)acceptTypes;
    (void)flags;
    setError(kErrorInternetCannotConnect);
    return 0;
#endif
}

bool httpBridgeSendRequest(long long request, const std::string& headers,
                           const std::vector<uint8_t>& body) {
    if (g_fakeBackend.has_value()) {
        return g_fakeBackend->sendRequest(request, headers, body);
    }
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (!bridgeReady()) {
        setError(kErrorInternetCannotConnect);
        return false;
    }
    EnvScope scope;
    if (!scope.acquire()) {
        setError(kErrorInternetCannotConnect);
        return false;
    }
    jstring headerText = makeString(scope.env, headers);
    jbyteArray bodyArray = nullptr;
    if (!body.empty()) {
        bodyArray = scope.env->NewByteArray(static_cast<jsize>(body.size()));
        scope.env->SetByteArrayRegion(
                bodyArray, 0, static_cast<jsize>(body.size()),
                reinterpret_cast<const jbyte*>(body.data()));
    }
    jboolean result = scope.env->CallStaticBooleanMethod(
            g_bridgeClass, g_sendMethod, static_cast<jlong>(request), headerText,
            bodyArray);
    clearException(scope.env, kErrorInternetCannotConnect);
    scope.env->DeleteLocalRef(headerText);
    if (bodyArray != nullptr) scope.env->DeleteLocalRef(bodyArray);
    if (result != JNI_TRUE) setError(kErrorInternetCannotConnect);
    return result == JNI_TRUE;
#else
    (void)request;
    (void)headers;
    (void)body;
    setError(kErrorInternetCannotConnect);
    return false;
#endif
}

bool httpBridgeReceiveResponse(long long request) {
    if (g_fakeBackend.has_value()) {
        return g_fakeBackend->receiveResponse(request);
    }
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (!bridgeReady()) {
        setError(kErrorInternetCannotConnect);
        return false;
    }
    EnvScope scope;
    if (!scope.acquire()) {
        setError(kErrorInternetCannotConnect);
        return false;
    }
    jboolean result = scope.env->CallStaticBooleanMethod(
            g_bridgeClass, g_receiveMethod, static_cast<jlong>(request));
    clearException(scope.env, kErrorInternetCannotConnect);
    if (result != JNI_TRUE) setError(kErrorInternetCannotConnect);
    return result == JNI_TRUE;
#else
    (void)request;
    setError(kErrorInternetCannotConnect);
    return false;
#endif
}

bool httpBridgeQueryDataAvailable(long long request, uint32_t& available) {
    if (g_fakeBackend.has_value()) {
        return g_fakeBackend->queryDataAvailable(request, available);
    }
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (!bridgeReady()) {
        setError(kErrorInternetCannotConnect);
        return false;
    }
    EnvScope scope;
    if (!scope.acquire()) {
        setError(kErrorInternetCannotConnect);
        return false;
    }
    jint result = scope.env->CallStaticIntMethod(
            g_bridgeClass, g_availableMethod, static_cast<jlong>(request));
    clearException(scope.env, kErrorInvalidHandle);
    if (result < 0) {
        setError(kErrorInvalidHandle);
        return false;
    }
    available = static_cast<uint32_t>(result);
    return true;
#else
    (void)request;
    (void)available;
    setError(kErrorInternetCannotConnect);
    return false;
#endif
}

int httpBridgeReadData(long long request, void* buffer, size_t length) {
    if (g_fakeBackend.has_value()) {
        return g_fakeBackend->readData(request, buffer, length);
    }
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (!bridgeReady()) {
        setError(kErrorInternetCannotConnect);
        return -1;
    }
    if (length > static_cast<size_t>(std::numeric_limits<jsize>::max()))
        length = static_cast<size_t>(std::numeric_limits<jsize>::max());
    EnvScope scope;
    if (!scope.acquire()) {
        setError(kErrorInternetCannotConnect);
        return -1;
    }
    jbyteArray array = scope.env->NewByteArray(static_cast<jsize>(length));
    jint result = scope.env->CallStaticIntMethod(
            g_bridgeClass, g_readMethod, static_cast<jlong>(request), array,
            static_cast<jint>(length));
    clearException(scope.env, kErrorInternetCannotConnect);
    if (result > 0) {
        jsize copied = std::min<jsize>(result, static_cast<jsize>(length));
        scope.env->GetByteArrayRegion(array, 0, copied,
                                      reinterpret_cast<jbyte*>(buffer));
    }
    scope.env->DeleteLocalRef(array);
    if (result < 0) setError(kErrorInternetCannotConnect);
    return static_cast<int>(result);
#else
    (void)request;
    (void)buffer;
    (void)length;
    setError(kErrorInternetCannotConnect);
    return -1;
#endif
}

bool httpBridgeQueryHeaders(long long request, int infoLevel,
                            const std::string& name, std::string& value) {
    if (g_fakeBackend.has_value()) {
        return g_fakeBackend->queryHeaders(request, infoLevel, name, value);
    }
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (!bridgeReady()) {
        setError(kErrorInternetCannotConnect);
        return false;
    }
    EnvScope scope;
    if (!scope.acquire()) {
        setError(kErrorInternetCannotConnect);
        return false;
    }
    jstring headerName = makeString(scope.env, name);
    auto result = static_cast<jstring>(scope.env->CallStaticObjectMethod(
            g_bridgeClass, g_headersMethod, static_cast<jlong>(request),
            static_cast<jint>(infoLevel), headerName));
    scope.env->DeleteLocalRef(headerName);
    if (scope.env->ExceptionCheck() || result == nullptr) {
        clearException(scope.env, kErrorInternetCannotConnect);
        setError(kErrorInternetCannotConnect);
        return false;
    }
    const char* text = scope.env->GetStringUTFChars(result, nullptr);
    if (text == nullptr) {
        clearException(scope.env, kErrorInternetCannotConnect);
        scope.env->DeleteLocalRef(result);
        return false;
    }
    value.assign(text);
    scope.env->ReleaseStringUTFChars(result, text);
    scope.env->DeleteLocalRef(result);
    return true;
#else
    (void)request;
    (void)infoLevel;
    (void)name;
    (void)value;
    setError(kErrorInternetCannotConnect);
    return false;
#endif
}

bool httpBridgeCloseHandle(long long handle) {
    if (g_fakeBackend.has_value()) {
        return g_fakeBackend->closeHandle(handle);
    }
#if ROTTR_HAS_JNI_HTTP_BRIDGE
    if (!bridgeReady()) {
        setError(kErrorInternetInvalidHandle);
        return false;
    }
    EnvScope scope;
    if (!scope.acquire()) {
        setError(kErrorInternetCannotConnect);
        return false;
    }
    jboolean result = scope.env->CallStaticBooleanMethod(
            g_bridgeClass, g_closeMethod, static_cast<jlong>(handle));
    clearException(scope.env, kErrorInvalidHandle);
    if (result != JNI_TRUE) setError(kErrorInvalidHandle);
    return result == JNI_TRUE;
#else
    (void)handle;
    setError(kErrorInternetCannotConnect);
    return false;
#endif
}

}  // namespace rottr
