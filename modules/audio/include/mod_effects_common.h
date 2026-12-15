#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mod_codec_common.h"
#include "py/obj.h"

// ---------------------------------------------------------------------------
// Effect base object.
//
// audio.ALC / audio.RateConverter / audio.BitConverter / audio.ChannelConverter
// embed an audio_effect_t as their first member. `process_block` runs one
// block of PCM through the effect, appending the result to `out` (an aligned,
// growable buffer owned by the caller). This lets a pipeline chain several
// effects (effect A -> B -> C) without any Python-level copy.
// ---------------------------------------------------------------------------
typedef struct {
  mp_obj_base_t base;
  bool (*process_block)(void* self, const uint8_t* in, size_t in_len, audio_bytes_t* out);
  int sample_rate;
  int channels;
  int bits;
} audio_effect_t;

// Cast a Python object to its embedded audio_effect_t (or NULL).
audio_effect_t* audio_effect_cast(mp_obj_t obj);

// Run one block through the effect. Returns false on failure.
bool audio_effect_process(void* self, const uint8_t* in, size_t in_len, audio_bytes_t* out);

// The four concrete effect types, so audio_effect_cast() can recognise them.
extern const mp_obj_type_t audio_alc_type;
extern const mp_obj_type_t audio_rate_cvt_type;
extern const mp_obj_type_t audio_bit_cvt_type;
extern const mp_obj_type_t audio_ch_cvt_type;
