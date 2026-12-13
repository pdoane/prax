// IP addresses: their text forms, and whether they are on the public internet.

#include "pr/net_address.h"

#include "pr/ascii.h"
#include "pr/mem.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

// Parses dotted-decimal `text` into the four bytes at `out`. Each part is a decimal number of at most 255, without a
// leading zero, which some systems read as octal.
bool parseIpv4(PrStringView text, uint8_t out[4]) {
    uint32_t part = 0;
    size_t at = 0;
    for (; part < 4; ++part) {
        if (part != 0) {
            if (at == text.size || text.data[at] != '.')
                return false;
            ++at;
        }
        size_t start = at;
        uint32_t value = 0;
        while (at < text.size && prAsciiIsDigit(text.data[at]) && at - start < 3)
            value = value * 10 + uint32_t(text.data[at++] - '0');
        if (at == start || value > 255 || (text.data[start] == '0' && at - start > 1))
            return false;
        out[part] = uint8_t(value);
    }
    return at == text.size;
}

int hexValue(char c) {
    if (prAsciiIsDigit(c))
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// Parses IPv6 `text` (RFC 4291 section 2.2) into the sixteen bytes at `out`: groups of up to four hexadecimal digits,
// one `::` for a run of zero groups, and an IPv4 address in dotted-decimal for the last two groups.
bool parseIpv6(PrStringView text, uint8_t out[16]) {
    uint16_t groups[8] = {};
    uint32_t count = 0;
    int32_t gap = -1;               // the group that `::` stands at
    size_t at = 0;
    if (text.size >= 2 && text.data[0] == ':' && text.data[1] == ':') {
        gap = 0;
        at = 2;
    } else if (text.size != 0 && text.data[0] == ':') {
        return false;
    }
    while (at < text.size) {
        if (count == 8)
            return false;
        size_t start = at;
        uint32_t value = 0;
        while (at < text.size && hexValue(text.data[at]) >= 0 && at - start < 4)
            value = value * 16 + uint32_t(hexValue(text.data[at++]));
        if (at < text.size && text.data[at] == '.') {
            // The IPv4 address that ends the text, as two groups.
            uint8_t ipv4[4];
            if (count > 6 || !parseIpv4(prStringFrom(text, start), ipv4))
                return false;
            groups[count++] = uint16_t(ipv4[0] << 8 | ipv4[1]);
            groups[count++] = uint16_t(ipv4[2] << 8 | ipv4[3]);
            at = text.size;
            break;
        }
        if (at == start)
            return false;
        groups[count++] = uint16_t(value);
        if (at == text.size)
            break;
        if (text.data[at] != ':')
            return false;
        ++at;
        if (at < text.size && text.data[at] == ':') {
            if (gap >= 0)
                return false;
            gap = int32_t(count);
            ++at;
        } else if (at == text.size) {
            return false;
        }
    }
    if (gap < 0 ? count != 8 : count == 8)
        return false;
    uint16_t expanded[8] = {};
    if (gap < 0) {
        prMemCopy(expanded, groups, sizeof(groups));
    } else {
        uint32_t tail = count - uint32_t(gap);
        prMemCopy(expanded, groups, uint32_t(gap) * sizeof(uint16_t));
        prMemCopy(expanded + 8 - tail, groups + gap, tail * sizeof(uint16_t));
    }
    for (uint32_t i = 0; i < 8; ++i) {
        out[i * 2] = uint8_t(expanded[i] >> 8);
        out[i * 2 + 1] = uint8_t(expanded[i]);
    }
    return true;
}

// Returns true if the IPv4 address `a` is on the public internet: in none of the special-purpose blocks of the IANA
// registry (RFC 6890) that are local, private, shared, reserved, for documentation or not unicast.
bool isPublicIpv4(const uint8_t a[4]) {
    if (a[0] == 0 || a[0] == 10 || a[0] == 127 || a[0] >= 224)
        return false;                                           // this network, private, loopback, multicast, reserved
    if (a[0] == 100 && (a[1] & 0xc0) == 64)
        return false;                                           // shared address space, 100.64.0.0/10
    if (a[0] == 169 && a[1] == 254)
        return false;                                           // link-local
    if (a[0] == 172 && (a[1] & 0xf0) == 16)
        return false;                                           // private, 172.16.0.0/12
    if (a[0] == 192 && a[1] == 168)
        return false;                                           // private
    if (a[0] == 192 && a[1] == 0 && (a[2] == 0 || a[2] == 2))
        return false;                                           // IETF protocol assignments, TEST-NET-1
    if (a[0] == 198 && (a[1] & 0xfe) == 18)
        return false;                                           // benchmarking, 198.18.0.0/15
    if ((a[0] == 198 && a[1] == 51 && a[2] == 100) || (a[0] == 203 && a[1] == 0 && a[2] == 113))
        return false;                                           // TEST-NET-2 and TEST-NET-3
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prNetAddressParse(PrStringView text, PrNetAddress* out) {
    *out = PrNetAddress{};
    if (prStringFindByte(text, ':') != text.size) {
        out->ipv6 = true;
        return parseIpv6(text, out->bytes);
    }
    return parseIpv4(text, out->bytes);
}

void prNetAddressFormat(const PrNetAddress* address, PrTextBuffer* out) {
    const uint8_t* b = address->bytes;
    if (!address->ipv6) {
        for (uint32_t i = 0; i < 4; ++i) {
            if (i != 0)
                prTextBufferAppendChar(out, '.');
            prTextBufferAppendU64(out, b[i], 10);
        }
        return;
    }
    // RFC 5952: lowercase hexadecimal without leading zeros, and `::` for the longest run of two or more zero groups,
    // the first of the longest.
    uint16_t groups[8];
    for (uint32_t i = 0; i < 8; ++i)
        groups[i] = uint16_t(b[i * 2] << 8 | b[i * 2 + 1]);
    uint32_t bestStart = 8, bestLength = 1;
    for (uint32_t i = 0; i < 8;) {
        uint32_t length = 0;
        while (i + length < 8 && groups[i + length] == 0)
            ++length;
        if (length > bestLength) {
            bestStart = i;
            bestLength = length;
        }
        i += length != 0 ? length : 1;
    }
    for (uint32_t i = 0; i < 8; ++i) {
        if (i == bestStart) {
            prTextBufferAppend(out, "::");
            i += bestLength - 1;
            continue;
        }
        if (i != 0 && i != bestStart + bestLength)
            prTextBufferAppendChar(out, ':');
        prTextBufferAppendU64(out, groups[i], 16);
    }
}

bool prNetAddressIsPublic(const PrNetAddress* address) {
    const uint8_t* b = address->bytes;
    if (!address->ipv6)
        return isPublicIpv4(b);
    constexpr uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    constexpr uint8_t kNat64[12] = {0, 0x64, 0xff, 0x9b, 0, 0, 0, 0, 0, 0, 0, 0};
    // An IPv4 address that the IPv6 one carries reaches that address: mapped (RFC 4291 section 2.5.5.2), by NAT64 (RFC
    // 6052), or by 6to4 (RFC 3056).
    if (prMemEquals(b, kMapped, 12) || prMemEquals(b, kNat64, 12))
        return isPublicIpv4(b + 12);
    if (b[0] == 0x20 && b[1] == 0x02)
        return isPublicIpv4(b + 2);
    // Global unicast (2000::/3) alone is public, less the IETF protocol assignments (2001::/23), as Teredo, and the
    // documentation block (2001:db8::/32).
    if ((b[0] & 0xe0) != 0x20)
        return false;
    if (b[0] == 0x20 && b[1] == 0x01 && (b[2] & 0xfe) == 0)
        return false;
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0d && b[3] == 0xb8)
        return false;
    return true;
}
