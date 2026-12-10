# 板级硬件描述模板。
#
# 放置位置：
#   有 modules/ 目录时 -> modules/board_config/__init__.py（或 modules/board_config.py）
#   没有 modules/     -> boards/<vendor>/<board>/board_config.py
#
# boarddev 会 import board_config，并把 display / touch 注册到 LVGL。
# 引脚、分辨率、rot、inv 都需要按实际硬件修改。

from machine import I2C, SPI, Pin
from st77xx import ST7789

# ---- 接口 ----
i2c = I2C(0, scl=Pin(9), sda=Pin(8), freq=400_000)
spi = SPI(1, baudrate=80_000_000, sck=Pin(12), mosi=Pin(11))

# ---- 显示 ----
try:
    display = ST7789(
        spi=spi,
        res=(240, 320),  # 也支持 (170,320)/(240,280)/(240,240)/(135,240)
        cs=10,
        dc=45,
        rst=46,
        bl=21,
        rot=0,  # 0/1/2/3，按实际方向调整
        inv=False,  # 颜色反相时改为 True
    )
except Exception as e:
    display = None
    print("Display initialization failed:", e)


# ---- 按键 ----
# 参考仓库中已有板型 board_config 的写法：
# 用 class button，每个键是类属性；业务代码通过 boarddev.button.xxx 访问。
# 默认内部上拉、按下为低电平；若按下为高电平，改用 Pin.PULL_DOWN。
class button:
    a = Pin(39, Pin.IN, Pin.PULL_UP)
    b = Pin(5, Pin.IN, Pin.PULL_UP)
    x = Pin(9, Pin.IN, Pin.PULL_UP)
    y = Pin(4, Pin.IN, Pin.PULL_UP)
    up = Pin(16, Pin.IN, Pin.PULL_UP)
    right = Pin(15, Pin.IN, Pin.PULL_UP)
    down = Pin(14, Pin.IN, Pin.PULL_UP)
    left = Pin(13, Pin.IN, Pin.PULL_UP)
    fn = Pin(0, Pin.IN, Pin.PULL_UP)


# ---- 可按需提供惰性初始化函数 ----
# boarddev 会把 xxx_init() 包成“只初始化一次”的包装。
# 这里以 I2C 传感器为例：
_sensor = None


def sensor_init():
    global _sensor
    if _sensor is not None:
        return _sensor
    try:
        # from my_sensor import MySensor
        # _sensor = MySensor(i2c)
        pass
    except Exception as e:
        print("Sensor initialization failed:", e)
    return _sensor
