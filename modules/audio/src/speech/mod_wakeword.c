/*
 * speech.WakeWord: wake word detection (esp-sr WakeNet).
 */

#include "mod_audio.h"
#include "py/misc.h"
#include "py/mpprint.h"

typedef struct _speech_wakeword_obj_t {
  mp_obj_base_t base;
  const esp_wn_iface_t* iface;
  model_iface_data_t* model_data;
  char* model_name;
  int det_mode;    // kept so clean() can rebuild the model
  int chunk_size;  // int16 samples per channel
  int channels;
  int sample_rate;
  int16_t* scratch;
  bool models_held;
} speech_wakeword_obj_t;

static void wakeword_release(speech_wakeword_obj_t* self) {
  if (self->model_data != NULL && self->iface != NULL && self->iface->destroy != NULL) {
    self->iface->destroy(self->model_data);
  }
  self->model_data = NULL;
  self->iface = NULL;
  if (self->scratch != NULL) {
    audio_free_i16(self->scratch);
    self->scratch = NULL;
  }
  if (self->models_held) {
    self->models_held = false;
    audio_models_release();
  }
  if (self->model_name != NULL) {
    audio_strfree(self->model_name);
    self->model_name = NULL;
  }
}

static void wakeword_ensure_live(speech_wakeword_obj_t* self) {
  if (self->model_data == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("WakeWord is not initialised"));
  }
}

static mp_obj_t wakeword_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum { ARG_model, ARG_mode };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_model, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_mode, MP_ARG_INT, {.u_int = DET_MODE_90}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  speech_wakeword_obj_t* self = mp_obj_malloc_with_finaliser(speech_wakeword_obj_t, type);
  self->iface = NULL;
  self->model_data = NULL;
  self->model_name = NULL;
  self->chunk_size = 0;
  self->channels = 0;
  self->sample_rate = 0;
  self->scratch = NULL;
  self->models_held = false;

  srmodel_list_t* models = audio_models_acquire();
  self->models_held = true;

  const char* name;
  if (args[ARG_model].u_obj == mp_const_none) {
    char* found = esp_srmodel_filter(models, ESP_WN_PREFIX, NULL);
    if (found == NULL) {
      wakeword_release(self);
      mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("no WakeNet model found in the model partition"));
    }
    name = found;
  } else {
    const char* requested = mp_obj_str_get_str(args[ARG_model].u_obj);
    if (esp_srmodel_exists(models, (char*)requested) >= 0) {
      // Exact model name, e.g. "wn9_nihaoxiaoxin_tts".
      name = requested;
    } else {
      // Fall back to matching the wake word text or a name fragment.
      name = audio_models_find_by_wake_word(models, requested);
      if (name == NULL) {
        wakeword_release(self);
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("no WakeNet model matches '%s' (use an exact model name or a wake word)"), requested);
      }
    }
  }

  const esp_wn_iface_t* iface = esp_wn_handle_from_name(name);
  if (iface == NULL) {
    wakeword_release(self);
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("WakeNet iface for '%s' unavailable"), name);
  }

  self->iface = iface;
  self->det_mode = args[ARG_mode].u_int;
  self->model_data = iface->create(name, (det_mode_t)self->det_mode);
  if (self->model_data == NULL) {
    wakeword_release(self);
    mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("failed to create WakeNet model '%s'"), name);
  }

  self->model_name = audio_strdup(name);
  self->chunk_size = iface->get_samp_chunksize(self->model_data);
  self->channels = iface->get_channel_num(self->model_data);
  self->sample_rate = iface->get_samp_rate(self->model_data);
  self->scratch = audio_alloc_i16((size_t)self->chunk_size * self->channels);

  return MP_OBJ_FROM_PTR(self);
}

static mp_obj_t wakeword_deinit(mp_obj_t self_in) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(self_in);
  wakeword_release(self);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(wakeword_deinit_obj, wakeword_deinit);

static mp_obj_t wakeword_detect(mp_obj_t self_in, mp_obj_t buffer) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(self_in);
  wakeword_ensure_live(self);
  size_t samples = (size_t)self->chunk_size * self->channels;
  const int16_t* audio = audio_get_i16(buffer, samples, self->scratch);
  return mp_obj_new_int(self->iface->detect(self->model_data, (int16_t*)audio));
}
static MP_DEFINE_CONST_FUN_OBJ_2(wakeword_detect_obj, wakeword_detect);

static mp_obj_t wakeword_words(mp_obj_t self_in) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(self_in);
  wakeword_ensure_live(self);
  if (self->iface->get_word_name == NULL) {
    return mp_obj_new_list(0, NULL);
  }
  int num = self->iface->get_word_num(self->model_data);
  mp_obj_t list = mp_obj_new_list(0, NULL);
  for (int i = 1; i <= num; i++) {
    char* word = self->iface->get_word_name(self->model_data, i);
    if (word != NULL) {
      mp_obj_list_append(list, mp_obj_new_str(word, strlen(word)));
    }
  }
  return list;
}
static MP_DEFINE_CONST_FUN_OBJ_1(wakeword_words_obj, wakeword_words);

static mp_obj_t wakeword_word_name(mp_obj_t self_in, mp_obj_t index_in) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(self_in);
  wakeword_ensure_live(self);
  if (self->iface->get_word_name == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("this WakeNet model does not expose wake word names"));
  }
  int index = mp_obj_get_int(index_in);
  int num = self->iface->get_word_num(self->model_data);
  if (index < 1 || index > num) {
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("word index must be 1..%d"), num);
  }
  char* word = self->iface->get_word_name(self->model_data, index);
  if (word == NULL) {
    return mp_const_none;
  }
  return mp_obj_new_str(word, strlen(word));
}
static MP_DEFINE_CONST_FUN_OBJ_2(wakeword_word_name_obj, wakeword_word_name);

static mp_obj_t wakeword_set_threshold(size_t n_args, const mp_obj_t* args) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(args[0]);
  wakeword_ensure_live(self);
  float threshold = mp_obj_get_float(args[1]);
  int index = (n_args > 2) ? mp_obj_get_int(args[2]) : 1;
  return mp_obj_new_int(self->iface->set_det_threshold(self->model_data, threshold, index));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(wakeword_set_threshold_obj, 2, 3, wakeword_set_threshold);

static mp_obj_t wakeword_get_threshold(size_t n_args, const mp_obj_t* args) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(args[0]);
  wakeword_ensure_live(self);
  int index = (n_args > 1) ? mp_obj_get_int(args[1]) : 1;
  return mp_obj_new_float(self->iface->get_det_threshold(self->model_data, index));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(wakeword_get_threshold_obj, 1, 2, wakeword_get_threshold);

static mp_obj_t wakeword_start_point(mp_obj_t self_in) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(self_in);
  wakeword_ensure_live(self);
  if (self->iface->get_start_point == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("this WakeNet model has no start point"));
  }
  return mp_obj_new_int(self->iface->get_start_point(self->model_data));
}
static MP_DEFINE_CONST_FUN_OBJ_1(wakeword_start_point_obj, wakeword_start_point);

static mp_obj_t wakeword_triggered_channel(mp_obj_t self_in) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(self_in);
  wakeword_ensure_live(self);
  if (self->iface->get_triggered_channel == NULL) {
    return mp_obj_new_int(0);
  }
  return mp_obj_new_int(self->iface->get_triggered_channel(self->model_data));
}
static MP_DEFINE_CONST_FUN_OBJ_1(wakeword_triggered_channel_obj, wakeword_triggered_channel);

static mp_obj_t wakeword_volume_gain(mp_obj_t self_in, mp_obj_t target_db_in) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(self_in);
  wakeword_ensure_live(self);
  if (self->iface->get_vol_gain == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("this WakeNet model has no volume gain"));
  }
  return mp_obj_new_float(self->iface->get_vol_gain(self->model_data, mp_obj_get_float(target_db_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(wakeword_volume_gain_obj, wakeword_volume_gain);

// Reset the recogniser state by rebuilding the model instead of calling
// iface->clean().
//
// esp-sr's WakeNet9 model_clean() zeroes the per-layer convolution queue array
// with a hardcoded bound of 9 entries, while the array is 6 entries wide
// (model_create allocates 6 and model_destroy frees exactly 6). The three extra
// reads land past the allocation, so the engine is handed garbage queue
// pointers and the chip resets with a LoadProhibited panic. Recreating the model
// gives exactly the semantics clean() documents -- all internal states cleared
// and thresholds back to their defaults -- without touching that code path.
//
// The old model is destroyed first to avoid holding two model copies in RAM at
// once. If the rebuild fails the object is left uninitialised: further calls
// raise OSError instead of dereferencing a stale model.
static mp_obj_t wakeword_clean(mp_obj_t self_in) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(self_in);
  wakeword_ensure_live(self);

  self->iface->destroy(self->model_data);
  self->model_data = NULL;

  self->model_data = self->iface->create(self->model_name, (det_mode_t)self->det_mode);
  if (self->model_data == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("failed to rebuild WakeNet model, create a new WakeWord"));
  }

  int chunk_size = self->iface->get_samp_chunksize(self->model_data);
  int channels = self->iface->get_channel_num(self->model_data);
  if (chunk_size != self->chunk_size || channels != self->channels) {
    int16_t* scratch = audio_alloc_i16((size_t)chunk_size * channels);
    audio_free_i16(self->scratch);
    self->scratch = scratch;
    self->chunk_size = chunk_size;
    self->channels = channels;
  }
  self->sample_rate = self->iface->get_samp_rate(self->model_data);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(wakeword_clean_obj, wakeword_clean);

static void wakeword_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("WakeWord attributes are read-only"));
  }
  if (attr == MP_QSTR_model) {
    dest[0] = (self->model_name == NULL) ? mp_const_none : mp_obj_new_str(self->model_name, strlen(self->model_name));
  } else if (attr == MP_QSTR_chunk_size) {
    dest[0] = mp_obj_new_int(self->chunk_size);
  } else if (attr == MP_QSTR_channels) {
    dest[0] = mp_obj_new_int(self->channels);
  } else if (attr == MP_QSTR_sample_rate) {
    dest[0] = mp_obj_new_int(self->sample_rate);
  } else if (attr == MP_QSTR_word_num) {
    wakeword_ensure_live(self);
    dest[0] = mp_obj_new_int(self->iface->get_word_num(self->model_data));
  } else {
    // Not a read-only property: continue the lookup in locals_dict.
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void wakeword_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  speech_wakeword_obj_t* self = MP_OBJ_TO_PTR(self_in);
  mp_printf(print,
            "WakeWord(model=%s, chunk_size=%d, sample_rate=%d, channels=%d)",
            self->model_name == NULL ? "(none)" : self->model_name,
            self->chunk_size,
            self->sample_rate,
            self->channels);
}

static const mp_rom_map_elem_t wakeword_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&wakeword_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&wakeword_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_destroy), MP_ROM_PTR(&wakeword_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_detect), MP_ROM_PTR(&wakeword_detect_obj)},
    {MP_ROM_QSTR(MP_QSTR_words), MP_ROM_PTR(&wakeword_words_obj)},
    {MP_ROM_QSTR(MP_QSTR_word_name), MP_ROM_PTR(&wakeword_word_name_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_threshold), MP_ROM_PTR(&wakeword_set_threshold_obj)},
    {MP_ROM_QSTR(MP_QSTR_get_threshold), MP_ROM_PTR(&wakeword_get_threshold_obj)},
    {MP_ROM_QSTR(MP_QSTR_start_point), MP_ROM_PTR(&wakeword_start_point_obj)},
    {MP_ROM_QSTR(MP_QSTR_triggered_channel), MP_ROM_PTR(&wakeword_triggered_channel_obj)},
    {MP_ROM_QSTR(MP_QSTR_volume_gain), MP_ROM_PTR(&wakeword_volume_gain_obj)},
    {MP_ROM_QSTR(MP_QSTR_clean), MP_ROM_PTR(&wakeword_clean_obj)},
};
static MP_DEFINE_CONST_DICT(wakeword_locals_dict, wakeword_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(speech_wakeword_type,
                         MP_QSTR_WakeWord,
                         MP_TYPE_FLAG_NONE,
                         make_new,
                         wakeword_make_new,
                         attr,
                         wakeword_attr,
                         print,
                         wakeword_print,
                         locals_dict,
                         &wakeword_locals_dict);
