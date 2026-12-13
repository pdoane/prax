// Tests DNS messages: the queries that resolvers write, and the records they parse from answers.

#include "pr/array.h"

#include "dns/backends/shared/src/dns_shared_message.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

// Returns a copy of `bytes`.
Array<uint8_t> copyOf(PrByteView bytes) {
    Array<uint8_t> out;
    out.append(bytes);
    return out;
}

// Returns the bytes of `text`, a message written with C escape sequences.
Array<uint8_t> bytesOf(PrStringView text) {
    return copyOf(PrByteView{reinterpret_cast<const uint8_t*>(text.data), text.size});
}

void appendU16(Array<uint8_t>* message, uint16_t value) {
    message->push(uint8_t(value >> 8));
    message->push(uint8_t(value));
}

// Returns the start of an answer to query 1 for the records of `type` at `question`, a name in wire form, with
// `answers` records to follow.
Array<uint8_t> answerTo(PrByteView question, PrDnsType type, uint16_t answers) {
    Array<uint8_t> message;
    appendU16(&message, 1);
    appendU16(&message, 0x8180);
    appendU16(&message, 1);
    appendU16(&message, answers);
    appendU16(&message, 0);
    appendU16(&message, 0);
    message.append(question);
    appendU16(&message, type);
    appendU16(&message, 1);
    return message;
}

// Appends a record of `type` at `owner`, a name in wire form, with the data `data`.
void appendRecord(Array<uint8_t>* message, PrByteView owner, PrDnsType type, PrByteView data) {
    message->append(owner);
    appendU16(message, type);
    appendU16(message, 1);
    appendU16(message, 0);
    appendU16(message, 60);
    appendU16(message, uint16_t(data.size));
    message->append(data);
}

PrByteView viewOf(const Array<uint8_t>& bytes) {
    return PrByteView{bytes.data(), bytes.count()};
}

// Returns a name in wire form of three labels of 63 bytes and one of `last` bytes.
Array<uint8_t> longName(uint8_t last) {
    Array<uint8_t> name;
    for (uint32_t i = 0; i < 4; ++i) {
        uint8_t size = i < 3 ? 63 : last;
        name.push(size);
        for (uint8_t j = 0; j < size; ++j)
            name.push('a');
    }
    name.push(0);
    return name;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an absolute name is written for a system resolver, with its backslashes and unprintable bytes escaped") {
    char out[kDnsAbsoluteName];
    REQUIRE(dnsNameAbsolute("Example.com", out));
    CHECK(PrStringView(out) == "Example.com.");
    REQUIRE(dnsNameAbsolute(PrStringView("a\0b\\c d.example.com.", 20), out));
    CHECK(PrStringView(out) == "a\\000b\\092c\\032d.example.com.");
    CHECK_FALSE(dnsNameAbsolute("a..b", out));
}

TEST_CASE("a query's message asks one question, with recursion desired") {
    RawArray<uint8_t> message;
    REQUIRE(dnsMessageQuery("Example.com.", PrDnsType_Txt, 0x1234, &message));
    Array<uint8_t> expected = bytesOf(PrStringView{
        "\x12\x34\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00" "\x07" "Example\x03" "com\x00" "\x00\x10\x00\x01", 29,
    });
    CHECK(copyOf(PrByteView{message.data, message.count}) == expected);
    CHECK_FALSE(dnsMessageQuery("a..b", PrDnsType_A, 0, &message));
    CHECK(message.count == 0);
    message.reset();
}

TEST_CASE("an answer's records are read with their names written out, and a CNAME that led to them") {
    // A CNAME from www.example.com to host.example.com, written as a `host` label followed by a compression pointer,
    // and an A record for that host.
    Array<uint8_t> message = bytesOf(PrStringView{
        "\x00\x07\x81\x80\x00\x01\x00\x02\x00\x00\x00\x00" "\x03www\x07" "example\x03" "com\x00\x00\x01\x00\x01"
            "\xc0\x0c\x00\x05\x00\x01\x00\x00\x01\x2c\x00\x07\x04" "HOST\xc0\x10"
            "\x04" "host\xc0\x10\x00\x01\x00\x01\x00\x00\x00\x3c\x00\x04\x0a\x00\x00\x01", 73,
    });
    DnsReply answer{};
    dnsMessageRead(PrByteView{message.data(), message.count()}, "WWW.example.com", PrDnsType_A, 7, &answer);
    REQUIRE(answer.error == PrDnsError_None);
    REQUIRE(answer.records.count == 2);
    const PrDnsRecord& cname = answer.records.data[0];
    CHECK(cname.name == "www.example.com");
    CHECK(cname.type == PrDnsType_Cname);
    CHECK(cname.ttl == 300);
    CHECK(copyOf(cname.data) == bytesOf(PrStringView{"\x04HOST\x07" "example\x03" "com\x00", 18}));
    const PrDnsRecord& address = answer.records.data[1];
    CHECK(address.name == "host.example.com");
    CHECK(address.type == PrDnsType_A);
    CHECK(copyOf(address.data) == bytesOf(PrStringView{"\x0a\x00\x00\x01", 4}));
    answer.reset();
}

TEST_CASE("an answer to another question, a code of failure, or a loop of pointers is no answer") {
    Array<uint8_t> nxdomain = bytesOf(PrStringView{
        "\x00\x01\x81\x83\x00\x01\x00\x00\x00\x00\x00\x00\x01" "a\x00\x00\x10\x00\x01", 19,
    });
    DnsReply answer{};
    dnsMessageRead(PrByteView{nxdomain.data(), nxdomain.count()}, "a", PrDnsType_Txt, 1, &answer);
    CHECK(answer.error == PrDnsError_NoName);
    dnsMessageRead(PrByteView{nxdomain.data(), nxdomain.count()}, "b", PrDnsType_Txt, 1, &answer);
    CHECK(answer.error == PrDnsError_Malformed);
    dnsMessageRead(PrByteView{nxdomain.data(), nxdomain.count()}, "a", PrDnsType_Txt, 2, &answer);
    CHECK(answer.error == PrDnsError_Malformed);
    Array<uint8_t> refused = nxdomain;
    refused[3] = 0x85;
    dnsMessageRead(PrByteView{refused.data(), refused.count()}, "a", PrDnsType_Txt, 1, &answer);
    CHECK(answer.error == PrDnsError_Server);
    // A record whose name is a compression pointer to itself.
    Array<uint8_t> loop = bytesOf(PrStringView{
        "\x00\x01\x81\x80\x00\x01\x00\x01\x00\x00\x00\x00\x01" "a\x00\x00\x10\x00\x01"
            "\xc0\x13\x00\x10\x00\x01\x00\x00\x00\x01\x00\x02\x01" "x", 33,
    });
    dnsMessageRead(PrByteView{loop.data(), loop.count()}, "a", PrDnsType_Txt, 1, &answer);
    CHECK(answer.error == PrDnsError_Malformed);
    CHECK(answer.records.count == 0);
    answer.reset();
}

TEST_CASE("a name of 255 bytes in wire form is read, and a longer one is no answer") {
    Array<uint8_t> longest = longName(61);
    REQUIRE(longest.count() == 255);
    Array<uint8_t> tooLong = longName(62);
    PrByteView txt = PrByteView{reinterpret_cast<const uint8_t*>("\x01x"), 2};
    DnsReply answer{};
    const Array<uint8_t>* owners[] = {&longest, &tooLong};
    for (const Array<uint8_t>* owner : owners) {
        Array<uint8_t> message = answerTo(viewOf(longest), PrDnsType_Txt, 1);
        appendRecord(&message, viewOf(*owner), PrDnsType_Txt, txt);
        uint32_t at = 0;
        PrTextBuffer name{};
        for (uint32_t i = 0; i < 4; ++i) {
            prTextBufferAppendSeparated(&name, ".", PrStringView{
                reinterpret_cast<const char*>(longest.data() + at + 1),
                longest[at],
            });
            at += 1 + longest[at];
        }
        dnsMessageRead(viewOf(message), prTextBufferView(&name), PrDnsType_Txt, 1, &answer);
        prTextBufferReset(&name);
        if (owner == &longest) {
            CHECK(answer.error == PrDnsError_None);
            CHECK(answer.records.count == 1);
        } else {
            CHECK(answer.error == PrDnsError_Malformed);
        }
    }
    answer.reset();
}

TEST_CASE("a name with a label that holds a dot is never taken for the name its text spells") {
    // A CNAME from a.example to the two labels `b.c` and `example`, and an A record at the three labels `b`, `c` and
    // `example`, whose text is the same.
    Array<uint8_t> question = bytesOf(PrStringView{"\x01" "a\x07" "example\x00", 11});
    Array<uint8_t> target = bytesOf(PrStringView{"\x03" "b.c\x07" "example\x00", 13});
    Array<uint8_t> other = bytesOf(PrStringView{"\x01" "b\x01" "c\x07" "example\x00", 13});
    Array<uint8_t> message = answerTo(viewOf(question), PrDnsType_A, 2);
    appendRecord(&message, viewOf(question), PrDnsType_Cname, viewOf(target));
    appendRecord(&message, viewOf(other), PrDnsType_A, PrByteView{reinterpret_cast<const uint8_t*>("\x0a\0\0\x01"), 4});
    DnsReply answer{};
    dnsMessageRead(viewOf(message), "a.example", PrDnsType_A, 1, &answer);
    REQUIRE(answer.error == PrDnsError_None);
    REQUIRE(answer.records.count == 1);
    CHECK(answer.records.data[0].type == PrDnsType_Cname);

    // Nor is a record at such a name, or an answer to a question about one.
    Array<uint8_t> dotted = answerTo(viewOf(target), PrDnsType_A, 0);
    dnsMessageRead(viewOf(dotted), "b.c.example", PrDnsType_A, 1, &answer);
    CHECK(answer.error == PrDnsError_Malformed);
    Array<uint8_t> stray = answerTo(viewOf(other), PrDnsType_A, 1);
    appendRecord(&stray, viewOf(target), PrDnsType_A, PrByteView{reinterpret_cast<const uint8_t*>("\x0a\0\0\x01"), 4});
    dnsMessageRead(viewOf(stray), "b.c.example", PrDnsType_A, 1, &answer);
    CHECK(answer.error == PrDnsError_None);
    CHECK(answer.records.count == 0);
    answer.reset();
}

TEST_CASE("a name in presentation form reads without its escapes, unless a label holds a dot") {
    PrTextBuffer name{};
    CHECK(dnsNamePresentationRead("Mail.Example.COM.", &name));
    CHECK(prTextBufferView(&name) == "mail.example.com");
    prTextBufferClear(&name);
    CHECK(dnsNamePresentationRead("a\\092b\\066\\ c.example", &name));
    CHECK(prTextBufferView(&name) == "a\\bb c.example");
    prTextBufferClear(&name);
    CHECK(dnsNamePresentationRead(".", &name));
    CHECK(prTextBufferView(&name) == ".");
    prTextBufferClear(&name);
    CHECK_FALSE(dnsNamePresentationRead("b\\.c.example.", &name));
    prTextBufferClear(&name);
    CHECK_FALSE(dnsNamePresentationRead("b\\046c.example.", &name));
    prTextBufferClear(&name);
    CHECK_FALSE(dnsNamePresentationRead("a..b", &name));
    prTextBufferClear(&name);
    CHECK_FALSE(dnsNamePresentationRead("a\\25", &name));
    prTextBufferClear(&name);
    CHECK_FALSE(dnsNamePresentationRead("a\\256", &name));
    prTextBufferReset(&name);
}
