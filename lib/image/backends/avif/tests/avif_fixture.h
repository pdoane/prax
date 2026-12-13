// The files of the AVIF codec's tests and its stress test: ISOBMFF boxes, and an AVIF of items, properties and
// references, which the builder writes.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/span.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using Bytes = Array<uint8_t>;

// Appends `value` as two bytes, the most significant first, as every number of a box is.
inline void put16(Bytes& out, uint32_t value) {
    out.push(uint8_t(value >> 8));
    out.push(uint8_t(value));
}

// Appends `value` as four bytes, the most significant first.
inline void put32(Bytes& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push(uint8_t(value >> shift));
}

// Appends the four characters of a box's or an item's type.
inline void putType(Bytes& out, const char* code) {
    out.append(reinterpret_cast<const uint8_t*>(code), 4);
}

// Appends `text` and its terminating zero.
inline void putText(Bytes& out, const char* text) {
    while (*text != 0)
        out.push(uint8_t(*text++));
    out.push(0);
}

// Returns `parts`, one after another.
inline Bytes cat(Span<const Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts)
        out.append(part.span());
    return out;
}

// Returns a box of type `code` around `payload`.
inline Bytes box(const char* code, const Bytes& payload) {
    Bytes out;
    put32(out, uint32_t(8 + payload.count()));
    putType(out, code);
    out.append(payload.span());
    return out;
}

// Returns a full box of type `code`, whose `version` and `flags` precede `fields`.
inline Bytes fullBox(const char* code, uint8_t version, uint32_t flags, const Bytes& fields) {
    Bytes out;
    put32(out, uint32_t(version) << 24 | flags);
    out.append(fields.span());
    return box(code, out);
}

// The essential bit of an association with a property.
inline constexpr uint32_t kEssential = 0x80;

// An item of the file that the builder writes, whose data go in the idat box, in one extent, or split in two.
struct Item {
    uint32_t id;
    const char* type;
    Bytes data;
    Array<uint32_t> properties;     // indices of the builder's properties, from one, with kEssential
    bool split = false;
};

// A reference of `type` from one item to others.
struct Reference {
    const char* type;
    uint32_t from;
    Array<uint32_t> to;
};

// Writes an AVIF of items, properties and references.
struct Builder {
    Array<Item> items;
    Array<Bytes> properties;
    Array<Reference> references;
    uint32_t primary = 1;
    const char* brand = "avif";

    // Adds a property and returns its index, from one.
    uint32_t property(const Bytes& bytes) {
        properties.push(bytes);
        return properties.count();
    }

    // Adds an item of `type` with `data` and the properties `associations`.
    void item(uint32_t id, const char* type, PrByteView data, Span<const uint32_t> associations) {
        Item added = {.id = id, .type = type};
        added.data.append(data);
        added.properties.append(associations);
        items.push(added);
    }

    void reference(const char* type, uint32_t from, Span<const uint32_t> to) {
        Reference added = {.type = type, .from = from};
        added.to.append(to);
        references.push(added);
    }

    Bytes file() const {
        Bytes ftyp;
        putType(ftyp, brand);
        put32(ftyp, 0);
        putType(ftyp, "mif1");
        putType(ftyp, "miaf");
        Bytes hdlr(4);
        putType(hdlr, "pict");
        hdlr.append(Bytes(12).span());
        putText(hdlr, "");
        Bytes pitm;
        put16(pitm, primary);
        Bytes infos;
        put16(infos, items.count());
        Bytes iloc({0x44, 0x40});
        put16(iloc, items.count());
        Bytes idat;
        Bytes ipma;
        put32(ipma, items.count());
        for (const Item& item : items) {
            Bytes infe;
            put16(infe, item.id);
            put16(infe, 0);
            putType(infe, item.type);
            putText(infe, "");
            infos.append(fullBox("infe", 2, 0, infe).span());
            put16(iloc, item.id);
            put16(iloc, 1);
            put16(iloc, 0);
            put32(iloc, 0);
            const uint32_t first = item.split ? item.data.count() / 2 : item.data.count();
            put16(iloc, item.split ? 2 : 1);
            put32(iloc, idat.count());
            put32(iloc, first);
            if (item.split) {
                put32(iloc, idat.count() + first);
                put32(iloc, item.data.count() - first);
            }
            idat.append(item.data.span());
            put16(ipma, item.id);
            ipma.push(uint8_t(item.properties.count()));
            for (uint32_t property : item.properties)
                ipma.push(uint8_t(property));
        }
        Bytes iref;
        for (const Reference& reference : references) {
            Bytes entry;
            put16(entry, reference.from);
            put16(entry, reference.to.count());
            for (uint32_t to : reference.to)
                put16(entry, to);
            iref.append(box(reference.type, entry).span());
        }
        Bytes ipco;
        for (const Bytes& property : properties)
            ipco.append(property.span());
        const Bytes iprp[] = {box("ipco", ipco), fullBox("ipma", 0, 0, ipma)};
        const Bytes children[] = {
            fullBox("hdlr", 0, 0, hdlr),
            fullBox("pitm", 0, 0, pitm),
            fullBox("iinf", 0, 0, infos),
            fullBox("iloc", 1, 0, iloc),
            fullBox("iref", 0, 0, iref),
            box("iprp", cat(iprp)),
            box("idat", idat),
        };
        const Bytes parts[] = {box("ftyp", ftyp), fullBox("meta", 0, 0, cat(children))};
        return cat(parts);
    }
};

// The ispe property of an image of `width` by `height`.
inline Bytes ispe(uint32_t width, uint32_t height) {
    Bytes fields;
    put32(fields, width);
    put32(fields, height);
    return fullBox("ispe", 0, 0, fields);
}

// The av1C record of an 8-bit 4:2:0 sequence of profile 0, without configuration OBUs (AV1-ISOBMFF 2.3.3).
inline Bytes av1C(bool tenBit = false) {
    return box("av1C", Bytes({0x81, 0x00, uint8_t(tenBit ? 0x4c : 0x0c), 0x00}));
}

// The colr property of the nclx code points, with the full range flag.
inline Bytes nclx(uint16_t primaries, uint16_t transfer, uint16_t matrix, bool fullRange) {
    Bytes fields;
    putType(fields, "nclx");
    put16(fields, primaries);
    put16(fields, transfer);
    put16(fields, matrix);
    fields.push(fullRange ? 0x80 : 0);
    return box("colr", fields);
}

// The auxC property of an alpha image.
inline Bytes auxC() {
    Bytes fields;
    putText(fields, "urn:mpeg:mpegB:cicp:systems:auxiliary:alpha");
    return fullBox("auxC", 0, 0, fields);
}

// The clap property of a clean aperture of `width` by `height`, whose center is `horizontal` and `vertical`, over
// `denominator`, from the picture's center.
inline Bytes clap(uint32_t width, uint32_t height, int32_t horizontal, int32_t vertical, uint32_t denominator) {
    Bytes fields;
    const uint32_t values[] = {width, 1, height, 1, uint32_t(horizontal), denominator, uint32_t(vertical), denominator};
    for (uint32_t value : values)
        put32(fields, value);
    return box("clap", fields);
}

// The data of a grid item of `rows` by `columns` tiles, whose output is `width` by `height`.
inline Bytes grid(uint32_t rows, uint32_t columns, uint32_t width, uint32_t height) {
    Bytes data({0, 0, uint8_t(rows - 1), uint8_t(columns - 1)});
    put16(data, width);
    put16(data, height);
    return data;
}

// The bytes of `bytes`.
inline PrByteView view(Span<const uint8_t> bytes) {
    return PrByteView{bytes.data(), bytes.count()};
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
