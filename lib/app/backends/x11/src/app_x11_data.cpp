// The X11 backend's clipboard and selection: CLIPBOARD and PRIMARY, which this application owns while the program's
// content is on them, and whose owner's content another application's transfer reads (ICCCM, section 2).

#include "app/backends/x11/src/app_x11_data.h"

#include "pr/string_ops.h"

#include "app/backends/x11/src/app_x11_display.h"
#include "app/backends/x11/src/app_x11_input.h"
#include "app/backends/x11/src/app_x11_window.h"

#include <stdlib.h>
#include <string.h>

namespace pr_impl {

namespace {

// How long a transfer waits for the owner, in seconds, before the read answers without content.
constexpr double kTransferTimeout = 1000;

// The most that one property holds of a transfer, in 32-bit units, which a transfer reads in one request.
constexpr uint32_t kPropertyLength = 1u << 22;

xcb_atom_t selectionOf(const X11App* app, PrAppDataSource source) {
    return source == kPrAppDataSourceSelection ? app->atoms[X11Atom_Primary] : app->atoms[X11Atom_Clipboard];
}

// The targets that a read of `kind` asks for, in order of preference. Zero ends the list.
void targetsOf(const X11App* app, const X11Read& read, xcb_atom_t out[4]) {
    out[0] = out[1] = out[2] = out[3] = XCB_ATOM_NONE;
    switch (read.kind) {
        case PrAppDataReadKind_Forms:
            out[0] = app->atoms[X11Atom_Targets];
            break;
        case PrAppDataReadKind_Text:
            out[0] = app->atoms[X11Atom_Utf8String];
            out[1] = app->atoms[X11Atom_TextPlainUtf8];
            out[2] = XCB_ATOM_STRING;
            break;
        case PrAppDataReadKind_Html:
            out[0] = app->atoms[X11Atom_TextHtml];
            break;
        case PrAppDataReadKind_Urls:
        case PrAppDataReadKind_Files:
            out[0] = app->atoms[X11Atom_TextUriList];
            break;
        default:
            break;
    }
}

// Interns a custom type's atom.
xcb_atom_t atomOf(X11App* app, PrStringView name) {
    xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(app->connection,
        xcb_intern_atom(app->connection, 0, uint16_t(name.size), name.data), nullptr);
    xcb_atom_t atom = reply != nullptr ? reply->atom : XCB_ATOM_NONE;
    free(reply);
    return atom;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// Returns the path of a file URL, with its escapes decoded, in `out`, or false for a URL of another scheme or host.
bool pathOfFileUrl(PrStringView url, RawArray<char>& out) {
    const PrStringView kScheme("file://");
    if (url.size < kScheme.size || memcmp(url.data, kScheme.data, kScheme.size) != 0)
        return false;
    size_t at = kScheme.size;
    // The host is empty or localhost.
    while (at < url.size && url.data[at] != '/')
        ++at;
    out.clear();
    for (; at < url.size; ++at) {
        char c = url.data[at];
        int high = c == '%' && at + 2 < url.size ? hexValue(url.data[at + 1]) : -1;
        int low = high >= 0 ? hexValue(url.data[at + 2]) : -1;
        if (low >= 0) {
            out.push(char(high << 4 | low));
            at += 2;
        } else {
            out.push(c);
        }
    }
    return out.count != 0;
}

// Calls `each` with each URL of a text/uri-list, past its comments.
template <typename Each>
void eachUri(PrStringView text, Each each) {
    size_t start = 0;
    while (start < text.size) {
        size_t end = start;
        while (end < text.size && text.data[end] != '\n' && text.data[end] != '\r')
            ++end;
        if (end > start && text.data[start] != '#')
            each(PrStringView(text.data + start, end - start));
        start = end + 1;
    }
}

// Answers the read at the head of the queue from the bytes of its transfer, or without content if `found` is false, and
// starts the next.
void finishRead(X11App* app, bool found) {
    prMutexLock(&app->soonLock);
    X11Read read = app->reads.data[0];
    app->reads.erase(0);
    prMutexUnlock(&app->soonLock);
    X11Transfer& transfer = app->transfer;
    PrStringView text(reinterpret_cast<const char*>(transfer.bytes.data), transfer.bytes.count);
    if (read.kind == PrAppDataReadKind_Custom) {
        AppAnswer* answer = appAnswerCreate(AppAnswerKind_Bytes, read.request, found ? PrStatus_Ok : PrStatus_NotFound);
        if (found)
            answer->bytes.append(transfer.bytes.data, transfer.bytes.count);
        appLinuxAnswerDeliver(app, answer);
    } else {
        AppAnswer* answer = appAnswerCreate(AppAnswerKind_Store, read.request, PrStatus_Ok);
        AppDataStore& store = answer->store;
        if (found && read.kind == PrAppDataReadKind_Forms) {
            // The targets name the forms that the owner offers.
            const xcb_atom_t* targets = reinterpret_cast<const xcb_atom_t*>(transfer.bytes.data);
            uint32_t count = transfer.bytes.count / uint32_t(sizeof(xcb_atom_t));
            for (uint32_t i = 0; i < count; ++i) {
                xcb_atom_t target = targets[i];
                if (target == app->atoms[X11Atom_Utf8String] || target == app->atoms[X11Atom_TextPlainUtf8] ||
                        target == app->atoms[X11Atom_TextPlain] || target == XCB_ATOM_STRING)
                    store.forms |= PrAppDataFormFlag_Text;
                else if (target == app->atoms[X11Atom_TextHtml])
                    store.forms |= PrAppDataFormFlag_Html;
                else if (target == app->atoms[X11Atom_TextUriList])
                    store.forms |= PrAppDataFormFlag_Urls;
            }
        } else if (found && read.kind == PrAppDataReadKind_Text) {
            appDataStoreSetText(store, text);
        } else if (found && read.kind == PrAppDataReadKind_Html) {
            appDataStoreSetHtml(store, text);
        } else if (found && read.kind == PrAppDataReadKind_Urls) {
            eachUri(text, [&](PrStringView url) { appDataStoreAddUrl(store, url); });
        } else if (found && read.kind == PrAppDataReadKind_Files) {
            RawArray<char> path;
            eachUri(text, [&](PrStringView url) {
                if (pathOfFileUrl(url, path))
                    appDataStoreAddPath(store, PrStringView(path.data, path.count));
            });
            path.reset();
        }
        appLinuxAnswerDeliver(app, answer);
    }
    prRawStringReset(&read.type);
    transfer.active = false;
    transfer.bytes.clear();
}

// Asks the owner to convert the selection to the transfer's target, into the helper's property.
void requestConversion(X11App* app, const X11Read& read) {
    xcb_convert_selection(app->connection, app->helper, selectionOf(app, read.source), app->transfer.target,
        app->atoms[X11Atom_PrSelection], XCB_CURRENT_TIME);
    xcb_flush(app->connection);
}

// Starts the transfer of the first read, or answers it from this application's own store if it owns the selection.
void startRead(X11App* app) {
    prMutexLock(&app->soonLock);
    bool any = app->reads.count != 0;
    X11Read read = any ? app->reads.data[0] : X11Read{};
    prMutexUnlock(&app->soonLock);
    if (!any)
        return;
    bool owned = read.source == kPrAppDataSourceClipboard ? app->ownsClipboard : app->ownsSelection;
    if (owned) {
        prMutexLock(&app->soonLock);
        app->reads.erase(0);
        AppDataStore* store = read.source == kPrAppDataSourceClipboard ? &app->clipboard : &app->selection;
        AppAnswer* answer = nullptr;
        if (read.kind == PrAppDataReadKind_Custom) {
            answer = appAnswerCreate(AppAnswerKind_Bytes, read.request, PrStatus_Ok);
            PrByteView bytes = appDataStoreCustom(*store, prRawStringView(&read.type));
            answer->bytes.append(bytes.data, uint32_t(bytes.size));
        } else {
            answer = appAnswerCreate(AppAnswerKind_Store, read.request, PrStatus_Ok);
            appDataStoreSet(answer->store, appDataStoreContent(*store));
        }
        prMutexUnlock(&app->soonLock);
        prRawStringReset(&read.type);
        appLinuxAnswerDeliver(app, answer);
        return;
    }
    X11Transfer& transfer = app->transfer;
    transfer.active = true;
    transfer.fallback = 0;
    transfer.incremental = false;
    transfer.bytes.clear();
    transfer.started = appLinuxNow();
    xcb_atom_t targets[4];
    targetsOf(app, read, targets);
    transfer.target = read.kind == PrAppDataReadKind_Custom ? atomOf(app, prRawStringView(&read.type)) : targets[0];
    if (transfer.target == XCB_ATOM_NONE) {
        // A form that X11 does not carry, such as an image, which needs a codec the backend does not have.
        transfer.active = false;
        prMutexLock(&app->soonLock);
        app->reads.erase(0);
        prMutexUnlock(&app->soonLock);
        prRawStringReset(&read.type);
        appLinuxAnswerDeliver(app, appAnswerCreate(AppAnswerKind_Status, read.request, PrStatus_NotSupported));
        return;
    }
    requestConversion(app, read);
}

// Reads the helper's property, which a transfer filled, and deletes it. Returns false if it holds nothing.
bool readProperty(X11App* app, xcb_atom_t* type, RawArray<uint8_t>& out) {
    xcb_get_property_reply_t* reply = xcb_get_property_reply(app->connection,
        xcb_get_property(app->connection, 1, app->helper, app->atoms[X11Atom_PrSelection], XCB_GET_PROPERTY_TYPE_ANY,
            0, kPropertyLength), nullptr);
    if (reply == nullptr)
        return false;
    *type = reply->type;
    int length = xcb_get_property_value_length(reply);
    out.append(static_cast<const uint8_t*>(xcb_get_property_value(reply)), uint32_t(length));
    free(reply);
    return *type != XCB_ATOM_NONE;
}

// Answers a request for this application's content in `target`, into the requestor's property.
bool answerRequest(X11App* app, const xcb_selection_request_event_t* event, xcb_atom_t property) {
    AppDataStore& store = event->selection == app->atoms[X11Atom_Primary] ? app->selection : app->clipboard;
    xcb_atom_t target = event->target;
    xcb_atom_t* atoms = app->atoms;
    bool text = target == atoms[X11Atom_Utf8String] || target == atoms[X11Atom_TextPlainUtf8] ||
        target == atoms[X11Atom_TextPlain] || target == XCB_ATOM_STRING;
    bool hasText = (store.forms & PrAppDataFormFlag_Text) != 0;
    bool hasHtml = (store.forms & PrAppDataFormFlag_Html) != 0;
    bool hasUris = (store.forms & (PrAppDataFormFlag_Urls | PrAppDataFormFlag_Files)) != 0;
    if (target == atoms[X11Atom_Targets]) {
        xcb_atom_t offered[8];
        uint32_t count = 0;
        offered[count++] = atoms[X11Atom_Targets];
        if (hasText) {
            offered[count++] = atoms[X11Atom_Utf8String];
            offered[count++] = atoms[X11Atom_TextPlainUtf8];
            offered[count++] = atoms[X11Atom_TextPlain];
            offered[count++] = XCB_ATOM_STRING;
        }
        if (hasHtml)
            offered[count++] = atoms[X11Atom_TextHtml];
        if (hasUris)
            offered[count++] = atoms[X11Atom_TextUriList];
        xcb_change_property(app->connection, XCB_PROP_MODE_REPLACE, event->requestor, property, XCB_ATOM_ATOM, 32,
            count, offered);
        return true;
    }
    if (text && hasText) {
        xcb_change_property(app->connection, XCB_PROP_MODE_REPLACE, event->requestor, property, target, 8,
            store.text.count, store.text.data);
        return true;
    }
    if (target == atoms[X11Atom_TextHtml] && hasHtml) {
        xcb_change_property(app->connection, XCB_PROP_MODE_REPLACE, event->requestor, property, target, 8,
            store.html.count, store.html.data);
        return true;
    }
    if (target == atoms[X11Atom_TextUriList] && hasUris) {
        RawArray<char> list;
        const PrStringView* urls = appStringsViews(store.urls);
        for (uint32_t i = 0; urls != nullptr && i < store.urls.ends.count; ++i) {
            list.append(urls[i].data, uint32_t(urls[i].size));
            list.append("\r\n", 2);
        }
        const PrStringView* paths = appStringsViews(store.filePaths);
        for (uint32_t i = 0; paths != nullptr && i < store.filePaths.ends.count; ++i) {
            list.append("file://", 7);
            static const char kHex[] = "0123456789ABCDEF";
            for (size_t j = 0; j < paths[i].size; ++j) {
                unsigned char c = static_cast<unsigned char>(paths[i].data[j]);
                bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '/' || c == '-' || c == '_' || c == '.' || c == '~';
                if (plain) {
                    list.push(char(c));
                } else {
                    list.push('%');
                    list.push(kHex[c >> 4]);
                    list.push(kHex[c & 0xF]);
                }
            }
            list.append("\r\n", 2);
        }
        xcb_change_property(app->connection, XCB_PROP_MODE_REPLACE, event->requestor, property, target, 8,
            list.count, list.data);
        list.reset();
        return true;
    }
    return false;
}

} // namespace

void x11ClipboardStart(X11App* app) {
    if (!app->xfixes)
        return;
    constexpr uint32_t kMask = XCB_XFIXES_SELECTION_EVENT_MASK_SET_SELECTION_OWNER |
        XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_WINDOW_DESTROY |
        XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_CLIENT_CLOSE;
    xcb_xfixes_select_selection_input(app->connection, app->helper, app->atoms[X11Atom_Clipboard], kMask);
}

void x11DataRead(PrApp* base, const PrAppDataRead* read) {
    X11App* app = x11AppOf(base);
    bool system = read->source == kPrAppDataSourceClipboard || read->source == kPrAppDataSourceSelection;
    if (!system || app->connection == nullptr) {
        appLinuxDataRead(base, read);
        return;
    }
    uint32_t id = appDataRequestsAdd(app->requests, read->source, read->kind, read->done, read->context, read->type);
    if (read->kind == PrAppDataReadKind_File || read->kind == PrAppDataReadKind_Image) {
        appLinuxAnswerStatusSoon(app, id, PrStatus_NotSupported);
        return;
    }
    // The read waits for the loop, which transfers the content on its own thread.
    prMutexLock(&app->soonLock);
    app->reads.push(X11Read{
        .request = id,
        .source = read->source,
        .kind = read->kind,
        .type = prRawStringCopy(read->type),
    });
    prMutexUnlock(&app->soonLock);
    appLinuxSignal(app);
}

PrStatus x11DataWrite(PrApp* base, PrAppDataSource source, const PrAppDataContent* content) {
    X11App* app = x11AppOf(base);
    PrStatus status = appLinuxDataWrite(base, source, content);
    if (status != PrStatus_Ok || app->connection == nullptr)
        return status;
    bool primary = source == kPrAppDataSourceSelection;
    xcb_set_selection_owner(app->connection, app->helper, selectionOf(app, source), XCB_CURRENT_TIME);
    xcb_flush(app->connection);
    if (primary)
        app->ownsSelection = true;
    else
        app->ownsClipboard = true;
    return PrStatus_Ok;
}

void x11SelectionRequest(X11App* app, const xcb_selection_request_event_t* event) {
    // A requestor of the old protocol names no property, and the target is the property (ICCCM, section 2.2).
    xcb_atom_t property = event->property != XCB_ATOM_NONE ? event->property : event->target;
    bool owned = event->selection == app->atoms[X11Atom_Primary] ? app->ownsSelection : app->ownsClipboard;
    prMutexLock(&app->soonLock);
    bool answered = owned && answerRequest(app, event, property);
    prMutexUnlock(&app->soonLock);
    xcb_selection_notify_event_t notify{};
    notify.response_type = XCB_SELECTION_NOTIFY;
    notify.time = event->time;
    notify.requestor = event->requestor;
    notify.selection = event->selection;
    notify.target = event->target;
    notify.property = answered ? property : XCB_ATOM_NONE;
    xcb_send_event(app->connection, 0, event->requestor, XCB_EVENT_MASK_NO_EVENT,
        reinterpret_cast<const char*>(&notify));
    xcb_flush(app->connection);
}

void x11SelectionNotify(X11App* app, const xcb_selection_notify_event_t* event) {
    X11Transfer& transfer = app->transfer;
    if (!transfer.active || event->requestor != app->helper || event->target != transfer.target)
        return;
    prMutexLock(&app->soonLock);
    X11Read read = app->reads.data[0];
    prMutexUnlock(&app->soonLock);
    if (event->property == XCB_ATOM_NONE) {
        // The owner refused the target, and the read tries the next one.
        xcb_atom_t targets[4];
        targetsOf(app, read, targets);
        ++transfer.fallback;
        if (read.kind != PrAppDataReadKind_Custom && transfer.fallback < 4 &&
                targets[transfer.fallback] != XCB_ATOM_NONE) {
            transfer.target = targets[transfer.fallback];
            transfer.started = appLinuxNow();
            requestConversion(app, read);
            return;
        }
        finishRead(app, false);
        return;
    }
    xcb_atom_t type = XCB_ATOM_NONE;
    RawArray<uint8_t> bytes;
    bool found = readProperty(app, &type, bytes);
    if (found && type == app->atoms[X11Atom_Incr]) {
        // An incremental transfer sends its parts as the property is deleted, until an empty one ends it.
        transfer.incremental = true;
        transfer.started = appLinuxNow();
        bytes.reset();
        xcb_flush(app->connection);
        return;
    }
    transfer.bytes.append(bytes.data, bytes.count);
    bytes.reset();
    finishRead(app, found);
}

void x11SelectionClear(X11App* app, const xcb_selection_clear_event_t* event) {
    if (event->owner != app->helper)
        return;
    prMutexLock(&app->soonLock);
    if (event->selection == app->atoms[X11Atom_Primary]) {
        app->ownsSelection = false;
        appDataStoreClear(app->selection);
    } else if (event->selection == app->atoms[X11Atom_Clipboard]) {
        app->ownsClipboard = false;
        appDataStoreClear(app->clipboard);
    }
    prMutexUnlock(&app->soonLock);
}

void x11SelectionProperty(X11App* app, const xcb_property_notify_event_t* event) {
    X11Transfer& transfer = app->transfer;
    if (!transfer.active || !transfer.incremental || event->atom != app->atoms[X11Atom_PrSelection] ||
            event->state != XCB_PROPERTY_NEW_VALUE)
        return;
    xcb_atom_t type = XCB_ATOM_NONE;
    RawArray<uint8_t> bytes;
    readProperty(app, &type, bytes);
    transfer.started = appLinuxNow();
    if (bytes.count == 0) {
        bytes.reset();
        finishRead(app, true);
        return;
    }
    transfer.bytes.append(bytes.data, bytes.count);
    bytes.reset();
    xcb_flush(app->connection);
}

void x11SelectionOwner(X11App* app, const xcb_generic_event_t* event) {
    const xcb_xfixes_selection_notify_event_t* notify =
        reinterpret_cast<const xcb_xfixes_selection_notify_event_t*>(event);
    if (notify->selection == app->atoms[X11Atom_Clipboard])
        appLinuxDeliverKind(app, PrAppEventKind_ClipboardChanged);
}

void x11TransferService(X11App* app, PrClockTime now) {
    if (app->connection == nullptr)
        return;
    if (app->transfer.active && now >= x11TransferDeadline(app))
        finishRead(app, false);
    // Each read that the loop finishes at once, as from this application's own store, lets the next start.
    for (uint32_t i = 0; i < 64 && !app->transfer.active && app->running; ++i) {
        prMutexLock(&app->soonLock);
        bool any = app->reads.count != 0;
        prMutexUnlock(&app->soonLock);
        if (!any)
            break;
        startRead(app);
    }
}

PrClockTime x11TransferDeadline(const X11App* app) {
    return app->transfer.active ? app->transfer.started + kTransferTimeout : prClockTimeNone();
}

void x11ClipboardReset(X11App* app) {
    for (uint32_t i = 0; i < app->reads.count; ++i)
        prRawStringReset(&app->reads.data[i].type);
    app->reads.reset();
    app->transfer.bytes.reset();
    app->transfer.active = false;
}

} // namespace pr_impl
