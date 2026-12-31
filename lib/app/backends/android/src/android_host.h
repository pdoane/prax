// The activity's side of the Android backend: what PraxActivity calls on the main thread, which waits in a queue for
// the application's thread, and the thread that runs the program's main().

#pragma once

#include "pr/app_pointers.h"
#include "pr/base.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"

#include "app/backends/android/src/android_input.h"
#include "app/backends/android/src/android_lifecycle.h"

#include <android/looper.h>
#include <android/native_window.h>
#include <jni.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What the activity reports of its configuration and its display.
struct AndroidConfiguration {
    float density;              // pixels per logical pixel, which Android calls a dp
    float fontScale;
    PrVec2 screen;              // logical pixels
    bool night;
    int32_t rotation;           // quarter turns from the display's natural orientation
    float refreshRate;

    // The display's color: how many times SDR white it shows now and at most, and whether it shows Display P3. With
    // `extendedRange` the system shows a surface's colors past SDR's, relative to SDR white (setHeadroom).
    float headroom;
    float potentialHeadroom;
    bool wideGamut;
    bool extendedRange;

    PrAppPointers pointers;
};

// The kinds of text of the input method, as ContentView has them.
enum {
    AndroidText_Text,
    AndroidText_Composition,
    AndroidText_CompositionEnd,
};
typedef uint8_t AndroidText;

// A key's press, repeat or release.
struct AndroidKeyPress {
    double time;                // the system's uptime, in milliseconds
    int32_t keycode;
    int32_t meta;
    bool down;
    bool repeat;
    bool types;                 // the key types its text
    int32_t character;          // what the key types without modifiers, or 0
};

// The kinds of message, by what the activity calls.
enum {
    AndroidMessageKind_Command,
    AndroidMessageKind_Surface,
    AndroidMessageKind_Redraw,
    AndroidMessageKind_Configuration,
    AndroidMessageKind_Insets,
    AndroidMessageKind_LowMemory,
    AndroidMessageKind_Motion,
    AndroidMessageKind_Key,
    AndroidMessageKind_Text,
};
typedef uint8_t AndroidMessageKind;

// A message from the activity. `text` and `more` are owned: a key's or an input method's text, or a configuration's
// languages and time zone.
struct AndroidMessage {
    AndroidMessageKind kind;
    union {
        AndroidCommand command;
        struct {
            ANativeWindow* PR_NULLABLE window;  // a reference, which the message hands over
            PrVec2 extent;                      // pixels
        } surface;
        AndroidConfiguration configuration;
        AndroidInsets insets;
        struct {
            AndroidMotion motion;
            double time;                        // the system's uptime, in milliseconds
        } motion;
        AndroidKeyPress key;
        struct {
            AndroidText kind;
            PrAppTextRange selection;
        } input;
    };
    PrRawString text;
    PrRawString more;
};

// True in a process that an activity started.
bool androidHostPresent();

// Begins the delivery of the activity's messages to the calling thread, whose `looper` each message wakes, and ends it.
// What came before it began waits for it. After it ends, messages are dropped, and the activity waits for nothing.
void androidHostOpen(ALooper* looper);
void androidHostClose();

// Takes the messages that wait, in order. The caller frees each (androidMessageReset) as it is through with it, and
// says so of them all at once (androidHostDone): until then the main thread waits in the loss of a surface.
RawArray<AndroidMessage> androidHostTake();
void androidHostDone();
void androidMessageReset(AndroidMessage& message);

// Returns a copy of the latest configuration that the activity sent, which it sends before it starts the program. The
// caller frees it.
AndroidMessage androidHostConfiguration();

// The activity, for the calling thread's `env`, or null once it is destroyed. The caller deletes the reference.
jobject PR_NULLABLE androidHostActivity(JNIEnv* env);

// The methods of the activity that the backend calls, by name.
struct AndroidActivityMethods {
    jmethodID textInput;
    jmethodID end;
    jmethodID openUrl;
    jmethodID setHeadroom;
    jmethodID setGoesBack;
    jmethodID setAwake;
    jmethodID setOrientation;
    jmethodID haptic;
    jmethodID setHiddenBars;
    jmethodID clipboard;
    jmethodID setClipboard;
};
const AndroidActivityMethods& androidActivityMethods();

} // namespace pr_impl

PR_ASSUME_NONNULL_END
