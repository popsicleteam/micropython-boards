#define MICROPY_HW_BOARD_NAME "MY-BOARD"
#define MICROPY_HW_MCU_NAME "ESP32-S3"

// 使用外置 USB-UART 时保留；只用原生 USB 时按 base 配置决定
#define MICROPY_HW_ENABLE_UART_REPL (1)

// 默认 I2C0 引脚；machine.I2C(0) 不带参数时会使用
#define MICROPY_HW_I2C0_SCL (9)
#define MICROPY_HW_I2C0_SDA (8)

// 使用 romfs 分区（/rom）时保留
#define MICROPY_VFS_ROM (1)

// 需要固定网络主机名时：
// #define MICROPY_PY_NETWORK_HOSTNAME_DEFAULT "MY-BOARD"
