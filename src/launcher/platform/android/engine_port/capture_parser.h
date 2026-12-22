// Capture decoder state shared by capture_jni.cpp (JNI entry) and
// capture_parser.cpp (HTTP/2 + HTTP/1.x protocol parser).
#pragma once

#include <cstddef>
#include <cstdint>

namespace desk {

// 0x10 slots of 0x1db18 bytes each; the parser keeps a pointer to its
// dynamically allocated state in the first 8 bytes of every slot.
struct DecoderSlot {
  uint8_t raw[0x1db18];
};

// 0xdb774: decoder handle returned to Java as a jlong.
struct CaptureDecoder {
  DecoderSlot* slots;
};

// Shared capture generation counter mapped over a 4-byte file (0x9c4110).
struct CaptureSharedState {
  uint32_t generation;
};

// Feed descriptor written by nativeFeed: {void* data; int32_t size; int32_t cap}.
struct FeedOutput {
  void* data;
  uint32_t length;
  uint32_t capacity;
};

// Release parser state owned by one slot.
void decoder_slot_release(DecoderSlot* slot);

// 0xdb9c8 - feed bytes into the decoder for the connection keyed by
// `session_key` (the original keys slots by the timestamp argument).
// direction: 0 = client->server, 1 = server->client, 0x7f = raw HTTP/2 frame.
void decoder_feed_impl(CaptureDecoder* decoder, uint64_t session_key,
                       int direction, const uint8_t* data, int len,
                       uint64_t extra, FeedOutput* out);

}  // namespace desk
