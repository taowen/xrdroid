// Binary AndroidManifest.xml (AXML) reader used by the zygote
// preload path (0x19a7e8 / 0x19ca40 in libnative).  Extracts an attribute
// value of the <application> element directly from the target APK.
#pragma once

#include <cstddef>

namespace desk {

// Reads `attr_name` (e.g. "zygotePreloadName") from the <application>
// element of `apk_path`'s AndroidManifest.xml.  Returns true and copies the
// UTF-8 value when found.
bool apex_manifest_application_attr(const char* apk_path, const char* attr_name,
                                    char* out, size_t out_size);

}  // namespace desk
