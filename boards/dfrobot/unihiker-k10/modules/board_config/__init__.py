import time

import camera
from ili9341 import ILI9341
from machine import I2C, SPI, Pin
from xl9535 import DIR_OUTPUT, XL9535

# ---- 接口 ----
i2c = I2C(0, scl=Pin(48), sda=Pin(47), freq=400_000)
spi = SPI(1, baudrate=80_000_000, sck=Pin(12), mosi=Pin(21))

xl = XL9535(i2c)

# ---- 显示 ----
try:
    display = ILI9341(spi=spi, dc=13, cs=14)
except Exception as e:
    display = None
    print("Display initialization failed:", e)
xl.pin_mode(0, DIR_OUTPUT)
xl.digital_write(0, True)


def camera_init(framesize=camera.FRAME_QVGA, flip=0, mirror=0, **kwargs):
    xl.pin_mode(1, DIR_OUTPUT)
    xl.digital_write(1, False)
    time.sleep_ms(10)
    xl.digital_write(1, True)
    time.sleep_ms(20)
    try:
        camera.init(
            framesize=framesize,
            d0=8,
            d1=10,
            d2=11,
            d3=9,
            d4=18,
            d5=16,
            d6=15,
            d7=6,
            vsync=4,
            href=5,
            pclk=17,
            xclk=7,
            i2c_port=0,
            **kwargs,
        )
        camera.flip(flip)
        camera.mirror(mirror)
        return camera
    except Exception as e:
        camera_deinit()
        print("Camera initialization failed", e)
    return False


def camera_deinit():
    return camera.deinit()
