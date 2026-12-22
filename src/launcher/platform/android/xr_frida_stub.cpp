// SPDX-License-Identifier: GPL-3.0-or-later
// Harmless substitute for guest-supplied Frida/Frida-like gadget libraries.
// Some modded APKs unconditionally call System.loadLibrary("frda") from a
// static initializer; loading an inert empty library keeps startup alive
// without loading the guest's gadget.
extern "C" int xr_frida_stub_placeholder() { return 0; }
