/*
 * audio.MP3: MP3 decoding via espressif/esp_audio_codec.
 *
 * The codec operates on the raw Python buffer (zero-copy input); decoded PCM is
 * accumulated in a 16-byte aligned audio_bytes_t, so when an `out=` buffer is
 * supplied the result is written with a single memcpy and otherwise returned as
 * a new bytes object.
 */

#include "mod_codec_common.h"
#include "py/misc.h"
#include "py/mpprint.h"

typedef struct {
  audio_codec_t codec;  // must be first
  int sample_rate;
  int channels;
} audio_mp3_obj_t;

static mp_obj_t mp3_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum { ARG_sample_rate, ARG_channels };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_sample_rate, MP_ARG_INT, {.u_int = 16000}},
      {MP_QSTR_channels, MP_ARG_INT, {.u_int = 1}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_mp3_obj_t* self = mp_obj_malloc_with_finaliser(audio_mp3_obj_t, type);
  self->codec.state = NULL;
  self->codec.enc_state = NULL;
  self->sample_rate = args[ARG_sample_rate].u_int;
  self->channels = args[ARG_channels].u_int;
  if (self->channels < 1) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("channels must be >= 1"));
  }

  audio_codec_init(&self->codec, AUDIO_CODEC_MP3, self->sample_rate, self->channels, 0, 0, false);
  return MP_OBJ_FROM_PTR(self);
}

static mp_obj_t mp3_deinit(mp_obj_t self_in) {
  audio_mp3_obj_t* self = MP_OBJ_TO_PTR(self_in);
  audio_codec_deinit(&self->codec);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(mp3_deinit_obj, mp3_deinit);

// decode(buf)          -> bytes
// decode(buf, out=obj) -> None, PCM written into out (needs enough space)
static mp_obj_t mp3_decode(size_t n_args, const mp_obj_t* pos_args, mp_map_t* kw_args) {
  enum { ARG_out };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_out, MP_ARG_OBJ, {.u_obj = mp_const_none}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all(n_args - 2, pos_args + 2, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_mp3_obj_t* self = MP_OBJ_TO_PTR(pos_args[0]);
  return audio_codec_decode_once(&self->codec, pos_args[1], args[ARG_out].u_obj);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(mp3_decode_obj, 2, mp3_decode);

static void mp3_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  audio_mp3_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("MP3 attributes are read-only"));
  }
  int sample_rate, channels, bits, frame_size;
  audio_decoder_state_info(self->codec.state, &sample_rate, &channels, &bits, &frame_size);
  if (attr == MP_QSTR_sample_rate) {
    dest[0] = mp_obj_new_int(sample_rate);
  } else if (attr == MP_QSTR_channels) {
    dest[0] = mp_obj_new_int(channels);
  } else if (attr == MP_QSTR_bits_per_sample) {
    dest[0] = mp_obj_new_int(bits);
  } else if (attr == MP_QSTR_frame_size) {
    dest[0] = mp_obj_new_int(frame_size);
  } else {
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void mp3_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  audio_mp3_obj_t* self = MP_OBJ_TO_PTR(self_in);
  int sample_rate, channels, bits, frame_size;
  audio_decoder_state_info(self->codec.state, &sample_rate, &channels, &bits, &frame_size);
  mp_printf(print, "MP3(sample_rate=%d, channels=%d)", sample_rate, channels);
}

static const mp_rom_map_elem_t mp3_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&mp3_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&mp3_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_decode), MP_ROM_PTR(&mp3_decode_obj)},
};
static MP_DEFINE_CONST_DICT(mp3_locals_dict, mp3_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(
    audio_mp3_type, MP_QSTR_MP3, MP_TYPE_FLAG_NONE, make_new, mp3_make_new, attr, mp3_attr, print, mp3_print, locals_dict, &mp3_locals_dict);
