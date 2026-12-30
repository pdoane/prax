// The Java virtual machine of an Android application.

#include "pr/android_java.h"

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
