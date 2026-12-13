// Parsed responses of an IMAP server (RFC 9051 section 7): statuses and their codes, and data about capabilities,
// mailboxes, messages and searches.
//
// A response's views are valid only during the callback that delivers it. Header text that a server sends in its
// encoded form, such as an envelope's subject, is decoded to UTF-8. Mailbox names are UTF-8, as IMAP4rev2 sends them.
//
// rfc9051 - https://www.rfc-editor.org/rfc/rfc9051
// rfc7162 - https://www.rfc-editor.org/rfc/rfc7162
// rfc8970 - https://www.rfc-editor.org/rfc/rfc8970

#pragma once

#include "pr/base.h"
#include "pr/date_time.h"
#include "pr/mime_header.h"
#include "pr/mime_message.h"
#include "pr/mime_transfer.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The index that stands for no body part.
PR_CONSTANT uint32_t kPrImapPartNone = 0xffffffffu;

// ---------------------------------------------------------------------------------------------------------------------
// Statuses

// The status of a status response (RFC 9051 section 7.1).
enum {
    PrImapStatus_Ok,
    PrImapStatus_No,
    PrImapStatus_Bad,
    PrImapStatus_Preauth,
    PrImapStatus_Bye,
};
typedef uint8_t PrImapStatus;

// The bracketed response code of a status response (RFC 9051 section 7.1), such as "[UIDVALIDITY 3857529045]".
typedef struct PrImapCode {
    PrStringView name;                      // in uppercase, such as "UIDVALIDITY", or empty if there is no code
    PrStringView text;                      // the code's arguments, as sent
    uint64_t number;                        // the first argument if it is a number, or zero
    const PrStringView* PR_NULLABLE atoms;  // the arguments as a list, for codes such as CAPABILITY and PERMANENTFLAGS
    uint32_t atomCount;
} PrImapCode;

// A status response, tagged or untagged.
typedef struct PrImapStatusResponse {
    PrImapStatus status;
    PrImapCode code;
    PrStringView text;      // the human-readable text after the code
} PrImapStatusResponse;

// ---------------------------------------------------------------------------------------------------------------------
// Mailboxes

// A mailbox in a LIST response (RFC 9051 section 7.3.1).
typedef struct PrImapMailbox {
    PrStringView name;
    char delimiter;                             // the hierarchy delimiter, or zero for a flat name
    const PrStringView* PR_NULLABLE attributes; // as sent, such as "\\HasChildren" or the special use "\\Sent"
    uint32_t attributeCount;
} PrImapMailbox;

// The items of a STATUS response.
enum {
    PrImapStatusItem_Messages = 1u << 0,
    PrImapStatusItem_UidNext = 1u << 1,
    PrImapStatusItem_UidValidity = 1u << 2,
    PrImapStatusItem_Unseen = 1u << 3,
    PrImapStatusItem_Deleted = 1u << 4,
    PrImapStatusItem_Size = 1u << 5,
    PrImapStatusItem_HighestModseq = 1u << 6,
};
typedef uint32_t PrImapStatusItems;

// A STATUS response (RFC 9051 section 7.2.4). `items` says which items it holds.
typedef struct PrImapMailboxStatus {
    PrStringView mailbox;
    PrImapStatusItems items;
    uint32_t messages;
    uint32_t uidNext;
    uint32_t uidValidity;
    uint32_t unseen;
    uint32_t deleted;
    uint64_t size;
    uint64_t highestModseq;
} PrImapMailboxStatus;

// ---------------------------------------------------------------------------------------------------------------------
// Messages

// The envelope of a message (RFC 9051 section 7.5.2), with its text decoded.
typedef struct PrImapEnvelope {
    PrStringView date;                      // the Date field as sent, for prMimeHeaderDate
    PrStringView subject;
    const PrMimeAddress* PR_NULLABLE from;
    uint32_t fromCount;
    const PrMimeAddress* PR_NULLABLE sender;
    uint32_t senderCount;
    const PrMimeAddress* PR_NULLABLE replyTo;
    uint32_t replyToCount;
    const PrMimeAddress* PR_NULLABLE to;
    uint32_t toCount;
    const PrMimeAddress* PR_NULLABLE cc;
    uint32_t ccCount;
    const PrMimeAddress* PR_NULLABLE bcc;
    uint32_t bccCount;
    PrStringView inReplyTo;                 // the In-Reply-To field as sent, for prMimeHeaderNextMessageId
    PrStringView messageId;                 // the Message-ID field as sent
} PrImapEnvelope;

// A part of a message's body structure (RFC 9051 section 7.5.2). Parts are in depth-first order, like PrMimePart: a
// part's children follow it, up to its `end`. A message/rfc822 part has one child, the body of the enclosed message.
typedef struct PrImapBodyPart {
    PrStringView section;               // such as "1.2" for BODY[1.2], or empty for a top-level multipart
    PrStringView type;                  // the media type in ASCII lowercase, such as "text/plain"
    PrStringView charset;               // the charset parameter, or the null view if there is none
    PrStringView filename;              // UTF-8, from the disposition's filename or the type's name, or null
    PrStringView contentId;             // without angle brackets, or the null view if there is none
    PrMimeTransferEncoding encoding;
    PrMimeDisposition disposition;
    uint64_t size;                      // the size of its body in bytes, still in its transfer encoding
    uint32_t parent;                    // the index of the enclosing part, or kPrImapPartNone
    uint32_t end;                       // the index just past its last descendant
} PrImapBodyPart;

// A section of a message that a FETCH returns, such as BODY[1.2]<0> or BINARY[1].
typedef struct PrImapSection {
    PrStringView section;   // the text in the brackets, such as "", "HEADER" or "1.2"
    bool binary;            // BINARY[], with bytes decoded from their transfer encoding (RFC 9051 section 6.4.5)
    uint32_t origin;        // the offset of the first byte of a partial fetch, or zero
    PrStringView bytes;     // the null view if the server returned NIL
} PrImapSection;

// The data items of a FETCH response.
enum {
    PrImapFetchItem_Uid = 1u << 0,
    PrImapFetchItem_Flags = 1u << 1,
    PrImapFetchItem_InternalDate = 1u << 2,
    PrImapFetchItem_Size = 1u << 3,
    PrImapFetchItem_Envelope = 1u << 4,
    PrImapFetchItem_BodyStructure = 1u << 5,
    PrImapFetchItem_Modseq = 1u << 6,
    PrImapFetchItem_Preview = 1u << 7,
    PrImapFetchItem_GmailMessageId = 1u << 8,
};
typedef uint32_t PrImapFetchItems;

// A FETCH response (RFC 9051 section 7.5.2). `items` says which items it holds, and `sections` holds the returned
// sections.
typedef struct PrImapFetch {
    uint32_t sequence;                  // the message's sequence number
    PrImapFetchItems items;
    uint32_t uid;
    const PrStringView* PR_NULLABLE flags;
    uint32_t flagCount;
    PrDateTime internalDate;
    uint64_t size;                      // RFC822.SIZE
    uint64_t modseq;
    PrImapEnvelope envelope;
    const PrImapBodyPart* PR_NULLABLE parts;
    uint32_t partCount;
    const PrImapSection* PR_NULLABLE sections;
    uint32_t sectionCount;
    PrStringView preview;               // UTF-8, or the null view if the server has none
    uint64_t gmailMessageId;            // X-GM-MSGID: the message's id, the same in every folder
} PrImapFetch;

// A VANISHED response (RFC 7162 section 3.2.10): the UIDs of expunged messages, as a set (prImapSetNext).
typedef struct PrImapVanished {
    bool earlier;                       // the messages were expunged before the command, as a resync reports
    PrStringView uids;
} PrImapVanished;

// The results of an ESEARCH response (RFC 9051 section 7.3.4).
enum {
    PrImapSearchResult_Min = 1u << 0,
    PrImapSearchResult_Max = 1u << 1,
    PrImapSearchResult_All = 1u << 2,
    PrImapSearchResult_Count = 1u << 3,
    PrImapSearchResult_Modseq = 1u << 4,
};
typedef uint32_t PrImapSearchResults;

// An ESEARCH response. `results` says which results it holds. An IMAP4rev1 SEARCH response, such as "* SEARCH 2 84
// 882", is read as an ESEARCH response whose `all` lists its numbers as a set, with its MODSEQ if it has one (RFC 7162
// section 3.1.5). Its `uid` is false, because only the command says whether the numbers are UIDs.
typedef struct PrImapSearch {
    PrStringView tag;                   // the tag of the command that it answers, or empty
    bool uid;                           // the numbers are UIDs rather than sequence numbers
    PrImapSearchResults results;
    uint32_t min;
    uint32_t max;
    PrStringView all;                   // as a set (prImapSetNext)
    uint32_t count;
    uint64_t modseq;
} PrImapSearch;

// ---------------------------------------------------------------------------------------------------------------------
// Responses

// The kinds of untagged response.
enum {
    PrImapResponseKind_Status,          // OK, NO, BAD, PREAUTH or BYE, including the greeting, in `status`
    PrImapResponseKind_Capability,      // the capabilities, in `atoms`
    PrImapResponseKind_Enabled,         // the extensions that ENABLE turned on, in `atoms`
    PrImapResponseKind_List,            // a LIST response, in `mailbox`
    PrImapResponseKind_MailboxStatus,   // a STATUS response, in `mailboxStatus`
    PrImapResponseKind_Flags,           // the flags of the selected mailbox, in `atoms`
    PrImapResponseKind_Exists,          // the number of messages in the selected mailbox, in `number`
    PrImapResponseKind_Expunge,         // the sequence number of an expunged message, in `number`
    PrImapResponseKind_Vanished,        // a VANISHED response, in `vanished`
    PrImapResponseKind_Fetch,           // a FETCH response, in `fetch`
    PrImapResponseKind_Search,          // an ESEARCH or SEARCH response, in `search`
    PrImapResponseKind_Other,           // a response that the client does not parse, identified by `name`
};
typedef uint8_t PrImapResponseKind;

// An untagged response. Members that do not belong to its kind are zero.
typedef struct PrImapResponse {
    PrImapResponseKind kind;
    PrStringView name;                      // the response's name in uppercase, such as "FETCH" or "OK"
    PrImapStatusResponse status;
    const PrStringView* PR_NULLABLE atoms;
    uint32_t atomCount;
    uint32_t number;
    PrImapMailbox mailbox;
    PrImapMailboxStatus mailboxStatus;
    PrImapVanished vanished;
    PrImapFetch fetch;
    PrImapSearch search;
} PrImapResponse;

// Reads the next range of the sequence set or UID set in `*rest`, such as "1:4" or "7" in "1:4,7", into `*first` and
// `*last` with the lower number first, and advances `*rest` past it. `*`, which means the largest number in use, reads
// as UINT32_MAX. Returns false when no range remains.
bool prImapSetNext(PrStringView* rest, uint32_t* first, uint32_t* last);

// Parses an INTERNALDATE, such as "17-Jul-1996 02:44:25 -0700" (RFC 9051 section 9), into `*out`. Returns false and
// leaves `*out` unchanged if `text` is not a valid INTERNALDATE.
bool prImapDateTimeParse(PrStringView text, PrDateTime* out);

// Decodes the mailbox name `name` from modified UTF-7 (RFC 3501 section 5.1.3), as IMAP4rev1 servers send it, and
// appends it to `out` as UTF-8. A shifted run that does not decode is kept unchanged, and a lone surrogate becomes
// U+FFFD.
void prImapMailboxNameDecode(PrStringView name, PrTextBuffer* out);

// Encodes the UTF-8 mailbox name `name` in modified UTF-7, as IMAP4rev1 servers expect it, and appends it to `out`.
void prImapMailboxNameEncode(PrStringView name, PrTextBuffer* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
