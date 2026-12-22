// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <jni.h>

#include <string>

// Readable port of the Sanbuff 1.6 Android Framework class/member cache
// (libnative 0x17c9fc -> 0x1816dc classes, 0x182460 fields/methods, and the
// 0x189aac reflection lookup for signatures that vary between API levels).
//
// 0x1816dc resolves every framework class once with FindClass/NewGlobalRef;
// 0x182460 resolves every field and method with GetFieldID/GetMethodID;
// 0x189aac walks Class.getDeclaredMethods for a name whose descriptor cannot
// be a compile-time constant.  The cached IDs stay alive for the lifetime of
// the process, exactly like the original engine's .bss arrays.
//
// The table is keyed by the original JVM names (slashes); entries for
// classes that do not exist on the current device are skipped with the
// pending exception cleared.
namespace venture::xr_framework {

// Resolve all cached classes, members and dynamic lookups.  Resolved entries
// are retained; a call after a partial result retries only the unresolved
// entries without duplicating global references.  Returns "ok ..." or
// "partial ..." with resolved/total counts for each table; a complete cache
// returns the cached "ok ..." status without touching JNI again.
std::string framework_cache_init(JNIEnv* env);

// Number of cache lookups performed after initialization completed.  During
// init itself every resolution goes through the same helpers, so this counts
// only real consumers outside the cache module.
int framework_cache_lookup_count();

}  // namespace venture::xr_framework
