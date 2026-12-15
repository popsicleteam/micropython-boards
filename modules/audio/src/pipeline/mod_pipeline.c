/*
 * audio.Pipeline: attach a chain of PCM-domain effects to a codec and pump
 * audio between a source and a sink without Python-level copies.
 *
 *   codec    : an audio.MP3 or audio.OPUS object.
 *   direction: "decode" (default) or "encode".
 *   source   : a device exposing readinto(buf) or a callable returning bytes/None.
 *   sink     : a device exposing write(buf) or a callable taking a bytes-like.
 *
 * pump() pulls one chunk from the source, runs it through the decoder (or the
 * effects then the encoder) and pushes the result to the sink, then returns.
 * It never busy-waits: call it in a loop from Python (or via a timer) and it
 * performs one unit of work per call. Compressed-input / PCM-input buffering
 * and frame alignment are handled inside the codec state, so the caller does
 * not need to know the codec frame sizes.
 */

#include "mod_pipeline.h"

#include <string.h>

#include "py/misc.h"
#include "py/mpprint.h"
#include "py/runtime.h"

typedef struct {
  mp_obj_base_t base;
  mp_obj_t codec;
  bool encode;
  mp_obj_t effects[AUDIO_PIPELINE_MAX_EFFECTS];
  int n_effects;

  mp_obj_t source;
  mp_obj_t sink;
  bool source_is_dev;
  bool sink_is_dev;

  mp_obj_t read_ba;  // bytearray backing dev.readinto()
  size_t read_size;  // bytes

  audio_bytes_t pcm;  // decoder output / encode input staging
  audio_bytes_t a;    // effect ping
  audio_bytes_t b;    // effect pong
  audio_bytes_t out;  // encoder output
} audio_pipeline_obj_t;

static bool obj_has_method(mp_obj_t obj, qstr name) {
  mp_obj_t dest[2];
  mp_load_method_maybe(obj, name, dest);
  return dest[0] != MP_OBJ_NULL;
}

static mp_obj_t pipeline_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum { ARG_codec, ARG_direction, ARG_read_size };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_codec, MP_ARG_OBJ | MP_ARG_REQUIRED, {.u_obj = mp_const_none}},
      {MP_QSTR_direction, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_read_size, MP_ARG_INT, {.u_int = 4096}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_codec_t* codec = audio_codec_cast(args[ARG_codec].u_obj);
  if (codec == NULL) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("codec must be an audio.MP3 or audio.OPUS"));
  }

  const char* dir = "decode";
  if (args[ARG_direction].u_obj != mp_const_none) {
    dir = mp_obj_str_get_str(args[ARG_direction].u_obj);
  }
  bool encode;
  if (strcmp(dir, "decode") == 0) {
    encode = false;
  } else if (strcmp(dir, "encode") == 0) {
    encode = true;
    if (codec->encode_block == NULL) {
      mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("this codec cannot encode"));
    }
  } else {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("direction must be 'decode' or 'encode'"));
  }

  audio_pipeline_obj_t* self = mp_obj_malloc_with_finaliser(audio_pipeline_obj_t, type);
  self->codec = args[ARG_codec].u_obj;
  self->encode = encode;
  self->n_effects = 0;
  self->source = mp_const_none;
  self->sink = mp_const_none;
  self->source_is_dev = false;
  self->sink_is_dev = false;
  self->read_ba = mp_const_none;
  self->read_size = (size_t)(args[ARG_read_size].u_int > 0 ? args[ARG_read_size].u_int : 4096);
  audio_bytes_init(&self->pcm);
  audio_bytes_init(&self->a);
  audio_bytes_init(&self->b);
  audio_bytes_init(&self->out);
  return MP_OBJ_FROM_PTR(self);
}

static void pipeline_free_buffers(audio_pipeline_obj_t* self) {
  audio_bytes_free(&self->pcm);
  audio_bytes_free(&self->a);
  audio_bytes_free(&self->b);
  audio_bytes_free(&self->out);
}

static mp_obj_t pipeline_deinit(mp_obj_t self_in) {
  audio_pipeline_obj_t* self = MP_OBJ_TO_PTR(self_in);
  pipeline_free_buffers(self);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(pipeline_deinit_obj, pipeline_deinit);

static mp_obj_t pipeline_add_effect(mp_obj_t self_in, mp_obj_t effect_obj) {
  audio_pipeline_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (audio_effect_cast(effect_obj) == NULL) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("not an audio effect"));
  }
  if (self->n_effects >= AUDIO_PIPELINE_MAX_EFFECTS) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("too many effects"));
  }
  self->effects[self->n_effects++] = effect_obj;
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(pipeline_add_effect_obj, pipeline_add_effect);

static mp_obj_t pipeline_set_source(mp_obj_t self_in, mp_obj_t src) {
  audio_pipeline_obj_t* self = MP_OBJ_TO_PTR(self_in);
  self->source = src;
  self->source_is_dev = obj_has_method(src, MP_QSTR_readinto);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(pipeline_set_source_obj, pipeline_set_source);

static mp_obj_t pipeline_set_sink(mp_obj_t self_in, mp_obj_t sink) {
  audio_pipeline_obj_t* self = MP_OBJ_TO_PTR(self_in);
  self->sink = sink;
  self->sink_is_dev = obj_has_method(sink, MP_QSTR_write);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(pipeline_set_sink_obj, pipeline_set_sink);

static mp_obj_t pipeline_reset(mp_obj_t self_in) {
  audio_pipeline_obj_t* self = MP_OBJ_TO_PTR(self_in);
  audio_bytes_reset(&self->pcm);
  audio_bytes_reset(&self->a);
  audio_bytes_reset(&self->b);
  audio_bytes_reset(&self->out);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(pipeline_reset_obj, pipeline_reset);

// Pull one chunk from the source. Returns false only on a hard error. `*len`
// is 0 when the source has no data this round. The returned pointer is valid
// until the next read/pump.
static bool pipeline_read_source(audio_pipeline_obj_t* self, const uint8_t** ptr, size_t* len) {
  *ptr = NULL;
  *len = 0;
  if (self->source == mp_const_none) {
    return true;
  }
  if (self->source_is_dev) {
    if (self->read_ba == mp_const_none) {
      self->read_ba = mp_obj_new_bytearray(self->read_size, NULL);
    }
    mp_obj_t dest[3];
    mp_load_method(self->source, MP_QSTR_readinto, dest);
    dest[2] = self->read_ba;
    mp_obj_t r = mp_call_method_n_kw(1, 0, dest);
    int n = mp_obj_get_int(r);
    if (n <= 0) {
      return true;
    }
    mp_buffer_info_t bi;
    mp_get_buffer_raise(self->read_ba, &bi, MP_BUFFER_READ);
    if ((size_t)n > bi.len) {
      n = (int)bi.len;
    }
    *ptr = (const uint8_t*)bi.buf;
    *len = (size_t)n;
    return true;
  }
  // Callable source.
  mp_obj_t r = mp_call_function_0(self->source);
  if (r == mp_const_none) {
    return true;
  }
  mp_buffer_info_t bi;
  mp_get_buffer_raise(r, &bi, MP_BUFFER_READ);
  *ptr = (const uint8_t*)bi.buf;
  *len = bi.len;
  return true;
}

static void pipeline_write_sink(audio_pipeline_obj_t* self, const uint8_t* data, size_t len) {
  if (len == 0 || self->sink == mp_const_none) {
    return;
  }
  // A read-only memoryview over the internal (aligned) buffer lets a device
  // sink write straight from it, with no copy.
  mp_obj_t mv = mp_obj_new_memoryview('B', len, (void*)data);
  if (self->sink_is_dev) {
    mp_obj_t dest[3];
    mp_load_method(self->sink, MP_QSTR_write, dest);
    dest[2] = mv;
    mp_call_method_n_kw(1, 0, dest);
  } else {
    mp_call_function_1(self->sink, mv);
  }
}

// Run the registered effects over `in`/`in_len`, leaving the result in a
// ping-pong buffer and returning its address and length.
static const uint8_t* pipeline_run_effects(audio_pipeline_obj_t* self, const uint8_t* in, size_t in_len, size_t* result_len) {
  const uint8_t* cur = in;
  size_t cur_len = in_len;
  int toggle = 0;
  for (int i = 0; i < self->n_effects; ++i) {
    audio_bytes_t* dst = (toggle == 0) ? &self->a : &self->b;
    audio_bytes_reset(dst);
    mp_obj_t eff_obj = self->effects[i];
    if (!audio_effect_process(MP_OBJ_TO_PTR(eff_obj), cur, cur_len, dst)) {
      mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("effect processing failed"));
    }
    cur = dst->data;
    cur_len = dst->len;
    toggle ^= 1;
  }
  *result_len = cur_len;
  return cur;
}

static mp_obj_t pipeline_pump(mp_obj_t self_in) {
  audio_pipeline_obj_t* self = MP_OBJ_TO_PTR(self_in);
  audio_codec_t* c = audio_codec_cast(self->codec);
  if (c == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("pipeline codec is gone"));
  }

  const uint8_t* in = NULL;
  size_t in_len = 0;
  if (!pipeline_read_source(self, &in, &in_len)) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("source read failed"));
  }
  if (in_len == 0) {
    return mp_const_none;
  }

  if (!self->encode) {
    // decode: compressed -> PCM -> effects -> sink
    audio_bytes_reset(&self->pcm);
    if (!c->decode_block(c->state, in, in_len, &self->pcm)) {
      mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("decode failed"));
    }
    if (self->pcm.len == 0) {
      return mp_const_none;
    }
    size_t out_len = self->pcm.len;
    const uint8_t* out_ptr = self->pcm.data;
    if (self->n_effects > 0) {
      out_ptr = pipeline_run_effects(self, self->pcm.data, self->pcm.len, &out_len);
    }
    pipeline_write_sink(self, out_ptr, out_len);
  } else {
    // encode: PCM -> effects -> OPUS -> sink
    size_t pcm_len = in_len;
    const uint8_t* pcm_ptr = in;
    if (self->n_effects > 0) {
      pcm_ptr = pipeline_run_effects(self, in, in_len, &pcm_len);
    }
    audio_bytes_reset(&self->out);
    if (!c->encode_block(c->enc_state, pcm_ptr, pcm_len, &self->out)) {
      mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("encode failed"));
    }
    if (self->out.len > 0) {
      pipeline_write_sink(self, self->out.data, self->out.len);
    }
  }
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(pipeline_pump_obj, pipeline_pump);

static void pipeline_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  audio_pipeline_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("Pipeline attributes are read-only"));
  }
  if (attr == MP_QSTR_direction) {
    const char* s = self->encode ? "encode" : "decode";
    dest[0] = mp_obj_new_str(s, strlen(s));
  } else if (attr == MP_QSTR_num_effects) {
    dest[0] = mp_obj_new_int(self->n_effects);
  } else {
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void pipeline_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  audio_pipeline_obj_t* self = MP_OBJ_TO_PTR(self_in);
  mp_printf(print, "Pipeline(%s, effects=%d)", self->encode ? "encode" : "decode", self->n_effects);
}

static const mp_rom_map_elem_t pipeline_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&pipeline_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&pipeline_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_add_effect), MP_ROM_PTR(&pipeline_add_effect_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_source), MP_ROM_PTR(&pipeline_set_source_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_sink), MP_ROM_PTR(&pipeline_set_sink_obj)},
    {MP_ROM_QSTR(MP_QSTR_reset), MP_ROM_PTR(&pipeline_reset_obj)},
    {MP_ROM_QSTR(MP_QSTR_pump), MP_ROM_PTR(&pipeline_pump_obj)},
};
static MP_DEFINE_CONST_DICT(pipeline_locals_dict, pipeline_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(audio_pipeline_type,
                         MP_QSTR_Pipeline,
                         MP_TYPE_FLAG_NONE,
                         make_new,
                         pipeline_make_new,
                         attr,
                         pipeline_attr,
                         print,
                         pipeline_print,
                         locals_dict,
                         &pipeline_locals_dict);
