// SPDX-License-Identifier: GPL-3.0-or-later
// Empty ARM64 shared library returned for excluded guest Frida Gadget loads
// (e.g. System.loadLibrary("frda")) so the real gadget is never loaded and
// games whose startup calls loadLibrary("frda") do not throw UnsatisfiedLinkError.
void xrdroid_ignored_stub(void) {}
