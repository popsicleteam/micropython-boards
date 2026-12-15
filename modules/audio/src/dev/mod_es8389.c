/*
 * es8389.ES8389: ES8389 codec driver built on top of esp_codec_dev.
 *
 * The MicroPython binding owns the I2S channels (created with the IDF 5.x
 * driver) and hands the raw handles to esp_codec_dev, so audio data goes
 * straight from the Python buffer to the I2S DMA and back (zero copy).
 *
 * The register control path goes through the caller's machine.I2C object: the
 * default esp_codec_dev I2C control interface needs an i2c_master_bus_handle_t
 * which MicroPython does not expose, and opening a second bus on the same pins
 * would conflict with machine.I2C.
 */

#include <stdlib.h>

#include "mod_audio.h"
#include "py/misc.h"
#include "py/mpprint.h"

#ifndef NO_QSTR
#include "audio_codec_ctrl_if.h"
#include "audio_codec_gpio_if.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "es8389_codec.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#endif

// Values exposed by the `es8389` module as CODEC_MODE_*.
#define ES_MODE_IN ESP_CODEC_DEV_WORK_MODE_ADC
#define ES_MODE_OUT ESP_CODEC_DEV_WORK_MODE_DAC
#define ES_MODE_IN_OUT ESP_CODEC_DEV_WORK_MODE_BOTH

typedef struct _es8389_ctrl_t {
  audio_codec_ctrl_if_t base;
  bool is_open;
  uint8_t addr;  // 8-bit I2C address, as esp_codec_dev expects
  uint8_t port;
  mp_obj_t i2c;  // machine.I2C / machine.SoftI2C
} es8389_ctrl_t;

typedef struct _audio_es8389_obj_t {
  mp_obj_base_t base;
  mp_obj_t i2c_obj;
  uint8_t addr;  // 7-bit
  uint8_t i2c_port;
  int i2s_port;
  i2s_chan_handle_t tx;
  i2s_chan_handle_t rx;
  int mode;
  int bits;
  int channels;
  int sample_rate;
  int mclk_multiple;
  int dma_desc_num;
  int dma_frame_num;
  int frame_size;  // int16 samples per channel in one DMA chunk
  int8_t pa_pin;
  bool pa_reverted;
  bool use_mclk;
  bool master_mode;
  bool no_dac_ref;
  bool digital_mic;
  bool invert_mclk;
  bool invert_sclk;
  es8389_ctrl_t* ctrl;
  const audio_codec_data_if_t* data_if;
  const audio_codec_gpio_if_t* gpio_if;
  const audio_codec_if_t* codec_if;
  esp_codec_dev_handle_t dev;
} audio_es8389_obj_t;

static void es8389_raise_err(int ret, const char* what) {
  if (ret == ESP_CODEC_DEV_OK) {
    return;
  }
  mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("%s failed (0x%03x)"), what, (unsigned)ret);
}

// ---------------------------------------------------------------------------
// Custom audio_codec_ctrl_if_t: forwards register accesses to machine.I2C
// ---------------------------------------------------------------------------

static int ctrl_open(const audio_codec_ctrl_if_t* ctrl, void* cfg, int cfg_size) {
  es8389_ctrl_t* self = (es8389_ctrl_t*)ctrl;
  if (self == NULL) {
    return ESP_CODEC_DEV_INVALID_ARG;
  }
  self->is_open = true;
  return ESP_CODEC_DEV_OK;
}

static bool ctrl_is_open(const audio_codec_ctrl_if_t* ctrl) {
  es8389_ctrl_t* self = (es8389_ctrl_t*)ctrl;
  return self != NULL && self->is_open;
}

static int ctrl_get_info(const audio_codec_ctrl_if_t* ctrl, audio_codec_ctrl_info_t* info) {
  es8389_ctrl_t* self = (es8389_ctrl_t*)ctrl;
  if (self == NULL || info == NULL) {
    return ESP_CODEC_DEV_INVALID_ARG;
  }
  info->type = AUDIO_CODEC_CTRL_I2C;
  info->i2c.addr = self->addr;
  info->i2c.port = self->port;
  return ESP_CODEC_DEV_OK;
}

static int ctrl_close(const audio_codec_ctrl_if_t* ctrl) {
  es8389_ctrl_t* self = (es8389_ctrl_t*)ctrl;
  if (self == NULL) {
    return ESP_CODEC_DEV_INVALID_ARG;
  }
  self->is_open = false;
  return ESP_CODEC_DEV_OK;
}

static int ctrl_write_reg(const audio_codec_ctrl_if_t* ctrl, int reg, int reg_len, void* data, int data_len) {
  es8389_ctrl_t* self = (es8389_ctrl_t*)ctrl;
  if (self == NULL || !self->is_open || data == NULL || data_len <= 0) {
    return ESP_CODEC_DEV_INVALID_ARG;
  }
  if (reg_len != 1) {
    // The ES8389 register space is 8-bit wide.
    return ESP_CODEC_DEV_NOT_SUPPORT;
  }

  mp_obj_t dest[5];
  nlr_buf_t nlr;
  if (nlr_push(&nlr) == 0) {
    mp_load_method(self->i2c, MP_QSTR_writeto_mem, dest);
    dest[2] = mp_obj_new_int(self->addr >> 1);
    dest[3] = mp_obj_new_int(reg);
    dest[4] = mp_obj_new_bytes((const byte*)data, data_len);
    mp_call_method_n_kw(3, 0, dest);
    nlr_pop();
    return ESP_CODEC_DEV_OK;
  }
  return ESP_CODEC_DEV_WRITE_FAIL;
}

static int ctrl_read_reg(const audio_codec_ctrl_if_t* ctrl, int reg, int reg_len, void* data, int data_len) {
  es8389_ctrl_t* self = (es8389_ctrl_t*)ctrl;
  if (self == NULL || !self->is_open || data == NULL || data_len <= 0) {
    return ESP_CODEC_DEV_INVALID_ARG;
  }
  if (reg_len != 1) {
    return ESP_CODEC_DEV_NOT_SUPPORT;
  }

  mp_obj_t dest[5];
  nlr_buf_t nlr;
  if (nlr_push(&nlr) == 0) {
    mp_load_method(self->i2c, MP_QSTR_readfrom_mem, dest);
    dest[2] = mp_obj_new_int(self->addr >> 1);
    dest[3] = mp_obj_new_int(reg);
    dest[4] = mp_obj_new_int(data_len);
    mp_obj_t result = mp_call_method_n_kw(3, 0, dest);

    mp_buffer_info_t bufinfo;
    if (!mp_get_buffer(result, &bufinfo, MP_BUFFER_READ) || bufinfo.len < (size_t)data_len) {
      nlr_pop();
      return ESP_CODEC_DEV_READ_FAIL;
    }
    memcpy(data, bufinfo.buf, data_len);
    nlr_pop();
    return ESP_CODEC_DEV_OK;
  }
  return ESP_CODEC_DEV_READ_FAIL;
}

static es8389_ctrl_t* ctrl_new(mp_obj_t i2c, uint8_t addr7, uint8_t port) {
  es8389_ctrl_t* self = (es8389_ctrl_t*)calloc(1, sizeof(es8389_ctrl_t));
  if (self == NULL) {
    return NULL;
  }
  self->base.open = ctrl_open;
  self->base.is_open = ctrl_is_open;
  self->base.read_reg = ctrl_read_reg;
  self->base.write_reg = ctrl_write_reg;
  self->base.get_info = ctrl_get_info;
  self->base.close = ctrl_close;
  self->is_open = true;
  self->addr = (uint8_t)(addr7 << 1);
  self->port = port;
  self->i2c = i2c;
  return self;
}

// ---------------------------------------------------------------------------
// I2S + esp_codec_dev setup
// ---------------------------------------------------------------------------

static i2s_data_bit_width_t es8389_i2s_bit_width(int bits) {
  switch (bits) {
    case 8:
      return I2S_DATA_BIT_WIDTH_8BIT;
    case 24:
      return I2S_DATA_BIT_WIDTH_24BIT;
    case 32:
      return I2S_DATA_BIT_WIDTH_32BIT;
    default:
      return I2S_DATA_BIT_WIDTH_16BIT;
  }
}

static esp_codec_dev_type_t es8389_dev_type(int mode) {
  switch (mode) {
    case ES_MODE_IN:
      return ESP_CODEC_DEV_TYPE_IN;
    case ES_MODE_OUT:
      return ESP_CODEC_DEV_TYPE_OUT;
    default:
      return ESP_CODEC_DEV_TYPE_IN_OUT;
  }
}

static esp_codec_dec_work_mode_t es8389_work_mode(int mode) {
  switch (mode) {
    case ES_MODE_IN:
      return ESP_CODEC_DEV_WORK_MODE_ADC;
    case ES_MODE_OUT:
      return ESP_CODEC_DEV_WORK_MODE_DAC;
    default:
      return ESP_CODEC_DEV_WORK_MODE_BOTH;
  }
}

static void es8389_i2s_release(audio_es8389_obj_t* self) {
  if (self->tx != NULL) {
    i2s_channel_disable(self->tx);
    i2s_del_channel(self->tx);
    self->tx = NULL;
  }
  if (self->rx != NULL) {
    i2s_channel_disable(self->rx);
    i2s_del_channel(self->rx);
    self->rx = NULL;
  }
}

static esp_err_t es8389_i2s_open(audio_es8389_obj_t* self, int sck, int ws, int dout, int din, int mclk) {
  bool want_tx = self->mode != ES_MODE_IN;
  bool want_rx = self->mode != ES_MODE_OUT;

  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG((i2s_port_t)self->i2s_port, I2S_ROLE_MASTER);
  chan_cfg.dma_desc_num = (uint32_t)self->dma_desc_num;
  chan_cfg.dma_frame_num = (uint32_t)self->dma_frame_num;
  // The TX DMA ring keeps transmitting its descriptors after the queue runs dry,
  // so the last buffers written are looped forever: a finished playback repeats
  // its tail (one DMA ring, 6x240 frames = 90 ms at 16 kHz) instead of falling
  // silent, which is audible as the last syllable of a TTS sentence stuttering on
  // and on. auto_clear zeroes each descriptor as soon as it has been sent, so an
  // idle channel sends zeros (silence) and the real audio is never cut short.
  chan_cfg.auto_clear_after_cb = true;

  esp_err_t err = i2s_new_channel(&chan_cfg, want_tx ? &self->tx : NULL, want_rx ? &self->rx : NULL);
  if (err != ESP_OK) {
    return err;
  }

  bool use_mclk_pin = mclk >= 0 && self->use_mclk;
  i2s_std_config_t std_cfg = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG((uint32_t)self->sample_rate),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(es8389_i2s_bit_width(self->bits), I2S_SLOT_MODE_STEREO),
      .gpio_cfg =
          {
              .mclk = use_mclk_pin ? (gpio_num_t)mclk : I2S_GPIO_UNUSED,
              .bclk = (gpio_num_t)sck,
              .ws = (gpio_num_t)ws,
              .dout = want_tx ? (gpio_num_t)dout : I2S_GPIO_UNUSED,
              .din = want_rx ? (gpio_num_t)din : I2S_GPIO_UNUSED,
              .invert_flags =
                  {
                      .mclk_inv = self->invert_mclk,
                      .bclk_inv = self->invert_sclk,
                      .ws_inv = false,
                  },
          },
  };
  std_cfg.clk_cfg.mclk_multiple = (i2s_mclk_multiple_t)self->mclk_multiple;

  if (self->tx != NULL) {
    err = i2s_channel_init_std_mode(self->tx, &std_cfg);
    if (err != ESP_OK) {
      return err;
    }
  }
  if (self->rx != NULL) {
    err = i2s_channel_init_std_mode(self->rx, &std_cfg);
    if (err != ESP_OK) {
      return err;
    }
  }
  return ESP_OK;
}

static int es8389_open_dev(audio_es8389_obj_t* self) {
  esp_codec_dev_sample_info_t fs = {
      .bits_per_sample = (uint8_t)self->bits,
      .channel = (uint8_t)self->channels,
      .channel_mask = 0,
      .sample_rate = (uint32_t)self->sample_rate,
      .mclk_multiple = self->mclk_multiple,
  };
  return esp_codec_dev_open(self->dev, &fs);
}

static void es8389_release(audio_es8389_obj_t* self) {
  if (self->dev != NULL) {
    esp_codec_dev_delete(self->dev);
    self->dev = NULL;
  }
  if (self->codec_if != NULL) {
    audio_codec_delete_codec_if(self->codec_if);
    self->codec_if = NULL;
  }
  if (self->data_if != NULL) {
    audio_codec_delete_data_if(self->data_if);
    self->data_if = NULL;
  }
  if (self->gpio_if != NULL) {
    audio_codec_delete_gpio_if(self->gpio_if);
    self->gpio_if = NULL;
  }
  if (self->ctrl != NULL) {
    audio_codec_delete_ctrl_if(&self->ctrl->base);
    self->ctrl = NULL;
  }
  es8389_i2s_release(self);
  self->i2c_obj = MP_OBJ_NULL;
}

static void es8389_ensure_live(audio_es8389_obj_t* self) {
  if (self->dev == NULL) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("ES8389 is not initialised"));
  }
}

// Pin arguments accept either a raw GPIO number or a machine.Pin instance.
// machine_pin_get_id() is declared by the port in mphalport.h (pulled in by
// mod_audio.h) and raises ValueError for anything that is not a Pin.
static int es8389_obj_pin(const mp_obj_t obj, const char* name) {
  if (obj == mp_const_none) {
    mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("%s is required"), name);
  }
  if (mp_obj_is_int(obj)) {
    return mp_obj_get_int(obj);
  }
  return (int)machine_pin_get_id(obj);
}

// ---------------------------------------------------------------------------
// Constructor
// ---------------------------------------------------------------------------

static mp_obj_t es8389_make_new(const mp_obj_type_t* type, size_t n_args, size_t n_kw, const mp_obj_t* all_args) {
  enum {
    ARG_i2c,
    ARG_addr,
    ARG_i2c_port,
    ARG_i2s_port,
    ARG_sck,
    ARG_ws,
    ARG_dout,
    ARG_din,
    ARG_mclk,
    ARG_sample_rate,
    ARG_bits,
    ARG_channels,
    ARG_mode,
    ARG_pa_pin,
    ARG_pa_reverted,
    ARG_use_mclk,
    ARG_mclk_multiple,
    ARG_master_mode,
    ARG_no_dac_ref,
    ARG_digital_mic,
    ARG_invert_mclk,
    ARG_invert_sclk,
    ARG_dma_desc_num,
    ARG_dma_frame_num,
    ARG_probe,
  };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_i2c, MP_ARG_OBJ | MP_ARG_REQUIRED, {.u_obj = mp_const_none}},
      {MP_QSTR_addr, MP_ARG_INT, {.u_int = 0x10}},
      {MP_QSTR_i2c_port, MP_ARG_INT, {.u_int = 0}},
      {MP_QSTR_i2s_port, MP_ARG_INT, {.u_int = 0}},
      {MP_QSTR_sck, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_ws, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_dout, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_din, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_mclk, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_sample_rate, MP_ARG_INT, {.u_int = 16000}},
      {MP_QSTR_bits, MP_ARG_INT, {.u_int = 16}},
      {MP_QSTR_channels, MP_ARG_INT, {.u_int = 1}},
      {MP_QSTR_mode, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_pa_pin, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_pa_reverted, MP_ARG_BOOL, {.u_bool = false}},
      {MP_QSTR_use_mclk, MP_ARG_OBJ, {.u_obj = mp_const_none}},
      {MP_QSTR_mclk_multiple, MP_ARG_INT, {.u_int = 256}},
      {MP_QSTR_master_mode, MP_ARG_BOOL, {.u_bool = false}},
      {MP_QSTR_no_dac_ref, MP_ARG_BOOL, {.u_bool = false}},
      {MP_QSTR_digital_mic, MP_ARG_BOOL, {.u_bool = false}},
      {MP_QSTR_invert_mclk, MP_ARG_BOOL, {.u_bool = false}},
      {MP_QSTR_invert_sclk, MP_ARG_BOOL, {.u_bool = false}},
      {MP_QSTR_dma_desc_num, MP_ARG_INT, {.u_int = 6}},
      {MP_QSTR_dma_frame_num, MP_ARG_INT, {.u_int = 240}},
      {MP_QSTR_probe, MP_ARG_BOOL, {.u_bool = true}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  int addr = args[ARG_addr].u_int;
  if (addr < 0 || addr > 0x7F) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("addr must be a 7-bit I2C address"));
  }
  int i2c_port = args[ARG_i2c_port].u_int;
  if (i2c_port < 0 || i2c_port > 0xFF) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("i2c_port out of range"));
  }
  int i2s_port = args[ARG_i2s_port].u_int;
  if (!(i2s_port == I2S_NUM_AUTO || i2s_port >= 0)) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("i2s_port out of range"));
  }
  int bits = args[ARG_bits].u_int;
  if (bits != 8 && bits != 16 && bits != 24 && bits != 32) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("bits must be 8, 16, 24 or 32"));
  }
  int channels = args[ARG_channels].u_int;
  if (channels < 1 || channels > 2) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("channels must be 1 or 2"));
  }
  int sample_rate = args[ARG_sample_rate].u_int;
  if (sample_rate <= 0) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("sample_rate must be > 0"));
  }
  int mclk_multiple = args[ARG_mclk_multiple].u_int;
  if (mclk_multiple != 128 && mclk_multiple != 256 && mclk_multiple != 384 && mclk_multiple != 512 && mclk_multiple != 768 && mclk_multiple != 1024) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("mclk_multiple must be 128, 256, 384, 512, 768 or 1024"));
  }
  int dma_desc_num = args[ARG_dma_desc_num].u_int;
  int dma_frame_num = args[ARG_dma_frame_num].u_int;
  if (dma_desc_num < 2 || dma_frame_num < 8) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("dma_desc_num must be >= 2 and dma_frame_num >= 8"));
  }

  bool has_dout = args[ARG_dout].u_obj != mp_const_none;
  bool has_din = args[ARG_din].u_obj != mp_const_none;

  int mode;
  if (args[ARG_mode].u_obj == mp_const_none) {
    if (has_dout && has_din) {
      mode = ES_MODE_IN_OUT;
    } else if (has_dout) {
      mode = ES_MODE_OUT;
    } else if (has_din) {
      mode = ES_MODE_IN;
    } else {
      mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("dout and/or din must be given"));
    }
  } else {
    mode = mp_obj_get_int(args[ARG_mode].u_obj);
    if (mode != ES_MODE_IN && mode != ES_MODE_OUT && mode != ES_MODE_IN_OUT) {
      mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("mode must be CODEC_MODE_IN, OUT or IN_OUT"));
    }
  }
  if ((mode != ES_MODE_IN) && !has_dout) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("dout is required for output"));
  }
  if ((mode != ES_MODE_OUT) && !has_din) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("din is required for input"));
  }

  int sck = es8389_obj_pin(args[ARG_sck].u_obj, "sck");
  int ws = es8389_obj_pin(args[ARG_ws].u_obj, "ws");
  int dout = has_dout ? es8389_obj_pin(args[ARG_dout].u_obj, "dout") : -1;
  int din = has_din ? es8389_obj_pin(args[ARG_din].u_obj, "din") : -1;
  int mclk = (args[ARG_mclk].u_obj == mp_const_none) ? -1 : es8389_obj_pin(args[ARG_mclk].u_obj, "mclk");

  int8_t pa_pin = -1;
  if (args[ARG_pa_pin].u_obj != mp_const_none) {
    int pin = es8389_obj_pin(args[ARG_pa_pin].u_obj, "pa_pin");
    if (pin < 0 || pin > 127) {
      mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("pa_pin out of range"));
    }
    pa_pin = (int8_t)pin;
  }

  bool use_mclk = (args[ARG_use_mclk].u_obj == mp_const_none) ? (mclk >= 0) : mp_obj_is_true(args[ARG_use_mclk].u_obj);

  // Probe before allocating anything: a wrong address or a missing codec then
  // fails with the I2C error and leaves no resources behind.
  if (args[ARG_probe].u_bool) {
    mp_obj_t dest[5];
    mp_load_method(args[ARG_i2c].u_obj, MP_QSTR_readfrom_mem, dest);
    dest[2] = mp_obj_new_int(addr);
    dest[3] = mp_obj_new_int(0x00);
    dest[4] = mp_obj_new_int(1);
    mp_call_method_n_kw(3, 0, dest);
  }

  audio_es8389_obj_t* self = mp_obj_malloc_with_finaliser(audio_es8389_obj_t, type);
  self->i2c_obj = args[ARG_i2c].u_obj;
  self->addr = (uint8_t)addr;
  self->i2c_port = (uint8_t)i2c_port;
  self->i2s_port = i2s_port;
  self->tx = NULL;
  self->rx = NULL;
  self->mode = mode;
  self->bits = bits;
  self->channels = channels;
  self->sample_rate = sample_rate;
  self->mclk_multiple = mclk_multiple;
  self->dma_desc_num = dma_desc_num;
  self->dma_frame_num = dma_frame_num;
  self->frame_size = dma_frame_num;
  self->pa_pin = pa_pin;
  self->pa_reverted = args[ARG_pa_reverted].u_bool;
  self->use_mclk = use_mclk;
  self->master_mode = args[ARG_master_mode].u_bool;
  self->no_dac_ref = args[ARG_no_dac_ref].u_bool;
  self->digital_mic = args[ARG_digital_mic].u_bool;
  self->invert_mclk = args[ARG_invert_mclk].u_bool;
  self->invert_sclk = args[ARG_invert_sclk].u_bool;
  self->ctrl = NULL;
  self->data_if = NULL;
  self->gpio_if = NULL;
  self->codec_if = NULL;
  self->dev = NULL;

  self->ctrl = ctrl_new(self->i2c_obj, self->addr, self->i2c_port);
  if (self->ctrl == NULL) {
    es8389_release(self);
    mp_raise_msg(&mp_type_MemoryError, MP_ERROR_TEXT("out of memory"));
  }

  esp_err_t err = es8389_i2s_open(self, sck, ws, dout, din, mclk);
  if (err != ESP_OK) {
    es8389_release(self);
    audio_raise_esp_err(err, "i2s channel init");
  }

  audio_codec_i2s_cfg_t i2s_cfg = {
      .port = (uint8_t)self->i2s_port,
      .rx_handle = self->rx,
      .tx_handle = self->tx,
      .clk_src = 0,
  };
  self->data_if = audio_codec_new_i2s_data(&i2s_cfg);
  if (self->data_if == NULL) {
    es8389_release(self);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("failed to create the I2S data interface"));
  }

  if (self->pa_pin >= 0) {
    self->gpio_if = audio_codec_new_gpio();
    if (self->gpio_if == NULL) {
      es8389_release(self);
      mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("failed to create the GPIO interface"));
    }
  }

  es8389_codec_cfg_t codec_cfg = {
      .ctrl_if = &self->ctrl->base,
      .gpio_if = self->gpio_if,
      .codec_mode = es8389_work_mode(self->mode),
      .pa_pin = self->pa_pin,
      .pa_reverted = self->pa_reverted,
      .master_mode = self->master_mode,
      .use_mclk = self->use_mclk,
      .digital_mic = self->digital_mic,
      .invert_mclk = self->invert_mclk,
      .invert_sclk = self->invert_sclk,
      .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f, .pa_gain = 0.0f},
      .no_dac_ref = self->no_dac_ref,
      .mclk_div = (uint16_t)self->mclk_multiple,
  };
  self->codec_if = es8389_codec_new(&codec_cfg);
  if (self->codec_if == NULL) {
    es8389_release(self);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("failed to initialise the ES8389 codec"));
  }

  esp_codec_dev_cfg_t dev_cfg = {
      .dev_type = es8389_dev_type(self->mode),
      .codec_if = self->codec_if,
      .data_if = self->data_if,
  };
  self->dev = esp_codec_dev_new(&dev_cfg);
  if (self->dev == NULL) {
    es8389_release(self);
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("failed to create the codec device"));
  }

  int ret = es8389_open_dev(self);
  if (ret != ESP_CODEC_DEV_OK) {
    es8389_release(self);
    es8389_raise_err(ret, "esp_codec_dev_open");
  }

  return MP_OBJ_FROM_PTR(self);
}

// ---------------------------------------------------------------------------
// Python API
// ---------------------------------------------------------------------------

static mp_obj_t es8389_deinit(mp_obj_t self_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_release(self);
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(es8389_deinit_obj, es8389_deinit);

static void es8389_ensure_input(audio_es8389_obj_t* self) {
  es8389_ensure_live(self);
  if (self->mode == ES_MODE_OUT) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("codec is not opened for input"));
  }
}

static void es8389_ensure_output(audio_es8389_obj_t* self) {
  es8389_ensure_live(self);
  if (self->mode == ES_MODE_IN) {
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("codec is not opened for output"));
  }
}

static mp_obj_t es8389_readinto(mp_obj_t self_in, mp_obj_t buf_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_input(self);

  mp_buffer_info_t bufinfo;
  mp_get_buffer_raise(buf_in, &bufinfo, MP_BUFFER_WRITE);
  int len = (int)bufinfo.len;
  len -= len % (int)sizeof(int16_t);
  if (len <= 0) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("buffer too small"));
  }

  // The caller's buffer is handed to I2S as-is: no intermediate copy.
  es8389_raise_err(esp_codec_dev_read(self->dev, bufinfo.buf, len), "esp_codec_dev_read");
  return mp_obj_new_int(len);
}
static MP_DEFINE_CONST_FUN_OBJ_2(es8389_readinto_obj, es8389_readinto);

static mp_obj_t es8389_write(mp_obj_t self_in, mp_obj_t buf_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_output(self);

  mp_buffer_info_t bufinfo;
  if (!mp_get_buffer(buf_in, &bufinfo, MP_BUFFER_READ | MP_BUFFER_WRITE)) {
    mp_get_buffer_raise(buf_in, &bufinfo, MP_BUFFER_READ);
  }
  int len = (int)bufinfo.len;
  len -= len % (int)sizeof(int16_t);
  if (len <= 0) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("buffer too small"));
  }

  // Written straight from the Python buffer, no intermediate copy.
  es8389_raise_err(esp_codec_dev_write(self->dev, bufinfo.buf, len), "esp_codec_dev_write");
  return mp_obj_new_int(len);
}
static MP_DEFINE_CONST_FUN_OBJ_2(es8389_write_obj, es8389_write);

static mp_obj_t es8389_close(mp_obj_t self_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_live(self);
  es8389_raise_err(esp_codec_dev_close(self->dev), "esp_codec_dev_close");
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(es8389_close_obj, es8389_close);

static mp_obj_t es8389_reopen(size_t n_args, const mp_obj_t* pos_args, mp_map_t* kw_args) {
  enum { ARG_sample_rate, ARG_bits, ARG_channels, ARG_mclk_multiple };
  static const mp_arg_t allowed_args[] = {
      {MP_QSTR_sample_rate, MP_ARG_INT, {.u_int = 0}},
      {MP_QSTR_bits, MP_ARG_INT, {.u_int = 0}},
      {MP_QSTR_channels, MP_ARG_INT, {.u_int = 0}},
      {MP_QSTR_mclk_multiple, MP_ARG_INT, {.u_int = 0}},
  };
  mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
  mp_arg_parse_all(n_args - 1, pos_args + 1, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(pos_args[0]);
  es8389_ensure_live(self);

  int sample_rate = args[ARG_sample_rate].u_int;
  int bits = args[ARG_bits].u_int;
  int channels = args[ARG_channels].u_int;
  int mclk_multiple = args[ARG_mclk_multiple].u_int;

  if (sample_rate < 0) {
    mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("sample_rate must be > 0"));
  }
  if (sample_rate != 0) {
    self->sample_rate = sample_rate;
  }
  if (bits != 0) {
    if (bits != 8 && bits != 16 && bits != 24 && bits != 32) {
      mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("bits must be 8, 16, 24 or 32"));
    }
    self->bits = bits;
  }
  if (channels != 0) {
    if (channels < 1 || channels > 2) {
      mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("channels must be 1 or 2"));
    }
    self->channels = channels;
  }
  if (mclk_multiple != 0) {
    if (mclk_multiple != 128 && mclk_multiple != 256 && mclk_multiple != 384 && mclk_multiple != 512 && mclk_multiple != 768 &&
        mclk_multiple != 1024) {
      mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("mclk_multiple must be 128, 256, 384, 512, 768 or 1024"));
    }
    self->mclk_multiple = mclk_multiple;
  }

  esp_codec_dev_close(self->dev);
  es8389_raise_err(es8389_open_dev(self), "esp_codec_dev_open");
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(es8389_reopen_obj, 1, es8389_reopen);

static mp_obj_t es8389_set_out_vol(mp_obj_t self_in, mp_obj_t vol_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_output(self);
  es8389_raise_err(esp_codec_dev_set_out_vol(self->dev, mp_obj_get_int(vol_in)), "esp_codec_dev_set_out_vol");
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(es8389_set_out_vol_obj, es8389_set_out_vol);

static mp_obj_t es8389_get_out_vol(mp_obj_t self_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_output(self);
  int vol = 0;
  es8389_raise_err(esp_codec_dev_get_out_vol(self->dev, &vol), "esp_codec_dev_get_out_vol");
  return mp_obj_new_int(vol);
}
static MP_DEFINE_CONST_FUN_OBJ_1(es8389_get_out_vol_obj, es8389_get_out_vol);

static mp_obj_t es8389_set_out_mute(mp_obj_t self_in, mp_obj_t mute_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_output(self);
  es8389_raise_err(esp_codec_dev_set_out_mute(self->dev, mp_obj_is_true(mute_in)), "esp_codec_dev_set_out_mute");
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(es8389_set_out_mute_obj, es8389_set_out_mute);

static mp_obj_t es8389_set_in_gain(mp_obj_t self_in, mp_obj_t db_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_input(self);
  es8389_raise_err(esp_codec_dev_set_in_gain(self->dev, (float)mp_obj_get_float(db_in)), "esp_codec_dev_set_in_gain");
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(es8389_set_in_gain_obj, es8389_set_in_gain);

static mp_obj_t es8389_get_in_gain(mp_obj_t self_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_input(self);
  float db = 0.0f;
  es8389_raise_err(esp_codec_dev_get_in_gain(self->dev, &db), "esp_codec_dev_get_in_gain");
  return mp_obj_new_float(db);
}
static MP_DEFINE_CONST_FUN_OBJ_1(es8389_get_in_gain_obj, es8389_get_in_gain);

static mp_obj_t es8389_set_in_mute(mp_obj_t self_in, mp_obj_t mute_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_input(self);
  int ret = esp_codec_dev_set_in_mute(self->dev, mp_obj_is_true(mute_in));
  if (ret == ESP_CODEC_DEV_NOT_SUPPORT) {
    // esp_codec_dev 1.6.x 需要 codec 提供 mute_mic，但 ES8389 驱动只实现了输出
    // 静音（mute）。ADC 静音已由 enable 时解除，这里如实告诉 Python 不支持，
    // 而不是抛出异常。
    return mp_const_false;
  }
  es8389_raise_err(ret, "esp_codec_dev_set_in_mute");
  return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_2(es8389_set_in_mute_obj, es8389_set_in_mute);

static mp_obj_t es8389_read_reg(mp_obj_t self_in, mp_obj_t reg_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_live(self);
  int value = 0;
  es8389_raise_err(esp_codec_dev_read_reg(self->dev, mp_obj_get_int(reg_in), &value), "esp_codec_dev_read_reg");
  return mp_obj_new_int(value);
}
static MP_DEFINE_CONST_FUN_OBJ_2(es8389_read_reg_obj, es8389_read_reg);

static mp_obj_t es8389_write_reg(mp_obj_t self_in, mp_obj_t reg_in, mp_obj_t val_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_live(self);
  es8389_raise_err(esp_codec_dev_write_reg(self->dev, mp_obj_get_int(reg_in), mp_obj_get_int(val_in)), "esp_codec_dev_write_reg");
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_3(es8389_write_reg_obj, es8389_write_reg);

static mp_obj_t es8389_dump_reg(mp_obj_t self_in) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  es8389_ensure_live(self);
  es8389_raise_err(esp_codec_dev_dump_reg(self->dev), "esp_codec_dev_dump_reg");
  return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(es8389_dump_reg_obj, es8389_dump_reg);

static void es8389_attr(mp_obj_t self_in, qstr attr, mp_obj_t* dest) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  if (dest[0] != MP_OBJ_NULL) {
    mp_raise_msg(&mp_type_AttributeError, MP_ERROR_TEXT("ES8389 attributes are read-only"));
  }
  if (attr == MP_QSTR_sample_rate) {
    dest[0] = mp_obj_new_int(self->sample_rate);
  } else if (attr == MP_QSTR_bits) {
    dest[0] = mp_obj_new_int(self->bits);
  } else if (attr == MP_QSTR_channels) {
    dest[0] = mp_obj_new_int(self->channels);
  } else if (attr == MP_QSTR_frame_size) {
    dest[0] = mp_obj_new_int(self->frame_size);
  } else if (attr == MP_QSTR_addr) {
    dest[0] = mp_obj_new_int(self->addr);
  } else if (attr == MP_QSTR_mode) {
    dest[0] = mp_obj_new_int(self->mode);
  } else {
    // Not a read-only property: continue the lookup in locals_dict.
    dest[1] = MP_OBJ_SENTINEL;
  }
}

static void es8389_print(const mp_print_t* print, mp_obj_t self_in, mp_print_kind_t kind) {
  audio_es8389_obj_t* self = MP_OBJ_TO_PTR(self_in);
  mp_printf(print,
            "ES8389(addr=0x%02x, sample_rate=%d, bits=%d, channels=%d, mode=%d)",
            self->addr,
            self->sample_rate,
            self->bits,
            self->channels,
            self->mode);
}

static const mp_rom_map_elem_t es8389_locals_dict_table[] = {
    {MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&es8389_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&es8389_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_destroy), MP_ROM_PTR(&es8389_deinit_obj)},
    {MP_ROM_QSTR(MP_QSTR_readinto), MP_ROM_PTR(&es8389_readinto_obj)},
    {MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR(&es8389_write_obj)},
    {MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&es8389_close_obj)},
    {MP_ROM_QSTR(MP_QSTR_reopen), MP_ROM_PTR(&es8389_reopen_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_out_vol), MP_ROM_PTR(&es8389_set_out_vol_obj)},
    {MP_ROM_QSTR(MP_QSTR_get_out_vol), MP_ROM_PTR(&es8389_get_out_vol_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_out_mute), MP_ROM_PTR(&es8389_set_out_mute_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_in_gain), MP_ROM_PTR(&es8389_set_in_gain_obj)},
    {MP_ROM_QSTR(MP_QSTR_get_in_gain), MP_ROM_PTR(&es8389_get_in_gain_obj)},
    {MP_ROM_QSTR(MP_QSTR_set_in_mute), MP_ROM_PTR(&es8389_set_in_mute_obj)},
    {MP_ROM_QSTR(MP_QSTR_read_reg), MP_ROM_PTR(&es8389_read_reg_obj)},
    {MP_ROM_QSTR(MP_QSTR_write_reg), MP_ROM_PTR(&es8389_write_reg_obj)},
    {MP_ROM_QSTR(MP_QSTR_dump_reg), MP_ROM_PTR(&es8389_dump_reg_obj)},
};
static MP_DEFINE_CONST_DICT(es8389_locals_dict, es8389_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(es8389_type,
                         MP_QSTR_ES8389,
                         MP_TYPE_FLAG_NONE,
                         make_new,
                         es8389_make_new,
                         attr,
                         es8389_attr,
                         print,
                         es8389_print,
                         locals_dict,
                         &es8389_locals_dict);

static const mp_rom_map_elem_t es8389_module_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_es8389)},

    // Classes.
    {MP_ROM_QSTR(MP_QSTR_ES8389), MP_ROM_PTR(&es8389_type)},

    // ES8389 work modes. These match esp_codec_dev's work mode values.
    {MP_ROM_QSTR(MP_QSTR_CODEC_MODE_IN), MP_ROM_INT(ESP_CODEC_DEV_WORK_MODE_ADC)},
    {MP_ROM_QSTR(MP_QSTR_CODEC_MODE_OUT), MP_ROM_INT(ESP_CODEC_DEV_WORK_MODE_DAC)},
    {MP_ROM_QSTR(MP_QSTR_CODEC_MODE_IN_OUT), MP_ROM_INT(ESP_CODEC_DEV_WORK_MODE_BOTH)},
};
static MP_DEFINE_CONST_DICT(es8389_module_globals, es8389_module_globals_table);

const mp_obj_module_t mp_module_es8389 = {
    .base = {&mp_type_module},
    .globals = (mp_obj_dict_t*)&es8389_module_globals,
};

MP_REGISTER_MODULE(MP_QSTR_es8389, mp_module_es8389);
