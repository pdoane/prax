// The resources of an Android application.

#include "pr/resource_android.h"

#include "pr/alloc.h"
#include "pr/android_java.h"
#include "pr/memory.h"
#include "pr/resource_backend.h"
#include "pr/text_buffer.h"

#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>

namespace pr_impl {

namespace {

// The package's assets, and the Java object that keeps them.
struct AndroidResources : PrResources {
    AAssetManager* assets;
    jobject manager;
};

void destroy(PrResources* resources) {
    AndroidResources* android = static_cast<AndroidResources*>(resources);
    if (JNIEnv* env = prAndroidJavaEnv())
        env->DeleteGlobalRef(android->manager);
    prMemoryFree(android);
}

void closeAsset(void* context, PrByteView) {
    AAsset_close(static_cast<AAsset*>(context));
}

const PrBlob* PR_NULLABLE openResource(PrResources* resources, PrStringView name) {
    PrTextBuffer path{};
    prTextBufferAppend(&path, name);
    prTextBufferAppend(&path, PrStringView{"\0", 1});
    AAsset* asset = AAssetManager_open(static_cast<AndroidResources*>(resources)->assets,
        prTextBufferView(&path).data, AASSET_MODE_BUFFER);
    prTextBufferReset(&path);
    if (asset == nullptr)
        return nullptr;
    // An asset that is stored without compression is mapped from the package, and any other is read into memory.
    const void* bytes = AAsset_getBuffer(asset);
    size_t size = size_t(AAsset_getLength64(asset));
    if (bytes == nullptr && size != 0) {
        AAsset_close(asset);
        return nullptr;
    }
    return prBlobCreate(PrByteView{static_cast<const uint8_t*>(bytes), size}, closeAsset, asset);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrResources* PR_NULLABLE prResourceAndroidCreate(void) {
    JNIEnv* env = prAndroidJavaEnv();
    if (env == nullptr)
        return nullptr;
    jclass type = env->GetObjectClass(prAndroidContext());
    jmethodID getAssets = env->GetMethodID(type, "getAssets", "()Landroid/content/res/AssetManager;");
    env->DeleteLocalRef(type);
    jobject manager = env->CallObjectMethod(prAndroidContext(), getAssets);
    AndroidResources* resources = allocZeroed<AndroidResources>();
    resources->destroyFn = destroy;
    resources->openFn = openResource;
    resources->manager = env->NewGlobalRef(manager);
    resources->assets = AAssetManager_fromJava(env, resources->manager);
    env->DeleteLocalRef(manager);
    return resources;
}
