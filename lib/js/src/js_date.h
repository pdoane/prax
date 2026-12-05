// Date: time values in milliseconds from the epoch, read and written in UTC and in the local time zone.
//
// ecma262 - https://tc39.es/ecma262/#sec-date-objects

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Date and its prototype.
void jsDateInit(JsRealm* realm);

// Creates a Date of the realm whose time value is TimeClip (ecma262/#sec-timeclip) of `time`.
JsObject* jsDateCreate(JsRealm* realm, double time);

// The time value of the current time on the realm's clock (PrJsRealmDesc), as Date.now() reads it.
double jsDateNow(const JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
