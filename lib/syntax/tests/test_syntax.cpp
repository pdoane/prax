// The interface of syntax: the registry's lookups and categories, and the dispatch to a language's trees.

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/memory.h"
#include "pr/syntax.h"
#include "pr/syntax_backend.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestSyntaxCApi(void);

namespace pr_impl {

namespace {

// A language whose tree names each run of digits `number`, and counts its updates.
struct DigitTree : PrSyntaxTree {
    PrSyntaxRegistry* registry;
    PrTextEditBuffer* buffer;
    uint32_t updates;
};

void digitDestroy(PrSyntaxTree* tree) {
    prMemoryFree(tree);
}

bool digitUpdate(PrSyntaxTree* tree, double) {
    static_cast<DigitTree*>(tree)->updates += 1;
    return true;
}

uint32_t digitSpans(PrSyntaxTree* tree, uint32_t start, uint32_t end, PrSyntaxSpan* PR_NULLABLE out, uint32_t capacity) {
    DigitTree* h = static_cast<DigitTree*>(tree);
    PrStringView text = prTextEditBufferText(h->buffer);
    PrSyntaxCategory number = prSyntaxRegistryCategoryIntern(h->registry, "number");
    uint32_t count = 0;
    uint32_t i = start;
    while (i < end) {
        if (text.data[i] < '0' || text.data[i] > '9') {
            ++i;
            continue;
        }
        uint32_t from = i;
        while (i < text.size && text.data[i] >= '0' && text.data[i] <= '9')
            ++i;
        if (count < capacity)
            out[count] = PrSyntaxSpan{from, i, number};
        ++count;
    }
    return count;
}

PrSyntaxTree* digitCreate(const PrSyntaxLanguage*, PrSyntaxRegistry* registry, PrTextEditBuffer* buffer, const PrClock*) {
    DigitTree* h = allocZeroed<DigitTree>();
    h->destroyFn = digitDestroy;
    h->updateFn = digitUpdate;
    h->spansFn = digitSpans;
    h->registry = registry;
    h->buffer = buffer;
    return h;
}

const PrStringView kDigitMediaTypes[] = {"text/x-digits", "+digits"};
const PrStringView kOtherMediaTypes[] = {"application/vnd.count+digits", "text/x-digits"};

const PrSyntaxLanguage kDigits{
    .name = "digits",
    .mediaTypes = kDigitMediaTypes,
    .mediaTypeCount = 2,
    .create = digitCreate,
};

const PrSyntaxLanguage kOther{
    .name = "other",
    .mediaTypes = kOtherMediaTypes,
    .mediaTypeCount = 2,
    .create = digitCreate,
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public header compiles as C") {
    CHECK(prTestSyntaxCApi() == 0);
}

TEST_CASE("a registry finds a language by name, in any case, and lists its languages in order") {
    PrSyntaxRegistry* registry = prSyntaxRegistryCreate();
    CHECK(prSyntaxRegistryFind(registry, "digits") == nullptr);
    CHECK(prSyntaxRegistryLanguageCount(registry) == 0);
    prSyntaxRegistryAdd(registry, &kDigits);
    prSyntaxRegistryAdd(registry, &kOther);
    CHECK(prSyntaxRegistryFind(registry, "Digits") == &kDigits);
    CHECK(prSyntaxRegistryFind(registry, "other") == &kOther);
    REQUIRE(prSyntaxRegistryLanguageCount(registry) == 2);
    CHECK(prSyntaxRegistryLanguage(registry, 0) == &kDigits);
    CHECK(prSyntaxRegistryLanguage(registry, 1) == &kOther);
    prSyntaxRegistryDestroy(registry);
}

TEST_CASE("a registry finds a language by a media type's essence, and then by its structured syntax suffix") {
    PrSyntaxRegistry* registry = prSyntaxRegistryCreate();
    prSyntaxRegistryAdd(registry, &kDigits);
    CHECK(prSyntaxRegistryFromMediaType(registry, "Text/X-Digits") == &kDigits);
    CHECK(prSyntaxRegistryFromMediaType(registry, " text/x-digits ; charset=utf-8") == &kDigits);
    CHECK(prSyntaxRegistryFromMediaType(registry, "model/scene+digits") == &kDigits);
    CHECK(prSyntaxRegistryFromMediaType(registry, "text/plain") == nullptr);
    CHECK(prSyntaxRegistryFromMediaType(registry, "+digits") == nullptr);
    CHECK(prSyntaxRegistryFromMediaType(registry, "") == nullptr);
    // An essence that one language lists wins over a suffix that another lists, and a language added later wins an
    // essence that both list.
    prSyntaxRegistryAdd(registry, &kOther);
    CHECK(prSyntaxRegistryFromMediaType(registry, "application/vnd.count+digits") == &kOther);
    CHECK(prSyntaxRegistryFromMediaType(registry, "model/scene+digits") == &kDigits);
    CHECK(prSyntaxRegistryFromMediaType(registry, "text/x-digits") == &kOther);
    prSyntaxRegistryDestroy(registry);
}

TEST_CASE("a registry gives each category name one number") {
    PrSyntaxRegistry* registry = prSyntaxRegistryCreate();
    PrSyntaxCategory keyword = prSyntaxRegistryCategoryIntern(registry, "keyword");
    PrSyntaxCategory method = prSyntaxRegistryCategoryIntern(registry, "function.method");
    CHECK(keyword != method);
    CHECK(prSyntaxRegistryCategoryIntern(registry, "keyword") == keyword);
    CHECK(prSyntaxRegistryCategoryCount(registry) == 2);
    CHECK(prSyntaxRegistryCategoryName(registry, method) == "function.method");
    prSyntaxRegistryDestroy(registry);
}

TEST_CASE("a tree calls its language's functions") {
    PrSyntaxRegistry* registry = prSyntaxRegistryCreate();
    PrTextEditBuffer* buffer = prTextEditBufferCreate("a 12 b 345");
    PrSyntaxTree* h = prSyntaxTreeCreate(&kDigits, registry, buffer, manualClock());
    CHECK(prSyntaxTreeUpdate(h, kPrF64Infinity));
    CHECK(static_cast<DigitTree*>(h)->updates == 1);
    CHECK_FALSE(prSyntaxTreeIsPending(h));
    PrSyntaxSpan spans[4] = {};
    REQUIRE(prSyntaxTreeSpans(h, 0, 10, spans, 4) == 2);
    CHECK(spans[1].start == 7);
    CHECK(spans[1].end == 10);
    CHECK(prSyntaxRegistryCategoryName(registry, spans[0].category) == "number");
    prSyntaxTreeDestroy(h);
    prSyntaxTreeDestroy(nullptr);
    prTextEditBufferDestroy(buffer);
    prSyntaxRegistryDestroy(registry);
}
