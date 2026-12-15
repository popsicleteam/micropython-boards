/*
 * `audio` MicroPython module: shared helpers plus the audio I/O objects.
 *
 * - audio.AEC       acoustic echo cancellation (esp-sr AEC)
 * - audio.Buffer    16-byte aligned scratch/memory buffer, zero-copy friendly
 */

#include "mod_audio.h"

#include "py/misc.h"
#include "py/mpprint.h"

static srmodel_list_t* s_models = NULL;
static int s_models_ref = 0;
static bool s_user_init = false;
// Backing storage for models loaded from a file or a Python buffer. It is owned
// by this module and freed on release.
static void* s_models_buf = NULL;
static char s_partition[SRMODEL_STRING_LENGTH] = AUDIO_DEFAULT_MODEL_PARTITION;

void audio_raise_esp_err(esp_err_t err, const char* what) {
  mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("%s: %s"), what, esp_err_to_name(err));
}

const char* audio_get_model_partition(void) {
  return s_partition;
}

void audio_set_model_partition(const char* partition) {
  if (s_models != NULL && strcmp(s_partition, partition) != 0) {
    mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("models already loaded from partition '%s'"), s_partition);
  }
  strncpy(s_partition, partition, sizeof(s_partition) - 1);
  s_partition[sizeof(s_partition) - 1] = '\0';
}

// Sanity check the leading model count of a packed srmodels image. The packer
// writes a little endian uint32 followed by model records; a bogus header would
// make srmodel_load() malloc wildly, so reject it up front.
static bool audio_srmodels_header_ok(const void* data, size_t size) {
  if (data == NULL || size < sizeof(uint32_t)) {
    return false;
  }
  uint32_t count;
  memcpy(&count, data, sizeof(uint32_t));
  return count != 0 && count <= AUDIO_SRMODELS_MAX;
}

// Walk the packed image header stored in `part` and check that every model and
// file record stays inside the partition.
//
// srmodel_load() trusts the numbers it reads without validating them: a header
// holding e.g. 0xFFFFFFFF models makes it malloc ~4G pointers, get NULL back and
// dereference it, which resets the chip with no Python traceback. Rejecting a
// bogus header here keeps the failure catchable.
static void audio_srmodels_validate(const esp_partition_t* part, uint32_t count) {
  const size_t limit = part->size;
  const size_t name_len = SRMODEL_STRING_LENGTH;
  size_t off = sizeof(uint32_t);

  for (uint32_t i = 0; i < count; i++) {
    uint8_t name[SRMODEL_STRING_LENGTH];
    uint32_t files = 0;
    if (off + name_len + sizeof(files) > limit || esp_partition_read(part, off, name, name_len) != ESP_OK ||
        esp_partition_read(part, off + name_len, &files, sizeof(files)) != ESP_OK) {
      goto bad;
    }
    off += name_len + sizeof(files);
    if (files == 0 || files > AUDIO_SRMODELS_MAX) {
      goto bad;
    }

    for (uint32_t j = 0; j < files; j++) {
      const size_t entry_len = name_len + 2 * sizeof(uint32_t);
      uint32_t start = 0;
      uint32_t len = 0;
      if (off + entry_len > limit || esp_partition_read(part, off + name_len, &start, sizeof(start)) != ESP_OK ||
          esp_partition_read(part, off + name_len + sizeof(start), &len, sizeof(len)) != ESP_OK || (uint64_t)start + len > (uint64_t)limit) {
        goto bad;
      }
      off += entry_len;
    }
  }
  return;

bad:
  mp_raise_msg_varg(&mp_type_OSError,
                    MP_ERROR_TEXT("partition '%s' at 0x%x does not hold a valid packed srmodels image;"
                                  " reflash it (build.py <board> --deploy)"),
                    part->label,
                    (unsigned)part->address);
}

// Load the packed model image from a flash partition.
//
// esp_srmodel_init() would do this too, but it mmaps with ESP_ERROR_CHECK() and
// then hands the raw partition contents to srmodel_load(), which trusts the
// first word of the image as the model count. An unwritten partition (all 0xFF)
// would make srmodel_load() malloc ~4G pointers, get NULL back and dereference
// it, resetting the chip with no Python traceback. Doing the two steps here
// turns both the "not flashed" and the "mmap failed" cases into exceptions.
static srmodel_list_t* audio_models_init_partition(const char* label) {
  const esp_partition_t* part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);
  if (part == NULL) {
    mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("no partition labelled '%s'"), label);
  }

  uint32_t count = 0;
  esp_err_t err = esp_partition_read(part, 0, &count, sizeof(count));
  if (err != ESP_OK) {
    audio_raise_esp_err(err, "esp_partition_read");
  }
  if (count == 0 || count > AUDIO_SRMODELS_MAX) {
    mp_raise_msg_varg(&mp_type_OSError,
                      MP_ERROR_TEXT("partition '%s' (0x%x) holds no packed srmodels image, first word 0x%08x;"
                                    " flash the model partition (build.py <board> --deploy)"),
                      label,
                      (unsigned)part->address,
                      (unsigned)count);
  }
  audio_srmodels_validate(part, count);

  const void* root = NULL;
  esp_partition_mmap_handle_t handle = 0;
  err = esp_partition_mmap(part, 0, part->size, ESP_PARTITION_MMAP_DATA, &root, &handle);
  if (err != ESP_OK) {
    mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("esp_partition_mmap('%s') failed: %s"), label, esp_err_to_name(err));
  }

  // srmodel_load() parses `root` and leaves model metadata pointing into the
  // mapped flash, so the handle has to stay alive until esp_srmodel_deinit().
  srmodel_list_t* models = srmodel_load(root);
  models->mmap_handle = malloc(sizeof(esp_partition_mmap_handle_t));
  if (models->mmap_handle == NULL) {
    esp_partition_munmap(handle);
    mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("out of memory"));
  }
  *(esp_partition_mmap_handle_t*)models->mmap_handle = handle;
  models->partition = (esp_partition_t*)part;
  return models;
}

srmodel_list_t* audio_models_acquire(void) {
  if (s_models == NULL) {
    s_models = audio_models_init_partition(s_partition);
    s_models_ref = 0;
  }
  s_models_ref++;
  return s_models;
}

void audio_models_release(void) {
  if (s_models == NULL) {
    return;
  }
  if (s_models_ref > 0) {
    s_models_ref--;
  }
  if (s_models_ref == 0) {
    esp_srmodel_deinit(s_models);
    s_models = NULL;
    s_user_init = false;
    if (s_models_buf != NULL) {
      heap_caps_free(s_models_buf);
      s_models_buf = NULL;
    }
  }
}

static srmodel_list_t* audio_models_install(srmodel_list_t* models) {
  s_models = models;
  s_models_ref = 1;
  s_user_init = true;
  return s_models;
}

srmodel_list_t* audio_models_load_from_path(mp_obj_t path_obj) {
  if (s_models != NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("speech models are already loaded"));
  }
  size_t size = 0;
  void* data = audio_read_file_aligned(path_obj, &size);
  if (!audio_srmodels_header_ok(data, size)) {
    heap_caps_free(data);
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("file is not a packed srmodels image"));
  }

  // srmodel_load() stores pointers into `data`, so keep it until release.
  srmodel_list_t* models = srmodel_load(data);
  s_models_buf = data;
  return audio_models_install(models);
}

srmodel_list_t* audio_models_load_from_obj(mp_obj_t buf_obj) {
  if (s_models != NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("speech models are already loaded"));
  }
  mp_buffer_info_t bufinfo;
  mp_get_buffer_raise(buf_obj, &bufinfo, MP_BUFFER_READ);
  if (!audio_srmodels_header_ok(bufinfo.buf, bufinfo.len)) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("buffer is not a packed srmodels image"));
  }

  // Models are loaded once, so copying keeps the metadata self-contained and
  // avoids holding a reference into a Python object of unknown lifetime.
  size_t size = bufinfo.len;
  size_t aligned_size = (size + 15u) & ~(size_t)15u;
  void* data = heap_caps_aligned_alloc(16, aligned_size, MALLOC_CAP_8BIT);
  if (data == NULL) {
    mp_raise_msg_varg(&mp_type_MemoryError, MP_ERROR_TEXT("failed to allocate %u bytes"), (unsigned)aligned_size);
  }
  memcpy(data, bufinfo.buf, size);

  srmodel_list_t* models = srmodel_load(data);
  s_models_buf = data;
  return audio_models_install(models);
}

srmodel_list_t* audio_models_peek(void) {
  return s_models;
}

// Find the first WakeNet model whose wake word text (as advertised by the
// model's _MODEL_INFO_ record) contains `text`.
//
// The info record embeds the wake word in its original script, e.g.
// "wakenet9l_tts1h8_你好小鑫_3_0.635_0.639", so a Python caller can ask for
// speech.WakeWord("你好小鑫") instead of remembering the directory name.
// Models that are not WakeNet (MultiNet's info uses "chinese"/"english" in
// that position) are skipped by the "wn" prefix check.
//
// The returned pointer belongs to `models`; it stays valid until release.
char* audio_models_find_by_wake_word(srmodel_list_t* models, const char* text) {
  if (models == NULL || text == NULL || text[0] == '\0') {
    return NULL;
  }
  const size_t prefix_len = sizeof(ESP_WN_PREFIX) - 1;
  for (int i = 0; i < models->num; i++) {
    char* name = models->model_name[i];
    if (name == NULL || strncmp(name, ESP_WN_PREFIX, prefix_len) != 0) {
      continue;
    }
    // Accept the pinyin directory name (e.g. "nihaoxiaoxin") as well.
    bool hit = strstr(name, text) != NULL;
    if (!hit) {
      char* words = esp_srmodel_get_wake_words(models, name);
      if (words != NULL) {
        hit = strstr(words, text) != NULL;
        // esp_srmodel_get_wake_words() allocates with libc malloc.
        free(words);
      }
    }
    if (hit) {
      return name;
    }
  }
  return NULL;
}

void* audio_read_file_aligned(mp_obj_t path_obj, size_t* out_size) {
  mp_obj_t file_args[2] = {
      path_obj,
      MP_OBJ_NEW_QSTR(MP_QSTR_rb),
  };
  mp_obj_t file = mp_vfs_open(MP_ARRAY_SIZE(file_args), file_args, (mp_map_t*)&mp_const_empty_map);

  int err = 0;
  mp_off_t file_size = mp_stream_seek(file, 0, MP_SEEK_END, &err);
  if (file_size < 0) {
    mp_stream_close(file);
    mp_raise_OSError(err);
  }
  if (mp_stream_seek(file, 0, MP_SEEK_SET, &err) < 0) {
    mp_stream_close(file);
    mp_raise_OSError(err);
  }
  if (file_size <= 0) {
    mp_stream_close(file);
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("empty data file"));
  }

  size_t size = (size_t)file_size;
  size_t aligned_size = (size + 15u) & ~(size_t)15u;
  void* data = heap_caps_aligned_alloc(16, aligned_size, MALLOC_CAP_8BIT);
  if (data == NULL) {
    mp_stream_close(file);
    mp_raise_msg_varg(&mp_type_MemoryError, MP_ERROR_TEXT("failed to allocate %u bytes"), (unsigned)aligned_size);
  }

  mp_uint_t bytes_read = mp_stream_read_exactly(file, data, size, &err);
  mp_stream_close(file);
  if (err != 0) {
    heap_caps_free(data);
    mp_raise_OSError(err);
  }
  if (bytes_read != size) {
    heap_caps_free(data);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("short file read"));
  }

  if (out_size != NULL) {
    *out_size = size;
  }
  return data;
}

bool audio_models_user_init(void) {
  return s_user_init;
}

void audio_models_set_user_init(bool value) {
  s_user_init = value;
}

const int16_t* audio_get_i16(mp_obj_t obj, size_t samples, int16_t* fallback) {
  mp_buffer_info_t bufinfo;
  bool writable = mp_get_buffer(obj, &bufinfo, MP_BUFFER_READ | MP_BUFFER_WRITE);
  if (!writable) {
    // Read-only buffers (bytes, read-only memoryview) are copied instead: the
    // SDK may write to its input and a flash-resident pointer would crash.
    mp_get_buffer_raise(obj, &bufinfo, MP_BUFFER_READ);
  }

  size_t needed = samples * sizeof(int16_t);
  if (bufinfo.len < needed) {
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("buffer too small: need %u bytes, got %u"), (unsigned)needed, (unsigned)bufinfo.len);
  }

  if (writable && (((uintptr_t)bufinfo.buf) & 15u) == 0) {
    return (const int16_t*)bufinfo.buf;
  }
  memcpy(fallback, bufinfo.buf, needed);
  return fallback;
}

int16_t* audio_alloc_i16(size_t samples) {
  size_t bytes = samples * sizeof(int16_t);
  if (bytes == 0) {
    bytes = sizeof(int16_t);
  }
  int16_t* ptr = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (ptr == NULL) {
    mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("out of memory"));
  }
  return ptr;
}

void audio_free_i16(int16_t* ptr) {
  if (ptr != NULL) {
    heap_caps_free(ptr);
  }
}

char* audio_strdup(const char* s) {
  if (s == NULL) {
    return NULL;
  }
  size_t len = strlen(s) + 1;
  char* copy = m_malloc(len);
  memcpy(copy, s, len);
  return copy;
}

void audio_strfree(char* s) {
  if (s != NULL) {
    m_del(char, s, strlen(s) + 1);
  }
}

// ---------------------------------------------------------------------------
// audio.Buffer
// ---------------------------------------------------------------------------

typedef struct _audio_buffer_obj_t {
  mp_obj_base_t base;
  void* buf;
  size_t len;
} audio_buffer_obj_t;

static void buffer_free(audio_buffer_obj_t* self) {
  if (self->buf != NULL) {
    heap_caps_free(self->buf);
    self->buf = NULL;
  }
  self->len = 0;
}

static mp_int_t buffer_get_buffer(mp_obj_t obj, mp_buffer_info_t* bufinfo, mp_uint_t flags) {
  audio_buffer_obj_t* self = MP_OBJ_TO_PTR(obj);
  if (self->buf == NULL) {
    return 1;
  }
  bufinfo->buf = self->buf;
  bufinfo->len = self->len;
  bufinfo->typecode = 'B';
  return 0;
}

static mp_obj_t buffer_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum { ARG_size };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_size, MP_ARG_INT, {.u_int = 0}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  mp_int_t size = args[ARG_size].u_int;
  if (size < 0) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("size must be >= 0"));
  }

  audio_buffer_obj_t* self = mp_obj_malloc_with_finaliser(audio_buffer_obj_t, type);
  self->len = (size_t)size;
  self->buf = NULL;
  if (self->len > 0) {
    self->buf = heap_caps_aligned_calloc(16, 1, self->len, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (self->buf == NULL) {
      mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("out of memory"));
    }
  }
  return MP_OBJ_FROM_PTR(self);
}

static mp_obj_t buffer_free_method(mp_obj_t self_in) {
  buffer_free(MP_OBJ_TO_PTR(self_in));
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(buffer_free_obj, buffer_free_method);

static void buffer_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  audio_buffer_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("Buffer attributes are read-only"));
  }
  if (attr == MP_QSTR_len) {
    dest[0] = mp_obj_new_int_from_uint(self->len);
  } else {
    // Not a read-only property: continue the lookup in locals_dict.
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void buffer_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  audio_buffer_obj_t* self = MP_OBJ_TO_PTR(self_in);
  mp_printf(print, "Buffer(%u)", (unsigned)self->len);
}

static const mp_rom_map_elem_t buffer_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&buffer_free_obj)},
    {MP_ROM_QSTR(MP_QSTR_free), MP_ROM_PTR(&buffer_free_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&buffer_free_obj)},
};
static MP_DEFINE_CONST_DICT(buffer_locals_dict, buffer_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(audio_buffer_type,
                         MP_QSTR_Buffer,
                         MP_TYPE_FLAG_NONE,
                         make_new,
                         buffer_make_new,
                         buffer,
                         buffer_get_buffer,
                         attr,
                         buffer_attr,
                         print,
                         buffer_print,
                         locals_dict,
                         &buffer_locals_dict);

extern const mp_obj_type_t audio_aec_type;
extern const mp_obj_type_t audio_mp3_type;
extern const mp_obj_type_t audio_opus_type;
extern const mp_obj_type_t audio_alc_type;
extern const mp_obj_type_t audio_rate_cvt_type;
extern const mp_obj_type_t audio_bit_cvt_type;
extern const mp_obj_type_t audio_ch_cvt_type;
extern const mp_obj_type_t audio_pipeline_type;

static const mp_rom_map_elem_t audio_module_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_audio)},

    // Classes.
    {MP_ROM_QSTR(MP_QSTR_AEC), MP_ROM_PTR(&audio_aec_type)},
    {MP_ROM_QSTR(MP_QSTR_MP3), MP_ROM_PTR(&audio_mp3_type)},
    {MP_ROM_QSTR(MP_QSTR_OPUS), MP_ROM_PTR(&audio_opus_type)},
    {MP_ROM_QSTR(MP_QSTR_ALC), MP_ROM_PTR(&audio_alc_type)},
    {MP_ROM_QSTR(MP_QSTR_RateConverter), MP_ROM_PTR(&audio_rate_cvt_type)},
    {MP_ROM_QSTR(MP_QSTR_BitConverter), MP_ROM_PTR(&audio_bit_cvt_type)},
    {MP_ROM_QSTR(MP_QSTR_ChannelConverter), MP_ROM_PTR(&audio_ch_cvt_type)},
    {MP_ROM_QSTR(MP_QSTR_Pipeline), MP_ROM_PTR(&audio_pipeline_type)},
    {MP_ROM_QSTR(MP_QSTR_Buffer), MP_ROM_PTR(&audio_buffer_type)},

    // AEC modes.
    {MP_ROM_QSTR(MP_QSTR_AEC_MODE_SR_LOW_COST), MP_ROM_INT(AEC_MODE_SR_LOW_COST)},
    {MP_ROM_QSTR(MP_QSTR_AEC_MODE_SR_HIGH_PERF), MP_ROM_INT(AEC_MODE_SR_HIGH_PERF)},
    {MP_ROM_QSTR(MP_QSTR_AEC_MODE_VOIP_LOW_COST), MP_ROM_INT(AEC_MODE_VOIP_LOW_COST)},
    {MP_ROM_QSTR(MP_QSTR_AEC_MODE_VOIP_HIGH_PERF), MP_ROM_INT(AEC_MODE_VOIP_HIGH_PERF)},
};
static MP_DEFINE_CONST_DICT(audio_module_globals, audio_module_globals_table);

const mp_obj_module_t mp_module_audio = {
    .base = {&mp_type_module},
    .globals = (mp_obj_dict_t*)&audio_module_globals,
};

MP_REGISTER_MODULE(MP_QSTR_audio, mp_module_audio);
