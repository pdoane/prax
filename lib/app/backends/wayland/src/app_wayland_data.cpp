// The Wayland backend's clipboard: the seat's selection, which wl_data_device offers, and the program's content, which
// a data source offers while this application owns the selection.

#include "app/backends/wayland/src/app_wayland_data.h"

#include "pr/string_ops.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

namespace pr_impl {

namespace {

// The MIME types of the forms that the backend reads and offers.
constexpr const char* kTextUtf8 = "text/plain;charset=utf-8";
constexpr const char* kText = "text/plain";
constexpr const char* kUtf8String = "UTF8_STRING";
constexpr const char* kHtml = "text/html";
constexpr const char* kUris = "text/uri-list";

WaylandOffer* PR_NULLABLE offerOf(WaylandApp* app, wl_data_offer* offer) {
    for (uint32_t i = 0; i < app->offers.count; ++i) {
        if (app->offers.data[i].offer == offer)
            return &app->offers.data[i];
    }
    return nullptr;
}

// Forgets an offer and destroys it.
void dropOffer(WaylandApp* app, wl_data_offer* PR_NULLABLE offer) {
    if (offer == nullptr)
        return;
    for (uint32_t i = 0; i < app->offers.count; ++i) {
        if (app->offers.data[i].offer == offer) {
            app->offers.erase(i);
            break;
        }
    }
    wl_data_offer_destroy(offer);
}

void offerType(void* data, wl_data_offer* offer, const char* type) {
    WaylandOffer* found = offerOf(static_cast<WaylandApp*>(data), offer);
    if (found == nullptr)
        return;
    if (strcmp(type, kTextUtf8) == 0)
        found->utf8 = true;
    if (strcmp(type, kTextUtf8) == 0 || strcmp(type, kText) == 0 || strcmp(type, kUtf8String) == 0)
        found->forms |= WaylandOfferFlag_Text;
    else if (strcmp(type, kHtml) == 0)
        found->forms |= WaylandOfferFlag_Html;
    else if (strcmp(type, kUris) == 0)
        found->forms |= WaylandOfferFlag_Uris;
}

void offerSourceActions(void*, wl_data_offer*, uint32_t) {
}

void offerAction(void*, wl_data_offer*, uint32_t) {
}

constexpr wl_data_offer_listener kOfferListener = {
    .offer = offerType,
    .source_actions = offerSourceActions,
    .action = offerAction,
};

void deviceDataOffer(void* data, wl_data_device*, wl_data_offer* offer) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    app->offers.push(WaylandOffer{.offer = offer});
    wl_data_offer_add_listener(offer, &kOfferListener, app);
}

// A drag over a window offers its content too. The backend takes no drops, so the drag's offer goes at once.
void deviceEnter(void* data, wl_data_device*, uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t, wl_data_offer* offer) {
    dropOffer(static_cast<WaylandApp*>(data), offer);
}

void deviceLeave(void*, wl_data_device*) {
}

void deviceMotion(void*, wl_data_device*, uint32_t, wl_fixed_t, wl_fixed_t) {
}

void deviceDrop(void*, wl_data_device*) {
}

// The selection changed: to another client's offer, to this application's own source, or to nothing.
void deviceSelection(void* data, wl_data_device*, wl_data_offer* offer) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    if (app->selection != offer)
        dropOffer(app, app->selection);
    app->selection = offer;
    appLinuxDeliverKind(app, PrAppEventKind_ClipboardChanged);
}

constexpr wl_data_device_listener kDeviceListener = {
    .data_offer = deviceDataOffer,
    .enter = deviceEnter,
    .leave = deviceLeave,
    .motion = deviceMotion,
    .drop = deviceDrop,
    .selection = deviceSelection,
};

// Writes all of `bytes` to the descriptor, which a reader drains, and closes it.
void writeAll(int fd, const void* bytes, size_t size) {
    const uint8_t* at = static_cast<const uint8_t*>(bytes);
    while (size > 0) {
        ssize_t written = write(fd, at, size);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            break;
        at += written;
        size -= size_t(written);
    }
    close(fd);
}

// Another client asks for this application's content in `type`.
void sourceSend(void* data, wl_data_source*, const char* type, int32_t fd) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    prMutexLock(&app->soonLock);
    AppDataStore& store = app->clipboard;
    if (strcmp(type, kHtml) == 0) {
        RawArray<char> html;
        html.append(store.html.data, store.html.count);
        prMutexUnlock(&app->soonLock);
        writeAll(fd, html.data, html.count);
        html.reset();
        return;
    }
    if (strcmp(type, kUris) == 0) {
        RawArray<char> list;
        const PrStringView* urls = appStringsViews(store.urls);
        for (uint32_t i = 0; urls != nullptr && i < store.urls.ends.count; ++i) {
            list.append(urls[i].data, uint32_t(urls[i].size));
            list.append("\r\n", 2);
        }
        prMutexUnlock(&app->soonLock);
        writeAll(fd, list.data, list.count);
        list.reset();
        return;
    }
    RawArray<char> text;
    text.append(store.text.data, store.text.count);
    prMutexUnlock(&app->soonLock);
    writeAll(fd, text.data, text.count);
    text.reset();
}

// Another client took the selection, and this application's source is no longer offered.
void sourceCancelled(void* data, wl_data_source* source) {
    WaylandApp* app = static_cast<WaylandApp*>(data);
    if (app->source == source)
        app->source = nullptr;
    wl_data_source_destroy(source);
}

void sourceTarget(void*, wl_data_source*, const char*) {
}

void sourceDropPerformed(void*, wl_data_source*) {
}

void sourceFinished(void*, wl_data_source*) {
}

void sourceAction(void*, wl_data_source*, uint32_t) {
}

constexpr wl_data_source_listener kSourceListener = {
    .target = sourceTarget,
    .send = sourceSend,
    .cancelled = sourceCancelled,
    .dnd_drop_performed = sourceDropPerformed,
    .dnd_finished = sourceFinished,
    .action = sourceAction,
};

// Answers the first read that waits, with the bytes of its transfer, or with no content if `found` is false.
void finishRead(WaylandApp* app, bool found) {
    prMutexLock(&app->soonLock);
    WaylandRead read = app->reads.data[0];
    app->reads.erase(0);
    prMutexUnlock(&app->soonLock);
    if (app->transferFd >= 0)
        close(app->transferFd);
    app->transferFd = -1;
    PrStringView text(reinterpret_cast<const char*>(app->transferBytes.data), app->transferBytes.count);
    AppAnswer* answer = appAnswerCreate(AppAnswerKind_Store, read.request, PrStatus_Ok);
    if (found && read.kind == PrAppDataReadKind_Text)
        appDataStoreSetText(answer->store, text);
    else if (found && read.kind == PrAppDataReadKind_Html)
        appDataStoreSetHtml(answer->store, text);
    else if (found && read.kind == PrAppDataReadKind_Urls) {
        size_t start = 0;
        while (start < text.size) {
            size_t end = start;
            while (end < text.size && text.data[end] != '\n' && text.data[end] != '\r')
                ++end;
            if (end > start && text.data[start] != '#')
                appDataStoreAddUrl(answer->store, PrStringView(text.data + start, end - start));
            start = end + 1;
        }
    }
    app->transferBytes.clear();
    appLinuxAnswerDeliver(app, answer);
}

// Starts the transfer of the first read that waits: from the selection's offer, or at once from the selection's forms
// or from this application's own content.
void startRead(WaylandApp* app) {
    prMutexLock(&app->soonLock);
    bool any = app->reads.count != 0;
    WaylandRead read = any ? app->reads.data[0] : WaylandRead{};
    prMutexUnlock(&app->soonLock);
    if (!any)
        return;
    if (app->source != nullptr) {
        prMutexLock(&app->soonLock);
        app->reads.erase(0);
        AppAnswer* answer = appAnswerCreate(AppAnswerKind_Store, read.request, PrStatus_Ok);
        appDataStoreSet(answer->store, appDataStoreContent(app->clipboard));
        prMutexUnlock(&app->soonLock);
        appLinuxAnswerDeliver(app, answer);
        return;
    }
    WaylandOffer* offer = app->selection != nullptr ? offerOf(app, app->selection) : nullptr;
    WaylandOfferFlags forms = offer != nullptr ? offer->forms : 0;
    if (read.kind == PrAppDataReadKind_Forms) {
        prMutexLock(&app->soonLock);
        app->reads.erase(0);
        prMutexUnlock(&app->soonLock);
        AppAnswer* answer = appAnswerCreate(AppAnswerKind_Store, read.request, PrStatus_Ok);
        if ((forms & WaylandOfferFlag_Text) != 0)
            answer->store.forms |= PrAppDataFormFlag_Text;
        if ((forms & WaylandOfferFlag_Html) != 0)
            answer->store.forms |= PrAppDataFormFlag_Html;
        if ((forms & WaylandOfferFlag_Uris) != 0)
            answer->store.forms |= PrAppDataFormFlag_Urls;
        appLinuxAnswerDeliver(app, answer);
        return;
    }
    const char* type = nullptr;
    if (read.kind == PrAppDataReadKind_Text && (forms & WaylandOfferFlag_Text) != 0)
        type = offer->utf8 ? kTextUtf8 : kText;
    else if (read.kind == PrAppDataReadKind_Html && (forms & WaylandOfferFlag_Html) != 0)
        type = kHtml;
    else if (read.kind == PrAppDataReadKind_Urls && (forms & WaylandOfferFlag_Uris) != 0)
        type = kUris;
    int pipes[2];
    if (type == nullptr || pipe2(pipes, O_CLOEXEC) != 0) {
        finishRead(app, false);
        return;
    }
    // The owner writes into the pipe, and the loop reads it as it fills.
    wl_data_offer_receive(app->selection, type, pipes[1]);
    close(pipes[1]);
    fcntl(pipes[0], F_SETFL, O_NONBLOCK);
    app->transferFd = pipes[0];
    app->transferBytes.clear();
    wl_display_flush(app->display);
}

} // namespace

void waylandDataStart(WaylandApp* app) {
    if (app->dataDevice != nullptr || app->dataManager == nullptr || app->seat == nullptr)
        return;
    app->dataDevice = wl_data_device_manager_get_data_device(app->dataManager, app->seat);
    wl_data_device_add_listener(app->dataDevice, &kDeviceListener, app);
}

void waylandDataRead(PrApp* base, const PrAppDataRead* read) {
    WaylandApp* app = waylandAppOf(base);
    bool clipboard = read->source == kPrAppDataSourceClipboard;
    bool readable = read->kind == PrAppDataReadKind_Forms || read->kind == PrAppDataReadKind_Text ||
        read->kind == PrAppDataReadKind_Html || read->kind == PrAppDataReadKind_Urls;
    // The selection of Wayland's primary selection protocol, and the forms that the backend does not transfer, are this
    // application's own.
    if (!clipboard || !readable || app->dataDevice == nullptr) {
        appLinuxDataRead(base, read);
        return;
    }
    uint32_t id = appDataRequestsAdd(app->requests, read->source, read->kind, read->done, read->context, read->type);
    prMutexLock(&app->soonLock);
    app->reads.push(WaylandRead{.request = id, .kind = read->kind});
    prMutexUnlock(&app->soonLock);
    appLinuxSignal(app);
}

PrStatus waylandDataWrite(PrApp* base, PrAppDataSource source, const PrAppDataContent* content) {
    WaylandApp* app = waylandAppOf(base);
    PrStatus status = appLinuxDataWrite(base, source, content);
    if (status != PrStatus_Ok || source != kPrAppDataSourceClipboard || app->dataDevice == nullptr)
        return status;
    // The compositor takes a selection only for the serial of an input event that this application received.
    if (app->source != nullptr)
        wl_data_source_destroy(app->source);
    app->source = wl_data_device_manager_create_data_source(app->dataManager);
    wl_data_source_add_listener(app->source, &kSourceListener, app);
    if ((content->forms & PrAppDataFormFlag_Text) != 0) {
        wl_data_source_offer(app->source, kTextUtf8);
        wl_data_source_offer(app->source, kText);
        wl_data_source_offer(app->source, kUtf8String);
    }
    if ((content->forms & PrAppDataFormFlag_Html) != 0)
        wl_data_source_offer(app->source, kHtml);
    if ((content->forms & PrAppDataFormFlag_Urls) != 0)
        wl_data_source_offer(app->source, kUris);
    wl_data_device_set_selection(app->dataDevice, app->source, app->inputSerial);
    wl_display_flush(app->display);
    return PrStatus_Ok;
}

uint32_t waylandDataPoll(WaylandApp* app, struct pollfd* fds) {
    // A read that waits starts its transfer before the loop waits.
    for (uint32_t i = 0; i < 64 && app->transferFd < 0 && app->running; ++i) {
        prMutexLock(&app->soonLock);
        bool any = app->reads.count != 0;
        prMutexUnlock(&app->soonLock);
        if (!any)
            break;
        startRead(app);
    }
    if (app->transferFd < 0)
        return 0;
    fds[0] = pollfd{.fd = app->transferFd, .events = POLLIN, .revents = 0};
    return 1;
}

void waylandDataService(WaylandApp* app, bool ready) {
    if (!ready || app->transferFd < 0)
        return;
    uint8_t buffer[16384];
    for (;;) {
        ssize_t got = read(app->transferFd, buffer, sizeof(buffer));
        if (got > 0) {
            app->transferBytes.append(buffer, uint32_t(got));
            continue;
        }
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0 && errno == EAGAIN)
            return;
        // The owner closed its end: the transfer is complete.
        finishRead(app, true);
        return;
    }
}

void waylandDataReset(WaylandApp* app) {
    if (app->transferFd >= 0)
        close(app->transferFd);
    app->transferFd = -1;
    app->transferBytes.reset();
    app->reads.reset();
    if (app->source != nullptr)
        wl_data_source_destroy(app->source);
    app->source = nullptr;
    for (uint32_t i = 0; i < app->offers.count; ++i)
        wl_data_offer_destroy(app->offers.data[i].offer);
    app->offers.reset();
    app->selection = nullptr;
    if (app->dataDevice != nullptr)
        wl_data_device_release(app->dataDevice);
    app->dataDevice = nullptr;
}

} // namespace pr_impl
