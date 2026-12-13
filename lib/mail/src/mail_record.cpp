// The keys and records of a mail store's database (mail_record.h).

#include "mail/src/mail_record.h"

#include "pr/mem.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/string_ops.h"
#include "pr/time.h"

namespace pr_impl {

PrByteView mailBytesView(const MailBytes& bytes) {
    return PrByteView{bytes.data, bytes.count};
}

PrStringView mailBytesText(const MailBytes& bytes) {
    return prStringFromBytes(mailBytesView(bytes));
}

void mailBytesSet(MailBytes& out, PrByteView bytes) {
    out.clear();
    mailAppend(out, bytes);
}

bool mailStartsWith(PrByteView bytes, PrByteView prefix) {
    return bytes.size >= prefix.size && (prefix.size == 0 || prMemEquals(bytes.data, prefix.data, prefix.size));
}

void mailNamesSort(PrStringView* names, uint32_t count) {
    sortItems(Span<PrStringView>(names, count), [](PrStringView a, PrStringView b) { return prStringCompare(a, b) < 0; });
}

bool mailNamesContain(const PrStringView* sorted, uint32_t count, PrStringView name) {
    uint32_t low = 0, high = count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        int order = prStringCompare(sorted[middle], name);
        if (order == 0)
            return true;
        if (order < 0)
            low = middle + 1;
        else
            high = middle;
    }
    return false;
}

void mailAppend(MailBytes& out, PrByteView bytes) {
    PR_ASSERT(bytes.size <= 0xffffffffu - out.count);
    if (bytes.size != 0)
        out.append(bytes.data, uint32_t(bytes.size));
}

void mailAppendU16(MailBytes& out, uint16_t value) {
    out.push(uint8_t(value >> 8));
    out.push(uint8_t(value));
}

void mailAppendU32(MailBytes& out, uint32_t value) {
    uint8_t bytes[4];
    prMemWriteBeU32(bytes, value);
    mailAppend(out, PrByteView{bytes, 4});
}

void mailAppendU64(MailBytes& out, uint64_t value) {
    uint8_t bytes[8];
    prMemWriteBeU64(bytes, value);
    mailAppend(out, PrByteView{bytes, 8});
}

void mailAppendVarint(MailBytes& out, uint64_t value) {
    while (value >= 0x80) {
        out.push(uint8_t(value | 0x80));
        value >>= 7;
    }
    out.push(uint8_t(value));
}

void mailAppendString(MailBytes& out, PrStringView text) {
    mailAppendVarint(out, text.size);
    mailAppend(out, prStringBytes(text));
}

PrByteView mailReadBytes(MailReader& reader, size_t size) {
    if (reader.failed || reader.rest.size < size) {
        reader.failed = true;
        return PrByteView{};
    }
    PrByteView bytes{reader.rest.data, size};
    reader.rest.data += size;
    reader.rest.size -= size;
    return bytes;
}

uint8_t mailReadU8(MailReader& reader) {
    PrByteView bytes = mailReadBytes(reader, 1);
    return bytes.size == 1 ? bytes.data[0] : 0;
}

uint32_t mailReadU32(MailReader& reader) {
    PrByteView bytes = mailReadBytes(reader, 4);
    return bytes.size == 4 ? prMemReadBeU32(bytes.data) : 0;
}

uint64_t mailReadU64(MailReader& reader) {
    PrByteView bytes = mailReadBytes(reader, 8);
    return bytes.size == 8 ? prMemReadBeU64(bytes.data) : 0;
}

uint64_t mailReadVarint(MailReader& reader) {
    uint64_t value = 0;
    for (uint32_t shift = 0; shift < 64 && !reader.failed; shift += 7) {
        uint8_t byte = mailReadU8(reader);
        value |= uint64_t(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0)
            return value;
    }
    reader.failed = true;
    return 0;
}

PrStringView mailReadString(MailReader& reader) {
    uint64_t size = mailReadVarint(reader);
    return prStringFromBytes(mailReadBytes(reader, size_t(size)));
}

void mailKindKey(MailBytes& out, uint32_t account, uint8_t kind) {
    out.clear();
    mailAppendU32(out, account);
    out.push(kind);
}

void mailAccountPrefix(MailBytes& out, uint32_t account) {
    out.clear();
    mailAppendU32(out, account);
}

void mailFolderKey(MailBytes& out, uint32_t account, uint8_t kind, PrStringView folder) {
    mailKindKey(out, account, kind);
    bool fits = mailFolderNameFits(folder);
    if (kind == kMailKeyFolder) {
        if (fits)
            mailAppend(out, prStringBytes(folder));
        else
            out.push(0xff);
        return;
    }
    mailAppendU16(out, fits ? uint16_t(folder.size) : uint16_t(0xffff));
    if (fits)
        mailAppend(out, prStringBytes(folder));
}

void mailMessageKey(MailBytes& out, uint32_t account, uint8_t kind, PrStringView folder, uint32_t uid) {
    mailFolderKey(out, account, kind, folder);
    mailAppendU32(out, uid);
}

void mailDateKey(MailBytes& out, uint32_t account, PrStringView folder, const PrDateTime& date, uint32_t uid) {
    mailFolderKey(out, account, kMailKeyDate, folder);
    uint64_t ticks = date.month != 0 ? prDateTimeToSystem(date).ticks : 0;
    mailAppendU64(out, ~ticks);
    mailAppendU32(out, ~uid);
}

void mailContentKey(MailBytes& out, uint32_t account, uint64_t message) {
    mailKindKey(out, account, kMailKeyContent);
    mailAppendU64(out, message);
}

void mailReferenceKey(MailBytes& out, uint32_t account, uint64_t message, const PrStringView* PR_NULLABLE folder,
        uint32_t uid) {
    mailKindKey(out, account, kMailKeyReference);
    mailAppendU64(out, message);
    if (folder == nullptr)
        return;
    bool fits = mailFolderNameFits(*folder);
    mailAppendU16(out, fits ? uint16_t(folder->size) : uint16_t(0xffff));
    if (fits)
        mailAppend(out, prStringBytes(*folder));
    mailAppendU32(out, uid);
}

uint8_t mailKeyKind(PrByteView key) {
    return key.size >= kMailKeyHead ? key.data[kMailKeyHead - 1] : 0;
}

PrByteView mailKeyRest(PrByteView key) {
    return key.size >= kMailKeyHead ? PrByteView{key.data + kMailKeyHead, key.size - kMailKeyHead} : PrByteView{};
}

uint32_t mailKeyUid(PrByteView key) {
    if (key.size < kMailKeyHead + 4)
        return 0;
    uint32_t value = prMemReadBeU32(key.data + key.size - 4);
    return mailKeyKind(key) == kMailKeyDate ? ~value : value;
}

void mailEncodeFolder(MailBytes& out, const MailFolderRecord& folder) {
    out.clear();
    out.push(kMailVersion);
    mailAppendString(out, folder.label);
    out.push(uint8_t(folder.delimiter));
    out.push(folder.role);
    out.push(uint8_t((folder.selectable ? 1 : 0) | (folder.kept ? 2 : 0)));
    mailAppendVarint(out, folder.messages);
    mailAppendVarint(out, folder.unseen);
    mailAppendVarint(out, folder.uidValidity);
    mailAppendVarint(out, folder.uidNext);
    mailAppendVarint(out, folder.highestModseq);
}

bool mailDecodeFolder(PrByteView bytes, MailFolderRecord* out) {
    MailReader reader{bytes, false};
    *out = MailFolderRecord{};
    if (mailReadU8(reader) != kMailVersion)
        return false;
    out->label = mailReadString(reader);
    out->delimiter = char(mailReadU8(reader));
    out->role = mailReadU8(reader);
    uint8_t bits = mailReadU8(reader);
    out->selectable = (bits & 1) != 0;
    out->kept = (bits & 2) != 0;
    out->messages = uint32_t(mailReadVarint(reader));
    out->unseen = uint32_t(mailReadVarint(reader));
    out->uidValidity = uint32_t(mailReadVarint(reader));
    out->uidNext = uint32_t(mailReadVarint(reader));
    out->highestModseq = mailReadVarint(reader);
    return !reader.failed;
}

void mailEncodeSummary(MailBytes& out, const MailSummaryRecord& summary) {
    out.clear();
    out.push(kMailVersion);
    mailAppendVarint(out, summary.message);
    uint64_t ticks = summary.date.month != 0 ? prDateTimeToSystem(summary.date).ticks : 0;
    mailAppendU64(out, ticks);
    mailAppendU32(out, uint32_t(summary.date.offset));
    mailAppendVarint(out, summary.size);
    mailAppendString(out, summary.fromName);
    mailAppendString(out, summary.fromAddress);
    mailAppendString(out, summary.subject);
    const PrStringView fields[] = {
        summary.from, summary.sender, summary.replyTo, summary.to, summary.cc, summary.bcc, summary.messageId,
        summary.inReplyTo,
    };
    for (PrStringView field : fields)
        mailAppendString(out, field);
}

bool mailDecodeSummary(PrByteView bytes, MailSummaryRecord* out) {
    MailReader reader{bytes, false};
    *out = MailSummaryRecord{};
    if (mailReadU8(reader) != kMailVersion)
        return false;
    out->message = mailReadVarint(reader);
    uint64_t ticks = mailReadU64(reader);
    int32_t offset = int32_t(mailReadU32(reader));
    if (ticks != 0)
        out->date = prDateTimeFromSystem(PrTimeSystem{ticks}, offset);
    out->size = mailReadVarint(reader);
    out->fromName = mailReadString(reader);
    out->fromAddress = mailReadString(reader);
    out->subject = mailReadString(reader);
    PrStringView* fields[] = {
        &out->from, &out->sender, &out->replyTo, &out->to, &out->cc, &out->bcc, &out->messageId, &out->inReplyTo,
    };
    for (PrStringView* field : fields)
        *field = mailReadString(reader);
    return !reader.failed;
}

void mailEncodeFlags(MailBytes& out, PrMailFlags flags) {
    out.clear();
    mailAppendVarint(out, flags);
}

bool mailDecodeFlags(PrByteView bytes, PrMailFlags* flags) {
    MailReader reader{bytes, false};
    *flags = PrMailFlags(mailReadVarint(reader));
    return !reader.failed;
}

uint32_t mailUidCount(PrByteView uids) {
    return uint32_t(uids.size / 4);
}

uint32_t mailUidAt(PrByteView uids, uint32_t index) {
    return prMemReadBeU32(uids.data + size_t(index) * 4);
}

void mailAppendUids(MailBytes& out, const uint32_t* uids, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        mailAppendU32(out, uids[i]);
}

void mailEncodeHandoff(MailBytes& out, const MailHandoffRecord& handoff) {
    out.clear();
    out.push(kMailVersion);
    mailAppendString(out, handoff.messageId);
    mailAppendU32(out, handoff.account);
    out.push(handoff.kind);
    mailAppendU64(out, handoff.number);
    out.push(handoff.held ? 1 : 0);
    mailAppendString(out, handoff.reason);
    mailAppendString(out, handoff.from);
    mailAppendVarint(out, handoff.recipientCount);
    mailAppend(out, handoff.recipients);
    mailAppend(out, handoff.bytes);
}

bool mailDecodeHandoff(PrByteView bytes, MailHandoffRecord* out) {
    MailReader reader{bytes, false};
    *out = MailHandoffRecord{};
    if (mailReadU8(reader) != kMailVersion)
        return false;
    out->messageId = mailReadString(reader);
    out->account = mailReadU32(reader);
    out->kind = mailReadU8(reader);
    out->number = mailReadU64(reader);
    uint8_t held = mailReadU8(reader);
    out->held = held != 0;
    out->reason = mailReadString(reader);
    out->from = mailReadString(reader);
    uint64_t count = mailReadVarint(reader);
    // The recipients run to the message, which runs to the end.
    const uint8_t* start = reader.rest.data;
    for (uint64_t i = 0; i < count && !reader.failed; ++i)
        mailReadString(reader);
    if (reader.failed || count > UINT32_MAX || out->kind > PrMailHandoffKind_Sent || held > 1)
        return false;
    out->recipientCount = uint32_t(count);
    out->recipients = PrByteView{start, size_t(reader.rest.data - start)};
    out->bytes = reader.rest;
    return true;
}

void mailAppendRecipients(MailBytes& out, const PrStringView* PR_NULLABLE recipients, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        mailAppendString(out, recipients[i]);
}

void mailHandoffKey(MailBytes& out, PrStringView messageId) {
    mailKindKey(out, 0, kMailKeyHandoff);
    mailAppend(out, prStringBytes(messageId));
}

PrStringView mailBareMessageId(PrStringView id) {
    id = prStringTrim(id);
    if (id.size >= 2 && id.data[0] == '<' && id.data[id.size - 1] == '>')
        id = prStringSlice(id, 1, id.size - 2);
    return id;
}

void mailWithoutField(PrByteView bytes, PrStringView name, MailBytes& out) {
    out.clear();
    PrStringView text = prStringFromBytes(bytes);
    bool dropping = false;
    size_t at = 0;
    while (at < text.size) {
        size_t end = at + prStringFindByte(prStringFrom(text, at), '\n');
        size_t next = end < text.size ? end + 1 : end;
        PrStringView line = prStringTrimEndByte(prStringSlice(text, at, end - at), '\r');
        // The header ends at its first empty line, and the body is kept as it is.
        if (line.isEmpty())
            break;
        bool continues = line.data[0] == ' ' || line.data[0] == '\t';
        if (!continues) {
            size_t colon = prStringFindByte(line, ':');
            dropping = colon != line.size && prAsciiEqualsFold(prStringTrimEnd(prStringHead(line, colon)), name);
        }
        if (!dropping)
            mailAppend(out, prStringBytes(prStringSlice(text, at, next - at)));
        at = next;
    }
    mailAppend(out, prStringBytes(prStringFrom(text, at)));
}

PrStringView mailHeaderField(PrByteView bytes, PrStringView name) {
    PrStringView text = prStringFromBytes(bytes);
    for (size_t at = 0; at < text.size;) {
        size_t end = at + prStringFindByte(prStringFrom(text, at), '\n');
        PrStringView line = prStringTrimEndByte(prStringSlice(text, at, end - at), '\r');
        if (line.isEmpty())
            break;
        at = end + 1;
        // A line that starts with whitespace continues the field before it, and names no field of its own.
        if (line.data[0] == ' ' || line.data[0] == '\t')
            continue;
        size_t colon = prStringFindByte(line, ':');
        if (colon == line.size || !prAsciiEqualsFold(prStringTrimEnd(prStringHead(line, colon)), name))
            continue;
        PrStringView value = prStringTrim(prStringFrom(line, colon + 1));
        // A field folded right after its name, as some writers fold an identifier, has its value on the next line.
        if (value.isEmpty() && at < text.size && (text.data[at] == ' ' || text.data[at] == '\t')) {
            size_t next = at + prStringFindByte(prStringFrom(text, at), '\n');
            value = prStringTrim(prStringTrimEndByte(prStringSlice(text, at, next - at), '\r'));
        }
        return value;
    }
    return {};
}

} // namespace pr_impl
