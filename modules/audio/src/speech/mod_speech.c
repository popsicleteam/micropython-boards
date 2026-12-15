/*
 * `speech` MicroPython module: thin bindings for the Espressif esp-sr speech
 * recognition stack (WakeNet wake words, MultiNet commands and Chinese TTS).
 */

#include "mod_audio.h"

extern const mp_obj_type_t speech_wakeword_type;
extern const mp_obj_type_t speech_command_type;
extern const mp_obj_type_t speech_tts_type;

static mp_obj_t speech_model_names_list(srmodel_list_t* models) {
  mp_obj_t list = mp_obj_new_list(0, NULL);
  if (models != NULL) {
    for (int i = 0; i < models->num; i++) {
      const char* name = models->model_name[i];
      mp_obj_list_append(list, mp_obj_new_str(name, strlen(name)));
    }
  }
  return list;
}

static mp_obj_t speech_init(size_t n_args, const mp_obj_t* pos_args, mp_map_t* kw_args) {
  enum { ARG_partition, ARG_path, ARG_data };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_partition, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_path, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_data, MP_ARG_OBJ, {.u_obj = mp_const_none}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  if (args[ARG_path].u_obj != mp_const_none) {
    // Load a packed srmodels image from the filesystem, e.g. /rom/srmodels.bin.
    audio_models_load_from_path(args[ARG_path].u_obj);
  } else if (args[ARG_data].u_obj != mp_const_none) {
    // Zero-copy load straight from a Python buffer (kept alive by the module).
    audio_models_load_from_obj(args[ARG_data].u_obj);
  } else {
    if (args[ARG_partition].u_obj != mp_const_none) {
      audio_set_model_partition(mp_obj_str_get_str(args[ARG_partition].u_obj));
    }
    if (!audio_models_user_init()) {
      audio_models_acquire();
      audio_models_set_user_init(true);
    }
  }
  return speech_model_names_list(audio_models_peek());
}
static MP_DEFINE_CONST_FUN_OBJ_KW(speech_init_obj, 0, speech_init);

static mp_obj_t speech_deinit(void) {
  if (audio_models_user_init()) {
    audio_models_set_user_init(false);
    audio_models_release();
  }
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(speech_deinit_obj, speech_deinit);

static mp_obj_t speech_models(void) {
  mp_obj_t list;
  srmodel_list_t* models = audio_models_peek();
  if (models != NULL) {
    list = speech_model_names_list(models);
  } else {
    models = audio_models_acquire();
    list = speech_model_names_list(models);
    audio_models_release();
  }
  return list;
}
static MP_DEFINE_CONST_FUN_OBJ_0(speech_models_obj, speech_models);

static mp_obj_t speech_filter(size_t n_args, const mp_obj_t* args) {
  const char* prefix = mp_obj_str_get_str(args[0]);
  const char* keyword = (n_args > 1 && args[1] != mp_const_none) ? mp_obj_str_get_str(args[1]) : NULL;

  bool acquired = false;
  srmodel_list_t* models = audio_models_peek();
  if (models == NULL) {
    models = audio_models_acquire();
    acquired = true;
  }
  char* name = esp_srmodel_filter(models, prefix, keyword);
  // Copy before releasing the list, the returned pointer lives in the list.
  mp_obj_t result = (name == NULL) ? mp_const_none : mp_obj_new_str(name, strlen(name));
  if (acquired) {
    audio_models_release();
  }
  return result;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(speech_filter_obj, 1, 2, speech_filter);

// List the loaded WakeNet models together with their wake word text, so a caller
// can discover what speech.WakeWord() accepts:
//   speech.wake_words() -> [("wn9_nihaoxiaoxin_tts", "你好小鑫"), ...]
static mp_obj_t speech_wake_words(void) {
  bool acquired = false;
  srmodel_list_t* models = audio_models_peek();
  if (models == NULL) {
    models = audio_models_acquire();
    acquired = true;
  }

  mp_obj_t list = mp_obj_new_list(0, NULL);
  const size_t prefix_len = sizeof(ESP_WN_PREFIX) - 1;
  for (int i = 0; i < models->num; i++) {
    const char* name = models->model_name[i];
    if (name == NULL || strncmp(name, ESP_WN_PREFIX, prefix_len) != 0) {
      continue;
    }
    char* words = esp_srmodel_get_wake_words(models, (char*)name);
    if (words == NULL) {
      continue;
    }
    mp_obj_t entry[2] = {
        mp_obj_new_str(name, strlen(name)),
        mp_obj_new_str(words, strlen(words)),
    };
    // esp_srmodel_get_wake_words() allocates with libc malloc.
    free(words);
    mp_obj_list_append(list, mp_obj_new_tuple(2, entry));
  }

  if (acquired) {
    audio_models_release();
  }
  return list;
}
static MP_DEFINE_CONST_FUN_OBJ_0(speech_wake_words_obj, speech_wake_words);

static const mp_rom_map_elem_t speech_module_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_speech)},

    // Model partition helpers.
    {MP_ROM_QSTR(MP_QSTR_init), MP_ROM_PTR(&speech_init_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&speech_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_models), MP_ROM_PTR(&speech_models_obj)},
    {MP_ROM_QSTR(MP_QSTR_filter), MP_ROM_PTR(&speech_filter_obj)},
    {MP_ROM_QSTR(MP_QSTR_wake_words), MP_ROM_PTR(&speech_wake_words_obj)},

    // Classes.
    {MP_ROM_QSTR(MP_QSTR_WakeWord), MP_ROM_PTR(&speech_wakeword_type)},
    {MP_ROM_QSTR(MP_QSTR_Command), MP_ROM_PTR(&speech_command_type)},
    {MP_ROM_QSTR(MP_QSTR_TTS), MP_ROM_PTR(&speech_tts_type)},

    // WakeNet detection modes.
    {MP_ROM_QSTR(MP_QSTR_DET_MODE_90), MP_ROM_INT(DET_MODE_90)},
    {MP_ROM_QSTR(MP_QSTR_DET_MODE_95), MP_ROM_INT(DET_MODE_95)},
    {MP_ROM_QSTR(MP_QSTR_DET_MODE_2CH_90), MP_ROM_INT(DET_MODE_2CH_90)},
    {MP_ROM_QSTR(MP_QSTR_DET_MODE_2CH_95), MP_ROM_INT(DET_MODE_2CH_95)},
    {MP_ROM_QSTR(MP_QSTR_DET_MODE_3CH_90), MP_ROM_INT(DET_MODE_3CH_90)},
    {MP_ROM_QSTR(MP_QSTR_DET_MODE_3CH_95), MP_ROM_INT(DET_MODE_3CH_95)},

    // WakeNet results.
    {MP_ROM_QSTR(MP_QSTR_WAKENET_NO_DETECT), MP_ROM_INT(WAKENET_NO_DETECT)},
    {MP_ROM_QSTR(MP_QSTR_WAKENET_DETECTED), MP_ROM_INT(WAKENET_DETECTED)},
    {MP_ROM_QSTR(MP_QSTR_WAKENET_CHANNEL_VERIFIED), MP_ROM_INT(WAKENET_CHANNEL_VERIFIED)},

    // MultiNet results.
    {MP_ROM_QSTR(MP_QSTR_MN_STATE_DETECTING), MP_ROM_INT(ESP_MN_STATE_DETECTING)},
    {MP_ROM_QSTR(MP_QSTR_MN_STATE_DETECTED), MP_ROM_INT(ESP_MN_STATE_DETECTED)},
    {MP_ROM_QSTR(MP_QSTR_MN_STATE_TIMEOUT), MP_ROM_INT(ESP_MN_STATE_TIMEOUT)},

    // MultiNet loader modes.
    {MP_ROM_QSTR(MP_QSTR_MN_LOAD_FROM_PSRAM), MP_ROM_INT(ESP_MN_LOAD_FROM_PSRAM)},
    {MP_ROM_QSTR(MP_QSTR_MN_LOAD_FROM_PSRAM_FLASH), MP_ROM_INT(ESP_MN_LOAD_FROM_PSRAM_FLASH)},
    {MP_ROM_QSTR(MP_QSTR_MN_LOAD_FROM_FLASH), MP_ROM_INT(ESP_MN_LOAD_FROM_FLASH)},

    // TTS pay modes.
    {MP_ROM_QSTR(MP_QSTR_PAY_MODE_NONE), MP_ROM_INT(NONE_MODE)},
    {MP_ROM_QSTR(MP_QSTR_PAY_MODE_ALIPAY), MP_ROM_INT(ALI_PAY_MODE)},
    {MP_ROM_QSTR(MP_QSTR_PAY_MODE_WEIXIN), MP_ROM_INT(WEIXIN_PAY_MODE)},
};
static MP_DEFINE_CONST_DICT(speech_module_globals, speech_module_globals_table);

const mp_obj_module_t mp_module_speech = {
    .base = {&mp_type_module},
    .globals = (mp_obj_dict_t*)&speech_module_globals,
};

MP_REGISTER_MODULE(MP_QSTR_speech, mp_module_speech);
