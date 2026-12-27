// What shaping text costs with each shaper backend that the build includes: a paragraph as one run, and the same text a
// word at a time, as text whose words are cached or change their style is shaped.
//
// ./dev.sh bench shape runs this and prints its rows.
//
// Usage: shape_bench [--engine NAME] [--loop SECONDS [--words]] [sample]...
//
// A sample is named by the start of its name, and every sample is measured by default. --engine measures one backend,
// by the name in its rows, and --loop shapes the paragraph of each sample over and over for that long instead, for a
// profile, or its words with --words. A row is a backend's measure of one sample: {"engine", "name": "<sample>
// <measure>", "time", "counts", "characters"}. Rows are written as a JSON array. A backend that does not shape a
// sample's script has no row for it.

#include "pr/blob_ref.h"
#include "pr/file.h"
#include "pr/font.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/string_view.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"

#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>

using namespace harness;
using namespace pr;

namespace {

struct Sample {
    const char* name;
    const char* file;
    PrTextDirection direction;
    PrScript script;
    const char* text;
};

// The first article of the Universal Declaration of Human Rights in each language, and a line of code.
constexpr Sample kSamples[] = {
    {
        "latin", "NotoSans.ttf", PrTextDirection_Ltr, PrScript_Latn,
        "All human beings are born free and equal in dignity and rights. They are endowed with reason and conscience "
            "and should act towards one another in a spirit of brotherhood. ",
    },
    {
        "latin-static", "Tinos.ttf", PrTextDirection_Ltr, PrScript_Latn,
        "All human beings are born free and equal in dignity and rights. They are endowed with reason and conscience "
            "and should act towards one another in a spirit of brotherhood. ",
    },
    {
        "latin-axes", "RobotoFlex.ttf", PrTextDirection_Ltr, PrScript_Latn,
        "All human beings are born free and equal in dignity and rights. They are endowed with reason and conscience "
            "and should act towards one another in a spirit of brotherhood. ",
    },
    {
        "vietnamese", "NotoSans.ttf", PrTextDirection_Ltr, PrScript_Latn,
        "Tất cả mọi người sinh ra đều được tự do và bình đẳng về nhân phẩm và quyền. Mọi con người đều được tạo hoá "
            "ban cho lý trí và lương tâm và cần phải đối xử với nhau trong tình bằng hữu. ",
    },
    {
        "code", "NotoSansMono.ttf", PrTextDirection_Ltr, PrScript_Latn,
        "for (uint32_t i = 0; i < count; ++i) { sum += data[i] != 0 ? data[i] : -1; } // the total of the values ",
    },
    {
        "cyrillic", "NotoSans.ttf", PrTextDirection_Ltr, PrScript_Cyrl,
        "Все люди рождаются свободными и равными в своем достоинстве и правах. Они наделены разумом и совестью и "
            "должны поступать в отношении друг друга в духе братства. ",
    },
    {
        "arabic", "NotoSansArabic.ttf", PrTextDirection_Rtl, PrScript_Arab,
        "يولد جميع الناس أحرارًا متساوين في الكرامة والحقوق. وقد وهبوا عقلًا وضميرًا وعليهم أن يعامل بعضهم بعضًا بروح الإخاء. ",
    },
    {
        "hebrew", "NotoSansHebrew.ttf", PrTextDirection_Rtl, PrScript_Hebr,
        "כל בני האדם נולדו בני חורין ושווים בערכם ובזכויותיהם. כולם חוננו בתבונה ובמצפון, לפיכך חובה עליהם לנהוג איש "
            "ברעהו ברוח של אחווה. ",
    },
    {
        "devanagari", "NotoSansDevanagari.ttf", PrTextDirection_Ltr, PrScript_Deva,
        "सभी मनुष्यों को गौरव और अधिकारों के मामले में जन्मजात स्वतन्त्रता और समानता प्राप्त है। उन्हें बुद्धि और अन्तरात्मा की देन प्राप्त है। ",
    },
    {
        "bengali", "NotoSansBengali.ttf", PrTextDirection_Ltr, PrScript_Beng,
        "সমস্ত মানুষ স্বাধীনভাবে সমান মর্যাদা এবং অধিকার নিয়ে জন্মগ্রহণ করে। তাঁদের বিবেক এবং বুদ্ধি আছে; "
            "সুতরাং সকলেরই একে অপরের প্রতি ভ্রাতৃত্বসুলভ মনোভাব নিয়ে আচরণ করা উচিত। ",
    },
    {
        "khmer", "NotoSansKhmer.ttf", PrTextDirection_Ltr, PrScript_Khmr,
        "មនុស្សទាំងអស់ កើតមកមានសេរីភាព និងសមភាព ក្នុងផ្នែកសេចក្ដីថ្លៃថ្នូរនិងសិទ្ធិ។ "
            "មនុស្ស មានវិចារណញ្ញាណនិងសតិសម្បជញ្ញៈជាប់ពីកំណើត ហើយគប្បីប្រព្រឹត្ដចំពោះគ្នាទៅវិញទៅមក ក្នុងស្មារតីភាតរភាពជាបងប្អូន។ ",
    },
    {
        "myanmar", "NotoSansMyanmar.ttf", PrTextDirection_Ltr, PrScript_Mymr,
        "လူတိုင်းသည် တူညီ လွတ်လပ်သော ဂုဏ်သိက္ခာဖြင့် လည်းကောင်း၊ "
            "တူညီလွတ်လပ်သော အခွင့်အရေးများဖြင့် လည်းကောင်း၊ မွေးဖွားလာသူများ ဖြစ်သည်။ ",
    },
    {
        "tibetan", "NotoSerifTibetan.ttf", PrTextDirection_Ltr, PrScript_Tibt,
        "འགྲོ་བ་མིའི་རིགས་རྒྱུད་ཡོངས་ལ་སྐྱེས་ཙམ་ཉིད་ནས་ཆེ་མཐོངས་དང༌། ཐོབ་ཐངགི་རང་དབང་འདྲ་མཉམ་དུ་ཡོད་ལ། ",
    },
    {
        "thai", "NotoSansThai.ttf", PrTextDirection_Ltr, PrScript_Thai,
        "มนุษย์ทั้งหลายเกิดมามีอิสระและเสมอภาคกันในเกียรติศักดิ์และสิทธิ ต่างมีเหตุผลและมโนธรรม ",
    },
    {
        "japanese", "NotoSansJP.ttf", PrTextDirection_Ltr, PrScript_Hira,
        "すべての人間は、生まれながらにして自由であり、かつ、尊厳と権利とについて平等である。人間は、理性と良心とを授けられており、互いに同胞の精神をもって行動しなければならない。",
    },
    {
        "korean", "NotoSansKR.ttf", PrTextDirection_Ltr, PrScript_Hang,
        "모든 인간은 태어날 때부터 자유로우며 그 존엄과 권리에 있어 동등하다. 인간은 천부적으로 이성과 양심을 부여받았으며 서로 형제애의 정신으로 행동하여야 한다. ",
    },
};

// The size of a paragraph.
constexpr size_t kParagraphBytes = 1500;

// Returns the words of `text`, each with the space after it. A script that writes no spaces has the text whole.
std::vector<PrStringView> wordsOf(PrStringView text) {
    std::vector<PrStringView> words;
    for (size_t at = 0; at < text.size;) {
        size_t end = at;
        while (end < text.size && text.data[end] != ' ')
            ++end;
        end = end < text.size ? end + 1 : end;
        words.push_back(PrStringView{text.data + at, end - at});
        at = end;
    }
    return words;
}

bool shape(PrTextShaper* shaper, const Sample& sample, const PrFont* font, PrStringView text, PrTextGlyphBuffer* out) {
    PrTextRun run{};
    run.font = font;
    run.text = text;
    run.direction = sample.direction;
    run.script = sample.script;
    return prTextShaperShape(shaper, &run, out) == PrStatus_Ok;
}

void writeRow(bool first, PrStringView engine, const std::string& name, const HarnessCounters& cost, size_t characters) {
    PrTextBuffer row{};
    prTextBufferAppend(&row, first ? "\n  {\"engine\": " : ",\n  {\"engine\": ");
    harnessWriteString(&row, engine);
    prTextBufferAppend(&row, ", \"name\": ");
    harnessWriteString(&row, name);
    harnessAppendFormat(&row, ", \"time\": %.9g, \"characters\": %zu", cost.millis, characters);
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    fwrite(row.data, 1, row.size, stdout);
    prTextBufferReset(&row);
}

struct Options {
    PrStringView engine;                    // the backend to measure, or empty for all of them
    double loopSeconds;                     // how long to shape each sample for a profile, or zero to measure it
    bool loopsWords;                        // and whether a word at a time
    std::vector<PrStringView> samples;      // the starts of the names of those to measure, or none for all of them
};

Options readOptions(int argc, char** argv) {
    Options options{};
    for (int i = 1; i < argc; ++i) {
        PrStringView argument = argv[i];
        if (argument == "--engine" && i + 1 < argc)
            options.engine = argv[++i];
        else if (argument == "--loop" && i + 1 < argc)
            options.loopSeconds = atof(argv[++i]);
        else if (argument == "--words")
            options.loopsWords = true;
        else
            options.samples.push_back(argument);
    }
    return options;
}

bool isNamed(const Sample& sample, const Options& options) {
    for (PrStringView name : options.samples) {
        if (prStringStartsWith(sample.name, name))
            return true;
    }
    return options.samples.empty();
}

} // namespace

int main(int argc, char** argv) {
    Options options = readOptions(argc, argv);
    bool first = true;
    printf("[");
    PrTextGlyphBuffer* glyphs = prTextGlyphBufferCreate();
    const PrBackendInterface* backends = prTextShaperSelectInterface();
    for (const Sample& sample : kSamples) {
        if (!isNamed(sample, options))
            continue;
        std::string path = std::string(PR_FONTS_DIR "/") + sample.file;
        const PrFont* font = nullptr;
        BlobRef bytes = BlobRef::adopt(prFileOpen(systemFiles(), path));
        if (!bytes || prFontCreate(bytes, 0, nullptr, &font) != PrStatus_Ok) {
            fprintf(stderr, "cannot read %s\n", path.c_str());
            return 1;
        }
        std::string paragraph;
        while (paragraph.size() < kParagraphBytes)
            paragraph += sample.text;
        std::vector<PrStringView> words = wordsOf(paragraph);
        size_t characters = prWtf8CodePointCount(paragraph);
        for (uint32_t backend = 1; backend < backends->count; ++backend) {
            PrStringView engine = backend == PrTextShaperBackend_Builtin ? "prax" : backends->names[backend];
            if (options.engine.size != 0 && options.engine != engine)
                continue;
            PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend(backend));
            if (shaper == nullptr)
                continue;
            auto shapeWords = [&] {
                for (PrStringView word : words)
                    shape(shaper, sample, font, word, glyphs);
            };
            bool isShaped = shape(shaper, sample, font, paragraph, glyphs);
            for (double end = harnessCounters().millis + options.loopSeconds * 1000; harnessCounters().millis < end;) {
                for (uint32_t i = 0; i < 100; ++i) {
                    if (options.loopsWords)
                        shapeWords();
                    else
                        shape(shaper, sample, font, paragraph, glyphs);
                }
            }
            if (isShaped && options.loopSeconds == 0) {
                HarnessCounters cost = harnessMeasure([&] { shape(shaper, sample, font, paragraph, glyphs); });
                writeRow(first, engine, std::string(sample.name) + " paragraph", cost, characters);
                first = false;
                cost = harnessMeasure(shapeWords);
                writeRow(first, engine, std::string(sample.name) + " words", cost, characters);
            }
            prTextShaperDestroy(shaper);
        }
        prFontRelease(font);
    }
    prTextGlyphBufferDestroy(glyphs);
    printf("\n]\n");
    return 0;
}
