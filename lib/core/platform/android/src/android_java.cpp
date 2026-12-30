// The Java virtual machine of an Android application.

#include "pr/android_java.h"

#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/raw_array.h"
#include "pr/utf8.h"

#include <pthread.h>

namespace pr_impl {

namespace {

// Written once, before the program runs, and read by any thread after.
Atomic<JavaVM*> virtualMachine;
Atomic<jobject> applicationContext;

// The key whose destructor detaches a thread that prAndroidJavaEnv attached, as the thread ends.
pthread_key_t detachKey;
pthread_once_t detachOnce = PTHREAD_ONCE_INIT;

void detachThread(void* machine) {
    static_cast<JavaVM*>(machine)->DetachCurrentThread();
}

void makeDetachKey() {
    pthread_key_create(&detachKey, detachThread);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prAndroidJavaSet(JNIEnv* env, jobject context) {
    if (virtualMachine.load() != nullptr)
        return;
    JavaVM* machine = nullptr;
    if (env->GetJavaVM(&machine) != JNI_OK)
        return;
    applicationContext.store(env->NewGlobalRef(context));
    virtualMachine.store(machine);
}

JNIEnv* PR_NULLABLE prAndroidJavaEnv(void) {
    JavaVM* machine = virtualMachine.load();
    if (machine == nullptr)
        return nullptr;
    JNIEnv* env = nullptr;
    if (machine->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK)
        return env;
    if (machine->AttachCurrentThread(&env, nullptr) != JNI_OK)
        return nullptr;
    pthread_once(&detachOnce, makeDetachKey);
    pthread_setspecific(detachKey, machine);
    return env;
}

jobject PR_NULLABLE prAndroidContext(void) {
    return applicationContext.load();
}

jclass PR_NULLABLE prAndroidJavaClass(JNIEnv* env, PrStringView name) {
    jobject context = prAndroidContext();
    if (context == nullptr)
        return nullptr;
    jclass contextType = env->GetObjectClass(context);
    jobject loader = env->CallObjectMethod(context,
        env->GetMethodID(contextType, "getClassLoader", "()Ljava/lang/ClassLoader;"));
    env->DeleteLocalRef(contextType);
    jclass loaderType = env->GetObjectClass(loader);
    jstring wanted = prAndroidStringTo(env, name);
    jobject found = env->CallObjectMethod(loader,
        env->GetMethodID(loaderType, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;"), wanted);
    env->DeleteLocalRef(wanted);
    env->DeleteLocalRef(loaderType);
    env->DeleteLocalRef(loader);
    return prAndroidJavaThrew(env) ? nullptr : static_cast<jclass>(found);
}

bool prAndroidJavaThrew(JNIEnv* env) {
    if (!env->ExceptionCheck())
        return false;
    env->ExceptionClear();
    return true;
}

PrRawString prAndroidStringFrom(JNIEnv* env, jstring PR_NULLABLE string) {
    if (string == nullptr)
        return prRawStringNull();
    uint32_t count = uint32_t(env->GetStringLength(string));
    if (count == 0)
        return prRawStringEmpty();
    RawArray<uint16_t> units;
    units.resize(count);
    env->GetStringRegion(string, 0, jsize(count), units.data);
    RawArray<char> text;
    text.resize(prWtf8FromUtf16(units.data, count, nullptr, 0));
    prWtf8FromUtf16(units.data, count, text.data, text.count);
    PrRawString copy = prRawStringCopy(PrStringView{text.data, text.count});
    text.reset();
    units.reset();
    return copy;
}

jstring PR_NULLABLE prAndroidStringTo(JNIEnv* env, PrStringView text) {
    if (text.data == nullptr)
        return nullptr;
    uint32_t count = prWtf8ToUtf16(text, nullptr, 0);
    if (count == kPrWtf8Invalid)
        return nullptr;
    RawArray<uint16_t> units;
    units.resize(count != 0 ? count : 1);
    prWtf8ToUtf16(text, units.data, count);
    jstring string = env->NewString(units.data, jsize(count));
    units.reset();
    return string;
}

jobjectArray PR_NULLABLE prAndroidByteArraysTo(JNIEnv* env, const PrByteView* PR_NULLABLE blocks, uint32_t count) {
    jclass bytes = env->FindClass("[B");
    jobjectArray array = env->NewObjectArray(jsize(count), bytes, nullptr);
    env->DeleteLocalRef(bytes);
    for (uint32_t i = 0; i < count && array != nullptr; ++i) {
        PrByteView block = blocks[i];
        PR_ASSERT(block.size <= INT32_MAX);
        jbyteArray copy = env->NewByteArray(jsize(block.size));
        if (copy == nullptr)
            break;
        env->SetByteArrayRegion(copy, 0, jsize(block.size), reinterpret_cast<const jbyte*>(block.data));
        env->SetObjectArrayElement(array, jsize(i), copy);
        env->DeleteLocalRef(copy);
    }
    return prAndroidJavaThrew(env) ? nullptr : array;
}
