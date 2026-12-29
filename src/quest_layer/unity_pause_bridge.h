// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <jni.h>

namespace venture::quest_layer {
// Prevents Unity's Oculus XR Plugin from detaching a thread while managed
// UnityPlayer.nativePause frames are still on the stack.
void install_unity_pause_bridge(JavaVM* vm);
}  // namespace venture::quest_layer
