// Syntax: the registry of languages and category names, and the dispatch to a language's syntax trees.

#include "pr/syntax.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/atom_table.h"
#include "pr/mime.h"
#include "pr/raw_array.h"
#include "pr/regex.h"
#include "pr/string_ops.h"
#include "pr/syntax_backend.h"

namespace pr_impl {

namespace {

// The languages that a registry holds, and the category names that its trees have given, each an atom that is its
// PrSyntaxCategory.
struct SyntaxRegistry {
    RawArray<const PrSyntaxLanguage*> languages;
    RawArray<PrRegex*> namePatterns;   // by index of `languages`: its name pattern, or null for none
    AtomTable categories;
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrSyntaxRegistry : SyntaxRegistry {};

PrSyntaxRegistry* prSyntaxRegistryCreate(void) {
    return allocZeroed<PrSyntaxRegistry>();
}

void prSyntaxRegistryDestroy(PrSyntaxRegistry* PR_NULLABLE registry) {
    if (registry == nullptr)
        return;
    atomTableReset(&registry->categories);
    for (uint32_t i = 0; i < registry->namePatterns.count; ++i)
        prRegexRelease(registry->namePatterns.data[i]);
    registry->namePatterns.reset();
    registry->languages.reset();
    prMemoryFree(registry);
}

void prSyntaxRegistryAdd(PrSyntaxRegistry* registry, const PrSyntaxLanguage* language) {
    registry->languages.push(language);
    // A pattern that does not compile matches no name.
    PrRegex* pattern = nullptr;
    if (language->namePattern.size != 0)
        prRegexCreate(language->namePattern, nullptr, &pattern);
    registry->namePatterns.push(pattern);
}

const PrSyntaxLanguage* PR_NULLABLE prSyntaxRegistryFind(const PrSyntaxRegistry* registry, PrStringView name) {
    for (uint32_t i = registry->languages.count; i-- > 0;) {
        if (prAsciiEqualsFold(registry->languages.data[i]->name, name))
            return registry->languages.data[i];
    }
    // The names that an injection gives are short, so a name too long for the buffer matches no pattern.
    char lowered[64];
    if (name.size > sizeof(lowered))
        return nullptr;
    for (size_t i = 0; i < name.size; ++i)
        lowered[i] = prAsciiLower(name.data[i]);
    PrStringView folded{lowered, name.size};
    for (uint32_t i = registry->languages.count; i-- > 0;) {
        const PrRegex* pattern = registry->namePatterns.data[i];
        if (pattern != nullptr && prRegexSearch(pattern, folded, nullptr, 0))
            return registry->languages.data[i];
    }
    return nullptr;
}

uint32_t prSyntaxRegistryLanguageCount(const PrSyntaxRegistry* registry) {
    return registry->languages.count;
}

const PrSyntaxLanguage* prSyntaxRegistryLanguage(const PrSyntaxRegistry* registry, uint32_t index) {
    PR_ASSERT(index < registry->languages.count);
    return registry->languages.data[index];
}

const PrSyntaxLanguage* PR_NULLABLE prSyntaxRegistryFromMediaType(const PrSyntaxRegistry* registry, PrStringView type) {
    PrStringView essence = prMimeTypeEssenceFromString(type);
    if (essence.size == 0)
        return nullptr;
    // The suffix of a structured syntax is the last `+` of the subtype and what follows it.
    size_t slash = prStringFindByte(essence, '/');
    size_t plus = prStringFindLastByte(essence, '+');
    PrStringView suffix = plus != essence.size && slash < plus ? prStringFrom(essence, plus) : PrStringView{};
    const PrSyntaxLanguage* bySuffix = nullptr;
    for (uint32_t i = registry->languages.count; i-- > 0;) {
        const PrSyntaxLanguage* language = registry->languages.data[i];
        for (uint32_t k = 0; k < language->mediaTypeCount; ++k) {
            PrStringView listed = language->mediaTypes[k];
            if (!prStringStartsWith(listed, "+")) {
                if (prAsciiEqualsFold(listed, essence))
                    return language;
            } else if (bySuffix == nullptr && prAsciiEqualsFold(listed, suffix)) {
                bySuffix = language;
            }
        }
    }
    return bySuffix;
}

PrSyntaxCategory prSyntaxRegistryCategoryIntern(PrSyntaxRegistry* registry, PrStringView name) {
    return atomTableAdd(&registry->categories, name);
}

uint32_t prSyntaxRegistryCategoryCount(const PrSyntaxRegistry* registry) {
    return registry->categories.atoms.count;
}

PrStringView prSyntaxRegistryCategoryName(const PrSyntaxRegistry* registry, PrSyntaxCategory category) {
    PR_ASSERT(category < registry->categories.atoms.count);
    return atomTableText(&registry->categories, category);
}

PrSyntaxTree* prSyntaxTreeCreate(const PrSyntaxLanguage* language, PrSyntaxRegistry* registry, PrTextEditBuffer* buffer,
        const PrClock* clock) {
    return language->create(language, registry, buffer, clock);
}

void prSyntaxTreeDestroy(PrSyntaxTree* PR_NULLABLE tree) {
    if (tree != nullptr)
        tree->destroyFn(tree);
}

bool prSyntaxTreeUpdate(PrSyntaxTree* tree, double milliseconds) {
    return tree->updateFn(tree, milliseconds);
}

bool prSyntaxTreeIsPending(const PrSyntaxTree* tree) {
    return tree->pendingFn != nullptr && tree->pendingFn(tree);
}

uint32_t prSyntaxTreeSpans(PrSyntaxTree* tree, uint32_t start, uint32_t end,
        PrSyntaxSpan* PR_NULLABLE out, uint32_t capacity) {
    PR_ASSERT(start <= end);
    return tree->spansFn(tree, start, end, out, capacity);
}
