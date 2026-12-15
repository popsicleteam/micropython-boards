#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "py/obj.h"
#include "py/runtime.h"

// ---------------------------------------------------------------------------
// audio_bytes_t: a growable, 16-byte aligned byte buffer.
//
// Every allocation is done with heap_caps_aligned_alloc(16, ...) so the data
// pointer can be handed straight to the esp_audio_codec / esp_audio_effects
// SIMD kernels without an intermediate realignment copy (zero-copy output).
// ---------------------------------------------------------------------------
typedef struct {
  uint8_t* data;
  size_t len;
  size_t cap;
} audio_bytes_t;

void audio_bytes_init(audio_bytes_t* b);
void audio_bytes_free(audio_bytes_t* b);
void audio_bytes_reset(audio_bytes_t* b);
// Ensure cap >= need, growing (and preserving len bytes) as required.
bool audio_bytes_reserve(audio_bytes_t* b, size_t need);
// Append n bytes from src, growing as required.
bool audio_bytes_append(audio_bytes_t* b, const void* src, size_t n);
// Drop the first n bytes, keeping the remainder (memmove).
void audio_bytes_consume(audio_bytes_t* b, size_t n);

// ---------------------------------------------------------------------------
// Codec base object and shared state machine.
//
// audio.MP3 / audio.OPUS embed an audio_codec_t as their first member so the
// pipeline can drive any codec through the same vtable, while the esp_audio_*
// handles live inside the opaque state structs below (defined in the .c file so
// the esp headers never leak into these headers / the qstr collection pass).
// ---------------------------------------------------------------------------
typedef enum {
  AUDIO_CODEC_MP3 = 0,
  AUDIO_CODEC_OPUS = 1,
} audio_codec_kind_t;

typedef struct {
  mp_obj_base_t base;
  void* state;      // decoder state
  void* enc_state;  // encoder state (OPUS only, NULL when decode-only)
  bool is_decoder;
  // Decode one chunk of compressed input into PCM (appends to `pcm`). Any
  // trailing partial frame is kept internally for the next call.
  bool (*decode_block)(void* state, const uint8_t* in, size_t in_len, audio_bytes_t* pcm);
  // Encode PCM (appends complete frames of output to `out`). Trailing partial
  // frames are kept internally for the next call.
  bool (*encode_block)(void* state, const uint8_t* in, size_t in_len, audio_bytes_t* out);
} audio_codec_t;

// Cast a Python object to its embedded audio_codec_t (or NULL if not a codec).
audio_codec_t* audio_codec_cast(mp_obj_t obj);

// The concrete codec types.
extern const mp_obj_type_t audio_mp3_type;
extern const mp_obj_type_t audio_opus_type;

// Open / close underlying decoder & encoder state. Return NULL on failure.
void* audio_decoder_state_open(audio_codec_kind_t kind, int sample_rate, int channels);
void audio_decoder_state_close(void* state);
void audio_decoder_state_info(void* state, int* sample_rate, int* channels, int* bits, int* frame_size);

void* audio_encoder_state_open(audio_codec_kind_t kind, int sample_rate, int channels, int bitrate, int complexity);
void audio_encoder_state_close(void* state);
void audio_encoder_state_frame_info(void* state, int* in_size, int* out_size);
void audio_encoder_state_attrs(void* state, int* sample_rate, int* channels, int* bitrate);

// Vtable implementations shared by MP3 / OPUS.
bool audio_decoder_decode_block(void* state, const uint8_t* in, size_t in_len, audio_bytes_t* pcm);
bool audio_encoder_encode_block(void* state, const uint8_t* in, size_t in_len, audio_bytes_t* out);

// Build the vtable for a freshly-opened codec object. Always opens a decoder;
// when want_encode is true (OPUS only) also opens an encoder into enc_state.
void audio_codec_init(audio_codec_t* codec, audio_codec_kind_t kind, int sample_rate, int channels, int bitrate, int complexity, bool want_encode);

// Release both the decoder and (if present) encoder state.
void audio_codec_deinit(audio_codec_t* codec);

// Shared one-shot decode()/encode() helpers used by audio.MP3 / audio.OPUS.
mp_obj_t audio_codec_decode_once(audio_codec_t* codec, mp_obj_t buf_obj, mp_obj_t out_obj);
mp_obj_t audio_codec_encode_once(void* enc_state, mp_obj_t buf_obj, mp_obj_t out_obj);
