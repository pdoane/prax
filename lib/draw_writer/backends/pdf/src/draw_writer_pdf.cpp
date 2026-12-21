// The PDF writer, which writes plays as a PDF 2.0 document (ISO 32000-2), a page for each play, tagged if the document
// has a structure. This unit writes the document around the pages: the page tree, the resources, the metadata and the
// catalog, through lib/pdf's file writer, which writes the cross-reference data and the trailer.

#include "pr/draw_writer_pdf.h"

#include "pr/alloc.h"
#include "pr/color_profile.h"
#include "pr/string_ops.h"

#include "draw_writer/backends/pdf/src/draw_writer_pdf_content.h"
#include "draw_writer/backends/pdf/src/draw_writer_pdf_output.h"
#include "draw_writer/backends/pdf/src/draw_writer_pdf_structure.h"
#include "draw_writer/backends/pdf/src/draw_writer_pdf_text.h"

namespace pr_impl {

namespace {

// The most objects that an object stream holds, if the writer has a codec. A stream of more objects compresses better,
// and a reader decompresses the whole stream to read any one of them.
constexpr uint32_t kObjectStreamCapacity = 512;

// Adds the page's box `key`, `box` in px from the page's top left, to the page's dictionary in default user space (ISO
// 32000-2, 14.11.2), unless the box is empty or is the media box, which a missing box defaults to.
void addBox(PdfWriter& p, PrStringView key, const PdfWrittenPage& page, PrRect box) {
    if (box.right <= box.left || box.bottom <= box.top)
        return;
    if (box.left == 0 && box.top == 0 && box.right == page.extent.x && box.bottom == page.extent.y)
        return;
    double height = double(page.extent.y);
    const double corners[4] = {
        double(box.left) * kPdfPointsPerPx, (height - double(box.bottom)) * kPdfPointsPerPx,
        double(box.right) * kPdfPointsPerPx, (height - double(box.top)) * kPdfPointsPerPx,
    };
    prPdfBuilderAddEntry(p.values, key, pdfNumbers(p.values, corners));
}

// Returns true if the document conforms to PDF/UA-2 (ISO 14289-2), which the writer claims for it. The writer makes
// tagged output conform where it can. What only the document's producer knows it cannot make up, so it claims
// conformance only if the document gives it: a title (8.11.1), a language (8.4.4), and alternate text for every figure
// and formula and at most one caption at the start or the end of every table (planNode). A document without them is
// tagged all the same.
bool universallyAccessible(const PdfWriter& p) {
    return pdfTagged(p) && p.accessible && p.document.title.size != 0 && p.document.language.size != 0;
}

// Appends `text` as the content of an XML element, escaping the characters that markup would read.
void xmlText(PrTextBuffer& out, PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        if (c == '&')
            prTextBufferAppend(&out, "&amp;");
        else if (c == '<')
            prTextBufferAppend(&out, "&lt;");
        else if (c == '>')
            prTextBufferAppend(&out, "&gt;");
        else
            prTextBufferAppendChar(&out, c);
    }
}

// Writes the document's metadata as an XMP packet (ISO 32000-2, 14.3.2), and returns its object. The packet gives the
// title, the format, its claim of PDF/UA-2 if it makes it (ISO 14289-2, 5), and its claim of PDF/A-4 if it is archival
// (ISO 19005-4, 6.7.3), which is of no level, as the writer embeds no files. It is written as it is, not compressed, so
// that a reader that scans the file for XMP finds it.
PrPdfReference writeMetadata(PdfWriter& p) {
    PrTextBuffer xmp{};
    prTextBufferAppend(&xmp, "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
        "xmlns:pdf=\"http://ns.adobe.com/pdf/1.3/\" xmlns:pdfuaid=\"http://www.aiim.org/pdfua/ns/id/\" "
        "xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\">\n"
        "<dc:format>application/pdf</dc:format>\n");
    if (p.document.title.size != 0) {
        prTextBufferAppend(&xmp, "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">");
        xmlText(xmp, p.document.title);
        prTextBufferAppend(&xmp, "</rdf:li></rdf:Alt></dc:title>\n");
    }
    if (p.document.language.size != 0) {
        prTextBufferAppend(&xmp, "<dc:language><rdf:Bag><rdf:li>");
        xmlText(xmp, p.document.language);
        prTextBufferAppend(&xmp, "</rdf:li></rdf:Bag></dc:language>\n");
    }
    prTextBufferAppend(&xmp, "<pdf:Producer>Prax</pdf:Producer>\n");
    if (universallyAccessible(p))
        prTextBufferAppend(&xmp, "<pdfuaid:part>2</pdfuaid:part>\n<pdfuaid:rev>2024</pdfuaid:rev>\n");
    if (p.options.archival)
        prTextBufferAppend(&xmp, "<pdfaid:part>4</pdfaid:part>\n<pdfaid:rev>2020</pdfaid:rev>\n");
    prTextBufferAppend(&xmp, "</rdf:Description>\n</rdf:RDF>\n</x:xmpmeta>\n<?xpacket end=\"w\"?>");
    PrPdfReference object = prPdfWriterReserve(p.file);
    const PrPdfEntry entries[2] = {{"Type", prPdfValueFromName("Metadata")}, {"Subtype", prPdfValueFromName("XML")}};
    // A stream value's data is written as it is, already encoded by the filters that its dictionary names: none.
    PrPdfStream stream{
        .dictionary = prPdfValueFromEntries(entries, 2),
        .data = prStringBytes(prTextBufferView(&xmp)),
        .offset = kPrPdfOffsetNone,
    };
    PrPdfValue value = prPdfValueFromStream(&stream);
    prPdfWriterWriteObject(p.file, object, &value);
    prTextBufferReset(&xmp);
    return object;
}

// Adds resources to the dictionary that the builder has open: the object that `objectAt` gives for each index below
// `count`, named as resourceName names it, unless it is kPdfNoObject.
template <typename Fn>
void addResources(PrPdfBuilder* values, char prefix, uint32_t count, Fn objectAt) {
    for (uint32_t i = 0; i < count; ++i) {
        PrPdfReference object = objectAt(i);
        if (object.number == kPrPdfObjectNone)
            continue;
        char buffer[kPdfResourceNameMaxBytes];
        prPdfBuilderAddEntry(values, pdfResourceName(buffer, prefix, i), prPdfValueFromReference(object));
    }
}

// Closes the dictionary of resources that the builder has open, and adds it to the one around it as `key` unless it is
// empty.
void endResources(PrPdfBuilder* values, PrStringView key) {
    PrPdfValue resources = prPdfBuilderEnd(values);
    if (resources.count != 0)
        prPdfBuilderAddEntry(values, key, resources);
}

// Writes the resources that every page and form shares. A font without a subset shows no glyphs, and is no resource.
void writeResources(PdfWriter& p) {
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderBeginDictionary(values);
    addResources(values, 'F', p.fonts.count, [&](uint32_t i) { return p.fonts.data[i].object; });
    endResources(values, "Font");
    prPdfBuilderBeginDictionary(values);
    addResources(values, 'I', p.images.count, [&](uint32_t i) { return p.images.data[i].object; });
    addResources(values, 'X', p.forms.count, [&](uint32_t i) { return p.forms.data[i]; });
    endResources(values, "XObject");
    prPdfBuilderBeginDictionary(values);
    addResources(values, 'G', p.states.count, [&](uint32_t i) { return p.states.data[i].object; });
    endResources(values, "ExtGState");
    prPdfBuilderBeginDictionary(values);
    addResources(values, 'P', p.patterns.count, [&](uint32_t i) { return p.patterns.data[i].object; });
    endResources(values, "Pattern");
    pdfWriteDictionary(p, p.resources);
}

// Writes the pages, each with its annotations, and the page tree.
void writePages(PdfWriter& p) {
    PrPdfBuilder* values = p.values;
    for (uint32_t i = 0; i < p.pages.count; ++i) {
        const PdfWrittenPage& page = p.pages.data[i];
        const double mediaBox[4] = {
            0, 0, double(page.extent.x) * kPdfPointsPerPx, double(page.extent.y) * kPdfPointsPerPx,
        };
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Page"));
        prPdfBuilderAddEntry(values, "Parent", prPdfValueFromReference(p.pageTree));
        prPdfBuilderAddEntry(values, "MediaBox", pdfNumbers(values, mediaBox));
        addBox(p, "BleedBox", page, page.bleed);
        addBox(p, "TrimBox", page, page.trim);
        prPdfBuilderAddEntry(values, "Resources", prPdfValueFromReference(p.resources));
        prPdfBuilderAddEntry(values, "Contents", prPdfValueFromReference(page.content));
        if (pdfTagged(p)) {
            prPdfBuilderAddEntry(values, "StructParents", prPdfValueFromInteger(page.structParents));
            prPdfBuilderAddEntry(values, "Tabs", prPdfValueFromName("S"));
        }
        if (page.annotations.count != 0) {
            prPdfBuilderBeginArray(values);
            for (uint32_t k = 0; k < page.annotations.count; ++k)
                prPdfBuilderAdd(values, prPdfValueFromReference(page.annotations.data[k]));
            prPdfBuilderAddEntry(values, "Annots", prPdfBuilderEnd(values));
        }
        pdfWriteDictionary(p, page.object);
    }
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Pages"));
    prPdfBuilderBeginArray(values);
    for (uint32_t i = 0; i < p.pages.count; ++i)
        prPdfBuilderAdd(values, prPdfValueFromReference(p.pages.data[i].object));
    prPdfBuilderAddEntry(values, "Kids", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "Count", prPdfValueFromInteger(p.pages.count));
    pdfWriteDictionary(p, p.pageTree);
}

void resetDocument(PdfWriter& p) {
    pdfResetFonts(p);
    for (PdfWrittenPage& page : p.pages)
        page.annotations.reset();
    p.images.clear();
    p.imageIndex.clear();
    p.states.clear();
    p.stateIndex.clear();
    p.shadings.clear();
    p.shadingBytes.clear();
    p.shadingIndex.clear();
    p.patterns.clear();
    p.patternIndex.clear();
    p.forms.clear();
    p.invert = kPdfNoObject;
    p.pages.clear();
    p.marks.clear();
    p.openMarks.clear();
    prPdfWriterDestroy(p.file);
    p.file = nullptr;
}

void destroyWriter(PrDrawWriter* writer) {
    PdfWriter* p = static_cast<PdfWriter*>(writer);
    resetDocument(*p);
    prDrawTranslatorDestroy(p->translator);
    for (PdfContentStream& s : p->streams) {
        prTextBufferReset(&s.content);
        s.saved.reset();
    }
    p->streams.reset();
    prPdfBuilderDestroy(p->values);
    p->pages.reset();
    p->fonts.reset();
    p->fontIndex.reset();
    p->images.reset();
    p->imageIndex.reset();
    p->states.reset();
    p->stateIndex.reset();
    p->shadings.reset();
    p->shadingBytes.reset();
    p->shadingIndex.reset();
    p->patterns.reset();
    p->patternIndex.reset();
    p->forms.reset();
    p->keys.reset();
    p->keyNodes.reset();
    p->keyIndex.reset();
    p->marks.reset();
    p->openMarks.reset();
    p->glyphStarts.reset();
    p->glyphSizes.reset();
    p->clusterSizes.reset();
    p->clusterOrder.reset();
    p->gaps.reset();
    p->shown.reset();
    p->rgba.reset();
    p->rgb.reset();
    p->alpha.reset();
    p->stops.reset();
    prPathDestroy(p->path);
    prMemoryFree(p);
}

void begin(PrDrawWriter* writer, const PrDrawWriterDocumentDesc* desc) {
    PdfWriter& p = *static_cast<PdfWriter*>(writer);
    resetDocument(p);
    p.document = *desc;
    p.semantics = desc->semantics;
    p.nextStructParents = 0;
    p.accessible = false;
    // A writer with a codec compresses the objects that are not streams in object streams, which a cross-reference
    // stream finds (ISO 32000-2, 7.5.7 and 7.5.8).
    PrPdfWriterOptions options = prPdfWriterOptionsDefault();
    options.compress = p.options.compress;
    options.tasks = p.options.tasks;
    if (options.compress != nullptr) {
        options.xref = PrPdfXrefForm_Stream;
        options.objectStreamCapacity = kObjectStreamCapacity;
    }
    p.file = prPdfWriterCreate([](void* PR_NULLABLE context, PrByteView bytes) {
        PdfWriter& w = *static_cast<PdfWriter*>(context);
        w.document.write(w.document.context, 0, bytes);
    }, &p, &options);
    // The catalog, the page tree and the resources are numbered first.
    p.catalog = prPdfWriterReserve(p.file);
    p.pageTree = prPdfWriterReserve(p.file);
    p.resources = prPdfWriterReserve(p.file);
    pdfIndexKeys(p);
}

void addPage(PrDrawWriter* writer, const PrDrawWriterPage* drawn) {
    PdfWriter& p = *static_cast<PdfWriter*>(writer);
    PdfWrittenPage& page = p.pages.emplace();
    page = PdfWrittenPage{};
    page.object = prPdfWriterReserve(p.file);
    page.content = prPdfWriterReserve(p.file);
    PrVec2 extent = drawn->extent;
    page.extent = extent;
    page.bleed = drawn->bleed;
    page.trim = drawn->trim;
    page.structParents = pdfTagged(p) ? p.nextStructParents++ : 0;
    pdfBeginPage(p, page);
    prDrawTranslatorDraw(p.translator, &drawn->play, prDAffine2Identity(), PrRect{0, 0, extent.x, extent.y});
    pdfEndPage(p, page);
}

// Writes the output intent of an archival document (ISO 19005-4, 6.2.3), and returns it: sRGB, the space of the
// writer's device colors, as a profile that gives their meaning to a reader of the document.
PrPdfReference writeOutputIntent(PdfWriter& p) {
    uint8_t profile[1024];
    size_t size = prColorProfileWrite(PrColorSpace_Srgb, profile, sizeof(profile));
    PR_ASSERT(size != 0 && size <= sizeof(profile));
    PrPdfReference stream = prPdfWriterReserve(p.file);
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "N", prPdfValueFromInteger(3));
    pdfWriteStream(p, stream, PrByteView{profile, size});
    PrPdfReference intent = prPdfWriterReserve(p.file);
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("OutputIntent"));
    prPdfBuilderAddEntry(values, "S", prPdfValueFromName("GTS_PDFA1"));
    prPdfBuilderAddEntry(values, "OutputConditionIdentifier", prPdfBuilderEncodeText(values, "sRGB"));
    prPdfBuilderAddEntry(values, "Info", prPdfBuilderEncodeText(values, "sRGB"));
    prPdfBuilderAddEntry(values, "DestOutputProfile", prPdfValueFromReference(stream));
    pdfWriteDictionary(p, intent);
    return intent;
}

void end(PrDrawWriter* writer) {
    PdfWriter& p = *static_cast<PdfWriter*>(writer);
    pdfWriteFonts(p);
    PrPdfReference structTree = kPdfNoObject;
    PrPdfReference outline = kPdfNoObject;
    if (pdfTagged(p))
        structTree = pdfWriteStructure(p, &outline);
    writePages(p);
    writeResources(p);
    // The catalog. The title is in the metadata, since PDF 2.0 deprecates the document information dictionary's /Title
    // (ISO 32000-2, 14.3.3, Table 349).
    PrPdfReference metadata = writeMetadata(p);
    PrPdfReference outputIntent = p.options.archival ? writeOutputIntent(p) : kPdfNoObject;
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Catalog"));
    prPdfBuilderAddEntry(values, "Pages", prPdfValueFromReference(p.pageTree));
    prPdfBuilderAddEntry(values, "Metadata", prPdfValueFromReference(metadata));
    if (outputIntent.number != kPrPdfObjectNone) {
        prPdfBuilderBeginArray(values);
        prPdfBuilderAdd(values, prPdfValueFromReference(outputIntent));
        prPdfBuilderAddEntry(values, "OutputIntents", prPdfBuilderEnd(values));
    }
    if (p.document.language.size != 0)
        prPdfBuilderAddEntry(values, "Lang", prPdfBuilderEncodeText(values, p.document.language));
    if (p.document.title.size != 0) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "DisplayDocTitle", prPdfValueFromBoolean(true));
        prPdfBuilderAddEntry(values, "ViewerPreferences", prPdfBuilderEnd(values));
    }
    if (pdfTagged(p)) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Marked", prPdfValueFromBoolean(true));
        prPdfBuilderAddEntry(values, "MarkInfo", prPdfBuilderEnd(values));
        prPdfBuilderAddEntry(values, "StructTreeRoot", prPdfValueFromReference(structTree));
    }
    if (outline.number != kPrPdfObjectNone) {
        prPdfBuilderAddEntry(values, "Outlines", prPdfValueFromReference(outline));
        prPdfBuilderAddEntry(values, "PageMode", prPdfValueFromName("UseOutlines"));
    }
    pdfWriteDictionary(p, p.catalog);
    // The file's identifier, which a document of PDF 2.0 has (ISO 32000-2, 14.4), is the one that the file's writer
    // makes from what precedes it.
    const PrPdfEntry trailer[1] = {{"Root", prPdfValueFromReference(p.catalog)}};
    PrPdfValue trailerValue = prPdfValueFromEntries(trailer, 1);
    prPdfWriterFinish(p.file, &trailerValue);
    prPdfWriterDestroy(p.file);
    p.file = nullptr;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrDrawWriter* prDrawWriterPdfCreate(const PrDrawWriterOptions* PR_NULLABLE options) {
    PdfWriter* p = allocZeroed<PdfWriter>();
    p->destroyFn = destroyWriter;
    p->beginFn = begin;
    p->addPageFn = addPage;
    p->endFn = end;
    p->options = options != nullptr ? *options : prDrawWriterOptionsDefault();
    p->values = prPdfBuilderCreate();
    p->path = prPathCreate();
    PrDrawTranslateFormat format{
        .context = p,
        .caps = PrDrawTranslateCaps{
            .blendModes = ((1u << PrDrawBlendMode_Count) - 1) & ~(1u << PrDrawBlendMode_HardMix),
            .composites = 1u << PrDrawComposite_SourceOver,
            .flags = PrDrawTranslateFlag_Knockout | PrDrawTranslateFlag_BrushedStrokes | PrDrawTranslateFlag_Masks,
            .brush = pdfBrush,
        },
        .fill = pdfFill,
        .stroke = pdfStroke,
        .glyphs = pdfGlyphs,
        .image = pdfImage,
        .push = pdfPush,
        .pop = pdfPop,
    };
    p->translator = prDrawTranslatorCreate(&format, p->options.rasterizer, p->options.rasterScale);
    return p;
}
