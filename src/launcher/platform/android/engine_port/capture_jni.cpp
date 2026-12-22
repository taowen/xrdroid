// JNI entry layer of libnative.so for com.sanbuff.virtual.capture.*
// Reconstructed from lib/arm64-v8a/libnative.so (AArch64).

#include "vapp_native.h"
#include "capture_parser.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <pthread.h>

namespace desk {

// Decoder / feed layouts are shared with capture_parser.cpp (capture_parser.h).

// Shared capture ring buffer protected by the wait/notify mutex (0x9c4110).
// CaptureSharedState is declared in capture_parser.h.
CaptureSharedState* g_capture_state = nullptr;  // 0x9c4110

// 0xdb774 - allocate a decoder handle (calloc(1, sizeof(void*)) + slot table).
CaptureDecoder* decoder_new() {
  auto* handle = static_cast<CaptureDecoder*>(calloc(1, sizeof(CaptureDecoder)));
  if (!handle)
    return nullptr;
  handle->slots = static_cast<DecoderSlot*>(calloc(0x10, sizeof(DecoderSlot)));
  if (!handle->slots) {
    free(handle);
    return nullptr;
  }
  return handle;
}

// 0x13414c - release one slot-owned object (virtual destructor sequence).
extern void release_slot_object(void* object);

// 0xdb808 - release a decoder handle, every slot's parser state, then the
// slot array and the handle itself.
void decoder_free(CaptureDecoder* decoder) {
  if (!decoder)
    return;
  if (decoder->slots) {
    for (int i = 0; i < 0x10; i++)
      decoder_slot_release(&decoder->slots[i]);
    free(decoder->slots);
  }
  free(decoder);
}

// 0xdb560 - open/map the shared generation file for the given name.
extern int capture_wait_prepare(const char* name);

// 0xdb6ec - pthread_cond_timedwait on the capture condition variable.
extern void capture_cond_timedwait(int op, CaptureSharedState* state,
                                   int unused, uint32_t generation,
                                   const timespec* deadline, int flags);

}  // namespace desk

extern "C" {

// 0xdd800 (36 bytes) -> 0xdb774
JNIEXPORT jlong JNICALL
Java_com_sanbuff_virtual_capture_CaptureDecoder_nativeNew(JNIEnv*, jclass) {
  return reinterpret_cast<jlong>(desk::decoder_new());
}

// 0xdd824 (44 bytes) -> 0xdb808
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_capture_CaptureDecoder_nativeFree(JNIEnv*, jclass,
                                                           jlong handle) {
  desk::decoder_free(reinterpret_cast<desk::CaptureDecoder*>(handle));
}

// 0xdd850 (436 bytes)
JNIEXPORT jbyteArray JNICALL
Java_com_sanbuff_virtual_capture_CaptureDecoder_nativeFeed(
    JNIEnv* env, jclass, jlong handle, jlong timestamp, jint direction,
    jbyteArray input, jlong extra) {
  if (handle == 0 || input == nullptr)
    return nullptr;
  jsize len = env->GetArrayLength(input);
  if (len < 1)
    return nullptr;
  auto* bytes = static_cast<jbyte*>(env->GetPrimitiveArrayCritical(input, nullptr));
  if (!bytes)
    return nullptr;

  desk::FeedOutput out{nullptr, 0, 0};
  desk::decoder_feed_impl(
      reinterpret_cast<desk::CaptureDecoder*>(handle),
      static_cast<uint64_t>(timestamp), direction,
      reinterpret_cast<const uint8_t*>(bytes), len,
      static_cast<uint64_t>(extra), &out);
  env->ReleasePrimitiveArrayCritical(input, bytes, JNI_ABORT);

  if (out.length < 1) {
    free(out.data);
    return nullptr;
  }
  jsize out_len = static_cast<jsize>(out.length);
  jbyteArray result = env->NewByteArray(out_len);
  if (result)
    env->SetByteArrayRegion(result, 0, out_len,
                            static_cast<const jbyte*>(out.data));
  free(out.data);
  return result;
}

// 0xdb394 (460 bytes)
JNIEXPORT jlong JNICALL
Java_com_sanbuff_virtual_capture_CaptureRecorder_nativeWaitNotify(
    JNIEnv* env, jclass, jstring name, jlong generation, jint timeout_ms) {
  if (name == nullptr)
    return 0;
  const char* utf = env->GetStringUTFChars(name, nullptr);
  int rc = -1;
  if (utf)
    rc = desk::capture_wait_prepare(utf);
  if (utf)
    env->ReleaseStringUTFChars(name, utf);

  if (rc != 0 || desk::g_capture_state == nullptr)
    return -1;

  // Generation is 32-bit in shared memory; compare zero-extended against the
  // full 64-bit jlong argument, matching the original 64-bit comparison.
  uint32_t current = desk::g_capture_state->generation;
  uint32_t result = current;
  if (static_cast<uint64_t>(current) == static_cast<uint64_t>(generation)) {
    timespec deadline{};
    deadline.tv_sec = static_cast<time_t>(timeout_ms / 1000);
    deadline.tv_nsec = static_cast<long>(timeout_ms % 1000) * 1000000L;
    desk::capture_cond_timedwait(0x62, desk::g_capture_state, 0, current,
                                 &deadline, 0);
    result = desk::g_capture_state->generation;
  }
  return static_cast<jlong>(result);
}

}  // extern "C"
