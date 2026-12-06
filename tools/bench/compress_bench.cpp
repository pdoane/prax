// compress_bench: what decoding, encoding and checksums cost in lib/compress's built-in codec. ./dev.sh bench compress
// runs it over a stylesheet and a font, and ./dev.sh bench compress-corpus over the Silesia corpus with its encoders.
//
// A decode case decodes one input's stream in one format whole, into a buffer that holds it. The streams are the ones
// that the reference encoders write, which ./dev.sh compare compress keeps in the stream cache (--streams) as
// "<input>-<size>.<kind>.<encoder>", where the encoder names the library and its version. A case whose stream is not
// cached is left out, and said so. An encode case, with --encode, encodes one input whole at one of lib/compress's
// levels. A checksum case, with --encode too, computes one input's CRC-32, Adler-32 or XXH64. A row is the cost of one
// case: {"engine": "prax", "name", "time", "counts", "bytes"}, where "bytes" is the input's size, and an encode row has
// "size", the bytes it wrote. The rows are a JSON array, and the name is "<input> <case>". With more than one input,
// the rows named "all <case>" hold the total over the inputs.
//
// Before a case is measured, its output is checked: what the decoder writes against the input, and what the encoder
// writes by decoding it again. A mismatch is reported, and fails the run.
//
// Usage: compress_bench [--input PATH]... [--small BYTES] [--encode] [--streams DIR] [--repeat CASE] [CASE]...
//
// Each --input is a file, whose name names its cases. --small adds an input of the first BYTES bytes of the first file,
// named "<file>@<BYTES>". Measures the cases whose names start with one of the CASE arguments, or every case. --repeat
// runs one case over and over for kHarnessRepeatSeconds, so that a profiler can sample it. It prints nothing.

#include "pr/checksum.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/text_buffer.h"
#include "pr/xxh64.h"

#include "tools/harness/harness.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace harness;
using namespace pr;

namespace {

struct Input {
    std::string name;
    std::vector<uint8_t> bytes;
};

// What a case does: decode a cached stream, encode at lib/compress's `level`, or compute a checksum.
enum {
    Work_Decode,
    Work_Encode,
    Work_Crc32,
    Work_Adler32,
    Work_Xxh64,
};
typedef uint8_t Work;

struct Kind {
    const char* name;
    PrCompressFormat format;
    Work work;
    PrCompressLevel level;      // of an encode case
};

// The kinds of case, whose decode cases are named as ./dev.sh compare compress names the streams it caches.
constexpr Kind kKinds[] = {
    {"deflate", PrCompressFormat_Deflate, Work_Decode, 0},
    {"gzip", PrCompressFormat_Gzip, Work_Decode, 0},
    {"brotli-5", PrCompressFormat_Brotli, Work_Decode, 0},
    {"brotli-11", PrCompressFormat_Brotli, Work_Decode, 0},
    {"lzfse", PrCompressFormat_Lzfse, Work_Decode, 0},
    {"zstd-3", PrCompressFormat_Zstd, Work_Decode, 0},
    {"zstd-19", PrCompressFormat_Zstd, Work_Decode, 0},
    {"deflate-encode fast", PrCompressFormat_Zlib, Work_Encode, PrCompressLevel_Fast},
    {"deflate-encode default", PrCompressFormat_Zlib, Work_Encode, PrCompressLevel_Default},
    {"deflate-encode small", PrCompressFormat_Zlib, Work_Encode, PrCompressLevel_Small},
    {"zstd-encode fast", PrCompressFormat_Zstd, Work_Encode, PrCompressLevel_Fast},
    {"zstd-encode default", PrCompressFormat_Zstd, Work_Encode, PrCompressLevel_Default},
    {"zstd-encode small", PrCompressFormat_Zstd, Work_Encode, PrCompressLevel_Small},
    {"crc32", PrCompressFormat_Gzip, Work_Crc32, 0},
    {"adler32", PrCompressFormat_Zlib, Work_Adler32, 0},
    {"xxh64", PrCompressFormat_Zstd, Work_Xxh64, 0},
};

// A case: one input in one kind, and for a decode case, its stream.
struct Case {
    std::string name;
    const Input* input;
    const Kind* kind;
    std::vector<uint8_t> stream;
};

// Returns the stream that the cache in `directory` holds for `kind` of `input`, or nothing. A stream that more than one
// encoder version wrote is read from the newest.
std::vector<uint8_t> cachedStream(const char* PR_NULLABLE directory, const Kind& kind, const Input& input) {
    if (directory == nullptr)
        return {};
    std::string prefix = input.name + "-" + std::to_string(input.bytes.size()) + "." + kind.name + ".";
    std::error_code error;
    std::filesystem::path newest;
    std::filesystem::file_time_type newestTime{};
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(directory, error)) {
        std::string file = entry.path().filename().string();
        if (file.compare(0, prefix.size(), prefix) != 0)
            continue;
        std::filesystem::file_time_type time = entry.last_write_time(error);
        if (newest.empty() || time > newestTime) {
            newest = entry.path();
            newestTime = time;
        }
    }
    if (newest.empty())
        return {};
    PrTextBuffer file{};
    if (!harnessReadFile(&file, newest.string().c_str()))
        return {};
    const uint8_t* data = reinterpret_cast<const uint8_t*>(file.data);
    std::vector<uint8_t> bytes(data, data + file.size);
    prTextBufferReset(&file);
    return bytes;
}

// Decodes `stream` in `format` into `out`. Returns false if the decoder fails or writes other than `expected` bytes.
bool decode(const PrCompressCodecSet* codec, PrCompressFormat format, const std::vector<uint8_t>& stream,
        std::vector<uint8_t>* out, size_t expected) {
    PrCompressRead read{};
    PrStatus status = prCompressCodecSetDecode(codec, format, PrByteView(stream), out->data(), out->size(), &read);
    return status == PrStatus_Ok && read.progress == PrCompressProgress_Done && read.written == expected;
}

// Encodes a case's input into `out`. Returns the bytes written, or zero if it failed.
size_t encode(const PrCompressCodecSet* codec, const Case& test, std::vector<uint8_t>* out) {
    const std::vector<uint8_t>& in = test.input->bytes;
    if (prCompressCodecSetEncodeBound(codec, test.kind->format, in.size()) > out->size())
        return 0;
    size_t written = 0;
    PrStatus status = prCompressCodecSetEncode(codec, test.kind->format, test.kind->level, PrByteView(in), out->data(), &written);
    return status == PrStatus_Ok ? written : 0;
}

uint64_t checksum(const Case& test) {
    PrByteView in(test.input->bytes);
    if (test.kind->work == Work_Crc32)
        return prCrc32Update(0, in);
    if (test.kind->work == Work_Xxh64)
        return prXxh64(in, 0);
    return prAdler32Update(1, in);
}

bool selected(const std::string& name, const std::vector<const char*>& prefixes) {
    if (prefixes.empty())
        return true;
    for (const char* prefix : prefixes) {
        if (name.compare(0, strlen(prefix), prefix) == 0)
            return true;
    }
    return false;
}

void writeRow(bool first, const std::string& name, const HarnessCounters& cost, size_t bytes, size_t size) {
    PrTextBuffer row{};
    prTextBufferAppend(&row, first ? "\n  {\"engine\": \"prax\", \"name\": " : ",\n  {\"engine\": \"prax\", \"name\": ");
    harnessWriteString(&row, name);
    harnessAppendFormat(&row, ", \"time\": %.9g, \"bytes\": %zu", cost.millis, bytes);
    if (size != 0)
        harnessAppendFormat(&row, ", \"size\": %zu", size);
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    printf("%.*s", int(row.size), row.data);
    prTextBufferReset(&row);
}

// The total over the inputs of one kind of case.
struct Total {
    HarnessCounters cost;
    size_t bytes;
    size_t size;
    uint32_t cases;
};

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    const char* repeated = nullptr;
    const char* streams = nullptr;
    bool encoding = false;
    size_t small = 0;
    std::vector<const char*> paths;
    std::vector<const char*> prefixes;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--input") == 0 && i + 1 < argc)
            paths.push_back(argv[++i]);
        else if (strcmp(argv[i], "--small") == 0 && i + 1 < argc)
            small = size_t(strtoull(argv[++i], nullptr, 10));
        else if (strcmp(argv[i], "--streams") == 0 && i + 1 < argc)
            streams = argv[++i];
        else if (strcmp(argv[i], "--encode") == 0)
            encoding = true;
        else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc)
            repeated = argv[++i];
        else
            prefixes.push_back(argv[i]);
    }

    std::vector<Input> inputs;
    PrTextBuffer file{};
    for (const char* path : paths) {
        if (!harnessReadFile(&file, path)) {
            fprintf(stderr, "cannot read %s\n", path);
            return 1;
        }
        PrStringView name = harnessFileName(path);
        const uint8_t* data = reinterpret_cast<const uint8_t*>(file.data);
        inputs.push_back(Input{std::string(name.data, name.size), std::vector<uint8_t>(data, data + file.size)});
    }
    prTextBufferReset(&file);
    if (small != 0 && !inputs.empty() && inputs[0].bytes.size() > small) {
        const std::vector<uint8_t>& whole = inputs[0].bytes;
        inputs.push_back(Input{
            inputs[0].name + "@" + std::to_string(small),
            std::vector<uint8_t>(whole.begin(), whole.begin() + ptrdiff_t(small)),
        });
    }

    PrCompressCodecSet* codec = prCompressCodecSetCreateDefault();
    if (codec == nullptr)
        return 1;
    std::vector<Case> cases;
    // Room for the input, or for the stream of an input that does not compress.
    std::vector<uint8_t> output;
    uint32_t uncached = 0;
    for (const Input& input : inputs) {
        size_t room = input.bytes.size() + input.bytes.size() / 8 + 4096;
        if (room > output.size())
            output.resize(room);
        for (const Kind& kind : kKinds) {
            Case test{input.name + " " + kind.name, &input, &kind, {}};
            if (kind.work != Work_Decode) {
                if (encoding)
                    cases.push_back(std::move(test));
                continue;
            }
            if (!selected(test.name, prefixes) && !selected("all " + std::string(kind.name), prefixes) &&
                    (repeated == nullptr || test.name != repeated))
                continue;
            test.stream = cachedStream(streams, kind, input);
            if (test.stream.empty())
                ++uncached;
            else
                cases.push_back(std::move(test));
        }
    }
    if (uncached != 0)
        fprintf(stderr, "%u decode cases have no cached stream; ./dev.sh compare compress writes them\n", uncached);

    // What the checksums come to, so that computing them is not optimized away.
    uint64_t sums = 0;
    auto run = [&](const Case& test) {
        if (test.kind->work == Work_Encode)
            encode(codec, test, &output);
        else if (test.kind->work == Work_Decode)
            decode(codec, test.kind->format, test.stream, &output, test.input->bytes.size());
        else
            sums += checksum(test);
    };

    if (repeated != nullptr) {
        for (const Case& test : cases) {
            if (test.name == repeated) {
                harnessRepeat([&] { run(test); });
                return 0;
            }
        }
        fprintf(stderr, "no case named %s\n", repeated);
        return 1;
    }

    bool failed = false;
    bool first = true;
    std::vector<Total> totals(countOf(kKinds), Total{});
    printf("[");
    for (const Case& test : cases) {
        bool all = selected("all " + std::string(test.kind->name), prefixes);
        if (!selected(test.name, prefixes) && !all)
            continue;
        size_t size = 0;
        if (test.kind->work == Work_Encode) {
            size = encode(codec, test, &output);
            if (size == 0)
                continue;   // a format that lib/compress does not encode
            std::vector<uint8_t> encoded(output.begin(), output.begin() + ptrdiff_t(size));
            std::vector<uint8_t> decoded(test.input->bytes.size() + 1);
            if (!decode(codec, test.kind->format, encoded, &decoded, test.input->bytes.size()) ||
                    memcmp(decoded.data(), test.input->bytes.data(), test.input->bytes.size()) != 0) {
                fprintf(stderr, "%s: the encoder's stream does not decode to the input\n", test.name.c_str());
                failed = true;
                continue;
            }
        } else if (test.kind->work == Work_Decode) {
            memset(output.data(), 0, output.size());
            if (!decode(codec, test.kind->format, test.stream, &output, test.input->bytes.size()) ||
                    memcmp(output.data(), test.input->bytes.data(), test.input->bytes.size()) != 0) {
                fprintf(stderr, "%s: the stream decodes wrongly\n", test.name.c_str());
                failed = true;
                continue;
            }
        }
        HarnessCounters cost = harnessMeasure([&] { run(test); });
        if (selected(test.name, prefixes)) {
            writeRow(first, test.name, cost, test.input->bytes.size(), size);
            first = false;
        }
        Total& total = totals[size_t(test.kind - kKinds)];
        total.cost = harnessSum(total.cost, cost);
        total.bytes += test.input->bytes.size();
        total.size += size;
        total.cases += 1;
    }
    if (inputs.size() > 1) {
        for (size_t k = 0; k < countOf(kKinds); ++k) {
            const Total& total = totals[k];
            if (total.cases < 2)
                continue;
            writeRow(first, "all " + std::string(kKinds[k].name), total.cost, total.bytes, total.size);
            first = false;
        }
    }
    printf("\n]\n");
    if (sums == 1)
        fprintf(stderr, "every checksum came to one\n");
    prCompressCodecSetDestroy(codec);
    return failed ? 1 : 0;
}
