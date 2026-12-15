/*
 * audio.BitConverter: bit-depth conversion via espressif/esp_audio_effects.
 */

#include "mod_effects_common.h"
#include "py/misc.h"
#include "py/mpprint.h"

#ifndef NO_QSTR
#include "esp_ae_bit_cvt.h"
#include "esp_ae_types.h"
#endif

typedef struct {
  audio_effect_t effect;  // must be first
  esp_ae_bit_cvt_handle_t handle;
  int channels;
  int src_bits;
  int dest_bits;
} audio_bit_obj_t;

static void bit_raise_ae_err(esp_ae_err_t err, const char* what) {
  mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("%s: %d"), what, (int)err);
}

static bool bit_process_block(void* self_in, const uint8_t* in, size_t in_len, audio_bytes_t* out) {
  audio_bit_obj_t* self = self_in;
  if (self->handle == NULL) {
    return false;
  }
  size_t src_bytes = (size_t)(self->src_bits >> 3);
  size_t dest_bytes = (size_t)(self->dest_bits >> 3);
  uint32_t sample_num = (uint32_t)(in_len / (self->channels * src_bytes));
  size_t out_bytes = (size_t)sample_num * self->channels * dest_bytes;
  if (!audio_bytes_reserve(out, out_bytes)) {
    return false;
  }
  esp_ae_err_t ret = esp_ae_bit_cvt_process(self->handle, sample_num, (esp_ae_sample_t)in, (esp_ae_sample_t)out->data);
  if (ret != ESP_AE_ERR_OK) {
    return false;
  }
  out->len = out_bytes;
  return true;
}

static mp_obj_t bit_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum { ARG_src_bits, ARG_dest_bits, ARG_channels, ARG_sample_rate };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_src_bits, MP_ARG_INT, {.u_int = 16}},
      {MP_QSTR_dest_bits, MP_ARG_INT, {.u_int = 16}},
      {MP_QSTR_channels, MP_ARG_INT, {.u_int = 1}},
      {MP_QSTR_sample_rate, MP_ARG_INT, {.u_int = 16000}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_bit_obj_t* self = mp_obj_malloc_with_finaliser(audio_bit_obj_t, type);
  self->channels = args[ARG_channels].u_int;
  self->src_bits = args[ARG_src_bits].u_int;
  self->dest_bits = args[ARG_dest_bits].u_int;

  esp_ae_bit_cvt_cfg_t cfg = {
      .sample_rate = args[ARG_sample_rate].u_int,
      .channel = self->channels,
      .src_bits = self->src_bits,
      .dest_bits = self->dest_bits,
  };
  self->handle = NULL;
  esp_ae_err_t ret = esp_ae_bit_cvt_open(&cfg, &self->handle);
  if (ret != ESP_AE_ERR_OK || self->handle == NULL) {
    bit_raise_ae_err(ret, "failed to open bit converter");
  }

  self->effect.process_block = bit_process_block;
  self->effect.sample_rate = args[ARG_sample_rate].u_int;
  self->effect.channels = self->channels;
  self->effect.bits = self->src_bits;
  return MP_OBJ_FROM_PTR(self);
}

static mp_obj_t bit_deinit(mp_obj_t self_in) {
  audio_bit_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (self->handle != NULL) {
    esp_ae_bit_cvt_close(self->handle);
    self->handle = NULL;
  }
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(bit_deinit_obj, bit_deinit);

static mp_obj_t bit_process(size_t n_args, const mp_obj_t* pos_args, mp_map_t* kw_args) {
  enum { ARG_out };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_out, MP_ARG_OBJ, {.u_obj = mp_const_none}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all(n_args - 2, pos_args + 2, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_bit_obj_t* self = MP_OBJ_TO_PTR(pos_args[0]);
  if (self->handle == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("BitConverter is not initialised"));
  }
  mp_buffer_info_t bufinfo;
  mp_get_buffer_raise(pos_args[1], &bufinfo, MP_BUFFER_READ);
  if (bufinfo.len < 1) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("input is empty"));
  }

  audio_bytes_t out;
  audio_bytes_init(&out);
  if (!bit_process_block(self, (const uint8_t*)bufinfo.buf, bufinfo.len, &out)) {
    audio_bytes_free(&out);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("bit converter process failed"));
  }

  if (args[ARG_out].u_obj != mp_const_none) {
    mp_buffer_info_t out_info;
    mp_get_buffer_raise(args[ARG_out].u_obj, &out_info, MP_BUFFER_WRITE);
    if (out_info.len < out.len) {
      size_t need = out.len;
      audio_bytes_free(&out);
      mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("out buffer too small: need %u bytes"), (unsigned)need);
    }
    memcpy(out_info.buf, out.data, out.len);
    audio_bytes_free(&out);
    return mp_const_none;
  }
  mp_obj_t result = mp_obj_new_bytes((const byte*)out.data, out.len);
  audio_bytes_free(&out);
  return result;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(bit_process_obj, 2, bit_process);

static void bit_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  audio_bit_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("BitConverter attributes are read-only"));
  }
  if (attr == MP_QSTR_channels) {
    dest[0] = mp_obj_new_int(self->channels);
  } else if (attr == MP_QSTR_src_bits) {
    dest[0] = mp_obj_new_int(self->src_bits);
  } else if (attr == MP_QSTR_dest_bits) {
    dest[0] = mp_obj_new_int(self->dest_bits);
  } else {
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void bit_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  audio_bit_obj_t* self = MP_OBJ_TO_PTR(self_in);
  mp_printf(print, "BitConverter(channels=%d, src_bits=%d, dest_bits=%d)", self->channels, self->src_bits, self->dest_bits);
}

static const mp_rom_map_elem_t bit_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&bit_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&bit_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_process), MP_ROM_PTR(&bit_process_obj)},
};
static MP_DEFINE_CONST_DICT(bit_locals_dict, bit_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(audio_bit_cvt_type,
                         MP_QSTR_BitConverter,
                         MP_TYPE_FLAG_NONE,
                         make_new,
                         bit_make_new,
                         attr,
                         bit_attr,
                         print,
                         bit_print,
                         locals_dict,
                         &bit_locals_dict);
