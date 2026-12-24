#include "quest_discord.hpp"

#include "config.hpp"
#include "main.hpp"
#include "scotland2/shared/modloader.h"

#include <jni.h>
#include "discord_dex.hpp"
#include "presence.hpp"
#include <unistd.h>
#include <atomic>
#include <exception>
#include <limits>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <string>
#include <thread>

namespace {
    constexpr jlong kApplicationId = 1028340906740420711LL;
    constexpr const char* kRpcVersion = "1";
    JavaVM* g_vm = nullptr;
    // These references are captured from the Java-created Unity thread. A
    // std::thread attached through JNI normally has no application class loader,
    // so deriving them on the presence worker makes recovery impossible after an
    // early bridge-load failure.
    jobject g_appClassLoader = nullptr;
    jobject g_activityContext = nullptr;
    jobject g_bridge = nullptr;
    jmethodID g_connect = nullptr;
    jmethodID g_sendFrame = nullptr;
    jmethodID g_disconnect = nullptr;
    jmethodID g_getState = nullptr;
    jmethodID g_getLastError = nullptr;
    std::mutex g_jniMutex;
    std::atomic<uint64_t> g_nonce{1};
    std::string g_nativeError;
    std::string g_lastLoggedConnectionError;
    std::string g_lastLoggedProtocolError;

    PresenceState g_state;
    std::mutex g_stateMutex;

    bool CheckAndClearException(JNIEnv* env, const char* operation) {
        // JNI calls report Java failures through a pending exception. A pending
        // exception poisons later JNI calls, so clear it at the exact boundary
        // and turn it into a native status instead of continuing with null IDs.
        if (!env) {
            g_nativeError = std::string(operation) + " failed because JNI is unavailable";
            return true;
        }
        if (!env->ExceptionCheck()) return false;

        // ExceptionDescribe writes only to logcat. Capture Throwable.toString()
        // manually so the actionable Java class/message also reaches Paper's
        // per-mod log file. This routine cannot use the LocalRef helper declared
        // below because it is itself the primitive used by those helpers.
        jthrowable exception = env->ExceptionOccurred();
        env->ExceptionClear();
        std::string javaMessage;
        if (exception) {
            jclass throwableClass = env->GetObjectClass(exception);
            if (env->ExceptionCheck()) env->ExceptionClear();
            if (throwableClass) {
                jmethodID toString = env->GetMethodID(
                    throwableClass, "toString", "()Ljava/lang/String;");
                if (env->ExceptionCheck()) env->ExceptionClear();
                if (toString) {
                    jstring text = static_cast<jstring>(
                        env->CallObjectMethod(exception, toString));
                    if (env->ExceptionCheck()) {
                        env->ExceptionClear();
                    } else if (text) {
                        const char* chars = env->GetStringUTFChars(text, nullptr);
                        if (env->ExceptionCheck()) {
                            env->ExceptionClear();
                        } else if (chars) {
                            javaMessage.assign(chars);
                            env->ReleaseStringUTFChars(text, chars);
                            if (env->ExceptionCheck()) env->ExceptionClear();
                        }
                        env->DeleteLocalRef(text);
                    }
                }
                env->DeleteLocalRef(throwableClass);
            }
            env->DeleteLocalRef(exception);
        }

        g_nativeError = std::string(operation) + " threw " +
            (javaMessage.empty() ? "an unavailable Java exception" : javaMessage);
        logger.error("Quest Discord JNI: {}", g_nativeError);
        return true;
    }

    // JNI local references have a per-thread limit. Presence updates run for
    // the entire game session, so release every temporary deterministically
    // instead of eventually overflowing the local-reference table.
    template<class T>
    class LocalRef {
    public:
        LocalRef(JNIEnv* env, T value) : env(env), value(value) {}
        ~LocalRef() {
            if (env && value) env->DeleteLocalRef(value);
        }
        LocalRef(const LocalRef&) = delete;
        LocalRef& operator=(const LocalRef&) = delete;
        T get() const { return value; }
        explicit operator bool() const { return value != nullptr; }

    private:
        JNIEnv* env;
        T value;
    };

    // Validate both the returned JNI handle and its exception state before any
    // subsequent JNI call attempts to use that handle.
    template<class T>
    bool RequireJniValue(JNIEnv* env, T value, const char* operation) {
        if (CheckAndClearException(env, operation)) return false;
        if (value) return true;
        g_nativeError = std::string(operation) + " returned null";
        logger.error("Quest Discord JNI: {}", g_nativeError);
        return false;
    }

    JNIEnv* GetEnv(bool& attached) {
        attached = false;
        if (!g_vm) {
            g_vm = modloader_jvm;
            if (!g_vm) {
                g_nativeError = "Scotland2 did not expose the Android Java VM";
                return nullptr;
            }
        }

        JNIEnv* env = nullptr;
        const auto result = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
        if (result == JNI_EDETACHED) {
            if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
                g_nativeError = "Could not attach the mod thread to the Java VM";
                return nullptr;
            }
            attached = true;
        } else if (result != JNI_OK) {
            g_nativeError = "Could not obtain a JNI environment";
            return nullptr;
        }
        return env;
    }

    // Own a native thread's temporary JVM attachment for the entire JNI call
    // scope. This object must be created before any LocalRef objects so C++'s
    // reverse destruction order releases every local reference first and only
    // then detaches the thread. Manually detaching before a LocalRef destructor
    // runs makes DeleteLocalRef use an invalid JNIEnv and Android's CheckJNI
    // deliberately aborts the whole Beat Saber process.
    class ScopedJniEnv {
    public:
        ScopedJniEnv() : env(GetEnv(attached)) {}
        ~ScopedJniEnv() {
            if (attached && g_vm) g_vm->DetachCurrentThread();
        }

        ScopedJniEnv(const ScopedJniEnv&) = delete;
        ScopedJniEnv& operator=(const ScopedJniEnv&) = delete;

        JNIEnv* get() const { return env; }
        explicit operator bool() const { return env != nullptr; }

    private:
        bool attached = false;
        JNIEnv* env = nullptr;
    };

    bool ReadJString(JNIEnv* env, jstring value, const char* operation,
                     std::string& result, bool allowNull = false) {
        result.clear();
        if (!value) {
            if (allowNull) return true;
            g_nativeError = std::string(operation) + " returned no string";
            logger.error("Quest Discord JNI: {}", g_nativeError);
            return false;
        }
        const char* chars = env->GetStringUTFChars(value, nullptr);
        if (CheckAndClearException(env, operation)) return false;
        if (!chars) {
            g_nativeError = std::string(operation) + " returned unreadable UTF-8";
            logger.error("Quest Discord JNI: {}", g_nativeError);
            return false;
        }
        result.assign(chars);
        env->ReleaseStringUTFChars(value, chars);
        return !CheckAndClearException(env, operation);
    }

    bool CacheActivityContextLocked(JNIEnv* env) {
        if (g_activityContext) return true;
        if (!g_appClassLoader) {
            g_nativeError = "Beat Saber's Java class loader was not cached on the Unity thread";
            return false;
        }

        LocalRef<jclass> classLoaderClass(env, env->FindClass("java/lang/ClassLoader"));
        if (!RequireJniValue(env, classLoaderClass.get(), "java.lang.ClassLoader lookup")) return false;
        jmethodID loadClass = env->GetMethodID(
            classLoaderClass.get(), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (!RequireJniValue(env, loadClass, "ClassLoader.loadClass lookup")) return false;

        LocalRef<jstring> unityPlayerName(
            env, env->NewStringUTF("com.unity3d.player.UnityPlayer"));
        if (!RequireJniValue(env, unityPlayerName.get(), "Create UnityPlayer class name")) return false;
        LocalRef<jclass> unityPlayerClass(
            env, static_cast<jclass>(env->CallObjectMethod(
                g_appClassLoader, loadClass, unityPlayerName.get())));
        if (!RequireJniValue(env, unityPlayerClass.get(), "Load UnityPlayer")) return false;
        jfieldID currentActivity = env->GetStaticFieldID(
            unityPlayerClass.get(), "currentActivity", "Landroid/app/Activity;");
        if (!RequireJniValue(env, currentActivity, "UnityPlayer.currentActivity lookup")) return false;
        LocalRef<jobject> context(
            env, env->GetStaticObjectField(unityPlayerClass.get(), currentActivity));
        if (!RequireJniValue(env, context.get(), "UnityPlayer.currentActivity")) {
            g_nativeError = "Beat Saber activity is not available yet";
            return false;
        }

        g_activityContext = env->NewGlobalRef(context.get());
        if (!RequireJniValue(env, g_activityContext, "Cache Beat Saber activity context")) {
            g_activityContext = nullptr;
            return false;
        }
        return true;
    }

    // This must be called from Initialize(), which is entered from Unity/BSML.
    // Cache the application loader once; later native worker retries can then
    // load or rebuild the DEX bridge without depending on their boot-only loader.
    bool CacheApplicationContextLocked(JNIEnv* env) {
        if (!g_appClassLoader) {
            LocalRef<jclass> threadClass(env, env->FindClass("java/lang/Thread"));
            if (!RequireJniValue(env, threadClass.get(), "java.lang.Thread lookup")) return false;
            jmethodID currentThread = env->GetStaticMethodID(
                threadClass.get(), "currentThread", "()Ljava/lang/Thread;");
            if (!RequireJniValue(env, currentThread, "Thread.currentThread lookup")) return false;
            jmethodID getContextClassLoader = env->GetMethodID(
                threadClass.get(), "getContextClassLoader", "()Ljava/lang/ClassLoader;");
            if (!RequireJniValue(env, getContextClassLoader, "Thread.getContextClassLoader lookup")) return false;

            LocalRef<jobject> thread(
                env, env->CallStaticObjectMethod(threadClass.get(), currentThread));
            if (!RequireJniValue(env, thread.get(), "Thread.currentThread")) return false;
            LocalRef<jobject> parentLoader(
                env, env->CallObjectMethod(thread.get(), getContextClassLoader));
            if (!RequireJniValue(env, parentLoader.get(), "Thread.getContextClassLoader")) {
                g_nativeError = "Beat Saber's Java class loader is not available on the Unity thread";
                return false;
            }

            g_appClassLoader = env->NewGlobalRef(parentLoader.get());
            if (!RequireJniValue(env, g_appClassLoader, "Cache Beat Saber class loader")) {
                g_appClassLoader = nullptr;
                return false;
            }
        }
        if (CacheActivityContextLocked(env)) return true;
        // Early loader threads may expose only Android's boot class loader.
        // Let a later Unity-thread initialization capture the app loader.
        env->DeleteGlobalRef(g_appClassLoader);
        g_appClassLoader = nullptr;
        return false;
    }

    bool LoadBridgeLocked(JNIEnv* env) {
        if (g_bridge) return true;
        if (!g_appClassLoader) {
            g_nativeError = "Quest Discord bridge has no cached app class loader; use Reconnect from the mod menu";
            return false;
        }
        // currentActivity can be temporarily null during startup. Once the app
        // loader is cached, a worker retry can safely resolve it later.
        if (!CacheActivityContextLocked(env)) return false;

        // Resolve and validate each class/method independently. Calling through
        // a null jclass or jmethodID is a fatal native error, not a recoverable
        // Java exception.
        LocalRef<jclass> classLoaderClass(env, env->FindClass("java/lang/ClassLoader"));
        if (!RequireJniValue(env, classLoaderClass.get(), "java.lang.ClassLoader lookup")) return false;
        jmethodID loadClass = env->GetMethodID(
            classLoaderClass.get(), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (!RequireJniValue(env, loadClass, "ClassLoader.loadClass lookup")) return false;

        LocalRef<jobject> buffer(env, env->NewDirectByteBuffer(
            const_cast<unsigned char*>(discordDex), sizeof(discordDex)));
        if (!RequireJniValue(env, buffer.get(), "Wrap embedded Discord DEX")) return false;
        LocalRef<jclass> loader(env, env->FindClass("dalvik/system/InMemoryDexClassLoader"));
        if (!RequireJniValue(env, loader.get(), "InMemoryDexClassLoader lookup")) return false;
        jmethodID ctor = env->GetMethodID(loader.get(), "<init>",
            "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V");
        if (!RequireJniValue(env, ctor, "InMemoryDexClassLoader constructor")) return false;
        LocalRef<jobject> dexLoader(env, env->NewObject(loader.get(), ctor, buffer.get(), g_appClassLoader));
        if (!RequireJniValue(env, dexLoader.get(), "Load embedded Discord DEX")) return false;
        LocalRef<jstring> bridgeName(
            env, env->NewStringUTF("com.rainzdev.discordrichpresencequest.DiscordRpcBridge"));
        if (!RequireJniValue(env, bridgeName.get(), "Create DiscordRpcBridge class name")) return false;
        LocalRef<jclass> bridgeClass(
            env, static_cast<jclass>(env->CallObjectMethod(
                dexLoader.get(), loadClass, bridgeName.get())));
        if (!RequireJniValue(env, bridgeClass.get(), "Load DiscordRpcBridge")) return false;

        jmethodID constructor = env->GetMethodID(
            bridgeClass.get(), "<init>", "(Landroid/content/Context;)V");
        if (!RequireJniValue(env, constructor, "DiscordRpcBridge constructor lookup")) return false;
        LocalRef<jobject> localBridge(
            env, env->NewObject(bridgeClass.get(), constructor, g_activityContext));
        if (!RequireJniValue(env, localBridge.get(), "Create DiscordRpcBridge")) return false;

        g_bridge = env->NewGlobalRef(localBridge.get());
        if (!RequireJniValue(env, g_bridge, "Create DiscordRpcBridge global reference")) return false;
        g_connect = env->GetMethodID(bridgeClass.get(), "connect", "(JLjava/lang/String;)Z");
        if (!RequireJniValue(env, g_connect, "DiscordRpcBridge.connect lookup")) goto method_failure;
        g_sendFrame = env->GetMethodID(bridgeClass.get(), "sendFrame", "(Ljava/lang/String;)Z");
        if (!RequireJniValue(env, g_sendFrame, "DiscordRpcBridge.sendFrame lookup")) goto method_failure;
        g_disconnect = env->GetMethodID(bridgeClass.get(), "disconnect", "()V");
        if (!RequireJniValue(env, g_disconnect, "DiscordRpcBridge.disconnect lookup")) goto method_failure;
        g_getState = env->GetMethodID(bridgeClass.get(), "getState", "()Ljava/lang/String;");
        if (!RequireJniValue(env, g_getState, "DiscordRpcBridge.getState lookup")) goto method_failure;
        g_getLastError = env->GetMethodID(bridgeClass.get(), "getLastError", "()Ljava/lang/String;");
        if (!RequireJniValue(env, g_getLastError, "DiscordRpcBridge.getLastError lookup")) goto method_failure;
        return true;

    method_failure:
        // A partially initialized bridge must never be reused on the next
        // reconnect attempt; release it and reset every cached method ID.
        env->DeleteGlobalRef(g_bridge);
        g_bridge = nullptr;
        g_connect = nullptr;
        g_sendFrame = nullptr;
        g_disconnect = nullptr;
        g_getState = nullptr;
        g_getLastError = nullptr;
        return false;
    }

    bool ReadBridgeLastErrorLocked(JNIEnv* env, std::string& message) {
        message.clear();
        if (!g_bridge || !g_getLastError) return true;
        LocalRef<jstring> error(
            env, static_cast<jstring>(env->CallObjectMethod(g_bridge, g_getLastError)));
        if (CheckAndClearException(env, "DiscordRpcBridge.getLastError")) return false;
        return ReadJString(env, error.get(), "Read Discord bridge error", message, true);
    }

    // Presence refreshes may retry every 5-15 seconds. Keep the retry behavior
    // unchanged for prompt recovery, but write a repeated connection reason only
    // once until the reason changes or a connection succeeds.
    void LogConnectionFailureLocked(const char* operation) {
        const std::string reason = g_nativeError.empty()
            ? "Discord RPC connection failed without a reported reason"
            : g_nativeError;
        if (reason == g_lastLoggedConnectionError) return;
        g_lastLoggedConnectionError = reason;
        logger.warn("{}: {}", operation, reason);
    }

    void LogProtocolDiagnosticLocked(JNIEnv* env) {
        std::string message;
        if (!ReadBridgeLastErrorLocked(env, message)) return;
        if (message.empty()) {
            g_lastLoggedProtocolError.clear();
            return;
        }
        if (message == g_lastLoggedProtocolError) return;
        g_lastLoggedProtocolError = message;
        logger.warn("Discord RPC protocol reply: {}", message);
    }

    bool EnsureConnectedLocked(JNIEnv* env) {
        if (!LoadBridgeLocked(env)) return false;
        LocalRef<jstring> state(
            env, static_cast<jstring>(env->CallObjectMethod(g_bridge, g_getState)));
        if (!RequireJniValue(env, state.get(), "DiscordRpcBridge.getState")) return false;
        std::string stateText;
        if (!ReadJString(env, state.get(), "Read Discord bridge state", stateText)) return false;
        if (stateText == "READY" || stateText == "CONNECTED" || stateText == "BINDING") {
            // Discord replies arrive asynchronously after sendFrame has already
            // returned. Poll the helper's last diagnostic on the next update so
            // rejected activities appear in the Paper log without making a
            // non-fatal protocol reply tear down a healthy binding.
            LogProtocolDiagnosticLocked(env);
            g_nativeError.clear();
            g_lastLoggedConnectionError.clear();
            return true;
        }

        LocalRef<jstring> version(env, env->NewStringUTF(kRpcVersion));
        if (!RequireJniValue(env, version.get(), "Create Discord RPC version")) return false;
        const bool started = env->CallBooleanMethod(
            g_bridge, g_connect, kApplicationId, version.get());
        if (CheckAndClearException(env, "DiscordRpcBridge.connect")) return false;
        if (!started) {
            // Read the helper's explicit failure only after verifying that the
            // connect JNI call left no pending exception.
            LocalRef<jstring> error(
                env, static_cast<jstring>(env->CallObjectMethod(g_bridge, g_getLastError)));
            if (CheckAndClearException(env, "DiscordRpcBridge.getLastError")) return false;
            std::string message;
            if (ReadJString(env, error.get(), "Read Discord connection error", message, true) &&
                !message.empty()) {
                g_nativeError = std::move(message);
            } else if (g_nativeError.empty()) {
                g_nativeError = "Discord RPC connection was rejected";
            }
            return false;
        }
        g_nativeError.clear();
        g_lastLoggedConnectionError.clear();
        return true;
    }

    bool SendFrame(const nlohmann::json& frame) {
        std::lock_guard<std::mutex> lock(g_jniMutex);
        // Keep the attachment guard alive until after every function-local
        // LocalRef has been destroyed, including on all early-return paths.
        ScopedJniEnv jni;
        JNIEnv* env = jni.get();
        if (!env) {
            LogConnectionFailureLocked("SendFrame could not access JNI");
            return false;
        }
        if (!EnsureConnectedLocked(env)) {
            LogConnectionFailureLocked("SendFrame could not connect to Quest Discord");
            return false;
        }
        // Replace invalid UTF-8 rather than allowing json::dump to throw through
        // a Unity hook because of malformed third-party song metadata.
        const std::string serialized = frame.dump(
            -1, ' ', true, nlohmann::json::error_handler_t::replace);
        LocalRef<jstring> json(env, env->NewStringUTF(serialized.c_str()));
        if (!RequireJniValue(env, json.get(), "Create Discord activity frame")) {
            return false;
        }
        const bool sent = env->CallBooleanMethod(g_bridge, g_sendFrame, json.get());
        const bool failed = CheckAndClearException(env, "DiscordRpcBridge.sendFrame") || !sent;
        if (failed && g_bridge) {
            LocalRef<jstring> error(
                env, static_cast<jstring>(env->CallObjectMethod(g_bridge, g_getLastError)));
            if (!CheckAndClearException(env, "DiscordRpcBridge.getLastError")) {
                std::string message;
                if (ReadJString(env, error.get(), "Read Discord send error", message, true) &&
                    !message.empty()) {
                    g_nativeError = std::move(message);
                }
            }
            if (g_nativeError.empty()) g_nativeError = "Discord RPC rejected the activity frame";
            LogConnectionFailureLocked("DiscordRpcBridge.sendFrame failed");
        } else {
            g_lastLoggedConnectionError.clear();
        }
        return !failed;
    }

    // Serialize Quest IPC on one owned worker. Presence is state, not an event
    // log, so replacing an unsent frame with the newest frame prevents backlog
    // while keeping synchronous Binder work off UnityMain.
    class FrameDispatcher {
    public:
        FrameDispatcher() : worker([this] {
            Run();
        }) {}

        ~FrameDispatcher() {
            // Use explicit stop/join because this Android libc++ target omits
            // std::jthread even though the project otherwise uses C++20.
            {
                std::lock_guard<std::mutex> lock(frameMutex);
                stopping = true;
            }
            frameCv.notify_all();
            if (worker.joinable()) worker.join();
        }

        void Enqueue(nlohmann::json frame) {
            {
                std::lock_guard<std::mutex> lock(frameMutex);
                pendingFrame = std::move(frame);
            }
            frameCv.notify_one();
        }

    private:
        void Run() noexcept {
            while (true) {
                std::optional<nlohmann::json> frame;
                {
                    std::unique_lock<std::mutex> lock(frameMutex);
                    frameCv.wait(lock, [this] {
                        return stopping || pendingFrame.has_value();
                    });
                    if (stopping && !pendingFrame.has_value()) return;
                    frame = std::move(pendingFrame);
                    pendingFrame.reset();
                }

                // SendFrame converts expected JNI/Java failures to false. Keep
                // a final boundary for allocation/serialization failures so no
                // exception can escape the thread entry and call std::terminate.
                try {
                    // SendFrame logs a distinct actionable failure at the JNI
                    // boundary. Do not add a second generic line here on every
                    // refresh; it would hide the useful reason in log noise.
                    if (frame.has_value()) SendFrame(*frame);
                } catch (const std::exception& error) {
                    logger.error("FrameDispatcher::Run dropped an activity safely: {}", error.what());
                } catch (...) {
                    logger.error("FrameDispatcher::Run dropped an activity after a non-standard exception");
                }

            }
        }

        std::mutex frameMutex;
        std::condition_variable frameCv;
        std::optional<nlohmann::json> pendingFrame;
        bool stopping = false;
        std::thread worker;
    };
    FrameDispatcher& GetFrameDispatcher() {
        static FrameDispatcher dispatcher;
        return dispatcher;
    }
    void SendCurrentLocked() {
        nlohmann::json frame = {
            {"cmd", "SET_ACTIVITY"},
            {"args", {
                {"pid", getpid()},
                {"activity", BuildActivity(g_state)}
            }},
            {"nonce", std::to_string(g_nonce.fetch_add(1))}
        };
        // Enqueue while holding only the short-lived state lock; the dispatcher
        // performs JNI and Binder work after this gameplay callback returns.
        try {
            GetFrameDispatcher().Enqueue(std::move(frame));
            logger.debug("Quest Discord activity queued: {}", g_state.phase);
        } catch (const std::exception& error) {
            // Native thread creation can fail on a memory-constrained Quest.
            // Drop this optional update rather than unwinding through a hook.
            logger.error("SendCurrentLocked could not queue the Quest Discord activity: {}", error.what());
        } catch (...) {
            logger.error("SendCurrentLocked could not queue the Quest Discord activity due to a non-standard exception");
        }
    }

}

namespace QuestDiscord {
    bool Initialize(bool force) {
        std::lock_guard<std::mutex> lock(g_jniMutex);
        // Use the same lifetime rule on the Unity path. It is normally already
        // attached, but the guard also keeps future call sites safe if that ever
        // changes.
        ScopedJniEnv jni;
        JNIEnv* env = jni.get();
        // Initialize is called from a Unity/BSML callback. Capture its app class
        // loader before any native worker is asked to load the helper DEX.
        if (force && env && g_bridge) {
            env->CallVoidMethod(g_bridge, g_disconnect);
            CheckAndClearException(env, "Disconnect before reconnect");
        }
        const bool result = env && CacheApplicationContextLocked(env) && EnsureConnectedLocked(env);
        if (result) logger.info("Quest Discord RPC binding started");
        else logger.error("Quest Discord RPC initialization failed: {}", g_nativeError);
        return result;
    }

    void HandleEvent(const nlohmann::json& event) noexcept {
        try {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            if (ApplyEvent(g_state, event, std::time(nullptr))) SendCurrentLocked();
        } catch (...) {
            logger.error("Could not publish Discord activity");
        }
    }

    void Refresh() {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        SendCurrentLocked();
    }

    std::string GetConnectionStatus() {
        std::unique_lock<std::mutex> lock(g_jniMutex, std::try_to_lock);
        if (!lock.owns_lock()) return "Sending";
        if (!g_bridge) return g_nativeError.empty() ? "Not connected" : g_nativeError;
        // The status path owns jstring LocalRefs too. Keeping attachment cleanup
        // in this guard prevents the same detach-before-destruction crash if a
        // future caller queries status from a native-created thread.
        ScopedJniEnv jni;
        JNIEnv* env = jni.get();
        if (!env) return g_nativeError;
        // Check each Java call before decoding its result. Reading a jstring
        // while a Java exception is pending can crash inside the JNI runtime.
        LocalRef<jstring> state(
            env, static_cast<jstring>(env->CallObjectMethod(g_bridge, g_getState)));
        if (CheckAndClearException(env, "DiscordRpcBridge.getState")) {
            return g_nativeError;
        }
        std::string result;
        if (!ReadJString(env, state.get(), "Read Discord bridge state", result)) {
            return g_nativeError;
        }
        {
            LocalRef<jstring> error(
                env, static_cast<jstring>(env->CallObjectMethod(g_bridge, g_getLastError)));
            if (!CheckAndClearException(env, "DiscordRpcBridge.getLastError")) {
                std::string message;
                if (ReadJString(env, error.get(), "Read Discord status error", message, true) &&
                    !message.empty()) {
                    result += ": " + message;
                }
            }
        }
        return result;
    }
}
