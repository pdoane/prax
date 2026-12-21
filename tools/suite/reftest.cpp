// The reftest harness, which the runners of every suite that compares renders drive (tools/suite/reftest.py,
// tools/suite/wpt/wpt.py). It renders a document and compares it with its reference.
//
// `--render <settings>` renders as a suite's settings say (tools/suite/suite_render.h), `--shaper <name>` shapes text
// with the shaper of lib/text that it names, the default shaper otherwise, and `--hinting <name>` hints fonts as it
// names with the default hinter, none by default. A case's input is lines: the document; its reference, an image or
// another document; the size to render at, `<width>x<height>`, or `-` for the reference image's size; where to write
// the render, the reference and their difference, each `-` for nowhere; and, optionally, when an animation is rendered:
// a time in seconds for an SVG document, and a frame, counted from the in point, for a Lottie animation; or for a PDF
// file, the index of the page to render, from zero, and, optionally, the password that opens the file, which may be
// empty, and `print` to draw the page for print rather than for display.
//
// The cpu backend renders a document according to its type. lib/svg renders an SVG, as a standalone document or as an
// image if the settings say so. lib/lottie renders a Lottie animation (`.json`, or a dotLottie archive's first
// animation) over the settings' background, fitted to the size as its players fit it. Its text is set in the settings'
// fonts, or in the system's without settings. lib/pdf renders a page of a PDF file over the settings' background,
// stretched to the size, as PDFium's test renderer stretches a page to its bitmap. An image, a PNG or a WebP file, is a
// render made elsewhere, such as a page that pr_shell captured (--screenshot) or pdf.js drew, and must have the
// requested size. A type that the engine does not render returns NotSupported. A reference image is composited over the
// background if the settings say so.
//
// The answer holds the status; the image corpora's figures (draw/tests/compare.h); WPT's figures, which are the largest
// channel difference and the number of pixels that differ; whether the reference draws anything at all; and the number
// of milliseconds that rendering the document took.

#include "pr/assert.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/dom_xml.h"
#include "pr/draw_cpu.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_picture.h"
#include "pr/draw_renderer_backend.h"
#include "pr/file.h"
#include "pr/font_hinter.h"
#include "pr/font_select.h"
#include "pr/font_set.h"
#include "pr/gpu_memory.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/image_texture_source.h"
#include "pr/lottie.h"
#include "pr/lottie_archive.h"
#include "pr/pdf_document.h"
#include "pr/pdf_draw.h"
#include "pr/pdf_file.h"
#include "pr/string_ops.h"
#include "pr/svg.h"
#include "pr/svg_render.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#include "pr/time.h"
#include "pr/url_data.h"

#include "tools/harness/compare.h"
#include "tools/harness/harness.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_png.h"
#include "tools/suite/suite_render.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace harness;
using namespace pr;
using namespace suite;

namespace {

struct Image {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;          // straight
};

// Returns true if the file at `path` is an image, a render made elsewhere, by its extension.
bool isImage(const std::string& path) {
    return path.ends_with(".png") || path.ends_with(".webp");
}

// Reads the image at `path` as straight RGBA. Returns false if it cannot be read.
bool readImage(const PrImageCodecSet* imageCodec, const std::string& path, Image* out) {
    const PrBlobSource* source = prFileSource(systemFiles(), path.c_str());
    PrImageDecoder* decoder = prImageDecoderCreate(imageCodec);
    bool ok = prImageDecoderOpen(decoder, source, nullptr) == PrStatus_Ok;
    prBlobSourceRelease(source);
    if (ok) {
        const PrImageInfo* info = prImageDecoderInfo(decoder);
        const bool swaps = prImageOrientationSwapsAxes(info->orientation);
        out->width = swaps ? info->extent.y : info->extent.x;
        out->height = swaps ? info->extent.x : info->extent.y;
        out->rgba.resize(size_t(out->width) * out->height * 4);
        const PrPixels pixels{out->rgba.data(), size_t(out->width) * 4, {out->width, out->height}};
        ok = prImageDecoderReadRgba8(decoder, 0, PrImageAlpha_Straight, info->orientation, pixels) == PrStatus_Ok;
    }
    prImageDecoderDestroy(decoder);
    return ok;
}

// Composites the straight RGBA of `image` over `background`, where the image is not opaque.
void compositeOver(Image* image, PrColor background) {
    float under[3] = {background.r, background.g, background.b};
    for (size_t i = 0; i + 3 < image->rgba.size(); i += 4) {
        float alpha = float(image->rgba[i + 3]) / 255;
        float a = alpha + background.a * (1 - alpha);
        for (size_t c = 0; c < 3; ++c) {
            float color = float(image->rgba[i + c]) / 255;
            float mixed = a > 0 ? (color * alpha + under[c] * background.a * (1 - alpha)) / a : 0;
            image->rgba[i + c] = uint8_t(std::lround(std::fmin(std::fmax(mixed, 0.0f), 1.0f) * 255));
        }
        image->rgba[i + 3] = uint8_t(std::lround(a * 255));
    }
}

bool writePng(const std::string& path, const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height) {
    return harnessWritePng(path.c_str(), PrPixelView{rgba.data(), size_t(width) * 4, {width, height}});
}

// The documents that a render has loaded, each with the path that it came from, against which the references in it
// resolve.
struct Documents {
    std::vector<std::pair<PrDomDocument*, std::string>> loaded;

    ~Documents() {
        for (auto& [document, path] : loaded)
            prDomDocumentRelease(document);
    }

    PrDomDocument* PR_NULLABLE load(const std::string& path) {
        for (auto& [document, from] : loaded)
            if (from == path)
                return document;
        PrTextBuffer source = {};
        if (!harnessReadFile(&source, path.c_str()))
            return nullptr;
        PrStringView bytes = prTextBufferView(&source);
        PrByteView view{reinterpret_cast<const uint8_t*>(bytes.data), bytes.size};
        PrDomDocument* document = prDomParseXmlBytes(view, "image/svg+xml", nullptr);
        prSvgEnable(document);
        prTextBufferReset(&source);
        loaded.emplace_back(document, path);
        return document;
    }
};

// What loads the images that a document names: its codecs, the documents whose paths references in them resolve
// against, and the fonts and the shaper that an SVG image sets its text with, the document's own. An SVG image is in
// secure static mode, whose own images load only from data: URLs, so its loader has no documents.
struct Images {
    const PrCompressCodecSet* compressCodec;
    const PrImageCodecSet* imageCodec;
    Documents* PR_NULLABLE documents;
    PrTextureCache* textures;           // the cache on the renderer's device that realizes the images
    PrFontSet* PR_NULLABLE fonts;
    PrTextShaper* PR_NULLABLE shaper;
};

// Replaces `bytes` with what they decompress to, if they are gzip, as an svgz file is. Returns false if they do not
// decompress.
bool gunzip(const PrCompressCodecSet* codec, std::string* bytes) {
    if (bytes->size() < 2 || uint8_t((*bytes)[0]) != 0x1f || uint8_t((*bytes)[1]) != 0x8b)
        return true;
    PrByteView input{reinterpret_cast<const uint8_t*>(bytes->data()), bytes->size()};
    for (size_t capacity = bytes->size() * 4;; capacity *= 2) {
        std::string output(capacity, '\0');
        PrCompressRead read{};
        PrStatus status = prCompressCodecSetDecode(codec, PrCompressFormat_Gzip, input,
            reinterpret_cast<uint8_t*>(output.data()), capacity, &read);
        if (status != PrStatus_Ok)
            return false;
        if (read.progress == PrCompressProgress_Output)
            continue;
        output.resize(read.written);
        *bytes = std::move(output);
        return true;
    }
}

bool loadImage(void* PR_NULLABLE context, PrDomDocument* from, PrStringView url, PrSvgLoadedImage* out);

// Writes the image that `bytes` hold to `out`: an SVG image, named by a URL whose fragment is `fragment`, or a raster
// image.
bool decodeImage(const Images& images, std::string bytes, PrStringView fragment, PrSvgLoadedImage* out) {
    if (!gunzip(images.compressCodec, &bytes))
        return false;
    PrStringView text{bytes.data(), bytes.size()};
    PrStringView head = prStringSlice(text, 0, text.size < 512 ? text.size : 512);
    if (prStringContains(head, "<svg")) {
        PrByteView view{reinterpret_cast<const uint8_t*>(text.data), text.size};
        PrDomDocument* document = prDomParseXmlBytes(view, "image/svg+xml", nullptr);
        if (document == nullptr)
            return false;
        prSvgEnable(document);
        PrDomElement* root = prDomDocumentElement(document);
        PrSvgElement* svg = root != nullptr ? prSvgElementQuery(prDomElementAsEventTarget(root)) : nullptr;
        Images secure{images.compressCodec, images.imageCodec, nullptr, images.textures, images.fonts, images.shaper};
        PrSvgDrawOptions options = prSvgDrawOptionsDefault();
        options.textures = images.textures;
        options.fonts = images.fonts;
        options.shaper = images.shaper;
        options.loadImage = loadImage;
        options.loadContext = &secure;
        if (svg != nullptr)
            out->svg = prSvgImageCreate(svg, fragment, &options);
        prDomDocumentRelease(document);
        return out->svg != nullptr;
    }
    PrByteView view{reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()};
    return prImageTextureSourceOpenBytes(view, images.imageCodec, nullptr, PrImageTextureColor_Srgb, &out->raster) ==
        PrStatus_Ok;
}

// Loads an image that a reference names (PrSvgLoadImageFn): a data: URL, or a file beside the document that names it.
bool loadImage(void* PR_NULLABLE context, PrDomDocument* from, PrStringView url, PrSvgLoadedImage* out) {
    const Images& images = *static_cast<const Images*>(context);
    size_t hash = prStringFindByte(url, '#');
    PrStringView fragment = hash < url.size ? prStringSlice(url, hash + 1, url.size - hash - 1) : PrStringView{};
    PrStringView address = prStringSlice(url, 0, hash);
    PrRawString body{};
    PrRawString type{};
    if (prUrlProcessData(address, &body, &type) == PrStatus_Ok) {
        std::string bytes(prRawStringView(&body).data, prRawStringView(&body).size);
        prRawStringReset(&body);
        prRawStringReset(&type);
        return decodeImage(images, std::move(bytes), fragment, out);
    }
    if (images.documents == nullptr)
        return false;
    for (auto& [document, path] : images.documents->loaded) {
        if (document != from)
            continue;
        std::string file = path.substr(0, path.find_last_of('/') + 1) + std::string(address.data, address.size);
        PrTextBuffer source = {};
        bool read = harnessReadFile(&source, file.c_str());
        PrStringView sourceText = prTextBufferView(&source);
        std::string bytes(sourceText.data, sourceText.size);
        prTextBufferReset(&source);
        return read && decodeImage(images, std::move(bytes), fragment, out);
    }
    return false;
}

PrDomDocument* PR_NULLABLE loadReferenced(void* PR_NULLABLE context, PrDomDocument* from, PrStringView url) {
    Documents* documents = static_cast<Images*>(context)->documents;
    for (auto& [document, path] : documents->loaded) {
        if (document != from)
            continue;
        std::string directory = path.substr(0, path.find_last_of('/') + 1);
        return documents->load(directory + std::string(url.data, url.size));
    }
    return nullptr;
}

// The files beside a Lottie animation that it names, each kept until the animation is read.
struct LottieFiles {
    std::string directory;
    std::vector<std::unique_ptr<PrTextBuffer>> read;

    ~LottieFiles() {
        for (std::unique_ptr<PrTextBuffer>& buffer : read)
            prTextBufferReset(buffer.get());
    }
};

bool loadLottieFile(void* PR_NULLABLE context, PrStringView path, PrByteView* out) {
    LottieFiles* files = static_cast<LottieFiles*>(context);
    std::unique_ptr<PrTextBuffer> buffer = std::make_unique<PrTextBuffer>();
    std::string full = files->directory + std::string(path.data, path.size);
    if (!harnessReadFile(buffer.get(), full.c_str()))
        return false;
    PrStringView view = prTextBufferView(buffer.get());
    *out = PrByteView{reinterpret_cast<const uint8_t*>(view.data), view.size};
    files->read.push_back(std::move(buffer));
    return true;
}

// The fonts that Lottie text is set in without settings: the system's fonts, with a browser's default family. Created
// when a case first needs them.
struct LottieFonts {
    PrFontSet* fonts = nullptr;

    ~LottieFonts() { prFontSetDestroy(fonts); }
};

PrFontSet* lottieFonts() {
    static LottieFonts text;
    if (text.fonts == nullptr) {
        text.fonts = prFontSetCreate(nullptr);
        prFontSetSetSystem(text.fonts, prFontSystemCreate(PrFontSystemBackend_Default, systemFiles()));
        prFontSetSetDefaultFamily(text.fonts, prFontFamilyFromName("Times"));
    }
    return text.fonts;
}

// Records the Lottie animation at `frame`, counted from its in point, fitted and centered in `width` by `height` over
// the suite's background, with its text set in the suite's fonts and shaped by `shaper`. The animation is a JSON file,
// or a dotLottie archive's first animation.
PrStatus recordLottie(const PrCompressCodecSet* compressCodec, const PrImageCodecSet* imageCodec, PrTextureCache* textures,
        const SuiteRender& suite, PrTextShaper* shaper, const std::string& path, float width, float height, double frame,
        PrDrawRecorder* recorder) {
    PrTextBuffer source = {};
    if (!harnessReadFile(&source, path.c_str()))
        return PrStatus_NotFound;
    LottieFiles files;
    files.directory = path.substr(0, path.find_last_of('/') + 1);
    PrLottieOptions options{};
    options.codec = imageCodec;
    options.textures = textures;
    options.load = loadLottieFile;
    options.loadContext = &files;
    options.fonts = suite.fonts != nullptr ? suite.fonts : lottieFonts();
    options.shaper = shaper;
    PrLottieAnimation* animation = nullptr;
    PrStatus status = PrStatus_Ok;
    if (path.ends_with(".lottie")) {
        PrStringView bytes = prTextBufferView(&source);
        PrLottieArchive* archive = prLottieArchiveCreate(compressCodec);
        status = prLottieArchiveOpen(archive, PrByteView{reinterpret_cast<const uint8_t*>(bytes.data), bytes.size});
        if (status == PrStatus_Ok && prLottieArchiveAnimationCount(archive) > 0)
            status = prLottieAnimationCreateFromArchive(archive, 0, &options, &animation);
        else if (status == PrStatus_Ok)
            status = PrStatus_NotFound;
        prLottieArchiveDestroy(archive);
    } else {
        status = prLottieAnimationCreate(prTextBufferView(&source), &options, &animation);
    }
    prTextBufferReset(&source);
    if (status != PrStatus_Ok)
        return status;
    PrLottieInfo info = prLottieAnimationInfo(animation);
    // Drawn over the background that the reference draws over, because blend modes blend with it.
    prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, width, height}),
        PrDrawPaint{.color = suite.background, .composite = PrDrawComposite_Copy});
    double scale = 1;
    if (info.extent.x > 0 && info.extent.y > 0)
        scale = std::fmin(double(width) / double(info.extent.x), double(height) / double(info.extent.y));
    PrDAffine2 fit{
        scale, 0, 0, scale, (double(width) - double(info.extent.x) * scale) / 2,
        (double(height) - double(info.extent.y) * scale) / 2,
    };
    prDrawPushTransform(recorder, PrDrawTransform{.affine = fit});
    prLottieAnimationDraw(animation, info.inPoint + frame, recorder);
    prDrawPop(recorder);
    prLottieAnimationDestroy(animation);
    return PrStatus_Ok;
}

// Records page `page` of the PDF file at `path`, opened with `password`, over the suite's background, stretched to
// `width` by `height`, for `intent`.
PrStatus recordPdf(const PrCompressCodecSet* compressCodec, const PrImageCodecSet* imageCodec, PrTextureCache* textures,
        const SuiteRender& suite, const std::string& path, PrStringView password, PrPdfIntent intent, float width,
        float height, uint32_t page, PrDrawRecorder* recorder) {
    PrTextBuffer source = {};
    if (!harnessReadFile(&source, path.c_str()))
        return PrStatus_NotFound;
    PrStringView view = prTextBufferView(&source);
    const PrBlob* bytes = prBlobCopy(PrByteView{reinterpret_cast<const uint8_t*>(view.data), view.size});
    prTextBufferReset(&source);
    PrPdfFileOptions fileOptions = prPdfFileOptionsDefault();
    fileOptions.password = password;
    PrPdfFile* file = nullptr;
    PrStatus status = prPdfFileCreate(bytes, compressCodec, &fileOptions, &file);
    prBlobRelease(bytes);
    PrPdfDocument* document = nullptr;
    PrPdfDocumentOptions documentOptions = prPdfDocumentOptionsDefault();
    documentOptions.fonts = suite.fonts;
    if (status == PrStatus_Ok)
        status = prPdfDocumentCreate(file, &documentOptions, &document);
    if (status == PrStatus_Ok && page >= prPdfDocumentPageCount(document))
        status = PrStatus_OutOfRange;
    if (status == PrStatus_Ok) {
        PrPdfPage shown = prPdfDocumentPage(document, page);
        PrVec2 extent = prPdfPageExtent(&shown);
        prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, width, height}),
            PrDrawPaint{.color = suite.background, .composite = PrDrawComposite_Copy});
        prDrawPushTransform(recorder, PrDrawTransform{
            .affine = PrDAffine2{
                extent.x > 0 ? double(width) / double(extent.x) : 1, 0, 0,
                extent.y > 0 ? double(height) / double(extent.y) : 1, 0, 0,
            },
        });
        PrPdfDrawOptions options = prPdfDrawOptionsDefault();
        options.codec = imageCodec;
        options.textures = textures;
        options.intent = intent;
        prPdfPageDraw(document, page, &options, recorder);
        prDrawPop(recorder);
    }
    prPdfDocumentDestroy(document);
    prPdfFileDestroy(file);
    return status;
}

// The renderer that renders the documents, and the recorder that records them.
struct Renderer {
    PrDrawRenderer* renderer;
    PrDrawRecorder* recorder;
};

// Renders the picture that the renderer's recorder recorded over `pixels`.
PrStatus renderRecorded(const Renderer& r, PrPixels pixels) {
    PrDrawPlay play{.picture = prDrawRecorderFinish(r.recorder)};
    PrStatus status = prDrawRendererRenderPixels(r.renderer, &play, pixels, PrPixelFormat_Bgra8);
    prDrawPictureRelease(play.picture);
    return status;
}

// Renders the document onto transparent pixels of the given size, as straight RGBA. `time` is a time in seconds for an
// SVG document, a frame for a Lottie animation, and a page for a PDF file, which `password` opens and which is drawn
// for `intent`.
PrStatus render(const Renderer& renderer, const PrCompressCodecSet* compressCodec, const PrImageCodecSet* imageCodec,
        PrTextureCache* textures, const SuiteRender& suite, PrTextShaper* shaper, const std::string& path,
        uint32_t width, uint32_t height, double time, PrStringView password, PrPdfIntent intent, std::vector<uint8_t>* rgba) {
    rgba->assign(size_t(width) * height * 4, 0);
    if (isImage(path)) {
        Image image;
        if (!readImage(imageCodec, path, &image))
            return PrStatus_NotFound;
        if (image.width != width || image.height != height)
            return PrStatus_InvalidData;
        *rgba = std::move(image.rgba);
        return PrStatus_Ok;
    }
    if (path.ends_with(".json") || path.ends_with(".lottie") || path.ends_with(".pdf")) {
        prDrawRecorderBegin(renderer.recorder);
        PrStatus status = PrStatus_Ok;
        if (path.ends_with(".pdf"))
            status = recordPdf(compressCodec, imageCodec, textures, suite, path, password, intent, float(width),
                float(height), uint32_t(time), renderer.recorder);
        else
            status = recordLottie(compressCodec, imageCodec, textures, suite, shaper, path, float(width),
                float(height), time, renderer.recorder);
        PrPixels pixels{rgba->data(), size_t(width) * 4, {width, height}};
        if (status == PrStatus_Ok)
            status = renderRecorded(renderer, pixels);
        straightenBgra(rgba->data(), width, height, size_t(width) * 4);
        return status;
    }
    if (!path.ends_with(".svg"))
        return PrStatus_NotSupported;
    Documents documents;
    PrDomDocument* document = documents.load(path);
    if (document == nullptr)
        return PrStatus_NotFound;
    PrDomElement* root = prDomDocumentElement(document);
    PrSvgElement* svg = root != nullptr ? prSvgElementQuery(prDomElementAsEventTarget(root)) : nullptr;
    PrStatus status = PrStatus_NotSupported;
    prDrawRecorderBegin(renderer.recorder);
    Images images{compressCodec, imageCodec, &documents, textures, suite.fonts, shaper};
    PrSvgDrawOptions options{};
    options.textures = textures;
    options.fonts = suite.fonts;
    options.shaper = shaper;
    options.load = loadReferenced;
    options.loadImage = loadImage;
    options.loadContext = &images;
    if (svg != nullptr && suite.svgImage) {
        // The image loads the files beside the document too, which secure static mode would not, because the suite's
        // cases show their images as a standalone document does.
        const PrSvgImage* image = prSvgImageCreate(svg, {}, &options);
        prSvgImageDraw(image, PrVec2{float(width), float(height)}, renderer.recorder);
        prSvgImageRelease(image);
        status = PrStatus_Ok;
    } else if (svg != nullptr) {
        prSvgElementDraw(svg, PrVec2{float(width), float(height)}, &options, renderer.recorder);
        status = PrStatus_Ok;
    }
    PrPixels pixels{rgba->data(), size_t(width) * 4, {width, height}};
    if (status == PrStatus_Ok)
        status = renderRecorded(renderer, pixels);
    straightenBgra(rgba->data(), width, height, size_t(width) * 4);
    return status;
}

void writeFigure(PrTextBuffer* out, const char* name, double value) {
    char text[64];
    std::snprintf(text, sizeof(text), ",\"%s\":%.9g", name, value);
    prTextBufferAppend(out, text);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    SuiteRender suite{};
    PrTextShaperBackend shaper = PrTextShaperBackend_Default;
    PrFontHinting hinting = PrFontHinting_None;
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string value = argv[i + 1];
        PrTextShaperBackend named = PrTextShaperBackend(prBackendFromName(prTextShaperSelectInterface(), value));
        if (std::string(argv[i]) == "--shaper" && prBackendIsBuilt(prTextShaperSelectInterface(), named)) {
            shaper = named;
        } else if (std::string(argv[i]) == "--hinting" && prFontHintingFromName(value) != PrFontHinting_Count) {
            hinting = prFontHintingFromName(value);
        } else if (std::string(argv[i]) != "--render") {
            std::fprintf(stderr, "usage: reftest [--render <settings>] [--shaper <name>] [--hinting none|light|full]\n");
            return 1;
        } else if (!suiteRenderRead(&suite, value, PR_ROOT_DIR)) {
            std::fprintf(stderr, "cannot read %s\n", value.c_str());
            return 1;
        }
    }
    PrTextShaper* textShaper = prTextShaperCreate(shaper);
    // The hinter lives as long as the process, because the fonts that name it are kept.
    PrFontHinter* hinter = hinting != PrFontHinting_None ? prFontHinterCreate(PrFontHinterBackend_Default) : nullptr;
    if (suite.fonts != nullptr)
        prFontSetSetHinting(suite.fonts, hinting, hinter);
    prFontSetSetHinting(lottieFonts(), hinting, hinter);
    PrCompressCodecSet* compressCodec = prCompressCodecSetCreateDefault();
    PrImageCodecSet* imageCodec = prImageCodecSetCreateDefault(compressCodec);
    // The renderer, its images and the images of its glyphs are on one memory device. The device's cache realizes each
    // image when it is first asked for, so that a render draws every image.
    PrGpuDevice* memory = prGpuMemoryCreate(nullptr);
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(memory);
    PrTextureCache* textures = prTextureCacheCreate(&texturesDesc);
    // lib/draw draws glyphs at its atlas's phases, so that runs that a document splits differently from its reference
    // draw alike, as reftests expect.
    PrDrawGlyphDecoder* decoders[] = {
        prDrawGlyphSvgCreate(compressCodec, textures),
        prDrawGlyphBitmapCreate(imageCodec, textures),
    };
    PrDrawGlyphDecoderSet* glyphDecoder = prDrawGlyphDecoderSetCreate(decoders, 2);
    PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    options.glyphDecoders = glyphDecoder;
    PrDrawExecutor* executor = nullptr;
    Renderer renderer{};
    if (prDrawCpuCreate(memory, nullptr, &executor) == PrStatus_Ok)
        prDrawRendererCreate(executor, &options, &renderer.renderer);
    renderer.recorder = prDrawRecorderCreate();
    HarnessCase test = {};
    while (harnessReadCase(&test)) {
        // Each case is a frame of the cache. The trim may evict what earlier cases drew and nothing holds now.
        prTextureCacheTrim(textures);
        std::vector<std::string> paths;
        PrStringView input = prTextBufferView(&test.input);
        size_t start = 0;
        for (size_t i = 0; i <= input.size; ++i) {
            if (i == input.size || input.data[i] == '\n') {
                paths.emplace_back(input.data + start, i - start);
                start = i + 1;
            }
        }
        if (paths.size() < 6 || paths.size() > 9)
            return 1;
        double time = paths.size() >= 7 ? std::strtod(paths[6].c_str(), nullptr) : 0;
        PrStringView password{};
        if (paths.size() >= 8)
            password = paths[7];
        PrPdfIntent intent = paths.size() == 9 && paths[8] == "print" ? PrPdfIntent_Print : PrPdfIntent_Display;

        PrTextBuffer out = {};
        Image reference;
        PrStatus status = PrStatus_Ok;
        if (!isImage(paths[1])) {
            unsigned width = 0;
            unsigned height = 0;
            if (std::sscanf(paths[2].c_str(), "%ux%u", &width, &height) != 2)
                return 1;
            reference.width = width;
            reference.height = height;
            status = render(renderer, compressCodec, imageCodec, textures, suite, textShaper, paths[1], width, height, time,
                password, intent, &reference.rgba);
            if (status != PrStatus_Ok)
                reference.rgba.clear();
        } else if (!readImage(imageCodec, paths[1], &reference)) {
            status = PrStatus_NotFound;
        } else if (suite.referencesOverBackground) {
            compositeOver(&reference, suite.background);
        }
        if (status == PrStatus_Ok && paths[4] != "-")
            writePng(paths[4], reference.rgba, reference.width, reference.height);
        std::vector<uint8_t> rendered;
        PrClockTime started = prClockNow(systemClock());
        if (status == PrStatus_Ok)
            status = render(renderer, compressCodec, imageCodec, textures, suite, textShaper, paths[0], reference.width,
                reference.height, time, password, intent, &rendered);
        double ms = prClockNow(systemClock()) - started;
        prTextBufferAppend(&out, "{\"status\":");
        harnessWriteString(&out, prStatusName(status));
        if (!rendered.empty()) {
            std::vector<uint8_t> diff(rendered.size());
            size_t stride = size_t(reference.width) * 4;
            ImageDifference d = compareImages(reference.rgba.data(), rendered.data(), reference.width,
                reference.height, stride, ImageComparison{}, diff.data());
            writeFigure(&out, "changed", d.changedRatio);
            writeFigure(&out, "content", d.contentChangedRatio);
            writeFigure(&out, "mae", d.mae);
            PixelDifference p = countDifferences(reference.rgba.data(), rendered.data(), reference.width,
                reference.height, stride);
            writeFigure(&out, "maxDifference", double(p.maxDifference));
            writeFigure(&out, "differingPixels", double(p.differingPixels));
            PixelDifference shifted = countShiftedDifferences(reference.rgba.data(), rendered.data(), reference.width,
                reference.height, stride);
            writeFigure(&out, "shiftedMaxDifference", double(shifted.maxDifference));
            writeFigure(&out, "shiftedDifferingPixels", double(shifted.differingPixels));
            if (paths[3] != "-")
                writePng(paths[3], rendered, reference.width, reference.height);
            if (paths[5] != "-")
                writePng(paths[5], diff, reference.width, reference.height);
        }
        writeFigure(&out, "ms", ms);
        prTextBufferAppendChar(&out, '}');
        harnessWriteLine(prTextBufferView(&out));
        prTextBufferReset(&out);
    }
    harnessCaseReset(&test);
    prDrawRecorderDestroy(renderer.recorder);
    prDrawRendererDestroy(renderer.renderer);
    prDrawGlyphDecoderSetDestroy(glyphDecoder);
    prTextureCacheDestroy(textures);
    prGpuDeviceDestroy(memory);
    prImageCodecSetDestroy(imageCodec);
    prCompressCodecSetDestroy(compressCodec);
    prTextShaperDestroy(textShaper);
    suiteRenderReset(&suite);
    return 0;
}
