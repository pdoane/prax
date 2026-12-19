// The structure tree of a tagged PDF (pdf/src/pdf_structure.h).

#include "pdf/src/pdf_structure.h"

#include "pr/pdf_draw.h"
#include "pr/pdf_file.h"
#include "pr/search.h"
#include "pr/sort.h"

#include "pdf/src/pdf_document.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace {

// The deepest that the structure tree is walked.
constexpr uint32_t kMaxDepth = 256;

struct Walk {
    const PdfDocument& document;
    PrPdfFile* file;
    PdfStructure& out;
    RawArray<uint8_t> visited;          // by object number: 1 once the walk reaches the object
    uint32_t order;
};

// Returns true if the walk reached the object `number` before, and marks it reached.
bool reached(Walk& walk, uint32_t number) {
    if (number >= walk.visited.count) {
        uint32_t from = walk.visited.count;
        walk.visited.resize(number + number / 2 + 16);
        for (uint32_t i = from; i < walk.visited.count; ++i)
            walk.visited.data[i] = 0;
    }
    bool before = walk.visited.data[number] != 0;
    walk.visited.data[number] = 1;
    return before;
}

// Returns the page that the entry `key` of `dictionary` refers to, or `fallback` if it refers to none.
uint32_t pageIn(const Walk& walk, const PrPdfValue& dictionary, PrStringView key, uint32_t fallback) {
    const PrPdfValue* value = prPdfDictionaryFind(&dictionary, key);
    if (value == nullptr || value->kind != PrPdfKind_Reference)
        return fallback;
    uint32_t page = pdfDocumentPageOf(walk.document, value->reference.number);
    return page != kPrPdfPageNone ? page : fallback;
}

// Returns the number of the object that the entry `key` of `dictionary` refers to, or kPrPdfObjectNone.
PrPdfReference referenceIn(const PrPdfValue& dictionary, PrStringView key) {
    const PrPdfValue* value = prPdfDictionaryFind(&dictionary, key);
    return value != nullptr && value->kind == PrPdfKind_Reference ? value->reference : PrPdfReference{};
}

uint32_t readElement(Walk& walk, const PrPdfValue& dictionary, PrPdfReference object, uint32_t parent, uint32_t page,
    uint32_t depth);

// Appends the sequence `key` on `page` to the kids of `element`, and places it in reading order, where the walk reaches
// it.
void addContent(Walk& walk, RawArray<PdfStructKid>& kids, uint32_t element, uint32_t page, uint64_t key) {
    kids.push(PdfStructKid{
        .kind = PdfStructKidKind_Content,
        .element = kPdfStructNone,
        .page = page,
        .key = key,
        .object = {},
    });
    walk.out.marks.push(PdfStructMark{.key = key, .order = walk.order++, .element = element});
}

// Appends the kids that `value`, an entry K or an item of one, gives to `kids`, in order, reading the elements among
// them. An element's kids are its own content: an MCID on its page, a marked-content reference, an object reference, or
// an element. A reference to an element that the walk reached before is left out.
void readKids(Walk& walk, const PrPdfValue& value, uint32_t element, uint32_t page, uint32_t depth,
        RawArray<PdfStructKid>& kids) {
    if (depth >= kMaxDepth)
        return;
    PrPdfValue kid = value;
    PrPdfReference object{};
    if (value.kind == PrPdfKind_Reference) {
        object = value.reference;
        if (reached(walk, object.number))
            return;
        kid = prPdfFileResolve(walk.file, &value);
    }
    if (kid.kind == PrPdfKind_Integer) {
        if (element != kPdfStructNone && page != kPrPdfPageNone && kid.integer >= 0 &&
                kid.integer <= int64_t(UINT32_MAX)) {
            uint32_t pageObject = walk.document.pages.data[page].object.number;
            addContent(walk, kids, element, page, prPdfMarkKey(pageObject, uint32_t(kid.integer)));
        }
        return;
    }
    if (kid.kind == PrPdfKind_Array) {
        for (uint32_t i = 0; i < kid.count; ++i)
            readKids(walk, kid.items[i], element, page, depth + 1, kids);
        return;
    }
    if (kid.kind != PrPdfKind_Dictionary)
        return;
    PrPdfValue type = pdfDocumentGet(walk.file, kid, "Type");
    if (prPdfValueIsName(&type, "OBJR")) {
        PrPdfReference target = referenceIn(kid, "Obj");
        if (element != kPdfStructNone && target.number != kPrPdfObjectNone) {
            kids.push(PdfStructKid{
                .kind = PdfStructKidKind_Object,
                .element = kPdfStructNone,
                .page = pageIn(walk, kid, "Pg", page),
                .key = 0,
                .object = target,
            });
        }
        return;
    }
    if (prPdfValueIsName(&type, "MCR")) {
        PrPdfValue mcid = pdfDocumentGet(walk.file, kid, "MCID");
        uint32_t own = pageIn(walk, kid, "Pg", page);
        // A sequence in a stream other than its page's is keyed by the stream.
        PrPdfReference stream = referenceIn(kid, "Stm");
        uint32_t keyObject = stream.number;
        if (keyObject == kPrPdfObjectNone && own != kPrPdfPageNone)
            keyObject = walk.document.pages.data[own].object.number;
        if (element != kPdfStructNone && keyObject != kPrPdfObjectNone && mcid.kind == PrPdfKind_Integer &&
                mcid.integer >= 0 && mcid.integer <= int64_t(UINT32_MAX)) {
            addContent(walk, kids, element, own, prPdfMarkKey(keyObject, uint32_t(mcid.integer)));
        }
        return;
    }
    uint32_t index = readElement(walk, kid, object, element, page, depth + 1);
    kids.push(PdfStructKid{.kind = PdfStructKidKind_Element, .element = index, .page = kPrPdfPageNone, .key = 0, .object = {}});
}

// Reads an element and its kids, and returns its index. Its kids are read before the elements among them, so that they
// lie together among the structure's kids.
uint32_t readElement(Walk& walk, const PrPdfValue& dictionary, PrPdfReference object, uint32_t parent, uint32_t page,
        uint32_t depth) {
    uint32_t index = walk.out.elements.count;
    uint32_t own = pageIn(walk, dictionary, "Pg", page);
    walk.out.elements.push(PdfStructElement{
        .object = object,
        .dictionary = dictionary,
        .parent = parent,
        .page = own,
        .firstKid = 0,
        .kidCount = 0,
    });
    RawArray<PdfStructKid> kids;
    const PrPdfValue* k = prPdfDictionaryFind(&dictionary, "K");
    if (k != nullptr)
        readKids(walk, *k, index, own, depth, kids);
    PdfStructElement& element = walk.out.elements.data[index];
    element.firstKid = walk.out.kids.count;
    element.kidCount = kids.count;
    for (const PdfStructKid& kid : kids)
        walk.out.kids.push(kid);
    kids.reset();
    return index;
}

} // namespace

void pdfStructureRead(const PrPdfDocument* document, PdfStructure* out) {
    *out = PdfStructure{};
    PrPdfFile* file = prPdfDocumentFile(document);
    PrPdfValue root = pdfDocumentGet(file, prPdfDocumentCatalog(document), "StructTreeRoot");
    if (root.kind != PrPdfKind_Dictionary)
        return;
    out->root = root;
    Walk walk{.document = *document, .file = file, .out = *out, .visited = {}, .order = 0};
    RawArray<PdfStructKid> kids;
    const PrPdfValue* k = prPdfDictionaryFind(&root, "K");
    if (k != nullptr)
        readKids(walk, *k, kPdfStructNone, kPrPdfPageNone, 0, kids);
    for (const PdfStructKid& kid : kids) {
        if (kid.kind == PdfStructKidKind_Element)
            out->rootKids.push(kid.element);
    }
    kids.reset();
    walk.visited.reset();
    // The marks were placed as the walk reached them, depth first, which the sort by key keeps among a key's
    // references.
    stableSortItems(out->marks.span(), [](const PdfStructMark& a, const PdfStructMark& b) { return a.key < b.key; });
    uint32_t kept = 0;
    for (uint32_t i = 0; i < out->marks.count; ++i) {
        if (kept == 0 || out->marks.data[kept - 1].key != out->marks.data[i].key)
            out->marks.data[kept++] = out->marks.data[i];
    }
    out->marks.count = kept;
    if (out->rootKids.count == 0)
        out->root = prPdfValueNull();
}

void pdfStructureReset(PdfStructure* structure) {
    structure->elements.reset();
    structure->kids.reset();
    structure->rootKids.reset();
    structure->marks.reset();
    structure->root = prPdfValueNull();
}

const PdfStructMark* PR_NULLABLE pdfStructureMark(const PdfStructure& structure, uint64_t key) {
    if (key == 0)
        return nullptr;
    const RawArray<PdfStructMark>& marks = structure.marks;
    uint32_t at = partitionPoint(0, marks.count, [&](uint32_t i) { return marks.data[i].key < key; });
    return at < marks.count && marks.data[at].key == key ? &marks.data[at] : nullptr;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
