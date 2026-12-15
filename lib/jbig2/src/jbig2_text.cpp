// JBIG2's symbol dictionaries (T.88, 6.5 and 7.4.2) and text regions (6.4 and 7.4.3), which place their symbols.

#include "jbig2/src/jbig2_text.h"

#include "pr/alloc.h"
#include "pr/mem.h"

#include "jbig2/src/jbig2_generic.h"

namespace pr_impl {

namespace {

// The contexts of one arithmetic integer decoding procedure, such as IADH.
struct IntegerContexts {
    PrCodingMqContext contexts[512];
};

// Decodes an integer (T.88, A.2). Returns false for the out-of-band value.
bool decodeArithmeticInteger(PrCodingMqDecoder& decoder, IntegerContexts& contexts, int32_t* value) {
    uint32_t previous = 1;
    auto bit = [&]() {
        const uint32_t decoded = prCodingMqDecode(&decoder, &contexts.contexts[previous]);
        previous = previous < 256 ? (previous << 1) | decoded : (((previous << 1) | decoded) & 511) | 256;
        return decoded;
    };
    const uint32_t sign = bit();
    // The prefix chooses the number of bits that follow and the offset that they add to.
    static constexpr uint32_t kBits[] = {2, 4, 6, 8, 12, 32};
    static constexpr uint32_t kOffsets[] = {0, 4, 20, 84, 340, 4436};
    uint32_t range = 0;
    while (range < 5 && bit() == 1)
        ++range;
    uint32_t magnitude = 0;
    for (uint32_t i = 0; i < kBits[range]; ++i)
        magnitude = magnitude << 1 | bit();
    magnitude += kOffsets[range];
    if (sign != 0 && magnitude == 0)
        return false;
    *value = sign != 0 ? -int32_t(magnitude) : int32_t(magnitude);
    return true;
}

// Decodes a symbol ID of `length` bits with the 2^length contexts of IAID (T.88, A.3).
uint32_t decodeSymbolId(PrCodingMqDecoder& decoder, PrCodingMqContext* contexts, uint32_t length) {
    uint32_t previous = 1;
    for (uint32_t i = 0; i < length; ++i)
        previous = previous << 1 | prCodingMqDecode(&decoder, &contexts[previous]);
    return previous - (1u << length);
}

// The contexts of the arithmetic integer decoders of a text region, which a symbol dictionary shares with the text
// regions of its aggregates (T.88, 6.5.8.2.1), and those of the symbol dictionary itself.
struct TextIntegers {
    IntegerContexts dt, fs, ds, it, ri, rdw, rdh, rdx, rdy;
    IntegerContexts dh, dw, ex, ai;
};

// How a text region is coded: arithmetically, with `mq`, `integers`, the symbol ID contexts and the refinement
// contexts, or with Huffman tables from `bits`, whose refinements code arithmetically in bytes of their own.
struct TextCoder {
    PrCodingMqDecoder* PR_NULLABLE mq;
    TextIntegers* PR_NULLABLE integers;
    PrCodingMqContext* PR_NULLABLE ids;
    PrCodingMqContext* PR_NULLABLE refinement;
    Jbig2Bits* PR_NULLABLE bits;
};

// The reference corners of symbols (T.88, 7.4.3.1.1).
enum {
    RefCorner_BottomLeft,
    RefCorner_TopLeft,
    RefCorner_BottomRight,
    RefCorner_TopRight,
};
typedef uint8_t RefCorner;

// The parameters of the text region decoding procedure (T.88, Table 9).
struct TextParams {
    bool huffman;
    bool refine;
    uint32_t logStrips;
    RefCorner referenceCorner;
    bool transposed;
    Jbig2Combination combination;
    uint32_t defaultPixel;
    int32_t dsOffset;
    uint8_t refinementTemplate;
    int8_t refinementAdaptive[4];
    uint32_t instances;
    const Jbig2Bitmap* symbols;
    uint32_t symbolCount;
    uint32_t symbolCodeLength;

    // The Huffman tables, and the symbol IDs' table, which is null for IDs of `symbolCodeLength` bits.
    const Jbig2HuffmanTable* PR_NULLABLE fs;
    const Jbig2HuffmanTable* PR_NULLABLE ds;
    const Jbig2HuffmanTable* PR_NULLABLE dt;
    const Jbig2HuffmanTable* PR_NULLABLE rdw;
    const Jbig2HuffmanTable* PR_NULLABLE rdh;
    const Jbig2HuffmanTable* PR_NULLABLE rdx;
    const Jbig2HuffmanTable* PR_NULLABLE rdy;
    const Jbig2HuffmanTable* PR_NULLABLE rsize;
    const Jbig2HuffmanTable* PR_NULLABLE symbolCodes;
};

// Returns ceil(log2(count)), the bits of a symbol ID among `count` symbols.
uint32_t codeLength(uint64_t count) {
    uint32_t length = 0;
    while ((uint64_t(1) << length) < count)
        ++length;
    return length;
}

// Decodes an integer arithmetically with `contexts`, or with `table`. Returns Ok, NotFound for the out-of-band value,
// or the failure of the Huffman decoding.
PrStatus decodeInteger(TextCoder& coder, IntegerContexts& contexts, const Jbig2HuffmanTable* PR_NULLABLE table, int32_t* value) {
    if (coder.mq != nullptr)
        return decodeArithmeticInteger(*coder.mq, contexts, value) ? PrStatus_Ok : PrStatus_NotFound;
    return jbig2HuffmanDecode(*table, *coder.bits, value);
}

// Decodes an integer that may not be the out-of-band value.
PrStatus decodeValue(TextCoder& coder, IntegerContexts& contexts, const Jbig2HuffmanTable* PR_NULLABLE table, int32_t* value) {
    const PrStatus status = decodeInteger(coder, contexts, table, value);
    return status == PrStatus_NotFound ? PrStatus_InvalidData : status;
}

// Decodes a refinement of `reference` of `width` × `height` into `*out`, offset by (dx, dy), arithmetically: with the
// coder's decoder, or for Huffman coding, from the `size` bytes that follow the next byte boundary, which it moves
// past.
PrStatus decodeRefinement(Jbig2Context& context, TextCoder& coder, const Jbig2Bitmap& reference, int64_t width,
        int64_t height, int32_t dx, int32_t dy, uint8_t refinementTemplate, const int8_t* adaptive, int32_t size,
        Jbig2Bitmap* out) {
    if (width < 0 || height < 0 || width > INT32_MAX || height > INT32_MAX)
        return PrStatus_InvalidData;
    if (!jbig2BitmapCreate(context.budget, uint32_t(width), uint32_t(height), out) ||
            !jbig2BudgetWork(context.budget, uint64_t(width) * uint64_t(height)))
        return PrStatus_Limit;
    Jbig2RefinementParams params{
        .reference = &reference,
        .referenceDx = dx,
        .referenceDy = dy,
        .templateIndex = refinementTemplate,
        .typicalPrediction = false,
    };
    prMemCopy(params.adaptive, adaptive, sizeof(params.adaptive));
    if (coder.mq != nullptr) {
        jbig2RefinementDecode(*coder.mq, coder.refinement, params, *out);
        return PrStatus_Ok;
    }
    jbig2BitsAlign(*coder.bits);
    const PrByteView rest = jbig2BitsRest(*coder.bits);
    if (size < 0 || size_t(size) > rest.size)
        return PrStatus_Truncated;
    PrCodingMqDecoder mq{};
    prCodingMqDecoderInit(&mq, PrByteView(rest.data, size_t(size)));
    jbig2RefinementDecode(mq, coder.refinement, params, *out);
    coder.bits->position += uint64_t(size) * 8;
    return PrStatus_Ok;
}

// The text region decoding procedure (T.88, 6.4.5): places the region's symbols in `region`.
PrStatus decodeText(Jbig2Context& context, TextCoder& coder, const TextParams& params, Jbig2Bitmap& region) {
    jbig2BitmapFill(region, params.defaultPixel);
    TextIntegers& integers = *coder.integers;
    const int64_t strips = int64_t(1) << params.logStrips;
    int32_t dt = 0;
    PrStatus status = decodeValue(coder, integers.dt, params.dt, &dt);
    if (status != PrStatus_Ok)
        return status;
    int64_t stripT = -int64_t(dt) * strips;
    int64_t firstS = 0;
    uint32_t instances = 0;
    while (instances < params.instances) {
        status = decodeValue(coder, integers.dt, params.dt, &dt);
        if (status != PrStatus_Ok)
            return status;
        stripT += int64_t(dt) * strips;
        int64_t currentS = 0;
        for (bool first = true;; first = false) {
            int32_t delta = 0;
            if (first) {
                status = decodeValue(coder, integers.fs, params.fs, &delta);
                if (status != PrStatus_Ok)
                    return status;
                firstS += delta;
                currentS = firstS;
            } else {
                status = decodeInteger(coder, integers.ds, params.ds, &delta);
                if (status == PrStatus_NotFound)
                    break;
                if (status != PrStatus_Ok)
                    return status;
                currentS += int64_t(delta) + params.dsOffset;
            }
            if (instances == params.instances)
                return PrStatus_InvalidData;
            int32_t currentT = 0;
            if (params.logStrips != 0) {
                if (coder.mq != nullptr)
                    status = decodeValue(coder, integers.it, nullptr, &currentT);
                else
                    currentT = int32_t(jbig2BitsRead(*coder.bits, params.logStrips));
                if (status != PrStatus_Ok)
                    return status;
            }
            const int64_t t = stripT + currentT;
            uint32_t id = 0;
            if (coder.mq != nullptr) {
                id = decodeSymbolId(*coder.mq, coder.ids, params.symbolCodeLength);
            } else if (params.symbolCodes != nullptr) {
                int32_t code = 0;
                status = jbig2HuffmanDecode(*params.symbolCodes, *coder.bits, &code);
                if (status != PrStatus_Ok)
                    return status == PrStatus_NotFound ? PrStatus_InvalidData : status;
                id = uint32_t(code);
            } else {
                id = jbig2BitsRead(*coder.bits, params.symbolCodeLength);
            }
            if (id >= params.symbolCount)
                return PrStatus_InvalidData;
            const Jbig2Bitmap* symbol = &params.symbols[id];
            uint32_t refine = 0;
            if (params.refine) {
                if (coder.mq != nullptr) {
                    int32_t value = 0;
                    status = decodeValue(coder, integers.ri, nullptr, &value);
                    if (status != PrStatus_Ok)
                        return status;
                    refine = value != 0 ? 1 : 0;
                } else {
                    refine = jbig2BitsRead(*coder.bits, 1);
                }
            }
            Jbig2Bitmap refined{};
            if (refine != 0) {
                int32_t rdw = 0;
                int32_t rdh = 0;
                int32_t rdx = 0;
                int32_t rdy = 0;
                int32_t size = 0;
                status = decodeValue(coder, integers.rdw, params.rdw, &rdw);
                if (status == PrStatus_Ok)
                    status = decodeValue(coder, integers.rdh, params.rdh, &rdh);
                if (status == PrStatus_Ok)
                    status = decodeValue(coder, integers.rdx, params.rdx, &rdx);
                if (status == PrStatus_Ok)
                    status = decodeValue(coder, integers.rdy, params.rdy, &rdy);
                if (status == PrStatus_Ok && coder.mq == nullptr)
                    status = decodeValue(coder, integers.rdy, params.rsize, &size);
                if (status == PrStatus_Ok) {
                    status = decodeRefinement(context, coder, *symbol, int64_t(symbol->width) + rdw,
                        int64_t(symbol->height) + rdh, (rdw >> 1) + rdx, (rdh >> 1) + rdy, params.refinementTemplate,
                        params.refinementAdaptive, size, &refined);
                }
                if (status != PrStatus_Ok) {
                    jbig2BitmapReset(context.budget, refined);
                    return status;
                }
                symbol = &refined;
            }
            if (!jbig2BudgetWork(context.budget, uint64_t(symbol->width) * symbol->height + 1)) {
                jbig2BitmapReset(context.budget, refined);
                return PrStatus_Limit;
            }
            // The symbol's reference corner sits at (S, T), or at (T, S) transposed, and S moves past the symbol.
            const int64_t width = symbol->width;
            const int64_t height = symbol->height;
            const bool right = params.referenceCorner == RefCorner_TopRight ||
                params.referenceCorner == RefCorner_BottomRight;
            const bool top =
                params.referenceCorner == RefCorner_TopLeft || params.referenceCorner == RefCorner_TopRight;
            if (!params.transposed && right)
                currentS += width - 1;
            else if (params.transposed && !top)
                currentS += height - 1;
            const int64_t s = currentS;
            const int64_t along = params.transposed ? t : s;
            const int64_t across = params.transposed ? s : t;
            const int64_t x = right ? along - width + 1 : along;
            const int64_t y = top ? across : across - height + 1;
            jbig2BitmapCompose(region, *symbol, x, y, params.combination);
            if (!params.transposed && !right)
                currentS += width - 1;
            else if (params.transposed && top)
                currentS += height - 1;
            jbig2BitmapReset(context.budget, refined);
            ++instances;
        }
    }
    return PrStatus_Ok;
}

// Reads the custom table at `*next` of `references`, or fails.
const Jbig2HuffmanTable* PR_NULLABLE customTable(const Jbig2References& references, uint32_t* next) {
    if (*next >= references.tableCount)
        return nullptr;
    return references.tables[(*next)++];
}

// Builds the symbol ID table of a text region (T.88, 7.4.3.1.7) from `bits` into `*out`.
PrStatus readSymbolCodes(Jbig2Bits& bits, uint32_t symbolCount, Jbig2HuffmanTable* out) {
    Jbig2HuffmanLine runLines[35];
    for (uint32_t i = 0; i < 35; ++i) {
        runLines[i] = Jbig2HuffmanLine{
            .rangeLow = int32_t(i),
            .prefixLength = uint8_t(jbig2BitsRead(bits, 4)),
            .kind = Jbig2LineKind_Range,
        };
    }
    Jbig2HuffmanTable runs{};
    if (bits.overrun || !jbig2HuffmanTableBuild(runLines, 35, &runs)) {
        jbig2HuffmanTableReset(runs);
        return bits.overrun ? PrStatus_Truncated : PrStatus_InvalidData;
    }
    RawArray<Jbig2HuffmanLine> lines;
    lines.reserve(symbolCount);
    PrStatus status = PrStatus_Ok;
    while (lines.count < symbolCount) {
        int32_t code = 0;
        status = jbig2HuffmanDecode(runs, bits, &code);
        if (status != PrStatus_Ok)
            break;
        uint32_t repeat = 1;
        uint8_t length = 0;
        if (code < 32) {
            length = uint8_t(code);
        } else if (code == 32) {
            if (lines.count == 0) {
                status = PrStatus_InvalidData;
                break;
            }
            length = lines.data[lines.count - 1].prefixLength;
            repeat = 3 + jbig2BitsRead(bits, 2);
        } else if (code == 33) {
            repeat = 3 + jbig2BitsRead(bits, 3);
        } else {
            repeat = 11 + jbig2BitsRead(bits, 7);
        }
        if (repeat > symbolCount - lines.count) {
            status = PrStatus_InvalidData;
            break;
        }
        for (uint32_t i = 0; i < repeat; ++i) {
            lines.push(Jbig2HuffmanLine{
                .rangeLow = int32_t(lines.count),
                .prefixLength = length,
                .kind = Jbig2LineKind_Range,
            });
        }
    }
    jbig2HuffmanTableReset(runs);
    if (status == PrStatus_Ok && bits.overrun)
        status = PrStatus_Truncated;
    if (status == PrStatus_Ok && !jbig2HuffmanTableBuild(lines.data, lines.count, out))
        status = PrStatus_InvalidData;
    lines.reset();
    jbig2BitsAlign(bits);
    return status;
}

// Frees the bitmaps of `symbols` from `from` on, and the array.
void resetSymbols(Jbig2Context& context, RawArray<Jbig2Bitmap>& symbols, uint32_t from) {
    for (uint32_t i = from; i < symbols.count; ++i)
        jbig2BitmapReset(context.budget, symbols.data[i]);
    jbig2BudgetRelease(context.budget, uint64_t(symbols.capacity) * sizeof(Jbig2Bitmap));
    symbols.reset();
}

// Reserves `count` symbols in `symbols`, against the budget.
bool reserveSymbols(Jbig2Context& context, RawArray<Jbig2Bitmap>& symbols, uint64_t count) {
    if (count > 0xFFFFFFFFu || !jbig2BudgetHold(context.budget, count * sizeof(Jbig2Bitmap)))
        return false;
    symbols.reserveExact(uint32_t(count));
    return true;
}

// Splits a height class's collective bitmap into the symbols from `first` on, of `widths`.
bool splitCollective(Jbig2Context& context, const Jbig2Bitmap& collective, const uint32_t* widths, uint32_t count,
        RawArray<Jbig2Bitmap>& symbols) {
    int64_t x = 0;
    for (uint32_t i = 0; i < count; ++i) {
        Jbig2Bitmap& symbol = symbols.emplace();
        if (!jbig2BitmapCopy(context.budget, collective, x, 0, widths[i], collective.height, &symbol)) {
            --symbols.count;
            return false;
        }
        x += widths[i];
    }
    return true;
}

// The flags of a symbol dictionary segment (T.88, 7.4.2.1.1).
struct SymbolFlags {
    bool huffman;
    bool refineAggregate;
    uint32_t heightTable;
    uint32_t widthTable;
    uint32_t sizeTable;
    uint32_t aggregateTable;
    bool contextUsed;
    bool contextRetained;
    uint8_t templateIndex;
    uint8_t refinementTemplate;
};

// The symbol dictionary decoding procedure (T.88, 6.5.5), after its segment's header, into `*out`, from the decoder or
// the bits of `coder`.
PrStatus decodeSymbols(Jbig2Context& context, TextCoder& coder, const SymbolFlags& flags, const int8_t* adaptive,
        const int8_t* refinementAdaptive, uint32_t exportCount, uint32_t newCount, const Jbig2Bitmap* inputs,
        uint32_t inputCount, const Jbig2HuffmanTable* const* tables, PrCodingMqContext* PR_NULLABLE genericContexts,
        Jbig2SymbolDictionary* out) {
    TextIntegers& integers = *coder.integers;
    // The symbols that aggregates refer to: the input symbols, then the new ones as they decode. The input symbols
    // belong to their dictionaries.
    RawArray<Jbig2Bitmap> symbols;
    if (!reserveSymbols(context, symbols, uint64_t(inputCount) + newCount))
        return PrStatus_Limit;
    for (uint32_t i = 0; i < inputCount; ++i)
        symbols.push(inputs[i]);
    const uint32_t symbolCodeLength = codeLength(uint64_t(inputCount) + newCount);
    RawArray<uint32_t> widths;
    PrStatus status = PrStatus_Ok;
    int64_t classHeight = 0;
    while (status == PrStatus_Ok && symbols.count - inputCount < newCount) {
        int32_t deltaHeight = 0;
        status = decodeValue(coder, integers.dh, tables[0], &deltaHeight);
        if (status != PrStatus_Ok)
            break;
        classHeight += deltaHeight;
        if (classHeight < 0 || classHeight > INT32_MAX) {
            status = PrStatus_InvalidData;
            break;
        }
        const uint32_t classFirst = symbols.count;
        int64_t symbolWidth = 0;
        int64_t totalWidth = 0;
        widths.clear();
        for (;;) {
            int32_t deltaWidth = 0;
            status = decodeInteger(coder, integers.dw, tables[1], &deltaWidth);
            if (status == PrStatus_NotFound) {
                status = PrStatus_Ok;
                break;
            }
            if (status != PrStatus_Ok)
                break;
            symbolWidth += deltaWidth;
            totalWidth += symbolWidth;
            if (symbolWidth < 0 || symbolWidth > INT32_MAX || totalWidth > INT32_MAX ||
                    symbols.count - inputCount == newCount) {
                status = PrStatus_InvalidData;
                break;
            }
            if (!jbig2BudgetWork(context.budget, uint64_t(symbolWidth) * uint64_t(classHeight) + 1)) {
                status = PrStatus_Limit;
                break;
            }
            if (flags.huffman && !flags.refineAggregate) {
                // The height class's symbols code together once it ends.
                widths.push(uint32_t(symbolWidth));
                symbols.push(Jbig2Bitmap{});
                continue;
            }
            Jbig2Bitmap symbol{};
            if (!flags.refineAggregate) {
                if (!jbig2BitmapCreate(context.budget, uint32_t(symbolWidth), uint32_t(classHeight), &symbol)) {
                    status = PrStatus_Limit;
                    break;
                }
                Jbig2GenericParams params{.templateIndex = flags.templateIndex};
                for (uint32_t i = 0; i < 8; ++i)
                    params.adaptive[i] = adaptive[i];
                jbig2GenericDecode(*coder.mq, genericContexts, params, symbol);
                symbols.push(symbol);
                continue;
            }
            int32_t instances = 0;
            status = decodeValue(coder, integers.ai, tables[3], &instances);
            if (status != PrStatus_Ok)
                break;
            if (instances == 1) {
                // A refinement of one symbol (T.88, 6.5.8.2.2).
                uint32_t id = 0;
                int32_t rdx = 0;
                int32_t rdy = 0;
                int32_t size = 0;
                if (coder.mq != nullptr)
                    id = decodeSymbolId(*coder.mq, coder.ids, symbolCodeLength);
                else
                    id = jbig2BitsRead(*coder.bits, symbolCodeLength);
                status = decodeValue(coder, integers.rdx, &jbig2StandardTable(context, 15), &rdx);
                if (status == PrStatus_Ok)
                    status = decodeValue(coder, integers.rdy, &jbig2StandardTable(context, 15), &rdy);
                if (status == PrStatus_Ok && coder.mq == nullptr)
                    status = decodeValue(coder, integers.ai, &jbig2StandardTable(context, 1), &size);
                if (status == PrStatus_Ok && id >= symbols.count)
                    status = PrStatus_InvalidData;
                if (status == PrStatus_Ok) {
                    status = decodeRefinement(context, coder, symbols.data[id], symbolWidth, classHeight, rdx, rdy,
                        flags.refinementTemplate, refinementAdaptive, size, &symbol);
                }
            } else if (instances > 1) {
                // An aggregate of symbols, which a text region places (T.88, 6.5.8.2.1).
                const TextParams params{
                    .huffman = flags.huffman,
                    .refine = true,
                    .referenceCorner = RefCorner_TopLeft,
                    .combination = Jbig2Combination_Or,
                    .refinementTemplate = flags.refinementTemplate,
                    .refinementAdaptive = {
                        refinementAdaptive[0], refinementAdaptive[1], refinementAdaptive[2],
                        refinementAdaptive[3],
                    },
                    .instances = uint32_t(instances),
                    .symbols = symbols.data,
                    .symbolCount = symbols.count,
                    .symbolCodeLength = symbolCodeLength,
                    .fs = &jbig2StandardTable(context, 6),
                    .ds = &jbig2StandardTable(context, 8),
                    .dt = &jbig2StandardTable(context, 11),
                    .rdw = &jbig2StandardTable(context, 15),
                    .rdh = &jbig2StandardTable(context, 15),
                    .rdx = &jbig2StandardTable(context, 15),
                    .rdy = &jbig2StandardTable(context, 15),
                    .rsize = &jbig2StandardTable(context, 1),
                };
                if (!jbig2BitmapCreate(context.budget, uint32_t(symbolWidth), uint32_t(classHeight), &symbol))
                    status = PrStatus_Limit;
                else
                    status = decodeText(context, coder, params, symbol);
            } else {
                status = PrStatus_InvalidData;
            }
            if (status != PrStatus_Ok) {
                jbig2BitmapReset(context.budget, symbol);
                break;
            }
            symbols.push(symbol);
        }
        if (status != PrStatus_Ok || !flags.huffman || flags.refineAggregate || widths.count == 0)
            continue;
        // The height class's collective bitmap (T.88, 6.5.9): uncompressed, or coded with MMR.
        int32_t size = 0;
        status = decodeValue(coder, integers.ai, tables[2], &size);
        if (status != PrStatus_Ok)
            break;
        jbig2BitsAlign(*coder.bits);
        const PrByteView rest = jbig2BitsRest(*coder.bits);
        Jbig2Bitmap collective{};
        if (!jbig2BitmapCreate(context.budget, uint32_t(totalWidth), uint32_t(classHeight), &collective)) {
            status = PrStatus_Limit;
            break;
        }
        size_t used = 0;
        if (size == 0) {
            used = size_t(collective.stride) * collective.height;
            if (used > rest.size)
                status = PrStatus_Truncated;
            else if (used != 0)
                prMemCopy(collective.bytes, rest.data, used);
        } else if (size < 0 || size_t(size) > rest.size) {
            status = PrStatus_Truncated;
        } else {
            status = jbig2GenericDecodeMmr(PrByteView(rest.data, size_t(size)), collective, &used);
            used = size_t(size);
        }
        coder.bits->position += uint64_t(used) * 8;
        // The placeholders of the class's symbols give way to their bitmaps.
        symbols.count = classFirst;
        if (status == PrStatus_Ok && !splitCollective(context, collective, widths.data, widths.count, symbols))
            status = PrStatus_Limit;
        jbig2BitmapReset(context.budget, collective);
    }
    widths.reset();
    // The export flags (T.88, 6.5.10): runs of symbols that alternate between not exported and exported.
    RawArray<uint8_t> exported;
    if (status == PrStatus_Ok) {
        exported.resizeZeroed(symbols.count);
        uint32_t at = 0;
        uint32_t flag = 0;
        while (at < symbols.count) {
            int32_t run = 0;
            status = decodeValue(coder, integers.ex, &jbig2StandardTable(context, 1), &run);
            if (status != PrStatus_Ok)
                break;
            if (run < 0 || uint32_t(run) > symbols.count - at) {
                status = PrStatus_InvalidData;
                break;
            }
            if (!jbig2BudgetWork(context.budget, 1)) {
                status = PrStatus_Limit;
                break;
            }
            if (flag != 0)
                prMemFill(exported.data + at, 1, size_t(run));
            at += uint32_t(run);
            flag ^= 1;
        }
    }
    // The exported symbols: copies of the input symbols, and the new symbols themselves.
    uint32_t exportedCount = 0;
    for (uint32_t i = 0; status == PrStatus_Ok && i < symbols.count; ++i)
        exportedCount += exported.data[i];
    if (status == PrStatus_Ok && exportedCount > exportCount)
        status = PrStatus_InvalidData;
    if (status == PrStatus_Ok && !reserveSymbols(context, out->exported.bitmaps, exportedCount))
        status = PrStatus_Limit;
    for (uint32_t i = 0; status == PrStatus_Ok && i < symbols.count; ++i) {
        if (exported.data[i] == 0)
            continue;
        if (i >= inputCount) {
            out->exported.bitmaps.push(symbols.data[i]);
            symbols.data[i] = Jbig2Bitmap{};
            continue;
        }
        Jbig2Bitmap& copy = out->exported.bitmaps.emplace();
        if (!jbig2BitmapCopy(context.budget, symbols.data[i], 0, 0, symbols.data[i].width, symbols.data[i].height, &copy)) {
            --out->exported.bitmaps.count;
            status = PrStatus_Limit;
        }
    }
    exported.reset();
    resetSymbols(context, symbols, inputCount);
    return status;
}

// Reads `count` adaptive pixels, as (x, y) pairs of signed bytes, into `adaptive`.
void readAdaptive(Jbig2Bits& bits, uint32_t count, int8_t* adaptive) {
    for (uint32_t i = 0; i < 2 * count; ++i)
        adaptive[i] = int8_t(jbig2BitsRead(bits, 8));
}

// Returns the standard table B.`number`, or the next custom table for the selection `custom`.
const Jbig2HuffmanTable* PR_NULLABLE selectTable(Jbig2Context& context, const Jbig2References& references,
        uint32_t* nextCustom, bool custom, uint32_t number) {
    return custom ? customTable(references, nextCustom) : &jbig2StandardTable(context, number);
}

} // namespace

PrStatus jbig2SymbolDictionaryDecode(Jbig2Context& context, PrByteView data, const Jbig2References& references,
        Jbig2SymbolDictionary* out) {
    *out = Jbig2SymbolDictionary{};
    Jbig2Bits bits{data.data, data.size, 0, false};
    const uint32_t raw = jbig2BitsRead(bits, 16);
    const SymbolFlags flags{
        .huffman = (raw & 1) != 0,
        .refineAggregate = (raw & 2) != 0,
        .heightTable = (raw >> 2) & 3,
        .widthTable = (raw >> 4) & 3,
        .sizeTable = (raw >> 6) & 1,
        .aggregateTable = (raw >> 7) & 1,
        .contextUsed = (raw & 0x100) != 0,
        .contextRetained = (raw & 0x200) != 0,
        .templateIndex = uint8_t((raw >> 10) & 3),
        .refinementTemplate = uint8_t((raw >> 12) & 1),
    };
    int8_t adaptive[8] = {};
    int8_t refinementAdaptive[4] = {};
    if (!flags.huffman)
        readAdaptive(bits, flags.templateIndex == 0 ? 4 : 1, adaptive);
    if (flags.refineAggregate && flags.refinementTemplate == 0)
        readAdaptive(bits, 2, refinementAdaptive);
    const uint32_t exportCount = jbig2BitsRead(bits, 32);
    const uint32_t newCount = jbig2BitsRead(bits, 32);
    if (bits.overrun)
        return PrStatus_Truncated;
    // Huffman coding codes no bitmaps arithmetically, and so has no contexts to keep, without refinements.
    if (flags.heightTable == 2 || flags.widthTable == 2 ||
            (flags.huffman && !flags.refineAggregate && (flags.contextUsed || flags.contextRetained)))
        return PrStatus_InvalidData;

    // The custom tables, in the order of the selections that choose them (T.88, 7.4.2.1.6).
    uint32_t nextCustom = 0;
    const Jbig2HuffmanTable* tables[4] = {};
    if (flags.huffman) {
        tables[0] = selectTable(context, references, &nextCustom, flags.heightTable == 3, flags.heightTable == 0 ? 4 : 5);
        tables[1] = selectTable(context, references, &nextCustom, flags.widthTable == 3, flags.widthTable == 0 ? 2 : 3);
        tables[2] = selectTable(context, references, &nextCustom, flags.sizeTable != 0, 1);
        tables[3] = selectTable(context, references, &nextCustom, flags.aggregateTable != 0, 1);
        if (tables[0] == nullptr || tables[1] == nullptr || tables[2] == nullptr || tables[3] == nullptr)
            return PrStatus_InvalidData;
    }

    // The input symbols: those that the dictionaries that the segment refers to export, in order.
    uint64_t inputCount = 0;
    for (uint32_t i = 0; i < references.dictionaryCount; ++i)
        inputCount += references.dictionaries[i]->exported.bitmaps.count;
    if (inputCount + newCount > 0xFFFFFFFFu)
        return PrStatus_InvalidData;
    RawArray<Jbig2Bitmap> inputs;
    inputs.reserveExact(uint32_t(inputCount));
    for (uint32_t i = 0; i < references.dictionaryCount; ++i) {
        for (const Jbig2Bitmap& symbol : references.dictionaries[i]->exported.bitmaps)
            inputs.push(symbol);
    }

    // The coding contexts, which start reset, or as the last dictionary referred to left them.
    const Jbig2SymbolDictionary* last =
        references.dictionaryCount != 0 ? references.dictionaries[references.dictionaryCount - 1] : nullptr;
    TextIntegers* integers = allocZeroed<TextIntegers>();
    PrCodingMqContext* ids = nullptr;
    PrCodingMqContext* genericContexts = nullptr;
    PrCodingMqContext* refinementContexts = nullptr;
    PrStatus status = PrStatus_Ok;
    if (!flags.huffman) {
        ids = static_cast<PrCodingMqContext*>(prMemoryAllocZeroed(size_t(1) << codeLength(inputCount + newCount)));
        genericContexts = static_cast<PrCodingMqContext*>(prMemoryAllocZeroed(kJbig2GenericContexts));
    }
    if (flags.refineAggregate)
        refinementContexts = static_cast<PrCodingMqContext*>(prMemoryAllocZeroed(kJbig2RefinementContexts));
    if (flags.contextUsed) {
        const bool generic = genericContexts == nullptr ||
            (last != nullptr && last->genericContexts != nullptr && last->templateIndex == flags.templateIndex);
        const bool refinement = refinementContexts == nullptr || (last != nullptr && last->refinementContexts != nullptr &&
            last->refinementTemplate == flags.refinementTemplate);
        if (!generic || !refinement) {
            status = PrStatus_InvalidData;
        } else {
            if (genericContexts != nullptr)
                prMemCopy(genericContexts, last->genericContexts, kJbig2GenericContexts);
            if (refinementContexts != nullptr)
                prMemCopy(refinementContexts, last->refinementContexts, kJbig2RefinementContexts);
        }
    }

    PrCodingMqDecoder mq{};
    TextCoder coder{.integers = integers, .ids = ids, .refinement = refinementContexts};
    if (flags.huffman) {
        coder.bits = &bits;
    } else {
        prCodingMqDecoderInit(&mq, jbig2BitsRest(bits));
        coder.mq = &mq;
    }
    if (status == PrStatus_Ok) {
        status = decodeSymbols(context, coder, flags, adaptive, refinementAdaptive, exportCount, newCount,
            inputs.data, inputs.count, tables, genericContexts, out);
    }
    if (flags.huffman && status == PrStatus_Ok && bits.overrun)
        status = PrStatus_Truncated;
    inputs.reset();
    prMemoryFree(integers);
    prMemoryFree(ids);
    if (flags.contextRetained) {
        out->genericContexts = genericContexts;
        out->refinementContexts = refinementContexts;
        out->templateIndex = flags.templateIndex;
        out->refinementTemplate = flags.refinementTemplate;
    } else {
        prMemoryFree(genericContexts);
        prMemoryFree(refinementContexts);
    }
    return status;
}

void jbig2SymbolDictionaryReset(Jbig2Context& context, Jbig2SymbolDictionary& dictionary) {
    resetSymbols(context, dictionary.exported.bitmaps, 0);
    prMemoryFree(dictionary.genericContexts);
    prMemoryFree(dictionary.refinementContexts);
    dictionary = Jbig2SymbolDictionary{};
}

PrStatus jbig2TextRegionDecode(Jbig2Context& context, PrByteView data, const Jbig2References& references, Jbig2Bitmap& region) {
    Jbig2Bits bits{data.data, data.size, 0, false};
    const uint32_t flags = jbig2BitsRead(bits, 16);
    TextParams params{
        .huffman = (flags & 1) != 0,
        .refine = (flags & 2) != 0,
        .logStrips = (flags >> 2) & 3,
        .referenceCorner = RefCorner((flags >> 4) & 3),
        .transposed = (flags & 0x40) != 0,
        .combination = Jbig2Combination((flags >> 7) & 3),
        .defaultPixel = (flags >> 9) & 1,
        // SBDSOFFSET is a signed number of 5 bits.
        .dsOffset = int32_t((flags >> 10) & 0x1F) - ((flags & 0x4000) != 0 ? 32 : 0),
        .refinementTemplate = uint8_t((flags >> 15) & 1),
    };
    const uint32_t tableFlags = params.huffman ? jbig2BitsRead(bits, 16) : 0;
    if (params.refine && params.refinementTemplate == 0)
        readAdaptive(bits, 2, params.refinementAdaptive);
    params.instances = jbig2BitsRead(bits, 32);
    if (bits.overrun)
        return PrStatus_Truncated;

    // The symbols: those that the dictionaries that the segment refers to export, in order.
    uint64_t symbolCount = 0;
    for (uint32_t i = 0; i < references.dictionaryCount; ++i)
        symbolCount += references.dictionaries[i]->exported.bitmaps.count;
    // A region places symbols only from the dictionaries that it refers to.
    if (symbolCount > 0xFFFFFFFFu || (symbolCount == 0 && params.instances != 0))
        return PrStatus_InvalidData;
    RawArray<Jbig2Bitmap> symbols;
    symbols.reserveExact(uint32_t(symbolCount));
    for (uint32_t i = 0; i < references.dictionaryCount; ++i) {
        for (const Jbig2Bitmap& symbol : references.dictionaries[i]->exported.bitmaps)
            symbols.push(symbol);
    }
    params.symbols = symbols.data;
    params.symbolCount = symbols.count;
    params.symbolCodeLength = codeLength(symbolCount);

    PrStatus status = PrStatus_Ok;
    Jbig2HuffmanTable symbolCodes{};
    TextIntegers* integers = allocZeroed<TextIntegers>();
    PrCodingMqContext* ids = nullptr;
    PrCodingMqContext* refinementContexts = nullptr;
    PrCodingMqDecoder mq{};
    TextCoder coder{.integers = integers};
    if (params.huffman) {
        // The tables, standard or the custom tables in the order of the selections that choose them (T.88, 7.4.3.1.6).
        const uint32_t fs = tableFlags & 3;
        const uint32_t ds = (tableFlags >> 2) & 3;
        const uint32_t dt = (tableFlags >> 4) & 3;
        const uint32_t rdw = (tableFlags >> 6) & 3;
        const uint32_t rdh = (tableFlags >> 8) & 3;
        const uint32_t rdx = (tableFlags >> 10) & 3;
        const uint32_t rdy = (tableFlags >> 12) & 3;
        const uint32_t rsize = (tableFlags >> 14) & 1;
        if (fs == 2 || rdw == 2 || rdh == 2 || rdx == 2 || rdy == 2)
            return PrStatus_InvalidData;
        uint32_t next = 0;
        params.fs = selectTable(context, references, &next, fs == 3, 6 + fs);
        params.ds = selectTable(context, references, &next, ds == 3, 8 + ds);
        params.dt = selectTable(context, references, &next, dt == 3, 11 + dt);
        params.rdw = selectTable(context, references, &next, rdw == 3, 14 + rdw);
        params.rdh = selectTable(context, references, &next, rdh == 3, 14 + rdh);
        params.rdx = selectTable(context, references, &next, rdx == 3, 14 + rdx);
        params.rdy = selectTable(context, references, &next, rdy == 3, 14 + rdy);
        params.rsize = selectTable(context, references, &next, rsize != 0, 1);
        if (params.fs == nullptr || params.ds == nullptr || params.dt == nullptr || params.rdw == nullptr ||
                params.rdh == nullptr || params.rdx == nullptr || params.rdy == nullptr || params.rsize == nullptr)
            status = PrStatus_InvalidData;
        if (status == PrStatus_Ok)
            status = readSymbolCodes(bits, params.symbolCount, &symbolCodes);
        params.symbolCodes = &symbolCodes;
        coder.bits = &bits;
    } else {
        ids = static_cast<PrCodingMqContext*>(prMemoryAllocZeroed(size_t(1) << params.symbolCodeLength));
        prCodingMqDecoderInit(&mq, jbig2BitsRest(bits));
        coder.mq = &mq;
        coder.ids = ids;
    }
    if (params.refine) {
        refinementContexts = static_cast<PrCodingMqContext*>(prMemoryAllocZeroed(kJbig2RefinementContexts));
        coder.refinement = refinementContexts;
    }
    if (status == PrStatus_Ok)
        status = decodeText(context, coder, params, region);
    if (params.huffman && status == PrStatus_Ok && bits.overrun)
        status = PrStatus_Truncated;
    jbig2HuffmanTableReset(symbolCodes);
    symbols.reset();
    prMemoryFree(integers);
    prMemoryFree(ids);
    prMemoryFree(refinementContexts);
    return status;
}

} // namespace pr_impl
