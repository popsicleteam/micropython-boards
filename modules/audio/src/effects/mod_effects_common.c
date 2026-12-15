/*
 * Shared helpers for the audio effects (ALC / RateConverter / BitConverter /
 * ChannelConverter): the effect cast used to recognise an effect object and the
 * process dispatcher used by audio.Pipeline.
 */

#include "mod_effects_common.h"

#include "py/runtime.h"

audio_effect_t* audio_effect_cast(mp_obj_t obj) {
  const mp_obj_type_t* type = mp_obj_get_type(obj);
  if (type == &audio_alc_type || type == &audio_rate_cvt_type || type == &audio_bit_cvt_type || type == &audio_ch_cvt_type) {
    return (audio_effect_t*)MP_OBJ_TO_PTR(obj);
  }
  return NULL;
}

bool audio_effect_process(void* self, const uint8_t* in, size_t in_len, audio_bytes_t* out) {
  audio_effect_t* e = self;
  if (e->process_block == NULL) {
    return false;
  }
  return e->process_block(self, in, in_len, out);
}
