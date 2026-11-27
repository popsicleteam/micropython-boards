import gc
import time

import boarddev
import espdl
import image
from machine import Pin


# ============================================================
# 板级初始化
# ============================================================
boarddev.display.set_rotation(3)
boarddev.camera_init()

# ============================================================
# 按键
# ============================================================
DEBOUNCE_MS = 200

button_a = Pin(0, Pin.IN, Pin.PULL_UP)
toggle_request = False
last_toggle_ms = 0


def button_a_irq(_pin):
    global toggle_request
    toggle_request = True


button_a.irq(trigger=Pin.IRQ_FALLING, handler=button_a_irq)

# ============================================================
# 初始化AI
# ============================================================
det = espdl.ESPDet("/rom/espdet_pico_224_224_face.espdl", score=0.5, nms=0.7)

ai_enabled = True

# ------------------------------------------------------------
# 两个 buffer 都只创建一次，整条链路零分配
#   img_jpeg      : 32B 对齐，接 camera.snapshot 写入的 JPEG 码流
#   img_out       : 32B 对齐的 Image，decode 原地写入像素
# ------------------------------------------------------------
width, height = boarddev.camera.framesize()
img_buf = bytearray(width * height * 2)
mv_buf = memoryview(img_buf)
img = image.Image(width, height, image.RGB565, buffer=mv_buf)


# ============================================================
# 主循环：零分配
# ============================================================
fps = 0
frame_count = 0
last_fps_ms = time.ticks_ms()

gc.collect()
while True:
    if toggle_request:
        toggle_request = False
        now = time.ticks_ms()
        if time.ticks_diff(now, last_toggle_ms) >= DEBOUNCE_MS:
            last_toggle_ms = now
            ai_enabled = not ai_enabled

    if boarddev.camera.snapshot(buffer=mv_buf):
        if ai_enabled:
            for x, y, w, h, score, category in det.detect(img):
                img.draw_rectangle(x, y, w, h, color=255, thickness=1)

        img.draw_string(0, 0, "FPS:%.1f" % fps, color=(255, 255, 255))
        boarddev.display.blit(0, 0, width, height, img)
        frame_count += 1

    now = time.ticks_ms()
    elapsed = time.ticks_diff(now, last_fps_ms)
    if elapsed >= 1000:
        fps = frame_count * 1000.0 / elapsed
        frame_count = 0
        last_fps_ms = now
