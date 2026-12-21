// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from XRDroid unity_pause_bridge.
#pragma once

#include <jni.h>

namespace venture::quest_layer {

void installUnityPauseBridge(JavaVM* vm);

}  // namespace venture::quest_layer
