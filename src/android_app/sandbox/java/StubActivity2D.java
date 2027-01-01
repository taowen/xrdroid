// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

/**
 * Host 2D Panel container Activity for Horizon OS / Quest 2D panel apps
 * (such as YouTube VR's YouTubeVrPanel2Activity). Omits pvr.app.type=vr so
 * PICO OS displays the Activity as a normal spatial 2D window instead of
 * hiding its surface behind a VR loading spinner waiting for an OpenXR frame.
 */
public final class StubActivity2D extends StubActivity {
    @Override boolean isVrMode() { return false; }
}
