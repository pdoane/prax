# Embedding Prax

`embed/` holds applications of other toolkits that use a part of Prax. Each owns its window, its event loop and its
input, and starts itself. None uses a backend of `lib/app`.

| Host | Systems | Shows |
| --- | --- | --- |
| `embed_swiftui` | macOS, iOS, tvOS, visionOS | a view of Prax's in a SwiftUI application, and on visionOS an immersive space |
| `embed_web` | the web | a view of Prax's in the canvas of an ordinary page, which loads it as a JavaScript module |
| `embed_android` | Android | a view of Prax's in an application whose activity is its own |
| `embed_qt` | macOS, Windows, Linux (X11) | a view of Prax's in a Qt application |
| `draw_sdl` | macOS, Windows, Linux | `lib/draw` on SDL's GPU API, through a device that the application writes |

`./dev.sh embed <host>` builds and runs one. The project takes Prax's source through FetchContent with Prax's default
options, as an application does, so Prax's own build never needs another toolkit. A host is built where its toolkit is
installed: Qt 6, SDL 3.4, or Xcode.

## What a host gives

Every host but `draw_sdl` shares a view (`embed_view.h`) made of `lib/gpu`, `lib/draw` and `lib/ui`. A host gives it:

- **A surface.** `PrSurface` names the native object to present to, such as an `NSView` (`pr/surface.h`).
- **A size**, in logical pixels, and the display's pixel ratio.
- **Input**, as `lib/app`'s events. They are types alone, which any host fills in.
- **Java**, on Android: the virtual machine and the application's `Context` (`pr/android_java.h`), which Prax's backends
  call the system's classes through.
- **A font**, where the system gives an application none, as a browser does.
- **Frames.** The view says whether it wants another, and the host draws one at the display's next refresh.

On visionOS, the SwiftUI host also owns an immersive space. It gives the space's layer renderer to a session of
`lib/surface`, and `lib/gpu` draws the session's frames (`swiftui/immersive.cpp`) with a shader of the host's own.

`draw_sdl` goes a layer lower. `gpu_sdl.cpp` implements the device interface of `lib/gpu` (`pr/gpu_backend.h`) with
what `lib/draw`'s triangles renderer calls, so the program links none of `lib/gpu`'s backends.

## The check

Every build reads each host's link line, and fails if it has a library that the host does without (`commands.py`). That
keeps the libraries independent of each other. `./dev.sh embed --build` checks every host. CI's nightly run checks
`embed_qt` and `draw_sdl` on Linux.
