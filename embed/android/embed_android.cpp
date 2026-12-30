// The native half of PraxView.java: the view that embed/'s hosts share, over the surface of an Android view.

#include "pr/android_java.h"
#include "pr/count_of.h"

#include "embed/embed_view.h"

#include <android/input.h>
#include <android/native_window_jni.h>

using namespace pr;

namespace {

struct Host {
    EmbedView* view;
    jobject java;           // the PraxView, a global reference
    jmethodID wake;
    ANativeWindow* window;  // null while the view has no surface
    int width;              // in pixels
    int height;
};

Host* of(jlong handle) {
    return reinterpret_cast<Host*>(handle);
}

// The view wakes its host from any thread, which prAndroidJavaEnv attaches to the virtual machine.
void wake(void* context) {
    Host* host = static_cast<Host*>(context);
    JNIEnv* env = prAndroidJavaEnv();
    env->CallVoidMethod(host->java, host->wake);
    prAndroidJavaThrew(env);
}

jlong create(JNIEnv* env, jobject view, jobject application) {
    // Prax's backends reach the system's Java classes, such as those of its fonts, through these two.
    prAndroidJavaSet(env, application);
    Host* host = new Host{};
    host->java = env->NewGlobalRef(view);
    host->wake = env->GetMethodID(env->GetObjectClass(view), "wake", "()V");
    host->view = embedViewCreate(wake, host);
    return reinterpret_cast<jlong>(host);
}

void takeSurface(JNIEnv* env, jclass, jlong handle, jobject surface, jint width, jint height) {
    Host* host = of(handle);
    embedViewReleaseSurface(host->view);
    if (host->window != nullptr)
        ANativeWindow_release(host->window);
    host->window = surface != nullptr ? ANativeWindow_fromSurface(env, surface) : nullptr;
    host->width = width;
    host->height = height;
}

void destroy(JNIEnv* env, jclass type, jlong handle) {
    Host* host = of(handle);
    takeSurface(env, type, handle, nullptr, 0, 0);
    embedViewDestroy(host->view);
    env->DeleteGlobalRef(host->java);
    delete host;
}

jboolean frame(JNIEnv*, jclass, jlong handle, jfloat density) {
    Host* host = of(handle);
    PrSurface surface{.kind = PrSurfaceKind_AndroidWindow, .handle = host->window};
    PrVec2 extent{float(host->width) / density, float(host->height) / density};
    return embedViewFrame(host->view, surface, extent, density);
}

// `action` is a MotionEvent's, which android/input.h names too.
void touch(JNIEnv*, jclass, jlong handle, jint action, jint id, jfloat x, jfloat y) {
    PrAppEventKind kind = PrAppEventKind_PointerMove;
    switch (action) {
        case AMOTION_EVENT_ACTION_DOWN:
        case AMOTION_EVENT_ACTION_POINTER_DOWN:
            kind = PrAppEventKind_PointerDown;
            break;
        case AMOTION_EVENT_ACTION_UP:
        case AMOTION_EVENT_ACTION_POINTER_UP:
            kind = PrAppEventKind_PointerUp;
            break;
        case AMOTION_EVENT_ACTION_CANCEL:
            kind = PrAppEventKind_PointerCancel;
            break;
        default:
            break;
    }
    embedViewPointer(of(handle)->view, kind, PrAppPointerType_Touch, uint32_t(id), PrVec2{x, y});
}

jint count(JNIEnv*, jclass, jlong handle) {
    return jint(embedViewCount(of(handle)->view));
}

void setCount(JNIEnv*, jclass, jlong handle, jint value) {
    embedViewSetCount(of(handle)->view, uint32_t(value));
}

} // namespace

// Gives PraxView its native methods as it loads the library.
jint JNI_OnLoad(JavaVM* machine, void*) {
    JNIEnv* env = nullptr;
    if (machine->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK)
        return JNI_ERR;
    const JNINativeMethod methods[] = {
        {"create", "(Landroid/content/Context;)J", reinterpret_cast<void*>(create)},
        {"destroy", "(J)V", reinterpret_cast<void*>(destroy)},
        {"surface", "(JLandroid/view/Surface;II)V", reinterpret_cast<void*>(takeSurface)},
        {"frame", "(JF)Z", reinterpret_cast<void*>(frame)},
        {"touch", "(JIIFF)V", reinterpret_cast<void*>(touch)},
        {"count", "(J)I", reinterpret_cast<void*>(count)},
        {"setCount", "(JI)V", reinterpret_cast<void*>(setCount)},
    };
    jclass type = env->FindClass("org/prax/embed/PraxView");
    if (type == nullptr || env->RegisterNatives(type, methods, jint(countOf(methods))) != JNI_OK)
        return JNI_ERR;
    return JNI_VERSION_1_6;
}
