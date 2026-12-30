// The Java virtual machine of an Android application: a helper of Android, which core provides there for any code that
// calls the system's Java classes. A program that no activity started, such as a test that the shell runs, has none.

#pragma once

#include "pr/base.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"

#include <jni.h>

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Sets the process's virtual machine and its application's android.content.Context, which it holds from then on. What
// starts the program, such as lib/app's activity, calls it once, before the program runs.
void prAndroidJavaSet(JNIEnv* env, jobject context);

// Returns the calling thread's JNI environment, or null without a virtual machine. A thread that the virtual machine
// does not know is attached to it, and detached as the thread ends. Such a thread has no caller in Java that frees its
// local references, so the code that makes them deletes them.
JNIEnv* PR_NULLABLE prAndroidJavaEnv(void);

// Returns the application's Context, a global reference that lives as long as the process, or null without a virtual
// machine.
jobject PR_NULLABLE prAndroidContext(void);

// Returns the text of a Java string, or the null string for null, and a Java string of `text`, a local reference, or
// null for the null view or without memory. They convert between UTF-8 and Java's UTF-16, keeping a lone surrogate
// (prWtf8FromUtf16), where JNI's own UTF-8 functions encode NUL and what is past U+FFFF in a way of their own.
PrRawString prAndroidStringFrom(JNIEnv* env, jstring PR_NULLABLE string);
jstring PR_NULLABLE prAndroidStringTo(JNIEnv* env, PrStringView text);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
