// DNS messages: building the queries that resolvers send, and parsing the records of the answers they receive.

#include "dns/backends/shared/src/dns_shared_message.h"

#include "pr/ascii.h"
#include "pr/mem.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

// The record types besides those of pr/dns.h whose data holds domain names, which are expanded too (RFC 1035 section
// 3.3).
constexpr PrDnsType kDnsTypeNs = 2;
constexpr PrDnsType kDnsTypeSoa = 6;
constexpr PrDnsType kDnsTypePtr = 12;
constexpr PrDnsType kDnsTypeMx = 15;

constexpr size_t kHeaderBytes = 12;
constexpr uint16_t kClassIn = 1;

// The most compression pointers that one name may follow, which stops pointer loops.
constexpr uint32_t kMaxJumps = 64;

// Response codes (RFC 1035 section 4.1.1).
constexpr uint8_t kNoError = 0;
constexpr uint8_t kNameError = 3;

uint16_t readU16(const uint8_t* at) {
    return uint16_t((at[0] << 8) | at[1]);
}

uint32_t readU32(const uint8_t* at) {
    return (uint32_t(at[0]) << 24) | (uint32_t(at[1]) << 16) | (uint32_t(at[2]) << 8) | at[3];
}

void writeU16(RawArray<uint8_t>* out, uint16_t value) {
    out->push(uint8_t(value >> 8));
    out->push(uint8_t(value));
}

// How a name read from a message is written as text.
enum : uint8_t {
    NameText_Written,       // the text names it
    NameText_Inexpressible, // a label holds a dot, which the text cannot tell from a separator (RFC 2181 section 11)
};
typedef uint8_t NameText;

// Reads the name at `*at` in `message`, following compression pointers (RFC 1035 section 4.1.4), and advances `*at`
// past it. If `wire` is not null, writes the expanded wire form to it. If `text` is not null, writes the name in
// lowercase without a final dot to it, and sets `*written` to whether the text names it. Returns false if the name runs
// past the message, loops, or is longer than 255 bytes.
bool readName(PrByteView message, size_t* at, RawArray<uint8_t>* PR_NULLABLE wire, PrTextBuffer* PR_NULLABLE text,
        NameText* PR_NULLABLE written = nullptr) {
    if (written != nullptr)
        *written = NameText_Written;
    size_t position = *at;
    bool jumped = false;
    uint32_t jumps = 0;
    size_t length = 0;
    bool first = true;
    for (;;) {
        if (position >= message.size)
            return false;
        uint8_t label = message.data[position];
        if ((label & 0xc0) == 0xc0) {
            if (position + 1 >= message.size || ++jumps > kMaxJumps)
                return false;
            if (!jumped)
                *at = position + 2;
            jumped = true;
            position = size_t((label & 0x3f) << 8) | message.data[position + 1];
            continue;
        }
        if ((label & 0xc0) != 0 || position + 1 + label > message.size)
            return false;
        if (label == 0) {
            if (!jumped)
                *at = position + 1;
            if (wire != nullptr)
                wire->push(0);
            if (text != nullptr && first)
                prTextBufferAppendChar(text, '.');
            return true;
        }
        // The labels with their length bytes, and the root's zero byte.
        length += label + 1;
        if (length + 1 > 255)
            return false;
        const uint8_t* bytes = message.data + position + 1;
        if (wire != nullptr) {
            wire->push(label);
            wire->append(bytes, label);
        }
        if (text != nullptr) {
            if (!first)
                prTextBufferAppendChar(text, '.');
            for (uint8_t i = 0; i < label; ++i)
                prTextBufferAppendChar(text, prAsciiLower(char(bytes[i])));
            if (written != nullptr && prMemFind(reinterpret_cast<const char*>(bytes), '.', label) != nullptr)
                *written = NameText_Inexpressible;
        }
        first = false;
        position += 1 + label;
    }
}

// Returns true if `text` and `name` are the same domain name, ignoring case and a final dot.
bool sameName(PrStringView text, PrStringView name) {
    if (name.size > 1 && name.data[name.size - 1] == '.')
        --name.size;
    return prAsciiEqualsFold(text, name);
}

} // namespace

void dnsReplyChain(const DnsReply& all, PrStringView name, PrDnsType type, DnsReply* out) {
    PrTextBuffer at{};
    prTextBufferAppend(&at, name);
    // Each CNAME is followed at most once, so a loop of them ends.
    for (uint32_t step = 0; step < all.records.count && type != PrDnsType_Cname; ++step) {
        const PrDnsRecord* alias = nullptr;
        for (const PrDnsRecord& record : all.records) {
            if (record.type == PrDnsType_Cname && sameName(record.name, prTextBufferView(&at))) {
                alias = &record;
                break;
            }
        }
        if (alias == nullptr)
            break;
        out->add(alias->name, alias->type, alias->ttl, alias->data);
        size_t field = 0;
        prTextBufferClear(&at);
        NameText written = NameText_Written;
        if (!readName(alias->data, &field, nullptr, &at, &written) || written != NameText_Written) {
            prTextBufferReset(&at);
            return;
        }
    }
    for (const PrDnsRecord& record : all.records) {
        if (record.type == type && sameName(record.name, prTextBufferView(&at)))
            out->add(record.name, record.type, record.ttl, record.data);
    }
    prTextBufferReset(&at);
}

void DnsReply::add(PrStringView name, PrDnsType type, uint32_t ttl, PrByteView data) {
    starts.push(bytes.count);
    bytes.append(reinterpret_cast<const uint8_t*>(name.data), uint32_t(name.size));
    starts.push(bytes.count);
    bytes.append(data.data, uint32_t(data.size));
    // The views are pointed into the bytes when the answer is finished. Until then, they hold only sizes.
    records.push(PrDnsRecord{
        .name = PrStringView{nullptr, name.size},
        .type = type,
        .ttl = ttl,
        .data = PrByteView{nullptr, data.size},
    });
}

void DnsReply::finish() {
    for (uint32_t i = 0; i < records.count; ++i) {
        PrDnsRecord& record = records.data[i];
        record.name.data = reinterpret_cast<const char*>(bytes.data + starts.data[i * 2]);
        record.data.data = bytes.data + starts.data[i * 2 + 1];
    }
}

PrDnsAnswer DnsReply::view() const {
    return PrDnsAnswer{.error = error, .records = records.data, .recordCount = records.count};
}

void DnsReply::reset() {
    records.reset();
    starts.reset();
    bytes.reset();
}

bool dnsNameWrite(PrStringView name, RawArray<uint8_t>* out) {
    if (!prDnsNameIsValid(name))
        return false;
    if (name.data[name.size - 1] == '.')
        --name.size;
    size_t start = 0;
    for (size_t i = 0; i <= name.size; ++i) {
        if (i != name.size && name.data[i] != '.')
            continue;
        out->push(uint8_t(i - start));
        out->append(reinterpret_cast<const uint8_t*>(name.data + start), uint32_t(i - start));
        start = i + 1;
    }
    out->push(0);
    return true;
}

bool dnsNamePresentationRead(PrStringView presentation, PrTextBuffer* out) {
    if (presentation == ".") {
        prTextBufferAppendChar(out, '.');
        return true;
    }
    size_t label = 0;
    for (size_t i = 0; i < presentation.size; ++i) {
        char c = presentation.data[i];
        if (c == '.') {
            // A separator ends a label, which is never empty, and the final dot ends the name.
            if (label == 0)
                return false;
            if (i + 1 == presentation.size)
                break;
            prTextBufferAppendChar(out, '.');
            label = 0;
            continue;
        }
        uint32_t byte = uint8_t(c);
        if (c == '\\') {
            // \DDD is the byte with decimal value DDD, and \X is X itself (RFC 1035 section 5.1).
            if (++i == presentation.size)
                return false;
            byte = uint8_t(presentation.data[i]);
            if (prAsciiIsDigit(char(byte))) {
                if (i + 2 >= presentation.size || !prAsciiIsDigit(presentation.data[i + 1]) ||
                        !prAsciiIsDigit(presentation.data[i + 2]))
                    return false;
                byte = (byte - '0') * 100 + uint32_t(presentation.data[i + 1] - '0') * 10 +
                    uint32_t(presentation.data[i + 2] - '0');
                i += 2;
                if (byte > 255)
                    return false;
            }
            // An escaped dot is a byte of a label, which the text cannot tell from a separator.
            if (byte == '.')
                return false;
        }
        prTextBufferAppendChar(out, prAsciiLower(char(byte)));
        ++label;
    }
    return label != 0;
}

bool dnsNameAbsolute(PrStringView name, char (&out)[kDnsAbsoluteName]) {
    out[0] = 0;
    if (!prDnsNameIsValid(name))
        return false;
    if (name.data[name.size - 1] == '.')
        --name.size;
    size_t at = 0;
    for (char c : name) {
        uint8_t byte = uint8_t(c);
        if (byte != '\\' && byte > ' ' && byte < 0x7f) {
            out[at++] = c;
            continue;
        }
        out[at++] = '\\';
        out[at++] = char('0' + byte / 100);
        out[at++] = char('0' + byte / 10 % 10);
        out[at++] = char('0' + byte % 10);
    }
    out[at++] = '.';
    out[at] = 0;
    return true;
}

bool dnsMessageQuery(PrStringView name, PrDnsType type, uint16_t id, RawArray<uint8_t>* out) {
    out->clear();
    writeU16(out, id);
    writeU16(out, 0x0100);      // flags: standard query, recursion desired
    writeU16(out, 1);           // question count: one
    writeU16(out, 0);
    writeU16(out, 0);
    writeU16(out, 0);
    if (!dnsNameWrite(name, out)) {
        out->clear();
        return false;
    }
    writeU16(out, type);
    writeU16(out, kClassIn);
    return true;
}

void dnsMessageRead(PrByteView message, PrStringView name, PrDnsType type, uint16_t id, DnsReply* out) {
    out->reset();
    out->error = PrDnsError_Malformed;
    if (message.size < kHeaderBytes)
        return;
    const uint8_t* header = message.data;
    uint16_t flags = readU16(header + 2);
    if (readU16(header) != id || (flags & 0x8000) == 0 || readU16(header + 4) != 1)
        return;
    // The answer must be for the question that was asked.
    size_t at = kHeaderBytes;
    PrTextBuffer text{};
    NameText written = NameText_Written;
    if (!readName(message, &at, nullptr, &text, &written) || written != NameText_Written || at + 4 > message.size ||
            !sameName(prTextBufferView(&text), name) || readU16(message.data + at) != type) {
        prTextBufferReset(&text);
        return;
    }
    at += 4;
    uint8_t code = flags & 0xf;
    if (code == kNameError) {
        out->error = PrDnsError_NoName;
    } else if (code != kNoError) {
        out->error = PrDnsError_Server;
    } else {
        out->error = PrDnsError_None;
        uint16_t answers = readU16(header + 6);
        RawArray<uint8_t> data;
        DnsReply all{};
        for (uint16_t i = 0; i < answers && out->error == PrDnsError_None; ++i) {
            prTextBufferClear(&text);
            if (!readName(message, &at, nullptr, &text, &written) || at + 10 > message.size) {
                out->error = PrDnsError_Malformed;
                break;
            }
            PrDnsType recordType = readU16(message.data + at);
            uint16_t recordClass = readU16(message.data + at + 2);
            // A TTL with its top bit set is read as zero (RFC 2181 section 8).
            uint32_t ttl = readU32(message.data + at + 4);
            if ((ttl & 0x80000000u) != 0)
                ttl = 0;
            size_t length = readU16(message.data + at + 8);
            at += 10;
            size_t end = at + length;
            if (end > message.size) {
                out->error = PrDnsError_Malformed;
                break;
            }
            // A record at a name that text cannot express is about no name that the chain reaches.
            if (recordClass != kClassIn || (recordType != type && recordType != PrDnsType_Cname) ||
                    written != NameText_Written) {
                at = end;
                continue;
            }
            // Expand the domain names in the record's data, and copy the rest unchanged.
            data.clear();
            size_t field = at;
            bool read = true;
            if (recordType == PrDnsType_Cname || recordType == kDnsTypeNs || recordType == kDnsTypePtr) {
                read = readName(message, &field, &data, nullptr) && field == end;
            } else if (recordType == kDnsTypeMx) {
                read = length > 2;
                if (read) {
                    data.append(message.data + at, 2);
                    field += 2;
                    read = readName(message, &field, &data, nullptr) && field == end;
                }
            } else if (recordType == kDnsTypeSoa) {
                // The primary server's name and the administrator's mailbox, then five 32-bit numbers.
                read = readName(message, &field, &data, nullptr) && readName(message, &field, &data, nullptr) &&
                    end - field == 20;
                if (read)
                    data.append(message.data + field, 20);
            } else if (recordType == PrDnsType_Srv) {
                read = length > 6;
                if (read) {
                    data.append(message.data + at, 6);
                    field += 6;
                    read = readName(message, &field, &data, nullptr) && field == end;
                }
            } else {
                data.append(message.data + at, uint32_t(length));
            }
            if (!read) {
                out->error = PrDnsError_Malformed;
                break;
            }
            all.add(prTextBufferView(&text), recordType, ttl, PrByteView{data.data, data.count});
            at = end;
        }
        data.reset();
        all.finish();
        if (out->error == PrDnsError_None)
            dnsReplyChain(all, name, type, out);
        all.reset();
    }
    prTextBufferReset(&text);
    if (out->error == PrDnsError_Malformed)
        out->reset();
    out->finish();
}

} // namespace pr_impl
