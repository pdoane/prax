#include "mail/src/mail_events.h"

#include "pr/net.h"
#include "pr/string_ops.h"

#include "mail/src/mail_engine.h"
#include "mail/src/mail_model.h"
#include "mail/src/mail_store.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Events

void report(MailEngine* engine, const PrMailEvent& event) {
    if (engine->desc.event != nullptr)
        engine->desc.event(engine->desc.eventContext, &event);
}

void flushTask(void* PR_NULLABLE context);

void scheduleFlush(MailEngine* engine) {
    if (engine->flushPosted)
        return;
    engine->flushPosted = true;
    mailEngineAddReference(engine);
    prNetPost(engine->desc.net, flushTask, engine);
}

// Reports the queued events.
void flushTask(void* PR_NULLABLE context) {
    MailEngine* engine = static_cast<MailEngine*>(context);
    engine->flushPosted = false;
    if (engine->destroyed) {
        mailEngineDropReference(engine);
        return;
    }
    // Take the events first, because reporting one may queue more.
    RawArray<MailQueuedEvent> events = engine->events;
    MailBytes texts = engine->eventTexts;
    engine->events = RawArray<MailQueuedEvent>{};
    engine->eventTexts = MailBytes{};
    for (MailQueuedEvent& queued : events) {
        if (engine->destroyed)
            break;
        queued.event.folder = prStringFromBytes(PrByteView{texts.data + queued.folderStart, queued.folderSize});
        queued.event.text = prStringFromBytes(PrByteView{texts.data + queued.textStart, queued.textSize});
        report(engine, queued.event);
    }
    events.reset();
    texts.reset();
    mailEngineDropReference(engine);
}

} // namespace

void mailEngineQueueEvent(MailEngine* engine, PrMailEvent event, PrStringView folder, PrStringView text) {
    if (event.kind == PrMailEventKind_Progress) {
        for (MailQueuedEvent& queued : engine->events) {
            if (queued.event.kind == event.kind && queued.event.operation == event.operation) {
                queued.event.phase = event.phase;
                queued.event.done = event.done;
                queued.event.total = event.total;
                return;
            }
        }
    }
    if (event.kind == PrMailEventKind_Messages || event.kind == PrMailEventKind_Folders) {
        for (const MailQueuedEvent& queued : engine->events) {
            PrStringView held = prStringFromBytes(PrByteView{
                engine->eventTexts.data + queued.folderStart,
                queued.folderSize,
            });
            if (queued.event.kind == event.kind && held == folder)
                return;
        }
    }
    MailQueuedEvent queued{.event = event, .folderSize = uint32_t(folder.size), .textSize = uint32_t(text.size)};
    queued.folderStart = engine->eventTexts.count;
    mailAppend(engine->eventTexts, prStringBytes(folder));
    queued.textStart = engine->eventTexts.count;
    mailAppend(engine->eventTexts, prStringBytes(text));
    engine->events.push(queued);
    scheduleFlush(engine);
}

void mailEngineReportState(MailEngine* engine, PrMailState state, PrStringView text, PrStatus status) {
    engine->state = state;
    mailEngineQueueEvent(engine, PrMailEvent{.kind = PrMailEventKind_State, .state = state, .status = status}, {}, text);
}

bool mailEngineWritten(MailEngine* engine, PrStatus status) {
    if (status == PrStatus_Ok)
        return true;
    mailEngineStoreFailed(engine, status, "the store could not keep what the server reported");
    return false;
}

void mailEngineStoreFailed(MailEngine* engine, PrStatus status, PrStringView why) {
    // Damage stays until the owner repairs the store, so reading it again would fail again.
    engine->damaged = engine->damaged || status == PrStatus_InvalidData;
    if (engine->storeFailed == PrStatus_Ok) {
        engine->storeFailed = status;
        mailBytesSet(engine->storeWhy, prStringBytes(why));
    }
    mailEngineDrop(engine, "the store failed");
}

void mailOperationFailStoreRead(MailEngine* engine, MailOp* operation, PrStatus status) {
    mailEngineStoreFailed(engine, status, kMailStoreUnread);
    if (!operation->failed) {
        operation->failed = true;
        mailBytesSet(operation->failure, prStringBytes(kMailStoreUnread));
    }
}

} // namespace pr_impl
