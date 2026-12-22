// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

// ART runtime interaction ported from Sanbuff 1.6's application rebind stage
// (libnative 0x17eab4 -> 0x180d50 SetJavaDebuggable and 0x17efec noverify).
// Runs in the private guest process before application classes are loaded.
namespace venture::xr_art {

// Rebind the guest process runtime the same way the original "rebind" phase
// does before loading the target application:
//   * append the private library directory to LD_LIBRARY_PATH (0x17eab4);
//     setenv failures are checked and reported;
//   * call art::Runtime::SetJavaDebuggable(false) through libart.so (0x180d50);
//   * when noverify is requested (system property "debug.venture.noverify",
//     falling back to the original "debug.vdesk.noverify", or app config),
//     clear the Runtime verification-enabled flag discovered from the
//     IsVerificationEnabled() instruction stream (0x17efec).
// Returns a status string describing the result: "ok ...", "unavailable ..."
// or "partial ..." with debuggable/noverify/preload/library_path details.
// Missing libart symbols leave the runtime untouched and report unavailable.
// "ok" and "unavailable" are terminal for the process; a "partial" result is
// retried on the next call and completed steps are not repeated (the library
// path is not appended twice).
std::string prepare_runtime(const std::string& library_directory);

}  // namespace venture::xr_art
