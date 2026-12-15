---
name: define-board
description: 在 micropython-boards 仓库中新增或修改自定义开发板时使用。说明 boards/<vendor>/<board>/ 的目录结构与必需文件、mpconfig.yml 各字段、mpconfigboard.h/pins.csv/partitions.csv 写法、模块与设备选择、LVGL 字体、romfs 与分区数据，以及 build.py 的覆盖、合并和构建规则。当需要为新硬件创建固件配置、复制现有板型或排查板级构建错误时加载本 skill。
---

# 定义新的 MicroPython 开发板

本仓库的自定义开发板统一放在 `boards/<vendor>/<board>/`。`build.py` 会先把上游 base 板复制到 `build/<port>/<board>/micropython/ports/<port>/boards/<board>/`，再用自定义目录**覆盖**它，最后调用 MicroPython 的 make 流程编译。

所有路径都相对于仓库根目录。先读 `build.py` 中 `build()`、`ensure_board()`、`ensure_modules()`、`ensure_sdkconfig()`、`make_merged_firmware()` 这几个函数，下面总结的行为都来自它们。

## 什么时候用

- 新硬件需要一套 MicroPython 固件配置。
- 要复制某个现有板型，改引脚、屏幕、Flash 或分区。
- 要增加板级 Python 初始化代码、romfs 资源、模型/语音数据分区。
- 编译时出现找不到模块、分区表不生效、romfs 没合并、板级头文件不生效等问题。

## 先收集硬件信息

在改配置前，先确认这些信息，缺少时先向用户询问，不要猜：

- **MCU / 模组**：ESP32-S3、ESP32、Flash 大小（4/8/16MB）、PSRAM 类型（Quad/Octal/无）。
- **USB / REPL**：是否使用外置 USB-UART（决定 `MICROPY_HW_ENABLE_UART_REPL`）。
- **屏幕**：驱动芯片（ST7735/ST7789/ILI9341）、分辨率、SPI host、SCK/MOSI/CS/DC/RST/BL 引脚、`rotation`、是否需要 inversion、背光有效电平。
- **输入**：按键/摇杆/触摸的 GPIO、上拉还是下拉、按下电平。
- **外设**：摄像头、IMU、温湿度、RTC、SD 卡、音频 codec、扩展 IO。
- **资源分区**：是否需要 romfs（字体/模型/网页等）、是否需要独立的模型或语音数据分区。

## 选择最接近的参考板

不要从零手写全部文件，先复制一个硬件最接近的板型，再改配置。各类参考见 `reference/board-examples.md`：

| 需求             | 优先参考                                                                |
| ---------------- | ----------------------------------------------------------------------- |
| 最小可用板       | `boards/espressif/s3-n8r8-pico/`                                        |
| 屏幕 + LVGL      | `boards/espressif/s3-n16r8-lvgl/`、`boards/waveshare/s3-touch-lcd-2.8/` |
| 摄像头 + 视觉 AI | `boards/m5stack/atoms3r-cam/`                                           |

推荐流程：

1. 复制最接近的板目录到 `boards/<vendor>/<board>/`。
2. 改 `mpconfig.yml`、`mpconfigboard.h`，删除不需要的模块/设备/资源。
3. 按需调整 `partitions.csv`、`pins.csv`、`modules/`、`romfs/`、分区数据目录。
4. 执行 `./build.py <vendor>/<board>`，检查生成的 `manifest.py`、`sdkconfig.board` 和固件。
5. `--clean` 重新编译，确认不是旧构建缓存导致的假象。

## 1. 目录结构

```
boards/<vendor>/<board>/
├── mpconfig.yml              # 必需：没有它 build.py 不会把这里当自定义板
├── mpconfigboard.h           # 建议提供：会整体覆盖 base 的同名头文件
├── partitions.csv            # 可选：自定义分区表，同时决定 Flash 大小
├── pins.csv                  # 可选：给 Pin("NAME") 用的引脚别名
├── modules/                  # 可选：板级 Python 代码，整体被 freeze
│   ├── boot.py
│   ├── example.py
│   └── board_config/
│       └── __init__.py
├── romfs/                    # 可选：编成 romfs 镜像，写入 romfs 分区
├── <partition-name>/         # 可选：原始数据，按分区名写入对应偏移
│   └── one-file.bin
├── manifest.py               # 可选/高级：build.py 会向构建副本追加内容
└── sdkconfig.board           # 可选：额外的 ESP-IDF 配置
```

要点：

- `boards/<vendor>/<board>` 只要求存在 `mpconfig.yml`；空目录不会成为有效板。
- `<vendor>` 只是目录名，可以是独立的 git 仓库（可自带 README 和 `.git`）。
- `mpconfig.yml` 的 `banner` 不要写成中文长句，REPL 横幅建议保持简短 ASCII。
- `romfs/`、`*_data/`、`*.md` 不会复制进构建目录；其中 `romfs/` 和与分区同名的目录只会在最终合并固件时使用。其他文件（`pins.csv`、`partitions.csv`、`mpconfigboard.h`、`mpconfigboard.cmake`、`manifest.py`、`modules/` 等）会被覆盖复制。

## 2. `mpconfig.yml`

`build.py` 读取的字段如下（全部以实际代码为准）：

| 字段                | 必需 | 类型        | 说明                                                                                                              |
| ------------------- | ---- | ----------- | ----------------------------------------------------------------------------------------------------------------- |
| `port`              | 是   | string      | 目前本仓示例全部是 `esp32`。其他 port 需要先补 `build.py` 的对应逻辑。                                            |
| `base`              | 是   | string      | 上游 base 板目录名，要求存在于 `micropython/ports/<port>/boards/<base>`，如 `ESP32_GENERIC_S3`、`ESP32_GENERIC`。 |
| `variant`           | 否   | string      | 传给 make 的 `BOARD_VARIANT`，例如 `SPIRAM_OCT`。必须与 base 的 variant 文件匹配。                                |
| `flash`             | 否   | string      | `4MB` / `8MB` / `16MB`。**只有存在 `partitions.csv` 时才用于生成 Flash 大小配置**。                               |
| `banner`            | 否   | string      | REPL 横幅；可带 `\x1b[...m` 转义。                                                                                |
| `modules`           | 否   | list        | 编译进固件的模块，解析规则见下文。                                                                                |
| `devices`           | 否   | list        | `modules/devices/` 下的驱动，按路径 include。                                                                     |
| `sdkconfig`         | 否   | map         | 额外的 ESP-IDF 配置，键名不要带 `CONFIG_`。                                                                       |
| `lvgl_fonts`        | 否   | list/string | 选择 `modules/lvgl/fonts/*.c` 中的字体。                                                                          |
| `lvgl_font_default` | 否   | string      | 默认字体，必须出现在 `lvgl_fonts` 中；缺省取列表第一项。                                                          |

最小示例：

```yaml
port: esp32
base: ESP32_GENERIC_S3
variant: SPIRAM_OCT
flash: 16MB
banner: \x1b[1mVENDOR\x1b[0m BOARD
modules:
  - aioble
  - aiohttp
  - blerepl
  - display/st77xx
  - lvgl/esp32
  - ntptime
  - utils
devices:
  - others/button
  - touch/cst8xx
sdkconfig:
  FREERTOS_HZ: 1000
  SCCB_HARDWARE_I2C_PORT0: True
  ESP_DEFAULT_CPU_FREQ_MHZ: 240
lvgl_fonts:
  - font_puhui_16
lvgl_font_default: font_puhui_16
```

### `modules` 的解析规则

`ensure_modules()` 按顺序处理每个条目：

1. `modules/<路径>` 存在 → `include(".../modules/<路径>")`（例如 `display/st77xx`、`lvgl/esp32`、`camera`、`vision`、`utils`、`blerepl`、`audio`）。
2. 否则 `boards/<路径>` 存在 → `include(".../boards/<路径>")`（例如 `<vendor>/extmod`）。
3. 否则当作 micropython-lib 包 → `require("<路径>")`（例如 `aioble`、`aiohttp`、`ntptime`）。

当前仓库可直接使用的本地模块：

- 显示：`display/st77xx`（ST7735/ST7789）、`display/ili9341`
- LVGL：`lvgl`（完整绑定）、`lvgl/esp32`（ESP32 端口 + 驱动）
- 视觉/相机：`camera`、`vision`
- 音频/语音：`audio`（`speech`/`audio`/`es8389`）
- 通用：`utils`、`app`、`blerepl`
- 板卡扩展：`<vendor>/extmod`

### `devices` 的解析规则

只检查 `modules/devices/<路径>` 是否存在；**路径写错会被静默忽略**，不会报错。当前可用：

- `others/button`、`others/pcf85063`、`others/servo`、`others/ultrasonic`、`others/xl9535`
- `posture/mmc5603`、`posture/qmi8658`
- `sensor/cht8320`、`sensor/zsmp4015g3`
- `touch/cst3xx`、`touch/cst8xx`、`touch/ft6x36`、`touch/xpt2046`

### `sdkconfig` 的转换规则

- `True` → `CONFIG_KEY=y`
- `False` → `CONFIG_KEY=`（空值）
- 字符串且不是 `"y"` → 加双引号，如 `CONFIG_KEY="value"`
- 数字 → 原样写入

常用配置可从 `boards/dfrobot/unihiker-k10/mpconfig.yml` 和 `boards/m5stack/atoms3r-cam/mpconfig.yml` 复制，包括 PSRAM、CPU 频率、摄像头 DMA、SCCB、音频模型等。

### `lvgl_fonts`

可用字体：`font_puhui_14`、`font_puhui_16`、`font_puhui_18`、`font_puhui_20`、`font_puhui_22`、`font_puhui_24`。`build.py` 会校验名称并写入构建副本的 `mpconfigboard.cmake`。字体不是必需的；不使用 LVGL 中文界面时不要加。

> `build.py` 用 `re.sub(r"[^A-Za-z0-9]+", "_", "<vendor>/<board>")` 生成构建名。`blocklay/arcade` 会变成 `blocklay_arcade`，构建目录是 `build/esp32/blocklay_arcade/`。目录名里的 `-`、`.` 不会出现在 make 的 `BOARD` 变量里。

## 3. `mpconfigboard.h`

建议每个自定义板都提供。它会被原样复制到构建目录，并**整体替换 base 的同名文件**，所以 base 里需要的定义必须在这里重复写一遍（典型是 I2C0、UART REPL、VFS）。

```c
#define MICROPY_HW_BOARD_NAME "MY-BOARD"
#define MICROPY_HW_MCU_NAME "ESP32-S3"

#define MICROPY_HW_ENABLE_UART_REPL (1)

#define MICROPY_HW_I2C0_SCL (9)
#define MICROPY_HW_I2C0_SDA (8)

#define MICROPY_VFS_ROM (1)
```

- `MICROPY_HW_BOARD_NAME` 是 REPL 里显示的名字，和目录名无关；可以带空格/符号。
- 使用外置 USB-UART 时通常需要 `MICROPY_HW_ENABLE_UART_REPL (1)`；只用原生 USB 时按 base 的实际配置决定。
- 有 I2C 外设时设置默认 I2C0 引脚；`machine.I2C(0)` 不传引脚时会用到它们。
- 使用 romfs 时加 `MICROPY_VFS_ROM (1)`，让 `/rom` 可挂载。
- `build.py` 会自动在文件开头加 `MICROPY_HW_BOARD_NAME` 的 undef、在末尾加 banner 定义，**不要手写这些自动生成的内容**。
- 需要网络主机名时加 `MICROPY_PY_NETWORK_HOSTNAME_DEFAULT`。

## 4. `partitions.csv`

只要板目录里有 `partitions.csv`，`build.py` 就会自动生成：

- `CONFIG_ESPTOOLPY_FLASHSIZE="<flash>"`
- `CONFIG_ESPTOOLPY_FLASHSIZE_<flash>=y`
- `CONFIG_PARTITION_TABLE_CUSTOM=y`
- 分区表文件名指向构建副本里的 `boards/<board>/partitions.csv`

因此 `mpconfig.yml` 的 `flash` 必须和实际 Flash 一致，否则会出现“烧录成功但不启动/分区越界”。

16MB + romfs 的最小示例：

```csv
# Name,   Type, SubType, Offset,   Size,     Flags
nvs,      data, nvs,     0x9000,   0x6000,
phy_init, data, phy,     0xf000,   0x1000,
factory,  app,  factory, 0x10000,  0x7f0000,
romfs,    data, 0x8f,    0x800000, 0x1f0000,
```

规则：

- 分区表自身的位置由 ESP-IDF 决定，不要在这里写。
- 第一个 app 通常从 `0x10000` 开始。
- 各分区不能重叠；最后一个分区的结束地址不能超过 Flash 总大小。16MB 板要保证所有结束地址 ≤ `0x1000000`。
- `romfs` 的 `SubType` 用 `0x8f`；没有 `romfs` 分区时，`romfs/` 目录不会被合并。
- 需要额外原始数据时，新建与分区名**完全一致**的目录，例如：

```csv
model,       data, spiffs,  0x7e8000, 0x320000,
voice_data,  data, 0x40,    0xb08000, 0x2d0000,
```

- `voice_data/` 目录里只能放一个文件（`.DS_Store` 除外），否则构建直接报错。
- `model` 这种 `spiffs` 分区不是“原始数据目录”的典型用法；若要放模型文件，参考仓库中带 `romfs/` 和 `voice_data/` 的已有板型布局。
- `romfs/` 由 `mpremote romfs` 打包成 `romfs.img`；其他同名目录按原始字节合并。
- 合并结果输出为 `build/<port>/<board>/merged_<firmware>`（通常是 `merged_firmware.bin`）。`deploy.py` 优先烧 `merged_*`。
- 修改分区表后务必 `--clean`，并检查最后一次分区结束地址和 app 大小。

## 5. `pins.csv`

用于给 `machine.Pin("NAME")` 提供别名，格式是“别名, GPIO 编号”：

```csv
A,       GPIO0
LED,     GPIO3
BUTTON,  GPIO14
```

- 参考 `boards/waveshare/s3-touch-lcd-1.54/pins.csv`、`boards/m5stack/atoms3r-cam/pins.csv`。
- 别名在 C 层生成，名字要唯一；不要和已有 GPIO 宏冲突。
- 不需要别名时可以不提供，代码里直接写 `Pin(14)`。
- `pins.csv` 会被复制进构建目录，由上游 make-pins 流程处理；它不参与 `build.py` 的分区合并。

## 6. 板级 Python 代码与 `board_config`

### 放置位置规则

`ensure_modules()` 的行为决定了 Python 文件放哪里：

- **有 `modules/` 目录**：执行 `freeze("modules")`，`modules/` 下所有 `.py` 都会被冻结。此时顶层的 `board_config.py`、`boot.py`、`main.py`、`example.py` **不会**被自动冻结。请把启动/示例/板级配置都放进 `modules/`。
- **没有 `modules/` 目录**：顶层存在的 `board_config.py`、`boot.py`、`main.py`、`example.py` 会分别执行 `module("...")` 被冻结。

优先使用 `modules/` 目录，结构更清晰，也是现有板型的主流做法。

### `board_config` 约定

运行时的 `boarddev`（`modules/utils/boarddev.py`）会尝试 `import board_config`，并把其中的 `display`、`touch` 等对象注册进 LVGL。建议：

- 板级目录有 `modules/` 时，用 `modules/board_config/__init__.py` 包，或 `modules/board_config.py`。
- 板级目录没有 `modules/` 时，用顶层 `board_config.py`。
- 在 `board_config` 中创建 `i2c`、`spi`、`display`、按键类 `button`，并提供 `xxx_init()` / `xxx_deinit()` 函数；`boarddev` 会把 `xxx_init` 包成惰性初始化。
- 可选的 LVGL 开关：`lvgl_display`、`display_doublebuffer`、`display_factor`、`touch_max_point`，参考 `modules/utils/boarddev.py`。

显示与按键的最小写法（完整模板见 `templates/board_config.py`）：

```python
from machine import I2C, SPI, Pin
from st77xx import ST7789

i2c = I2C(0, scl=Pin(9), sda=Pin(8), freq=400_000)
spi = SPI(1, baudrate=80_000_000, sck=Pin(12), mosi=Pin(11))

display = ST7789(
    spi=spi,
    res=(240, 320),
    cs=10,
    dc=45,
    rst=46,
    bl=21,
    rot=0,
    inv=False,
)


# 按键：每个键是类属性
class button:
    a = Pin(0, Pin.IN, Pin.PULL_UP)
    b = Pin(1, Pin.IN, Pin.PULL_UP)
```

按键不要写成字典。业务代码通过 `boarddev.button.a` / `boarddev.button.b` 访问；有多颗按键时继续在 `class button` 里加类属性（如 `up`、`down`、`left`、`right`、`x`、`y`、`fn`）。

注意：

- 驱动类名是 `ST7789`、`ST7735`、`ILI9341`（全大写），不是 `St7789`。`ST7789` 支持的分辨率包括 `(240, 320)`、`(170, 320)`、`(240, 280)`、`(240, 240)`、`(135, 240)`。
- `ST77XX` 的关键字参数：`spi`、`res`、`cs`、`dc`、`rst`、`bl`、`rot`、`bgr`、`inv`。按键默认按内部上拉、按下为低电平设计。
- `display/st77xx` 模块会被 `modules` 里的 `display/st77xx` 冻结为 `st77xx`；`display/ili9341` 会同时冻结 `st77xx` 和 `ili9341`。
- `boot.py` 可用于启动 BLE REPL、电源管理、自动启动菜单等；参考 `boards/waveshare/s3-touch-lcd-1.54/modules/boot.py`
- `example.py` 是板级演示，建议保留一个能验证屏幕/按键/主要外设的最小示例。

## 7. 构建、烧录与发布

```bash
./build.py <vendor>/<board>
./build.py <vendor>/<board> --clean
./build.py <vendor>/<board> --deploy
./build.py <vendor>/<board> --release
```

- 构建目录：`build/<port>/<sanitized-board>/`，其中 `sanitized-board = re.sub("[^A-Za-z0-9]+", "_", "<vendor>/<board>")`。
- 固件通常在 `build/<port>/<sanitized-board>/firmware.bin`；有 romfs/分区数据时还会生成 `merged_firmware.bin`。
- `--deploy [-p PORT] [--erase]` 会调用 `deploy.py`，ESP32 走 `esptool.py`，优先烧合并后的固件。
- `--release` 会把固件打包到 `release/<port>/<board>_<日期>.zip`。
- 修改 `base`、`partitions.csv`、`flash` 或模块列表后，先 `--clean`。

### 构建后检查清单

- [ ] `build/<port>/<board>/.../manifest.py` 里有预期的 `include(...)` / `require(...)`；`devices` 写错时这里会缺少对应 include。
- [ ] `sdkconfig.board` 里有正确的 `CONFIG_ESPTOOLPY_FLASHSIZE_*`、分区表路径和自定义项。
- [ ] `mpconfigboard.cmake` 里有 `set(MICROPY_FROZEN_MANIFEST ...)`，使用 LVGL 字体时还有 `set(LVGL_FONTS ...)`。
- [ ] 分区表没有重叠，结束地址不超过 Flash 大小。
- [ ] 有 `romfs/` 时生成了 `romfs.img` 和 `merged_firmware.bin`。
- [ ] 固件文件存在，串口日志里的板名、Flash 大小、PSRAM 与预期一致。

## 8. 常见坑

- **直接改 `micropython/` 源码不会进固件**：`build.py` 每次从 `micropython/` 复制到 `build/<port>/<board>/micropython/`。要改上游行为，改 `build.py` 或自定义板目录。
- **`mpconfigboard.h` 是替换不是合并**：自定义文件存在时 base 的整个头文件被覆盖。缺少 `MICROPY_HW_ENABLE_UART_REPL`、I2C0 等定义时，会出现 REPL 不工作或 I2C 初始化失败。
- **目录名 ≠ 板名**：REPL 显示的是 `MICROPY_HW_BOARD_NAME`，构建目录用的是 sanitized 路径。排查时不要把两者混用。
- **有 `modules/` 时顶层 Python 文件不会冻结**：把 `boot.py`、`board_config.py` 放进 `modules/`，否则启动逻辑不生效。
- **`devices` 路径写错不报错**：只检查目录是否存在，写错就静默跳过。构建后检查 `manifest.py`。
- **`flash` 没配或配错**：只有 `partitions.csv` 存在时才会用 `flash`；Flash 大小与分区表不匹配会导致启动失败。
- **分区数据目录只能放一个文件**：`partition_data_files()` 对每个与分区同名的目录只接受一个文件（忽略 `.DS_Store`），多个文件会直接报错退出。
- **`romfs/` 不会复制进构建目录**：它由 `make_merged_firmware()` 从源板目录单独打包并合并；不要期望在 `build/.../boards/<board>/romfs/` 里看到它。
- **`lvgl_fonts` 名称必须精确**：只接受 `modules/lvgl/fonts/` 下已有的 `.c` 文件名（不含 `.c`），否则 `build.py` 直接 `SystemExit(1)`。
- **base variant 必须匹配**：例如 `ESP32_GENERIC_S3` 才有 `mpconfigvariant_SPIRAM_OCT.cmake`；给不支持该 variant 的 base 配 `variant` 会编译失败。
- **不要直接修改 build 目录里的生成文件**：它们是每次构建产物；要持久化就改源板目录或 `build.py`。

## 9. 模板与参考

- `templates/mpconfig.yml` —— 常用字段和模块/设备/字体示例。
- `templates/mpconfigboard.h` —— 板名、MCU、UART REPL、I2C0、VFS_ROM。
- `templates/partitions.csv` —— 16MB + romfs 的最小分区表。
- `templates/board_config.py` —— 屏幕、I2C/SPI、按键字典、init 函数骨架。
- `reference/board-examples.md` —— 现有板型逐项对照，按需求选择复制对象。

创建或修改后，至少运行一次 `./build.py <vendor>/<board>` 验证；如果无法编译（缺少 ESP-IDF 环境等），明确说明未验证的原因，不要声称构建通过。
