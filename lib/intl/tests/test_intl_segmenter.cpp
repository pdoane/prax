#include "pr/intl_segmenter.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

namespace pr_impl {
namespace {

// Returns the segments of `text` at `granularity`, each between bars, and for words a star after each that is
// word-like.
String segments(PrIntlGranularity granularity, PrStringView text) {
    PrIntlSegmenter* segmenter = prIntlSegmenterCreate(prIntlLocaleFromId("en"), granularity);
    String out;
    for (size_t at = 0; at < text.size;) {
        size_t end = prIntlSegmenterNext(segmenter, text, at);
        PrStringView segment = prStringSlice(text, at, end - at);
        out.append(segment);
        if (granularity == PrIntlGranularity_Word && prIntlSegmentIsWordLike(segment))
            out.append("*");
        out.append("|");
        at = end;
    }
    prIntlSegmenterDestroy(segmenter);
    return out;
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("text divides into grapheme clusters, words and sentences, and a word with a letter or a number is word-like") {
    CHECK(segments(PrIntlGranularity_Grapheme, "é👨‍👩‍👧🇯🇵ก็") == "é|👨‍👩‍👧|🇯🇵|ก็|");
    CHECK(segments(PrIntlGranularity_Word, "Hello, world! 123 can't _a_") == "Hello*|,| |world*|!| |123*| |can't*| |_a_*|");
    // A symbol, an emoji and a number that is no digit are no words, and a digit of another script is.
    CHECK(segments(PrIntlGranularity_Word, "😀 👍🏽 ½ ① ٣ x²") == "😀| |👍🏽| |½| |①| |٣*| |x*|²|");
    CHECK(segments(PrIntlGranularity_Word, "Pi 3.14 is $5.") == "Pi*| |3.14*| |is*| |$|5*|.|");
    CHECK(segments(PrIntlGranularity_Word, "e.g. U.S.A. #tag @me foo_bar") ==
        "e.g*|.| |U.S.A*|.| |#|tag*| |@|me*| |foo_bar*|");
    CHECK(segments(PrIntlGranularity_Sentence, "Mr. Smith went. He said \"hi.\" Then left!  Okay? yes") ==
        "Mr. |Smith went. |He said \"hi.\" |Then left!  |Okay? |yes|");
}
