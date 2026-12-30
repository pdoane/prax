# Prax

**Theory put into practice.**

Prax, from praxis, is a collection of C libraries written in C++ for developing GUI applications and games. They
provide cross-platform abstractions, implementations of specifications, and opinionated layers on top that make
development easier and applications more consistent.

The libraries are layered so that applications can take the parts that they need. Consider text rendering:

 - lib/font provides the raw paths and metrics for a glyph
 - lib/draw rasterizes those paths
 - lib/text adds text shaping, bidirectional support, character transformation, and line breaking
 - lib/layout provides full CSS layout algorithms: inline, flexbox, grids, flow, and tables

The result is web quality layout and rendering made available without a browser. Then lib/ui adds
an immediate mode framework on top, improving ergonomics and performance.

Prax can be embedded in an existing application or be the base of a standalone one. For example, an application can
link the compression library it already uses or plug in its own GPU abstraction layer, and Prax has built-in
implementations so that it needs few external dependencies. The same application can run on desktop, mobile, and the
web.

## How it fits together

The libraries, by area. The first comment of each library's `CMakeLists.txt` says what it holds.

| area | libraries |
| --- | --- |
| Foundation | `core`, `simd`, `file`, `resource`, `task`, `cache`, `storage`, `credential`, `digest`, `webidl`, `command`, `undo` |
| System | `app`, `app_host`, `gpu`, `audio`, `media`, `process` |
| Networking | `net`, `tls`, `http`, `dns`, `websocket`, `fetch`, `xhr`, `url`, `mime`, `mcp`, `sasl`, `oauth`, `imap`, `smtp`, `mail` |
| Data | `json`, `xml`, `compress`, `image`, `color`, `geom`, `charset`, `locale`, `unicode`, `html_entity` |
| Formats | `png`, `jpeg`, `gif`, `webp`, `av1`, `isobmff`, `heif`, `bmp`, `ico`, `tiff`, `ccitt`, `jbig2`, `jpeg2000`, `hdr`, `qoi`, `tga`, `psd`, `exr`, `ktx`, `dds`, `basis`, `bc`, `etc2`, `emjc`, `deflate`, `brotli`, `lzfse`, `lz4`, `zstd`, `zip`, and `coding`, the primitives that their coders share |
| Text | `font`, `font_bundle`, `text`, `text_edit`, `text_view`, `syntax`, `regex`, `text_diff` |
| Graphics | `path`, `texture`, `draw`, `canvas`, `lottie` |
| Documents | `css`, `dom`, `layout`, `html`, `svg`, `mathml`, `tex`, `markdown` |
| Developer tools | `lsp`, `dap`, `vterm` |
| Interface | `ui`, `icons`, `forma`, `components/kit`, `text_editor`, `terminal` |

**Verified.** WPT, the test suites of CommonMark, GFM, resvg and the Lottie players, and Prax's own suites check
conformance. Benchmarks measure immediate-mode frames and dynamic retained documents.

## Status

Prax is approaching pre-alpha on macOS, iOS, tvOS, visionOS, Windows, Linux, Android and the web. The suites' scoreboards
(`suites/*/scoreboard.md`) record what passes.

Coming soon:

- **3D.** A scene renderer, composed with 2D in one frame.
- **Audio and video.** Audio devices and the Web Audio API, synthesis, recording an application to video, reading
  video and audio files.
- **Accessibility.** The semantics of a UI and of a document (roles, names, states, focus and actions).
- **Applications.** A semantic tree of each window, for automation and accessibility.

## Usage

Prax runs on these systems, and configuring a build for anything older fails:

| System | Oldest version | Processor |
| --- | --- | --- |
| macOS | 14 | Apple Silicon |
| iOS and tvOS | 17 | arm64 |
| visionOS | 2 | arm64 |
| Windows | 10, version 1809 | arm64, or x86-64 with AVX2 (x86-64-v3) |
| Linux | | arm64, or x86-64 with AVX2 (x86-64-v3) |
| Android | 10 | arm64 |
| The web | | WebAssembly with SIMD |

A build needs CMake 3.28 or newer, a C17 and C++20 compiler (MSVC on Windows), Git, and Python 3.

On Apple's systems, Xcode's Metal Toolchain (`xcodebuild -downloadComponent MetalToolchain`) compiles the shaders. Without
it, a program holds their source, and compiles them as it creates them. `PR_GPU_METAL_SHADER_SOURCE` chooses
either.

Python generates Prax's tables, such as Unicode's and CLDR's data and the web's specifications, during the build. They
are kept in `third_party/generated`, which every build on the machine reuses.

On Linux, the system provides the libraries of its window systems, fonts and sound. A build needs their development packages,
which Ubuntu names:

```sh
apt-get install pkg-config libxcb1-dev libxcb-xkb-dev libxcb-randr0-dev libxcb-present-dev libxcb-xfixes0-dev \
    libxcb-shape0-dev libxcb-xinput-dev libxcb-cursor-dev libxkbcommon-dev libxkbcommon-x11-dev libwayland-dev \
    wayland-protocols libdecor-0-dev libfontconfig-dev libpulse-dev libssl-dev
```

A build without one of the backends (the `PR_<MODULE>_<BACKEND>` options below) needs none of its packages. The tests of
the system's fonts need a font for Han text and one for emoji, such as `fonts-noto-cjk` and `fonts-noto-color-emoji`.

The build fetches its dependencies at pinned releases and checks each against its hash (`cmake/dependencies.cmake`),
and the sources of its generated data at pinned commits (`tools/fetch/checkouts.py`). `PR_INTL_LANGUAGES` lists the
languages whose locale data `lib/intl` keeps, as `en;ja`, and `PR_TEXT_HYPHEN_LANGUAGES` those whose hyphenation rules
`lib/text` builds in; each keeps every language's by default. To use your own copy of a dependency, set
`FETCHCONTENT_SOURCE_DIR_<NAME>` to its source directory.

- Each library is a CMake target named for its module (`prax::draw`, `prax::layout`), or for its module and language
  binding (`prax::html_js`).
- A target links the libraries it depends on, so a program names only the ones it calls.
- An interface module's library contains only the interface, so a program that provides its own implementation
  includes none of Prax's. Each backend that the build enables (the `PR_<MODULE>_<BACKEND>` options below) is a
  separate library, `prax::<module>_<backend>`. A program links the backend it wants, or links the module's selector,
  `prax::<module>_select`, which links every enabled backend and chooses among them at run time.
- The applications in `examples/` and `apps/` are built this way; `examples/draw_gallery` is the smallest.

Add the source tree to a project with FetchContent:

```cmake
include(FetchContent)
FetchContent_Declare(prax GIT_REPOSITORY <repository> GIT_TAG <commit>)
FetchContent_MakeAvailable(prax)

target_link_libraries(app PRIVATE prax::app prax::draw prax::text)
```

Or build and install the libraries, and find the package:

```sh
cmake -S prax -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix /opt/prax
```

```cmake
find_package(prax 0.1 REQUIRED COMPONENTS app draw text)
```

The libraries are static, and compiled without link-time optimization. To have it, set
`CMAKE_INTERPROCEDURAL_OPTIMIZATION` in the project that adds the source tree, or as the package is built, and link the
program with the same compiler.

On Apple platforms, the linker warns when a link line repeats a static library;
`set(CMAKE_LINK_LIBRARIES_STRATEGY REORDER_FREELY)` in the program's project avoids it. Link the program with
`-Wl,-dead_strip_dylibs` there too, so that it loads only the system libraries of the platform codecs that it
creates, such as Apple's Compression library. On Windows, link the program
with `/STACK:8388608`, which reserves 8 MB of stack for each thread that does not choose its own size, and with
Emscripten, link it with `-sSTACK_SIZE=8388608`. The library's
recursion limits assume that much, as macOS and Linux give a main thread. The options:

| option | default | what it does |
| --- | --- | --- |
| `PR_CHARSET_LEGACY` | `ON` | decodes and encodes the Encoding Standard's legacy single-byte and multi-byte charsets; if it is off, a program has only UTF-8, UTF-16, replacement and x-user-defined |
| `PR_<MODULE>_<BACKEND>` | see below | builds a backend of a module's interface as the library `prax::<module>_<backend>` |
| `PR_INSTALL` | `ON` when Prax is the top-level project | generates the install rules and the CMake package |
| `PR_PLATFORM_MIMALLOC` | `OFF` | allocates with mimalloc instead of the C library |
| `PR_PLATFORM_THREADS` | `ON`, and `OFF` on the web | starts threads; without them, the program runs on one thread |
| `PR_USER_CONFIG` | | binds platform facilities at compile time from a header |
| `PR_SLANGC` | | the Slang compiler to use instead of the release the build fetches |
| `PR_DOWNLOAD_DIR` | the environment variable of that name, or else `prax/downloads` in the user's cache directory | the download cache that builds share; empty disables it |

A backend is on by default where the interface's selector may choose it as its Default (`pr/<module>_select.h`). The
rest, such as those for tests, for experiments and for comparison, and those that depend on a third-party library,
are off, and a program that names one turns its option on. A development build (`PR_DEVELOP`), an examples build
(`PR_EXAMPLES`) or an apps build (`PR_APPS`) enables every backend the platform supports.

| interface | option | backend | builds on | default |
| --- | --- | --- | --- | --- |
| app | `PR_APP_APPKIT` | AppKit | macOS | on |
| app | `PR_APP_UIKIT` | UIKit | iOS, tvOS and visionOS | on |
| app | `PR_APP_WIN32` | Win32 | Windows | on |
| app | `PR_APP_WAYLAND` | Wayland, chosen before X11 where a compositor runs | Linux | on |
| app | `PR_APP_X11` | X11 | Linux | on |
| app | `PR_APP_ANDROID` | an activity | Android | on |
| app | `PR_APP_WEB` | a web page's canvas | the web | on |
| audio | `PR_AUDIO_MEMORY` | output kept in memory, for a run without a device | every platform | on where there is no other |
| audio | `PR_AUDIO_APPLE` | Core Audio | Apple platforms | on |
| audio | `PR_AUDIO_WINDOWS` | WASAPI | Windows | on |
| audio | `PR_AUDIO_ANDROID` | AAudio | Android | on |
| audio | `PR_AUDIO_PULSE` | PulseAudio, or PipeWire in its place | Linux | on |
| compression | `PR_COMPRESS_BUILTIN` | Prax's codecs, for Deflate, Brotli, LZFSE, LZ4 and Zstandard | every platform | on |
| compression | `PR_COMPRESS_APPLE` | Apple's Compression library, for Deflate, Brotli and LZFSE | Apple platforms | off |
| credentials | `PR_CREDENTIAL_KEYCHAIN` | the Keychain | Apple platforms | on |
| credentials | `PR_CREDENTIAL_WINDOWS` | the Credential Manager | Windows | on |
| credentials | `PR_CREDENTIAL_MEMORY` | the program's memory | every platform | off |
| dns | `PR_DNS_ANDROID` | the system's resolver | Android | on |
| dns | `PR_DNS_APPLE` | DNS Service Discovery | Apple platforms | on |
| dns | `PR_DNS_WINDOWS` | the DNS Client service | Windows | on |
| dns | `PR_DNS_POSIX` | the C library's resolver | POSIX platforms whose C library has one | on, except on Apple platforms |
| dns | `PR_DNS_HTTPS` | a DNS-over-HTTPS server (RFC 8484), through `lib/http` | every platform | off |
| draw renderer | `PR_DRAW_CPU` | CPU renderer | every platform | on |
| draw renderer | `PR_DRAW_CANVAS` | the browser's Canvas 2D | the web | on |
| draw renderer | `PR_DRAW_TRIANGLES` | GPU renderer: colored and textured triangles | every platform | on |
| draw renderer | `PR_DRAW_FRAGMENT` | GPU renderer: per-pixel coverage and paint evaluation | every platform | on |
| draw writer | `PR_DRAW_SVG` | SVG documents, which need `PR_DRAW_CPU` | every platform | on |
| draw writer | `PR_DRAW_PDF` | tagged PDF documents, which need `PR_DRAW_CPU` | every platform | on |
| fetch | `PR_FETCH_BUILTIN` | the Fetch Standard over `lib/http` | every platform | on |
| files | `PR_FILE_POSIX` | POSIX | POSIX platforms | on |
| files | `PR_FILE_WINDOWS` | Win32 | Windows | on |
| font hinter | `PR_FONT_FREETYPE` | FreeType | every platform | off |
| system fonts | `PR_FONT_CORETEXT` | CoreText | Apple platforms | on |
| system fonts | `PR_FONT_DIRECTWRITE` | DirectWrite | Windows | on |
| system fonts | `PR_FONT_FONTCONFIG` | fontconfig | Linux | on |
| system fonts | `PR_FONT_ANDROID` | the NDK's font matcher | Android | on |
| gpu | `PR_GPU_METAL` | Metal 3 | Apple platforms | on |
| gpu | `PR_GPU_METAL4` | Metal 4, for experiments | macOS | off |
| gpu | `PR_GPU_D3D12` | Direct3D 12 | Windows | on |
| gpu | `PR_GPU_D3D11` | Direct3D 11, with slots and no bindless | Windows | on |
| gpu | `PR_GPU_VULKAN` | Vulkan | every platform but the web and UIKit's | on for Linux and Android |
| gpu | `PR_GPU_MEMORY` | memory, without shaders or presentation | every platform | off |
| gpu | `PR_GPU_WEBGPU` | WebGPU, with slots and no bindless | the web | on |
| gpu | `PR_GPU_CANVAS2D` | memory and a web page's canvases, without shaders | the web | on |
| http | `PR_HTTP_BUILTIN` | HTTP/1.1 over `lib/net` and `lib/tls` | every platform | on |
| http | `PR_HTTP_ANDROID` | the system's `HttpsURLConnection`, in Java | Android | on, after Prax's |
| image codecs | `PR_IMAGE_BUILTIN` | Prax's codecs, for PNG, JPEG, GIF, WebP, AVIF, ICO, TIFF, Radiance HDR, OpenEXR, EMJC, JBIG2 and JPEG 2000 | every platform | on |
| image codecs | `PR_IMAGE_IMAGEIO` | ImageIO, for the formats that it decodes | Apple platforms | off |
| image codecs | `PR_IMAGE_SVG` | `lib/svg`, for SVG documents | every platform | on |
| immersive sessions | `PR_SURFACE_COMPOSITOR_SERVICES` | CompositorServices and ARKit | visionOS | on |
| media | `PR_MEDIA_BUILTIN` | Prax | every platform | on |
| media | `PR_MEDIA_APPLE` | AVFoundation | Apple platforms | on |
| media | `PR_MEDIA_WEB` | a web page's video element | the web | on |
| media | `PR_MEDIA_WINDOWS` | Media Foundation | Windows | on |
| net | `PR_NET_SOCKETS` | BSD sockets, or Winsock on Windows | every platform but the web | on |
| net | `PR_NET_NULL` | no connections, and an event loop that the caller runs | every platform | on for the web |
| process launcher | `PR_PROCESS_POSIX` | posix_spawn | macOS and Linux | on |
| process launcher | `PR_PROCESS_WINDOWS` | CreateProcessW | Windows | on |
| resources | `PR_RESOURCE_ANDROID` | the package's assets | Android | on |
| resources | `PR_RESOURCE_APPLE` | the application bundle | Apple platforms | on |
| resources | `PR_RESOURCE_LINUX` | the files beside the executable | Linux | on |
| resources | `PR_RESOURCE_WEB` | the files that the page packages | the web | on |
| resources | `PR_RESOURCE_WINDOWS` | the files beside the executable | Windows | on |
| syntax languages | `PR_SYNTAX_TREESITTER` | tree-sitter's grammars | every platform | off |
| task pool | `PR_TASK_BUILTIN` | Prax | every platform | on |
| text shaper | `PR_TEXT_BUILTIN` | Prax, over the font's OpenType tables | every platform | on |
| text shaper | `PR_TEXT_CORETEXT` | CoreText | Apple platforms | off |
| text shaper | `PR_TEXT_HARFBUZZ` | HarfBuzz | every platform | off |
| text shaper | `PR_TEXT_KB` | kb | every platform | off |
| tls | `PR_TLS_ANDROID` | the system's `SSLEngine`, in Java | Android | on |
| tls | `PR_TLS_APPLE` | Network.framework | Apple platforms | on |
| tls | `PR_TLS_SCHANNEL` | SChannel | Windows | on |
| tls | `PR_TLS_OPENSSL` | OpenSSL 3 | where the build finds it | on for Unix-like systems other than Apple's |
| websocket | `PR_WEBSOCKET_BUILTIN` | the WebSocket protocol over `lib/net` and `lib/tls` | every platform | on |
| webview | `PR_WEBVIEW_WEBKIT` | WebKit | macOS | on |
| webview | `PR_WEBVIEW_WEBVIEW2` | Microsoft Edge WebView2 | Windows | on |

`prax::font_bundle` maps the generic font families and font fallback to font files that the application provides.
`pr_font_bundle_fetch(<directory> Noto)` downloads a bundle's files into a directory at configure time. It is available
after `find_package(prax)` or when the source tree is added to the project.

### Automation

An application that composes an application host (`prax::app_host`) serves its commands over MCP while the environment
variable `PR_AUTOMATION` is 1, so that an agent, a script or a test drives it through the same commands as its menus and
keys, and through the host's own: screenshots, input, the clock, and the semantic tree of what a window shows, whose
nodes it acts on as a user would (`pr/app_host.h`, `pr/semantic.h`). [docs/automation.md](docs/automation.md) says how
to drive an application and how to test what a person does in it. The
package installs `prax`, the command line that does this: `prax run` launches an application under a supervisor that
keeps its log and its exit, and `prax tools`, `prax call`, `prax logs`, `prax ps` and `prax stop` reach it by its name.
`prax mcp` bridges a client that speaks MCP over its standard streams (`tools/prax/prax.cpp`).

## Development

`./dev.sh` runs the development workflow: building, testing, running the conformance suites, benchmarking, regenerating
the generated public headers, linting, and checking the package the way a consumer uses it. `./dev.sh help` lists its
commands. `./dev.sh run <name>` builds an example or an app and runs it under `prax run`. It and its tools are
written in Python 3, which development also needs. Its builds use Ninja and enable
`PR_EXAMPLES`, `PR_APPS` and `PR_DEVELOP`, which builds the tests with warnings as errors, and with `PR_TOOLS`, on by
default, the tools. Prax beside other implementations is a separate project, `./dev.sh compare` (`compare/README.md`),
and so are the applications of other toolkits that embed Prax, `./dev.sh embed` (`embed/README.md`).
They cache downloads in `third_party/downloads`. The suites' test corpora are fetched into `third_party` at pinned
revisions.

### CMake version

Prax needs CMake 3.28 or newer, to build it on its own or as a dependency: `FetchContent_Declare` needs 3.28 for
`EXCLUDE_FROM_ALL`, without which older versions build and install third-party libraries with Prax. Ubuntu 24.04 LTS
ships 3.28. Raise the minimum only for a feature that Prax needs. `CMakeLists.txt`, `cmake/shader_library.cmake`,
`tools/package/CMakeLists.txt`, `compare/CMakeLists.txt` and `embed/CMakeLists.txt` each state it. Test a change on the
minimum version, because a newer CMake accepts what an older one rejects.

## License

Prax is licensed under either of the [MIT License](LICENSE-MIT) or the [Apache License, Version 2.0](LICENSE-APACHE),
at your option.

Some of its sources are copied from or derived from other works, such as the Unicode data, the tables generated from
W3C and WHATWG specifications, the specification text that Prax's suites quote, the Brotli dictionary and the float
conversions of Ryu and fast_float. Those parts stay under their own licenses, which
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) lists with their notices.

Unless you explicitly state otherwise, any contribution intentionally submitted for inclusion in Prax by you, as
defined in the Apache License, Version 2.0, is licensed as above, without any additional terms or conditions.
