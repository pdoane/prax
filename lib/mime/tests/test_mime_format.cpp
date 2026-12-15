#include "pr/mime_format.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

// Returns the id of the format that prMimeFormatFromBytes identifies for `bytes` and `name`.
PrStringView identified(PrStringView bytes, PrStringView name = "") {
    PrByteView view{reinterpret_cast<const uint8_t*>(bytes.data), bytes.size};
    return prMimeFormatInfo(prMimeFormatFromBytes(view, name)).id;
}

// The local header of a ZIP archive whose first entry is named `name`.
String zipWith(PrStringView name) {
    String header({"PK\x03\x04", 4});
    for (int i = 4; i < 26; ++i)
        header.append(1, '\0');
    header.append(1, char(name.size));
    header.append(1, '\0');
    header.append(1, '\0');
    header.append(1, '\0');
    header.append(name);
    return header;
}

// The start of an ISO base media file whose `ftyp` box has the major brand `brand`.
String ftyp(PrStringView brand) {
    String box({"\0\0\0\x14" "ftyp", 8});
    box.append(brand);
    box.append({"\0\0\0\0", 4});
    box.append(brand);
    return box;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("signatures identify images") {
    CHECK(identified({"\x89PNG\r\n\x1a\n\0\0\0\x0dIHDR", 16}) == "png");
    CHECK(identified({"\x89PNG\r\n\x1a\n\0\0\0\x08" "acTL", 16}) == "apng");
    CHECK(identified({"\xff\xd8\xff\xe0", 4}) == "jpeg");
    CHECK(identified("GIF89a....") == "gif");
    CHECK(identified({"RIFF\x10\0\0\0WEBPVP8 ", 16}) == "webp");
    CHECK(identified({"\xabKTX 20\xbb\r\n\x1a\n", 12}) == "ktx2");
    CHECK(identified({"\xabKTX 11\xbb\r\n\x1a\n", 12}) == "ktx");
    CHECK(identified("#?RADIANCE\n") == "hdr");
    CHECK(identified({"II*\0", 4}) == "tiff");
    CHECK(identified("DDS |") == "dds");
    CHECK(identified({"\0\0\x01\0\x01\0\x10\x10\0\0\x01\0\x20\0\0\x01\0\0\x16\0\0\0", 22}) == "ico");
    CHECK(identified({"BM\0\0\0\0\0\0\0\0\x36\0\0\0\x28\0\0\0", 18}) == "bmp");
    CHECK(identified(ftyp("avif")) == "avif");
    CHECK(identified(ftyp("heic")) == "heif");
    CHECK(identified({"\x97JB2\r\n\x1a\n\x01", 9}) == "jbig2");
    CHECK(identified({"\0\0\0\x0cjP  \r\n\x87\n\0\0\0\x14", 16}) == "jpeg2000");
    CHECK(identified({"\xff\x4f\xff\x51\0\x29", 6}) == "jpeg2000");
    CHECK(identified("<svg xmlns=\"http://www.w3.org/2000/svg\"/>") == "svg");
    CHECK(identified("<?xml version=\"1.0\"?>\n<!-- drawn -->\n<!DOCTYPE svg>\n<svg>") == "svg");
}

TEST_CASE("a targa header is a targa by its name or its footer") {
    const String header({"\0\0\x02\0\0\0\0\0\0\0\0\0\x02\0\x02\0\x18\0", 18});
    String file = header;
    file.append(12, '\x7f');
    CHECK(identified(file, "sky.TGA") == "tga");
    CHECK(identified(file) == "data");
    String footed = file;
    footed.append(8, '\0');
    footed.append({"TRUEVISION-XFILE.\0", 18});
    CHECK(identified(footed) == "tga");
    // A header that the format does not allow is no Targa, whatever the name.
    String bad({"\0\0\x04", 3});
    bad.append(prStringFrom(file, 3));
    CHECK(identified(bad, "sky.tga") == "data");
    CHECK(prMimeFormatFromFileName("sky.tga") == PrMimeFormat_Tga);
    CHECK(prMimeFormatFromFileName("scan.jb2") == PrMimeFormat_Jbig2);
    CHECK(prMimeFormatFromFileName("scan.jp2") == PrMimeFormat_Jpeg2000);
    CHECK(prMimeFormatFromFileName("tile.j2k") == PrMimeFormat_Jpeg2000);
}

TEST_CASE("signatures identify fonts, archives and compressed streams") {
    CHECK(identified({"\0\x01\0\0\0\x0c\0\0\0\0\0\0", 12}) == "ttf");
    CHECK(identified("OTTO....") == "otf");
    CHECK(identified("wOF2....") == "woff2");
    CHECK(identified(zipWith("readme.txt")) == "zip");
    CHECK(identified(zipWith("data.json"), "data.json") == "zip");
    CHECK(identified({"\x1f\x8b\x08\0", 4}) == "gzip");
    CHECK(identified({"\x28\xb5\x2f\xfd", 4}) == "zstd");
    CHECK(identified("BZh91AY") == "bzip2");
    String tar;
    tar.append(512, '\0');
    tar.replace(257, 5, "ustar");
    CHECK(identified(tar) == "tar");
}

TEST_CASE("signatures identify 3D assets") {
    CHECK(identified({"glTF\x02\0\0\0", 8}) == "glb");
    CHECK(identified({"glTF\x01\0\0\0", 8}) != "glb");
    CHECK(identified("#usda 1.0\n(\n)\n") == "usda");
    CHECK(identified({"PXR-USDC\0\x08", 10}) == "usdc");
    // A package is an archive whose first file is a layer.
    CHECK(identified(zipWith("scene.usdc")) == "usdz");
    CHECK(identified(zipWith("Scene.USDA")) == "usdz");
    CHECK(identified(zipWith("textures/a.png")) == "zip");
    CHECK(identified("{\n  \"asset\": {\"version\": \"2.0\"}\n}") == "gltf");
    CHECK(identified("DRACO\x02\x02") == "draco");
}

TEST_CASE("signatures identify documents, media and executables") {
    CHECK(identified("%PDF-1.7") == "pdf");
    CHECK(identified("  <!DOCTYPE html><html>") == "html");
    CHECK(identified("<p>Hello</p>") == "html");
    CHECK(identified("<?xml version=\"1.0\"?><root/>") == "xml");
    CHECK(identified("[1, 2, 3]") == "json");
    CHECK(identified("{\"a\": 1}") == "json");
    CHECK(identified({"RIFF\x10\0\0\0WAVEfmt ", 16}) == "wav");
    CHECK(identified({"OggS\0\x02", 6}) == "ogg");
    CHECK(identified("ID3\x04") == "mp3");
    CHECK(identified({"\xff\xfb\x90\x64", 4}) == "mp3");
    CHECK(identified(ftyp("isom")) == "mp4");
    CHECK(identified(ftyp("qt  ")) == "quicktime");
    // A brand that starts with "mp4" is MP4, and a QuickTime movie without an ftyp box begins with its moov or mdat.
    CHECK(identified(ftyp("mp4x")) == "mp4");
    // An ftyp box whose brands are all unknown is MP4.
    CHECK(identified(ftyp("XAVC")) == "mp4");
    CHECK(identified(String({"\0\0\0\x10" "moov" "\0\0\0\0\0\0\0\0", 16})) == "quicktime");
    CHECK(identified(String({"\0\0\0\x10" "mdat" "\0\0\0\0\0\0\0\0", 16})) == "quicktime");
    CHECK(identified({"\x1a\x45\xdf\xa3\x9f\x42\x82\x84webm", 12}) == "webm");
    CHECK(identified({"\0asm\x01\0\0\0", 8}) == "wasm");
    CHECK(identified({"\x7f" "ELF\x02\x01", 6}) == "elf");
    CHECK(identified({"\xcf\xfa\xed\xfe", 4}) == "macho");
}

TEST_CASE("text is plain unless its content or its name identifies it") {
    CHECK(identified("# A heading\n\nSome text.\n") == "text");
    CHECK(identified("# A heading\n\nSome text.\n", "notes/README.md") == "markdown");
    CHECK(identified("plain words\n", "notes.txt") == "text");
    // A .txt name keeps text that looks like HTML plain.
    CHECK(identified("<p>plain words\n", "notes.txt") == "text");
    CHECK(identified("hello", "page.HTML") == "html");
    CHECK(identified("{\"scene\": 0}", "box.gltf") == "gltf");
    CHECK(identified("{\"scene\": 0}", "box.json") == "json");
    // An INI file's section is not JSON.
    CHECK(identified("[section]\nkey=value\n") == "text");
    CHECK(identified("[section]\nkey=value\n", "setup.cfg") == "ini");
    // A name that implies no format leaves the guess from the content.
    CHECK(identified("<?xml version=\"1.0\"?>\n<materialx version=\"1.39\"/>\n", "look.mtlx") == "xml");
    CHECK(identified("{\"data\": [1, 2]}", "archive/entry") == "json");
}

TEST_CASE("a name replaces what the content of text suggests") {
    // HTML's patterns begin many formats of text.
    CHECK(identified("<!DOCTYPE html>\n<p><?php echo $name; ?></p>\n") == "html");
    CHECK(identified("<!DOCTYPE html>\n<p><?php echo $name; ?></p>\n", "index.php") == "php");
    CHECK(identified("<!-- generated -->\n# A heading\n") == "html");
    CHECK(identified("<!-- generated -->\n# A heading\n", "README.md") == "markdown");
    CHECK(identified("<p align=\"center\">logo</p>\n\n# A heading\n", "README.md") == "markdown");
    CHECK(identified("<?xml version=\"1.0\"?>\n<svg/>", "icon.SVG") == "svg");
    CHECK(identified("<?xml version=\"1.0\"?>\n<html/>", "page.xhtml") == "xhtml");
    // Text whose content suggests nothing takes the language of its name.
    CHECK(identified("let x: number = 1;\n", "main.ts") == "typescript");
    CHECK(identified("const v = <div>{x}</div>;\n", "view.tsx") == "tsx");
    CHECK(identified("fn main() {}\n", "src/main.rs") == "rust");
    CHECK(identified("#include <stdio.h>\n", "point.H") == "cpp");
    CHECK(identified("#usda 1.0\n", "cube.usda") == "usda");
    CHECK(identified("def Xform \"World\" {}\n", "cube.usda") == "usda");
    // A hidden file's name is a whole name, with no extension.
    CHECK(identified("export PATH=~/bin:$PATH\n", "/home/a/.zshrc") == "shell");
    CHECK(identified("a\n", ".md") == "text");
}

TEST_CASE("a conventional file name implies its format") {
    CHECK(identified("all: main.o\n", "Makefile") == "make");
    CHECK(identified("all: main.o\n", "src/GNUmakefile") == "make");
    CHECK(identified("FROM alpine:3\n", "Dockerfile") == "dockerfile");
    CHECK(identified("FROM alpine:3\n", "api.dockerfile") == "dockerfile");
    CHECK(identified("cc_library(name = \"core\")\n", "lib/BUILD") == "starlark");
    CHECK(identified("cc_library(name = \"core\")\n", "BUILD.bazel") == "starlark");
    CHECK(identified("add_library(core a.c)\n", "CMakeLists.txt") == "cmake");
    // A whole name has its conventional case, and an extension any case.
    CHECK(identified("all: main.o\n", "MAKEFILE") == "text");
    CHECK(identified("all: main.o\n", "rules.MK") == "make");
}

TEST_CASE("a shebang line names the interpreter of a script") {
    CHECK(identified("#!/bin/sh\necho hi\n", "configure") == "shell");
    CHECK(identified("#!/usr/bin/env python3\nprint(1)\n", "tools/run") == "python");
    CHECK(identified("#!/usr/bin/env -S python3.12 -u\nprint(1)\n") == "python");
    CHECK(identified("#!/usr/bin/env LANG=C ruby\n") == "ruby");
    CHECK(identified("#! /usr/local/bin/node\r\nconsole.log(1)\r\n") == "javascript");
    CHECK(identified("#!/usr/bin/make -f\nall:\n") == "make");
    // A shebang is a signature, which a name does not override.
    CHECK(identified("#!/usr/bin/env python3\nprint(1)\n", "build.sh") == "python");
    // An interpreter that no format names leaves the name, and then the content, to decide.
    CHECK(identified("#!/usr/bin/perl\nprint 1;\n") == "text");
    CHECK(identified("#!/usr/bin/perl\nprint 1;\n", "run.sh") == "shell");
    CHECK(identified("#!/usr/bin/env\n") == "text");
}

TEST_CASE("a name never overrides a signature, nor makes binary bytes text") {
    CHECK(identified({"\x89PNG\r\n\x1a\n", 8}, "image.md") == "png");
    CHECK(identified("#usda 1.0\n", "cube.json") == "usda");
    // Binary bytes are no format at all.
    CHECK(identified({"\x01\x02\x03\x04", 4}, "notes.md") == "data");
    CHECK(identified({"\x47\x40\x00\x10\x00", 5}, "clip.ts") == "data");
}

TEST_CASE("text that is empty or cut short is text") {
    // Empty bytes are empty text.
    CHECK(identified("") == "text");
    CHECK(identified("", "empty.md") == "markdown");
    // Text is bytes without binary data, in any encoding: a UTF-8 sequence cut short, or Latin-1.
    CHECK(identified("caf\xc3") == "text");
    CHECK(identified("caf\xe9 cr\xe8me") == "text");
}

TEST_CASE("only the first bytes are read") {
    String text;
    text.append(kPrMimeFormatMaxBytes, 'a');
    text.append(1, '\x01');
    CHECK(identified(text) == "text");
}

TEST_CASE("every format has an id of its own that finds it, and a media type for the web") {
    for (uint32_t i = 0; i < PrMimeFormat_Count; ++i) {
        PrMimeFormatInfo info = prMimeFormatInfo(PrMimeFormat(i));
        CHECK(!PrStringView(info.type).isEmpty());
        CHECK(!PrStringView(info.webType).isEmpty());
        CHECK(prMimeFormatFromId(info.id) == i);
    }
    // Text in a language that the web has no type for is plain text there.
    CHECK(prMimeFormatInfo(PrMimeFormat_Python).webType == "text/plain");
    CHECK(prMimeFormatInfo(PrMimeFormat_Yaml).webType == "text/plain");
    CHECK(prMimeFormatInfo(PrMimeFormat_JavaScript).webType == "text/javascript");
    CHECK(prMimeFormatInfo(PrMimeFormat_Xhtml).webType == "application/xhtml+xml");
    CHECK(prMimeFormatInfo(PrMimeFormat_Png).webType == "image/png");
    CHECK(prMimeFormatFromId("nonesuch") == PrMimeFormat_Count);
    CHECK(prMimeFormatInfo(PrMimeFormat_Usdz).kind == PrMimeFormatKind_Model);
    CHECK(prMimeFormatInfo(PrMimeFormat_Usda).text);
    CHECK(!prMimeFormatInfo(PrMimeFormat_Usdc).text);
}

TEST_CASE("a file name gives a format by its extension in any letter case, or by a conventional whole name") {
    auto named = [](PrStringView name) { return prMimeFormatInfo(prMimeFormatFromFileName(name)).id; };
    CHECK(named("photo.JPG") == "jpeg");
    CHECK(named("shots/IMG_0001.heic") == "heif");
    CHECK(named("scan.tif") == "tiff");
    CHECK(named("backup.tar.gz") == "gzip");
    CHECK(named("src/main.rs") == "rust");
    CHECK(named("build/Makefile") == "make");
    CHECK(named(".bashrc") == "shell");
    // A name without an extension, or whose only dot begins it, names nothing by its extension.
    CHECK(named("notes") == prMimeFormatInfo(PrMimeFormat_None).id);
    CHECK(named(".png") == prMimeFormatInfo(PrMimeFormat_None).id);
#if defined(_WIN32)
    CHECK(named("C:\\Users\\photos\\cat.webp") == "webp");
#endif
}
