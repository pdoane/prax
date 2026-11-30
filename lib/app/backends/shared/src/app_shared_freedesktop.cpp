// The shell of the Linux backends (app_shared_freedesktop.h).

#include "app/backends/shared/src/app_shared_freedesktop.h"

#include "pr/alloc.h"
#include "pr/posix_string.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"

#include "app/backends/shared/src/app_shared_linux.h"

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

namespace pr_impl {

namespace {

// Starts xdg-open with `argument`, and does not wait for it. xdg-open returns once the handler starts, and a child that
// nobody waits for would stay a zombie, so a first child starts xdg-open and exits at once, and the system reaps
// xdg-open. Returns Io if xdg-open could not start.
PrStatus xdgOpen(PrStringView argument) {
    char* copy = prPosixStringCopy(argument);
    if (copy == nullptr)
        return PrStatus_Syntax;
    pid_t child = fork();
    if (child == 0) {
        pid_t opener = 0;
        char program[] = "xdg-open";
        char* arguments[] = {program, copy, nullptr};
        int started = posix_spawnp(&opener, program, nullptr, nullptr, arguments, environ);
        _exit(started == 0 ? 0 : 127);
    }
    prMemoryFree(copy);
    if (child < 0)
        return PrStatus_Io;
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? PrStatus_Ok : PrStatus_Io;
}

// Writes the directory of the user's trash, $XDG_DATA_HOME/Trash or ~/.local/share/Trash, to `out`.
bool trashDirectory(char* out, size_t size) {
    const char* data = getenv("XDG_DATA_HOME");
    if (data != nullptr && data[0] == '/')
        return snprintf(out, size, "%s/Trash", data) < int(size);
    const char* home = getenv("HOME");
    if (home == nullptr || home[0] == '\0')
        return false;
    return snprintf(out, size, "%s/.local/share/Trash", home) < int(size);
}

// Makes a directory and those above it that are missing.
void makeDirectories(char* path) {
    for (char* at = path + 1; *at != '\0'; ++at) {
        if (*at != '/')
            continue;
        *at = '\0';
        mkdir(path, 0700);
        *at = '/';
    }
    mkdir(path, 0700);
}

// Appends `text` to `out` with the characters that a trash record's path escapes as a URI does.
void appendEscaped(RawArray<char>& out, const char* text) {
    static const char kHex[] = "0123456789ABCDEF";
    for (const char* at = text; *at != '\0'; ++at) {
        unsigned char c = static_cast<unsigned char>(*at);
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' ||
            c == '-' || c == '_' || c == '.' || c == '~';
        if (plain) {
            out.push(char(c));
        } else {
            out.push('%');
            out.push(kHex[c >> 4]);
            out.push(kHex[c & 0xF]);
        }
    }
}

} // namespace

bool appLinuxIsUrl(PrStringView text) {
    size_t colon = 0;
    while (colon < text.size && text.data[colon] != ':')
        ++colon;
    if (colon < 2 || colon == text.size)
        return false;
    for (size_t i = 0; i < colon; ++i) {
        char c = text.data[i];
        bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        bool other = (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.';
        if (!letter && (i == 0 || !other))
            return false;
    }
    for (size_t i = colon + 1; i < text.size; ++i) {
        unsigned char c = static_cast<unsigned char>(text.data[i]);
        if (c <= 0x20 || c == 0x7F || c == '"' || c == '<' || c == '>' || c == '\\' || c == '^' || c == '`' ||
                c == '{' || c == '|' || c == '}')
            return false;
    }
    return true;
}

PrStatus appLinuxOpenUrl(PrApp*, PrStringView url) {
    if (!appLinuxIsUrl(url))
        return PrStatus_Syntax;
    return xdgOpen(url);
}

PrStatus appLinuxRevealPath(PrApp* base, PrStringView path) {
    char* copy = prPosixStringCopy(path);
    struct stat info{};
    bool exists = copy != nullptr && stat(copy, &info) == 0;
    prMemoryFree(copy);
    if (!exists)
        return PrStatus_NotFound;
    if (static_cast<AppLinux*>(base)->headless)
        return PrStatus_NotSupported;
    // A file manager opens the directory that holds the file, or the directory itself.
    PrStringView directory = path;
    if (!S_ISDIR(info.st_mode)) {
        size_t slash = path.size;
        while (slash > 0 && path.data[slash - 1] != '/')
            --slash;
        directory = slash > 1 ? PrStringView(path.data, slash - 1) : PrStringView("/");
    }
    return xdgOpen(directory);
}

PrStatus appLinuxTrashPath(PrApp*, PrStringView path) {
    char* source = prPosixStringCopy(path);
    struct stat info{};
    if (source == nullptr || lstat(source, &info) != 0) {
        prMemoryFree(source);
        return PrStatus_NotFound;
    }
    char trash[4096];
    if (!trashDirectory(trash, sizeof(trash))) {
        prMemoryFree(source);
        return PrStatus_NotSupported;
    }
    char files[4200];
    char infos[4200];
    snprintf(files, sizeof(files), "%s/files", trash);
    snprintf(infos, sizeof(infos), "%s/info", trash);
    makeDirectories(files);
    makeDirectories(infos);
    // The trashed file keeps its name, with a number after it if the trash holds that name. The record is made first,
    // with O_EXCL, so that two processes never take one name.
    const char* name = strrchr(source, '/');
    name = name != nullptr ? name + 1 : source;
    char record[8600];
    char target[8600];
    int file = -1;
    for (uint32_t attempt = 1; attempt < 10000 && file < 0; ++attempt) {
        if (attempt == 1) {
            snprintf(record, sizeof(record), "%s/%s.trashinfo", infos, name);
            snprintf(target, sizeof(target), "%s/%s", files, name);
        } else {
            snprintf(record, sizeof(record), "%s/%s.%u.trashinfo", infos, name, attempt);
            snprintf(target, sizeof(target), "%s/%s.%u", files, name, attempt);
        }
        file = open(record, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (file < 0 && errno != EEXIST)
            break;
    }
    PrStatus status = PrStatus_Ok;
    if (file < 0) {
        status = PrStatus_Io;
    } else {
        char absolute[4096];
        const char* original = realpath(source, absolute) != nullptr ? absolute : source;
        time_t now = time(nullptr);
        struct tm local{};
        localtime_r(&now, &local);
        char date[32];
        strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &local);
        RawArray<char> text;
        const char header[] = "[Trash Info]\nPath=";
        text.append(header, sizeof(header) - 1);
        appendEscaped(text, original);
        const char deletion[] = "\nDeletionDate=";
        text.append(deletion, sizeof(deletion) - 1);
        text.append(date, uint32_t(strlen(date)));
        text.push('\n');
        bool written = write(file, text.data, text.count) == ssize_t(text.count);
        text.reset();
        close(file);
        if (!written)
            status = PrStatus_Io;
        else if (rename(source, target) != 0)
            status = errno == EXDEV ? PrStatus_NotSupported : PrStatus_Io;
        if (status != PrStatus_Ok)
            unlink(record);
    }
    prMemoryFree(source);
    return status;
}

} // namespace pr_impl
