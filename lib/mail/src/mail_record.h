// The keys and records of a mail store's database (pr/mail_store.h).
//
// Each key begins with its account's id in big-endian order, so all of an account's keys share a prefix that no other
// account's keys have, followed by a byte for the key's kind. Account zero is the store itself. A message key continues
// with the folder name, preceded by its size so that each folder's keys share a unique prefix, and then the message's
// UID in big-endian order, so a folder's messages sort by UID.
//
// The store's keys, under account zero:
//
//   V                                      the format version of the store's records (kMailVersion)
//   H <message-id>                         a handoff (pr/mail_store.h), by its bare Message-ID
//   N                                      the number of the next handoff written
//
// An account's keys:
//
//   F <name>                               the folder's record
//   S <folder> <uid>                       a message's summary, which never changes
//   G <folder> <uid>                       a message's flags
//   D <folder> <~date> <~uid>              empty: orders a folder's messages newest first
//   B <folder> <uid>                       a message's bytes, if the server gives it no message id
//   C <message>                            a message's bytes, by the message id that it has in every folder
//   R <message> <folder> <uid>             empty: a folder holds the message, which keeps its C bytes alive
//
// The handoffs are the only records that no server gives back. They are all under account zero, so a repair keeps them
// as one range of keys.

#pragma once

#include "pr/byte_view.h"
#include "pr/date_time.h"
#include "pr/mail_store.h"
#include "pr/raw_array.h"
#include "pr/storage_database.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The key kinds, by the byte that follows the account id.
constexpr uint8_t kMailKeyFolder = 'F';
constexpr uint8_t kMailKeySummary = 'S';
constexpr uint8_t kMailKeyFlags = 'G';
constexpr uint8_t kMailKeyDate = 'D';
constexpr uint8_t kMailKeyBody = 'B';
constexpr uint8_t kMailKeyContent = 'C';
constexpr uint8_t kMailKeyReference = 'R';
constexpr uint8_t kMailKeyVersion = 'V';
constexpr uint8_t kMailKeyHandoff = 'H';
constexpr uint8_t kMailKeyNextHandoff = 'N';

// The format version of the store's records, stored under the store's V key, and in the records that have a layout of
// their own, such as summaries. Change it whenever any of their layouts change. A store that opens with another version
// is emptied, and the mail is downloaded again.
constexpr uint8_t kMailVersion = 8;

// The size of every key's head: the account id and the kind byte.
constexpr uint32_t kMailKeyHead = 5;

// A key or record being built.
using MailBytes = RawArray<uint8_t>;

// Return the bytes of `bytes`, and the same as text, and set `out` to `bytes`.
PrByteView mailBytesView(const MailBytes& bytes);
PrStringView mailBytesText(const MailBytes& bytes);
void mailBytesSet(MailBytes& out, PrByteView bytes);

// Returns true if `bytes` begins with `prefix`.
bool mailStartsWith(PrByteView bytes, PrByteView prefix);

// Sorts the `count` names at `names` in the order of their bytes, and returns true if the names that it sorted hold
// `name`.
void mailNamesSort(PrStringView* names, uint32_t count);
bool mailNamesContain(const PrStringView* sorted, uint32_t count, PrStringView name);

// Append raw bytes, a big-endian integer, a varint, or a string prefixed with its size as a varint.
void mailAppend(MailBytes& out, PrByteView bytes);
void mailAppendU16(MailBytes& out, uint16_t value);
void mailAppendU32(MailBytes& out, uint32_t value);
void mailAppendU64(MailBytes& out, uint64_t value);
void mailAppendVarint(MailBytes& out, uint64_t value);
void mailAppendString(MailBytes& out, PrStringView text);

// Reads bytes in order. A read past the end fails, and so does every later read.
struct MailReader {
    PrByteView rest;
    bool failed;
};

// Read `size` raw bytes, a byte, a big-endian integer, a varint, or a string prefixed with its size as a varint. A
// failed read returns zero or empty bytes.
PrByteView mailReadBytes(MailReader& reader, size_t size);
uint8_t mailReadU8(MailReader& reader);
uint32_t mailReadU32(MailReader& reader);
uint64_t mailReadU64(MailReader& reader);
uint64_t mailReadVarint(MailReader& reader);
PrStringView mailReadString(MailReader& reader);

// Sets `out` to the head of `account`'s keys of `kind`: the account id and the kind byte. Keys with nothing after the
// head, such as the next change number's key, are just the head.
void mailKindKey(MailBytes& out, uint32_t account, uint8_t kind);

// Sets `out` to the prefix shared by all of `account`'s keys.
void mailAccountPrefix(MailBytes& out, uint32_t account);

// The longest folder name that the store keeps: the longest whose keys fit in a database key (kPrStorageKeyMaxBytes)
// with what the longest of them, D and R, hold besides the name: the head, the name's size, and twelve bytes of date
// and UID, or of message id and UID. A folder whose name is longer is not kept.
constexpr size_t kMailMaxFolderName = kPrStorageKeyMaxBytes - kMailKeyHead - 2 - 12;

// Returns true if the store can keep a folder named `folder` (kMailMaxFolderName).
inline bool mailFolderNameFits(PrStringView folder) {
    return folder.size <= kMailMaxFolderName;
}

// Sets `out` to `account`'s key of `kind` for `folder`: the head, the name's size, and the name. A message key appends
// the message's UID to it (mailAppendU32). A folder record's key is different: the head followed by the name alone. A
// name that does not fit (mailFolderNameFits) gives a key that names nothing that the store holds: a size of 0xffff
// with no name, or, for a folder record, the byte 0xff, which no UTF-8 or modified UTF-7 name has; nothing is written
// under one.
void mailFolderKey(MailBytes& out, uint32_t account, uint8_t kind, PrStringView folder);

// Sets `out` to the key of `kind` (Summary, Flags or Body) for message `uid` in `account`'s `folder`.
void mailMessageKey(MailBytes& out, uint32_t account, uint8_t kind, PrStringView folder, uint32_t uid);

// Sets `out` to the date-order key for message `uid`, dated `date`, in `account`'s `folder`.
void mailDateKey(MailBytes& out, uint32_t account, PrStringView folder, const PrDateTime& date, uint32_t uid);

// Sets `out` to the key of the bytes of `account`'s message with message id `message`, shared by every folder that
// holds it.
void mailContentKey(MailBytes& out, uint32_t account, uint64_t message);

// Sets `out` to the reference key recording that message `uid` in `account`'s `folder` has message id `message`. If
// `folder` is null, sets it to the prefix of all reference keys for `message`.
void mailReferenceKey(MailBytes& out, uint32_t account, uint64_t message, const PrStringView* PR_NULLABLE folder,
    uint32_t uid);

// Returns the kind of a key, from its head.
uint8_t mailKeyKind(PrByteView key);

// Returns the part of a key after its head.
PrByteView mailKeyRest(PrByteView key);

// Reads the UID at the end of a message key or a date key.
uint32_t mailKeyUid(PrByteView key);

// A folder's record. While `kept` is false, the counts are the server's; once true, they count the stored messages.
struct MailFolderRecord {
    PrStringView label;
    char delimiter;
    PrMailRole role;
    bool selectable;
    bool kept;
    uint32_t messages;
    uint32_t unseen;
    uint32_t uidValidity;           // of the stored messages, or zero
    uint32_t uidNext;
    uint64_t highestModseq;         // as of the last flags sync, or zero
};

// Encode `folder` into `out`, and decode a folder record from `bytes` into `*out`. Decoding returns false if the record
// is of another version. A decoded record's views point into `bytes`. Each record type below has the same pair.
void mailEncodeFolder(MailBytes& out, const MailFolderRecord& folder);
bool mailDecodeFolder(PrByteView bytes, MailFolderRecord* out);

// A message's summary: the parts that never change while the server has the message. `message` is the message id that
// the server gives it in every folder, such as Gmail's X-GM-MSGID, or zero. The envelope's other fields are stored as
// their header fields write them.
struct MailSummaryRecord {
    uint64_t message;
    PrDateTime date;
    uint64_t size;
    PrStringView fromName;
    PrStringView fromAddress;
    PrStringView subject;
    PrStringView from;
    PrStringView sender;
    PrStringView replyTo;
    PrStringView to;
    PrStringView cc;
    PrStringView bcc;
    PrStringView messageId;
    PrStringView inReplyTo;
};

// Encode and decode summary records.
void mailEncodeSummary(MailBytes& out, const MailSummaryRecord& summary);
bool mailDecodeSummary(PrByteView bytes, MailSummaryRecord* out);

// Encode and decode a message's flags.
void mailEncodeFlags(MailBytes& out, PrMailFlags flags);
bool mailDecodeFlags(PrByteView bytes, PrMailFlags* flags);

// UID lists stored as four big-endian bytes per UID: return the number of UIDs in `uids`, return the UID at `index`,
// and append the `count` UIDs at `uids` to `out`.
uint32_t mailUidCount(PrByteView uids);
uint32_t mailUidAt(PrByteView uids, uint32_t index);
void mailAppendUids(MailBytes& out, const uint32_t* uids, uint32_t count);

// A handoff (pr/mail_store.h). Its views point into the bytes that it was decoded from.
struct MailHandoffRecord {
    PrStringView messageId;         // bare, as its key ends with
    PrMailAccountId account;
    PrMailHandoffKind kind;
    uint64_t number;                // the number of the write that made it (kMailKeyNextHandoff)
    bool held;
    PrStringView reason;            // why it is held, or empty
    PrStringView from;              // Submit: the envelope's sender
    uint32_t recipientCount;        // Submit: the envelope's recipients
    PrByteView recipients;          // each a string prefixed with its size (mailReadString)
    PrByteView bytes;               // the message, with its Bcc field
};

// Encode and decode handoffs. Decoding returns false if the record is damaged.
void mailEncodeHandoff(MailBytes& out, const MailHandoffRecord& handoff);
bool mailDecodeHandoff(PrByteView bytes, MailHandoffRecord* out);

// Appends `count` recipients, as a handoff stores them (MailHandoffRecord::recipients), to `out`.
void mailAppendRecipients(MailBytes& out, const PrStringView* PR_NULLABLE recipients, uint32_t count);

// The longest bare Message-ID that a handoff's key holds.
constexpr size_t kMailMaxMessageId = kPrStorageKeyMaxBytes - kMailKeyHead;

// Sets `out` to the key of the handoff whose bare Message-ID is `messageId`.
void mailHandoffKey(MailBytes& out, PrStringView messageId);

// Returns `id`, a Message-ID, without white space and its angle brackets.
PrStringView mailBareMessageId(PrStringView id);

// Sets `out` to the message `bytes` without the fields of its header named `name`, with the lines that continue them.
void mailWithoutField(PrByteView bytes, PrStringView name, MailBytes& out);

// Returns the value of the first field named `name` in the header of the message `bytes`, trimmed, or empty if its
// header has none. A folded field's value is its first line that holds any of it. A line that continues a field is no
// field of its own, whatever it holds.
PrStringView mailHeaderField(PrByteView bytes, PrStringView name);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
