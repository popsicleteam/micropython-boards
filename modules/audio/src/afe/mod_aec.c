/*
 * audio.AEC: acoustic echo cancellation (esp-sr AEC).
 */

#include "mod_audio.h"
#include "py/mpprint.h"

typedef struct _audio_aec_obj_t {
  mp_obj_base_t base;
  aec_handle_t* handle;
  int frame_size;  // int16 samples per channel
  int channels;
  int16_t* mic;
  int16_t* ref;
  int16_t* out;
} audio_aec_obj_t;

static void aec_release(audio_aec_obj_t* self) {
  if (self->handle != NULL) {
    aec_destroy(self->handle);
    self->handle = NULL;
  }
  audio_free_i16(self->mic);
  audio_free_i16(self->ref);
  audio_free_i16(self->out);
  self->mic = NULL;
  self->ref = NULL;
  self->out = NULL;
}

static void aec_ensure_live(audio_aec_obj_t* self) {
  if (self->handle == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("AEC is not initialised"));
  }
}

static mp_obj_t aec_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum { ARG_mic_channels, ARG_filter_length, ARG_mode, ARG_sample_rate };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_mic_channels, MP_ARG_INT, {.u_int = 1}},
      {MP_QSTR_filter_length, MP_ARG_INT, {.u_int = 4}},
      {MP_QSTR_mode, MP_ARG_INT, {.u_int = AEC_MODE_SR_LOW_COST}},
      {MP_QSTR_sample_rate, MP_ARG_INT, {.u_int = 16000}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_aec_obj_t* self = mp_obj_malloc_with_finaliser(audio_aec_obj_t, type);
  self->handle = NULL;
  self->frame_size = 0;
  self->channels = args[ARG_mic_channels].u_int;
  self->mic = NULL;
  self->ref = NULL;
  self->out = NULL;

  if (self->channels < 1) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("mic_channels must be >= 1"));
  }

  self->handle = aec_create(args[ARG_sample_rate].u_int, args[ARG_filter_length].u_int, self->channels, (aec_mode_t)args[ARG_mode].u_int);
  if (self->handle == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("failed to create AEC instance"));
  }

  self->frame_size = aec_get_chunksize(self->handle);
  if (self->frame_size <= 0) {
    aec_release(self);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("AEC reported an invalid frame size"));
  }

  self->mic = audio_alloc_i16((size_t)self->frame_size * self->channels);
  self->ref = audio_alloc_i16((size_t)self->frame_size);
  self->out = audio_alloc_i16((size_t)self->frame_size * self->channels);

  return MP_OBJ_FROM_PTR(self);
}

static mp_obj_t aec_deinit(mp_obj_t self_in) {
  audio_aec_obj_t* self = MP_OBJ_TO_PTR(self_in);
  aec_release(self);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(aec_deinit_obj, aec_deinit);

// process(mic, ref)            -> bytes, one frame of cancelled audio
// process(mic, ref, out=buf)   -> None, result written into buf (zero copy when
//                                 buf is 16-byte aligned, e.g. audio.Buffer)
static mp_obj_t aec_process_py(size_t n_args, const mp_obj_t* pos_args, mp_map_t* kw_args) {
  enum { ARG_out };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_out, MP_ARG_OBJ, {.u_obj = mp_const_none}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all(n_args - 3, pos_args + 3, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_aec_obj_t* self = MP_OBJ_TO_PTR(pos_args[0]);
  aec_ensure_live(self);

  size_t mic_samples = (size_t)self->frame_size * self->channels;
  size_t out_bytes = mic_samples * sizeof(int16_t);

  const int16_t* mic = audio_get_i16(pos_args[1], mic_samples, self->mic);
  int16_t* ref = (int16_t*)audio_get_i16(pos_args[2], (size_t)self->frame_size, self->ref);
  int16_t* mic_buf = (int16_t*)mic;

  if (args[ARG_out].u_obj == mp_const_none) {
    aec_process(self->handle, mic_buf, ref, self->out);
    return mp_obj_new_bytes((const byte*)self->out, out_bytes);
  }

  mp_buffer_info_t bufinfo;
  mp_get_buffer_raise(args[ARG_out].u_obj, &bufinfo, MP_BUFFER_WRITE);
  if (bufinfo.len < out_bytes) {
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("out buffer too small: need %u bytes, got %u"), (unsigned)out_bytes, (unsigned)bufinfo.len);
  }

  if ((((uintptr_t)bufinfo.buf) & 15u) == 0) {
    aec_process(self->handle, mic_buf, ref, (int16_t*)bufinfo.buf);
  } else {
    // The SDK requires aligned output buffers, so cancel into the internal
    // aligned buffer and copy the result into the caller's buffer.
    aec_process(self->handle, mic_buf, ref, self->out);
    memcpy(bufinfo.buf, self->out, out_bytes);
  }
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(aec_process_obj, 3, aec_process_py);

static void aec_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  audio_aec_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("AEC attributes are read-only"));
  }
  if (attr == MP_QSTR_frame_size) {
    dest[0] = mp_obj_new_int(self->frame_size);
  } else if (attr == MP_QSTR_channels) {
    dest[0] = mp_obj_new_int(self->channels);
  } else {
    // Not a read-only property: continue the lookup in locals_dict.
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void aec_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  audio_aec_obj_t* self = MP_OBJ_TO_PTR(self_in);
  mp_printf(print, "AEC(frame_size=%d, channels=%d)", self->frame_size, self->channels);
}

static const mp_rom_map_elem_t aec_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&aec_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&aec_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_destroy), MP_ROM_PTR(&aec_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_process), MP_ROM_PTR(&aec_process_obj)},
};
static MP_DEFINE_CONST_DICT(aec_locals_dict, aec_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(
    audio_aec_type, MP_QSTR_AEC, MP_TYPE_FLAG_NONE, make_new, aec_make_new, attr, aec_attr, print, aec_print, locals_dict, &aec_locals_dict);
