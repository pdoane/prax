// Courier's protocol logs (trace.h).

#include "apps/courier/trace.h"

#include "pr/ascii.h"
#include "pr/file.h"
#include "pr/imap.h"
#include "pr/smtp.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

namespace courier {

namespace {

// A connection's log: the file and the offset of its next line, each side's unfinished last line, and the redaction
// state for the connection's protocol.
struct ConnectionLog {
    PrFileHandle* file = nullptr;
    uint64_t offset = 0;
    String partial[2];              // the partial line in each direction (PrNetDirection)
    TraceProtocol protocol = TraceProtocol_Imap;
    PrImapRedaction imap{};
    PrSmtpRedaction smtp{};
};

// Writes `raw`, a line with its line break if it has one, to the log, redacted if the client sent it.
void writeLine(ConnectionLog& log, PrNetDirection direction, PrStringView raw) {
    bool sent = direction == PrNetDirection_Sent;
    PrStringView line = prStringTrimEndByte(prStringTrimEndByte(raw, '\n'), '\r');
    PrTextBuffer logged = {};
    prTextBufferAppend(&logged, sent ? "C: " : "S: ");
    if (!sent)
        prTextBufferAppend(&logged, line);
    if (log.protocol == TraceProtocol_Imap) {
        // The IMAP redaction counts a literal's bytes, line breaks among them.
        if (sent)
            prImapRedactClientLine(&log.imap, raw, &logged);
        else
            prImapRedactServerLine(&log.imap, line);
    } else {
        if (sent)
            prSmtpRedactClientLine(&log.smtp, line, &logged);
        else
            prSmtpRedactServerLine(&log.smtp, line);
    }
    prTextBufferAppendChar(&logged, '\n');
    if (prFileHandleWrite(log.file, log.offset, prStringBytes(prTextBufferView(&logged))))
        log.offset += logged.size;
    prTextBufferReset(&logged);
}

void logBytes(void* PR_NULLABLE context, PrNetDirection direction, PrByteView bytes) {
    ConnectionLog& log = *static_cast<ConnectionLog*>(context);
    String& partial = log.partial[direction];
    partial.append(prStringFromBytes(bytes));
    // Each line is written from where it starts, and what follows the last one is kept for the next bytes.
    PrStringView rest = partial.view();
    for (size_t end; (end = prStringFindByte(rest, '\n')) != rest.size;) {
        writeLine(log, direction, prStringHead(rest, end + 1));
        rest = prStringFrom(rest, end + 1);
    }
    if (rest.size != partial.view().size)
        partial = String(rest);
}

void closeLog(void* PR_NULLABLE context) {
    ConnectionLog* log = static_cast<ConnectionLog*>(context);
    for (uint32_t side = 0; side < 2; ++side) {
        if (!log->partial[side].isEmpty())
            writeLine(*log, PrNetDirection(side), log->partial[side].view());
    }
    prFileHandleClose(log->file);
    delete log;
}

} // namespace

String traceFileName(PrStringView name) {
    String file;
    for (char c : name) {
        bool kept = prAsciiIsLetter(c) || prAsciiIsDigit(c) || c == '@' || c == '.' || c == '-' || c == '_';
        file.append(kept ? c : '_');
    }
    if (prStringTrimEndByte(file.view(), '.').isEmpty())
        file.append('_');
    return file;
}

PrNetStream* traceConnection(PrNetStream* stream, PrFileSystem* fs, PrStringView directory, PrStringView name,
        TraceProtocol protocol) {
    if (directory.isEmpty())
        return stream;
    ConnectionLog* log = new ConnectionLog;
    log->protocol = protocol;
    prFileHandleOpen(fs, format("{}/{}.log", directory, traceFileName(name)), PrFileAccess_Create, &log->file);
    if (log->file == nullptr) {
        delete log;
        return stream;
    }
    prFileHandleSize(log->file, &log->offset);
    PrNetTrace trace{.bytes = logBytes, .destroyed = closeLog, .context = log};
    return prNetStreamTrace(stream, &trace);
}

} // namespace courier
