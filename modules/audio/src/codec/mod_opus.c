/*
 * audio.OPUS: OPUS decoding and encoding via espressif/esp_audio_codec.
 *
 * A single OPUS object owns both a decoder and an encoder state.
 *   - decode() turns OPUS packets into 16-bit PCM;
 *   - encode() turns 16-bit PCM into OPUS packets.
 * Both operate on the raw Python buffer (zero-copy input); output is built in a
 * 16-byte aligned audio_bytes_t.
 */

#include "mod_codec_common.h"
#include "py/misc.h"
#include "py/mpprint.h"

typedef struct {
  audio_codec_t codec;  // must be first
  int sample_rate;
  int channels;
  int bitrate;
} audio_opus_obj_t;

static mp_obj_t opus_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum { ARG_sample_rate, ARG_channels, ARG_bitrate, ARG_complexity };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_sample_rate, MP_ARG_INT, {.u_int = 16000}},
      {MP_QSTR_channels, MP_ARG_INT, {.u_int = 1}},
      {MP_QSTR_bitrate, MP_ARG_INT, {.u_int = 60000}},
      {MP_QSTR_complexity, MP_ARG_INT, {.u_int = 0}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_opus_obj_t* self = mp_obj_malloc_with_finaliser(audio_opus_obj_t, type);
  self->codec.state = NULL;
  self->codec.enc_state = NULL;
  self->sample_rate = args[ARG_sample_rate].u_int;
  self->channels = args[ARG_channels].u_int;
  self->bitrate = args[ARG_bitrate].u_int;

  audio_codec_init(&self->codec, AUDIO_CODEC_OPUS, self->sample_rate, self->channels, self->bitrate, args[ARG_complexity].u_int, true);
  return MP_OBJ_FROM_PTR(self);
}

static mp_obj_t opus_deinit(mp_obj_t self_in) {
  audio_opus_obj_t* self = MP_OBJ_TO_PTR(self_in);
  audio_codec_deinit(&self->codec);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(opus_deinit_obj, opus_deinit);

// decode(buf) / decode(buf, out=obj)
static mp_obj_t opus_decode(size_t n_args, const mp_obj_t* pos_args, mp_map_t* kw_args) {
  enum { ARG_out };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_out, MP_ARG_OBJ, {.u_obj = mp_const_none}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all(n_args - 2, pos_args + 2, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_opus_obj_t* self = MP_OBJ_TO_PTR(pos_args[0]);
  return audio_codec_decode_once(&self->codec, pos_args[1], args[ARG_out].u_obj);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(opus_decode_obj, 2, opus_decode);

// encode(buf) / encode(buf, out=obj)
static mp_obj_t opus_encode(size_t n_args, const mp_obj_t* pos_args, mp_map_t* kw_args) {
  enum { ARG_out };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_out, MP_ARG_OBJ, {.u_obj = mp_const_none}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all(n_args - 2, pos_args + 2, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_opus_obj_t* self = MP_OBJ_TO_PTR(pos_args[0]);
  return audio_codec_encode_once(self->codec.enc_state, pos_args[1], args[ARG_out].u_obj);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(opus_encode_obj, 2, opus_encode);

static void opus_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  audio_opus_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("OPUS attributes are read-only"));
  }
  int sample_rate, channels, bits, frame_size;
  audio_decoder_state_info(self->codec.state, &sample_rate, &channels, &bits, &frame_size);
  if (attr == MP_QSTR_sample_rate) {
    dest[0] = mp_obj_new_int(sample_rate);
  } else if (attr == MP_QSTR_channels) {
    dest[0] = mp_obj_new_int(channels);
  } else if (attr == MP_QSTR_bits_per_sample) {
    dest[0] = mp_obj_new_int(bits);
  } else if (attr == MP_QSTR_bitrate) {
    dest[0] = mp_obj_new_int(self->bitrate);
  } else if (attr == MP_QSTR_frame_size) {
    int in_size = 0, out_size = 0;
    audio_encoder_state_frame_info(self->codec.enc_state, &in_size, &out_size);
    int ch = channels > 0 ? channels : self->channels;
    dest[0] = mp_obj_new_int(ch > 0 ? in_size / (ch * 2) : frame_size);
  } else {
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void opus_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  audio_opus_obj_t* self = MP_OBJ_TO_PTR(self_in);
  int sample_rate, channels, bits, frame_size;
  audio_decoder_state_info(self->codec.state, &sample_rate, &channels, &bits, &frame_size);
  mp_printf(print, "OPUS(sample_rate=%d, channels=%d, bitrate=%d)", sample_rate, channels, self->bitrate);
}

static const mp_rom_map_elem_t opus_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&opus_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&opus_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_decode), MP_ROM_PTR(&opus_decode_obj)},
    {MP_ROM_QSTR(MP_QSTR_encode), MP_ROM_PTR(&opus_encode_obj)},
};
static MP_DEFINE_CONST_DICT(opus_locals_dict, opus_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(
    audio_opus_type, MP_QSTR_OPUS, MP_TYPE_FLAG_NONE, make_new, opus_make_new, attr, opus_attr, print, opus_print, locals_dict, &opus_locals_dict);
