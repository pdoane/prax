// Formats: the format of a resource identified from its first bytes and its name, with the media type and the kind of
// each format.

#include "pr/mime_format.h"

#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/mem.h"
#include "pr/string_ops.h"

#include "mime/src/mime_sniff.h"

namespace pr_impl {

namespace {

constexpr PrMimeFormatInfo kFormats[] = { // by PrMimeFormat
    {"data", "application/octet-stream", "application/octet-stream", PrMimeFormatKind_None, false},
    {"png", "image/png", "image/png", PrMimeFormatKind_Image, false},
    {"apng", "image/apng", "image/apng", PrMimeFormatKind_Image, false},
    {"jpeg", "image/jpeg", "image/jpeg", PrMimeFormatKind_Image, false},
    {"gif", "image/gif", "image/gif", PrMimeFormatKind_Image, false},
    {"webp", "image/webp", "image/webp", PrMimeFormatKind_Image, false},
    {"bmp", "image/bmp", "image/bmp", PrMimeFormatKind_Image, false},
    {"ico", "image/x-icon", "image/x-icon", PrMimeFormatKind_Image, false},
    {"tiff", "image/tiff", "image/tiff", PrMimeFormatKind_Image, false},
    {"ktx", "image/ktx", "image/ktx", PrMimeFormatKind_Image, false},
    {"ktx2", "image/ktx2", "image/ktx2", PrMimeFormatKind_Image, false},
    {"dds", "image/vnd.ms-dds", "image/vnd.ms-dds", PrMimeFormatKind_Image, false},
    {"hdr", "image/vnd.radiance", "image/vnd.radiance", PrMimeFormatKind_Image, false},
    {"exr", "image/x-exr", "image/x-exr", PrMimeFormatKind_Image, false},
    {"psd", "image/vnd.adobe.photoshop", "image/vnd.adobe.photoshop", PrMimeFormatKind_Image, false},
    {"avif", "image/avif", "image/avif", PrMimeFormatKind_Image, false},
    {"heif", "image/heif", "image/heif", PrMimeFormatKind_Image, false},
    {"jxl", "image/jxl", "image/jxl", PrMimeFormatKind_Image, false},
    {"qoi", "image/qoi", "image/qoi", PrMimeFormatKind_Image, false},
    {"astc", "image/x-astc", "image/x-astc", PrMimeFormatKind_Image, false},
    {"pvr", "image/x-pvr", "image/x-pvr", PrMimeFormatKind_Image, false},
    {"emjc", "image/x-emjc", "image/x-emjc", PrMimeFormatKind_Image, false},
    {"pnm", "image/x-portable-anymap", "image/x-portable-anymap", PrMimeFormatKind_Image, false},
    {"tga", "image/x-tga", "image/x-tga", PrMimeFormatKind_Image, false},
    {"jbig2", "image/x-jbig2", "image/x-jbig2", PrMimeFormatKind_Image, false},
    {"jpeg2000", "image/jp2", "image/jp2", PrMimeFormatKind_Image, false},
    {"svg", "image/svg+xml", "image/svg+xml", PrMimeFormatKind_Image, true},
    {"ttf", "font/ttf", "font/ttf", PrMimeFormatKind_Font, false},
    {"otf", "font/otf", "font/otf", PrMimeFormatKind_Font, false},
    {"ttc", "font/collection", "font/collection", PrMimeFormatKind_Font, false},
    {"woff", "font/woff", "font/woff", PrMimeFormatKind_Font, false},
    {"woff2", "font/woff2", "font/woff2", PrMimeFormatKind_Font, false},
    {"zip", "application/zip", "application/zip", PrMimeFormatKind_Archive, false},
    {"tar", "application/x-tar", "application/x-tar", PrMimeFormatKind_Archive, false},
    {"7z", "application/x-7z-compressed", "application/x-7z-compressed", PrMimeFormatKind_Archive, false},
    {"rar", "application/vnd.rar", "application/vnd.rar", PrMimeFormatKind_Archive, false},
    {"gzip", "application/gzip", "application/gzip", PrMimeFormatKind_Compressed, false},
    {"zstd", "application/zstd", "application/zstd", PrMimeFormatKind_Compressed, false},
    {"xz", "application/x-xz", "application/x-xz", PrMimeFormatKind_Compressed, false},
    {"bzip2", "application/x-bzip2", "application/x-bzip2", PrMimeFormatKind_Compressed, false},
    {"lz4", "application/x-lz4", "application/x-lz4", PrMimeFormatKind_Compressed, false},
    {"gltf", "model/gltf+json", "model/gltf+json", PrMimeFormatKind_Model, true},
    {"glb", "model/gltf-binary", "model/gltf-binary", PrMimeFormatKind_Model, false},
    {"usda", "model/vnd.usda", "model/vnd.usda", PrMimeFormatKind_Model, true},
    {"usdc", "model/x-usdc", "model/x-usdc", PrMimeFormatKind_Model, false},
    {"usdz", "model/vnd.usdz+zip", "model/vnd.usdz+zip", PrMimeFormatKind_Model, false},
    {"draco", "model/x-draco", "model/x-draco", PrMimeFormatKind_Model, false},
    {"ply", "model/x-ply", "model/x-ply", PrMimeFormatKind_Model, false},
    {"fbx", "model/x-fbx", "model/x-fbx", PrMimeFormatKind_Model, false},
    {"pdf", "application/pdf", "application/pdf", PrMimeFormatKind_Document, false},
    {"postscript", "application/postscript", "application/postscript", PrMimeFormatKind_Document, true},
    {"rtf", "application/rtf", "application/rtf", PrMimeFormatKind_Document, true},
    {"html", "text/html", "text/html", PrMimeFormatKind_Document, true},
    {"xhtml", "application/xhtml+xml", "application/xhtml+xml", PrMimeFormatKind_Document, true},
    {"xml", "application/xml", "application/xml", PrMimeFormatKind_Document, true},
    {"json", "application/json", "application/json", PrMimeFormatKind_Document, true},
    {"markdown", "text/markdown", "text/markdown", PrMimeFormatKind_Document, true},
    {"yaml", "application/yaml", "text/plain", PrMimeFormatKind_Document, true},
    {"toml", "application/toml", "text/plain", PrMimeFormatKind_Document, true},
    {"ini", "text/x-ini", "text/plain", PrMimeFormatKind_Document, true},
    {"diff", "text/x-diff", "text/plain", PrMimeFormatKind_Document, true},
    {"text", "text/plain", "text/plain", PrMimeFormatKind_Text, true},
    {"shell", "text/x-shellscript", "text/plain", PrMimeFormatKind_Code, true},
    {"fish", "text/x-fish", "text/plain", PrMimeFormatKind_Code, true},
    {"powershell", "text/x-powershell", "text/plain", PrMimeFormatKind_Code, true},
    {"c", "text/x-csrc", "text/plain", PrMimeFormatKind_Code, true},
    {"cpp", "text/x-c++src", "text/plain", PrMimeFormatKind_Code, true},
    {"csharp", "text/x-csharp", "text/plain", PrMimeFormatKind_Code, true},
    {"objc", "text/x-objcsrc", "text/plain", PrMimeFormatKind_Code, true},
    {"cuda", "text/x-cuda", "text/plain", PrMimeFormatKind_Code, true},
    {"java", "text/x-java", "text/plain", PrMimeFormatKind_Code, true},
    {"kotlin", "text/x-kotlin", "text/plain", PrMimeFormatKind_Code, true},
    {"swift", "text/x-swift", "text/plain", PrMimeFormatKind_Code, true},
    {"dart", "application/vnd.dart", "text/plain", PrMimeFormatKind_Code, true},
    {"go", "text/x-go", "text/plain", PrMimeFormatKind_Code, true},
    {"rust", "text/x-rust", "text/plain", PrMimeFormatKind_Code, true},
    {"zig", "text/x-zig", "text/plain", PrMimeFormatKind_Code, true},
    {"python", "text/x-python", "text/plain", PrMimeFormatKind_Code, true},
    {"ruby", "text/x-ruby", "text/plain", PrMimeFormatKind_Code, true},
    {"php", "text/x-php", "text/plain", PrMimeFormatKind_Code, true},
    {"lua", "text/x-lua", "text/plain", PrMimeFormatKind_Code, true},
    {"javascript", "text/javascript", "text/javascript", PrMimeFormatKind_Code, true},
    {"typescript", "text/x-typescript", "text/plain", PrMimeFormatKind_Code, true},
    {"tsx", "text/x-tsx", "text/plain", PrMimeFormatKind_Code, true},
    {"css", "text/css", "text/css", PrMimeFormatKind_Code, true},
    {"sql", "application/sql", "text/plain", PrMimeFormatKind_Code, true},
    {"glsl", "text/x-glsl", "text/plain", PrMimeFormatKind_Code, true},
    {"hlsl", "text/x-hlsl", "text/plain", PrMimeFormatKind_Code, true},
    {"slang", "text/x-slang", "text/plain", PrMimeFormatKind_Code, true},
    {"wgsl", "text/wgsl", "text/plain", PrMimeFormatKind_Code, true},
    {"cmake", "text/x-cmake", "text/plain", PrMimeFormatKind_Code, true},
    {"make", "text/x-makefile", "text/plain", PrMimeFormatKind_Code, true},
    {"dockerfile", "text/x-dockerfile", "text/plain", PrMimeFormatKind_Code, true},
    {"starlark", "text/x-starlark", "text/plain", PrMimeFormatKind_Code, true},
    {"hcl", "text/x-hcl", "text/plain", PrMimeFormatKind_Code, true},
    {"terraform", "text/x-terraform", "text/plain", PrMimeFormatKind_Code, true},
    {"proto", "text/x-protobuf", "text/plain", PrMimeFormatKind_Code, true},
    {"wav", "audio/wav", "audio/wav", PrMimeFormatKind_Audio, false},
    {"aiff", "audio/aiff", "audio/aiff", PrMimeFormatKind_Audio, false},
    {"flac", "audio/flac", "audio/flac", PrMimeFormatKind_Audio, false},
    {"ogg", "application/ogg", "application/ogg", PrMimeFormatKind_Audio, false},
    {"mp3", "audio/mpeg", "audio/mpeg", PrMimeFormatKind_Audio, false},
    {"midi", "audio/midi", "audio/midi", PrMimeFormatKind_Audio, false},
    {"m4a", "audio/mp4", "audio/mp4", PrMimeFormatKind_Audio, false},
    {"mp4", "video/mp4", "video/mp4", PrMimeFormatKind_Video, false},
    {"quicktime", "video/quicktime", "video/quicktime", PrMimeFormatKind_Video, false},
    {"webm", "video/webm", "video/webm", PrMimeFormatKind_Video, false},
    {"matroska", "video/x-matroska", "video/x-matroska", PrMimeFormatKind_Video, false},
    {"avi", "video/x-msvideo", "video/x-msvideo", PrMimeFormatKind_Video, false},
    {"wasm", "application/wasm", "application/wasm", PrMimeFormatKind_Executable, false},
    {"elf", "application/x-elf", "application/x-elf", PrMimeFormatKind_Executable, false},
    {"macho", "application/x-mach-binary", "application/x-mach-binary", PrMimeFormatKind_Executable, false},
    {
        "pe", "application/vnd.microsoft.portable-executable", "application/vnd.microsoft.portable-executable",
        PrMimeFormatKind_Executable, false,
    },
};
static_assert(countOf(kFormats) == PrMimeFormat_Count, "a format without its info");

// A format that a run of bytes at a fixed offset identifies.
struct Signature {
    uint32_t offset;
    PrStringView bytes;
    PrMimeFormat format;
};

// The signatures that identify a format alone, in the order that they are tried. A format whose signature needs a
// closer look is identified in prMimeFormatFromBytes instead.
constexpr Signature kSignatures[] = {
    {0, {"\x89PNG\r\n\x1a\n", 8}, PrMimeFormat_Png},
    {0, {"\xff\xd8\xff", 3}, PrMimeFormat_Jpeg},
    {0, "GIF87a", PrMimeFormat_Gif},
    {0, "GIF89a", PrMimeFormat_Gif},
    {0, {"II*\0", 4}, PrMimeFormat_Tiff},
    {0, {"MM\0*", 4}, PrMimeFormat_Tiff},
    {0, {"II+\0", 4}, PrMimeFormat_Tiff},
    {0, {"\xabKTX 11\xbb\r\n\x1a\n", 12}, PrMimeFormat_Ktx},
    {0, {"\xabKTX 20\xbb\r\n\x1a\n", 12}, PrMimeFormat_Ktx2},
    {0, "DDS ", PrMimeFormat_Dds},
    {0, "#?RADIANCE", PrMimeFormat_Hdr},
    {0, "#?RGBE", PrMimeFormat_Hdr},
    {0, {"\x76\x2f\x31\x01", 4}, PrMimeFormat_Exr},
    {0, "8BPS", PrMimeFormat_Psd},
    {0, {"\xff\x0a", 2}, PrMimeFormat_Jxl},
    {0, {"\0\0\0\x0cJXL \r\n\x87\n", 12}, PrMimeFormat_Jxl},
    {0, "qoif", PrMimeFormat_Qoi},
    {0, {"\x97JB2\r\n\x1a\n", 8}, PrMimeFormat_Jbig2},
    {0, {"\0\0\0\x0cjP  \r\n\x87\n", 12}, PrMimeFormat_Jpeg2000},
    {0, {"\xff\x4f\xff\x51", 4}, PrMimeFormat_Jpeg2000},
    {0, {"\x13\xab\xa1\x5c", 4}, PrMimeFormat_Astc},
    {0, {"PVR\x03", 4}, PrMimeFormat_Pvr},
    {0, "emj1", PrMimeFormat_Emjc},
    {0, "OTTO", PrMimeFormat_Otf},
    {0, "ttcf", PrMimeFormat_Ttc},
    {0, "wOFF", PrMimeFormat_Woff},
    {0, "wOF2", PrMimeFormat_Woff2},
    {0, {"7z\xbc\xaf\x27\x1c", 6}, PrMimeFormat_SevenZip},
    {0, {"Rar!\x1a\x07", 6}, PrMimeFormat_Rar},
    {0, {"\x1f\x8b\x08", 3}, PrMimeFormat_Gzip},
    {0, {"\x28\xb5\x2f\xfd", 4}, PrMimeFormat_Zstd},
    {0, {"\xfd" "7zXZ\0", 6}, PrMimeFormat_Xz},
    {0, {"\x04\x22\x4d\x18", 4}, PrMimeFormat_Lz4},
    {0, "#usda ", PrMimeFormat_Usda},
    {0, "PXR-USDC", PrMimeFormat_Usdc},
    {0, "DRACO", PrMimeFormat_Draco},
    {0, "ply\n", PrMimeFormat_Ply},
    {0, "ply\r\n", PrMimeFormat_Ply},
    {0, {"Kaydara FBX Binary  \0", 21}, PrMimeFormat_Fbx},
    {0, "%PDF-", PrMimeFormat_Pdf},
    {0, "%!PS", PrMimeFormat_PostScript},
    {0, "{\\rtf", PrMimeFormat_Rtf},
    {0, "fLaC", PrMimeFormat_Flac},
    {0, "OggS", PrMimeFormat_Ogg},
    {0, "MThd", PrMimeFormat_Midi},
    {0, "ID3", PrMimeFormat_Mp3},
    {0, {"\0asm", 4}, PrMimeFormat_Wasm},
    {0, {"\x7f" "ELF", 4}, PrMimeFormat_Elf},
    {0, {"\xfe\xed\xfa\xce", 4}, PrMimeFormat_MachO},
    {0, {"\xfe\xed\xfa\xcf", 4}, PrMimeFormat_MachO},
    {0, {"\xce\xfa\xed\xfe", 4}, PrMimeFormat_MachO},
    {0, {"\xcf\xfa\xed\xfe", 4}, PrMimeFormat_MachO},
    {257, {"ustar", 5}, PrMimeFormat_Tar},
};

// A name, a whole file name or an extension, and the text format that it implies.
struct NamedFormat {
    PrStringView name;
    PrMimeFormat format;
};

// The file names that imply a format by convention, in their conventional case.
constexpr NamedFormat kFileNames[] = {
    {"Makefile", PrMimeFormat_Make},
    {"makefile", PrMimeFormat_Make},
    {"GNUmakefile", PrMimeFormat_Make},
    {"Dockerfile", PrMimeFormat_Dockerfile},
    {"Containerfile", PrMimeFormat_Dockerfile},
    {"CMakeLists.txt", PrMimeFormat_CMake},
    {"BUILD", PrMimeFormat_Starlark},
    {"WORKSPACE", PrMimeFormat_Starlark},
    {"BUCK", PrMimeFormat_Starlark},
    {"Rakefile", PrMimeFormat_Ruby},
    {"Gemfile", PrMimeFormat_Ruby},
    {".profile", PrMimeFormat_Shell},
    {".bashrc", PrMimeFormat_Shell},
    {".bash_profile", PrMimeFormat_Shell},
    {".bash_logout", PrMimeFormat_Shell},
    {".zshrc", PrMimeFormat_Shell},
    {".zprofile", PrMimeFormat_Shell},
    {".zshenv", PrMimeFormat_Shell},
    {".editorconfig", PrMimeFormat_Ini},
    {".gitconfig", PrMimeFormat_Ini},
    {".gitmodules", PrMimeFormat_Ini},
};

// The extensions that name a binary format by convention, without the dot. A signature identifies these formats, so the
// extensions name them only if the bytes are not read.
constexpr NamedFormat kBinaryExtensions[] = {
    {"png", PrMimeFormat_Png},
    {"apng", PrMimeFormat_Apng},
    {"jpg", PrMimeFormat_Jpeg},
    {"jpeg", PrMimeFormat_Jpeg},
    {"jpe", PrMimeFormat_Jpeg},
    {"jfif", PrMimeFormat_Jpeg},
    {"gif", PrMimeFormat_Gif},
    {"webp", PrMimeFormat_Webp},
    {"bmp", PrMimeFormat_Bmp},
    {"dib", PrMimeFormat_Bmp},
    {"ico", PrMimeFormat_Ico},
    {"cur", PrMimeFormat_Ico},
    {"tif", PrMimeFormat_Tiff},
    {"tiff", PrMimeFormat_Tiff},
    {"ktx", PrMimeFormat_Ktx},
    {"ktx2", PrMimeFormat_Ktx2},
    {"dds", PrMimeFormat_Dds},
    {"hdr", PrMimeFormat_Hdr},
    {"exr", PrMimeFormat_Exr},
    {"psd", PrMimeFormat_Psd},
    {"psb", PrMimeFormat_Psd},
    {"avif", PrMimeFormat_Avif},
    {"heic", PrMimeFormat_Heif},
    {"heif", PrMimeFormat_Heif},
    {"hif", PrMimeFormat_Heif},
    {"jxl", PrMimeFormat_Jxl},
    {"qoi", PrMimeFormat_Qoi},
    {"astc", PrMimeFormat_Astc},
    {"pvr", PrMimeFormat_Pvr},
    {"emjc", PrMimeFormat_Emjc},
    {"pnm", PrMimeFormat_Pnm},
    {"pbm", PrMimeFormat_Pnm},
    {"pgm", PrMimeFormat_Pnm},
    {"ppm", PrMimeFormat_Pnm},
    {"tga", PrMimeFormat_Tga},
    {"icb", PrMimeFormat_Tga},
    {"vda", PrMimeFormat_Tga},
    {"vst", PrMimeFormat_Tga},
    {"jb2", PrMimeFormat_Jbig2},
    {"jbig2", PrMimeFormat_Jbig2},
    {"j2c", PrMimeFormat_Jpeg2000},
    {"j2k", PrMimeFormat_Jpeg2000},
    {"jp2", PrMimeFormat_Jpeg2000},
    {"jpf", PrMimeFormat_Jpeg2000},
    {"jpx", PrMimeFormat_Jpeg2000},
    {"ttf", PrMimeFormat_Ttf},
    {"otf", PrMimeFormat_Otf},
    {"ttc", PrMimeFormat_Ttc},
    {"woff", PrMimeFormat_Woff},
    {"woff2", PrMimeFormat_Woff2},
    {"zip", PrMimeFormat_Zip},
    {"tar", PrMimeFormat_Tar},
    {"7z", PrMimeFormat_SevenZip},
    {"rar", PrMimeFormat_Rar},
    {"gz", PrMimeFormat_Gzip},
    {"zst", PrMimeFormat_Zstd},
    {"xz", PrMimeFormat_Xz},
    {"bz2", PrMimeFormat_Bzip2},
    {"lz4", PrMimeFormat_Lz4},
    {"glb", PrMimeFormat_Glb},
    {"usdc", PrMimeFormat_Usdc},
    {"usdz", PrMimeFormat_Usdz},
    {"drc", PrMimeFormat_Draco},
    {"ply", PrMimeFormat_Ply},
    {"fbx", PrMimeFormat_Fbx},
    {"pdf", PrMimeFormat_Pdf},
    {"wav", PrMimeFormat_Wav},
    {"aiff", PrMimeFormat_Aiff},
    {"aif", PrMimeFormat_Aiff},
    {"flac", PrMimeFormat_Flac},
    {"ogg", PrMimeFormat_Ogg},
    {"mp3", PrMimeFormat_Mp3},
    {"mid", PrMimeFormat_Midi},
    {"midi", PrMimeFormat_Midi},
    {"m4a", PrMimeFormat_M4a},
    {"mp4", PrMimeFormat_Mp4},
    {"m4v", PrMimeFormat_Mp4},
    {"mov", PrMimeFormat_QuickTime},
    {"webm", PrMimeFormat_Webm},
    {"mkv", PrMimeFormat_Matroska},
    {"avi", PrMimeFormat_Avi},
    {"wasm", PrMimeFormat_Wasm},
    {"exe", PrMimeFormat_Pe},
    {"dll", PrMimeFormat_Pe},
};

// The extensions that imply a format, without the dot.
constexpr NamedFormat kExtensions[] = {
    {"html", PrMimeFormat_Html},
    {"htm", PrMimeFormat_Html},
    {"xhtml", PrMimeFormat_Xhtml},
    {"xht", PrMimeFormat_Xhtml},
    {"xml", PrMimeFormat_Xml},
    {"xsd", PrMimeFormat_Xml},
    {"xsl", PrMimeFormat_Xml},
    {"xslt", PrMimeFormat_Xml},
    {"rng", PrMimeFormat_Xml},
    {"svg", PrMimeFormat_Svg},
    {"json", PrMimeFormat_Json},
    {"jsonc", PrMimeFormat_Json},
    {"gltf", PrMimeFormat_Gltf},
    {"usda", PrMimeFormat_Usda},
    {"usd", PrMimeFormat_Usda},
    {"md", PrMimeFormat_Markdown},
    {"markdown", PrMimeFormat_Markdown},
    {"yaml", PrMimeFormat_Yaml},
    {"yml", PrMimeFormat_Yaml},
    {"toml", PrMimeFormat_Toml},
    {"ini", PrMimeFormat_Ini},
    {"cfg", PrMimeFormat_Ini},
    {"diff", PrMimeFormat_Diff},
    {"patch", PrMimeFormat_Diff},
    {"txt", PrMimeFormat_Text},
    {"text", PrMimeFormat_Text},
    {"sh", PrMimeFormat_Shell},
    {"bash", PrMimeFormat_Shell},
    {"zsh", PrMimeFormat_Shell},
    {"fish", PrMimeFormat_Fish},
    {"ps1", PrMimeFormat_PowerShell},
    {"psm1", PrMimeFormat_PowerShell},
    {"psd1", PrMimeFormat_PowerShell},
    {"c", PrMimeFormat_C},
    {"cpp", PrMimeFormat_Cpp},
    {"cc", PrMimeFormat_Cpp},
    {"cxx", PrMimeFormat_Cpp},
    {"c++", PrMimeFormat_Cpp},
    {"h", PrMimeFormat_Cpp},
    {"hpp", PrMimeFormat_Cpp},
    {"hh", PrMimeFormat_Cpp},
    {"hxx", PrMimeFormat_Cpp},
    {"h++", PrMimeFormat_Cpp},
    {"inl", PrMimeFormat_Cpp},
    {"ipp", PrMimeFormat_Cpp},
    {"tpp", PrMimeFormat_Cpp},
    {"cppm", PrMimeFormat_Cpp},
    {"ixx", PrMimeFormat_Cpp},
    {"cs", PrMimeFormat_CSharp},
    {"csx", PrMimeFormat_CSharp},
    {"m", PrMimeFormat_ObjC},
    {"mm", PrMimeFormat_ObjC},
    {"cu", PrMimeFormat_Cuda},
    {"cuh", PrMimeFormat_Cuda},
    {"java", PrMimeFormat_Java},
    {"kt", PrMimeFormat_Kotlin},
    {"kts", PrMimeFormat_Kotlin},
    {"swift", PrMimeFormat_Swift},
    {"dart", PrMimeFormat_Dart},
    {"go", PrMimeFormat_Go},
    {"rs", PrMimeFormat_Rust},
    {"zig", PrMimeFormat_Zig},
    {"zon", PrMimeFormat_Zig},
    {"py", PrMimeFormat_Python},
    {"pyi", PrMimeFormat_Python},
    {"rb", PrMimeFormat_Ruby},
    {"rake", PrMimeFormat_Ruby},
    {"gemspec", PrMimeFormat_Ruby},
    {"php", PrMimeFormat_Php},
    {"phtml", PrMimeFormat_Php},
    {"lua", PrMimeFormat_Lua},
    {"js", PrMimeFormat_JavaScript},
    {"mjs", PrMimeFormat_JavaScript},
    {"cjs", PrMimeFormat_JavaScript},
    {"jsx", PrMimeFormat_JavaScript},
    {"ts", PrMimeFormat_TypeScript},
    {"mts", PrMimeFormat_TypeScript},
    {"cts", PrMimeFormat_TypeScript},
    {"tsx", PrMimeFormat_Tsx},
    {"css", PrMimeFormat_Css},
    {"sql", PrMimeFormat_Sql},
    {"glsl", PrMimeFormat_Glsl},
    {"vert", PrMimeFormat_Glsl},
    {"frag", PrMimeFormat_Glsl},
    {"geom", PrMimeFormat_Glsl},
    {"comp", PrMimeFormat_Glsl},
    {"tesc", PrMimeFormat_Glsl},
    {"tese", PrMimeFormat_Glsl},
    {"mesh", PrMimeFormat_Glsl},
    {"task", PrMimeFormat_Glsl},
    {"rgen", PrMimeFormat_Glsl},
    {"rchit", PrMimeFormat_Glsl},
    {"rmiss", PrMimeFormat_Glsl},
    {"vsh", PrMimeFormat_Glsl},
    {"fsh", PrMimeFormat_Glsl},
    {"hlsl", PrMimeFormat_Hlsl},
    {"hlsli", PrMimeFormat_Hlsl},
    {"fx", PrMimeFormat_Hlsl},
    {"fxh", PrMimeFormat_Hlsl},
    {"slang", PrMimeFormat_Slang},
    {"wgsl", PrMimeFormat_Wgsl},
    {"cmake", PrMimeFormat_CMake},
    {"mk", PrMimeFormat_Make},
    {"mak", PrMimeFormat_Make},
    {"make", PrMimeFormat_Make},
    {"dockerfile", PrMimeFormat_Dockerfile},
    {"containerfile", PrMimeFormat_Dockerfile},
    {"bzl", PrMimeFormat_Starlark},
    {"star", PrMimeFormat_Starlark},
    {"bazel", PrMimeFormat_Starlark},
    {"hcl", PrMimeFormat_Hcl},
    {"tf", PrMimeFormat_Terraform},
    {"tfvars", PrMimeFormat_Terraform},
    {"proto", PrMimeFormat_Proto},
};

// The interpreters that a shebang line names, without a version that follows the name, as `python3.12` names Python.
constexpr NamedFormat kInterpreters[] = {
    {"sh", PrMimeFormat_Shell},
    {"bash", PrMimeFormat_Shell},
    {"zsh", PrMimeFormat_Shell},
    {"dash", PrMimeFormat_Shell},
    {"ksh", PrMimeFormat_Shell},
    {"ash", PrMimeFormat_Shell},
    {"fish", PrMimeFormat_Fish},
    {"pwsh", PrMimeFormat_PowerShell},
    {"python", PrMimeFormat_Python},
    {"ruby", PrMimeFormat_Ruby},
    {"php", PrMimeFormat_Php},
    {"lua", PrMimeFormat_Lua},
    {"luajit", PrMimeFormat_Lua},
    {"node", PrMimeFormat_JavaScript},
    {"nodejs", PrMimeFormat_JavaScript},
    {"make", PrMimeFormat_Make},
    {"gmake", PrMimeFormat_Make},
};

bool startsWith(PrByteView bytes, uint32_t offset, PrStringView prefix) {
    return bytes.size >= offset && bytes.size - offset >= prefix.size &&
        prMemEquals(bytes.data + offset, prefix.data, prefix.size);
}

PrStringView textOf(PrByteView bytes) {
    return PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size};
}

// Returns true if a RIFF container's form type at offset 8 is `form`.
bool isRiff(PrByteView bytes, PrStringView form) {
    return startsWith(bytes, 0, "RIFF") && startsWith(bytes, 8, form);
}

// Identifies an ISO base media file (ISO/IEC 14496-12) by the brands in its `ftyp` box: the major brand first, then
// each compatible brand. A brand that starts with "mp4" is MP4 (mimesniff/#signature-for-mp4). A file whose brands are
// all unknown, such as `XAVC` or `f4v `, is MP4, the general format of the family. A QuickTime movie that predates the
// `ftyp` box begins with a `moov` or `mdat` box.
PrMimeFormat identifyIsoMedia(PrByteView bytes) {
    if (startsWith(bytes, 4, "moov") || startsWith(bytes, 4, "mdat"))
        return PrMimeFormat_QuickTime;
    if (!startsWith(bytes, 4, "ftyp") || bytes.size < 16)
        return PrMimeFormat_None;
    uint32_t size = prMemReadBeU32(bytes.data);
    size_t end = size < bytes.size ? size : bytes.size;
    struct Brand {
        PrStringView brand;
        PrMimeFormat format;
    };
    constexpr Brand kBrands[] = {
        {"avif", PrMimeFormat_Avif}, {"avis", PrMimeFormat_Avif}, {"heic", PrMimeFormat_Heif},
        {"heix", PrMimeFormat_Heif}, {"heim", PrMimeFormat_Heif}, {"heis", PrMimeFormat_Heif},
        {"hevc", PrMimeFormat_Heif}, {"hevx", PrMimeFormat_Heif}, {"mif1", PrMimeFormat_Heif},
        {"msf1", PrMimeFormat_Heif}, {"qt  ", PrMimeFormat_QuickTime}, {"M4A ", PrMimeFormat_M4a},
        {"M4B ", PrMimeFormat_M4a}, {"isom", PrMimeFormat_Mp4}, {"iso2", PrMimeFormat_Mp4},
        {"iso4", PrMimeFormat_Mp4}, {"iso5", PrMimeFormat_Mp4}, {"iso6", PrMimeFormat_Mp4},
        {"mp41", PrMimeFormat_Mp4}, {"mp42", PrMimeFormat_Mp4}, {"avc1", PrMimeFormat_Mp4},
        {"dash", PrMimeFormat_Mp4}, {"M4V ", PrMimeFormat_Mp4}, {"3gp4", PrMimeFormat_Mp4},
        {"3gp5", PrMimeFormat_Mp4}, {"3gp6", PrMimeFormat_Mp4},
    };
    // The major brand is at offset 8 and the compatible brands follow the minor version at offset 12.
    for (size_t at = 8; at + 4 <= end; at = at == 8 ? 16 : at + 4) {
        PrStringView brand{reinterpret_cast<const char*>(bytes.data + at), 4};
        for (const Brand& known : kBrands) {
            if (brand == known.brand)
                return known.format;
        }
        if (prStringStartsWith(brand, "mp4"))
            return PrMimeFormat_Mp4;
    }
    return PrMimeFormat_Mp4;
}

// Identifies a Matroska or WebM file by the DocType of its EBML header.
PrMimeFormat identifyEbml(PrByteView bytes) {
    if (!startsWith(bytes, 0, "\x1a\x45\xdf\xa3"))
        return PrMimeFormat_None;
    PrStringView head = prStringHead(textOf(bytes), 64);
    if (prStringContains(head, "webm"))
        return PrMimeFormat_Webm;
    if (prStringContains(head, "matroska"))
        return PrMimeFormat_Matroska;
    return PrMimeFormat_None;
}

// Identifies a ZIP archive, and a USD package among them: an archive whose first file is a USD layer.
PrMimeFormat identifyZip(PrByteView bytes) {
    if (startsWith(bytes, 0, {"PK\x05\x06", 4}))
        return PrMimeFormat_Zip;
    if (!startsWith(bytes, 0, {"PK\x03\x04", 4}) || bytes.size < 30)
        return PrMimeFormat_None;
    uint16_t nameSize = prMemReadLeU16(bytes.data + 26);
    PrStringView name = prStringSlice(textOf(bytes), 30, nameSize);
    if (prAsciiEndsWithFold(name, ".usda") || prAsciiEndsWithFold(name, ".usdc") || prAsciiEndsWithFold(name, ".usd"))
        return PrMimeFormat_Usdz;
    return PrMimeFormat_Zip;
}

// Identifies an animated PNG: an `acTL` chunk before the first `IDAT` (APNG specification).
PrMimeFormat identifyPng(PrByteView bytes) {
    for (size_t at = 8; at + 8 <= bytes.size;) {
        uint32_t length = prMemReadBeU32(bytes.data + at);
        PrStringView type{reinterpret_cast<const char*>(bytes.data + at + 4), 4};
        if (type == "acTL")
            return PrMimeFormat_Apng;
        if (type == "IDAT" || length > bytes.size)
            break;
        at += size_t(length) + 12;
    }
    return PrMimeFormat_Png;
}

// Returns true if the bytes are a TrueType font's table directory: version 1.0 or `true`, and a plausible number of
// tables.
bool isTrueType(PrByteView bytes) {
    if (bytes.size < 12 || !(startsWith(bytes, 0, {"\0\x01\0\0", 4}) || startsWith(bytes, 0, "true")))
        return false;
    uint16_t tables = prMemReadBeU16(bytes.data + 4);
    return tables > 0 && tables < 256;
}

// Returns true if the bytes begin as a BMP file: `BM`, reserved fields of zero, and the size of a known info header.
bool isBmp(PrByteView bytes) {
    if (bytes.size < 18 || !startsWith(bytes, 0, "BM") || prMemReadLeU32(bytes.data + 6) != 0)
        return false;
    uint32_t header = prMemReadLeU32(bytes.data + 14);
    return header == 12 || header == 16 || header == 40 || header == 52 || header == 56 || header == 64 ||
        header == 108 || header == 124;
}

// Returns true if the bytes begin as an icon or cursor directory with at least one image, and each entry of the
// directory that the bytes hold is one: a reserved byte of zero, an icon's planes and bits per pixel, a size, and an
// offset past the directory, where the first image begins. The header alone is four bytes that many binary files, such
// as a buffer of 16-bit indices, begin with.
bool isIco(PrByteView bytes) {
    if (bytes.size < 22 || prMemReadLeU16(bytes.data) != 0)
        return false;
    uint16_t type = prMemReadLeU16(bytes.data + 2);
    uint32_t count = prMemReadLeU16(bytes.data + 4);
    if ((type != 1 && type != 2) || count == 0)
        return false;
    uint32_t directory = 6 + 16 * count;
    for (uint32_t i = 0; i < count && 6 + 16 * (i + 1) <= bytes.size; ++i) {
        const uint8_t* entry = bytes.data + 6 + 16 * i;
        uint16_t planes = prMemReadLeU16(entry + 4);
        uint16_t bits = prMemReadLeU16(entry + 6);
        bool depth = bits == 0 || bits == 1 || bits == 4 || bits == 8 || bits == 16 || bits == 24 || bits == 32;
        uint32_t offset = prMemReadLeU32(entry + 12);
        if (entry[3] != 0 || (type == 1 && (planes > 1 || !depth)) || prMemReadLeU32(entry + 8) == 0 ||
                offset < directory || (i == 0 && offset != directory))
            return false;
    }
    return true;
}

// Returns true if the bytes begin as an MPEG audio frame: a frame sync, a layer, a bitrate and a sampling rate that are
// not reserved (ISO/IEC 11172-3, 2.4.2.3).
bool isMpegAudio(PrByteView bytes) {
    if (bytes.size < 4 || bytes.data[0] != 0xff || (bytes.data[1] & 0xe0) != 0xe0)
        return false;
    uint8_t version = (bytes.data[1] >> 3) & 3;
    uint8_t layer = (bytes.data[1] >> 1) & 3;
    uint8_t bitrate = bytes.data[2] >> 4;
    uint8_t rate = (bytes.data[2] >> 2) & 3;
    return version != 1 && layer != 0 && bitrate != 0 && bitrate != 15 && rate != 3;
}

// Returns true if the bytes begin as a portable executable: an MS-DOS header whose `e_lfanew` points to the `PE`
// signature.
bool isPe(PrByteView bytes) {
    if (bytes.size < 64 || !startsWith(bytes, 0, "MZ"))
        return false;
    uint32_t at = prMemReadLeU32(bytes.data + 0x3c);
    return startsWith(bytes, at, {"PE\0\0", 4});
}

// Returns true if the bytes begin as a portable anymap: `P1` to `P7` and whitespace.
bool isPnm(PrByteView bytes) {
    return bytes.size >= 3 && bytes.data[0] == 'P' && bytes.data[1] >= '1' && bytes.data[1] <= '7' &&
        prAsciiIsSpace(char(bytes.data[2]));
}

// Returns true if the bytes begin with a Targa header that the format allows: an image type of the specification, a
// color map where the type needs one and its fields zero otherwise, a pixel depth that the type stores, an extent, and
// the reserved bits of the image descriptor clear (Truevision TGA File Format Specification 2.0, "Header").
bool isTgaHeader(PrByteView bytes) {
    if (bytes.size < 18)
        return false;
    const uint8_t* h = bytes.data;
    uint8_t mapType = h[1];
    uint8_t type = h[2];
    uint8_t base = type >= 9 ? uint8_t(type - 8) : type;
    uint8_t entryBits = h[7];
    uint8_t depth = h[16];
    bool colorBits = depth == 15 || depth == 16 || depth == 24 || depth == 32;
    bool entryColor = entryBits == 15 || entryBits == 16 || entryBits == 24 || entryBits == 32;
    if (!((type >= 1 && type <= 3) || (type >= 9 && type <= 11)) || mapType > 1 || prMemReadLeU16(h + 12) == 0 ||
            prMemReadLeU16(h + 14) == 0 || (h[17] & 0xc0) != 0)
        return false;
    if (mapType == 1 ? prMemReadLeU16(h + 5) == 0 || !entryColor : prMemReadLeU16(h + 3) != 0 || prMemReadLeU16(h + 5) != 0)
        return false;
    if (base == 1)
        return mapType == 1 && (depth == 8 || depth == 16);
    return base == 2 ? colorBits : depth == 8 || depth == 16;
}

// Returns true if `whole`, the whole resource, ends with the footer of TGA 2.0.
bool hasTgaFooter(PrByteView whole) {
    constexpr PrStringView kFooter{"TRUEVISION-XFILE.\0", 18};
    return whole.size >= 18 + 26 && prMemEquals(whole.data + whole.size - kFooter.size, kFooter.data, kFooter.size);
}

// Returns the text after a UTF-8 byte order mark and ASCII whitespace.
PrStringView skipSpace(PrStringView text) {
    if (prStringStartsWith(text, "\xef\xbb\xbf"))
        text = prStringFrom(text, 3);
    size_t at = 0;
    while (at < text.size && prAsciiIsSpace(text.data[at]))
        ++at;
    return prStringFrom(text, at);
}

// Identifies XML, and SVG among it: an XML declaration, or an `<svg` root after any declaration, comments, processing
// instructions and doctype.
PrMimeFormat identifyXml(PrStringView text) {
    bool declared = prStringStartsWith(text, "<?xml");
    PrStringView rest = text;
    for (uint32_t i = 0; i < 64 && prStringStartsWith(rest, "<"); ++i) {
        if (prStringStartsWith(rest, "<svg") && rest.size > 4 &&
                (prAsciiIsSpace(rest.data[4]) || rest.data[4] == '>' || rest.data[4] == '/'))
            return PrMimeFormat_Svg;
        if (!prStringStartsWith(rest, "<?") && !prStringStartsWith(rest, "<!"))
            break;
        PrStringView close = ">";
        if (prStringStartsWith(rest, "<!--"))
            close = "-->";
        size_t end = prStringFind(rest, close);
        if (end == rest.size)
            break;
        rest = skipSpace(prStringFrom(rest, end + close.size));
    }
    return declared ? PrMimeFormat_Xml : PrMimeFormat_None;
}

// Returns true if `text` begins with `[` and then what begins a JSON value, so that a section header of an INI file is
// not taken for JSON.
bool startsJsonArray(PrStringView text) {
    if (!prStringStartsWith(text, "["))
        return false;
    PrStringView value = skipSpace(prStringFrom(text, 1));
    if (value.size == 0)
        return true;
    char c = value.data[0];
    return c == '{' || c == '[' || c == '"' || c == '-' || c == ']' || prAsciiIsDigit(c) ||
        prStringStartsWith(value, "true") || prStringStartsWith(value, "false") || prStringStartsWith(value, "null");
}

// Guesses the format of text from its content: XML, HTML, JSON, glTF JSON or plain text.
PrMimeFormat identifyText(PrByteView bytes) {
    PrStringView text = skipSpace(textOf(bytes));
    PrMimeFormat xml = identifyXml(text);
    if (xml != PrMimeFormat_None)
        return xml;
    if (mimeSniffMatchesHtml(prStringBytes(text)))
        return PrMimeFormat_Html;
    if (prStringStartsWith(text, "{") || startsJsonArray(text)) {
        // A glTF asset is an object with an `asset` member (glTF-2.0/#asset), which writers put first.
        if (prStringStartsWith(text, "{") && prStringContains(text, "\"asset\""))
            return PrMimeFormat_Gltf;
        return PrMimeFormat_Json;
    }
    return PrMimeFormat_Text;
}

// Returns the format of the interpreter that a shebang line names (POSIX exec, `#!` and a path), or None. The program
// env runs the first of its arguments that is not an option or an assignment, as `#!/usr/bin/env python3` runs python3.
PrMimeFormat identifyShebang(PrStringView text) {
    if (!prStringStartsWith(text, "#!"))
        return PrMimeFormat_None;
    PrStringView rest = prStringFrom(text, 2);
    PrStringView line = prStringHead(rest, prStringFindByte(rest, '\n'));
    size_t at = 0;
    bool env = false;
    while (at < line.size) {
        while (at < line.size && (line.data[at] == ' ' || line.data[at] == '\t' || line.data[at] == '\r'))
            ++at;
        size_t end = at;
        while (end < line.size && line.data[end] != ' ' && line.data[end] != '\t' && line.data[end] != '\r')
            ++end;
        PrStringView word = prStringSlice(line, at, end - at);
        at = end;
        if (word.size == 0)
            break;
        if (env && (prStringStartsWith(word, "-") || prStringFindByte(word, '=') != word.size))
            continue;
        size_t slash = prStringFindLastByte(word, '/');
        PrStringView program = slash == word.size ? word : prStringFrom(word, slash + 1);
        if (!env && program == "env") {
            env = true;
            continue;
        }
        size_t named = program.size;
        while (named > 0 && (prAsciiIsDigit(program.data[named - 1]) || program.data[named - 1] == '.'))
            --named;
        for (const NamedFormat& interpreter : kInterpreters) {
            if (prStringHead(program, named) == interpreter.name)
                return interpreter.format;
        }
        break;
    }
    return PrMimeFormat_None;
}

// Returns the last part of `name`, a file name or a path. Writes the extension of that part, without the dot, to
// `extension`. The extension is empty if the part has no dot, or if its only dot begins it, as in the name of a hidden
// file.
PrStringView lastPart(PrStringView name, PrStringView* extension) {
    size_t slash = prStringFindLastByte(name, '/');
#if defined(_WIN32)
    size_t backslash = prStringFindLastByte(name, '\\');
    if (backslash != name.size && (slash == name.size || backslash > slash))
        slash = backslash;
#endif
    PrStringView last = slash == name.size ? name : prStringFrom(name, slash + 1);
    size_t dot = prStringFindLastByte(last, '.');
    *extension = dot == last.size || dot == 0 ? PrStringView{} : prStringFrom(last, dot + 1);
    return last;
}

// Returns the text format that `name`, a file name or a path, implies by its last part, or None.
PrMimeFormat formatOfName(PrStringView name) {
    PrStringView extension;
    PrStringView last = lastPart(name, &extension);
    for (const NamedFormat& file : kFileNames) {
        if (last == file.name)
            return file.format;
    }
    for (const NamedFormat& known : kExtensions) {
        if (!extension.isEmpty() && prAsciiEqualsFold(extension, known.name))
            return known.format;
    }
    return PrMimeFormat_None;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrMimeFormat prMimeFormatFromBytes(PrByteView bytes, PrStringView fileName) {
    const PrByteView whole = bytes;
    if (bytes.size > kPrMimeFormatMaxBytes)
        bytes.size = kPrMimeFormatMaxBytes;
    // Empty bytes are empty text, which the name refines as it does any text.
    if (bytes.data == nullptr)
        bytes = PrByteView{reinterpret_cast<const uint8_t*>(""), 0};
    for (const Signature& signature : kSignatures) {
        if (!startsWith(bytes, signature.offset, signature.bytes))
            continue;
        if (signature.format == PrMimeFormat_Png)
            return identifyPng(bytes);
        return signature.format;
    }
    if (startsWith(bytes, 0, "glTF") && bytes.size >= 8 && prMemReadLeU32(bytes.data + 4) == 2)
        return PrMimeFormat_Glb;
    if (isRiff(bytes, "WEBP"))
        return PrMimeFormat_Webp;
    if (isRiff(bytes, "WAVE"))
        return PrMimeFormat_Wav;
    if (isRiff(bytes, "AVI "))
        return PrMimeFormat_Avi;
    if (startsWith(bytes, 0, "FORM") && (startsWith(bytes, 8, "AIFF") || startsWith(bytes, 8, "AIFC")))
        return PrMimeFormat_Aiff;
    if (startsWith(bytes, 0, "BZh") && bytes.size > 3 && bytes.data[3] >= '1' && bytes.data[3] <= '9')
        return PrMimeFormat_Bzip2;
    PrMimeFormat found = identifyZip(bytes);
    if (found == PrMimeFormat_None)
        found = identifyIsoMedia(bytes);
    if (found == PrMimeFormat_None)
        found = identifyEbml(bytes);
    if (found != PrMimeFormat_None)
        return found;
    if (isTrueType(bytes))
        return PrMimeFormat_Ttf;
    if (isBmp(bytes))
        return PrMimeFormat_Bmp;
    if (isIco(bytes))
        return PrMimeFormat_Ico;
    if (isPe(bytes))
        return PrMimeFormat_Pe;
    if (isMpegAudio(bytes))
        return PrMimeFormat_Mp3;
    if (isPnm(bytes))
        return PrMimeFormat_Pnm;
    if (isTgaHeader(bytes) && (hasTgaFooter(whole) || prMimeFormatFromFileName(fileName) == PrMimeFormat_Tga))
        return PrMimeFormat_Tga;
    if (!mimeSniffIsText(bytes))
        return PrMimeFormat_None;
    PrMimeFormat declared = identifyShebang(textOf(bytes));
    if (declared != PrMimeFormat_None)
        return declared;
    PrMimeFormat named = formatOfName(fileName);
    if (named != PrMimeFormat_None)
        return named;
    return identifyText(bytes);
}

PrMimeFormatInfo prMimeFormatInfo(PrMimeFormat format) {
    PR_ASSERT(format < PrMimeFormat_Count);
    return kFormats[format];
}

PrMimeFormat prMimeFormatFromId(PrStringView id) {
    for (uint32_t i = 0; i < PrMimeFormat_Count; ++i) {
        if (kFormats[i].id == id)
            return PrMimeFormat(i);
    }
    return PrMimeFormat_Count;
}

PrMimeFormat prMimeFormatFromFileName(PrStringView fileName) {
    PrStringView extension;
    lastPart(fileName, &extension);
    for (const NamedFormat& known : kBinaryExtensions) {
        if (!extension.isEmpty() && prAsciiEqualsFold(extension, known.name))
            return known.format;
    }
    return formatOfName(fileName);
}
