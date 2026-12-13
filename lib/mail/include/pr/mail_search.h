// Mail searches, which find the messages of a store (pr/mail_store.h) that contain words. A message matches if each of
// the search's words appears in its address fields, From, Sender, Reply-To, To, Cc and Bcc, whether or not they are
// shown, or in its subject, ignoring case (prUnicodeFoldText). Address fields are searched as written, with encoded
// words decoded (RFC 2047), so a word can match a non-ASCII name as well as an address.

#pragma once

#include "pr/base.h"
#include "pr/mail_store.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A search.
typedef struct PrMailSearch PrMailSearch;

// Creates a search for the whitespace-separated words of `text`. A search with no words matches every message.
PrMailSearch* prMailSearchCreate(PrStringView text);

// Frees the search.
void prMailSearchDestroy(PrMailSearch* PR_NULLABLE search);

// Returns the number of words in the search.
uint32_t prMailSearchWordCount(const PrMailSearch* search);

// Returns the case-folded word at `index`, which is below prMailSearchWordCount. The view remains valid as long as the
// search.
PrStringView prMailSearchWord(const PrMailSearch* search, uint32_t index);

// Returns true if `message` contains every word of the search. Use a search from one thread at a time, because it
// reuses a buffer for the text of each message.
bool prMailSearchMatches(PrMailSearch* search, const PrMailSummary* message);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
