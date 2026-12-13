// Parsing IMAP responses (RFC 9051 section 7).

#include "imap/src/imap_read.h"

#include "pr/ascii.h"
#include "pr/mime_header.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "imap/src/imap_parser.h"

namespace pr_impl {

namespace {

// The maximum nesting depth of a body structure. Deeper parts are not read.
constexpr uint32_t kMaxBodyDepth = 64;

// The state for reading a response: its arena and its parsed values.
struct Reader {
    Arena* arena;
    RawArray<ImapValue> values;
};

const ImapValue& valueAt(const Reader* reader, uint32_t index) {
    return reader->values.data[index];
}

uint32_t nextOf(const Reader* reader, uint32_t index) {
    return index == kImapValueNone ? kImapValueNone : reader->values.data[index].next;
}

// Returns the index of the `n`th value in the sequence starting at `first`, or kImapValueNone.
uint32_t nth(const Reader* reader, uint32_t first, uint32_t n) {
    uint32_t index = first;
    for (uint32_t i = 0; i < n && index != kImapValueNone; ++i)
        index = nextOf(reader, index);
    return index;
}

bool isList(const Reader* reader, uint32_t index) {
    return index != kImapValueNone && valueAt(reader, index).kind == ImapValueKind_List;
}

// Returns the nstring at `index`: its text, or the null view for NIL, a list or no value.
PrStringView stringAt(const Reader* reader, uint32_t index) {
    return index == kImapValueNone ? PrStringView{} : imapString(valueAt(reader, index));
}

// Returns the atom or astring at `index`, whose text NIL keeps (imapAstring), or the null view for a list or no value.
PrStringView astringAt(const Reader* reader, uint32_t index) {
    return index == kImapValueNone ? PrStringView{} : imapAstring(valueAt(reader, index));
}

uint64_t numberAt(const Reader* reader, uint32_t index, uint64_t fallback) {
    return index == kImapValueNone ? fallback : imapNumber(valueAt(reader, index), fallback);
}

PrStringView keep(Arena* arena, PrStringView text) {
    if (text.isNull())
        return {};
    if (text.size == 0)
        return "";
    return PrStringView(arena->copy(text.data, uint32_t(text.size)), text.size);
}

PrStringView keepLower(Arena* arena, PrStringView text) {
    PrStringView kept = keep(arena, text);
    if (kept.size != 0)
        prAsciiLowerText(const_cast<char*>(kept.data), kept.size);
    return kept;
}

// Returns `text` decoded as unstructured header text, which is how an envelope's subject and names are encoded.
PrStringView decodeText(Arena* arena, PrStringView text) {
    if (text.isNull() || prStringFind(text, "=?") == text.size)
        return text;
    PrTextBuffer decoded = {};
    prMimeHeaderDecodeText(text, &decoded);
    PrStringView kept = keep(arena, decoded.size != 0 ? prTextBufferView(&decoded) : PrStringView(""));
    prTextBufferReset(&decoded);
    return kept;
}

// Returns the atoms and strings in the list at `index`, or in the sequence starting at `first` if `index` is none.
const PrStringView* PR_NULLABLE collectAtoms(const Reader* reader, uint32_t first, uint32_t* count) {
    *count = 0;
    for (uint32_t i = first; i != kImapValueNone; i = nextOf(reader, i))
        ++*count;
    if (*count == 0)
        return nullptr;
    PrStringView* atoms = reader->arena->alloc<PrStringView>(*count);
    uint32_t n = 0;
    for (uint32_t i = first; i != kImapValueNone; i = nextOf(reader, i))
        atoms[n++] = astringAt(reader, i);
    return atoms;
}

// Splits `text` at spaces into words stored in `arena`, ignoring parentheses.
const PrStringView* PR_NULLABLE splitWords(Arena* arena, PrStringView text, uint32_t* count) {
    *count = 0;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        PrStringView* words = pass == 0 ? nullptr : arena->alloc<PrStringView>(*count);
        uint32_t n = 0;
        for (size_t at = 0; at < text.size;) {
            while (at < text.size && (text.data[at] == ' ' || text.data[at] == '(' || text.data[at] == ')'))
                ++at;
            size_t end = at;
            while (end < text.size && text.data[end] != ' ' && text.data[end] != '(' && text.data[end] != ')')
                ++end;
            if (end > at) {
                if (words != nullptr)
                    words[n] = prStringSlice(text, at, end - at);
                ++n;
            }
            at = end;
        }
        if (pass == 0) {
            *count = n;
            if (n == 0)
                return nullptr;
        } else {
            return words;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// Envelopes

// Reads an envelope address list, where each address is (name adl mailbox host), and an RFC 5322 group is delimited by
// addresses without a host (RFC 9051 section 7.5.2).
const PrMimeAddress* PR_NULLABLE readAddresses(Reader* reader, uint32_t index, uint32_t* count) {
    *count = 0;
    if (!isList(reader, index))
        return nullptr;
    uint32_t first = valueAt(reader, index).child;
    uint32_t total = 0;
    for (uint32_t i = first; i != kImapValueNone; i = nextOf(reader, i))
        ++total;
    if (total == 0)
        return nullptr;
    PrMimeAddress* addresses = reader->arena->alloc<PrMimeAddress>(total);
    PrStringView group = "";
    for (uint32_t i = first; i != kImapValueNone; i = nextOf(reader, i)) {
        if (!isList(reader, i))
            continue;
        uint32_t field = valueAt(reader, i).child;
        PrStringView name = stringAt(reader, field);
        PrStringView mailbox = stringAt(reader, nth(reader, field, 2));
        PrStringView host = stringAt(reader, nth(reader, field, 3));
        if (host.isNull()) {
            // A group's start carries the group name in its mailbox field; its end has neither mailbox nor host.
            group = mailbox.isNull() ? PrStringView("") : decodeText(reader->arena, mailbox);
            continue;
        }
        PrTextBuffer address = {};
        prTextBufferAppend(&address, mailbox);
        if (host.size != 0) {
            prTextBufferAppendChar(&address, '@');
            prTextBufferAppend(&address, host);
        }
        addresses[*count] = PrMimeAddress{
            .name = name.isNull() ? PrStringView("") : decodeText(reader->arena, name),
            .address = keep(reader->arena, prTextBufferView(&address)),
            .group = group,
        };
        prTextBufferReset(&address);
        ++*count;
    }
    return *count != 0 ? addresses : nullptr;
}

void readEnvelope(Reader* reader, uint32_t index, PrImapEnvelope* out) {
    uint32_t field = isList(reader, index) ? valueAt(reader, index).child : kImapValueNone;
    *out = PrImapEnvelope{};
    out->date = stringAt(reader, field);
    out->subject = decodeText(reader->arena, stringAt(reader, nth(reader, field, 1)));
    out->from = readAddresses(reader, nth(reader, field, 2), &out->fromCount);
    out->sender = readAddresses(reader, nth(reader, field, 3), &out->senderCount);
    out->replyTo = readAddresses(reader, nth(reader, field, 4), &out->replyToCount);
    out->to = readAddresses(reader, nth(reader, field, 5), &out->toCount);
    out->cc = readAddresses(reader, nth(reader, field, 6), &out->ccCount);
    out->bcc = readAddresses(reader, nth(reader, field, 7), &out->bccCount);
    out->inReplyTo = stringAt(reader, nth(reader, field, 8));
    out->messageId = stringAt(reader, nth(reader, field, 9));
}

// ---------------------------------------------------------------------------------------------------------------------
// Body structures

// Returns the parameters in the list at `index`, written as (name value ...). They are parsed as header field
// parameters following `word`, so their encodings are decoded as in a header field (RFC 2231).
PrMimeParameterList* readParameters(const Reader* reader, PrStringView word, uint32_t index) {
    PrTextBuffer field = {};
    prTextBufferAppend(&field, word);
    if (isList(reader, index)) {
        for (uint32_t i = valueAt(reader, index).child; i != kImapValueNone; i = nextOf(reader, nextOf(reader, i))) {
            PrStringView value = stringAt(reader, nextOf(reader, i));
            prTextBufferAppend(&field, "; ");
            prTextBufferAppend(&field, stringAt(reader, i));
            prTextBufferAppend(&field, "=\"");
            for (char c : value) {
                if (c == '"' || c == '\\')
                    prTextBufferAppendChar(&field, '\\');
                prTextBufferAppendChar(&field, c);
            }
            prTextBufferAppendChar(&field, '"');
        }
    }
    PrMimeParameterList* parameters = prMimeParameterListCreate(prTextBufferView(&field));
    prTextBufferReset(&field);
    return parameters;
}

PrStringView joinSection(Arena* arena, PrStringView prefix, PrStringView suffix) {
    if (prefix.size == 0)
        return keep(arena, suffix);
    PrTextBuffer joined = {};
    prTextBufferAppend(&joined, prefix);
    prTextBufferAppendChar(&joined, '.');
    prTextBufferAppend(&joined, suffix);
    PrStringView kept = keep(arena, prTextBufferView(&joined));
    prTextBufferReset(&joined);
    return kept;
}

// Reads the disposition at `index`, such as ("attachment" ("filename" "a.pdf")), into `part`.
void readDisposition(Reader* reader, uint32_t index, PrImapBodyPart* part) {
    if (!isList(reader, index))
        return;
    uint32_t kind = valueAt(reader, index).child;
    PrStringView name = stringAt(reader, kind);
    if (prAsciiEqualsFold(name, "inline"))
        part->disposition = PrMimeDisposition_Inline;
    else if (prAsciiEqualsFold(name, "attachment"))
        part->disposition = PrMimeDisposition_Attachment;
    PrMimeParameterList* parameters = readParameters(reader, "x", nextOf(reader, kind));
    PrStringView filename = prMimeParameterListFind(parameters, "filename");
    if (filename.size != 0)
        part->filename = keep(reader->arena, filename);
    prMimeParameterListDestroy(parameters);
}

// What a body is: a part of a multipart body, whose section is its own, or the whole body of a message, the top-level
// message or one that a message part holds, whose sections start from the message's.
enum : uint8_t {
    BodyOf_Part,
    BodyOf_Message,
};
typedef uint8_t BodyOf;

void readBody(Reader* reader, uint32_t index, PrStringView section, PrStringView prefix, BodyOf of, uint32_t parent,
    RawArray<PrImapBodyPart>* parts, uint32_t depth);

// Reads a multipart body: its parts, its subtype, and its extension data (RFC 9051 section 7.5.2).
void readMultipart(Reader* reader, uint32_t first, PrStringView section, PrStringView prefix, BodyOf of,
        uint32_t parent, RawArray<PrImapBodyPart>* parts, uint32_t depth) {
    bool root = of == BodyOf_Message;
    uint32_t index = parts->count;
    parts->push(PrImapBodyPart{});
    uint32_t after = first;
    while (isList(reader, after))
        after = nextOf(reader, after);
    PrImapBodyPart part = {};
    PrTextBuffer type = {};
    prTextBufferAppend(&type, "multipart/");
    prTextBufferAppend(&type, stringAt(reader, after));
    part.type = keepLower(reader->arena, prTextBufferView(&type));
    prTextBufferReset(&type);
    part.section = root ? (prefix.size == 0 ? PrStringView("") : joinSection(reader->arena, prefix, "TEXT")) : section;
    part.parent = parent;
    readDisposition(reader, nth(reader, after, 2), &part);
    parts->data[index] = part;
    PrStringView childPrefix = root ? prefix : section;
    uint32_t number = 1;
    for (uint32_t i = first; isList(reader, i); i = nextOf(reader, i), ++number) {
        char digits[12];
        uint32_t count = 0;
        for (uint32_t n = number; n != 0 || count == 0; n /= 10)
            digits[count++] = char('0' + n % 10);
        char text[12];
        for (uint32_t j = 0; j < count; ++j)
            text[j] = digits[count - 1 - j];
        PrStringView childSection = joinSection(reader->arena, childPrefix, PrStringView(text, count));
        readBody(reader, i, childSection, childPrefix, BodyOf_Part, index, parts, depth + 1);
    }
    parts->data[index].end = parts->count;
}

// Reads a single-part body: its type, parameters, encoding and size, and any type-specific fields.
void readSinglePart(Reader* reader, uint32_t first, PrStringView section, PrStringView prefix, BodyOf of,
        uint32_t parent, RawArray<PrImapBodyPart>* parts, uint32_t depth) {
    bool root = of == BodyOf_Message;
    uint32_t index = parts->count;
    parts->push(PrImapBodyPart{});
    PrImapBodyPart part = {};
    part.section = root ? joinSection(reader->arena, prefix, "1") : section;
    part.parent = parent;
    PrTextBuffer type = {};
    prTextBufferAppend(&type, stringAt(reader, first));
    prTextBufferAppendChar(&type, '/');
    prTextBufferAppend(&type, stringAt(reader, nth(reader, first, 1)));
    part.type = keepLower(reader->arena, prTextBufferView(&type));
    prTextBufferReset(&type);
    PrMimeParameterList* parameters = readParameters(reader, part.type, nth(reader, first, 2));
    part.charset = keep(reader->arena, prMimeParameterListFind(parameters, "charset"));
    PrStringView name = prMimeParameterListFind(parameters, "name");
    if (name.size != 0)
        part.filename = keep(reader->arena, name);
    prMimeParameterListDestroy(parameters);
    PrStringView id = stringAt(reader, nth(reader, first, 3));
    if (!id.isNull()) {
        PrStringView rest = id;
        PrStringView inner = {};
        part.contentId = prMimeHeaderNextMessageId(&rest, &inner) ? inner : prStringTrim(id);
    }
    part.encoding = prMimeTransferEncodingFromName(stringAt(reader, nth(reader, first, 5)));
    part.size = numberAt(reader, nth(reader, first, 6), 0);
    // Extension data follows the type-specific fields: a text part's line count, or a message part's envelope, body and
    // line count.
    bool message = part.type == "message/rfc822" || part.type == "message/global";
    uint32_t extension = nth(reader, first, prStringStartsWith(part.type, "text/") ? 8 : message ? 10 : 7);
    readDisposition(reader, nextOf(reader, extension), &part);
    parts->data[index] = part;
    uint32_t body = nth(reader, first, 8);
    if (message && isList(reader, body) && depth < kMaxBodyDepth)
        readBody(reader, body, {}, part.section, BodyOf_Message, index, parts, depth + 1);
    parts->data[index].end = parts->count;
}

void readBody(Reader* reader, uint32_t index, PrStringView section, PrStringView prefix, BodyOf of, uint32_t parent,
        RawArray<PrImapBodyPart>* parts, uint32_t depth) {
    if (!isList(reader, index) || depth >= kMaxBodyDepth)
        return;
    uint32_t first = valueAt(reader, index).child;
    if (isList(reader, first))
        readMultipart(reader, first, section, prefix, of, parent, parts, depth);
    else if (first != kImapValueNone)
        readSinglePart(reader, first, section, prefix, of, parent, parts, depth);
}

// ---------------------------------------------------------------------------------------------------------------------
// Fetch

// Parses a section name, such as "BODY[1.2]<0>", into `out`. Returns false if `name` is not a section.
bool readSection(PrStringView name, PrImapSection* out) {
    *out = PrImapSection{};
    if (prAsciiEqualsFold(name, "RFC822")) {
        out->section = "";
        return true;
    }
    if (prAsciiEqualsFold(name, "RFC822.HEADER") || prAsciiEqualsFold(name, "RFC822.TEXT")) {
        out->section = prStringFrom(name, 7);
        return true;
    }
    bool binary = prAsciiStartsWithFold(name, "BINARY[");
    if (!binary && !prAsciiStartsWithFold(name, "BODY["))
        return false;
    size_t open = binary ? 6 : 4;
    size_t close = prStringFindByte(name, ']');
    if (close == name.size)
        return false;
    out->binary = binary;
    out->section = prStringSlice(name, open + 1, close - open - 1);
    if (close + 2 < name.size && name.data[close + 1] == '<') {
        uint32_t origin = 0;
        for (size_t i = close + 2; i < name.size && prAsciiIsDigit(name.data[i]); ++i)
            origin = origin * 10 + uint32_t(name.data[i] - '0');
        out->origin = origin;
    }
    return true;
}

bool readFetch(Reader* reader, uint32_t sequence, uint32_t list, PrImapFetch* out) {
    if (!isList(reader, list))
        return false;
    *out = PrImapFetch{};
    out->sequence = sequence;
    uint32_t sectionCount = 0;
    for (uint32_t i = valueAt(reader, list).child; i != kImapValueNone; i = nextOf(reader, nextOf(reader, i)))
        ++sectionCount;
    PrImapSection* sections = sectionCount != 0 ? reader->arena->alloc<PrImapSection>(sectionCount) : nullptr;
    RawArray<PrImapBodyPart> parts = {};
    for (uint32_t i = valueAt(reader, list).child; i != kImapValueNone; i = nextOf(reader, nextOf(reader, i))) {
        PrStringView name = astringAt(reader, i);
        uint32_t value = nextOf(reader, i);
        if (value == kImapValueNone)
            break;
        PrImapSection section = {};
        if (prAsciiEqualsFold(name, "UID")) {
            out->items |= PrImapFetchItem_Uid;
            out->uid = uint32_t(numberAt(reader, value, 0));
        } else if (prAsciiEqualsFold(name, "FLAGS")) {
            out->items |= PrImapFetchItem_Flags;
            out->flags = collectAtoms(reader, isList(reader, value) ? valueAt(reader, value).child : kImapValueNone,
                &out->flagCount);
        } else if (prAsciiEqualsFold(name, "INTERNALDATE")) {
            if (prImapDateTimeParse(stringAt(reader, value), &out->internalDate))
                out->items |= PrImapFetchItem_InternalDate;
        } else if (prAsciiEqualsFold(name, "RFC822.SIZE")) {
            out->items |= PrImapFetchItem_Size;
            out->size = numberAt(reader, value, 0);
        } else if (prAsciiEqualsFold(name, "MODSEQ")) {
            out->items |= PrImapFetchItem_Modseq;
            out->modseq = isList(reader, value) ? numberAt(reader, valueAt(reader, value).child, 0) : 0;
        } else if (prAsciiEqualsFold(name, "ENVELOPE")) {
            out->items |= PrImapFetchItem_Envelope;
            readEnvelope(reader, value, &out->envelope);
        } else if (prAsciiEqualsFold(name, "BODYSTRUCTURE") || (prAsciiEqualsFold(name, "BODY") && isList(reader, value))) {
            out->items |= PrImapFetchItem_BodyStructure;
            parts.clear();
            readBody(reader, value, {}, {}, BodyOf_Message, kPrImapPartNone, &parts, 0);
            out->parts = parts.count != 0 ? reader->arena->copy(parts.data, parts.count) : nullptr;
            out->partCount = parts.count;
        } else if (prAsciiEqualsFold(name, "X-GM-MSGID")) {
            out->items |= PrImapFetchItem_GmailMessageId;
            out->gmailMessageId = numberAt(reader, value, 0);
        } else if (prAsciiEqualsFold(name, "PREVIEW")) {
            out->items |= PrImapFetchItem_Preview;
            out->preview = stringAt(reader, value);
        } else if (readSection(name, &section)) {
            section.bytes = valueAt(reader, value).kind == ImapValueKind_Nil ? PrStringView{} : stringAt(reader, value);
            sections[out->sectionCount++] = section;
        }
    }
    parts.reset();
    out->sections = out->sectionCount != 0 ? sections : nullptr;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Other responses

bool readList(Reader* reader, uint32_t first, PrImapMailbox* out) {
    if (!isList(reader, first))
        return false;
    out->attributes = collectAtoms(reader, valueAt(reader, first).child, &out->attributeCount);
    PrStringView delimiter = stringAt(reader, nextOf(reader, first));
    out->delimiter = delimiter.size != 0 ? delimiter.data[0] : '\0';
    out->name = astringAt(reader, nth(reader, first, 2));
    return !out->name.isNull();
}

bool readMailboxStatus(Reader* reader, uint32_t first, PrImapMailboxStatus* out) {
    out->mailbox = astringAt(reader, first);
    uint32_t list = nextOf(reader, first);
    if (out->mailbox.isNull() || !isList(reader, list))
        return false;
    for (uint32_t i = valueAt(reader, list).child; i != kImapValueNone; i = nextOf(reader, nextOf(reader, i))) {
        PrStringView name = astringAt(reader, i);
        uint64_t number = numberAt(reader, nextOf(reader, i), 0);
        if (prAsciiEqualsFold(name, "MESSAGES")) {
            out->items |= PrImapStatusItem_Messages;
            out->messages = uint32_t(number);
        } else if (prAsciiEqualsFold(name, "UIDNEXT")) {
            out->items |= PrImapStatusItem_UidNext;
            out->uidNext = uint32_t(number);
        } else if (prAsciiEqualsFold(name, "UIDVALIDITY")) {
            out->items |= PrImapStatusItem_UidValidity;
            out->uidValidity = uint32_t(number);
        } else if (prAsciiEqualsFold(name, "UNSEEN")) {
            out->items |= PrImapStatusItem_Unseen;
            out->unseen = uint32_t(number);
        } else if (prAsciiEqualsFold(name, "DELETED")) {
            out->items |= PrImapStatusItem_Deleted;
            out->deleted = uint32_t(number);
        } else if (prAsciiEqualsFold(name, "SIZE")) {
            out->items |= PrImapStatusItem_Size;
            out->size = number;
        } else if (prAsciiEqualsFold(name, "HIGHESTMODSEQ")) {
            out->items |= PrImapStatusItem_HighestModseq;
            out->highestModseq = number;
        }
    }
    return true;
}

void readSearch(Reader* reader, uint32_t first, PrImapSearch* out) {
    uint32_t at = first;
    if (isList(reader, at)) {
        uint32_t correlator = valueAt(reader, at).child;
        if (prAsciiEqualsFold(astringAt(reader, correlator), "TAG"))
            out->tag = astringAt(reader, nextOf(reader, correlator));
        at = nextOf(reader, at);
    }
    if (prAsciiEqualsFold(astringAt(reader, at), "UID")) {
        out->uid = true;
        at = nextOf(reader, at);
    }
    for (; at != kImapValueNone; at = nextOf(reader, nextOf(reader, at))) {
        PrStringView name = astringAt(reader, at);
        uint32_t value = nextOf(reader, at);
        if (prAsciiEqualsFold(name, "MIN")) {
            out->results |= PrImapSearchResult_Min;
            out->min = uint32_t(numberAt(reader, value, 0));
        } else if (prAsciiEqualsFold(name, "MAX")) {
            out->results |= PrImapSearchResult_Max;
            out->max = uint32_t(numberAt(reader, value, 0));
        } else if (prAsciiEqualsFold(name, "ALL")) {
            out->results |= PrImapSearchResult_All;
            out->all = astringAt(reader, value);
        } else if (prAsciiEqualsFold(name, "COUNT")) {
            out->results |= PrImapSearchResult_Count;
            out->count = uint32_t(numberAt(reader, value, 0));
        } else if (prAsciiEqualsFold(name, "MODSEQ")) {
            out->results |= PrImapSearchResult_Modseq;
            out->modseq = numberAt(reader, value, 0);
        }
    }
}

// Reads an IMAP4rev1 SEARCH response, space-separated numbers optionally followed by a MODSEQ, as an ESEARCH response
// whose `all` set holds the numbers.
void readOldSearch(Reader* reader, PrStringView text, PrImapSearch* out) {
    *out = PrImapSearch{};
    out->results = PrImapSearchResult_All;
    PrTextBuffer all = {};
    PrStringView rest = text;
    while (!rest.isEmpty()) {
        size_t end = prStringFindByte(rest, ' ');
        PrStringView word = prStringHead(rest, end);
        rest = end < rest.size ? prStringFrom(rest, end + 1) : PrStringView{};
        if (prAsciiEqualsFold(word, "(MODSEQ")) {
            PrStringView number = prStringTrimEndByte(prStringHead(rest, prStringFindByte(rest, ')')), ')');
            uint64_t modseq = 0;
            if (prU64Parse(number.data, number.size, &modseq, 10)) {
                out->results |= PrImapSearchResult_Modseq;
                out->modseq = modseq;
            }
            break;
        }
        if (word.isEmpty())
            continue;
        if (prTextBufferView(&all).size != 0)
            prTextBufferAppendChar(&all, ',');
        prTextBufferAppend(&all, word);
    }
    out->all = keep(reader->arena, prTextBufferView(&all));
    prTextBufferReset(&all);
}

// Returns the first word of `text`, up to a space, and sets `*rest` to the text after it and the space.
PrStringView firstWord(PrStringView text, PrStringView* rest) {
    size_t end = prStringFindByte(text, ' ');
    *rest = end < text.size ? prStringFrom(text, end + 1) : prStringFrom(text, text.size);
    return prStringHead(text, end);
}

bool isStatusName(PrStringView name) {
    return prAsciiEqualsFold(name, "OK") || prAsciiEqualsFold(name, "NO") || prAsciiEqualsFold(name, "BAD") ||
        prAsciiEqualsFold(name, "PREAUTH") || prAsciiEqualsFold(name, "BYE");
}

bool readUntagged(Reader* reader, PrStringView text, PrImapResponse* out) {
    PrStringView rest = {};
    PrStringView word = firstWord(text, &rest);
    uint32_t number = 0;
    bool numbered = word.size != 0 && word.size <= 10;
    for (char c : word)
        numbered = numbered && prAsciiIsDigit(c);
    uint64_t wide = 0;
    for (char c : numbered ? word : PrStringView{})
        wide = wide * 10 + uint64_t(c - '0');
    // A number past what 32 bits hold names no message, so the response is read as unnumbered.
    numbered = numbered && wide <= UINT32_MAX;
    if (numbered) {
        number = uint32_t(wide);
        word = firstWord(rest, &rest);
    }
    out->name = keep(reader->arena, word);
    prAsciiUpperText(const_cast<char*>(out->name.data), out->name.size);
    PrStringView name = out->name;
    if (!numbered && isStatusName(name)) {
        out->kind = PrImapResponseKind_Status;
        return imapReadStatus(text, reader->arena, &out->status);
    }
    if (!numbered && (name == "CAPABILITY" || name == "ENABLED")) {
        out->kind = name == "CAPABILITY" ? PrImapResponseKind_Capability : PrImapResponseKind_Enabled;
        out->atoms = splitWords(reader->arena, rest, &out->atomCount);
        return true;
    }
    if (!numbered && name == "SEARCH") {
        out->kind = PrImapResponseKind_Search;
        readOldSearch(reader, rest, &out->search);
        return true;
    }
    if (numbered && (name == "EXISTS" || name == "EXPUNGE")) {
        out->kind = name == "EXISTS" ? PrImapResponseKind_Exists : PrImapResponseKind_Expunge;
        out->number = number;
        return true;
    }
    bool known = (!numbered && (name == "FLAGS" || name == "LIST" || name == "STATUS" || name == "VANISHED" ||
        name == "ESEARCH")) || (numbered && name == "FETCH");
    if (!known) {
        out->kind = PrImapResponseKind_Other;
        return true;
    }
    uint32_t first = kImapValueNone;
    if (!imapParseValues(rest, reader->arena, &reader->values, &first))
        return false;
    if (name == "FLAGS") {
        out->kind = PrImapResponseKind_Flags;
        out->atoms = collectAtoms(reader, isList(reader, first) ? valueAt(reader, first).child : kImapValueNone,
            &out->atomCount);
        return true;
    }
    if (name == "LIST") {
        out->kind = PrImapResponseKind_List;
        return readList(reader, first, &out->mailbox);
    }
    if (name == "STATUS") {
        out->kind = PrImapResponseKind_MailboxStatus;
        return readMailboxStatus(reader, first, &out->mailboxStatus);
    }
    if (name == "VANISHED") {
        out->kind = PrImapResponseKind_Vanished;
        uint32_t set = first;
        if (isList(reader, first)) {
            out->vanished.earlier = prAsciiEqualsFold(astringAt(reader, valueAt(reader, first).child), "EARLIER");
            set = nextOf(reader, first);
        }
        out->vanished.uids = stringAt(reader, set);
        return !out->vanished.uids.isNull();
    }
    if (name == "ESEARCH") {
        out->kind = PrImapResponseKind_Search;
        readSearch(reader, first, &out->search);
        return true;
    }
    out->kind = PrImapResponseKind_Fetch;
    return readFetch(reader, number, first, &out->fetch);
}

} // namespace

bool imapSplitLine(PrStringView response, ImapLine* out) {
    PrStringView line = response;
    if (line.size != 0 && line.data[line.size - 1] == '\n')
        line = prStringHead(line, line.size - 1);
    if (line.size != 0 && line.data[line.size - 1] == '\r')
        line = prStringHead(line, line.size - 1);
    if (prStringStartsWith(line, "+")) {
        *out = ImapLine{.kind = ImapLineKind_Continuation, .tag = "+", .rest = prStringFrom(line, line.size > 1 ? 2 : 1)};
        return true;
    }
    size_t space = prStringFindByte(line, ' ');
    if (space == 0 || space == line.size)
        return false;
    PrStringView tag = prStringHead(line, space);
    *out = ImapLine{
        .kind = ImapLineKind(tag == "*" ? ImapLineKind_Untagged : ImapLineKind_Tagged),
        .tag = tag,
        .rest = prStringFrom(line, space + 1),
    };
    return true;
}

bool imapReadStatus(PrStringView text, Arena* arena, PrImapStatusResponse* out) {
    PrStringView rest = {};
    PrStringView word = firstWord(text, &rest);
    *out = PrImapStatusResponse{};
    if (prAsciiEqualsFold(word, "OK"))
        out->status = PrImapStatus_Ok;
    else if (prAsciiEqualsFold(word, "NO"))
        out->status = PrImapStatus_No;
    else if (prAsciiEqualsFold(word, "BAD"))
        out->status = PrImapStatus_Bad;
    else if (prAsciiEqualsFold(word, "PREAUTH"))
        out->status = PrImapStatus_Preauth;
    else if (prAsciiEqualsFold(word, "BYE"))
        out->status = PrImapStatus_Bye;
    else
        return false;
    out->code.name = "";
    if (prStringStartsWith(rest, "[")) {
        size_t close = prStringFindByte(rest, ']');
        PrStringView code = prStringSlice(rest, 1, (close < rest.size ? close : rest.size) - 1);
        PrStringView arguments = {};
        out->code.name = keep(arena, firstWord(code, &arguments));
        prAsciiUpperText(const_cast<char*>(out->code.name.data), out->code.name.size);
        out->code.text = arguments;
        out->code.atoms = splitWords(arena, arguments, &out->code.atomCount);
        if (out->code.atomCount != 0) {
            ImapValue number = {.kind = ImapValueKind_Atom, .text = out->code.atoms[0], .child = 0, .next = 0};
            out->code.number = imapNumber(number, 0);
        }
        rest = close < rest.size ? prStringFrom(rest, close + 1) : prStringFrom(rest, rest.size);
        if (prStringStartsWith(rest, " "))
            rest = prStringFrom(rest, 1);
    }
    out->text = rest;
    return true;
}

bool imapReadResponse(PrStringView text, Arena* arena, PrImapResponse* out) {
    *out = PrImapResponse{};
    Reader reader = {.arena = arena, .values = {}};
    bool read = readUntagged(&reader, text, out);
    reader.values.reset();
    return read;
}

} // namespace pr_impl
