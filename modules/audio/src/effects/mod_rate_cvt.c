/*
 * audio.RateConverter: sample-rate conversion via espressif/esp_audio_effects.
 */

#include "mod_effects_common.h"
#include "py/misc.h"
#include "py/mpprint.h"

#ifndef NO_QSTR
#include "esp_ae_rate_cvt.h"
#include "esp_ae_types.h"
#endif

typedef struct {
  audio_effect_t effect;  // must be first
  esp_ae_rate_cvt_handle_t handle;
  int channels;
  int bits;
} audio_rate_obj_t;

static void rate_raise_ae_err(esp_ae_err_t err, const char* what) {
  mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("%s: %d"), what, (int)err);
}

static bool rate_process_block(void* self_in, const uint8_t* in, size_t in_len, audio_bytes_t* out) {
  audio_rate_obj_t* self = self_in;
  if (self->handle == NULL) {
    return false;
  }
  size_t bps = (size_t)(self->bits >> 3);
  uint32_t in_sample_num = (uint32_t)(in_len / (self->channels * bps));
  uint32_t out_sample_num = 0;
  if (esp_ae_rate_cvt_get_max_out_sample_num(self->handle, in_sample_num, &out_sample_num) != ESP_AE_ERR_OK) {
    return false;
  }
  size_t out_bytes = (size_t)out_sample_num * self->channels * bps;
  if (!audio_bytes_reserve(out, out_bytes)) {
    return false;
  }
  esp_ae_err_t ret = esp_ae_rate_cvt_process(self->handle, (esp_ae_sample_t)in, in_sample_num, (esp_ae_sample_t)out->data, &out_sample_num);
  if (ret != ESP_AE_ERR_OK) {
    return false;
  }
  out->len = (size_t)out_sample_num * self->channels * bps;
  return true;
}

static mp_obj_t rate_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum { ARG_src_rate, ARG_dest_rate, ARG_channels, ARG_bits_per_sample };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_src_rate, MP_ARG_INT, {.u_int = 44100}},
      {MP_QSTR_dest_rate, MP_ARG_INT, {.u_int = 16000}},
      {MP_QSTR_channels, MP_ARG_INT, {.u_int = 1}},
      {MP_QSTR_bits_per_sample, MP_ARG_INT, {.u_int = 16}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_rate_obj_t* self = mp_obj_malloc_with_finaliser(audio_rate_obj_t, type);
  self->channels = args[ARG_channels].u_int;
  self->bits = args[ARG_bits_per_sample].u_int;

  esp_ae_rate_cvt_cfg_t cfg = {
      .src_rate = args[ARG_src_rate].u_int,
      .dest_rate = args[ARG_dest_rate].u_int,
      .channel = self->channels,
      .bits_per_sample = self->bits,
      .complexity = 3,
      .perf_type = ESP_AE_RATE_CVT_PERF_TYPE_MEMORY,
  };
  self->handle = NULL;
  esp_ae_err_t ret = esp_ae_rate_cvt_open(&cfg, &self->handle);
  if (ret != ESP_AE_ERR_OK || self->handle == NULL) {
    rate_raise_ae_err(ret, "failed to open rate converter");
  }

  self->effect.process_block = rate_process_block;
  self->effect.sample_rate = args[ARG_dest_rate].u_int;
  self->effect.channels = self->channels;
  self->effect.bits = self->bits;
  return MP_OBJ_FROM_PTR(self);
}

static mp_obj_t rate_deinit(mp_obj_t self_in) {
  audio_rate_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (self->handle != NULL) {
    esp_ae_rate_cvt_close(self->handle);
    self->handle = NULL;
  }
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(rate_deinit_obj, rate_deinit);

static mp_obj_t rate_process(size_t n_args, const mp_obj_t* pos_args, mp_map_t* kw_args) {
  enum { ARG_out };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_out, MP_ARG_OBJ, {.u_obj = mp_const_none}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all(n_args - 2, pos_args + 2, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_rate_obj_t* self = MP_OBJ_TO_PTR(pos_args[0]);
  if (self->handle == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("RateConverter is not initialised"));
  }
  mp_buffer_info_t bufinfo;
  mp_get_buffer_raise(pos_args[1], &bufinfo, MP_BUFFER_READ);
  if (bufinfo.len < 1) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("input is empty"));
  }

  audio_bytes_t out;
  audio_bytes_init(&out);
  if (!rate_process_block(self, (const uint8_t*)bufinfo.buf, bufinfo.len, &out)) {
    audio_bytes_free(&out);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("rate converter process failed"));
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
static MP_DEFINE_CONST_FUN_OBJ_KW(rate_process_obj, 2, rate_process);

static void rate_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  audio_rate_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("RateConverter attributes are read-only"));
  }
  if (attr == MP_QSTR_channels) {
    dest[0] = mp_obj_new_int(self->channels);
  } else if (attr == MP_QSTR_bits_per_sample) {
    dest[0] = mp_obj_new_int(self->bits);
  } else {
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void rate_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  audio_rate_obj_t* self = MP_OBJ_TO_PTR(self_in);
  mp_printf(print, "RateConverter(channels=%d, bits=%d)", self->channels, self->bits);
}

static const mp_rom_map_elem_t rate_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&rate_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&rate_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_process), MP_ROM_PTR(&rate_process_obj)},
};
static MP_DEFINE_CONST_DICT(rate_locals_dict, rate_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(audio_rate_cvt_type,
                         MP_QSTR_RateConverter,
                         MP_TYPE_FLAG_NONE,
                         make_new,
                         rate_make_new,
                         attr,
                         rate_attr,
                         print,
                         rate_print,
                         locals_dict,
                         &rate_locals_dict);
