/*
 * Shared codec helpers: audio_bytes_t, codec registration and the decoder /
 * encoder state machines used by audio.MP3, audio.OPUS and audio.Pipeline.
 *
 * Only MP3 (decode) and OPUS (decode + encode) are exposed, so the codecs are
 * registered selectively instead of with esp_audio_*_register_default().
 * Registering every codec pulls in the AAC/MP4 decoder (packetvideo), which
 * references a global `sin_table` symbol that clashes with the one defined by
 * the esp_vision imlib at link time.
 */

#include "mod_codec_common.h"

#include "py/misc.h"
#include "py/mpprint.h"
#include "py/objarray.h"

#ifndef NO_QSTR
#include "esp_audio_dec.h"
#include "esp_audio_enc.h"
#include "esp_heap_caps.h"
#include "esp_mp3_dec.h"
#include "esp_opus_dec.h"
#include "esp_opus_enc.h"
#endif

// ---------------------------------------------------------------------------
// audio_bytes_t
// ---------------------------------------------------------------------------

void audio_bytes_init(audio_bytes_t* b) {
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
}

void audio_bytes_free(audio_bytes_t* b) {
  if (b->data != NULL) {
    heap_caps_free(b->data);
  }
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
}

void audio_bytes_reset(audio_bytes_t* b) {
  b->len = 0;
}

bool audio_bytes_reserve(audio_bytes_t* b, size_t need) {
  if (need <= b->cap) {
    return true;
  }
  size_t new_cap = b->cap ? b->cap : 256;
  while (new_cap < need) {
    new_cap *= 2;
  }
  uint8_t* p = heap_caps_aligned_alloc(16, new_cap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (p == NULL) {
    return false;
  }
  if (b->data != NULL) {
    memcpy(p, b->data, b->len);
    heap_caps_free(b->data);
  }
  b->data = p;
  b->cap = new_cap;
  return true;
}

bool audio_bytes_append(audio_bytes_t* b, const void* src, size_t n) {
  if (n == 0) {
    return true;
  }
  if (!audio_bytes_reserve(b, b->len + n)) {
    return false;
  }
  memcpy(b->data + b->len, src, n);
  b->len += n;
  return true;
}

void audio_bytes_consume(audio_bytes_t* b, size_t n) {
  if (n >= b->len) {
    b->len = 0;
    return;
  }
  if (n == 0) {
    return;
  }
  memmove(b->data, b->data + n, b->len - n);
  b->len -= n;
}

// ---------------------------------------------------------------------------
// Codec registration
// ---------------------------------------------------------------------------

static bool s_mp3_dec_registered = false;
static bool s_opus_dec_registered = false;
static bool s_opus_enc_registered = false;

static void codec_ensure_dec_registered(audio_codec_kind_t kind) {
  if (kind == AUDIO_CODEC_MP3 && !s_mp3_dec_registered) {
    esp_mp3_dec_register();
    s_mp3_dec_registered = true;
  } else if (kind == AUDIO_CODEC_OPUS && !s_opus_dec_registered) {
    esp_opus_dec_register();
    s_opus_dec_registered = true;
  }
}

static void codec_ensure_enc_registered(audio_codec_kind_t kind) {
  if (kind == AUDIO_CODEC_OPUS && !s_opus_enc_registered) {
    esp_opus_enc_register();
    s_opus_enc_registered = true;
  }
}

static void codec_raise_esp_err(esp_audio_err_t err, const char* what) {
  mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("%s: %d"), what, (int)err);
}

// ---------------------------------------------------------------------------
// Decoder state
// ---------------------------------------------------------------------------

typedef struct {
  esp_audio_dec_handle_t handle;
  audio_codec_kind_t kind;
  esp_audio_dec_cfg_t cfg;
  esp_opus_dec_cfg_t opus_cfg;
  esp_audio_dec_info_t info;
  int sample_rate;
  int channels;
  audio_bytes_t leftover;  // compressed input not yet consumed
} audio_decoder_state_t;

void* audio_decoder_state_open(audio_codec_kind_t kind, int sample_rate, int channels) {
  audio_decoder_state_t* st = m_new0(audio_decoder_state_t, 1);
  audio_bytes_init(&st->leftover);
  st->kind = kind;
  st->sample_rate = sample_rate;
  st->channels = channels;
  st->handle = NULL;
  memset(&st->cfg, 0, sizeof(st->cfg));
  memset(&st->opus_cfg, 0, sizeof(st->opus_cfg));
  memset(&st->info, 0, sizeof(st->info));

  if (kind == AUDIO_CODEC_MP3) {
    st->cfg.type = ESP_AUDIO_TYPE_MP3;
    st->cfg.cfg = NULL;
    st->cfg.cfg_sz = 0;
  } else if (kind == AUDIO_CODEC_OPUS) {
    st->opus_cfg.sample_rate = sample_rate;
    st->opus_cfg.channel = channels;
    st->opus_cfg.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_INVALID;
    st->opus_cfg.self_delimited = false;
    st->opus_cfg.enable_plc = true;
    st->cfg.type = ESP_AUDIO_TYPE_OPUS;
    st->cfg.cfg = &st->opus_cfg;
    st->cfg.cfg_sz = sizeof(st->opus_cfg);
  } else {
    m_del(audio_decoder_state_t, st, 1);
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("unsupported decoder type"));
  }

  codec_ensure_dec_registered(kind);
  esp_audio_err_t ret = esp_audio_dec_open(&st->cfg, &st->handle);
  if (ret != ESP_AUDIO_ERR_OK || st->handle == NULL) {
    audio_bytes_free(&st->leftover);
    m_del(audio_decoder_state_t, st, 1);
    codec_raise_esp_err(ret, "failed to open decoder");
  }
  return st;
}

void audio_decoder_state_close(void* state) {
  audio_decoder_state_t* st = state;
  if (st == NULL) {
    return;
  }
  if (st->handle != NULL) {
    esp_audio_dec_close(st->handle);
    st->handle = NULL;
  }
  audio_bytes_free(&st->leftover);
  m_del(audio_decoder_state_t, st, 1);
}

void audio_decoder_state_info(void* state, int* sample_rate, int* channels, int* bits, int* frame_size) {
  audio_decoder_state_t* st = state;
  if (sample_rate) {
    *sample_rate = st->info.sample_rate ? (int)st->info.sample_rate : st->sample_rate;
  }
  if (channels) {
    *channels = st->info.channel ? (int)st->info.channel : st->channels;
  }
  if (bits) {
    *bits = st->info.bits_per_sample ? (int)st->info.bits_per_sample : 16;
  }
  if (frame_size) {
    *frame_size = (int)st->info.frame_size;
  }
}

// ---------------------------------------------------------------------------
// MP3 frame length helper
// ---------------------------------------------------------------------------

// Return the byte length of the MPEG Layer III frame whose header starts at `p`,
// or 0 if `p` does not begin with a valid Layer III frame header (or not enough
// bytes are available to read the 4-byte header). `esp_mp3_dec_decode` can only
// decode a *complete* frame; given a truncated one it returns FAIL and consumes
// the whole buffer, so the caller must only ever hand it whole frames.
static size_t mp3_frame_length(const uint8_t* p, size_t avail) {
  if (avail < 4) {
    return 0;
  }
  if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0) {
    return 0;
  }
  unsigned version = (p[1] >> 3) & 0x03;  // 0=2.5, 1=reserved, 2=2, 3=1
  unsigned layer = (p[1] >> 1) & 0x03;    // 0=reserved, 1=III, 2=II, 3=I
  if (version == 1 || layer != 1) {
    // Reserved version, or not Layer III (only Layer III is supported).
    return 0;
  }
  unsigned bitrate_idx = (p[2] >> 4) & 0x0F;
  unsigned sr_idx = (p[2] >> 2) & 0x03;
  unsigned padding = (p[2] >> 1) & 0x01;
  if (bitrate_idx == 0 || bitrate_idx == 15 || sr_idx == 3) {
    return 0;
  }

  static const int br_v1_l3[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
  static const int br_v2_l3[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
  static const int sr_v1[4] = {44100, 48000, 32000, 0};
  static const int sr_v2[4] = {22050, 24000, 16000, 0};
  static const int sr_v25[4] = {11025, 12000, 8000, 0};

  int bitrate_kbps = (version == 3) ? br_v1_l3[bitrate_idx] : br_v2_l3[bitrate_idx];
  int sample_rate = (version == 3) ? sr_v1[sr_idx] : ((version == 2) ? sr_v2[sr_idx] : sr_v25[sr_idx]);
  if (bitrate_kbps <= 0 || sample_rate <= 0) {
    return 0;
  }

  // MPEG1: 144 * bitrate / sample_rate ; MPEG2/2.5: 72 * bitrate / sample_rate,
  // plus one padding slot when the padding bit is set.
  unsigned coeff = (version == 3) ? 144u : 72u;
  size_t frame_len = coeff * (unsigned)bitrate_kbps * 1000u / (unsigned)sample_rate + padding;
  return frame_len;
}

bool audio_decoder_decode_block(void* state, const uint8_t* in, size_t in_len, audio_bytes_t* pcm) {
  audio_decoder_state_t* st = state;
  if (in_len != 0 && !audio_bytes_append(&st->leftover, in, in_len)) {
    return false;
  }

  size_t offset = 0;
  while (offset < st->leftover.len) {
    // The MP3 frame decoder requires one whole frame per call and fails on a
    // truncated one, so gate on the exact frame length parsed from the header.
    if (st->kind == AUDIO_CODEC_MP3) {
      size_t avail = st->leftover.len - offset;
      size_t flen = mp3_frame_length(st->leftover.data + offset, avail);
      if (flen == 0 || avail < flen) {
        // Header not complete / no whole frame buffered yet: wait for more
        // data (the residual cap below guards against corrupt streams).
        break;
      }
    }

    // Make sure there is room for the decoder to write at least one frame.
    if (!audio_bytes_reserve(pcm, pcm->len + 4096)) {
      return false;
    }
    esp_audio_dec_in_raw_t raw = {
        .buffer = st->leftover.data + offset,
        .len = (uint32_t)(st->leftover.len - offset),
        .consumed = 0,
        .frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE,
    };
    esp_audio_dec_out_frame_t frame = {
        .buffer = pcm->data + pcm->len,
        .len = (uint32_t)(pcm->cap - pcm->len),
        .needed_size = 0,
        .decoded_size = 0,
    };
    esp_audio_err_t ret = esp_audio_dec_process(st->handle, &raw, &frame);

    if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
      if (!audio_bytes_reserve(pcm, pcm->len + frame.needed_size + 16)) {
        return false;
      }
      continue;
    }
    if (ret == ESP_AUDIO_ERR_DATA_LACK) {
      // Not enough compressed data to form a whole frame yet. This is normal for
      // streaming input: every chunk usually ends mid-frame. Keep the remainder
      // in `leftover` (minus anything the decoder consumed) and wait for the
      // next chunk instead of reporting a hard decode error.
      offset += raw.consumed;
      break;
    }
    if (ret != ESP_AUDIO_ERR_OK && ret != ESP_AUDIO_ERR_CONTINUE) {
      return false;
    }

    offset += raw.consumed;
    pcm->len += frame.decoded_size;
    if (raw.consumed == 0) {
      // No input progress: stop to avoid an infinite loop.
      break;
    }
  }

  audio_bytes_consume(&st->leftover, offset);
  // Safety valve: an MP3/OPUS frame is at most ~1.5 KB, so a residual larger
  // than that means the buffered bytes can not be parsed as frames (e.g. the
  // stream is corrupt or misaligned). Bail out instead of growing forever.
  if (st->leftover.len > 16384) {
    return false;
  }
  esp_audio_dec_get_info(st->handle, &st->info);
  return true;
}

// ---------------------------------------------------------------------------
// Encoder state
// ---------------------------------------------------------------------------

typedef struct {
  esp_audio_enc_handle_t handle;
  audio_codec_kind_t kind;
  esp_audio_enc_config_t cfg;
  esp_opus_enc_config_t opus_cfg;
  esp_audio_enc_info_t info;
  int sample_rate;
  int channels;
  int bitrate;
  int in_size;
  int out_size;
  audio_bytes_t leftover;  // PCM not yet forming a whole input frame
  uint8_t* scratch;        // aligned copy for misaligned frame input
  size_t scratch_sz;
} audio_encoder_state_t;

void* audio_encoder_state_open(audio_codec_kind_t kind, int sample_rate, int channels, int bitrate, int complexity) {
  if (kind != AUDIO_CODEC_OPUS) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("only opus encoding is supported"));
  }
  if (channels < 1 || channels > 2) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("channels must be 1 or 2 with opus"));
  }

  audio_encoder_state_t* st = m_new0(audio_encoder_state_t, 1);
  audio_bytes_init(&st->leftover);
  st->kind = kind;
  st->sample_rate = sample_rate;
  st->channels = channels;
  st->bitrate = bitrate;
  st->handle = NULL;
  st->scratch = NULL;
  st->scratch_sz = 0;
  memset(&st->cfg, 0, sizeof(st->cfg));
  memset(&st->opus_cfg, 0, sizeof(st->opus_cfg));
  memset(&st->info, 0, sizeof(st->info));

  esp_opus_enc_config_t opus_default = ESP_OPUS_ENC_CONFIG_DEFAULT();
  opus_default.sample_rate = sample_rate;
  opus_default.channel = channels;
  opus_default.bits_per_sample = 16;
  opus_default.bitrate = bitrate;
  opus_default.complexity = complexity;
  st->opus_cfg = opus_default;

  st->cfg.type = ESP_AUDIO_TYPE_OPUS;
  st->cfg.cfg = &st->opus_cfg;
  st->cfg.cfg_sz = sizeof(st->opus_cfg);

  codec_ensure_enc_registered(kind);
  esp_audio_err_t ret = esp_audio_enc_open(&st->cfg, &st->handle);
  if (ret != ESP_AUDIO_ERR_OK || st->handle == NULL) {
    audio_bytes_free(&st->leftover);
    m_del(audio_encoder_state_t, st, 1);
    codec_raise_esp_err(ret, "failed to open encoder");
  }

  esp_audio_enc_get_frame_size(st->handle, &st->in_size, &st->out_size);
  if (st->in_size <= 0 || st->out_size <= 0) {
    esp_audio_enc_close(st->handle);
    audio_bytes_free(&st->leftover);
    m_del(audio_encoder_state_t, st, 1);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("encoder reported an invalid frame size"));
  }
  return st;
}

void audio_encoder_state_close(void* state) {
  audio_encoder_state_t* st = state;
  if (st == NULL) {
    return;
  }
  if (st->handle != NULL) {
    esp_audio_enc_close(st->handle);
    st->handle = NULL;
  }
  audio_bytes_free(&st->leftover);
  if (st->scratch != NULL) {
    heap_caps_free(st->scratch);
  }
  m_del(audio_encoder_state_t, st, 1);
}

void audio_encoder_state_frame_info(void* state, int* in_size, int* out_size) {
  audio_encoder_state_t* st = state;
  if (in_size) {
    *in_size = st->in_size;
  }
  if (out_size) {
    *out_size = st->out_size;
  }
}

void audio_encoder_state_attrs(void* state, int* sample_rate, int* channels, int* bitrate) {
  audio_encoder_state_t* st = state;
  if (sample_rate) {
    *sample_rate = st->sample_rate;
  }
  if (channels) {
    *channels = st->channels;
  }
  if (bitrate) {
    *bitrate = st->bitrate;
  }
}

bool audio_encoder_encode_block(void* state, const uint8_t* in, size_t in_len, audio_bytes_t* out) {
  audio_encoder_state_t* st = state;
  if (in_len != 0 && !audio_bytes_append(&st->leftover, in, in_len)) {
    return false;
  }

  const size_t frame_in = (size_t)st->in_size;
  size_t offset = 0;
  while (st->leftover.len - offset >= frame_in) {
    const uint8_t* p = st->leftover.data + offset;
    uint8_t* in_ptr = (uint8_t*)p;
    if (((uintptr_t)p & 15u) != 0) {
      if (st->scratch_sz < frame_in) {
        if (st->scratch != NULL) {
          heap_caps_free(st->scratch);
        }
        st->scratch = heap_caps_aligned_alloc(16, frame_in, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (st->scratch == NULL) {
          st->scratch_sz = 0;
          return false;
        }
        st->scratch_sz = frame_in;
      }
      memcpy(st->scratch, p, frame_in);
      in_ptr = st->scratch;
    }

    if (!audio_bytes_reserve(out, out->len + (size_t)st->out_size + 32)) {
      return false;
    }
    esp_audio_enc_in_frame_t in_frame = {
        .buffer = in_ptr,
        .len = (uint32_t)frame_in,
    };
    esp_audio_enc_out_frame_t out_frame = {
        .buffer = out->data + out->len,
        .len = (uint32_t)(out->cap - out->len),
        .encoded_bytes = 0,
        .pts = 0,
    };
    esp_audio_err_t ret = esp_audio_enc_process(st->handle, &in_frame, &out_frame);
    if (ret != ESP_AUDIO_ERR_OK) {
      return false;
    }
    out->len += out_frame.encoded_bytes;
    offset += frame_in;
  }

  audio_bytes_consume(&st->leftover, offset);
  return true;
}

// ---------------------------------------------------------------------------
// Codec vtable helpers
// ---------------------------------------------------------------------------

void audio_codec_init(audio_codec_t* codec, audio_codec_kind_t kind, int sample_rate, int channels, int bitrate, int complexity, bool want_encode) {
  codec->state = NULL;
  codec->enc_state = NULL;
  codec->is_decoder = false;
  codec->decode_block = NULL;
  codec->encode_block = NULL;
  codec->state = audio_decoder_state_open(kind, sample_rate, channels);
  codec->is_decoder = true;
  codec->decode_block = audio_decoder_decode_block;
  codec->encode_block = NULL;
  if (want_encode) {
    if (kind != AUDIO_CODEC_OPUS) {
      mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("only opus encoding is supported"));
    }
    codec->enc_state = audio_encoder_state_open(kind, sample_rate, channels, bitrate, complexity);
    codec->encode_block = audio_encoder_encode_block;
  }
}

void audio_codec_deinit(audio_codec_t* codec) {
  if (codec->state != NULL) {
    audio_decoder_state_close(codec->state);
    codec->state = NULL;
  }
  if (codec->enc_state != NULL) {
    audio_encoder_state_close(codec->enc_state);
    codec->enc_state = NULL;
  }
  codec->decode_block = NULL;
  codec->encode_block = NULL;
}

audio_codec_t* audio_codec_cast(mp_obj_t obj) {
  const mp_obj_type_t* type = mp_obj_get_type(obj);
  if (type == &audio_mp3_type || type == &audio_opus_type) {
    return (audio_codec_t*)MP_OBJ_TO_PTR(obj);
  }
  return NULL;
}

// ---------------------------------------------------------------------------
// One-shot decode() / encode()
// ---------------------------------------------------------------------------

mp_obj_t audio_codec_decode_once(audio_codec_t* codec, mp_obj_t buf_obj, mp_obj_t out_obj) {
  if (codec->state == NULL || codec->decode_block == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("decoder is not initialised"));
  }
  mp_buffer_info_t bufinfo;
  mp_get_buffer_raise(buf_obj, &bufinfo, MP_BUFFER_READ);

  audio_bytes_t pcm;
  audio_bytes_init(&pcm);
  if (!codec->decode_block(codec->state, (const uint8_t*)bufinfo.buf, bufinfo.len, &pcm)) {
    audio_bytes_free(&pcm);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("decode failed"));
  }

  if (out_obj != mp_const_none) {
    mp_buffer_info_t out_info;
    mp_get_buffer_raise(out_obj, &out_info, MP_BUFFER_WRITE);
    if (out_info.len < pcm.len) {
      size_t need = pcm.len;
      audio_bytes_free(&pcm);
      mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("out buffer too small: need %u bytes"), (unsigned)need);
    }
    memcpy(out_info.buf, pcm.data, pcm.len);
    audio_bytes_free(&pcm);
    return mp_const_none;
  }

  mp_obj_t result = mp_obj_new_bytes((const byte*)pcm.data, pcm.len);
  audio_bytes_free(&pcm);
  return result;
}

mp_obj_t audio_codec_encode_once(void* enc_state, mp_obj_t buf_obj, mp_obj_t out_obj) {
  if (enc_state == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("encoder is not initialised"));
  }
  mp_buffer_info_t bufinfo;
  mp_get_buffer_raise(buf_obj, &bufinfo, MP_BUFFER_READ);

  audio_bytes_t out;
  audio_bytes_init(&out);
  if (!audio_encoder_encode_block(enc_state, (const uint8_t*)bufinfo.buf, bufinfo.len, &out)) {
    audio_bytes_free(&out);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("encode failed"));
  }

  if (out_obj != mp_const_none) {
    mp_buffer_info_t out_info;
    mp_get_buffer_raise(out_obj, &out_info, MP_BUFFER_WRITE);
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
