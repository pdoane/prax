// PDF functions: parsing each type into an arena, and evaluating it.

#include "pdf/src/pdf_function.h"

#include "pr/assert.h"
#include "pr/blob.h"
#include "pr/float.h"
#include "pr/pdf_filter.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"

#include "pdf/src/pdf_document.h"
#include "pdf/src/pdf_syntax.h"

namespace pr_impl {

// The kinds of function: the four of ISO 32000-2, 7.10, and an array of one-output functions.
enum : uint8_t {
    PdfFunctionKind_Sampled,
    PdfFunctionKind_Exponential,
    PdfFunctionKind_Stitching,
    PdfFunctionKind_Calculator,
    PdfFunctionKind_Array,
};
typedef uint8_t PdfFunctionKind;

// One instruction of a compiled calculator program: an operation, which the program's compiler defines.
struct PdfPsInstruction {
    uint8_t op;
    uint32_t target;            // a jump's instruction
    double value;               // a push's number
};

// A function as parsed: its kind's entries, with the domain and range that every kind has.
struct PdfFunction {
    PdfFunctionKind kind;
    bool hasRange;
    uint32_t inputs;
    uint32_t outputs;
    float domain[2 * kPdfFunctionMaxInputs];
    float range[2 * kPdfFunctionMaxOutputs];

    // Sampled: the samples, normalized to [0, 1], by sample and then output.
    uint32_t size[kPdfFunctionMaxInputs];
    float encode[2 * kPdfFunctionMaxInputs];
    float decode[2 * kPdfFunctionMaxOutputs];
    const float* PR_NULLABLE samples;

    // Exponential.
    float c0[kPdfFunctionMaxOutputs];
    float c1[kPdfFunctionMaxOutputs];
    float exponent;

    // Stitching and Array: the parts. Stitching: their bounds, k - 1 of them, and the encoding of each.
    const PdfFunction* const* PR_NULLABLE parts;
    uint32_t partCount;
    const float* PR_NULLABLE bounds;
    const float* PR_NULLABLE partEncode;

    // Calculator.
    const PdfPsInstruction* PR_NULLABLE program;
    uint32_t programCount;
};

namespace {

// The most samples that a sampled function holds, which bounds the memory that one takes.
constexpr uint64_t kMaxSamples = 1u << 24;

// The most functions that a stitching function or an array of functions holds.
constexpr uint32_t kMaxParts = 256;

// The stack of a PostScript calculator program: at least the 100 entries that ISO 32000-2, 7.10.5.3, requires.
constexpr uint32_t kStackSize = 100;

// The longest program.
constexpr uint32_t kMaxProgram = 65536;

// The operations of a PostScript calculator program (ISO 32000-2, Table 42), and the jumps that its conditionals
// compile to.
enum : uint8_t {
    PsOp_Push,          // pushes `value` as a real
    PsOp_PushInteger,   // pushes `value` as an integer
    PsOp_PushBoolean,   // pushes `value` as a boolean
    PsOp_JumpUnless,    // pops a boolean, and jumps to `target` if it is false
    PsOp_Jump,          // jumps to `target`
    PsOp_Abs, PsOp_Add, PsOp_Atan, PsOp_Ceiling, PsOp_Cos, PsOp_Cvi, PsOp_Cvr, PsOp_Div, PsOp_Exp, PsOp_Floor,
    PsOp_Idiv, PsOp_Ln, PsOp_Log, PsOp_Mod, PsOp_Mul, PsOp_Neg, PsOp_Round, PsOp_Sin, PsOp_Sqrt, PsOp_Sub,
    PsOp_Truncate, PsOp_And, PsOp_Bitshift, PsOp_Eq, PsOp_Ge, PsOp_Gt, PsOp_Le, PsOp_Lt, PsOp_Ne, PsOp_Not, PsOp_Or,
    PsOp_Xor, PsOp_Copy, PsOp_Dup, PsOp_Exch, PsOp_Index, PsOp_Pop, PsOp_Roll,
};
typedef uint8_t PsOp;

// The operators' names, sorted, with their operations.
struct PsName {
    PrStringView name;
    PsOp op;
};
constexpr PsName kPsNames[] = {
    {"abs", PsOp_Abs}, {"add", PsOp_Add}, {"and", PsOp_And}, {"atan", PsOp_Atan}, {"bitshift", PsOp_Bitshift},
    {"ceiling", PsOp_Ceiling}, {"copy", PsOp_Copy}, {"cos", PsOp_Cos}, {"cvi", PsOp_Cvi}, {"cvr", PsOp_Cvr},
    {"div", PsOp_Div}, {"dup", PsOp_Dup}, {"eq", PsOp_Eq}, {"exch", PsOp_Exch}, {"exp", PsOp_Exp},
    {"floor", PsOp_Floor}, {"ge", PsOp_Ge}, {"gt", PsOp_Gt}, {"idiv", PsOp_Idiv}, {"index", PsOp_Index},
    {"le", PsOp_Le}, {"ln", PsOp_Ln}, {"log", PsOp_Log}, {"lt", PsOp_Lt}, {"mod", PsOp_Mod}, {"mul", PsOp_Mul},
    {"ne", PsOp_Ne}, {"neg", PsOp_Neg}, {"not", PsOp_Not}, {"or", PsOp_Or}, {"pop", PsOp_Pop}, {"roll", PsOp_Roll},
    {"round", PsOp_Round}, {"sin", PsOp_Sin}, {"sqrt", PsOp_Sqrt}, {"sub", PsOp_Sub}, {"truncate", PsOp_Truncate},
    {"xor", PsOp_Xor},
};

// The kinds of a value on the stack.
enum : uint8_t {
    PsKind_Integer,
    PsKind_Real,
    PsKind_Boolean,
};
typedef uint8_t PsKind;

struct PsValue {
    double number;              // an integer's or a boolean's too, as 0 or 1
    PsKind kind;
};

float clampTo(float value, float low, float high) {
    if (!(value >= low))
        return low;
    return value > high ? high : value;
}

float interpolate(float x, float x0, float x1, float y0, float y1) {
    return x1 == x0 ? y0 : y0 + (x - x0) * (y1 - y0) / (x1 - x0);
}

// Reads the entries common to every function (ISO 32000-2, Table 38). Returns false if the domain is missing or odd.
bool readCommon(PrPdfFile* file, const PrPdfValue& dictionary, PdfFunction& function) {
    uint32_t domain = pdfDocumentNumbers(file, pdfDocumentGet(file, dictionary, "Domain"), function.domain,
        2 * kPdfFunctionMaxInputs);
    if (domain == 0 || domain % 2 != 0)
        return false;
    function.inputs = domain / 2;
    uint32_t range = pdfDocumentNumbers(file, pdfDocumentGet(file, dictionary, "Range"), function.range,
        2 * kPdfFunctionMaxOutputs);
    if (range % 2 != 0)
        return false;
    function.hasRange = range != 0;
    function.outputs = range / 2;
    return true;
}

// Reads `bits` bits at bit `at` of `bytes`, most significant first.
uint32_t readBits(const uint8_t* bytes, uint64_t at, uint32_t bits) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < bits; ++i) {
        uint64_t bit = at + i;
        value = (value << 1) | ((bytes[bit >> 3] >> (7 - (bit & 7))) & 1);
    }
    return value;
}

bool readSampled(PrPdfFile* file, const PrPdfValue& stream, PdfFunction& function, Arena& arena) {
    if (stream.kind != PrPdfKind_Stream || !function.hasRange)
        return false;
    function.kind = PdfFunctionKind_Sampled;
    float sizes[kPdfFunctionMaxInputs];
    if (pdfDocumentNumbers(file, pdfDocumentGet(file, stream, "Size"), sizes, kPdfFunctionMaxInputs) != function.inputs)
        return false;
    uint64_t count = 1;
    for (uint32_t i = 0; i < function.inputs; ++i) {
        if (!(sizes[i] >= 1) || sizes[i] > float(kMaxSamples))
            return false;
        function.size[i] = uint32_t(sizes[i]);
        count *= function.size[i];
        if (count > kMaxSamples)
            return false;
    }
    double bitsValue = 0;
    if (!pdfDocumentNumber(file, pdfDocumentGet(file, stream, "BitsPerSample"), &bitsValue))
        return false;
    uint32_t bits = uint32_t(bitsValue);
    if (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 12 && bits != 16 && bits != 24 && bits != 32)
        return false;
    for (uint32_t i = 0; i < function.inputs; ++i) {
        function.encode[2 * i] = 0;
        function.encode[2 * i + 1] = float(function.size[i] - 1);
    }
    float encode[2 * kPdfFunctionMaxInputs];
    if (pdfDocumentNumbers(file, pdfDocumentGet(file, stream, "Encode"), encode, 2 * kPdfFunctionMaxInputs) ==
            2 * function.inputs) {
        for (uint32_t i = 0; i < 2 * function.inputs; ++i)
            function.encode[i] = encode[i];
    }
    for (uint32_t j = 0; j < 2 * function.outputs; ++j)
        function.decode[j] = function.range[j];
    float decode[2 * kPdfFunctionMaxOutputs];
    if (pdfDocumentNumbers(file, pdfDocumentGet(file, stream, "Decode"), decode, 2 * kPdfFunctionMaxOutputs) ==
            2 * function.outputs) {
        for (uint32_t j = 0; j < 2 * function.outputs; ++j)
            function.decode[j] = decode[j];
    }
    PrPdfStreamData data{};
    PrStatus status = prPdfStreamDecode(file, &stream, &data);
    if (data.data == nullptr || data.filter != PrPdfFilter_None) {
        prBlobRelease(data.data);
        return false;
    }
    (void)status;
    PrByteView bytes = prBlobBytes(data.data);
    uint64_t values = count * function.outputs;
    // Data that is short reads as zeros past its end, as damaged data that decoded in part is kept (7.3.8.2).
    float* samples = arena.alloc<float>(uint32_t(values));
    double scale = 1.0 / (bits == 32 ? 4294967295.0 : double((uint64_t(1) << bits) - 1));
    for (uint64_t i = 0; i < values; ++i) {
        uint64_t at = i * bits;
        uint32_t raw = at + bits <= uint64_t(bytes.size) * 8 ? readBits(bytes.data, at, bits) : 0;
        samples[i] = float(raw * scale);
    }
    prBlobRelease(data.data);
    function.samples = samples;
    return true;
}

bool readExponential(PrPdfFile* file, const PrPdfValue& dictionary, PdfFunction& function) {
    function.kind = PdfFunctionKind_Exponential;
    if (function.inputs != 1)
        return false;
    double exponent = 0;
    if (!pdfDocumentNumber(file, pdfDocumentGet(file, dictionary, "N"), &exponent))
        return false;
    function.exponent = float(exponent);
    uint32_t c0 = pdfDocumentNumbers(file, pdfDocumentGet(file, dictionary, "C0"), function.c0, kPdfFunctionMaxOutputs);
    uint32_t c1 = pdfDocumentNumbers(file, pdfDocumentGet(file, dictionary, "C1"), function.c1, kPdfFunctionMaxOutputs);
    if (c0 == 0) {
        function.c0[0] = 0;
        c0 = 1;
    }
    if (c1 == 0) {
        function.c1[0] = 1;
        c1 = 1;
    }
    if (c0 != c1)
        return false;
    if (function.hasRange && function.outputs != c0)
        return false;
    function.outputs = c0;
    return true;
}

const PdfFunction* PR_NULLABLE create(PrPdfFile* file, const PrPdfValue& value, Arena& arena, uint32_t depth);

bool readStitching(PrPdfFile* file, const PrPdfValue& dictionary, PdfFunction& function, Arena& arena, uint32_t depth) {
    function.kind = PdfFunctionKind_Stitching;
    PrPdfValue functions = pdfDocumentGet(file, dictionary, "Functions");
    if (function.inputs != 1 || functions.kind != PrPdfKind_Array || functions.count == 0 || functions.count > kMaxParts)
        return false;
    uint32_t k = functions.count;
    const PdfFunction** parts = arena.alloc<const PdfFunction*>(k);
    for (uint32_t i = 0; i < k; ++i) {
        parts[i] = create(file, functions.items[i], arena, depth + 1);
        if (parts[i] == nullptr || parts[i]->inputs != 1 || parts[i]->outputs != parts[0]->outputs)
            return false;
    }
    float* bounds = arena.alloc<float>(k);
    float* encode = arena.alloc<float>(2 * k);
    if (k > 1 && pdfDocumentNumbers(file, pdfDocumentGet(file, dictionary, "Bounds"), bounds, k) != k - 1)
        return false;
    if (pdfDocumentNumbers(file, pdfDocumentGet(file, dictionary, "Encode"), encode, 2 * k) != 2 * k)
        return false;
    if (function.hasRange && function.outputs != parts[0]->outputs)
        return false;
    function.outputs = parts[0]->outputs;
    function.parts = parts;
    function.partCount = k;
    function.bounds = bounds;
    function.partEncode = encode;
    return true;
}

// Compiles the procedure whose '{' was read, up to its '}', into `code`. Returns false if it does not parse.
bool compile(PdfLexer& lexer, RawArray<PdfPsInstruction>& code, uint32_t depth) {
    if (depth > 255)
        return false;
    for (;;) {
        if (code.count > kMaxProgram)
            return false;
        PdfToken token = pdfLexerNext(lexer);
        switch (token.kind) {
            case PdfTokenKind_BraceEnd:
                return true;
            case PdfTokenKind_Integer:
                code.push(PdfPsInstruction{.op = PsOp_PushInteger, .value = double(token.integer)});
                break;
            case PdfTokenKind_Real:
                code.push(PdfPsInstruction{.op = PsOp_Push, .value = token.real});
                break;
            case PdfTokenKind_BraceBegin: {
                uint32_t branch = code.count;
                code.push(PdfPsInstruction{.op = PsOp_JumpUnless});
                if (!compile(lexer, code, depth + 1))
                    return false;
                size_t before = lexer.at;
                PdfToken next = pdfLexerNext(lexer);
                if (pdfTokenIs(lexer, next, "if")) {
                    code.data[branch].target = code.count;
                    break;
                }
                if (next.kind != PdfTokenKind_BraceBegin) {
                    lexer.at = before;
                    return false;
                }
                uint32_t skip = code.count;
                code.push(PdfPsInstruction{.op = PsOp_Jump});
                code.data[branch].target = code.count;
                if (!compile(lexer, code, depth + 1))
                    return false;
                PdfToken ifelse = pdfLexerNext(lexer);
                if (!pdfTokenIs(lexer, ifelse, "ifelse"))
                    return false;
                code.data[skip].target = code.count;
                break;
            }
            case PdfTokenKind_Keyword: {
                PrStringView name{reinterpret_cast<const char*>(lexer.bytes + token.start), token.end - token.start};
                if (name == "true" || name == "false") {
                    code.push(PdfPsInstruction{.op = PsOp_PushBoolean, .value = name == "true" ? 1.0 : 0.0});
                    break;
                }
                bool found = false;
                for (const PsName& entry : kPsNames) {
                    if (entry.name == name) {
                        code.push(PdfPsInstruction{.op = entry.op});
                        found = true;
                        break;
                    }
                }
                if (!found)
                    return false;
                break;
            }
            default:
                return false;
        }
    }
}

bool readCalculator(PrPdfFile* file, const PrPdfValue& stream, PdfFunction& function, Arena& arena) {
    function.kind = PdfFunctionKind_Calculator;
    if (stream.kind != PrPdfKind_Stream || !function.hasRange)
        return false;
    PrPdfStreamData data{};
    prPdfStreamDecode(file, &stream, &data);
    if (data.data == nullptr || data.filter != PrPdfFilter_None) {
        prBlobRelease(data.data);
        return false;
    }
    PrByteView bytes = prBlobBytes(data.data);
    PdfLexer lexer{bytes.data, bytes.size, 0};
    RawArray<PdfPsInstruction> code;
    bool ok = pdfLexerNext(lexer).kind == PdfTokenKind_BraceBegin && compile(lexer, code, 0);
    prBlobRelease(data.data);
    if (ok) {
        function.program = arena.copy(code.data, code.count);
        function.programCount = code.count;
    }
    code.reset();
    return ok;
}

const PdfFunction* PR_NULLABLE create(PrPdfFile* file, const PrPdfValue& value, Arena& arena, uint32_t depth) {
    if (depth >= kPdfDocumentMaxDepth)
        return nullptr;
    PrPdfValue resolved = prPdfFileResolve(file, &value);
    PdfFunction* function = arena.allocZeroed<PdfFunction>();
    if (resolved.kind == PrPdfKind_Array) {
        if (resolved.count == 0 || resolved.count > kPdfFunctionMaxOutputs)
            return nullptr;
        const PdfFunction** parts = arena.alloc<const PdfFunction*>(resolved.count);
        for (uint32_t i = 0; i < resolved.count; ++i) {
            parts[i] = create(file, resolved.items[i], arena, depth + 1);
            if (parts[i] == nullptr || parts[i]->outputs != 1 || parts[i]->inputs != parts[0]->inputs)
                return nullptr;
        }
        function->kind = PdfFunctionKind_Array;
        function->inputs = parts[0]->inputs;
        function->outputs = resolved.count;
        for (uint32_t i = 0; i < 2 * function->inputs; ++i)
            function->domain[i] = parts[0]->domain[i];
        function->parts = parts;
        function->partCount = resolved.count;
        return function;
    }
    if (resolved.kind != PrPdfKind_Dictionary && resolved.kind != PrPdfKind_Stream)
        return nullptr;
    PrPdfValue type = pdfDocumentGet(file, resolved, "FunctionType");
    if (type.kind != PrPdfKind_Integer || !readCommon(file, resolved, *function))
        return nullptr;
    bool ok = false;
    switch (type.integer) {
        case 0:
            ok = readSampled(file, resolved, *function, arena);
            break;
        case 2:
            ok = readExponential(file, resolved, *function);
            break;
        case 3:
            ok = readStitching(file, resolved, *function, arena, depth);
            break;
        case 4:
            ok = readCalculator(file, resolved, *function, arena);
            break;
        default:
            break;
    }
    return ok && function->outputs != 0 ? function : nullptr;
}

void evaluateSampled(const PdfFunction& function, const float* inputs, float* outputs) {
    // Multilinear interpolation between the samples around the point (ISO 32000-2, 7.10.2), of which order 3 is the
    // same here.
    uint32_t low[kPdfFunctionMaxInputs];
    float fraction[kPdfFunctionMaxInputs];
    for (uint32_t i = 0; i < function.inputs; ++i) {
        float e = interpolate(inputs[i], function.domain[2 * i], function.domain[2 * i + 1], function.encode[2 * i],
            function.encode[2 * i + 1]);
        e = clampTo(e, 0, float(function.size[i] - 1));
        uint32_t at = uint32_t(e);
        if (at >= function.size[i] - 1 && function.size[i] > 1)
            at = function.size[i] - 2;
        if (function.size[i] == 1)
            at = 0;
        low[i] = at;
        fraction[i] = function.size[i] == 1 ? 0 : e - float(at);
    }
    for (uint32_t j = 0; j < function.outputs; ++j)
        outputs[j] = 0;
    uint32_t corners = 1u << function.inputs;
    for (uint32_t corner = 0; corner < corners; ++corner) {
        float weight = 1;
        uint64_t index = 0;
        uint64_t stride = 1;
        for (uint32_t i = 0; i < function.inputs; ++i) {
            bool high = (corner >> i) & 1;
            weight *= high ? fraction[i] : 1 - fraction[i];
            uint32_t at = low[i] + (high && function.size[i] > 1 ? 1 : 0);
            index += at * stride;
            stride *= function.size[i];
        }
        if (weight == 0)
            continue;
        for (uint32_t j = 0; j < function.outputs; ++j)
            outputs[j] += weight * function.samples[index * function.outputs + j];
    }
    for (uint32_t j = 0; j < function.outputs; ++j)
        outputs[j] = interpolate(outputs[j], 0, 1, function.decode[2 * j], function.decode[2 * j + 1]);
}

void evaluateStitching(const PdfFunction& function, float x, float* outputs) {
    uint32_t k = function.partCount;
    uint32_t i = 0;
    while (i + 1 < k && x >= function.bounds[i])
        ++i;
    // A first bound equal to the domain's start closes the first interval on the right (7.10.4).
    if (i == 1 && k > 1 && function.bounds[0] == function.domain[0] && x == function.bounds[0])
        i = 0;
    float low = i == 0 ? function.domain[0] : function.bounds[i - 1];
    float high = i == k - 1 ? function.domain[1] : function.bounds[i];
    float encoded = interpolate(x, low, high, function.partEncode[2 * i], function.partEncode[2 * i + 1]);
    pdfFunctionEvaluate(*function.parts[i], &encoded, outputs);
}

// Runs a calculator program over `stack`, which holds the inputs. Returns false if the program fails as it runs.
bool run(const PdfFunction& function, PsValue* stack, uint32_t& count) {
    const PdfPsInstruction* code = function.program;
    uint32_t steps = 0;
    for (uint32_t pc = 0; pc < function.programCount;) {
        if (++steps > kMaxProgram * 4)
            return false;
        const PdfPsInstruction& instruction = code[pc++];
        PsOp op = instruction.op;
        auto need = [&](uint32_t n) { return count >= n; };
        auto isInteger = [](const PsValue& v) { return v.kind == PsKind_Integer; };
        auto number = [](double value, PsKind kind) { return PsValue{value, kind}; };
        switch (op) {
            case PsOp_Push:
            case PsOp_PushInteger:
            case PsOp_PushBoolean: {
                if (count >= kStackSize)
                    return false;
                PsKind kind = PsKind_Real;
                if (op == PsOp_PushInteger)
                    kind = PsKind_Integer;
                else if (op == PsOp_PushBoolean)
                    kind = PsKind_Boolean;
                stack[count++] = number(instruction.value, kind);
                break;
            }
            case PsOp_JumpUnless:
                if (!need(1) || stack[count - 1].kind != PsKind_Boolean)
                    return false;
                if (stack[--count].number == 0)
                    pc = instruction.target;
                break;
            case PsOp_Jump:
                pc = instruction.target;
                break;
            case PsOp_Abs:
            case PsOp_Neg:
            case PsOp_Ceiling:
            case PsOp_Floor:
            case PsOp_Round:
            case PsOp_Truncate:
            case PsOp_Cvi:
            case PsOp_Cvr:
            case PsOp_Sqrt:
            case PsOp_Sin:
            case PsOp_Cos:
            case PsOp_Ln:
            case PsOp_Log: {
                if (!need(1) || stack[count - 1].kind == PsKind_Boolean)
                    return false;
                PsValue& a = stack[count - 1];
                double x = a.number;
                switch (op) {
                    case PsOp_Abs:
                        a.number = x < 0 ? -x : x;
                        break;
                    case PsOp_Neg:
                        a.number = -x;
                        break;
                    case PsOp_Ceiling:
                        a.number = prF64Ceil(x);
                        break;
                    case PsOp_Floor:
                        a.number = prF64Floor(x);
                        break;
                    case PsOp_Round:
                        // PostScript rounds halves up.
                        a.number = prF64Floor(x + 0.5);
                        break;
                    case PsOp_Truncate:
                        a.number = prF64Trunc(x);
                        break;
                    case PsOp_Cvi:
                        a = number(prF64Trunc(x), PsKind_Integer);
                        break;
                    case PsOp_Cvr:
                        a.kind = PsKind_Real;
                        break;
                    case PsOp_Sqrt:
                        if (x < 0)
                            return false;
                        a = number(prF64Sqrt(x), PsKind_Real);
                        break;
                    case PsOp_Sin:
                        a = number(prF64Sin(prF64DegreesToRadians(x)), PsKind_Real);
                        break;
                    case PsOp_Cos:
                        a = number(prF64Cos(prF64DegreesToRadians(x)), PsKind_Real);
                        break;
                    case PsOp_Ln:
                        if (x <= 0)
                            return false;
                        a = number(prF64Log(x), PsKind_Real);
                        break;
                    default:
                        if (x <= 0)
                            return false;
                        a = number(prF64Log10(x), PsKind_Real);
                        break;
                }
                break;
            }
            case PsOp_Add:
            case PsOp_Sub:
            case PsOp_Mul:
            case PsOp_Div:
            case PsOp_Idiv:
            case PsOp_Mod:
            case PsOp_Exp:
            case PsOp_Atan: {
                if (!need(2) || stack[count - 1].kind == PsKind_Boolean || stack[count - 2].kind == PsKind_Boolean)
                    return false;
                PsValue b = stack[--count];
                PsValue& a = stack[count - 1];
                bool integers = isInteger(a) && isInteger(b);
                PsKind kind = integers ? PsKind_Integer : PsKind_Real;
                switch (op) {
                    case PsOp_Add:
                        a = number(a.number + b.number, kind);
                        break;
                    case PsOp_Sub:
                        a = number(a.number - b.number, kind);
                        break;
                    case PsOp_Mul:
                        a = number(a.number * b.number, kind);
                        break;
                    case PsOp_Div:
                        if (b.number == 0)
                            return false;
                        a = number(a.number / b.number, PsKind_Real);
                        break;
                    case PsOp_Idiv:
                    case PsOp_Mod: {
                        if (!integers || b.number == 0)
                            return false;
                        int64_t x = int64_t(a.number);
                        int64_t y = int64_t(b.number);
                        a = number(double(op == PsOp_Idiv ? x / y : x % y), PsKind_Integer);
                        break;
                    }
                    case PsOp_Exp:
                        a = number(prF64Pow(a.number, b.number), PsKind_Real);
                        break;
                    default: {
                        // atan takes the numerator and the denominator, and gives degrees in [0, 360).
                        if (a.number == 0 && b.number == 0)
                            return false;
                        double degrees = prF64Atan2(a.number, b.number) * 180 / kPrF64Pi;
                        a = number(degrees < 0 ? degrees + 360 : degrees, PsKind_Real);
                        break;
                    }
                }
                break;
            }
            case PsOp_And:
            case PsOp_Or:
            case PsOp_Xor:
            case PsOp_Bitshift: {
                if (!need(2))
                    return false;
                PsValue b = stack[--count];
                PsValue& a = stack[count - 1];
                if (op == PsOp_Bitshift) {
                    if (!isInteger(a) || !isInteger(b))
                        return false;
                    int64_t x = int64_t(a.number);
                    int64_t shift = int64_t(b.number);
                    // A shift of all of the bits or more leaves none.
                    int64_t shifted = 0;
                    if (shift >= 0 && shift < 63)
                        shifted = int64_t(uint64_t(x) << shift);
                    else if (shift < 0 && -shift < 63)
                        shifted = int64_t(uint64_t(x) >> -shift);
                    a.number = double(int32_t(shifted));
                    break;
                }
                if (a.kind != b.kind || a.kind == PsKind_Real)
                    return false;
                int64_t x = int64_t(a.number);
                int64_t y = int64_t(b.number);
                int64_t result = op == PsOp_And ? (x & y) : op == PsOp_Or ? (x | y) : (x ^ y);
                a.number = double(result);
                break;
            }
            case PsOp_Not: {
                if (!need(1) || stack[count - 1].kind == PsKind_Real)
                    return false;
                PsValue& a = stack[count - 1];
                a.number = a.kind == PsKind_Boolean ? (a.number == 0 ? 1 : 0) : double(~int64_t(a.number));
                break;
            }
            case PsOp_Eq:
            case PsOp_Ne:
            case PsOp_Ge:
            case PsOp_Gt:
            case PsOp_Le:
            case PsOp_Lt: {
                if (!need(2))
                    return false;
                PsValue b = stack[--count];
                PsValue& a = stack[count - 1];
                if ((a.kind == PsKind_Boolean) != (b.kind == PsKind_Boolean))
                    return false;
                bool result = false;
                switch (op) {
                    case PsOp_Eq:
                        result = a.number == b.number;
                        break;
                    case PsOp_Ne:
                        result = a.number != b.number;
                        break;
                    case PsOp_Ge:
                        result = a.number >= b.number;
                        break;
                    case PsOp_Gt:
                        result = a.number > b.number;
                        break;
                    case PsOp_Le:
                        result = a.number <= b.number;
                        break;
                    default:
                        result = a.number < b.number;
                        break;
                }
                a = number(result ? 1 : 0, PsKind_Boolean);
                break;
            }
            case PsOp_Dup:
                if (!need(1) || count >= kStackSize)
                    return false;
                stack[count] = stack[count - 1];
                ++count;
                break;
            case PsOp_Exch: {
                if (!need(2))
                    return false;
                PsValue a = stack[count - 1];
                stack[count - 1] = stack[count - 2];
                stack[count - 2] = a;
                break;
            }
            case PsOp_Pop:
                if (!need(1))
                    return false;
                --count;
                break;
            case PsOp_Copy:
            case PsOp_Index: {
                if (!need(1) || !isInteger(stack[count - 1]))
                    return false;
                int64_t n = int64_t(stack[--count].number);
                if (n < 0)
                    return false;
                if (op == PsOp_Index) {
                    if (uint64_t(n) >= count)
                        return false;
                    stack[count] = stack[count - 1 - uint32_t(n)];
                    ++count;
                    break;
                }
                if (uint64_t(n) > count || count + uint64_t(n) > kStackSize)
                    return false;
                for (uint32_t i = 0; i < uint32_t(n); ++i)
                    stack[count + i] = stack[count - uint32_t(n) + i];
                count += uint32_t(n);
                break;
            }
            case PsOp_Roll: {
                if (!need(2) || !isInteger(stack[count - 1]) || !isInteger(stack[count - 2]))
                    return false;
                int64_t j = int64_t(stack[--count].number);
                int64_t n = int64_t(stack[--count].number);
                if (n < 0 || uint64_t(n) > count)
                    return false;
                if (n == 0)
                    break;
                j %= n;
                if (j < 0)
                    j += n;
                PsValue rolled[kStackSize];
                uint32_t base = count - uint32_t(n);
                for (uint32_t i = 0; i < uint32_t(n); ++i)
                    rolled[(i + uint32_t(j)) % uint32_t(n)] = stack[base + i];
                for (uint32_t i = 0; i < uint32_t(n); ++i)
                    stack[base + i] = rolled[i];
                break;
            }
            default:
                return false;
        }
    }
    return true;
}

} // namespace

const PdfFunction* PR_NULLABLE pdfFunctionCreate(PrPdfFile* file, const PrPdfValue& value, Arena& arena) {
    return create(file, value, arena, 0);
}

uint32_t pdfFunctionInputs(const PdfFunction& function) {
    return function.inputs;
}

uint32_t pdfFunctionOutputs(const PdfFunction& function) {
    return function.outputs;
}

void pdfFunctionEvaluate(const PdfFunction& function, const float* inputs, float* outputs) {
    float x[kPdfFunctionMaxInputs];
    for (uint32_t i = 0; i < function.inputs; ++i)
        x[i] = clampTo(inputs[i], function.domain[2 * i], function.domain[2 * i + 1]);
    switch (function.kind) {
        case PdfFunctionKind_Sampled:
            evaluateSampled(function, x, outputs);
            break;
        case PdfFunctionKind_Exponential: {
            double power = prF64Pow(double(x[0]), double(function.exponent));
            if (!prF64IsFinite(power))
                power = 0;
            for (uint32_t j = 0; j < function.outputs; ++j)
                outputs[j] = float(double(function.c0[j]) + power * double(function.c1[j] - function.c0[j]));
            break;
        }
        case PdfFunctionKind_Stitching:
            evaluateStitching(function, x[0], outputs);
            break;
        case PdfFunctionKind_Calculator: {
            PsValue stack[kStackSize];
            uint32_t count = function.inputs;
            for (uint32_t i = 0; i < count; ++i)
                stack[i] = PsValue{double(x[i]), PsKind_Real};
            // A program that leaves more values than outputs is in error (7.10.5.3), and its outputs are the values on
            // top, as other readers take them. One that fails, or leaves too few numbers, gives the bottom of the
            // range.
            bool ok = run(function, stack, count) && count >= function.outputs;
            const PsValue* results = stack + (ok ? count - function.outputs : 0);
            for (uint32_t j = 0; j < function.outputs; ++j) {
                bool numeric = ok && results[j].kind != PsKind_Boolean;
                outputs[j] = numeric ? float(results[j].number) : function.range[2 * j];
            }
            break;
        }
        case PdfFunctionKind_Array:
            for (uint32_t j = 0; j < function.partCount; ++j)
                pdfFunctionEvaluate(*function.parts[j], x, outputs + j);
            return;
    }
    if (function.hasRange) {
        for (uint32_t j = 0; j < function.outputs; ++j)
            outputs[j] = clampTo(outputs[j], function.range[2 * j], function.range[2 * j + 1]);
    }
}

void pdfFunctionTransfer(const PdfFunction& function, uint32_t output, Arena& arena, PrDrawTransfer* out) {
    PR_ASSERT(function.inputs == 1 && output < function.outputs);
    *out = PrDrawTransfer{};
    if (function.kind == PdfFunctionKind_Array) {
        pdfFunctionTransfer(*function.parts[output], 0, arena, out);
        return;
    }
    // The function's values over [0, 1] are its own where its domain holds [0, 1] and nothing clamps them: neither its
    // range nor the transfer's [0, 1].
    bool whole = function.domain[0] <= 0 && function.domain[1] >= 1;
    float low = function.hasRange ? prF32Max(0, function.range[2 * output]) : 0;
    float high = function.hasRange ? prF32Min(1, function.range[2 * output + 1]) : 1;
    auto within = [&](float value) { return value >= low && value <= high; };
    if (whole && function.kind == PdfFunctionKind_Exponential && function.exponent > 0) {
        // Monotonic between its ends, so the ends bound it.
        float c0 = function.c0[output];
        float c1 = function.c1[output];
        if (within(c0) && within(c1)) {
            if (function.exponent == 1) {
                out->kind = PrDrawTransferKind_Linear;
                out->slope = c1 - c0;
                out->intercept = c0;
            } else {
                out->kind = PrDrawTransferKind_Gamma;
                out->amplitude = c1 - c0;
                out->exponent = function.exponent;
                out->offset = c0;
            }
            return;
        }
    }
    if (function.kind == PdfFunctionKind_Sampled && function.domain[0] == 0 && function.domain[1] == 1 &&
            function.size[0] >= 2 && function.encode[0] == 0 && function.encode[1] == float(function.size[0] - 1)) {
        // Linear interpolation between samples at even steps over [0, 1], which a Table is.
        uint32_t count = function.size[0];
        float* values = arena.alloc<float>(count);
        bool exact = true;
        for (uint32_t i = 0; i < count && exact; ++i) {
            values[i] = interpolate(function.samples[size_t(i) * function.outputs + output], 0, 1,
                function.decode[2 * output], function.decode[2 * output + 1]);
            exact = within(values[i]);
        }
        if (exact) {
            out->kind = PrDrawTransferKind_Table;
            out->values = values;
            out->valueCount = count;
            return;
        }
    }
    float* values = arena.alloc<float>(kPdfFunctionTransferSamples);
    float outputs[kPdfFunctionMaxOutputs];
    for (uint32_t i = 0; i < kPdfFunctionTransferSamples; ++i) {
        float x = float(i) / float(kPdfFunctionTransferSamples - 1);
        pdfFunctionEvaluate(function, &x, outputs);
        values[i] = clampTo(outputs[output], 0, 1);
    }
    out->kind = PrDrawTransferKind_Table;
    out->values = values;
    out->valueCount = kPdfFunctionTransferSamples;
}

} // namespace pr_impl
