// Structured field values (pr/structured_field.h), parsed as RFC 9651 4.2 describes.

#include "pr/structured_field.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/base64.h"
#include "pr/hash_index.h"
#include "pr/hash_key.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/utf8.h"

namespace pr_impl {

// A parsed field value. The members, items and parameters point into `text` and into each other.
struct StructuredField {
    PrStructuredFieldKind kind;
    PrStructuredFieldItem item;                     // the value of an Item field
    RawArray<char> text;
    RawArray<PrStructuredFieldParameter> parameters;
    RawArray<PrStructuredFieldItem> items;          // the items of every inner list
    RawArray<PrStructuredFieldMember> members;
};

namespace {

// A range of the field's text storage.
struct TextRange {
    uint32_t start;
    uint32_t size;
};

// A bare item during parsing. Its text is a range of the text storage, which can still move.
struct ParsedBareItem {
    PrStructuredFieldBareItemType type;
    bool boolean;
    int64_t integer;
    double decimal;
    TextRange text;
};

struct ParsedParameter {
    TextRange key;
    ParsedBareItem value;
};

// An item, whose parameters are a run of the field's parameters.
struct ParsedItem {
    ParsedBareItem value;
    uint32_t firstParameter;
    uint32_t parameterCount;
};

// A member, whose inner list is a run of the field's inner list items.
struct ParsedMember {
    TextRange key;
    bool innerList;
    ParsedItem item;
    uint32_t firstItem;
    uint32_t itemCount;
    uint32_t firstParameter;
    uint32_t parameterCount;
};

constexpr int64_t kIntegerMax = 999'999'999'999'999;

// The most keys of one dictionary or parameter list that a repeated key is searched for one by one. A longer list finds
// keys through a hash index, since a hostile field controls the number of keys.
constexpr uint32_t kMaxLinearKeys = 8;

// Parses a field's text (RFC 9651 4.2) into storage that the field takes over.
struct Parser {
    PrStringView input;
    size_t at = 0;
    RawArray<char> text;
    RawArray<ParsedParameter> parameters;
    RawArray<ParsedItem> items;
    RawArray<ParsedMember> members;

    // The keys of the parameter list being parsed, and of the dictionary, once the list holds more than kMaxLinearKeys
    // keys.
    HashIndex parameterKeys;
    HashIndex memberKeys;

    bool atEnd() const { return at == input.size; }
    char peek() const { return input.data[at]; }

    void discardSpaces() {
        while (!atEnd() && peek() == ' ')
            ++at;
    }

    void discardOptionalWhitespace() {
        while (!atEnd() && prAsciiIsTabOrSpace(peek()))
            ++at;
    }

    TextRange store(const char* data, size_t size) {
        TextRange range{text.count, uint32_t(size)};
        text.append(data, uint32_t(size));
        return range;
    }

    PrStringView view(TextRange range) const { return PrStringView{text.data + range.start, range.size}; }

    // Returns the position in [first, end) whose key, as `keyAt` gives it, is `key`, or kHashMissing.
    template <typename KeyAt>
    uint32_t findKey(HashIndex* index, uint32_t first, uint32_t end, PrStringView key, KeyAt keyAt) const {
        if (end - first <= kMaxLinearKeys) {
            for (uint32_t i = first; i < end; ++i) {
                if (view(keyAt(i)) == key)
                    return i;
            }
            return kHashMissing;
        }
        if (index->count == 0) {
            for (uint32_t i = first; i < end; ++i)
                index->insert(hashKey(view(keyAt(i))), i);
        }
        return index->find(hashKey(key), [&](uint32_t i) { return view(keyAt(i)) == key; });
    }

    // 4.2.4: an integer or a decimal.
    bool number(ParsedBareItem* out) {
        bool negative = false;
        if (peek() == '-') {
            negative = true;
            ++at;
        }
        if (atEnd() || !prAsciiIsDigit(peek()))
            return false;
        uint32_t length = 0;
        uint32_t point = 0;
        bool decimal = false;
        int64_t whole = 0;
        int64_t fraction = 0;
        for (; !atEnd(); ++at) {
            char c = peek();
            if (prAsciiIsDigit(c)) {
                if (decimal)
                    fraction = fraction * 10 + (c - '0');
                else
                    whole = whole * 10 + (c - '0');
            } else if (c == '.' && !decimal) {
                if (length > 12)
                    return false;
                decimal = true;
                point = length;
            } else {
                break;
            }
            ++length;
            if (length > (decimal ? 16u : 15u))
                return false;
        }
        if (!decimal) {
            *out = ParsedBareItem{.type = PrStructuredFieldBareItemType_Integer, .integer = negative ? -whole : whole};
            return whole <= kIntegerMax;
        }
        uint32_t digits = length - point - 1;
        if (digits == 0 || digits > 3)
            return false;
        double value = double(whole) + double(fraction) / (digits == 1 ? 10.0 : digits == 2 ? 100.0 : 1000.0);
        *out = ParsedBareItem{.type = PrStructuredFieldBareItemType_Decimal, .decimal = negative ? -value : value};
        return true;
    }

    // 4.2.5: a string.
    bool string(ParsedBareItem* out) {
        ++at;
        TextRange range{text.count, 0};
        while (!atEnd()) {
            char c = input.data[at++];
            if (c == '\\') {
                if (atEnd() || (peek() != '"' && peek() != '\\'))
                    return false;
                c = input.data[at++];
            } else if (c == '"') {
                range.size = text.count - range.start;
                *out = ParsedBareItem{.type = PrStructuredFieldBareItemType_String, .text = range};
                return true;
            } else if (!prAsciiIsPrintable(c)) {
                return false;
            }
            text.push(c);
        }
        return false;
    }

    // 4.2.6: a token.
    bool token(ParsedBareItem* out) {
        size_t start = at++;
        while (!atEnd() && (prAsciiIsHttpToken(peek()) || peek() == ':' || peek() == '/'))
            ++at;
        *out = ParsedBareItem{
            .type = PrStructuredFieldBareItemType_Token,
            .text = store(input.data + start, at - start),
        };
        return true;
    }

    // 4.2.7: a byte sequence, whose padding may be left out.
    bool byteSequence(ParsedBareItem* out) {
        size_t start = ++at;
        while (!atEnd() && peek() != ':') {
            char c = peek();
            if (!prAsciiIsDigit(c) && !prAsciiIsLetter(c) && c != '+' && c != '/' && c != '=')
                return false;
            ++at;
        }
        if (atEnd())
            return false;
        PrStringView encoded{input.data + start, at - start};
        ++at;
        TextRange range{text.count, 0};
        size_t capacity = prBase64DecodedCapacity(encoded.size);
        text.resize(range.start + uint32_t(capacity));
        size_t size = 0;
        if (!prBase64Decode(encoded, text.data + range.start, capacity, &size))
            return false;
        text.count = range.start + uint32_t(size);
        range.size = uint32_t(size);
        *out = ParsedBareItem{.type = PrStructuredFieldBareItemType_ByteSequence, .text = range};
        return true;
    }

    // 4.2.8: a boolean.
    bool boolean(ParsedBareItem* out) {
        ++at;
        if (atEnd() || (peek() != '0' && peek() != '1'))
            return false;
        *out = ParsedBareItem{.type = PrStructuredFieldBareItemType_Boolean, .boolean = input.data[at++] == '1'};
        return true;
    }

    // 4.2.9: a date, an integer of seconds.
    bool date(ParsedBareItem* out) {
        ++at;
        if (atEnd() || !number(out) || out->type != PrStructuredFieldBareItemType_Integer)
            return false;
        out->type = PrStructuredFieldBareItemType_Date;
        return true;
    }

    // 4.2.10: a display string, whose percent-encoded bytes are lowercase hexadecimal and decode to UTF-8.
    bool displayString(ParsedBareItem* out) {
        ++at;
        if (atEnd() || peek() != '"')
            return false;
        ++at;
        TextRange range{text.count, 0};
        while (!atEnd()) {
            char c = input.data[at++];
            if (c == '%') {
                if (input.size - at < 2)
                    return false;
                uint8_t byte = 0;
                for (int i = 0; i < 2; ++i) {
                    char h = input.data[at++];
                    if (!prAsciiIsDigit(h) && (h < 'a' || h > 'f'))
                        return false;
                    byte = uint8_t(byte * 16 + prAsciiHexValue(h));
                }
                text.push(char(byte));
            } else if (c == '"') {
                range.size = text.count - range.start;
                if (prUtf8Validate(view(range)) != range.size)
                    return false;
                *out = ParsedBareItem{.type = PrStructuredFieldBareItemType_DisplayString, .text = range};
                return true;
            } else if (!prAsciiIsPrintable(c)) {
                return false;
            } else {
                text.push(c);
            }
        }
        return false;
    }

    // 4.2.3.1: a bare item.
    bool bareItem(ParsedBareItem* out) {
        if (atEnd())
            return false;
        char c = peek();
        if (c == '-' || prAsciiIsDigit(c))
            return number(out);
        if (c == '"')
            return string(out);
        if (prAsciiIsLetter(c) || c == '*')
            return token(out);
        if (c == ':')
            return byteSequence(out);
        if (c == '?')
            return boolean(out);
        if (c == '@')
            return date(out);
        if (c == '%')
            return displayString(out);
        return false;
    }

    // 4.2.3.3: a key.
    bool key(TextRange* out) {
        if (atEnd() || !(prAsciiIsLower(peek()) || peek() == '*'))
            return false;
        size_t start = at++;
        while (!atEnd()) {
            char c = peek();
            if (!prAsciiIsLower(c) && !prAsciiIsDigit(c) && c != '_' && c != '-' && c != '.' && c != '*')
                break;
            ++at;
        }
        *out = store(input.data + start, at - start);
        return true;
    }

    // 4.2.3.2: parameters, appended to the field's parameters. A repeated key overwrites the value of its first
    // appearance.
    bool params(uint32_t* first, uint32_t* count) {
        *first = parameters.count;
        if (parameterKeys.count != 0)
            parameterKeys.reset();
        auto keyAt = [&](uint32_t i) { return parameters.data[i].key; };
        while (!atEnd() && peek() == ';') {
            ++at;
            discardSpaces();
            ParsedParameter parameter{};
            if (!key(&parameter.key))
                return false;
            parameter.value = ParsedBareItem{.type = PrStructuredFieldBareItemType_Boolean, .boolean = true};
            if (!atEnd() && peek() == '=') {
                ++at;
                if (!bareItem(&parameter.value))
                    return false;
            }
            uint32_t existing = findKey(&parameterKeys, *first, parameters.count, view(parameter.key), keyAt);
            if (existing != kHashMissing) {
                parameters.data[existing].value = parameter.value;
                continue;
            }
            parameters.push(parameter);
            if (parameterKeys.count != 0)
                parameterKeys.insert(hashKey(view(parameter.key)), parameters.count - 1);
        }
        *count = parameters.count - *first;
        return true;
    }

    // 4.2.3: an item.
    bool item(ParsedItem* out) {
        return bareItem(&out->value) && params(&out->firstParameter, &out->parameterCount);
    }

    // 4.2.1.1 and 4.2.1.2: an item or an inner list. The items of an inner list are contiguous, since an item holds no
    // inner list.
    bool member(ParsedMember* out) {
        if (atEnd() || peek() != '(') {
            out->innerList = false;
            return item(&out->item);
        }
        ++at;
        out->innerList = true;
        out->firstItem = items.count;
        while (!atEnd()) {
            discardSpaces();
            if (!atEnd() && peek() == ')') {
                ++at;
                out->itemCount = items.count - out->firstItem;
                return params(&out->firstParameter, &out->parameterCount);
            }
            ParsedItem parsed{};
            if (!item(&parsed))
                return false;
            items.push(parsed);
            if (atEnd() || (peek() != ' ' && peek() != ')'))
                return false;
        }
        return false;
    }

    // Reads the comma that separates members of a list or a dictionary. Returns false at the end of the field, and sets
    // `failed` for anything but a comma followed by another member.
    bool separator(bool* failed) {
        discardOptionalWhitespace();
        if (atEnd())
            return false;
        if (input.data[at++] != ',') {
            *failed = true;
            return false;
        }
        discardOptionalWhitespace();
        if (atEnd())
            *failed = true;
        return !atEnd();
    }

    // 4.2.1: a list.
    bool list() {
        bool failed = false;
        while (!atEnd()) {
            ParsedMember parsed{};
            if (!member(&parsed))
                return false;
            members.push(parsed);
            if (!separator(&failed))
                break;
        }
        return !failed;
    }

    // 4.2.2: a dictionary. A repeated key replaces the member at its first position.
    bool dictionary() {
        bool failed = false;
        auto keyAt = [&](uint32_t i) { return members.data[i].key; };
        while (!atEnd()) {
            ParsedMember parsed{};
            if (!key(&parsed.key))
                return false;
            if (!atEnd() && peek() == '=') {
                ++at;
                if (!member(&parsed))
                    return false;
            } else {
                parsed.item.value = ParsedBareItem{.type = PrStructuredFieldBareItemType_Boolean, .boolean = true};
                if (!params(&parsed.item.firstParameter, &parsed.item.parameterCount))
                    return false;
            }
            uint32_t existing = findKey(&memberKeys, 0, members.count, view(parsed.key), keyAt);
            if (existing != kHashMissing) {
                members.data[existing] = parsed;
            } else {
                members.push(parsed);
                if (memberKeys.count != 0)
                    memberKeys.insert(hashKey(view(parsed.key)), members.count - 1);
            }
            if (!separator(&failed))
                break;
        }
        return !failed;
    }

    // Frees the parse records, and the text unless the field took it over.
    void reset() {
        text.reset();
        parameters.reset();
        items.reset();
        members.reset();
        parameterKeys.reset();
        memberKeys.reset();
    }
};

PrStructuredFieldBareItem bareItemOf(const StructuredField* field, const ParsedBareItem& parsed) {
    PrStructuredFieldBareItem item{
        .type = parsed.type,
        .boolean = parsed.boolean,
        .integer = parsed.integer,
        .decimal = parsed.decimal,
    };
    const char* data = field->text.data + parsed.text.start;
    if (parsed.type == PrStructuredFieldBareItemType_ByteSequence)
        item.bytes = PrByteView{reinterpret_cast<const uint8_t*>(data), parsed.text.size};
    else if (parsed.type == PrStructuredFieldBareItemType_String || parsed.type == PrStructuredFieldBareItemType_Token ||
            parsed.type == PrStructuredFieldBareItemType_DisplayString)
        item.text = PrStringView{data, parsed.text.size};
    return item;
}

PrStructuredFieldItem itemOf(const StructuredField* field, const ParsedItem& parsed) {
    return PrStructuredFieldItem{
        .value = bareItemOf(field, parsed.value),
        .parameters = parsed.parameterCount != 0 ? field->parameters.data + parsed.firstParameter : nullptr,
        .parameterCount = parsed.parameterCount,
    };
}

// Fills the field's records from the parse, once the text storage no longer moves. Each array is allocated once, at its
// final size.
void buildRecords(StructuredField* field, Parser* parser) {
    field->text = parser->text;
    parser->text = RawArray<char>{};
    field->parameters.reserveExact(parser->parameters.count);
    for (const ParsedParameter& parameter : parser->parameters) {
        PrStringView key{field->text.data + parameter.key.start, parameter.key.size};
        field->parameters.push(PrStructuredFieldParameter{.key = key, .value = bareItemOf(field, parameter.value)});
    }
    field->items.reserveExact(parser->items.count);
    for (const ParsedItem& item : parser->items)
        field->items.push(itemOf(field, item));
    field->members.reserveExact(parser->members.count);
    for (const ParsedMember& member : parser->members) {
        PrStructuredFieldMember built{
            .key = PrStringView{field->text.data + member.key.start, member.key.size},
            .innerList = member.innerList,
        };
        if (!member.innerList) {
            built.item = itemOf(field, member.item);
        } else {
            built.items = member.itemCount != 0 ? field->items.data + member.firstItem : nullptr;
            built.itemCount = member.itemCount;
            built.parameters = member.parameterCount != 0 ? field->parameters.data + member.firstParameter : nullptr;
            built.parameterCount = member.parameterCount;
        }
        field->members.push(built);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrStructuredField : StructuredField {};

PrStatus prStructuredFieldCreate(PrStringView text, PrStructuredFieldKind kind,
        PrStructuredField* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    // The field is ASCII (4.2).
    for (size_t i = 0; i < text.size; ++i) {
        if (uint8_t(text.data[i]) > 0x7f)
            return PrStatus_InvalidData;
    }
    Parser parser{.input = text};
    parser.discardSpaces();
    ParsedItem top{};
    bool ok = false;
    if (kind == PrStructuredFieldKind_Item)
        ok = parser.item(&top);
    else if (kind == PrStructuredFieldKind_List)
        ok = parser.list();
    else
        ok = parser.dictionary();
    parser.discardSpaces();
    if (!ok || !parser.atEnd()) {
        parser.reset();
        return PrStatus_InvalidData;
    }
    PrStructuredField* field = allocZeroed<PrStructuredField>();
    field->kind = kind;
    buildRecords(field, &parser);
    if (kind == PrStructuredFieldKind_Item)
        field->item = itemOf(field, top);
    parser.reset();
    *out = field;
    return PrStatus_Ok;
}

void prStructuredFieldDestroy(PrStructuredField* PR_NULLABLE field) {
    if (field == nullptr)
        return;
    field->text.reset();
    field->parameters.reset();
    field->items.reset();
    field->members.reset();
    prMemoryFree(field);
}

const PrStructuredFieldItem* prStructuredFieldItem(const PrStructuredField* field) {
    PR_ASSERT(field->kind == PrStructuredFieldKind_Item);
    return &field->item;
}

uint32_t prStructuredFieldMemberCount(const PrStructuredField* field) {
    PR_ASSERT(field->kind != PrStructuredFieldKind_Item);
    return field->members.count;
}

const PrStructuredFieldMember* PR_NULLABLE prStructuredFieldMembers(const PrStructuredField* field) {
    PR_ASSERT(field->kind != PrStructuredFieldKind_Item);
    return field->members.data;
}

const PrStructuredFieldParameter* PR_NULLABLE prStructuredFieldParameter(
        const PrStructuredFieldParameter* PR_NULLABLE parameters, uint32_t count, PrStringView key) {
    for (uint32_t i = 0; i < count; ++i) {
        if (parameters[i].key == key)
            return &parameters[i];
    }
    return nullptr;
}
