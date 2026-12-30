// The activity's side of the Android backend.

#include "app/backends/android/src/android_host.h"

#include "pr/alloc.h"
#include "pr/android_java.h"
#include "pr/count_of.h"
#include "pr/mutex.h"
#include "pr/thread.h"

#include <android/input.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

extern "C" int prAndroidCallMain(int argc, char** argv);

namespace pr_impl {

namespace {

// The stack of the thread that runs main(), as large as a process's first thread has.
constexpr size_t kAndroidMainStack = 8 * 1024 * 1024;

// The activity and its messages. `lock` guards the fields, which the main thread and the application's thread share.
struct Host {
    PrMutex lock;
    PrCondition changed;                // `done` or `closed` or `destroyed` changed
    jobject PR_NULLABLE activity;       // a global reference
    AndroidActivityMethods methods;
    ALooper* PR_NULLABLE looper;        // the application's thread's, while it takes messages
    RawArray<AndroidMessage> messages;
    uint64_t sent;                      // the messages sent, and those that the application's thread is through with
    uint64_t taken;
    uint64_t done;
    AndroidMessage configuration;       // a copy of the latest
    bool closed;                        // the run ended, and no message is taken again
    bool destroyed;

    // The program's arguments, which live as long as the process, as main()'s do.
    RawArray<char*> arguments;
    int status;                         // the connection that the program's exit status goes to, or -1
};

Host* host = nullptr;

// Sends a message, and returns its number among them. One that nothing will take is freed.
uint64_t send(AndroidMessage message) {
    prMutexLock(&host->lock);
    bool closed = host->closed;
    if (!closed) {
        host->messages.push(message);
        ++host->sent;
        if (host->looper != nullptr)
            ALooper_wake(host->looper);
    }
    uint64_t number = host->sent;
    prMutexUnlock(&host->lock);
    if (closed)
        androidMessageReset(message);
    return number;
}

// Waits until the application's thread is through with the message `number`, or takes no more.
void wait(uint64_t number) {
    prMutexLock(&host->lock);
    while (!host->closed && host->done < number)
        prConditionWait(&host->changed, &host->lock);
    prMutexUnlock(&host->lock);
}

// Passes what the program writes to its standard output and error, which nothing reads on Android, to the system's log,
// a line at a time.
void* logOutput(void* context) {
    int input = int(intptr_t(context));
    char line[1024];
    size_t size = 0;
    for (;;) {
        ssize_t got = read(input, line + size, sizeof(line) - 1 - size);
        if (got <= 0)
            break;
        size += size_t(got);
        size_t start = 0;
        for (size_t i = 0; i < size; ++i) {
            if (line[i] != '\n')
                continue;
            line[i] = 0;
            __android_log_write(ANDROID_LOG_INFO, "prax", line + start);
            start = i + 1;
        }
        // A line longer than the buffer goes in parts.
        if (start == 0 && size == sizeof(line) - 1) {
            line[size] = 0;
            __android_log_write(ANDROID_LOG_INFO, "prax", line);
            start = size;
        }
        size -= start;
        memmove(line, line + start, size);
    }
    close(input);
    return nullptr;
}

// Returns a connection to `port` of the device, which the runner forwards to the host (tools/build/android.py), or -1.
// The device takes a connection before the host does, and drops what is written to one that closes in between, so the
// runner sends a byte once it has the connection.
int connectTo(int port) {
    int connection = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (connection < 0)
        return -1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(uint16_t(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    timeval patience{.tv_sec = 10};
    setsockopt(connection, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));
    char taken = 0;
    if (connect(connection, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
            read(connection, &taken, 1) == 1)
        return connection;
    close(connection);
    return -1;
}

// Points the standard output and error at the runner that launched the program, over the first of two connections to
// `port`, whose second takes the exit status, or at the system's log for a program that no runner launched.
void redirectOutput(int port) {
    int output = port != 0 ? connectTo(port) : -1;
    if (output >= 0) {
        host->status = connectTo(port);
    } else {
        int ends[2];
        if (pipe(ends) != 0)
            return;
        pthread_t reader;
        if (pthread_create(&reader, nullptr, logOutput, reinterpret_cast<void*>(intptr_t(ends[0]))) != 0) {
            close(ends[0]);
            close(ends[1]);
            return;
        }
        pthread_detach(reader);
        output = ends[1];
    }
    dup2(output, STDOUT_FILENO);
    dup2(output, STDERR_FILENO);
    close(output);
    setvbuf(stdout, nullptr, _IOLBF, 0);
}

// The thread of the program. The process ends with main(), once the activity is gone, since the system starts the
// activity again in place of one whose process ends before it.
void* runMain(void*) {
    int status = prAndroidCallMain(int(host->arguments.count) - 1, host->arguments.data);
    fflush(stdout);
    fflush(stderr);
    if (host->status >= 0) {
        // The runner takes the status once the output ends, and closes the connection.
        int nowhere = open("/dev/null", O_WRONLY | O_CLOEXEC);
        dup2(nowhere, STDOUT_FILENO);
        dup2(nowhere, STDERR_FILENO);
        close(nowhere);
        dprintf(host->status, "%d\n", status);
        char end = 0;
        while (read(host->status, &end, 1) > 0) {
        }
        close(host->status);
    }
    androidHostClose();
    JNIEnv* env = prAndroidJavaEnv();
    if (jobject activity = androidHostActivity(env)) {
        env->CallVoidMethod(activity, host->methods.end);
        env->DeleteLocalRef(activity);
    }
    prMutexLock(&host->lock);
    while (!host->destroyed)
        prConditionWait(&host->changed, &host->lock);
    prMutexUnlock(&host->lock);
    // The virtual machine runs on, and its library's destructors, which exit() would call, abort the process.
    fflush(nullptr);
    _exit(status);
}

// Copies the strings of a Java array, each NUL-terminated, to `out`.
void copyStrings(JNIEnv* env, jobjectArray strings, RawArray<char*>& out) {
    jsize count = env->GetArrayLength(strings);
    for (jsize i = 0; i < count; ++i) {
        jstring string = static_cast<jstring>(env->GetObjectArrayElement(strings, i));
        PrRawString text = prAndroidStringFrom(env, string);
        PrStringView view = prRawStringView(&text);
        char* copy = static_cast<char*>(malloc(view.size + 1));
        if (copy == nullptr)
            abort();
        memcpy(copy, view.data != nullptr ? view.data : "", view.size);
        copy[view.size] = 0;
        out.push(copy);
        prRawStringReset(&text);
        env->DeleteLocalRef(string);
    }
}

void makeHost() {
    if (host != nullptr)
        return;
    host = allocZeroed<Host>();
    prMutexInit(&host->lock);
    prConditionInit(&host->changed);
    host->status = -1;
}

// ---------------------------------------------------------------------------------------------------------------------
// The native methods of PraxActivity, which the main thread calls

void nativeStart(JNIEnv* env, jclass, jobject activity,
        jobject application, jobjectArray arguments, jobjectArray environment, jint outputPort) {
    makeHost();
    prAndroidJavaSet(env, application);
    host->activity = env->NewGlobalRef(activity);
    jclass type = env->GetObjectClass(activity);
    host->methods = AndroidActivityMethods{
        .textInput = env->GetMethodID(type, "textInput", "(ZIFFFF)V"),
        .end = env->GetMethodID(type, "end", "()V"),
        .openUrl = env->GetMethodID(type, "openUrl", "(Ljava/lang/String;)Z"),
        .setHeadroom = env->GetMethodID(type, "setHeadroom", "(FF)V"),
        .setGoesBack = env->GetMethodID(type, "setGoesBack", "(Z)V"),
        .setAwake = env->GetMethodID(type, "setAwake", "(Z)V"),
        .setOrientation = env->GetMethodID(type, "setOrientation", "(I)V"),
        .haptic = env->GetMethodID(type, "haptic", "(I)V"),
        .setHiddenBars = env->GetMethodID(type, "setHiddenBars", "(ZZ)V"),
        .clipboard = env->GetMethodID(type, "clipboard", "()[Ljava/lang/String;"),
        .setClipboard = env->GetMethodID(type, "setClipboard", "(Ljava/lang/String;Ljava/lang/String;)V"),
    };
    env->DeleteLocalRef(type);
    RawArray<char*> variables;
    copyStrings(env, environment, variables);
    for (uint32_t i = 0; i < variables.count; ++i) {
        // putenv keeps the string, which lives as long as the process.
        putenv(variables.data[i]);
    }
    variables.reset();
    copyStrings(env, arguments, host->arguments);
    host->arguments.push(nullptr);

    redirectOutput(outputPort);
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, kAndroidMainStack);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_t thread;
    if (pthread_create(&thread, &attributes, runMain, nullptr) != 0)
        abort();
    pthread_attr_destroy(&attributes);
}

void nativeCommand(JNIEnv* env, jclass, jint command) {
    send(AndroidMessage{.kind = AndroidMessageKind_Command, .command = AndroidCommand(command)});
    if (command != AndroidCommand_Destroy)
        return;
    prMutexLock(&host->lock);
    jobject activity = host->activity;
    host->activity = nullptr;
    host->destroyed = true;
    prConditionBroadcast(&host->changed);
    prMutexUnlock(&host->lock);
    env->DeleteGlobalRef(activity);
}

void nativeSurface(JNIEnv* env, jclass, jobject surface, jint width, jint height) {
    AndroidMessage message{.kind = AndroidMessageKind_Surface};
    message.surface.window = surface != nullptr ? ANativeWindow_fromSurface(env, surface) : nullptr;
    message.surface.extent = PrVec2{float(width), float(height)};
    bool lost = message.surface.window == nullptr;
    uint64_t number = send(message);
    // The system frees the surface as this returns.
    if (lost)
        wait(number);
}

void nativeRedraw(JNIEnv*, jclass) {
    send(AndroidMessage{.kind = AndroidMessageKind_Redraw});
}

void nativeConfiguration(JNIEnv* env, jclass, jfloat density,
        jfloat fontScale, jint widthDp, jint heightDp, jboolean night, jint rotation, jfloat refreshRate,
        jfloat headroom, jfloat potentialHeadroom, jboolean wideGamut, jboolean extendedRange, jint touchPoints,
        jboolean mouse, jstring languages, jstring timeZone) {
    makeHost();
    AndroidMessage message{.kind = AndroidMessageKind_Configuration};
    message.configuration = AndroidConfiguration{
        .density = density,
        .fontScale = fontScale,
        .screen = PrVec2{float(widthDp), float(heightDp)},
        .night = night != JNI_FALSE,
        .rotation = rotation,
        .refreshRate = refreshRate,
        .headroom = headroom,
        .potentialHeadroom = potentialHeadroom,
        .wideGamut = wideGamut != JNI_FALSE,
        .extendedRange = extendedRange != JNI_FALSE,
        .pointers = {.touchPoints = uint8_t(touchPoints), .mouse = mouse != JNI_FALSE},
    };
    message.text = prAndroidStringFrom(env, languages);
    message.more = prAndroidStringFrom(env, timeZone);
    prMutexLock(&host->lock);
    androidMessageReset(host->configuration);
    host->configuration = message;
    host->configuration.text = prRawStringClone(&message.text);
    host->configuration.more = prRawStringClone(&message.more);
    prMutexUnlock(&host->lock);
    send(message);
}

void nativeInsets(JNIEnv*, jclass, jint left, jint top, jint right, jint bottom, jint ime) {
    AndroidMessage message{.kind = AndroidMessageKind_Insets};
    message.insets = AndroidInsets{.left = left, .top = top, .right = right, .bottom = bottom, .ime = ime};
    send(message);
}

void nativeLowMemory(JNIEnv*, jclass) {
    send(AndroidMessage{.kind = AndroidMessageKind_LowMemory});
}

void nativeMotion(JNIEnv* env, jclass, jint action, jint actionButton,
        jint buttons, jint meta, jfloat horizontal, jfloat vertical, jint count, jintArray ids, jintArray tools,
        jfloatArray values, jlong time) {
    // The values of each pointer, in the order that PraxActivity.motion writes them.
    constexpr int kValues = 7;
    AndroidMessage message{.kind = AndroidMessageKind_Motion};
    message.motion.time = double(time);
    AndroidMotion& motion = message.motion.motion;
    motion = AndroidMotion{};
    motion.action = action;
    motion.actionButton = actionButton;
    motion.buttons = buttons;
    motion.modifiers = androidModifiersOf(meta);
    motion.scroll = PrVec2{horizontal, vertical};
    motion.count = uint32_t(count) < kAndroidMotionPointers ? uint32_t(count) : kAndroidMotionPointers;
    int32_t pointerIds[kAndroidMotionPointers];
    int32_t pointerTools[kAndroidMotionPointers];
    float pointerValues[kAndroidMotionPointers * kValues];
    env->GetIntArrayRegion(ids, 0, jsize(motion.count), pointerIds);
    env->GetIntArrayRegion(tools, 0, jsize(motion.count), pointerTools);
    env->GetFloatArrayRegion(values, 0, jsize(motion.count) * kValues, pointerValues);
    for (uint32_t i = 0; i < motion.count; ++i) {
        const float* of = pointerValues + i * kValues;
        motion.pointers[i] = AndroidMotionPointer{
            .id = pointerIds[i],
            .tool = pointerTools[i],
            .position = PrVec2{of[0], of[1]},
            .pressure = of[2],
            .touchMajor = of[3],
            .touchMinor = of[4],
            .tilt = of[5],
            .orientation = of[6],
        };
    }
    send(message);
}

void nativeKey(JNIEnv* env, jclass, jint action, jint keycode,
        jint meta, jint repeat, jint character, jstring text, jboolean types, jlong time) {
    AndroidMessage message{.kind = AndroidMessageKind_Key};
    message.key = AndroidKeyPress{
        .time = double(time),
        .keycode = keycode,
        .meta = meta,
        .down = action == AKEY_EVENT_ACTION_DOWN,
        .repeat = repeat > 0,
        .types = types != JNI_FALSE,
        .character = character,
    };
    message.text = prAndroidStringFrom(env, text);
    send(message);
}

void nativeText(JNIEnv* env, jclass, jint kind, jstring text, jint selectionStart, jint selectionEnd) {
    AndroidMessage message{.kind = AndroidMessageKind_Text};
    message.text = prAndroidStringFrom(env, text);
    message.input.kind = AndroidText(kind);
    // Java counts the selection in UTF-16 units, and Prax in bytes.
    PrStringView view = prRawStringView(&message.text);
    message.input.selection = PrAppTextRange{
        .start = androidByteOffset(view, uint32_t(selectionStart)),
        .end = androidByteOffset(view, uint32_t(selectionEnd)),
    };
    send(message);
}

// The native methods, by their names and their signatures in Java.
template <typename Function>
JNINativeMethod nativeMethod(const char* name, const char* signature, Function* function) {
    return JNINativeMethod{name, signature, reinterpret_cast<void*>(function)};
}

} // namespace

bool androidHostPresent() {
    return host != nullptr;
}

void androidHostOpen(ALooper* looper) {
    prMutexLock(&host->lock);
    host->looper = looper;
    prMutexUnlock(&host->lock);
}

void androidHostClose() {
    prMutexLock(&host->lock);
    host->looper = nullptr;
    host->closed = true;
    RawArray<AndroidMessage> left = host->messages;
    host->messages = RawArray<AndroidMessage>{};
    prConditionBroadcast(&host->changed);
    prMutexUnlock(&host->lock);
    for (uint32_t i = 0; i < left.count; ++i)
        androidMessageReset(left.data[i]);
    left.reset();
}

RawArray<AndroidMessage> androidHostTake() {
    prMutexLock(&host->lock);
    RawArray<AndroidMessage> messages = host->messages;
    host->messages = RawArray<AndroidMessage>{};
    host->taken = host->sent;
    prMutexUnlock(&host->lock);
    return messages;
}

void androidHostDone() {
    prMutexLock(&host->lock);
    host->done = host->taken;
    prConditionBroadcast(&host->changed);
    prMutexUnlock(&host->lock);
}

void androidMessageReset(AndroidMessage& message) {
    if (message.kind == AndroidMessageKind_Surface && message.surface.window != nullptr)
        ANativeWindow_release(message.surface.window);
    prRawStringReset(&message.text);
    prRawStringReset(&message.more);
}

AndroidMessage androidHostConfiguration() {
    prMutexLock(&host->lock);
    AndroidMessage copy = host->configuration;
    copy.text = prRawStringClone(&host->configuration.text);
    copy.more = prRawStringClone(&host->configuration.more);
    prMutexUnlock(&host->lock);
    return copy;
}

jobject PR_NULLABLE androidHostActivity(JNIEnv* env) {
    prMutexLock(&host->lock);
    jobject activity = host->activity != nullptr ? env->NewLocalRef(host->activity) : nullptr;
    prMutexUnlock(&host->lock);
    return activity;
}

const AndroidActivityMethods& androidActivityMethods() {
    return host->methods;
}

} // namespace pr_impl

using namespace pr_impl;

// Registers the native methods as the activity loads the program's library, which fails there if one's signature is not
// the activity's.
jint JNI_OnLoad(JavaVM* machine, void*) {
    JNIEnv* env = nullptr;
    if (machine->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK)
        return JNI_ERR;
    jclass type = env->FindClass("org/prax/app/PraxActivity");
    if (type == nullptr)
        return JNI_ERR;
    const JNINativeMethod methods[] = {
        nativeMethod("nativeStart",
            "(Lorg/prax/app/PraxActivity;Landroid/content/Context;[Ljava/lang/String;[Ljava/lang/String;I)V",
            nativeStart),
        nativeMethod("nativeCommand", "(I)V", nativeCommand),
        nativeMethod("nativeSurface", "(Landroid/view/Surface;II)V", nativeSurface),
        nativeMethod("nativeRedraw", "()V", nativeRedraw),
        nativeMethod("nativeConfiguration", "(FFIIZIFFFZZIZLjava/lang/String;Ljava/lang/String;)V",
            nativeConfiguration),
        nativeMethod("nativeInsets", "(IIIII)V", nativeInsets),
        nativeMethod("nativeLowMemory", "()V", nativeLowMemory),
        nativeMethod("nativeMotion", "(IIIIFFI[I[I[FJ)V", nativeMotion),
        nativeMethod("nativeKey", "(IIIIILjava/lang/String;ZJ)V", nativeKey),
        nativeMethod("nativeText", "(ILjava/lang/String;II)V", nativeText),
    };
    jint registered = env->RegisterNatives(type, methods, jint(countOf(methods)));
    env->DeleteLocalRef(type);
    return registered == JNI_OK ? JNI_VERSION_1_6 : JNI_ERR;
}
