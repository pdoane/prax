// The Arlington PDF Model as tables: lookups of its types and keys.

#include "pdf/src/pdf_model.h"

#include "pr/assert.h"
#include "pr/search.h"
#include "pr/string_ops.h"

#include "pdf/src/pdf_model_data.h"

namespace pr_impl {

namespace {

// The names of PdfModelValueType, by value type.
constexpr PrStringView kValueTypeNames[PdfModelValueType_Count] = {
    "array", "boolean", "dictionary", "integer", "name", "null", "number", "stream", "string", "bitmask", "date",
    "matrix", "name-tree", "number-tree", "rectangle", "string-ascii", "string-byte", "string-text",
};

// Returns the name of the key at `index` of kPdfModelKeys.
PrStringView keyName(uint32_t index) {
    return pdfModelString(kPdfModelKeys[index].name);
}

} // namespace

PrStringView pdfModelString(PdfModelString string) {
    uint32_t start = kPdfModelStringStarts[string];
    return PrStringView{kPdfModelText + start, kPdfModelStringStarts[string + 1] - start};
}

PdfType pdfTypeFromName(PrStringView name) {
    uint32_t index = partitionPoint(0, uint32_t(PdfType_Count),
        [&](uint32_t at) { return prStringCompare(pdfTypeName(PdfType(at)), name) < 0; });
    return index < PdfType_Count && pdfTypeName(PdfType(index)) == name ? PdfType(index) : kPdfTypeNone;
}

PrStringView pdfTypeName(PdfType type) {
    PR_ASSERT(type < PdfType_Count);
    return pdfModelString(kPdfModelTypes[type].name);
}

const PdfModelKey* PR_NULLABLE pdfModelFindKey(PdfType type, PrStringView name) {
    const PdfModelType& model = kPdfModelTypes[type];
    PR_ASSERT(!(model.flags & PdfModelTypeFlag_Array));
    uint32_t first = model.firstKey;
    uint32_t end = first + model.keyCount;
    uint32_t sorted = model.flags & PdfModelTypeFlag_Wildcard ? end - 1 : end;
    uint32_t index = partitionPoint(first, sorted, [&](uint32_t at) { return prStringCompare(keyName(at), name) < 0; });
    if (index < sorted && keyName(index) == name)
        return &kPdfModelKeys[index];
    return sorted != end ? &kPdfModelKeys[sorted] : nullptr;
}

PdfModelElements pdfModelElements(PdfType type) {
    const PdfModelType& model = kPdfModelTypes[type];
    PR_ASSERT(model.flags & PdfModelTypeFlag_Array);
    const PdfModelKey* keys = kPdfModelKeys + model.firstKey;
    uint32_t fixed = 0;
    while (fixed < model.keyCount && !(keys[fixed].flags & (PdfModelKeyFlag_Wildcard | PdfModelKeyFlag_Repeat)))
        ++fixed;
    return PdfModelElements{.type = type, .fixed = fixed, .next = 0, .at = 0};
}

const PdfModelKey* PR_NULLABLE pdfModelNextElement(PdfModelElements* elements, PrPdfKind kind) {
    const PdfModelType& model = kPdfModelTypes[elements->type];
    const PdfModelKey* keys = kPdfModelKeys + model.firstKey;
    uint32_t index = elements->next++;
    if (index < elements->fixed)
        return &keys[index];
    uint32_t group = model.keyCount - elements->fixed;
    if (group == 0)
        return nullptr;
    const PdfModelKey* rows = keys + elements->fixed;
    if (rows[0].flags & PdfModelKeyFlag_Wildcard)
        return &rows[0];
    uint32_t start = elements->at;
    for (uint32_t tried = 0; tried < group; ++tried) {
        const PdfModelKey& row = rows[elements->at];
        elements->at = (elements->at + 1) % group;
        if ((row.flags & PdfModelKeyFlag_Required) || pdfModelKeyAdmits(row, kind))
            return &row;
    }
    // No row admits the element: it is the row where it starts, of the wrong type.
    elements->at = (start + 1) % group;
    return &rows[start];
}

bool pdfModelKeyAdmits(const PdfModelKey& key, PrPdfKind kind) {
    for (uint32_t i = 0; i < key.choiceCount; ++i) {
        if (pdfModelValueTypeAdmits(kPdfModelChoices[key.firstChoice + i].type, kind))
            return true;
    }
    return false;
}

PdfModelVersion pdfModelVersionFrom(PrPdfVersion version) {
    if (version.major == 1 && version.minor <= 7)
        return PdfModelVersion(10 + version.minor);
    if (version.major == 2 && version.minor == 0)
        return 20;
    return kPdfModelVersionNone;
}

bool pdfModelGateAllows(PdfModelGate gate, PdfModelVersion version) {
    return version >= gate.since && (gate.before == kPdfModelVersionNone || version < gate.before);
}

bool pdfModelValueTypeAdmits(PdfModelValueType type, PrPdfKind kind) {
    switch (type) {
        case PdfModelValueType_Array:
        case PdfModelValueType_Matrix:
        case PdfModelValueType_Rectangle:
            return kind == PrPdfKind_Array;
        case PdfModelValueType_Boolean:
            return kind == PrPdfKind_Boolean;
        case PdfModelValueType_Dictionary:
        case PdfModelValueType_NameTree:
        case PdfModelValueType_NumberTree:
            return kind == PrPdfKind_Dictionary;
        case PdfModelValueType_Integer:
        case PdfModelValueType_Bitmask:
            return kind == PrPdfKind_Integer;
        case PdfModelValueType_Name:
            return kind == PrPdfKind_Name;
        case PdfModelValueType_Null:
            return kind == PrPdfKind_Null;
        case PdfModelValueType_Number:
            return kind == PrPdfKind_Integer || kind == PrPdfKind_Real;
        case PdfModelValueType_Stream:
            return kind == PrPdfKind_Stream;
        case PdfModelValueType_String:
        case PdfModelValueType_Date:
        case PdfModelValueType_StringAscii:
        case PdfModelValueType_StringByte:
        case PdfModelValueType_StringText:
            return kind == PrPdfKind_String;
    }
    return false;
}

PrStringView pdfModelValueTypeName(PdfModelValueType type) {
    PR_ASSERT(type < PdfModelValueType_Count);
    return kValueTypeNames[type];
}

} // namespace pr_impl
