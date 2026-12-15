/*
 * speech.TTS: Chinese text to speech (esp-sr esp-tts).
 */

#include "mod_audio.h"
#include "py/misc.h"
#include "py/mpprint.h"

typedef struct _speech_tts_obj_t {
  mp_obj_base_t base;
  esp_tts_handle_t tts;
  esp_tts_voice_t* voice;
  const esp_partition_t* partition;
  esp_partition_mmap_handle_t mmap_handle;
  bool mmapped;
  void* file_buf;     // voice data read from a file (owned, freed on release)
  mp_obj_t data_obj;  // keeps a caller supplied voice buffer alive
  int sample_rate;
} speech_tts_obj_t;

static void tts_release(speech_tts_obj_t* self) {
  if (self->tts != NULL) {
    esp_tts_destroy(self->tts);
    self->tts = NULL;
  }
  if (self->voice != NULL) {
    esp_tts_voice_set_free(self->voice);
    self->voice = NULL;
  }
  if (self->mmapped) {
    esp_partition_munmap(self->mmap_handle);
    self->mmapped = false;
  }
  if (self->file_buf != NULL) {
    heap_caps_free(self->file_buf);
    self->file_buf = NULL;
  }
  self->data_obj = MP_OBJ_NULL;
}

static void tts_ensure_live(speech_tts_obj_t* self) {
  if (self->tts == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("TTS is not initialised"));
  }
}

static unsigned int tts_clamp_speed(int speed) {
  if (speed < 0) {
    return 0;
  }
  if (speed > 5) {
    return 5;
  }
  return (unsigned int)speed;
}

static mp_obj_t tts_render_inner(speech_tts_obj_t* self, unsigned int speed) {
  vstr_t vstr;
  vstr_init(&vstr, 4096);
  for (;;) {
    int len = 0;
    short* pcm = esp_tts_stream_play(self->tts, &len, speed);
    if (pcm == NULL || len <= 0) {
      break;
    }
    vstr_add_strn(&vstr, (const char*)pcm, (size_t)len * sizeof(int16_t));
  }
  mp_obj_t result = mp_obj_new_bytes((const byte*)vstr.buf, vstr.len);
  vstr_clear(&vstr);
  return result;
}

static mp_obj_t tts_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum { ARG_partition, ARG_data, ARG_path };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_partition, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_data, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_path, MP_ARG_OBJ, {.u_obj = mp_const_none}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  speech_tts_obj_t* self = mp_obj_malloc_with_finaliser(speech_tts_obj_t, type);
  self->tts = NULL;
  self->voice = NULL;
  self->partition = NULL;
  self->mmap_handle = 0;
  self->mmapped = false;
  self->file_buf = NULL;
  self->data_obj = MP_OBJ_NULL;
  self->sample_rate = 0;

  const void* voice_data = NULL;

  if (args[ARG_data].u_obj != mp_const_none) {
    mp_buffer_info_t bufinfo;
    mp_get_buffer_raise(args[ARG_data].u_obj, &bufinfo, MP_BUFFER_READ);
    voice_data = bufinfo.buf;
    self->data_obj = args[ARG_data].u_obj;
  } else if (args[ARG_path].u_obj != mp_const_none) {
    // Read the voice data from the filesystem, e.g. /rom/esp_tts_voice_data_xiaole.dat.
    self->file_buf = audio_read_file_aligned(args[ARG_path].u_obj, NULL);
    voice_data = self->file_buf;
  } else {
    const char* label = AUDIO_DEFAULT_VOICE_PARTITION;
    if (args[ARG_partition].u_obj != mp_const_none) {
      label = mp_obj_str_get_str(args[ARG_partition].u_obj);
    }
    self->partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);
    if (self->partition == NULL) {
      mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("voice data partition '%s' not found"), label);
    }
    esp_err_t err = esp_partition_mmap(self->partition, 0, self->partition->size, ESP_PARTITION_MMAP_DATA, &voice_data, &self->mmap_handle);
    if (err != ESP_OK) {
      audio_raise_esp_err(err, "esp_partition_mmap");
    }
    self->mmapped = true;
  }

  self->voice = esp_tts_voice_set_init(&esp_tts_voice_template, (void*)voice_data);
  if (self->voice == NULL) {
    tts_release(self);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("failed to initialise the TTS voice set"));
  }
  self->sample_rate = self->voice->sample_rate;

  self->tts = esp_tts_create(self->voice);
  if (self->tts == NULL) {
    tts_release(self);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("failed to create the TTS instance"));
  }

  return MP_OBJ_FROM_PTR(self);
}

static mp_obj_t tts_deinit(mp_obj_t self_in) {
  speech_tts_obj_t* self = MP_OBJ_TO_PTR(self_in);
  tts_release(self);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(tts_deinit_obj, tts_deinit);

static mp_obj_t tts_say(size_t n_args, const mp_obj_t* pos_args, mp_map_t* kw_args) {
  enum { ARG_speed };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_speed, MP_ARG_INT, {.u_int = 3}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all(n_args - 2, pos_args + 2, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  speech_tts_obj_t* self = MP_OBJ_TO_PTR(pos_args[0]);
  tts_ensure_live(self);
  const char* text = mp_obj_str_get_str(pos_args[1]);
  unsigned int speed = tts_clamp_speed(args[ARG_speed].u_int);

  if (!esp_tts_parse_chinese(self->tts, text)) {
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("unable to parse text for TTS"));
  }
  mp_obj_t result = tts_render_inner(self, speed);
  esp_tts_stream_reset(self->tts);
  return result;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(tts_say_obj, 2, tts_say);

// Return the next PCM chunk of the text passed to parse()/parse_pinyin(), or
// None once the text has been fully synthesised. Each call only wraps the chunk
// esp_tts_stream_play() produced, so a long sentence is never accumulated in a
// single big buffer: call it in a loop and play/free every chunk.
static mp_obj_t tts_render_next(size_t n_args, const mp_obj_t* pos_args, mp_map_t* kw_args) {
  enum { ARG_speed };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_speed, MP_ARG_INT, {.u_int = 3}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all(n_args - 1, pos_args + 1, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  speech_tts_obj_t* self = MP_OBJ_TO_PTR(pos_args[0]);
  tts_ensure_live(self);
  int len = 0;
  short* pcm = esp_tts_stream_play(self->tts, &len, tts_clamp_speed(args[ARG_speed].u_int));
  if (pcm == NULL || len <= 0) {
    return mp_const_none;
  }
  return mp_obj_new_bytes((const byte*)pcm, (size_t)len * sizeof(int16_t));
}
static MP_DEFINE_CONST_FUN_OBJ_KW(tts_render_next_obj, 1, tts_render_next);

static mp_obj_t tts_parse(mp_obj_t self_in, mp_obj_t text_in) {
  speech_tts_obj_t* self = MP_OBJ_TO_PTR(self_in);
  tts_ensure_live(self);
  return mp_obj_new_bool(esp_tts_parse_chinese(self->tts, mp_obj_str_get_str(text_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(tts_parse_obj, tts_parse);

static mp_obj_t tts_parse_pinyin(mp_obj_t self_in, mp_obj_t pinyin_in) {
  speech_tts_obj_t* self = MP_OBJ_TO_PTR(self_in);
  tts_ensure_live(self);
  return mp_obj_new_bool(esp_tts_parse_pinyin(self->tts, mp_obj_str_get_str(pinyin_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(tts_parse_pinyin_obj, tts_parse_pinyin);

static mp_obj_t tts_parse_money(size_t n_args, const mp_obj_t* args) {
  speech_tts_obj_t* self = MP_OBJ_TO_PTR(args[0]);
  tts_ensure_live(self);
  int yuan = mp_obj_get_int(args[1]);
  int jiao = (n_args > 2) ? mp_obj_get_int(args[2]) : 0;
  int fen = (n_args > 3) ? mp_obj_get_int(args[3]) : 0;
  pay_mode_t mode = (n_args > 4) ? (pay_mode_t)mp_obj_get_int(args[4]) : NONE_MODE;
  return mp_obj_new_bool(esp_tts_parse_money(self->tts, yuan, jiao, fen, mode));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(tts_parse_money_obj, 2, 5, tts_parse_money);

static mp_obj_t tts_reset(mp_obj_t self_in) {
  speech_tts_obj_t* self = MP_OBJ_TO_PTR(self_in);
  tts_ensure_live(self);
  esp_tts_stream_reset(self->tts);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(tts_reset_obj, tts_reset);

static void tts_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  speech_tts_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("TTS attributes are read-only"));
  }
  if (attr == MP_QSTR_sample_rate) {
    dest[0] = mp_obj_new_int(self->sample_rate);
  } else {
    // Not a read-only property: continue the lookup in locals_dict.
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void tts_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  speech_tts_obj_t* self = MP_OBJ_TO_PTR(self_in);
  mp_printf(print, "TTS(sample_rate=%d)", self->sample_rate);
}

static const mp_rom_map_elem_t tts_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&tts_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&tts_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_destroy), MP_ROM_PTR(&tts_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_say), MP_ROM_PTR(&tts_say_obj)},
    {MP_ROM_QSTR(MP_QSTR_render_next), MP_ROM_PTR(&tts_render_next_obj)},
    {MP_ROM_QSTR(MP_QSTR_parse), MP_ROM_PTR(&tts_parse_obj)},
    {MP_ROM_QSTR(MP_QSTR_parse_pinyin), MP_ROM_PTR(&tts_parse_pinyin_obj)},
    {MP_ROM_QSTR(MP_QSTR_parse_money), MP_ROM_PTR(&tts_parse_money_obj)},
    {MP_ROM_QSTR(MP_QSTR_reset), MP_ROM_PTR(&tts_reset_obj)},
};
static MP_DEFINE_CONST_DICT(tts_locals_dict, tts_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(
    speech_tts_type, MP_QSTR_TTS, MP_TYPE_FLAG_NONE, make_new, tts_make_new, attr, tts_attr, print, tts_print, locals_dict, &tts_locals_dict);
