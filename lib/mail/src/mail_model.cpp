// Mail models: the changes to a mail store's records within one update (mail_model.h).

#include "mail/src/mail_model.h"

#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/span.h"
#include "pr/string_ops.h"

#include "mail/src/mail_store.h"

namespace pr_impl {

namespace {

// Marks a folder record that the update removed, in MailFolderWritten.
constexpr uint32_t kRemoved = 0xffffffffu;

PrByteView keyAt(const MailModel& model, uint32_t start, uint32_t size) {
    return PrByteView{model.keys.data + start, size};
}

// Appends `bytes` to the model's keys, and returns their offset.
uint32_t keep(MailModel& model, PrByteView bytes) {
    uint32_t start = model.keys.count;
    mailAppend(model.keys, bytes);
    return start;
}

void put(MailModel& model, const MailBytes& key, const MailBytes& record) {
    prStorageBatchPut(model.batch, mailBytesView(key), mailBytesView(record));
}

void remove(MailModel& model, const MailBytes& key) {
    prStorageBatchRemove(model.batch, mailBytesView(key));
}

// Reads the record at `key` in the model's snapshot, and returns true if there is one (mailRead).
bool read(MailModel& model, PrByteView key, PrByteView* out) {
    return mailRead(model.snapshot, key, out, &model.status);
}

bool next(MailModel& model, PrStorageCursor* cursor, PrByteView* key, PrByteView* value) {
    return mailNext(cursor, key, value, &model.status);
}

// Returns message `uid` in `folder` as the update has left it, reading it from the snapshot on first access.
MailTouched& touch(MailModel& model, PrStringView folder, uint32_t uid) {
    mailMessageKey(model.key, model.account, kMailKeyFlags, folder, uid);
    PrByteView key = mailBytesView(model.key);
    uint32_t hash = uint32_t(prHashBytes(key.data, key.size, 0));
    uint32_t found = model.index.find(hash, [&](uint32_t at) {
        const MailTouched& touched = model.touched.data[at];
        return touched.keySize == key.size && prMemEquals(model.keys.data + touched.keyStart, key.data, key.size);
    });
    if (found != kHashMissing)
        return model.touched.data[found];
    MailTouched touched{};
    touched.keySize = uint32_t(key.size);
    PrByteView record{};
    if (read(model, key, &record))
        touched.exists = mailDecodeFlags(record, &touched.flags);
    touched.keyStart = keep(model, key);
    model.touched.push(touched);
    model.index.insert(hash, model.touched.count - 1);
    return model.touched.last();
}

// Returns the change in `folder`'s counts.
MailFolderDelta& deltaOf(MailModel& model, PrStringView folder) {
    PrByteView name = prStringBytes(folder);
    for (MailFolderDelta& delta : model.deltas) {
        PrByteView held = keyAt(model, delta.nameStart, delta.nameSize);
        if (held.size == name.size && (name.size == 0 || prMemEquals(held.data, name.data, name.size)))
            return delta;
    }
    MailFolderDelta delta{.nameSize = uint32_t(name.size)};
    delta.nameStart = keep(model, name);
    model.deltas.push(delta);
    return model.deltas.last();
}

int64_t unseenOf(PrMailFlags flags) {
    return (flags & PrMailFlag_Seen) != 0 ? 0 : 1;
}

// Writes the flags of message `touched`, which the store holds, and updates its folder's unseen count.
void writeFlags(MailModel& model, PrStringView folder, uint32_t uid, MailTouched& touched, PrMailFlags flags) {
    deltaOf(model, folder).unseen += unseenOf(flags) - unseenOf(touched.flags);
    touched.flags = flags;
    mailMessageKey(model.key, model.account, kMailKeyFlags, folder, uid);
    mailEncodeFlags(model.record, flags);
    put(model, model.key, model.record);
}

// Reads the summary of message `touched`, `uid` in `folder`, if it has not been read yet.
void summarize(MailModel& model, PrStringView folder, uint32_t uid, MailTouched& touched) {
    if (touched.summarized)
        return;
    touched.summarized = true;
    mailMessageKey(model.key, model.account, kMailKeySummary, folder, uid);
    PrByteView record{};
    MailSummaryRecord summary{};
    if (read(model, mailBytesView(model.key), &record) && mailDecodeSummary(record, &summary)) {
        touched.date = summary.date;
        touched.message = summary.message;
    }
}

// Adds `change` to the number of folders that hold the message with id `message`.
void reference(MailModel& model, uint64_t message, int64_t change) {
    uint32_t found = model.referenceIndex.find(message, [&](uint32_t at) { return model.references.data[at].message; });
    if (found == kHashMissing) {
        model.references.push(MailReference{.message = message, .change = 0});
        found = model.references.count - 1;
        model.referenceIndex.index.insert(KeyIndex::hashOf(message), found);
    }
    model.references.data[found].change += change;
}

// Removes the shared bytes of each message that the update removed from folders, if no folder holds it anymore.
void removeUnheld(MailModel& model) {
    MailBytes prefix{};
    for (const MailReference& held : model.references) {
        if (held.change >= 0)
            continue;
        mailReferenceKey(prefix, model.account, held.message, nullptr, 0);
        PrStorageCursor* cursor = mailCursor(model.snapshot, mailBytesView(prefix));
        PrByteView key{}, value{};
        int64_t holders = held.change;
        while (holders <= 0 && next(model, cursor, &key, &value) && mailStartsWith(key, mailBytesView(prefix)))
            ++holders;
        prStorageCursorDestroy(cursor);
        if (holders <= 0) {
            mailContentKey(model.key, model.account, held.message);
            remove(model, model.key);
        }
    }
    prefix.reset();
}

} // namespace

void mailModelBegin(MailModel& model, uint32_t account, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    model = MailModel{.account = account, .snapshot = snapshot, .batch = batch, .status = PrStatus_Ok};
}

PrStatus mailModelEnd(MailModel& model) {
    removeUnheld(model);
    // Copy the folder name out of the model's keys, because writing the record can reallocate them.
    MailBytes copy{};
    for (uint32_t i = 0; i < model.deltas.count; ++i) {
        MailFolderDelta delta = model.deltas.data[i];
        if (delta.messages == 0 && delta.unseen == 0)
            continue;
        copy.clear();
        mailAppend(copy, keyAt(model, delta.nameStart, delta.nameSize));
        PrStringView name = prStringFromBytes(mailBytesView(copy));
        MailFolderRecord folder;
        if (!mailModelFolder(model, name, &folder) || !folder.kept)
            continue;
        int64_t messages = int64_t(folder.messages) + delta.messages;
        int64_t unseen = int64_t(folder.unseen) + delta.unseen;
        messages = messages < 0 ? 0 : messages;
        folder.messages = uint32_t(messages);
        folder.unseen = uint32_t(unseen < 0 ? 0 : unseen > messages ? messages : unseen);
        mailModelPutFolder(model, name, folder);
    }
    copy.reset();
    model.key.reset();
    model.record.reset();
    model.keys.reset();
    model.records.reset();
    model.touched.reset();
    model.index.reset();
    model.deltas.reset();
    model.written.reset();
    model.references.reset();
    model.referenceIndex.index.reset();
    return model.status;
}

bool mailModelFolder(MailModel& model, PrStringView name, MailFolderRecord* out) {
    PrByteView wanted = prStringBytes(name);
    for (uint32_t i = model.written.count; i-- > 0;) {
        const MailFolderWritten& written = model.written.data[i];
        PrByteView held = keyAt(model, written.nameStart, written.nameSize);
        if (held.size != wanted.size || (wanted.size != 0 && !prMemEquals(held.data, wanted.data, wanted.size)))
            continue;
        if (written.recordStart == kRemoved)
            return false;
        return mailDecodeFolder(PrByteView{model.records.data + written.recordStart, written.recordSize}, out);
    }
    mailFolderKey(model.key, model.account, kMailKeyFolder, name);
    PrByteView record{};
    return read(model, mailBytesView(model.key), &record) && mailDecodeFolder(record, out);
}

void mailModelPutFolder(MailModel& model, PrStringView name, const MailFolderRecord& folder) {
    // Encode the record first, because its label may point into the model's records, which storing it can reallocate.
    mailEncodeFolder(model.record, folder);
    mailFolderKey(model.key, model.account, kMailKeyFolder, name);
    put(model, model.key, model.record);
    MailFolderWritten written{.nameSize = uint32_t(name.size), .recordSize = model.record.count};
    written.nameStart = keep(model, prStringBytes(name));
    written.recordStart = model.records.count;
    mailAppend(model.records, mailBytesView(model.record));
    model.written.push(written);
}

void mailModelRemoveFolder(MailModel& model, PrStringView name) {
    mailModelClearFolder(model, name);
    mailFolderKey(model.key, model.account, kMailKeyFolder, name);
    remove(model, model.key);
    MailFolderWritten written{.nameSize = uint32_t(name.size), .recordStart = kRemoved};
    written.nameStart = keep(model, prStringBytes(name));
    model.written.push(written);
}

void mailModelClearFolder(MailModel& model, PrStringView name) {
    // Remove each message individually, both those in the snapshot and those the update added, so that bytes shared
    // with other folders stay for them.
    RawArray<uint32_t> uids{};
    MailBytes prefix{};
    mailFolderKey(prefix, model.account, kMailKeySummary, name);
    PrStorageCursor* cursor = mailCursor(model.snapshot, mailBytesView(prefix));
    PrByteView key{}, value{};
    while (next(model, cursor, &key, &value) && mailStartsWith(key, mailBytesView(prefix)))
        uids.push(mailKeyUid(key));
    prStorageCursorDestroy(cursor);
    mailFolderKey(prefix, model.account, kMailKeyFlags, name);
    for (const MailTouched& touched : model.touched) {
        PrByteView held = keyAt(model, touched.keyStart, touched.keySize);
        if (touched.exists && mailStartsWith(held, mailBytesView(prefix)) && held.size == prefix.count + 4)
            uids.push(mailKeyUid(held));
    }
    prefix.reset();
    for (uint32_t uid : uids)
        mailModelRemove(model, name, uid);
    uids.reset();
    MailFolderDelta& delta = deltaOf(model, name);
    delta.messages = 0;
    delta.unseen = 0;
    MailFolderRecord folder;
    if (!mailModelFolder(model, name, &folder))
        return;
    folder.kept = false;
    folder.messages = 0;
    folder.unseen = 0;
    folder.uidValidity = 0;
    folder.uidNext = 0;
    folder.highestModseq = 0;
    mailModelPutFolder(model, name, folder);
}

void mailModelRecount(MailModel& model, PrStringView name) {
    MailFolderRecord folder;
    if (!mailModelFolder(model, name, &folder))
        return;
    MailBytes prefix{};
    mailFolderKey(prefix, model.account, kMailKeyFlags, name);
    PrStorageCursor* cursor = mailCursor(model.snapshot, mailBytesView(prefix));
    PrByteView key{}, value{};
    uint32_t messages = 0, unseen = 0;
    while (next(model, cursor, &key, &value) && mailStartsWith(key, mailBytesView(prefix))) {
        PrMailFlags flags = 0;
        if (key.size != prefix.count + 4 || !mailDecodeFlags(value, &flags))
            continue;
        ++messages;
        unseen += uint32_t(unseenOf(flags));
    }
    prStorageCursorDestroy(cursor);
    prefix.reset();
    folder.kept = true;
    folder.messages = messages;
    folder.unseen = unseen;
    mailModelPutFolder(model, name, folder);
}

bool mailModelHas(MailModel& model, PrStringView folder, uint32_t uid) {
    return touch(model, folder, uid).exists;
}

void mailModelPutMessage(MailModel& model, PrStringView folder, uint32_t uid, const MailSummaryRecord& summary,
        PrMailFlags flags) {
    MailTouched& touched = touch(model, folder, uid);
    // A message's summary never changes, and its keys hang on it: its date orders it, and its message id holds its
    // bytes. A summary of a message that the store holds, as an unsolicited FETCH may bring, only brings its flags.
    if (touched.exists) {
        writeFlags(model, folder, uid, touched, flags);
        return;
    }
    MailFolderDelta& delta = deltaOf(model, folder);
    delta.messages += 1;
    // A new message starts without flags, so it counts as unseen until writeFlags applies its real flags.
    delta.unseen += 1;
    touched.flags = 0;
    // Every folder that holds a message with a server-assigned id records a reference to it.
    if (summary.message != 0) {
        mailReferenceKey(model.key, model.account, summary.message, &folder, uid);
        prStorageBatchPut(model.batch, mailBytesView(model.key), PrByteView{});
        reference(model, summary.message, 1);
    }
    touched.exists = true;
    touched.summarized = true;
    touched.date = summary.date;
    touched.message = summary.message;
    mailMessageKey(model.key, model.account, kMailKeySummary, folder, uid);
    mailEncodeSummary(model.record, summary);
    put(model, model.key, model.record);
    mailDateKey(model.key, model.account, folder, summary.date, uid);
    prStorageBatchPut(model.batch, mailBytesView(model.key), PrByteView{});
    // `touched` stays valid, because writeFlags adds no entries.
    writeFlags(model, folder, uid, touched, flags);
}

void mailModelServerFlags(MailModel& model, PrStringView folder, uint32_t uid, PrMailFlags flags) {
    MailTouched& touched = touch(model, folder, uid);
    if (!touched.exists)
        return;
    writeFlags(model, folder, uid, touched, flags);
}

void mailModelRemove(MailModel& model, PrStringView folder, uint32_t uid) {
    MailTouched& touched = touch(model, folder, uid);
    if (!touched.exists)
        return;
    summarize(model, folder, uid, touched);
    MailFolderDelta& delta = deltaOf(model, folder);
    delta.messages -= 1;
    delta.unseen -= unseenOf(touched.flags);
    const uint8_t kinds[] = {kMailKeySummary, kMailKeyFlags, kMailKeyBody};
    for (uint8_t kind : kinds) {
        mailMessageKey(model.key, model.account, kind, folder, uid);
        remove(model, model.key);
    }
    mailDateKey(model.key, model.account, folder, touched.date, uid);
    remove(model, model.key);
    // The message's shared bytes are removed once no folder holds it (removeUnheld).
    if (touched.message != 0) {
        mailReferenceKey(model.key, model.account, touched.message, &folder, uid);
        remove(model, model.key);
        reference(model, touched.message, -1);
    }
    touched = MailTouched{.keyStart = touched.keyStart, .keySize = touched.keySize, .summarized = true};
}

void mailModelSetValidity(MailModel& model, PrStringView folder, uint32_t uidValidity) {
    // A folder that no listing recorded, as one opened while the listing failed, is recorded as the server opened it,
    // so that its messages are never stored without the UIDVALIDITY that they belong to. The next listing fills it in.
    MailFolderRecord record;
    if (!mailModelFolder(model, folder, &record))
        record = MailFolderRecord{.label = folder, .selectable = true};
    record.uidValidity = uidValidity;
    mailModelPutFolder(model, folder, record);
}
void mailModelPutBody(MailModel& model, PrStringView folder, uint32_t uid, PrByteView bytes) {
    MailTouched& touched = touch(model, folder, uid);
    if (!touched.exists)
        return;
    summarize(model, folder, uid, touched);
    if (touched.message != 0)
        mailContentKey(model.key, model.account, touched.message);
    else
        mailMessageKey(model.key, model.account, kMailKeyBody, folder, uid);
    prStorageBatchPut(model.batch, mailBytesView(model.key), bytes);
}

bool mailModelPurgeBody(MailModel& model, PrStringView folder, uint32_t uid) {
    MailTouched& touched = touch(model, folder, uid);
    if (!touched.exists)
        return false;
    summarize(model, folder, uid, touched);
    if (touched.message != 0)
        mailContentKey(model.key, model.account, touched.message);
    else
        mailMessageKey(model.key, model.account, kMailKeyBody, folder, uid);
    PrByteView bytes{};
    bool kept = read(model, mailBytesView(model.key), &bytes);
    remove(model, model.key);
    return kept;
}

} // namespace pr_impl

