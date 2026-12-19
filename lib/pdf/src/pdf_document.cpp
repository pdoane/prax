// The document: the catalog, the walk of the page tree, the pages' boxes and space, and resource lookup.

#include "pr/pdf_document.h"
#include "pdf/src/pdf_document.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/hash_index.h"
#include "pr/search.h"
#include "pr/sort.h"
#include "pr/string_ops.h"

#include "pdf/src/pdf_annotation.h"
#include "pdf/src/pdf_font.h"
#include "pdf/src/pdf_model_data.h"

namespace pr_impl {

namespace {

// The keys of a resource dictionary, by category.
constexpr PrStringView kResourceNames[] = {
    "ExtGState", "ColorSpace", "Pattern", "Shading", "XObject", "Font", "Properties",
};
static_assert(countOf(kResourceNames) == PrPdfResource_Count);

// The page boxes' keys, by box.
constexpr PrStringView kBoxNames[] = {"MediaBox", "CropBox", "BleedBox", "TrimBox", "ArtBox"};
static_assert(countOf(kBoxNames) == PrPdfBox_Count);

// The media box of a page that has none: US Letter, which is the default page of most readers.
constexpr PrRect kLetter = {0, 0, 612, 792};

// Returns true if `value`, resolved, is admitted by a choice of the model's `key`, or if the model has no such key.
bool admits(const PdfModelKey* PR_NULLABLE key, const PrPdfValue& value) {
    return key == nullptr || (key->flags & PdfModelKeyFlag_Wildcard) || pdfModelKeyAdmits(*key, value.kind);
}

// Returns true if `node` is a page tree node rather than a page: its type says so, or it has no type and has kids.
bool isNode(PrPdfFile* file, const PrPdfValue& node) {
    PrPdfValue type = pdfDocumentGet(file, node, "Type");
    if (prPdfValueIsName(&type, "Pages"))
        return true;
    if (prPdfValueIsName(&type, "Page"))
        return false;
    return pdfDocumentGet(file, node, "Kids").kind == PrPdfKind_Array;
}

// The walk of the page tree: the nodes that it is inside, which it must not enter again, and the inheritable values
// that they give, innermost last.
struct Walk {
    PdfDocument& document;
    PrPdfDiagnostics* PR_NULLABLE diagnostics;
    KeyIndex visitedIndex;
    RawArray<uint32_t> visited;         // the object numbers of the nodes and pages walked
    RawArray<PrPdfEntry> inherited;
    RawArray<PrStringView> inheritable; // the page object's keys that the model marks inheritable
};

void diagnose(Walk& walk, PrPdfReference object, PrStringView detail) {
    pdfDocumentDiagnose(walk.diagnostics, PrPdfDiagnosticKind_PageTreeDamaged, object, detail);
}

// Returns true if the object numbered `number` was walked before, and marks it walked.
bool visit(Walk& walk, uint32_t number) {
    uint32_t at = walk.visitedIndex.find(number, [&](uint32_t i) { return walk.visited.data[i]; });
    if (at != kHashMissing)
        return true;
    walk.visited.push(number);
    walk.visitedIndex.insert(number, walk.visited.count - 1);
    return false;
}

// Walks the node or page `item`, a kid of a node or the tree's root, and returns the number of pages below it.
uint32_t walkItem(Walk& walk, const PrPdfValue& item, uint32_t depth) {
    PrPdfFile* file = walk.document.file;
    PrPdfReference object{};
    if (item.kind == PrPdfKind_Reference) {
        object = item.reference;
        if (visit(walk, object.number)) {
            diagnose(walk, object, "the page tree reaches this object again; it is walked once");
            return 0;
        }
    }
    PrPdfValue node = prPdfFileResolve(file, &item);
    if (node.kind != PrPdfKind_Dictionary) {
        diagnose(walk, object, "a kid of the page tree that is not a dictionary is skipped");
        return 0;
    }
    if (!isNode(file, node)) {
        PdfDocumentPage page{.object = object, .dictionary = node};
        page.firstInherited = walk.document.inherited.count;
        // The values of the nearest node that gives each key, which the page's own value overrides when it is read.
        for (PrStringView key : walk.inheritable) {
            for (uint32_t i = walk.inherited.count; i-- > 0;) {
                if (walk.inherited.data[i].key == key) {
                    walk.document.inherited.push(walk.inherited.data[i]);
                    break;
                }
            }
        }
        page.inheritedCount = walk.document.inherited.count - page.firstInherited;
        walk.document.pages.push(page);
        return 1;
    }
    if (depth >= kPdfDocumentMaxDepth) {
        diagnose(walk, object, "the page tree nests too deeply; the node's kids are skipped");
        return 0;
    }
    uint32_t mark = walk.inherited.count;
    for (PrStringView key : walk.inheritable) {
        const PrPdfValue* value = prPdfDictionaryFind(&node, key);
        if (value != nullptr)
            walk.inherited.push(PrPdfEntry{key, *value});
    }
    PrPdfValue kids = pdfDocumentGet(file, node, "Kids");
    uint32_t pages = 0;
    if (kids.kind != PrPdfKind_Array)
        diagnose(walk, object, "a page tree node without /Kids holds no pages");
    for (uint32_t i = 0; i < kids.count && kids.kind == PrPdfKind_Array; ++i)
        pages += walkItem(walk, kids.items[i], depth + 1);
    walk.inherited.count = mark;
    PrPdfValue count = pdfDocumentGet(file, node, "Count");
    if (count.kind != PrPdfKind_Integer || count.integer != int64_t(pages))
        diagnose(walk, object, "a page tree node's /Count differs from the pages below it, which are counted");
    return pages;
}

// The keys that a page inherits from the nodes above it (ISO 32000-2, Table 31), which a page written on its own holds
// itself.
constexpr PrStringView kInheritedKeys[] = {"Resources", "MediaBox", "CropBox", "Rotate"};

// What an object of the file is written as, besides its number in the written file: not yet reached, or dropped, as a
// page that is not written is.
constexpr uint32_t kUnreached = 0;
constexpr uint32_t kDropped = 0xffffffffu;

// The write of a document's pages: the number that each object of the file is written as, or kUnreached or kDropped,
// and the objects of the file that have been reached and are not yet written.
struct PagesWrite {
    PrPdfWriter* writer;
    PrPdfBuilder* builder;
    RawArray<uint32_t> numbers;         // by object number of the file
    RawArray<PrPdfReference> pending;
};

// Returns `value` with each reference that it holds renumbered, which reaches the objects that they name.
PrPdfValue renumbered(PagesWrite& w, const PrPdfValue& value) {
    switch (value.kind) {
        case PrPdfKind_Reference: {
            uint32_t number = value.reference.number;
            if (number >= w.numbers.count || w.numbers.data[number] == kDropped)
                return prPdfValueNull();
            if (w.numbers.data[number] == kUnreached) {
                w.numbers.data[number] = prPdfWriterReserve(w.writer).number;
                w.pending.push(value.reference);
            }
            return prPdfValueFromReference(PrPdfReference{w.numbers.data[number], 0});
        }
        case PrPdfKind_Array:
            prPdfBuilderBeginArray(w.builder);
            for (uint32_t i = 0; i < value.count; ++i)
                prPdfBuilderAdd(w.builder, renumbered(w, value.items[i]));
            return prPdfBuilderEnd(w.builder);
        case PrPdfKind_Dictionary:
            prPdfBuilderBeginDictionary(w.builder);
            for (uint32_t i = 0; i < value.count; ++i)
                prPdfBuilderAddEntry(w.builder, value.entries[i].key, renumbered(w, value.entries[i].value));
            return prPdfBuilderEnd(w.builder);
        default:
            // A name or a string points into the file, which outlives the write.
            return value;
    }
}

// Adds to the open dictionary the /Filter and /DecodeParms of `dictionary`, a stream's of an encrypted file, without
// its crypt filters, which the file applied as it decrypted the stream.
void addFiltersWithoutCrypt(PagesWrite& w, PrPdfFile* file, const PrPdfValue& dictionary) {
    auto entry = [&](PrStringView key) {
        const PrPdfValue* found = prPdfDictionaryFind(&dictionary, key);
        return found != nullptr ? prPdfFileResolve(file, found) : prPdfValueNull();
    };
    PrPdfValue filters = entry("Filter");
    PrPdfValue parameters = entry("DecodeParms");
    bool single = filters.kind != PrPdfKind_Array;
    uint32_t count = single ? (filters.kind == PrPdfKind_Name ? 1 : 0) : filters.count;
    auto filterAt = [&](uint32_t i) { return single ? filters : prPdfFileResolve(file, &filters.items[i]); };
    auto parametersAt = [&](uint32_t i) {
        if (parameters.kind == PrPdfKind_Array)
            return i < parameters.count ? parameters.items[i] : prPdfValueNull();
        return i == 0 ? parameters : prPdfValueNull();
    };
    uint32_t kept = 0;
    bool anyParameters = false;
    for (uint32_t i = 0; i < count; ++i) {
        PrPdfValue filter = filterAt(i);
        if (prPdfValueIsName(&filter, "Crypt"))
            continue;
        ++kept;
        PrPdfValue each = parametersAt(i);
        anyParameters = anyParameters || prPdfFileResolve(file, &each).kind != PrPdfKind_Null;
    }
    if (kept == 0)
        return;
    prPdfBuilderBeginArray(w.builder);
    for (uint32_t i = 0; i < count; ++i) {
        PrPdfValue filter = filterAt(i);
        if (!prPdfValueIsName(&filter, "Crypt"))
            prPdfBuilderAdd(w.builder, renumbered(w, filter));
    }
    prPdfBuilderAddEntry(w.builder, "Filter", prPdfBuilderEnd(w.builder));
    if (!anyParameters)
        return;
    prPdfBuilderBeginArray(w.builder);
    for (uint32_t i = 0; i < count; ++i) {
        PrPdfValue filter = filterAt(i);
        if (!prPdfValueIsName(&filter, "Crypt"))
            prPdfBuilderAdd(w.builder, renumbered(w, parametersAt(i)));
    }
    prPdfBuilderAddEntry(w.builder, "DecodeParms", prPdfBuilderEnd(w.builder));
}

// Returns true if a written page leaves out its own entry of `key`: its parent, which is the written tree, and what it
// may inherit, which it holds as it resolves.
bool replacedOnPage(PrStringView key) {
    if (key == "Parent")
        return true;
    for (PrStringView inherited : kInheritedKeys) {
        if (key == inherited)
            return true;
    }
    return false;
}

} // namespace

bool pdfDocumentFindImage(const PdfDocument& document, uint64_t key, PdfDocumentImage* out) {
    prMutexLock(&document.imageLock);
    RawArray<PdfDocumentImage>& images = document.images;
    bool found = false;
    for (uint32_t i = images.count; i-- > 0 && !found;) {
        if (images.data[i].key != key)
            continue;
        *out = images.data[i];
        prTextureSourceRetain(out->source);
        images.erase(i);
        images.push(*out);
        found = true;
    }
    prMutexUnlock(&document.imageLock);
    return found;
}

void pdfDocumentKeepImage(const PdfDocument& document, const PdfDocumentImage& image) {
    auto bytesOf = [](const PdfDocumentImage& kept) { return uint64_t(kept.width) * kept.height * 4; };
    prTextureSourceRetain(image.source);
    prMutexLock(&document.imageLock);
    RawArray<PdfDocumentImage>& images = document.images;
    for (uint32_t i = 0; i < images.count; ++i) {
        if (images.data[i].key == image.key) {
            document.imageBytes -= bytesOf(images.data[i]);
            prTextureSourceRelease(images.data[i].source);
            images.erase(i);
            break;
        }
    }
    images.push(image);
    document.imageBytes += bytesOf(image);
    uint32_t forgotten = 0;
    while (document.imageBytes > kPdfDocumentImageBytes && forgotten + 1 < images.count) {
        document.imageBytes -= bytesOf(images.data[forgotten]);
        prTextureSourceRelease(images.data[forgotten].source);
        ++forgotten;
    }
    images.erase(0, forgotten);
    prMutexUnlock(&document.imageLock);
}

const PdfFont* PR_NULLABLE pdfDocumentFont(const PdfDocument& document, const PrPdfValue& font, uint32_t object,
        PrPdfDiagnostics* PR_NULLABLE diagnostics) {
    if (font.kind != PrPdfKind_Dictionary)
        return nullptr;
    uintptr_t key = object != kPrPdfObjectNone ? uintptr_t(object) : reinterpret_cast<uintptr_t>(font.entries);
    // The font is read under the lock, so that each is read once.
    prMutexLock(&document.fontLock);
    const PdfFont* found = nullptr;
    uint32_t at = document.fontIndex.find(key, [&](uint32_t i) { return uint64_t(document.fontCache.data[i].key); });
    if (at != kHashMissing) {
        found = document.fontCache.data[at].font;
    } else {
        PdfFont* created = pdfFontCreate(document.file, font, object, document.fonts, diagnostics);
        document.fontCache.push(PdfDocumentFont{.key = key, .font = created});
        document.fontIndex.insert(key, document.fontCache.count - 1);
        found = created;
    }
    prMutexUnlock(&document.fontLock);
    return found;
}

PrPdfValue pdfDocumentGet(PrPdfFile* file, const PrPdfValue& object, PrStringView key) {
    const PrPdfValue* value = prPdfDictionaryFind(&object, key);
    return value != nullptr ? prPdfFileResolve(file, value) : prPdfValueNull();
}

PrPdfValue pdfDocumentItem(PrPdfFile* file, const PrPdfValue& array, uint32_t index) {
    if (array.kind != PrPdfKind_Array || index >= array.count)
        return prPdfValueNull();
    return prPdfFileResolve(file, &array.items[index]);
}

PrPdfValue pdfDocumentFind(PrPdfFile* file, const PrPdfValue& object, PdfType type, PrStringView key) {
    const PdfModelKey* model = pdfModelFindKey(type, key);
    PrPdfValue holder = object;
    for (uint32_t depth = 0; depth < kPdfDocumentMaxDepth; ++depth) {
        PrPdfValue value = pdfDocumentGet(file, holder, key);
        if (value.kind != PrPdfKind_Null)
            return admits(model, value) ? value : prPdfValueNull();
        if (model == nullptr || !(model->flags & PdfModelKeyFlag_Inheritable))
            break;
        holder = pdfDocumentGet(file, holder, "Parent");
        if (holder.kind != PrPdfKind_Dictionary)
            break;
    }
    return prPdfValueNull();
}

uint32_t pdfDocumentPageOf(const PdfDocument& document, uint32_t object) {
    const RawArray<uint32_t>& byObject = document.pagesByObject;
    uint32_t at = partitionPoint(0, byObject.count,
        [&](uint32_t i) { return document.pages.data[byObject.data[i]].object.number < object; });
    if (object == kPrPdfObjectNone || at == byObject.count)
        return kPrPdfPageNone;
    uint32_t index = byObject.data[at];
    return document.pages.data[index].object.number == object ? index : kPrPdfPageNone;
}

PrPdfValue pdfDocumentNameTreeFind(PrPdfFile* file, const PrPdfValue& tree, PrByteView key) {
    // Keys sort by their bytes, as strcmp does, with a shorter key's prefix first.
    auto compareKeys = [](PrByteView x, PrByteView y) {
        size_t shared = x.size < y.size ? x.size : y.size;
        for (size_t i = 0; i < shared; ++i) {
            if (x.data[i] != y.data[i])
                return x.data[i] < y.data[i] ? -1 : 1;
        }
        return x.size < y.size ? -1 : x.size > y.size ? 1 : 0;
    };
    PrPdfValue node = prPdfFileResolve(file, &tree);
    for (uint32_t depth = 0; depth < kPdfDocumentMaxDepth && node.kind == PrPdfKind_Dictionary; ++depth) {
        PrPdfValue names = pdfDocumentGet(file, node, "Names");
        if (names.kind == PrPdfKind_Array) {
            // A leaf's keys are in order, but a reader does not rely on it.
            for (uint32_t i = 0; i + 1 < names.count; i += 2) {
                PrPdfValue name = prPdfFileResolve(file, &names.items[i]);
                if (name.kind == PrPdfKind_String && compareKeys(prPdfValueString(&name), key) == 0)
                    return prPdfFileResolve(file, &names.items[i + 1]);
            }
            return prPdfValueNull();
        }
        // An intermediate node's kid whose limits hold the key holds it, if any does.
        PrPdfValue kids = pdfDocumentGet(file, node, "Kids");
        PrPdfValue next = prPdfValueNull();
        for (uint32_t i = 0; i < kids.count && kids.kind == PrPdfKind_Array; ++i) {
            PrPdfValue kid = pdfDocumentItem(file, kids, i);
            PrPdfValue limits = pdfDocumentGet(file, kid, "Limits");
            PrPdfValue low = pdfDocumentItem(file, limits, 0);
            PrPdfValue high = pdfDocumentItem(file, limits, 1);
            if (low.kind == PrPdfKind_String && high.kind == PrPdfKind_String &&
                    (compareKeys(key, prPdfValueString(&low)) < 0 || compareKeys(key, prPdfValueString(&high)) > 0))
                continue;
            next = kid;
            break;
        }
        node = next;
    }
    return prPdfValueNull();
}

PrPdfValue pdfDocumentPageFind(const PdfDocument& document, uint32_t index, PrStringView key) {
    const PdfDocumentPage& page = document.pages.data[index];
    const PdfModelKey* model = pdfModelFindKey(PdfType_PageObject, key);
    PrPdfValue value = pdfDocumentGet(document.file, page.dictionary, key);
    for (uint32_t i = 0; value.kind == PrPdfKind_Null && i < page.inheritedCount; ++i) {
        const PrPdfEntry& entry = document.inherited.data[page.firstInherited + i];
        if (entry.key == key)
            value = prPdfFileResolve(document.file, &entry.value);
    }
    return admits(model, value) ? value : prPdfValueNull();
}

bool pdfDocumentNumber(PrPdfFile* file, const PrPdfValue& value, double* out) {
    PrPdfValue resolved = prPdfFileResolve(file, &value);
    if (!prPdfValueIsNumber(&resolved))
        return false;
    *out = prPdfValueNumber(&resolved);
    return true;
}

bool pdfDocumentRect(PrPdfFile* file, const PrPdfValue& value, PrRect* out) {
    float numbers[4];
    if (pdfDocumentNumbers(file, value, numbers, 4) != 4 || prPdfFileResolve(file, &value).count != 4)
        return false;
    float x0 = numbers[0] < numbers[2] ? numbers[0] : numbers[2];
    float x1 = numbers[0] < numbers[2] ? numbers[2] : numbers[0];
    float y0 = numbers[1] < numbers[3] ? numbers[1] : numbers[3];
    float y1 = numbers[1] < numbers[3] ? numbers[3] : numbers[1];
    *out = PrRect{x0, y0, x1, y1};
    return true;
}

bool pdfDocumentMatrix(PrPdfFile* file, const PrPdfValue& value, PrAffine2* out) {
    float numbers[6];
    if (pdfDocumentNumbers(file, value, numbers, 6) != 6)
        return false;
    *out = PrAffine2{numbers[0], numbers[1], numbers[2], numbers[3], numbers[4], numbers[5]};
    return true;
}

uint32_t pdfDocumentNumbers(PrPdfFile* file, const PrPdfValue& value, float* out, uint32_t capacity) {
    PrPdfValue array = prPdfFileResolve(file, &value);
    if (array.kind != PrPdfKind_Array)
        return 0;
    uint32_t count = array.count < capacity ? array.count : capacity;
    for (uint32_t i = 0; i < count; ++i) {
        double number = 0;
        if (!pdfDocumentNumber(file, array.items[i], &number))
            return 0;
        out[i] = float(number);
    }
    return count;
}

void pdfDocumentDiagnose(PrPdfDiagnostics* PR_NULLABLE diagnostics, PrPdfDiagnosticKind kind, PrPdfReference object,
        PrStringView detail) {
    if (diagnostics == nullptr)
        return;
    PrPdfDiagnostic diagnostic{.kind = kind, .object = object, .offset = kPrPdfOffsetNone, .detail = detail};
    prPdfDiagnosticsAdd(diagnostics, &diagnostic);
}

} // namespace pr_impl

using namespace pr_impl;

PrPdfDocumentOptions prPdfDocumentOptionsDefault(void) {
    return PrPdfDocumentOptions{};
}

PrStatus prPdfDocumentCreate(PrPdfFile* file, const PrPdfDocumentOptions* PR_NULLABLE options,
        PrPdfDocument* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrPdfDocumentOptions resolved = options != nullptr ? *options : prPdfDocumentOptionsDefault();
    PrPdfDocument* document = allocZeroed<PrPdfDocument>();
    document->file = file;
    document->fonts = resolved.fonts;
    prMutexInit(&document->fontLock);
    prMutexInit(&document->imageLock);
    prMutexInit(&document->annotationLock);
    prMutexInit(&document->outlineLock);
    // A walk that found the file's data wrong, which rebuilt it in a new revision (pr/pdf_file.h), walks again, so that
    // the pages are those of the revision that no longer changes.
    for (;;) {
        uint64_t revision = prPdfFileRevision(file);
        document->pages.clear();
        document->inherited.clear();
        document->catalog = pdfDocumentGet(file, prPdfFileTrailer(file), "Root");
        if (document->catalog.kind != PrPdfKind_Dictionary) {
            if (prPdfFileRevision(file) != revision)
                continue;
            prPdfDocumentDestroy(document);
            return PrStatus_InvalidData;
        }
        Walk walk{.document = *document, .diagnostics = resolved.diagnostics};
        const PdfModelType& page = kPdfModelTypes[PdfType_PageObject];
        for (uint32_t i = 0; i < page.keyCount; ++i) {
            const PdfModelKey& key = kPdfModelKeys[page.firstKey + i];
            if (key.flags & PdfModelKeyFlag_Inheritable)
                walk.inheritable.push(pdfModelString(key.name));
        }
        const PrPdfValue* root = prPdfDictionaryFind(&document->catalog, "Pages");
        if (root == nullptr)
            diagnose(walk, PrPdfReference{}, "the catalog has no page tree; the document has no pages");
        else
            walkItem(walk, *root, 0);
        walk.visitedIndex.reset();
        walk.visited.reset();
        walk.inherited.reset();
        walk.inheritable.reset();
        if (prPdfFileRevision(file) == revision)
            break;
    }
    // The pages by their objects, which a link's destination and the structure tree name them by.
    for (uint32_t i = 0; i < document->pages.count; ++i) {
        if (document->pages.data[i].object.number != kPrPdfObjectNone)
            document->pagesByObject.push(i);
    }
    stableSortItems(document->pagesByObject.span(), [&](uint32_t a, uint32_t b) {
        return document->pages.data[a].object.number < document->pages.data[b].object.number;
    });
    *out = document;
    return PrStatus_Ok;
}

void prPdfDocumentDestroy(PrPdfDocument* PR_NULLABLE document) {
    if (document == nullptr)
        return;
    document->pages.reset();
    document->pagesByObject.reset();
    document->inherited.reset();
    for (const PdfDocumentFont& entry : document->fontCache)
        pdfFontDestroy(entry.font);
    document->fontCache.reset();
    document->fontIndex.reset();
    prMutexReset(&document->fontLock);
    for (const PdfDocumentImage& image : document->images)
        prTextureSourceRelease(image.source);
    document->images.reset();
    prMutexReset(&document->imageLock);
    pdfDocumentAnnotationsReset(*document);
    prMutexReset(&document->annotationLock);
    document->outline.reset();
    document->outlineByPage.reset();
    document->outlineArena.reset();
    prMutexReset(&document->outlineLock);
    prMemoryFree(document);
}

PrPdfFile* prPdfDocumentFile(const PrPdfDocument* document) {
    return document->file;
}

PrPdfValue prPdfDocumentCatalog(const PrPdfDocument* document) {
    return document->catalog;
}

uint32_t prPdfDocumentPageCount(const PrPdfDocument* document) {
    return document->pages.count;
}

PrPdfPage prPdfDocumentPage(const PrPdfDocument* document, uint32_t index) {
    PR_ASSERT(index < document->pages.count);
    PrPdfFile* file = document->file;
    const PdfDocumentPage& entry = document->pages.data[index];
    PrPdfPage page{.object = entry.object, .dictionary = entry.dictionary};
    PrRect media = kLetter;
    PrRect box;
    if (pdfDocumentRect(file, pdfDocumentPageFind(*document, index, kBoxNames[PrPdfBox_Media]), &box) &&
            box.right > box.left && box.bottom > box.top)
        media = box;
    page.boxes[PrPdfBox_Media] = media;
    for (uint32_t b = PrPdfBox_Crop; b < PrPdfBox_Count; ++b) {
        PrRect fallback = b == PrPdfBox_Crop ? media : page.boxes[PrPdfBox_Crop];
        // The crop box is inherited, and the other boxes are the page's own.
        PrPdfValue value;
        if (b == PrPdfBox_Crop)
            value = pdfDocumentPageFind(*document, index, kBoxNames[b]);
        else
            value = pdfDocumentFind(file, entry.dictionary, PdfType_PageObject, kBoxNames[b]);
        if (!pdfDocumentRect(file, value, &box))
            box = fallback;
        // A box reaches no further than the media box (ISO 32000-2, 14.11.2.1).
        box = PrRect{
            box.left > media.left ? box.left : media.left, box.top > media.top ? box.top : media.top,
            box.right < media.right ? box.right : media.right, box.bottom < media.bottom ? box.bottom : media.bottom,
        };
        page.boxes[b] = box.right > box.left && box.bottom > box.top ? box : fallback;
    }
    // A rotation shall be a multiple of 90 (Table 31); any other turns by the quarters that it holds.
    PrPdfValue rotate = pdfDocumentPageFind(*document, index, "Rotate");
    int64_t degrees = rotate.kind == PrPdfKind_Integer ? rotate.integer % 360 : 0;
    page.rotation = uint32_t(((degrees + 360) % 360) / 90 * 90);
    double unit = 1;
    PrPdfValue userUnit = pdfDocumentFind(file, entry.dictionary, PdfType_PageObject, "UserUnit");
    page.userUnit = pdfDocumentNumber(file, userUnit, &unit) && unit > 0 ? float(unit) : 1.0f;
    page.resources = pdfDocumentPageFind(*document, index, "Resources");
    page.contents = pdfDocumentFind(file, entry.dictionary, PdfType_PageObject, "Contents");
    return page;
}

void prPdfDocumentWritePages(const PrPdfDocument* document, const uint32_t* indexes, uint32_t count, PrPdfWriter* writer) {
    PrPdfFile* file = document->file;
    PagesWrite w{.writer = writer, .builder = prPdfBuilderCreate(), .numbers = {}, .pending = {}};
    uint32_t objects = prPdfFileObjects(file, nullptr, 0);
    RawArray<PrPdfReference> defined;
    defined.resize(objects);
    objects = prPdfFileObjects(file, defined.data, objects);
    w.numbers.resizeZeroed(objects > 0 ? defined.data[objects - 1].number + 1 : 0);
    defined.reset();

    PrPdfReference catalog = prPdfWriterReserve(writer);
    PrPdfReference tree = prPdfWriterReserve(writer);
    // Every page is dropped, and then the written ones are reached first, as the tree's kids.
    for (const PdfDocumentPage& page : document->pages) {
        if (page.object.number < w.numbers.count)
            w.numbers.data[page.object.number] = kDropped;
    }
    RawArray<PrPdfValue> kids;
    for (uint32_t i = 0; i < count; ++i) {
        PR_ASSERT(indexes[i] < document->pages.count);
        uint32_t number = document->pages.data[indexes[i]].object.number;
        PrPdfReference written = prPdfWriterReserve(writer);
        if (number != kPrPdfObjectNone && number < w.numbers.count)
            w.numbers.data[number] = written.number;
        kids.push(prPdfValueFromReference(written));
    }
    if (w.numbers.count > 0)
        w.numbers.data[kPrPdfObjectNone] = kDropped;

    for (uint32_t i = 0; i < count; ++i) {
        const PdfDocumentPage& page = document->pages.data[indexes[i]];
        prPdfBuilderBeginDictionary(w.builder);
        for (uint32_t e = 0; e < page.dictionary.count; ++e) {
            const PrPdfEntry& entry = page.dictionary.entries[e];
            if (!replacedOnPage(entry.key))
                prPdfBuilderAddEntry(w.builder, entry.key, renumbered(w, entry.value));
        }
        prPdfBuilderAddEntry(w.builder, "Parent", prPdfValueFromReference(tree));
        for (PrStringView key : kInheritedKeys) {
            PrPdfValue value = pdfDocumentPageFind(*document, indexes[i], key);
            if (value.kind != PrPdfKind_Null)
                prPdfBuilderAddEntry(w.builder, key, renumbered(w, value));
        }
        PrPdfValue written = prPdfBuilderEnd(w.builder);
        prPdfWriterWriteObject(writer, kids.data[i].reference, &written);
        prPdfBuilderClear(w.builder);
    }
    // What the pages reach, and what that reaches in turn. A stream keeps its data as the file holds it, which its
    // filters still decode, and the writer gives it its length. The file's values are its plaintext, and the document
    // is written so: without the encryption dictionary, and without the crypt filters that an encrypted file applied.
    bool encrypted = prPdfFileEncryption(file).security != PrPdfSecurity_None;
    while (w.pending.count > 0) {
        PrPdfReference reference = w.pending.data[--w.pending.count];
        PrPdfValue value = prPdfFileObject(file, reference);
        PrPdfReference written{w.numbers.data[reference.number], 0};
        PrPdfValue copy;
        PrPdfStream stream;
        if (value.kind == PrPdfKind_Stream) {
            const PrPdfValue& dictionary = value.stream->dictionary;
            prPdfBuilderBeginDictionary(w.builder);
            for (uint32_t e = 0; e < dictionary.count; ++e) {
                const PrPdfEntry& entry = dictionary.entries[e];
                if (entry.key == "Length" || (encrypted && (entry.key == "Filter" || entry.key == "DecodeParms")))
                    continue;
                prPdfBuilderAddEntry(w.builder, entry.key, renumbered(w, entry.value));
            }
            if (encrypted)
                addFiltersWithoutCrypt(w, file, dictionary);
            stream = PrPdfStream{
                .dictionary = prPdfBuilderEnd(w.builder),
                .data = value.stream->data,
                .offset = kPrPdfOffsetNone,
            };
            copy = prPdfValueFromStream(&stream);
        } else {
            copy = renumbered(w, value);
        }
        prPdfWriterWriteObject(writer, written, &copy);
        prPdfBuilderClear(w.builder);
    }

    PrPdfEntry treeEntries[] = {
        {"Type", prPdfValueFromName("Pages")},
        {"Kids", prPdfValueFromArray(kids.data, kids.count)},
        {"Count", prPdfValueFromInteger(count)},
    };
    PrPdfValue treeValue = prPdfValueFromEntries(treeEntries, uint32_t(countOf(treeEntries)));
    prPdfWriterWriteObject(writer, tree, &treeValue);
    PrPdfEntry catalogEntries[] = {{"Type", prPdfValueFromName("Catalog")}, {"Pages", prPdfValueFromReference(tree)}};
    PrPdfValue catalogValue = prPdfValueFromEntries(catalogEntries, uint32_t(countOf(catalogEntries)));
    prPdfWriterWriteObject(writer, catalog, &catalogValue);
    PrPdfEntry trailerEntries[] = {{"Root", prPdfValueFromReference(catalog)}};
    PrPdfValue trailer = prPdfValueFromEntries(trailerEntries, uint32_t(countOf(trailerEntries)));
    prPdfWriterFinish(writer, &trailer);
    kids.reset();
    w.numbers.reset();
    w.pending.reset();
    prPdfBuilderDestroy(w.builder);
}

PrVec2 prPdfPageExtent(const PrPdfPage* page) {
    PrRect crop = page->boxes[PrPdfBox_Crop];
    PrVec2 extent{(crop.right - crop.left) * page->userUnit, (crop.bottom - crop.top) * page->userUnit};
    return page->rotation % 180 == 0 ? extent : PrVec2{extent.y, extent.x};
}

PrDAffine2 prPdfPageTransform(const PrPdfPage* page) {
    // Default user space has y up from the crop box's bottom left. Flipped and scaled to points, the crop box's top
    // left is the origin, and the page then turns clockwise about it and moves back onto the extent.
    PrRect crop = page->boxes[PrPdfBox_Crop];
    double unit = double(page->userUnit);
    double width = double(crop.right - crop.left) * unit;
    double height = double(crop.bottom - crop.top) * unit;
    PrDAffine2 flip{unit, 0, 0, -unit, -double(crop.left) * unit, double(crop.bottom) * unit};
    PrDAffine2 turn{1, 0, 0, 1, 0, 0};
    switch (page->rotation) {
        case 90:
            turn = PrDAffine2{0, 1, -1, 0, height, 0};
            break;
        case 180:
            turn = PrDAffine2{-1, 0, 0, -1, width, height};
            break;
        case 270:
            turn = PrDAffine2{0, -1, 1, 0, 0, width};
            break;
        default:
            break;
    }
    return prDAffine2Concat(flip, turn);
}

bool prPdfDocumentDestination(const PrPdfDocument* document, const PrPdfValue* value, PrPdfDestination* out) {
    PrPdfFile* file = document->file;
    *out = PrPdfDestination{
        .page = kPrPdfPageNone,
        .fit = PrPdfFit_Fit,
        .left = kPrF32Nan,
        .top = kPrF32Nan,
        .right = kPrF32Nan,
        .bottom = kPrF32Nan,
        .zoom = kPrF32Nan,
        .name = {},
    };
    PrPdfValue resolved = prPdfFileResolve(file, value);
    PrPdfValue target = resolved;
    if (resolved.kind == PrPdfKind_Name) {
        target = pdfDocumentGet(file, pdfDocumentGet(file, document->catalog, "Dests"), prPdfValueName(&resolved));
        out->name = prPdfValueName(&resolved);
    } else if (resolved.kind == PrPdfKind_String) {
        PrPdfValue tree = pdfDocumentGet(file, pdfDocumentGet(file, document->catalog, "Names"), "Dests");
        target = pdfDocumentNameTreeFind(file, tree, prPdfValueString(&resolved));
        PrByteView bytes = prPdfValueString(&resolved);
        out->name = PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size};
    }
    if (target.kind == PrPdfKind_Dictionary)
        target = pdfDocumentGet(file, target, "D");
    if (target.kind != PrPdfKind_Array || target.count == 0)
        return false;
    const PrPdfValue& page = target.items[0];
    if (page.kind == PrPdfKind_Reference)
        out->page = pdfDocumentPageOf(*document, page.reference.number);
    else if (page.kind == PrPdfKind_Integer && page.integer >= 0 && page.integer < int64_t(document->pages.count))
        out->page = uint32_t(page.integer);
    if (out->page == kPrPdfPageNone)
        return false;
    // The kinds of Table 149, by name, and how many coordinates each gives, which name its fields in order. A kind that
    // is not known shows the page whole.
    struct Kind {
        PrStringView name;
        PrPdfFit fit;
        uint32_t count;
        float PrPdfDestination::* fields[4];
    };
    static constexpr Kind kKinds[] = {
        {"XYZ", PrPdfFit_XYZ, 3, {&PrPdfDestination::left, &PrPdfDestination::top, &PrPdfDestination::zoom}},
        {"Fit", PrPdfFit_Fit, 0, {}},
        {"FitH", PrPdfFit_FitH, 1, {&PrPdfDestination::top}},
        {"FitV", PrPdfFit_FitV, 1, {&PrPdfDestination::left}},
        {
            "FitR", PrPdfFit_FitR, 4,
            {&PrPdfDestination::left, &PrPdfDestination::bottom, &PrPdfDestination::right, &PrPdfDestination::top},
        },
        {"FitB", PrPdfFit_FitB, 0, {}},
        {"FitBH", PrPdfFit_FitBH, 1, {&PrPdfDestination::top}},
        {"FitBV", PrPdfFit_FitBV, 1, {&PrPdfDestination::left}},
    };
    PrPdfValue kind = pdfDocumentItem(file, target, 1);
    for (const Kind& k : kKinds) {
        if (!prPdfValueIsName(&kind, k.name))
            continue;
        out->fit = k.fit;
        for (uint32_t i = 0; i < k.count; ++i) {
            double number = 0;
            if (pdfDocumentNumber(file, pdfDocumentItem(file, target, 2 + i), &number))
                out->*k.fields[i] = float(number);
        }
        break;
    }
    // A zoom of zero keeps the zoom, as null does.
    if (out->zoom == 0)
        out->zoom = kPrF32Nan;
    return true;
}

PrVec2 prPdfDestinationPoint(const PrPdfDocument* document, const PrPdfDestination* destination) {
    PR_ASSERT(destination->page < document->pages.count);
    PrPdfFit fit = destination->fit;
    float x = kPrF32Nan;
    float y = kPrF32Nan;
    if (fit == PrPdfFit_XYZ || fit == PrPdfFit_FitR) {
        x = destination->left;
        y = destination->top;
    } else if (fit == PrPdfFit_FitH || fit == PrPdfFit_FitBH) {
        y = destination->top;
    } else if (fit == PrPdfFit_FitV || fit == PrPdfFit_FitBV) {
        x = destination->left;
    } else {
        return PrVec2{0, 0};
    }
    PrPdfPage page = prPdfDocumentPage(document, destination->page);
    PrAffine2 transform = prAffine2FromDAffine2(prPdfPageTransform(&page));
    bool keepX = prF32IsNan(x);
    bool keepY = prF32IsNan(y);
    PrVec2 point = prAffine2MapPoint(transform, PrVec2{keepX ? 0.0f : x, keepY ? 0.0f : y});
    // A quarter turn swaps the axes.
    bool quarter = page.rotation == 90 || page.rotation == 270;
    if (quarter ? keepY : keepX)
        point.x = kPrF32Nan;
    if (quarter ? keepX : keepY)
        point.y = kPrF32Nan;
    return point;
}

PrStringView prPdfResourceName(PrPdfResource category) {
    PR_ASSERT(category < PrPdfResource_Count);
    return kResourceNames[category];
}

PrPdfValue prPdfDocumentFindResource(const PrPdfDocument* document, const PrPdfValue* resources, PrPdfResource category,
        PrStringView name) {
    PR_ASSERT(category < PrPdfResource_Count);
    PrPdfFile* file = document->file;
    PrPdfValue dictionary = prPdfFileResolve(file, resources);
    if (dictionary.kind != PrPdfKind_Dictionary)
        return prPdfValueNull();
    PrPdfValue map = pdfDocumentFind(file, dictionary, PdfType_Resource, kResourceNames[category]);
    if (map.kind != PrPdfKind_Dictionary)
        return prPdfValueNull();
    return pdfDocumentGet(file, map, name);
}
