// The part of libpulse that the output calls, loaded as the program runs, so that a program runs on a system without
// the library. The names are the library's without pa_.

#pragma once

#include "pr/base.h"

#include <pulse/pulseaudio.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Expands X(name) for each function.
#define PR_PULSE_FUNCTIONS(X) \
    X(mainloop_new) \
    X(mainloop_free) \
    X(mainloop_get_api) \
    X(mainloop_prepare) \
    X(mainloop_poll) \
    X(mainloop_dispatch) \
    X(mainloop_wakeup) \
    X(context_new) \
    X(context_connect) \
    X(context_get_state) \
    X(context_get_server_info) \
    X(context_disconnect) \
    X(context_unref) \
    X(operation_unref) \
    X(channel_map_init_extend) \
    X(proplist_new) \
    X(proplist_sets) \
    X(proplist_free) \
    X(stream_new_with_proplist) \
    X(stream_connect_playback) \
    X(stream_get_state) \
    X(stream_writable_size) \
    X(stream_begin_write) \
    X(stream_cancel_write) \
    X(stream_write) \
    X(stream_get_latency) \
    X(stream_disconnect) \
    X(stream_unref)

// The functions. The tests stand in for them.
struct PulseApi {
#define PR_PULSE_FIELD(name) decltype(&pa_##name) name;
    PR_PULSE_FUNCTIONS(PR_PULSE_FIELD)
#undef PR_PULSE_FIELD
};

// Returns libpulse's functions, loading the library at the first call and keeping it, or null if the system has no
// libpulse or one that lacks a function. Any thread may call it.
const PulseApi* PR_NULLABLE pulseApi();

} // namespace pr_impl

PR_ASSUME_NONNULL_END
