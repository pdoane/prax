// Formats: the format of a resource identified from its first bytes and its name, with the media type and the kind of
// each format.
//
// Identification works like the Unix `file` command: it reads only what tells formats apart, and each format's own
// module reads the header. The formats include languages of text that a host treats specially, such as programming
// languages that an editor highlights, so that a host can choose how to present text from its format's media type
// alone.
//
// mimesniff - https://mimesniff.spec.whatwg.org/

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The formats that identification knows. None stands for bytes that no format matches.
enum {
    PrMimeFormat_None,

    // Images
    PrMimeFormat_Png,
    PrMimeFormat_Apng,              // a PNG with an animation control chunk before its first image data
    PrMimeFormat_Jpeg,
    PrMimeFormat_Gif,
    PrMimeFormat_Webp,
    PrMimeFormat_Bmp,
    PrMimeFormat_Ico,               // icons and cursors
    PrMimeFormat_Tiff,
    PrMimeFormat_Ktx,
    PrMimeFormat_Ktx2,
    PrMimeFormat_Dds,
    PrMimeFormat_Hdr,               // Radiance RGBE
    PrMimeFormat_Exr,
    PrMimeFormat_Psd,
    PrMimeFormat_Avif,
    PrMimeFormat_Heif,
    PrMimeFormat_Jxl,
    PrMimeFormat_Qoi,
    PrMimeFormat_Astc,
    PrMimeFormat_Pvr,
    PrMimeFormat_Emjc,
    PrMimeFormat_Pnm,
    PrMimeFormat_Tga,
    PrMimeFormat_Jbig2,
    PrMimeFormat_Jpeg2000,
    PrMimeFormat_Svg,

    // Fonts
    PrMimeFormat_Ttf,
    PrMimeFormat_Otf,
    PrMimeFormat_Ttc,
    PrMimeFormat_Woff,
    PrMimeFormat_Woff2,

    // Archives and compressed streams
    PrMimeFormat_Zip,
    PrMimeFormat_Tar,
    PrMimeFormat_SevenZip,
    PrMimeFormat_Rar,
    PrMimeFormat_Gzip,
    PrMimeFormat_Zstd,
    PrMimeFormat_Xz,
    PrMimeFormat_Bzip2,
    PrMimeFormat_Lz4,               // the LZ4 frame format

    // 3D assets
    PrMimeFormat_Gltf,              // glTF JSON
    PrMimeFormat_Glb,               // binary glTF
    PrMimeFormat_Usda,
    PrMimeFormat_Usdc,
    PrMimeFormat_Usdz,              // a ZIP archive whose first file is a USD layer
    PrMimeFormat_Draco,
    PrMimeFormat_Ply,
    PrMimeFormat_Fbx,               // binary FBX

    // Documents
    PrMimeFormat_Pdf,
    PrMimeFormat_PostScript,
    PrMimeFormat_Rtf,
    PrMimeFormat_Html,
    PrMimeFormat_Xhtml,
    PrMimeFormat_Xml,
    PrMimeFormat_Json,
    PrMimeFormat_Markdown,
    PrMimeFormat_Yaml,
    PrMimeFormat_Toml,
    PrMimeFormat_Ini,
    PrMimeFormat_Diff,              // a unified or context diff, as a patch holds
    PrMimeFormat_Text,              // text that no other format identifies

    // Source code
    PrMimeFormat_Shell,             // POSIX shell, bash and zsh scripts
    PrMimeFormat_Fish,
    PrMimeFormat_PowerShell,
    PrMimeFormat_C,
    PrMimeFormat_Cpp,               // C++, and the headers that C and C++ share
    PrMimeFormat_CSharp,
    PrMimeFormat_ObjC,
    PrMimeFormat_Cuda,
    PrMimeFormat_Java,
    PrMimeFormat_Kotlin,
    PrMimeFormat_Swift,
    PrMimeFormat_Dart,
    PrMimeFormat_Go,
    PrMimeFormat_Rust,
    PrMimeFormat_Zig,
    PrMimeFormat_Python,
    PrMimeFormat_Ruby,
    PrMimeFormat_Php,
    PrMimeFormat_Lua,
    PrMimeFormat_JavaScript,
    PrMimeFormat_TypeScript,
    PrMimeFormat_Tsx,               // TypeScript with JSX
    PrMimeFormat_Css,
    PrMimeFormat_Sql,
    PrMimeFormat_Glsl,
    PrMimeFormat_Hlsl,
    PrMimeFormat_Slang,
    PrMimeFormat_Wgsl,
    PrMimeFormat_CMake,
    PrMimeFormat_Make,
    PrMimeFormat_Dockerfile,
    PrMimeFormat_Starlark,          // Bazel's and Buck's build files
    PrMimeFormat_Hcl,
    PrMimeFormat_Terraform,
    PrMimeFormat_Proto,             // Protocol Buffers schemas

    // Audio and video
    PrMimeFormat_Wav,
    PrMimeFormat_Aiff,
    PrMimeFormat_Flac,
    PrMimeFormat_Ogg,
    PrMimeFormat_Mp3,
    PrMimeFormat_Midi,
    PrMimeFormat_M4a,
    PrMimeFormat_Mp4,
    PrMimeFormat_QuickTime,
    PrMimeFormat_Webm,
    PrMimeFormat_Matroska,
    PrMimeFormat_Avi,

    // Executables
    PrMimeFormat_Wasm,
    PrMimeFormat_Elf,
    PrMimeFormat_MachO,
    PrMimeFormat_Pe,

    PrMimeFormat_Count,
};
typedef uint8_t PrMimeFormat;

// What a format holds.
enum {
    PrMimeFormatKind_None,
    PrMimeFormatKind_Image,
    PrMimeFormatKind_Font,
    PrMimeFormatKind_Archive,       // files, each with a name
    PrMimeFormatKind_Compressed,    // one stream
    PrMimeFormatKind_Model,
    PrMimeFormatKind_Document,
    PrMimeFormatKind_Text,
    PrMimeFormatKind_Code,          // a program, a shader, a script or a build in a programming language
    PrMimeFormatKind_Audio,
    PrMimeFormatKind_Video,
    PrMimeFormatKind_Executable,
};
typedef uint8_t PrMimeFormatKind;

// The id, the media types and the kind of a format.
typedef struct PrMimeFormatInfo {
    PrStringView id;                // a short lowercase id, as a command line names the format: "png", "usdz"

    // The essence of the format's media type: the type that IANA registers for it if there is one, and otherwise the
    // conventional unregistered type, such as `text/x-python`. None has "application/octet-stream".
    PrStringView type;

    // The essence of the MIME type that a web client gives a resource of the format, such as the response to a file:
    // URL. It is `type`, except for text in a language that the web has no type for, which is "text/plain".
    PrStringView webType;

    PrMimeFormatKind kind;
    bool text;                      // true if the format is text, which a text editor shows as its source
} PrMimeFormatInfo;

// The most bytes that prMimeFormatFromBytes reads from the start of a resource.
enum { kPrMimeFormatMaxBytes = 4096 };

// Identifies the format of the resource whose first bytes are `bytes`: the whole resource, or at least its first
// kPrMimeFormatMaxBytes. `fileName` is the resource's file name or path, or empty.
//
// A signature decides: the magic bytes of a binary format, or the start of a text that declares its format, as `#usda`
// does, or a shebang line (`#!`) that names a known interpreter. Bytes that no signature identifies and that are not
// text are None. The format of other text is a guess from its content: HTML by mimesniff's patterns
// (mimesniff/#identifying-a-resource-with-an-unknown-mime-type), XML by its declaration or an `<svg` root, JSON by its
// first byte, and glTF by an `asset` member. A file name that implies a text format replaces that guess. The last part
// of the name implies a format by a conventional whole file name, such as `Makefile`, or else by its extension, without
// regard to ASCII case, such as `.tsx`. So a PHP page that begins with a doctype is PHP, and Markdown that begins with
// an HTML comment is Markdown. A name never overrides a signature, and text that neither its content nor its name
// identifies is Text.
//
// A Targa image has no signature. Binary bytes are Targa if they begin with a header that the format allows, and either
// the name has a Targa extension or the bytes are the whole resource and end with the TGA 2.0 footer.
PrMimeFormat prMimeFormatFromBytes(PrByteView bytes, PrStringView fileName);

// Returns the id, the media types and the kind of `format`.
PrMimeFormatInfo prMimeFormatInfo(PrMimeFormat format);

// Returns the format whose id is `id`, as PrMimeFormatInfo::id spells it, or Count if none is.
PrMimeFormat prMimeFormatFromId(PrStringView id);

// Returns the format that a file name or path implies by convention, without reading the file. The format comes from
// the extension of the last path component, compared without regard to ASCII case, such as `.JPG`. It can also come
// from a conventional whole file name, such as `Makefile`. Returns None if the name implies no format.
//
// A name can be wrong. If the bytes are available, prMimeFormatFromBytes identifies them more reliably.
PrMimeFormat prMimeFormatFromFileName(PrStringView fileName);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
