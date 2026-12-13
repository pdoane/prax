// Mail searches (pr/mail_search.h).

#include "pr/mail_search.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/memory.h"
#include "pr/mime_header.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/unicode.h"

namespace pr_impl {

struct MailSearch {
    RawArray<PrRawString> words;    // case-folded
    PrTextBuffer text;              // the case-folded text of the most recently read message
    PrTextBuffer shown;             // an address list with its encoded words decoded
};

} // namespace pr_impl

using namespace pr_impl;

struct PrMailSearch : MailSearch {};

PrMailSearch* prMailSearchCreate(PrStringView text) {
    PrMailSearch* search = allocZeroed<PrMailSearch>();
    PrTextBuffer folded = {};
    for (size_t at = 0; at < text.size;) {
        while (at < text.size && prAsciiIsSpace(text.data[at]))
            ++at;
        size_t end = at;
        while (end < text.size && !prAsciiIsSpace(text.data[end]))
            ++end;
        if (end > at) {
            prTextBufferResize(&folded, 0);
            prUnicodeFoldText(prStringSlice(text, at, end - at), &folded);
            search->words.push(prRawStringCopy(prTextBufferView(&folded)));
        }
        at = end;
    }
    prTextBufferReset(&folded);
    return search;
}

void prMailSearchDestroy(PrMailSearch* PR_NULLABLE search) {
    if (search == nullptr)
        return;
    for (PrRawString& word : search->words)
        prRawStringReset(&word);
    search->words.reset();
    prTextBufferReset(&search->text);
    prTextBufferReset(&search->shown);
    prMemoryFree(search);
}

uint32_t prMailSearchWordCount(const PrMailSearch* search) {
    return search->words.count;
}

PrStringView prMailSearchWord(const PrMailSearch* search, uint32_t index) {
    return prRawStringView(&search->words.data[index]);
}

bool prMailSearchMatches(PrMailSearch* search, const PrMailSummary* message) {
    if (search->words.count == 0)
        return true;
    // Decode a list only if it contains an encoded word, as a non-ASCII name does.
    prTextBufferResize(&search->text, 0);
    const PrStringView lists[] = {
        message->from, message->sender, message->replyTo, message->to, message->cc,
        message->bcc,
    };
    for (PrStringView list : lists) {
        if (prStringFind(list, "=?") != list.size) {
            prTextBufferResize(&search->shown, 0);
            prMimeHeaderAppendShown(list, PrMimeAddressShow_Full, &search->shown);
            prUnicodeFoldText(prTextBufferView(&search->shown), &search->text);
        } else {
            prUnicodeFoldText(list, &search->text);
        }
        prTextBufferAppendChar(&search->text, '\n');
    }
    prUnicodeFoldText(message->subject, &search->text);
    PrStringView text = prTextBufferView(&search->text);
    for (const PrRawString& word : search->words) {
        if (prStringFind(text, prRawStringView(&word)) == text.size)
            return false;
    }
    return true;
}
