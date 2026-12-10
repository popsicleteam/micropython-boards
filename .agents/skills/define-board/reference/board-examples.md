# 现有开发板对照

以下内容按仓库当前实际文件整理。复制板型时优先看对应目录的 `mpconfig.yml`、`mpconfigboard.h`、`partitions.csv`、`modules/` 和资源目录。

## 最小 / 基础板

### `boards/espressif/s3-n8r8-pico/`

- `port: esp32`，`base: ESP32_GENERIC_S3`，无 `variant`，`flash: 8MB`
- `modules`: `aioble`、`aiohttp`、`blerepl`、`ntptime`、`utils`
- 没有 `pins.csv`、`modules/`、`romfs/`
- `partitions.csv`: `factory` 从 `0x10000` 开始，大小 `0x1f0000`
- 适合做“只保留基础网络/BLE REPL”的起点。

## 显示 / LVGL

### `boards/espressif/s3-n16r8-lvgl/`

- `base: ESP32_GENERIC_S3`，`variant: SPIRAM_OCT`，`flash: 8MB`
- `modules`: `aioble`、`aiohttp`、`blerepl`、`display/ili9xxx`、`lvgl/esp32`、`ntptime`、`utils`
- `partitions.csv`: `factory 0x570000`
- 没有 `pins.csv`/`modules/`；适合“纯 LVGL + 显示”参考。
- 注意：目录名是 N16R8，但配置里 `flash` 写的是 `8MB`，以实际硬件为准。

### `boards/waveshare/s3-touch-lcd-1.54/`

- `base: ESP32_GENERIC_S3`，`variant: SPIRAM_OCT`，`flash: 16MB`
- `modules`: `aioble`、`aiohttp`、`blerepl`、`display/st77xx`、`lvgl/esp32`、`ntptime`、`utils`
- `devices`: `posture/qmi8658`、`touch/cst8xx`
- `pins.csv`: `MINUS GPIO0`、`BAT_EN GPIO2`、`PLUS GPIO4`、`PWR GPIO5`
- 板级代码是 `modules/board.py`（旧命名，不是 `board_config`）+ `modules/boot.py`
- `partitions.csv`: `factory 0x570000`
- 适合参考：屏幕、触摸、IMU、按键、SD 卡、电源按键。

### `boards/waveshare/s3-touch-lcd-2.8/`

- 配置与 1.54 类似：`ESP32_GENERIC_S3` + `SPIRAM_OCT` + `16MB`
- `modules`: `display/st77xx`、`lvgl/esp32` 等
- `devices`: `others/pcf85063`、`posture/qmi8658`、`touch/cst3xx`
- 使用 `modules/board/__init__.py` 包 + `modules/boot.py`
- 适合参考：RTC、IMU、触摸、SD 卡和 LVGL 初始化。

## 摄像头 / 视觉 AI

### `boards/m5stack/atoms3r-cam/`

- `base: ESP32_GENERIC_S3`，`variant: SPIRAM_OCT`，`flash: 8MB`
- `modules`: `aioble`、`aiohttp`、`blerepl`、`camera`、`utils`、`vision`
- `sdkconfig`: 摄像头 SCCB/DMA/PSRAM 配置
- `pins.csv`: `CAM_EN GPIO18`
- 没有 `modules/`，顶层 `board_config.py` 会被自动 `module("board_config.py")`
- `partitions.csv`: `factory 0x4f0000` + `romfs`
- 适合参考：顶层 `board_config.py`、摄像头使能脚、模型 romfs。

## 全功能板

### `boards/dfrobot/unihiker-k10/`

- `base: ESP32_GENERIC_S3`，`variant: SPIRAM_OCT`，`flash: 16MB`
- `modules`: `aioble`、`aiohttp`、`blerepl`、`camera`、`display/ili9341`、`lvgl/esp32`、`ntptime`、`utils`、`vision`
- `devices`: `others/xl9535`
- `sdkconfig`: PSRAM、摄像头、SCCB
- `partitions.csv`: `factory 0x7f0000` + `romfs`
- `modules/board_config/` 包 + `modules/boot.py`、`example.py`
- 使用 XL9535 扩展 IO 控制屏幕背光和摄像头电源
- 适合参考：ILI9341 屏 + 扩展 IO + 摄像头 + 模型 romfs。

## 空目录 / 未完成目录

任何 `<vendor>/<board>/` 目录如果没有 `mpconfig.yml`，`build.py` 都不会把它当作自定义板。要新增板，先补齐 `mpconfig.yml`、`mpconfigboard.h` 等文件，再执行构建。
