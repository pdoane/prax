// SMTP STARTTLS: the plaintext exchange before TLS on a port that upgrades with STARTTLS (pr/smtp_starttls.h).

#include "pr/smtp_starttls.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/atomic.h"
#include "pr/memory.h"
#include "pr/smtp.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

// The longest reply line that the exchange accepts.
constexpr uint32_t kMaxLine = 4096;

// What the exchange is waiting for the server to answer.
enum {
    StartTlsStage_Greeting,
    StartTlsStage_Ehlo,
    StartTlsStage_StartTls,
    StartTlsStage_Done,
};
typedef uint8_t StartTlsStage;

// The exchange. The TLS session that runs it and its creator each hold a reference. `line` holds the received part of
// the current incomplete line. `failure` is written once, on the thread that runs the prelude, and then `failed`
// publishes it to any thread, which reads it only once `failed` is set.
struct StartTls {
    Atomic<uint32_t> references;
    PrTextBuffer line;
    PrTextBuffer failure;
    Atomic<bool> failed;
    StartTlsStage stage;
    bool offered;                   // the EHLO reply listed STARTTLS
};

void release(StartTls* exchange) {
    if (exchange->references.fetchSub(1) != 1)
        return;
    prTextBufferReset(&exchange->line);
    prTextBufferReset(&exchange->failure);
    prMemoryFree(exchange);
}

// Fails the exchange with a description of why.
PrTlsPreludeStep refuse(StartTls* exchange, PrStringView why, PrStringView reply = {}) {
    exchange->stage = StartTlsStage_Done;
    if (exchange->failed.load())
        return PrTlsPreludeStep_Refused;
    prTextBufferAppend(&exchange->failure, why);
    if (!reply.isEmpty()) {
        prTextBufferAppend(&exchange->failure, ": ");
        prTextBufferAppend(&exchange->failure, reply);
    }
    exchange->failed.store(true);
    return PrTlsPreludeStep_Refused;
}

// Handles one reply line, without its line break. Returns More while the exchange continues.
PrTlsPreludeStep takeLine(StartTls* exchange, PrStringView line, PrTextBuffer* send) {
    if (line.size < 3 || !prAsciiIsDigit(line.data[0]) || !prAsciiIsDigit(line.data[1]) ||
            !prAsciiIsDigit(line.data[2]) || (line.size > 3 && line.data[3] != ' ' && line.data[3] != '-'))
        return refuse(exchange, "the server's reply does not parse", line);
    PrStringView code = prStringHead(line, 3);
    bool last = line.size == 3 || line.data[3] == ' ';
    PrStringView text = line.size > 4 ? prStringFrom(line, 4) : PrStringView{};
    switch (exchange->stage) {
        case StartTlsStage_Greeting:
            if (code != "220")
                return refuse(exchange, "the server refused the connection", line);
            if (!last)
                return PrTlsPreludeStep_More;
            prTextBufferAppend(send, "EHLO [127.0.0.1]\r\n");
            exchange->stage = StartTlsStage_Ehlo;
            return PrTlsPreludeStep_More;
        case StartTlsStage_Ehlo:
            if (code != "250")
                return refuse(exchange, "the server refused EHLO", line);
            // Each line after the first names an extension in its first word.
            exchange->offered = exchange->offered ||
                prAsciiEqualsFold(prStringHead(text, prStringFindByte(text, ' ')), "STARTTLS");
            if (!last)
                return PrTlsPreludeStep_More;
            if (!exchange->offered)
                return refuse(exchange, "the server does not offer STARTTLS");
            prTextBufferAppend(send, "STARTTLS\r\n");
            exchange->stage = StartTlsStage_StartTls;
            return PrTlsPreludeStep_More;
        case StartTlsStage_StartTls:
            if (code != "220")
                return refuse(exchange, "the server refused STARTTLS", line);
            if (!last)
                return PrTlsPreludeStep_More;
            exchange->stage = StartTlsStage_Done;
            return PrTlsPreludeStep_Secure;
        default:
            return PrTlsPreludeStep_Refused;
    }
}

PrTlsPreludeStep step(void* PR_NULLABLE context, PrByteView received, PrTextBuffer* send) {
    StartTls* exchange = static_cast<StartTls*>(context);
    PrStringView rest = prStringFromBytes(received);
    while (rest.size != 0) {
        size_t end = prStringFindByte(rest, '\n');
        prTextBufferAppend(&exchange->line, prStringHead(rest, end));
        if (prTextBufferView(&exchange->line).size > kMaxLine)
            return refuse(exchange, "the server's reply is too long");
        if (end == rest.size)
            return PrTlsPreludeStep_More;
        rest = prStringFrom(rest, end + 1);
        PrStringView line = prStringTrimEndByte(prTextBufferView(&exchange->line), '\r');
        PrTlsPreludeStep next = takeLine(exchange, line, send);
        prTextBufferResize(&exchange->line, 0);
        if (next == PrTlsPreludeStep_Refused)
            return next;
        // Plaintext after the reply that starts TLS may have been injected by an attacker (RFC 3207 section 5), so
        // fail.
        if (next == PrTlsPreludeStep_Secure)
            return rest.size == 0 ? next : refuse(exchange, "the server sent more before TLS started");
    }
    return PrTlsPreludeStep_More;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrSmtpStartTls : StartTls {};

PrSmtpStartTls* prSmtpStartTlsCreate(void) {
    PrSmtpStartTls* exchange = allocZeroed<PrSmtpStartTls>();
    exchange->references.store(1);
    return exchange;
}

void prSmtpStartTlsRetain(PrSmtpStartTls* exchange) {
    exchange->references.fetchAddRelaxed(1);
}

void prSmtpStartTlsRelease(PrSmtpStartTls* PR_NULLABLE exchange) {
    if (exchange != nullptr)
        release(exchange);
}

PrTlsPrelude prSmtpStartTlsPrelude(PrSmtpStartTls* exchange) {
    prSmtpStartTlsRetain(exchange);
    return PrTlsPrelude{
        .step = step,
        .release = [](void* PR_NULLABLE context) { release(static_cast<StartTls*>(context)); },
        .context = static_cast<StartTls*>(exchange),
    };
}

PrStringView prSmtpStartTlsFailure(const PrSmtpStartTls* exchange) {
    return exchange->failed.load() ? prTextBufferView(&exchange->failure) : PrStringView{};
}
