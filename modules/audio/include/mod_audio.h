#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "extmod/vfs.h"
#include "py/mphal.h"
#include "py/obj.h"
#include "py/runtime.h"
#include "py/stream.h"

// esp-sr and esp_codec_dev are managed IDF components. Their headers pull in
// IDF headers that are unavailable during MicroPython's qstr collection pass,
// which runs with NO_QSTR defined and without the component include directories.
#ifndef NO_QSTR
#include "esp_aec.h"
#include "esp_codec_dev_types.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "esp_partition.h"
#include "esp_tts.h"
#include "esp_tts_voice_template.h"
#include "esp_wn_iface.h"
#include "esp_wn_models.h"

// esp-sr's model_path.h only declares the esp_partition_t* member of
// srmodel_list_t when ESP_PLATFORM is defined, and esp-sr itself is always built
// with that define (IDF applies it to every registered component).
//
// Usermod sources are not compiled through idf_component_register(), so they
// build without it: the struct seen here would then be one pointer shorter and
// every member after model_info (mmap_handle, num, model_data) would be read at
// the wrong offset, turning e.g. speech.models() into a hard reset instead of a
// Python exception. Mirror the define around this one header instead of
// defining it for the whole translation unit (or, worse, for every MicroPython
// source via target_compile_definitions).
#ifndef ESP_PLATFORM
#define AUDIO_SHIM_ESP_PLATFORM
#define ESP_PLATFORM 1
#endif
#include "model_path.h"
#ifdef AUDIO_SHIM_ESP_PLATFORM
#undef ESP_PLATFORM
#undef AUDIO_SHIM_ESP_PLATFORM
#endif
#endif

#define AUDIO_DEFAULT_MODEL_PARTITION "model"
#define AUDIO_DEFAULT_VOICE_PARTITION "voice_data"

// Upper bound for the model count in a packed srmodels image. srmodel_load()
// trusts the first word of the image and mallocs accordingly, so anything above
// this is treated as an unflashed/corrupt partition instead of being handed over.
#define AUDIO_SRMODELS_MAX 64

// Convert an ESP-IDF error code into an OSError raised from Python.
void audio_raise_esp_err(esp_err_t err, const char* what);

// Model list loaded from a flash partition (default label "model"). The list is
// reference counted so that destroying one recogniser does not invalidate the
// model names held by another live object.
//
// The list may equally come from a packed `srmodels.bin` read from the
// filesystem (typically the read-only /rom romfs) or supplied directly as a
// Python buffer; see audio_models_load_from_path() / audio_models_load_from_obj().
srmodel_list_t* audio_models_acquire(void);
void audio_models_release(void);
srmodel_list_t* audio_models_peek(void);

// Resolve `text` to a WakeNet model name. `text` may be an exact model name, a
// substring of it (e.g. "nihaoxiaoxin") or the wake word itself (e.g.
// "你好小鑫"). Returns NULL when no WakeNet model matches. The returned pointer
// is owned by `models`.
char* audio_models_find_by_wake_word(srmodel_list_t* models, const char* text);

// Load a packed esp-sr model image (the `srmodels.bin` produced by esp-sr's
// pack_model.py, also what the IDF build flashes into the `model` partition)
// and install it as the process-wide model list.
//
// `srmodel_load()` keeps the raw bytes referenced from the returned metadata, so
// the image has to stay alive until audio_models_release():
//   - the path variant reads the file into a private 16-byte aligned buffer
//     (PSRAM when available) and frees it on release;
//   - the obj variant copies the Python buffer into a private aligned buffer.
//     Models are loaded once, so the copy is irrelevant to streaming performance
//     and keeps the metadata independent of the object's lifetime.
//
// Both raise OSError if a model list is already installed.
srmodel_list_t* audio_models_load_from_path(mp_obj_t path_obj);
srmodel_list_t* audio_models_load_from_obj(mp_obj_t buf_obj);

// Read a voice/model data file into a new 16-byte aligned buffer (PSRAM when
// available). Used by speech.TTS(path=...). Returns the buffer and its size
// through `out_size`; free it with heap_caps_free().
void* audio_read_file_aligned(mp_obj_t path_obj, size_t* out_size);

void audio_set_model_partition(const char* partition);
const char* audio_get_model_partition(void);

// Whether speech.init() currently holds a reference to the model list.
bool audio_models_user_init(void);
void audio_models_set_user_init(bool value);

// Return a pointer to `samples` int16 values held by a Python buffer.
//
// Zero-copy path: when the object exports a writable (and 16-byte aligned)
// buffer, e.g. audio.Buffer, array('h') or bytearray, the pointer is returned
// directly and nothing is copied. Otherwise (read-only or unaligned input) the
// data is copied into `fallback`, which must hold `samples` int16 values.
const int16_t* audio_get_i16(mp_obj_t obj, size_t samples, int16_t* fallback);

// 16-byte aligned int16 scratch allocation (SDK implementations may use SIMD).
int16_t* audio_alloc_i16(size_t samples);
void audio_free_i16(int16_t* ptr);

// strdup on the MicroPython heap. Newer MicroPython releases no longer provide
// m_strdup(), so the speech bindings keep a private copy of the model name.
char* audio_strdup(const char* s);
void audio_strfree(char* s);

// audio.Buffer: a Python object owning a 16-byte aligned raw byte buffer. It
// implements the buffer protocol so it can be passed to every function that
// accepts a Python buffer, without any intermediate copy.
extern const mp_obj_type_t audio_buffer_type;
