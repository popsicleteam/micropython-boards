# speech / audio / es8389 — esp-sr 与 ES8389 的 MicroPython 绑定

一个 MicroPython usermod，把 Espressif **esp-sr** 的语音能力、基于 **esp_audio_codec** /
**esp_audio_effects** 的音频编解码与音效处理，以及基于 **esp_codec_dev** 的
**ES8389** 编解码驱动，导出成三个 Python 模块：

| 模块     | 类                       | 功能                | 底层组件                       |
| -------- | ------------------------ | ------------------- | ------------------------------ |
| `speech` | `speech.WakeWord`        | 唤醒词检测          | `espressif/esp-sr`（WakeNet）  |
| `speech` | `speech.Command`         | 语音命令词识别      | `espressif/esp-sr`（MultiNet） |
| `speech` | `speech.TTS`             | 中文语音合成        | `espressif/esp-sr`（esp-tts）  |
| `audio`  | `audio.AEC`              | 声学回声消除        | `espressif/esp-sr`（AEC）      |
| `audio`  | `audio.MP3`              | MP3 解码            | `espressif/esp_audio_codec`    |
| `audio`  | `audio.OPUS`             | OPUS 解码 / 编码    | `espressif/esp_audio_codec`    |
| `audio`  | `audio.ALC`              | 自动电平控制        | `espressif/esp_audio_effects`  |
| `audio`  | `audio.RateConverter`    | 采样率转换          | `espressif/esp_audio_effects`  |
| `audio`  | `audio.BitConverter`     | 位深转换            | `espressif/esp_audio_effects`  |
| `audio`  | `audio.ChannelConverter` | 声道转换            | `espressif/esp_audio_effects`  |
| `audio`  | `audio.Pipeline`         | 编解码 + 效果链管道 | —                              |
| `audio`  | `audio.Buffer`           | 16 字节对齐缓冲区   | —                              |
| `es8389` | `es8389.ES8389`          | ES8389 编解码驱动   | `espressif/esp_codec_dev`      |

划分原则：

- **`speech`**：识别与合成（唤醒词、命令词、TTS），以及模型列表相关函数
  （`init` / `deinit` / `models` / `filter` / `wake_words`）。
- **`audio`**：音频通路的基础设施——回声消除、编解码（`MP3` / `OPUS`）、
  音效处理（`ALC` / `RateConverter` / `BitConverter` / `ChannelConverter`）、把编解码与
  效果串成流水线的 `Pipeline`、通用缓冲区，以及 `AEC_MODE_*` 常量。编码 / 音效类后续
  可继续扩展。
- **`es8389`**：编解码器驱动与 `CODEC_MODE_*` 常量，不掺入识别逻辑。

支持的目标芯片：**`esp32s3`、`esp32p4`、`esp32s31`**。其它目标上模块不会被编译
（`micropython.cmake` 里对 `IDF_TARGET` 做了判断，其它芯片上静默跳过，固件照常链接）。

## 目录结构

```
audio/
├── include/
│   ├── mod_audio.h            # 所有源文件共用的头文件与内部辅助函数
│   ├── mod_codec_common.h     # audio_bytes_t、codec 基类与状态机声明
│   ├── mod_effects_common.h   # 效果基类与分发声明
│   └── mod_pipeline.h         # audio.Pipeline 声明
├── src/
│   ├── mod_audio.c            # audio 模块：AEC、Buffer、模型列表与零拷贝辅助
│   ├── speech/
│   │   ├── mod_speech.c       # speech 模块：模型列表辅助函数与常量
│   │   ├── mod_wakeword.c     # speech.WakeWord
│   │   ├── mod_command.c      # speech.Command
│   │   └── mod_tts.c          # speech.TTS
│   ├── afe/
│   │   └── mod_aec.c          # audio.AEC
│   ├── codec/
│   │   ├── mod_codec_common.c # 编解码状态机、注册、audio_bytes_t
│   │   ├── mod_mp3.c          # audio.MP3（解码）
│   │   └── mod_opus.c         # audio.OPUS（解码 + 编码）
│   ├── effects/
│   │   ├── mod_effects_common.c # 效果基类与分发
│   │   ├── mod_alc.c          # audio.ALC
│   │   ├── mod_rate_cvt.c     # audio.RateConverter
│   │   ├── mod_bit_cvt.c      # audio.BitConverter
│   │   └── mod_ch_cvt.c       # audio.ChannelConverter
│   ├── pipeline/
│   │   └── mod_pipeline.c     # audio.Pipeline（编解码 + 效果链泵）
│   └── dev/
│       └── mod_es8389.c       # es8389.ES8389
├── qstrdefs_audio.h         # 追加到端口的 qstr 集合
├── manifest.py              # c_module(".")，整目录作为一个 usermod
├── micropython.cmake        # 源文件列表、include 路径、esp-dl 算子裁剪
├── idf_component.yml        # esp-sr / esp_codec_dev / esp_audio_codec / esp_audio_effects 依赖
└── README.md
```

`mod_audio.h` 位于 `src` 同级的 `include/` 下；`qstrdefs_audio.h` 单独维护，因为
这些 qstr 会被加进 `MICROPY_QSTRDEFS_PORT`。

## 启用模块

在板子的 `mpconfig.yml` 的 `modules` 里加入该模块目录：

```yaml
modules:
  - audio
```

该目录的 `manifest.py` 只有一行 `c_module(".")`：把整目录作为一个 usermod 编入，
因此 `speech`、`audio`、`es8389` 三个 Python 模块会在同一次编译里一起注册，
板级配置里只需要写一个条目。

依赖由 `idf_component.yml` 声明，且只对受支持的芯片生效：

```yaml
dependencies:
  espressif/esp-sr:
    version: "^2.0.0"
    rules:
      - if: "target in [esp32s3, esp32p4, esp32s31]"
  espressif/esp_codec_dev:
    version: "^1.6.2"
    rules:
      - if: "target in [esp32s3, esp32p4, esp32s31]"
  espressif/esp_audio_codec:
    version: "^2.7.0"
    rules:
      - if: "target in [esp32s3, esp32p4, esp32s31]"
  espressif/esp_audio_effects:
    version: "^1.4.6"
    rules:
      - if: "target in [esp32s3, esp32p4, esp32s31]"
```

它们都是托管组件，由 IDF component manager 在构建时拉取，因此构建机需要能访问
`components.espressif.com`（或已有组件缓存）。

### 与 esp-dl 算子裁剪（compile_req）的关系

esp-sr 在自己的 CMake 里通过 `esp_dl_compile_add_yml()` 注册一份
**编译期算子 / 卷积核裁剪** 清单，只保留 WakeNet / MultiNet 用到的部分。这个裁剪
是**整份固件全局生效**的：同一个固件里若还有别的 esp-dl 使用者（例如用 esp-dl 加载
图像检测模型的库），它们会因缺少 `Concat` / `MaxPool` / `Resize` / `Sigmoid` /
`GlobalAveragePool` 等算子，在 `dl::Model` 反序列化时找不到 `register_module()`
而 abort，表现为加装本模块后一跑推理就死机重启。

因此 `micropython.cmake` 在检测到构建里存在 esp-dl 时，会再注册一份互补的
`usermod_audio.compile_req.yml`（esp-dl 对多份 req 文件取**并集**），内容是：

- **`spec/ops.yml` 里的全部算子**。算子体积小，漏一个就会 abort，所以直接全开，
  这样任意随固件分发的模型都能反序列化。
- **所有名字里带 `s8` 的卷积核**。仓库分发的 `.espdl` 均为 INT8，按 dtype 整组保留。

卷积核是按「dtype + 形状 + bias + 激活」的打包键在运行期查表的，漏掉一个**不会报错**，
只会让该层卷积**静默输出空结果**，所以按 dtype 保留整组而不是逐个挑。
WakeNet 需要的 `s16` / `w8a16` 卷积核由 esp-sr 自己的 req 提供，无需重复。

若将来引入非 INT8 的模型（INT16/FP32 权重），把 `micropython.cmake` 里按 `s8`
过滤卷积核的条件放宽即可；那类情况不会崩，但会输出空结果。

## 分区与模型 / 语音数据

本模块的数据有两个来源，对应两类分区（默认标签写死在 `mod_audio.h`）：

| 数据类型                                   | 默认标签     | 由谁提供                                    |
| ------------------------------------------ | ------------ | ------------------------------------------- |
| 唤醒词 / 命令词模型（`srmodels.bin`）      | `model`      | esp-sr 的构建逻辑打包，IDF 构建时烧进该分区 |
| TTS 语音数据（`esp_tts_voice_data_*.dat`） | `voice_data` | 语音文件，放进该分区起始处                  |

两者都必须是板级分区表里存在的 **data 分区**；`model` 必须是一个能容纳打包镜像的
分区，`voice_data` 必须能容纳单个语音 `.dat` 文件。具体偏移与大小取决于你打包了哪些
模型 / 选了哪个音色，按实际文件大小规划即可（分区表与板级打包属于板级配置，不在本
模块范围内）。

### `model` 分区

`audio_models_init_partition()` 不会直接调用 `esp_srmodel_init()`，而是自己完成
「校验 → mmap → `srmodel_load()`」三步，原因是 esp-sr 的默认路径对未烧写的分区不够
健壮：`srmodel_load()` 信任镜像首字的模型数量，未烧写分区（全 `0xFF`）会让它按
`~4G` 个指针去 `malloc`，拿到 `NULL` 后解引用，直接复位且没有 Python 回溯。

本模块的做法：

1. 先读首字，必须在 `1..AUDIO_SRMODELS_MAX`（默认 64）之间；
2. 再逐条遍历镜像头，校验每个模型名、文件数量、每条文件记录的 `start + len`
   都落在分区内；
3. 通过后 `esp_partition_mmap()` 映射，并 `srmodel_load()`。

任一步失败都会抛 `OSError` / `ValueError` 并给出提示，而不是复位。所以：

- 分区存在但没有烧写模型 → `OSError`（提示去烧写 `model` 分区）；
- 分区里不是合法的 `srmodels.bin` → `OSError`；
- `mmap` 失败 → `OSError`。

`model` 分区方式下模型直接映射 flash，**模型数据不占 RAM**。

### `voice_data` 分区

`speech.TTS()` 默认从标签 `voice_data` 的分区 `esp_partition_mmap()` 读取语音数据，
**零 RAM 占用**。语音文件必须是分区的起始内容（不能有头部偏移）。

### 备用：从文件 / 内存加载

没有这两个分区（或想把数据随 romfs 一起分发）时，可以用显式路径 / 内存镜像：

```python
import speech

# 模型：从打包镜像文件加载，或直接给内存镜像
names = speech.init(path="/rom/srmodels.bin")
names = speech.init(data=srmodels_bytes)

# TTS：从语音文件加载，或直接给内存镜像
tts = speech.TTS(path="/rom/esp_tts_voice_data_xiaole.dat")
tts = speech.TTS(data=voice_bytes)
```

与分区方式的区别：

- `path=` 会把文件读入一块 16 字节对齐的缓冲区（优先 PSRAM），`data=` 会把 Python
  缓冲区**拷贝**到本模块私有的对齐缓冲区；两者都在 `speech.deinit()`（或最后一个
  识别器释放）时释放。
- 文件 / 内存里的模型会常驻 RAM，而分区方式是直接 mmap flash、零 RAM 占用。
- 一个进程里只能装一份模型列表：已经装了模型（无论来自分区、文件还是内存）之后再
  调 `speech.init(path=...)` / `init(data=...)` 会抛 `OSError`（"speech models are
  already loaded"）。

## 模型选型推荐

具体打包哪些模型由板级 `sdkconfig` 决定；运行时可用 `speech.models()` 列出已加载的
模型名，用 `speech.filter(prefix, keyword)` 按前缀 / 关键字筛选。下面是按 esp-sr 模型
命名的选型建议（体积量级相对 WN9，具体大小以组件内 `model/` 目录的实际文件为准）。

### 唤醒词（WakeNet）

| 型号              | 相对体积     | 说明                                                                                                             |
| ----------------- | ------------ | ---------------------------------------------------------------------------------------------------------------- |
| **WakeNet9 / 9l** | 基准（最小） | 推荐默认。`9l`（`_tts` / `tts2` / `tts3` 后缀）针对喇叭播放 TTS 的场景做了优化，减少自播放误触发，CPU / 内存略高 |
| WakeNet10 q8      | 约 2–3×      | 新网络结构，同量级下误唤醒与漏唤醒更少；需要 PIE（三款支持芯片均满足）                                           |
| WakeNet10 q16     | 约 5–6×      | 远场 / 强噪追求极限召回时使用，CPU 与内存最高                                                                    |
| WakeNet9s         | 约 0.4×      | 免 PIE，体积最小，效果最弱                                                                                       |
| WakeNet10s        | 约 0.7×      | 免 PIE，小体积                                                                                                   |

要点：

- **WN9 → WN10**：WN10 误唤醒 / 漏唤醒更少，但体积与资源占用更高。
- **q8 → q16**：q16 约两倍体积，主要提升远场与低信噪比下的召回，安静近场差别不大。
- **`9l` / `tts` 系列**：为喇叭播放 TTS 的场景优化，代价是 CPU 与内存约为普通 WN9 的 1.3 倍。

固件里可以同时打包多个唤醒词模型，运行时用唤醒词文本或模型名选择（见
`speech.WakeWord`）。可用 `speech.wake_words()` 列出当前固件支持的全部唤醒词：

```python
import speech
print(speech.wake_words())   # [("wn9_xxx_tts2", "你好某某"), ...]
```

### 命令词（MultiNet）

| 模型         | 说明                                           |
| ------------ | ---------------------------------------------- |
| **`mn7_cn`** | 推荐：较新的中文模型，体积比 `mn6_cn` 小       |
| `mn7_cn_ac`  | 空调控制器专用命令集                           |
| `mn6_cn`     | 上一代，更大                                   |
| `mn5q8_cn`   | 更省体积                                       |
| `mn4q8_cn`   | 极小体积兜底                                   |
| **`fst`**    | MultiNet6 / 7 **必需**，必须与语言模型一起打包 |

推荐组合：`mn7_cn` + `fst`（`fst` 通常由 esp-sr 的打包脚本自动附带）。

### TTS 语音

语音数据文件由 esp-sr 的 esp-tts 组件提供（位于其 `esp-tts/esp_tts_chinese/`
目录），不同音色体积不同：

| 文件                                    | 说明                 |
| --------------------------------------- | -------------------- |
| `esp_tts_voice_data_xiaole.dat`         | 常用默认音色         |
| `esp_tts_voice_data_xiaoxin_small.dat`  | 体积较小的音色       |
| `esp_tts_voice_data_xiaoxin.dat`        | 音色更自然，体积更大 |
| `esp_tts_voice_data_xiaoxin_custom.dat` | 自定义音色           |

选一个能放进 `voice_data` 分区的即可；放不下就换成更小的音色，或扩大该分区。

> **不需要** `nsnet*` / `vadnet*`（NS / VAD）模型：它们只被 esp-sr 的 AFE 前端使用，
> 本模块没有绑定 AFE，`audio.AEC` 用的是独立的 `esp_aec`。

## 零拷贝音频通路

整条链路只有一次 DMA ↔ 用户缓冲区的交互，没有额外的中间拷贝：

1. `audio.Buffer(n)` 用 `heap_caps_aligned_calloc(16, ...)` 在内部 RAM
   （`MALLOC_CAP_INTERNAL`）分配一块 **16 字节对齐**、并清零的缓冲区，并实现
   buffer protocol；
2. `codec.readinto(buf)` / `codec.write(buf)` 把 Python 缓冲区指针**直接**交给
   `esp_codec_dev_read()` / `esp_codec_dev_write()`，后者再传给 I2S 的
   `i2s_channel_read()` / `i2s_channel_write()`；
3. `WakeWord.detect()`、`Command.detect()`、`AEC.process()` 通过 `audio_get_i16()`
   取指针：**可写且 16 字节对齐**的缓冲区直接用原指针；否则（只读对象如 `bytes`，
   或未对齐的 `bytearray`）才复制到内部对齐缓冲区。

推荐在 codec、AEC、识别器之间复用同一个 `audio.Buffer`：

```python
import audio, speech

wn = speech.WakeWord()
buf = audio.Buffer(wn.chunk_size * wn.channels * 2)

while True:
    codec.readinto(buf)   # DMA -> buf
    if wn.detect(buf) > 0:  # 直接读 buf，不再拷贝
        ...
        wn.clean()
```

> `bytes` / flash 常量一定是只读的，会被复制；`array('h')`、`bytearray` 通常可零拷贝，
> 但地址不保证 16 字节对齐，追求极致性能时请用 `audio.Buffer`。
>
> SDK 内部可能用 SIMD 访问输入，所以内部 scratch 一律按 16 字节对齐分配
> （`audio_alloc_i16()`）。

## ES8389 编解码驱动

`es8389.ES8389` 基于 `esp_codec_dev` 的 `es8389_codec_new()`，但有两处关键差异：

- **I2S 通道由本驱动自己创建**（IDF 5.x 的 `driver/i2s_std.h`），创建的 `tx` / `rx`
  句柄交给 `esp_codec_dev` 的 I2S data interface 使用，因此数据直接走 I2S DMA；
- **I2C 寄存器访问走你传入的 `machine.I2C` / `machine.SoftI2C` 对象**（内部调用
  `writeto_mem()` / `readfrom_mem()`）。原因是 `esp_codec_dev` 自带的 I2C 控制接口
  需要 `i2c_master_bus_handle_t`，MicroPython 没有暴露；在相同引脚上再开一条总线
  也会和 `machine.I2C` 冲突。

### 接线（引脚角色）

| 构造参数 | 角色                                               |
| -------- | -------------------------------------------------- |
| `sck`    | I2S 位时钟 BCLK / SCLK                             |
| `ws`     | I2S 帧时钟 LRCK / WS                               |
| `dout`   | I2S TX：ESP32 → ES8389 的数据线（codec 的 SDI）    |
| `din`    | I2S RX：ES8389 → ESP32 的数据线（codec 的 ASDOUT） |
| `mclk`   | 主时钟；`use_mclk` 为真时才真正输出                |
| `pa_pin` | 功放使能引脚（可省略）                             |

`dout` / `din` 的有无决定工作模式，也对应 I2S 的 TX / RX 方向。

### 基本用法

```python
import es8389
from machine import I2C, Pin

i2c = I2C(0, scl=Pin(43), sda=Pin(44))

# din + dout 都给 -> 自动推断为 CODEC_MODE_IN_OUT（全双工）
codec = es8389.ES8389(
    i2c,
    addr=0x10,          # 7 位地址（0x10 对应 8 位 0x20）
    i2c_port=0,         # 仅作为 esp_codec_dev 的设备标识
    i2s_port=0,
    sck=Pin(45), ws=Pin(42),
    dout=Pin(46), din=Pin(41),
    mclk=Pin(21),
    sample_rate=16000, bits=16, channels=1,
    pa_pin=None,
)
print(codec)               # ES8389(addr=0x10, sample_rate=16000, bits=16, channels=1, mode=...)
print(codec.frame_size)    # 每个 DMA 块、每通道的采样数（= dma_frame_num，默认 240）
```

### 构造参数

| 参数            | 默认值  | 说明                                                                         |
| --------------- | ------- | ---------------------------------------------------------------------------- |
| `i2c`           | 必填    | `machine.I2C` / `machine.SoftI2C` 对象                                       |
| `addr`          | `0x10`  | 7 位 I2C 地址，范围 `0..0x7F`                                                |
| `i2c_port`      | `0`     | 只作为 `esp_codec_dev` 的设备标识；同一地址挂在不同总线时填实际端口号        |
| `i2s_port`      | `0`     | I2S 端口号；`-1`（`I2S_NUM_AUTO`）表示自动分配                               |
| `sck`           | 必填    | I2S BCLK 引脚，`int` GPIO 号或 `machine.Pin`                                 |
| `ws`            | 必填    | I2S WS 引脚，`int` 或 `machine.Pin`                                          |
| `dout`          | `None`  | 输出数据引脚；`mode` 含输出时必填                                            |
| `din`           | `None`  | 输入数据引脚；`mode` 含输入时必填                                            |
| `mclk`          | `None`  | MCLK 引脚；配合 `use_mclk` 决定是否输出                                      |
| `sample_rate`   | `16000` | 采样率，必须 `> 0`                                                           |
| `bits`          | `16`    | 位深：`8` / `16` / `24` / `32`                                               |
| `channels`      | `1`     | 声道数：`1` 或 `2`                                                           |
| `mode`          | `None`  | `es8389.CODEC_MODE_IN` / `OUT` / `IN_OUT`；`None` 时按 `din`/`dout` 自动推断 |
| `pa_pin`        | `None`  | 功放使能引脚，范围 `0..127`；`None` 表示不控制                               |
| `pa_reverted`   | `False` | 功放使能电平取反                                                             |
| `use_mclk`      | `None`  | `None` 时等价于「是否给了 `mclk`」                                           |
| `mclk_multiple` | `256`   | `128` / `256` / `384` / `512` / `768` / `1024`                               |
| `master_mode`   | `False` | codec 是否作为 I2S 主机                                                      |
| `no_dac_ref`    | `False` | 无 DAC 参考电压模式                                                          |
| `digital_mic`   | `False` | 数字麦克风输入                                                               |
| `invert_mclk`   | `False` | MCLK 反相                                                                    |
| `invert_sclk`   | `False` | BCLK 反相                                                                    |
| `dma_desc_num`  | `6`     | DMA 描述符数量（`>= 2`）                                                     |
| `dma_frame_num` | `240`   | 每个 DMA 块的帧数（`>= 8`），同时决定 `frame_size`                           |
| `probe`         | `True`  | 构造前先读一次寄存器 `0x00`，用来提前发现地址错误 / 芯片缺失                 |

引脚参数都可以传 `int`（GPIO 号）或 `machine.Pin`（内部用 `machine_pin_get_id()`
取号），两种写法等价。参数取值非法（如 `bits`、`channels`、`mclk_multiple`、
`dma_*` 越界）时会抛 `ValueError`。

只读属性：`sample_rate`、`bits`、`channels`、`frame_size`、`addr`、`mode`。
`mode` 的取值直接复用 esp_codec_dev 的 work mode 枚举（常量在 `es8389` 模块）：
`CODEC_MODE_IN`、`CODEC_MODE_OUT`、`CODEC_MODE_IN_OUT`。

> **`frame_size` 语义**：每个 DMA 块、每通道的采样数，等于构造时的 `dma_frame_num`，
> 与 `AEC.frame_size`、`WakeWord.chunk_size` 同类。16 位数据时一帧的字节数为
> `frame_size * channels * 2`。
>
> I2S slot 固定配置为 Philips 标准 + 立体声（`I2S_SLOT_MODE_STEREO`），可用声道由
> `esp_codec_dev` 的 sample info 决定。

### 读写（零拷贝）

```python
import audio

buf = audio.Buffer(codec.frame_size * codec.channels * 2)

n = codec.readinto(buf)     # 返回实际写入的字节数（向下取整到 2 字节）
n = codec.write(buf)        # 直接把缓冲区写进 I2S TX，返回写入字节数
```

`write()` 是阻塞的，返回时数据已排进 I2S DMA。TX 通道开启了 `auto_clear`
（`auto_clear_after_cb = true`）：DMA 描述符发送完即被清零，信道空闲时输出静音，
而不是把最后一个环形缓冲区反复重放——否则 TTS 播完会一直重复最后一个音节
（一个 DMA 环为 `dma_desc_num × dma_frame_num` 帧，默认 6×240 在 16 kHz 下约 90 ms）。

- `readinto(buf)` 要求 `buf` 可写；`write(buf)` 接受只读或可写缓冲区。
- 长度会向下取整到 `sizeof(int16_t)` 的整数倍再交给驱动。
- 若 `mode` 不含对应方向，会抛 `OSError`（"codec is not opened for input/output"）。
- 一次读写的音频时长不宜过长（底层 I2S 读写是阻塞调用）。

### 音量 / 增益 / 静音 / 寄存器

```python
codec.set_out_vol(80)        # 0~100
codec.get_out_vol()
codec.set_out_mute(True)
codec.set_in_gain(24.0)      # dB
codec.get_in_gain()
codec.set_in_mute(False)     # 返回 True/False：驱动不支持时为 False

codec.read_reg(0x00)
codec.write_reg(0x00, 0x00)
codec.dump_reg()             # 打印寄存器表
```

`set_in_mute()` 依赖 codec 实现 `mute_mic`，而 ES8389 驱动只实现了输出静音，因此
在实际驱动下会返回 `False`（不抛异常）；ADC 静音已在打开时解除，正常使用无需调用。

### 关闭与重开

```python
codec.close()                        # 停止 I2S、关闭 codec，句柄仍保留
codec.reopen(sample_rate=8000)       # 以新采样率重新打开
codec.deinit()                       # 或 destroy() / del codec，释放全部资源
```

`reopen()` 可只传想改的参数（`sample_rate` / `bits` / `channels` / `mclk_multiple`），
传 `0`（或省略）表示保持原值；内部先 `esp_codec_dev_close()` 再重新打开。

### 注意

- 驱动占用了 `i2s_port`，**不要**再对同一端口使用 `machine.I2S`。
- `probe=True` 会在分配任何资源之前做一次 I2C 读，地址错误或芯片缺失时立刻抛
  `OSError`，不会残留资源。
- `bits=24` / `32` 时缓冲区仍按 2 字节为单位处理；做识别、AEC、TTS 建议统一用 16 位。

## 模型辅助函数（`speech`）

```python
import speech

names = speech.init("model")                    # 加载 model 分区，返回模型名列表
names = speech.init(path="/rom/srmodels.bin")   # 或从文件加载
names = speech.init(data=srmodels_bytes)        # 或从内存镜像加载

names = speech.models()          # 列出可用模型
name = speech.filter("wn")       # 第一个 WakeNet 模型名，没有则 None
name = speech.filter("mn", "cn") # 第一个中文 MultiNet 模型名
pairs = speech.wake_words()      # [("wn9_xxx_tts2", "你好某某"), ...]
speech.deinit()                  # 释放模型
```

行为细节：

- `init()` 的 `partition` / `path` / `data` 按 **`path` > `data` > `partition`** 的
  优先级选择来源；都没给时用默认标签 `model`。
- `init()` 会把模型标记为「用户持有」，`deinit()` 只在这种情况下释放。
- `WakeWord` / `Command` 在构造时自动获取模型列表（引用计数 +1）、在 `deinit()` 时
  -1，因此显式的 `init()` / `deinit()` 不是必需的，只在需要先列出模型时有用；多个
  对象可以同时持有同一份模型列表。
- 已经装好模型（含分区 / 文件 / 内存）后再调 `init(path=...)` / `init(data=...)` 会
  抛 `OSError`；用不同标签再 `init("其它标签")` 也会抛 `OSError`。
- `models()` 在未加载时会临时 acquire → 列出 → release，不影响引用状态。

## 唤醒词 `speech.WakeWord`

```python
wn = speech.WakeWord(model=None, mode=speech.DET_MODE_90)

wn = speech.WakeWord("你好某某")             # 按唤醒词文本选择
wn = speech.WakeWord("wn9_xxx_tts2")         # 或精确模型名
wn = speech.WakeWord("nihaomoumou")          # 也接受模型名片段

wn.model          # 模型名
wn.chunk_size     # 每通道每帧的 int16 采样数
wn.channels
wn.sample_rate
wn.word_num       # 唤醒词个数

wn.words()                    # 当前模型的唤醒词列表
wn.word_name(1)               # 第 1 个唤醒词（1-based）
wn.set_threshold(0.6, 1)      # 阈值, 词序号（默认 1）
wn.get_threshold(1)
wn.start_point()              # 唤醒词起始点
wn.triggered_channel()        # 触发的麦克风通道
wn.volume_gain(-6.0)          # 目标 dB 对应的放大倍数
wn.detect(buf)                # int16 PCM，长度 = chunk_size * channels
wn.clean()
wn.deinit()                   # 或 destroy()
```

`model=` 的选择顺序：

1. 传 `None`：取模型列表里第一个 `wn*` 模型；
2. 传精确模型名（`esp_srmodel_exists()` 命中）：直接使用；
3. 否则按「模型名里包含该字符串」或「模型声明的唤醒词文本里包含该字符串」匹配。

只有 `wn*`（WakeNet）模型会参与第 3 步匹配（MultiNet 的模型信息里是语言字段，
不会被误匹配）。若打包了多个支持同一唤醒词的模型（例如同时有 WN9 与 WN10 版本），
**以模型列表顺序中第一个命中的为准**；想避免歧义时请传精确模型名，或用
`speech.wake_words()` 查看当前可选集合。

`detect()` 返回 `iface->detect()` 的原始 `wakenet_state_t`：`0` 表示未检测到，正数
表示检测到，负数表示通道校验等其它状态。判断时优先与 `speech.WAKENET_*` 常量比较，
不要硬编码数值。

`clean()` 的实现是**销毁后重建模型**，而不是调用 esp-sr 的 `iface->clean()`：
esp-sr 的 WakeNet9 `model_clean()` 会按硬编码的 9 项遍历层间队列数组，而该数组实际
只有 6 项，越界命中后引擎拿到无效队列指针，触发 `LoadProhibited` 复位。重建得到的
语义与 `clean()` 文档一致（内部状态清零、阈值回到默认），且不碰那条崩溃路径。因此
单次 `clean()` 会重新加载一次模型数据：

- 不要在逐帧循环里调用，只在确实要丢弃当前识别状态时调一次；
- 重建失败会抛 `OSError`，且该实例不可再用，应重新构造 `WakeWord`。

## 命令词 `speech.Command`

```python
mn = speech.Command(model=None, duration=6000, language="cn")

mn.model, mn.chunk_size, mn.sample_rate, mn.chunk_num, mn.language

# 命令 id 依次为 1,2,3；返回 MultiNet 无法生效的短语列表
rejected = mn.set_commands(["kai deng", "guan deng", "da kai kong tiao"])

state = mn.detect(buf)        # MN_STATE_DETECTING / DETECTED / TIMEOUT
if state == speech.MN_STATE_DETECTED:
    res = mn.results()
    print(res["commands"], res["string"], res["probs"])
    mn.clean()                # 清空结果状态
mn.deinit()
```

`results()` 返回字典（`get_results()` 返回 `NULL` 时返回 `None`）：

| 键           | 说明                                         |
| ------------ | -------------------------------------------- |
| `state`      | 当前状态                                     |
| `num`        | 结果数量（已裁剪到 `ESP_MN_RESULT_MAX_NUM`） |
| `commands`   | 命令 id 列表                                 |
| `phrase_ids` | 短语 id 列表                                 |
| `probs`      | 概率列表                                     |
| `string`     | 命中的命令字符串                             |

其它方法：

```python
mn.add_command(10, "guan bi kong tiao")  # 追加单条命令（id 需 1..32767），失败时抛 OSError
mn.clear_commands()
mn.update_commands()                     # 返回无法生效的短语
mn.check_command("kai deng")             # 模型支持时返回 bool，否则抛 OSError
mn.print_active_commands()               # 打印当前命令表
mn.set_loader_mode(speech.MN_LOAD_FROM_PSRAM)
mn.set_threshold(0.8)
```

`set_commands()` / `update_commands()` 返回的列表包含**所有**没能生效的短语：
既包括 `esp_mn_commands_add()` 因格式非法拒绝的，也包括 `esp_mn_commands_update()`
建 FST 时拒绝的。`set_commands()` 会先清空命令表，并且**只有成功加入的命令才消耗
id**（id 从 1 开始按顺序分配），失败短语不会留下空洞。

> **命令 id 必须 >= 1**：MultiNet6/7 内部按 `command_id - 1` 索引内部数组。
> id=0 会写到数组前一个 word（堆块 header）：只有 1 条命令时 `update_commands()`
> 内直接重启；多条命令时破坏堆头，退出语音模式销毁模型（`deinit()`）时重启。
> 因此 `audio_cmd_map` 等映射表应使用 `id - 1` 作下标。

命令格式取决于模型语言：

- **中文（`mn*_cn`）**：无声调、空格分隔的拼音，**不能直接写汉字**，例如
  `"da kai deng guang"`（打开灯光）。MultiNet 以拼音音节为建模单元，汉字会被前端判为非法。
- **英文（`mn*_en`）**：普通英文单词，例如 `"turn on the light"`。

> **单例约束**：esp-sr 的命令表是进程级单例。第一个需要命令表的实例会持有它；此时
> 另一个 `Command` 实例再操作命令（`set_commands` / `add_command` /
> `clear_commands` / `update_commands`）会抛 `OSError`
> （"speech commands are owned by another Command instance"）。要切换，先
> `deinit()` 当前持有者。

## 中文 TTS `speech.TTS`

```python
tts = speech.TTS(partition="voice_data")
# tts = speech.TTS(path="/rom/esp_tts_voice_data_xiaole.dat")
# tts = speech.TTS(data=voice_bytes)

pcm = tts.say("你好，世界", speed=3)  # 16 kHz 单声道 int16 PCM bytes（整句，占内存较多）

# 推荐：流式渲染，边合成边播放
tts.parse("第一段")
while True:
    chunk = tts.render_next(speed=3)  # 下一块 PCM；整段合成完返回 None
    if chunk is None:
        break
    codec.write(chunk)

tts.parse_pinyin("da4 jia1 hao3")
tts.parse_money(12, 3, 5)            # 12.35 元（元, 角, 分）
tts.reset()
tts.deinit()

tts.sample_rate
```

- 构造参数 `partition` / `path` / `data` 按 **`data` > `path` > `partition`** 的
  优先级选择来源；都不给时用默认标签 `voice_data`。
- `speed` 会被限制在 `0..5`（0 最慢）。
- `parse()` / `parse_pinyin()` / `parse_money()` 返回 `bool`（是否解析成功），只负责
  把文本送进合成器；`render_next()` 每次返回**一块** PCM，返回 `None` 表示整段已合成完。
- `say()` 一次性完成解析 + 渲染并把整句 PCM 放进一个 `bytes` 返回，句子长时分配很大，
  仅适合短句。

**长句必须切段**：esp-tts 对一次 `parse()` 的文本会持续合成到同一个流里，`say()` 会
把整段累加成一个 `bytes`，`render_next()` 也只是逐块 `wrap`。因此长句不要整段
`parse` + 攒起来，而应把文本切成短段（建议按标点 / 6 字左右），**每段单独
`parse()` → 循环 `render_next()` 边取边播放 → 播完 `reset()`**，这样峰值内存与句长
无关。`say()` 与 `render_next()` 都在结束后不自动重置的话，请在段与段之间
`reset()` 以清空流状态。

加载方式的内存差异：`partition=` 直接 `esp_partition_mmap` flash，**零 RAM 占用**；
`path=` / `data=` 会把语音数据读入（或拷贝进）RAM（优先 PSRAM）。PSRAM 紧张时优先
用 `partition=`。

## 回声消除 `audio.AEC`

```python
import audio
from array import array

aec = audio.AEC(
    mic_channels=1,             # 麦克风通道数（>= 1）
    filter_length=4,            # 滤波器长度（块数）
    mode=audio.AEC_MODE_SR_LOW_COST,
    sample_rate=16000,
)
n = aec.frame_size              # 每通道 int16 采样数

mic = array("h", ...)           # n * mic_channels 个采样
ref = array("h", ...)           # 播放给扬声器的 n 个采样

clean = aec.process(mic, ref)   # 返回 bytes：n * mic_channels 个 int16

# 零拷贝：结果直接写进 16 字节对齐的缓冲区
out = audio.Buffer(aec.frame_size * aec.channels * 2)
aec.process(mic, ref, out=out)  # 返回 None
aec.deinit()
```

- `mic` 需提供 `frame_size * channels` 个 int16，`ref` 需提供 `frame_size` 个 int16；
  长度不足抛 `ValueError`。
- `mic` / `ref` 也可传 `audio.Buffer` 以获得零拷贝。
- `out=` 若 16 字节对齐则直接写进去（零拷贝）；否则先写到内部对齐缓冲区再 `memcpy`。
- 只读属性：`frame_size`、`channels`。

## 编解码 `audio.MP3` / `audio.OPUS`

基于 `espressif/esp_audio_codec`，按类型分文件：

| 类           | 文件                   | 能力             |
| ------------ | ---------------------- | ---------------- |
| `audio.MP3`  | `src/codec/mod_mp3.c`  | MP3 解码         |
| `audio.OPUS` | `src/codec/mod_opus.c` | OPUS 解码 + 编码 |

共享的解码 / 编码状态机、缓冲区与注册逻辑在 `src/codec/mod_codec_common.c`。
要新增其它编解码，仿照这两个文件新增 `mod_xxx.c`，在 `mod_codec_common.c` 的
`codec_ensure_dec_registered()` / `codec_ensure_enc_registered()` 里追加对应的
`esp_xxx_dec_register()` / `esp_xxx_enc_register()`，并在打开状态时补上类型分支即可。

> 这里刻意**逐个注册**用到的编解码，而不是调用 `esp_audio_dec_register_default()` /
> `esp_audio_enc_register_default()`。默认全量注册会把 AAC/MP4 解码器（packetvideo）
> 拉进固件，它导出的全局 `sin_table` 与 esp_vision imlib 里同名符号冲突，导致链接失败。
> 新增编解码时同理，只注册真正需要的即可。

### 解码 `audio.MP3`

```python
import audio

mp3 = audio.MP3()                    # sample_rate=16000, channels=1 为提示值
pcm = mp3.decode(mp3_bytes)          # bytes：解码出的 int16 PCM
print(mp3.sample_rate, mp3.channels, mp3.bits_per_sample, mp3.frame_size)

# 直接解码进缓冲区（audio.Buffer 天然 16 字节对齐）
out = audio.Buffer(4096)
mp3.decode(mp3_bytes, out=out)       # 返回 None，PCM 写入 out
mp3.deinit()
```

- 只解码。`sample_rate` / `channels` 由码流自身决定，首帧解码后按实际值自动更新。
- `decode(buf)`：`buf` 为一帧 / 一段压缩数据，内部循环直到消费完；返回解码 PCM。
- `decode(buf, out=...)`：PCM 写入 `out`，返回 `None`；`out` 不够大抛 `ValueError`。
- 只读属性：`sample_rate`、`channels`、`bits_per_sample`、`frame_size`。

### 解码 / 编码 `audio.OPUS`

```python
opus = audio.OPUS(sample_rate=16000, channels=1, bitrate=60000, complexity=0)

pcm  = opus.decode(opus_packets)     # bytes：解码出的 int16 PCM
data = opus.encode(pcm_int16)        # bytes：OPUS 码流
opus.encode(pcm_int16, out=buf)      # 返回 None，写入 out
opus.deinit()
```

- 一个 `OPUS` 对象同时持有解码器与编码器，`decode()` / `encode()` 都可直接调用。
- `channels` 取 1 或 2；`bitrate` 单位 bps；`complexity` 为编码复杂度（0 最快 … 10 最高质量）。
- `encode(buf)` 按每帧 `frame_size` 个采样逐帧编码，输入须为 int16 PCM；不足一帧的尾部
  会保留到下次调用（流式），输入未 16 字节对齐时先拷进对齐 scratch 再编码。
- 只读属性：`sample_rate`、`channels`、`bits_per_sample`、`bitrate`、`frame_size`。

### 流式管道 `audio.Pipeline`

`Pipeline` 把编解码器与一串音效接成一条流水线，在设备（或回调）之间“泵”数据，全程
尽量零拷贝。效果作用于 **PCM 域**：解码方向在 `decode` 之后、输出前；编码方向在
`encode` 之前。

```python
import audio

codec = audio.OPUS(sample_rate=16000, channels=1)   # 解码 / 编码均可用
# codec = audio.MP3()                               # MP3 只能做 decode 方向

alc = audio.ALC(channels=1, sample_rate=16000, bits_per_sample=16)
rc  = audio.RateConverter(src_rate=44100, dest_rate=16000, channels=1)

pipe = audio.Pipeline(codec, direction="decode")     # 或 "encode"
pipe.add_effect(alc)                                 # 可叠加：效果A + 效果B + ...
pipe.add_effect(rc)

pipe.set_source(mic_or_file)   # 有 readinto(buf) 的设备，或 callable() -> bytes/None
pipe.set_sink(speaker_or_fn)   # 有 write(buf) 的设备，或 callable(bytes)

while True:
    pipe.pump()                # 非阻塞：处理一段可用数据后立即返回
```

- `direction`：`"decode"`（默认）或 `"encode"`；`encode` 需要 codec 支持编码（OPUS）。
- `set_source(port)` / `set_sink(port)`：对象带 `readinto` / `write` 方法时当作设备，
  否则当作可调用对象（source 返回 `bytes` 或 `None`，sink 接收 `bytes` / `memoryview`）。
- `pump()`：每次从 source 拉一段 → 过效果链 → 解码（或先效果再编码）→ 推给 sink，
  处理完当前可用数据即返回，不忙等。压缩 / PCM 的攒帧与帧对齐在 codec 内部完成，
  调用者无需关心帧长。
- 零拷贝：内部缓冲均为 16 字节对齐，设备间直传；写 sink 时用 `memoryview` 指向内部
  缓冲，由 `dev.write()` 直接发出。
- 属性：`direction`、`num_effects`；`add_effect` 最多 8 个；`reset()` 清空内部缓冲；
  `deinit()` / `__del__` 释放资源。

## 音效处理 `audio.ALC` / `RateConverter` / `BitConverter` / `ChannelConverter`

基于 `espressif/esp_audio_effects`，按效果分文件：`src/effects/mod_alc.c`、
`mod_rate_cvt.c`、`mod_bit_cvt.c`、`mod_ch_cvt.c`，公共基类与分发在
`src/effects/mod_effects_common.c`。四者既可以单独用 `process()`，也可以挂到
`audio.Pipeline` 上串成效果链（见上节）。

单独使用时：构造时给出输入 / 输出参数，`process(buf)` 返回处理后的 `bytes`，或
`process(buf, out=...)` 写入 `out` 并返回 `None`。`buf` 直接以指针交给组件（零拷贝
输入）；输出在内部 16 字节对齐缓冲区中计算，`out=` 时再拷贝进去。每个类都有
`deinit()` / `__del__` 与只读属性。

```python
import audio

# 自动电平控制：就地调整音量，输入输出长度相同
alc = audio.ALC(channels=1, sample_rate=16000, bits_per_sample=16)
out = alc.process(pcm)               # bytes，长度与输入相同

# 采样率转换：44.1k -> 16k
rc = audio.RateConverter(src_rate=44100, dest_rate=16000,
                         channels=1, bits_per_sample=16)
out = rc.process(pcm_44k)            # bytes，长度随重采样变化

# 位深转换：16bit -> 32bit
bc = audio.BitConverter(src_bits=16, dest_bits=32, channels=1, sample_rate=16000)
out = bc.process(pcm16)

# 声道转换：单声道 -> 双声道
cc = audio.ChannelConverter(src_ch=1, dest_ch=2, sample_rate=16000, bits_per_sample=16)
out = cc.process(pcm_mono)
```

各类参数与只读属性：

| 类                       | 构造参数                                                          | 只读属性                                     |
| ------------------------ | ----------------------------------------------------------------- | -------------------------------------------- |
| `audio.ALC`              | `channels=1, sample_rate=16000, bits_per_sample=16`               | `channels`, `sample_rate`, `bits_per_sample` |
| `audio.RateConverter`    | `src_rate=44100, dest_rate=16000, channels=1, bits_per_sample=16` | `channels`, `bits_per_sample`                |
| `audio.BitConverter`     | `src_bits=16, dest_bits=16, channels=1, sample_rate=16000`        | `channels`, `src_bits`, `dest_bits`          |
| `audio.ChannelConverter` | `src_ch=1, dest_ch=1, sample_rate=16000, bits_per_sample=16`      | `src_ch`, `dest_ch`, `bits_per_sample`       |

> `RateConverter` 的输出长度不固定：`process(buf)` 返回的长度由实现自动决定，最省心；
> 用 `process(buf, out=...)` 时 `out` 至少要容纳
> `esp_ae_rate_cvt_get_max_out_sample_num(输入采样数)` 的上限字节数，否则会抛
> `ValueError`（提示所需字节数）。

## 缓冲区 `audio.Buffer`

```python
buf = audio.Buffer(3200)   # 字节数
print(buf.len)             # 3200
buf.free()                 # 或 deinit() / del buf
```

- 分配在内部 RAM（`MALLOC_CAP_INTERNAL`），16 字节对齐并清零。
- 实现 buffer protocol，可直接传给 `readinto()` / `write()` / `detect()` /
  `process()` / `TTS(data=...)` 等接受缓冲区的接口。
- 只读属性 `len`；`size=0` 时构造一个空缓冲区（不分配）。
- 大缓冲区请自行评估内部 RAM 余量。

## 常量

```python
# 唤醒词检测模式（speech）
speech.DET_MODE_90, speech.DET_MODE_95,
speech.DET_MODE_2CH_90, speech.DET_MODE_2CH_95,
speech.DET_MODE_3CH_90, speech.DET_MODE_3CH_95

# WakeNet 结果（speech）
speech.WAKENET_NO_DETECT, speech.WAKENET_DETECTED, speech.WAKENET_CHANNEL_VERIFIED

# MultiNet 状态（speech）
speech.MN_STATE_DETECTING, speech.MN_STATE_DETECTED, speech.MN_STATE_TIMEOUT

# MultiNet 加载模式（speech）
speech.MN_LOAD_FROM_PSRAM, speech.MN_LOAD_FROM_PSRAM_FLASH, speech.MN_LOAD_FROM_FLASH

# TTS 支付播报（speech）
speech.PAY_MODE_NONE, speech.PAY_MODE_ALIPAY, speech.PAY_MODE_WEIXIN

# AEC 模式（audio）
audio.AEC_MODE_SR_LOW_COST, audio.AEC_MODE_SR_HIGH_PERF,
audio.AEC_MODE_VOIP_LOW_COST, audio.AEC_MODE_VOIP_HIGH_PERF

# ES8389 工作模式（es8389）
es8389.CODEC_MODE_IN, es8389.CODEC_MODE_OUT, es8389.CODEC_MODE_IN_OUT
```

## 注意事项

- **缓冲区格式**：所有传给 `detect()` / `process()` 的数据都必须是小端 `int16` PCM。
  `array('h')`、`bytearray`、`audio.Buffer` 都可用。长度要求：WakeNet 为
  `chunk_size * channels` 个 int16，MultiNet 为 `chunk_size` 个 int16（单声道）。
- **零拷贝条件**：可写且 16 字节对齐才零拷贝，否则复制。追求性能就用 `audio.Buffer`。
- **编解码类型**：`audio.MP3` 仅解码，`audio.OPUS` 支持解码 + 编码；底层只注册了这两种
  编解码，新增其它类型需在 `src/codec/mod_codec_common.c` 里补
  `esp_xxx_dec_register()` / `esp_xxx_enc_register()`（并避开 AAC/MP4 的 `sin_table` 冲突）。
- **编解码 / 音效零拷贝**：`decode()` / `encode()` / `process()` 的输入均以指针直接交给
  底层（零拷贝输入）；输出在内部 16 字节对齐缓冲区中计算。要做整条链路的零拷贝流式
  处理，用 `audio.Pipeline`（效果链 + 设备直传）。`RateConverter` 的输出长度可变。
- **Pipeline 回调**：`set_source` / `set_sink` 传入带 `readinto` / `write` 的设备对象，
  或 Python 可调用对象；`pump()` 单次只处理一段数据，需在循环 / 定时器里反复调用。
- **`Command` 单例**：命令表同一时刻只能由一个实例持有，见上文。
- **`WakeWord.clean()`**：销毁 + 重建模型，不要在逐帧循环里调用；失败后实例需重建。
- **TTS 长句**：按段 `parse()` + `render_next()` 流式播放，段间 `reset()`；避免整句
  `say()` 造成大内存分配。
- **模型就绪**：`model` 分区未烧写或内容非法时，`speech.init()` / 识别器构造会抛
  `OSError`（而不是复位），按错误提示重新烧写分区即可。
- **版本匹配**：模型 / 语音数据需与 component manager 解析到的 esp-sr 版本
  （`espressif/esp-sr`，`^2.0.0`）匹配；`qstrdefs_audio.h` 里仍保留 `render` 的 qstr，
  但 `TTS` 已不再导出 `render()` 方法，请使用 `render_next()`。
