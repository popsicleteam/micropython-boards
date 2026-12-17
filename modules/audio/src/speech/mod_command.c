/*
 * speech.Command: speech command recognition (esp-sr MultiNet).
 */

#include "mod_audio.h"
#include "py/misc.h"
#include "py/mpprint.h"

typedef struct _speech_command_obj_t {
  mp_obj_base_t base;
  esp_mn_iface_t* iface;
  model_iface_data_t* model_data;
  char* model_name;
  int chunk_size;
  int sample_rate;
  int16_t* scratch;
  bool models_held;
  bool owns_commands;
} speech_command_obj_t;

// esp-sr keeps the speech command list in a process wide singleton, so only one
// Command instance can own it at a time.
static speech_command_obj_t* s_commands_owner = NULL;

static void command_release(speech_command_obj_t* self) {
  if (self->owns_commands && s_commands_owner == self) {
    esp_mn_commands_free();
    s_commands_owner = NULL;
    self->owns_commands = false;
  }
  if (self->model_data != NULL && self->iface != NULL) {
    self->iface->destroy(self->model_data);
    // MultiNet's destroy unconditionally calls esp_mn_commands_free(), clearing
    // the process-wide command table. Detach any other instance that still
    // thinks it owns the table so its next operation re-allocates it.
    if (s_commands_owner != NULL) {
      s_commands_owner->owns_commands = false;
      s_commands_owner = NULL;
    }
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

static void command_ensure_live(speech_command_obj_t* self) {
  if (self->model_data == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("Command is not initialised"));
  }
}

// MultiNet6/7 split phrases on spaces only and pass every token to sp_encode(),
// which returns NULL for a token made only of whitespace; esp-sr then
// dereferences it. Reject control characters and whitespace-only phrases before
// handing them over.
static bool command_phrase_ok(const char* text) {
  bool has_token = false;
  for (const char* p = text; *p != '\0'; p++) {
    unsigned char c = (unsigned char)*p;
    if (c < 0x20 || c == 0x7f) {
      return false;
    }
    if (c != ' ') {
      has_token = true;
    }
  }
  return has_token;
}

static void command_commands_ensure(speech_command_obj_t* self) {
  command_ensure_live(self);
  if (s_commands_owner == self) {
    return;
  }
  if (s_commands_owner != NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("speech commands are owned by another Command instance"));
  }
  esp_err_t err = esp_mn_commands_alloc(self->iface, self->model_data);
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    audio_raise_esp_err(err, "esp_mn_commands_alloc");
  }
  s_commands_owner = self;
  self->owns_commands = true;
}

// Append to `rejected` every phrase MultiNet could not build into its FST.
static void command_commands_update_into(speech_command_obj_t* self, mp_obj_t rejected) {
  command_commands_ensure(self);
  esp_mn_error_t* errors = esp_mn_commands_update();
  if (errors == NULL || errors->phrases == NULL) {
    return;
  }
  int num = errors->num;
  if (num < 0) {
    num = 0;
  }
  if (num > ESP_MN_MAX_PHRASE_NUM) {
    num = ESP_MN_MAX_PHRASE_NUM;
  }
  for (int i = 0; i < num; i++) {
    esp_mn_phrase_t* phrase = errors->phrases[i];
    if (phrase != NULL && phrase->string != NULL) {
      mp_obj_list_append(rejected, mp_obj_new_str(phrase->string, strlen(phrase->string)));
    }
  }
}

static mp_obj_t command_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum { ARG_model, ARG_duration, ARG_language };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_model, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_duration, MP_ARG_INT, {.u_int = 6000}},
      {MP_QSTR_language, MP_ARG_OBJ, {.u_obj = mp_const_none}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  speech_command_obj_t* self = mp_obj_malloc_with_finaliser(speech_command_obj_t, type);
  self->iface = NULL;
  self->model_data = NULL;
  self->model_name = NULL;
  self->chunk_size = 0;
  self->sample_rate = 0;
  self->scratch = NULL;
  self->models_held = false;
  self->owns_commands = false;

  srmodel_list_t* models = audio_models_acquire();
  self->models_held = true;

  const char* name;
  if (args[ARG_model].u_obj == mp_const_none) {
    const char* lang = NULL;
    if (args[ARG_language].u_obj != mp_const_none) {
      lang = mp_obj_str_get_str(args[ARG_language].u_obj);
    }
    char* found = esp_srmodel_filter(models, ESP_MN_PREFIX, lang);
    if (found == NULL) {
      command_release(self);
      mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("no MultiNet model found in the model partition"));
    }
    name = found;
  } else {
    name = mp_obj_str_get_str(args[ARG_model].u_obj);
    if (esp_srmodel_exists(models, (char*)name) < 0) {
      command_release(self);
      mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("MultiNet model '%s' not found"), name);
    }
  }

  esp_mn_iface_t* iface = esp_mn_handle_from_name((char*)name);
  if (iface == NULL) {
    command_release(self);
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("MultiNet iface for '%s' unavailable"), name);
  }

  self->iface = iface;
  self->model_data = iface->create(name, args[ARG_duration].u_int);
  if (self->model_data == NULL) {
    command_release(self);
    mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("failed to create MultiNet model '%s'"), name);
  }

  self->model_name = audio_strdup(name);
  self->chunk_size = iface->get_samp_chunksize(self->model_data);
  self->sample_rate = iface->get_samp_rate(self->model_data);
  self->scratch = audio_alloc_i16((size_t)self->chunk_size);

  return MP_OBJ_FROM_PTR(self);
}

static mp_obj_t command_deinit(mp_obj_t self_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_release(self);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(command_deinit_obj, command_deinit);

static mp_obj_t command_detect(mp_obj_t self_in, mp_obj_t buffer) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_ensure_live(self);
  const int16_t* audio = audio_get_i16(buffer, (size_t)self->chunk_size, self->scratch);
  return mp_obj_new_int(self->iface->detect(self->model_data, (int16_t*)audio));
}
static MP_DEFINE_CONST_FUN_OBJ_2(command_detect_obj, command_detect);

static mp_obj_t command_results(mp_obj_t self_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_ensure_live(self);
  esp_mn_results_t* res = self->iface->get_results(self->model_data);
  if (res == NULL) {
    return mp_const_none;
  }

  int num = res->num;
  if (num < 0) {
    num = 0;
  }
  if (num > ESP_MN_RESULT_MAX_NUM) {
    num = ESP_MN_RESULT_MAX_NUM;
  }

  mp_obj_t commands = mp_obj_new_list(0, NULL);
  mp_obj_t phrase_ids = mp_obj_new_list(0, NULL);
  mp_obj_t probs = mp_obj_new_list(0, NULL);
  for (int i = 0; i < num; i++) {
    mp_obj_list_append(commands, mp_obj_new_int(res->command_id[i]));
    mp_obj_list_append(phrase_ids, mp_obj_new_int(res->phrase_id[i]));
    mp_obj_list_append(probs, mp_obj_new_float(res->prob[i]));
  }

  mp_obj_t dict = mp_obj_new_dict(0);
  mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_state), mp_obj_new_int(res->state));
  mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_num), mp_obj_new_int(num));
  mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_commands), commands);
  mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_phrase_ids), phrase_ids);
  mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_probs), probs);
  mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_string), mp_obj_new_str(res->string, strlen(res->string)));
  return dict;
}
static MP_DEFINE_CONST_FUN_OBJ_1(command_results_obj, command_results);

static mp_obj_t command_set_threshold(mp_obj_t self_in, mp_obj_t threshold_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_ensure_live(self);
  return mp_obj_new_int(self->iface->set_det_threshold(self->model_data, mp_obj_get_float(threshold_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(command_set_threshold_obj, command_set_threshold);

static mp_obj_t command_set_commands(mp_obj_t self_in, mp_obj_t commands_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_commands_ensure(self);
  esp_mn_commands_clear();

  // esp_mn_commands_add() rejects phrases its front end cannot parse (Chinese
  // MultiNet expects toneless pinyin, e.g. "kai deng", not 汉字). Report those
  // through the returned list, like esp_mn_commands_update() reports phrases it
  // could not build into the FST, instead of aborting on the first one.
  mp_obj_t rejected = mp_obj_new_list(0, NULL);
  mp_obj_t iterable = mp_getiter(commands_in, NULL);
  mp_obj_t item;
  // MultiNet6/7 index their per-command arrays with (command_id - 1), so ids
  // must start at 1; id 0 writes one word before the array (heap block header),
  // corrupting the heap and rebooting the chip.
  int command_id = 1;
  while ((item = mp_iternext(iterable)) != MP_OBJ_STOP_ITERATION) {
    size_t len = 0;
    const char* text = mp_obj_str_get_data(item, &len);
    if (!command_phrase_ok(text) || esp_mn_commands_add(command_id, text) != ESP_OK) {
      mp_obj_list_append(rejected, mp_obj_new_str(text, len));
      continue;
    }
    // Only consume an id for a phrase that was actually added.
    command_id++;
  }
  command_commands_update_into(self, rejected);
  return rejected;
}
static MP_DEFINE_CONST_FUN_OBJ_2(command_set_commands_obj, command_set_commands);

static mp_obj_t command_add_command(mp_obj_t self_in, mp_obj_t id_in, mp_obj_t string_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_commands_ensure(self);
  int command_id = mp_obj_get_int(id_in);
  // esp_mn_phrase_t stores command_id as int16_t and MultiNet6/7 index their
  // arrays with (command_id - 1), so only 1..INT16_MAX are valid.
  if (command_id < 1 || command_id > INT16_MAX) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("command id must be between 1 and 32767"));
  }
  const char* text = mp_obj_str_get_str(string_in);
  if (!command_phrase_ok(text)) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("command phrase must be non-empty and contain no control characters"));
  }
  esp_err_t err = esp_mn_commands_add(command_id, text);
  if (err != ESP_OK) {
    audio_raise_esp_err(err, "esp_mn_commands_add");
  }
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(command_add_command_obj, command_add_command);

static mp_obj_t command_clear_commands(mp_obj_t self_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_commands_ensure(self);
  esp_err_t err = esp_mn_commands_clear();
  if (err != ESP_OK) {
    audio_raise_esp_err(err, "esp_mn_commands_clear");
  }
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(command_clear_commands_obj, command_clear_commands);

static mp_obj_t command_update_commands(mp_obj_t self_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  mp_obj_t rejected = mp_obj_new_list(0, NULL);
  command_commands_update_into(self, rejected);
  return rejected;
}
static MP_DEFINE_CONST_FUN_OBJ_1(command_update_commands_obj, command_update_commands);

static mp_obj_t command_check_command(mp_obj_t self_in, mp_obj_t string_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_ensure_live(self);
  if (self->iface->check_speech_command == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("this MultiNet model cannot check commands"));
  }
  return mp_obj_new_bool(self->iface->check_speech_command(self->model_data, mp_obj_str_get_str(string_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(command_check_command_obj, command_check_command);

static mp_obj_t command_print_active_commands(mp_obj_t self_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_ensure_live(self);
  if (self->iface->print_active_speech_commands != NULL) {
    self->iface->print_active_speech_commands(self->model_data);
  }
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(command_print_active_commands_obj, command_print_active_commands);

static mp_obj_t command_set_loader_mode(mp_obj_t self_in, mp_obj_t mode_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_ensure_live(self);
  if (self->iface->switch_loader_mode == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("this MultiNet model cannot switch loader mode"));
  }
  model_iface_data_t* switched = self->iface->switch_loader_mode(self->model_data, (esp_mn_loader_mode_t)mp_obj_get_int(mode_in));
  if (switched != NULL) {
    self->model_data = switched;
  }
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(command_set_loader_mode_obj, command_set_loader_mode);

static mp_obj_t command_clean(mp_obj_t self_in) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  command_ensure_live(self);
  self->iface->clean(self->model_data);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(command_clean_obj, command_clean);

static void command_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("Command attributes are read-only"));
  }
  if (attr == MP_QSTR_model) {
    dest[0] = (self->model_name == NULL) ? mp_const_none : mp_obj_new_str(self->model_name, strlen(self->model_name));
  } else if (attr == MP_QSTR_chunk_size) {
    dest[0] = mp_obj_new_int(self->chunk_size);
  } else if (attr == MP_QSTR_sample_rate) {
    dest[0] = mp_obj_new_int(self->sample_rate);
  } else if (attr == MP_QSTR_chunk_num) {
    command_ensure_live(self);
    dest[0] = mp_obj_new_int(self->iface->get_samp_chunknum(self->model_data));
  } else if (attr == MP_QSTR_language) {
    command_ensure_live(self);
    char* lang = self->iface->get_language(self->model_data);
    dest[0] = (lang == NULL) ? mp_const_none : mp_obj_new_str(lang, strlen(lang));
  } else {
    // Not a read-only property: continue the lookup in locals_dict.
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void command_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  speech_command_obj_t* self = MP_OBJ_TO_PTR(self_in);
  mp_printf(print,
            "Command(model=%s, chunk_size=%d, sample_rate=%d)",
            self->model_name == NULL ? "(none)" : self->model_name,
            self->chunk_size,
            self->sample_rate);
}

static const mp_rom_map_elem_t command_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&command_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&command_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_destroy), MP_ROM_PTR(&command_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_detect), MP_ROM_PTR(&command_detect_obj)},
    {MP_ROM_QSTR(MP_QSTR_results), MP_ROM_PTR(&command_results_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_threshold), MP_ROM_PTR(&command_set_threshold_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_commands), MP_ROM_PTR(&command_set_commands_obj)},
    {MP_ROM_QSTR(MP_QSTR_add_command), MP_ROM_PTR(&command_add_command_obj)},
    {MP_ROM_QSTR(MP_QSTR_clear_commands), MP_ROM_PTR(&command_clear_commands_obj)},
    {MP_ROM_QSTR(MP_QSTR_update_commands), MP_ROM_PTR(&command_update_commands_obj)},
    {MP_ROM_QSTR(MP_QSTR_check_command), MP_ROM_PTR(&command_check_command_obj)},
    {MP_ROM_QSTR(MP_QSTR_print_active_commands), MP_ROM_PTR(&command_print_active_commands_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_loader_mode), MP_ROM_PTR(&command_set_loader_mode_obj)},
    {MP_ROM_QSTR(MP_QSTR_clean), MP_ROM_PTR(&command_clean_obj)},
};
static MP_DEFINE_CONST_DICT(command_locals_dict, command_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(speech_command_type,
                         MP_QSTR_Command,
                         MP_TYPE_FLAG_NONE,
                         make_new,
                         command_make_new,
                         attr,
                         command_attr,
                         print,
                         command_print,
                         locals_dict,
                         &command_locals_dict);
