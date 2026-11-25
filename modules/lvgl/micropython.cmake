if(NOT DEFINED ${LV_CONF_DIR})
    set(LV_CONF_DIR ${CMAKE_CURRENT_LIST_DIR})
endif()
if(NOT DEFINED ${LV_CONF_PATH})
    set(LV_CONF_PATH ${CMAKE_CURRENT_LIST_DIR}/lv_conf.h)
endif()

# ---------------------------------------------------------------------------
# 字体选择
#
# build.py 会把 mpconfig.yml 里的配置写进开发板的 mpconfigboard.cmake：
#   set(LVGL_FONTS "font_puhui_14;font_puhui_16")
#   set(LVGL_FONT_DEFAULT "font_puhui_14")
# 这里只编译选中的字体（见 fonts 目录），未配置时沿用原来的 14/16/20 三个字体。
# ---------------------------------------------------------------------------
set(LVGL_FONTS_DIR ${CMAKE_CURRENT_LIST_DIR}/fonts)
file(GLOB LVGL_FONTS_AVAILABLE RELATIVE ${LVGL_FONTS_DIR} ${LVGL_FONTS_DIR}/*.c)
list(TRANSFORM LVGL_FONTS_AVAILABLE REPLACE "\\.c$" "")
string(REPLACE ";" ", " LVGL_FONTS_AVAILABLE_TEXT "${LVGL_FONTS_AVAILABLE}")

if(NOT DEFINED LVGL_FONTS)
    set(LVGL_FONTS font_puhui_14 font_puhui_16 font_puhui_20)
endif()

if(NOT LVGL_FONTS)
    message(FATAL_ERROR "LVGL_FONTS 不能为空，可选字体: ${LVGL_FONTS_AVAILABLE_TEXT}")
endif()
string(REPLACE ";" ", " LVGL_FONTS_TEXT "${LVGL_FONTS}")

set(LVGL_FONT_SOURCES "")
set(LVGL_FONT_DECLARES "")
foreach(font ${LVGL_FONTS})
    list(FIND LVGL_FONTS_AVAILABLE ${font} font_index)
    if(font_index EQUAL -1)
        message(FATAL_ERROR "未知的 LVGL 字体 '${font}'，可选字体: ${LVGL_FONTS_AVAILABLE_TEXT}")
    endif()
    list(APPEND LVGL_FONT_SOURCES ${LVGL_FONTS_DIR}/${font}.c)
    list(APPEND LVGL_FONT_DECLARES "LV_FONT_DECLARE(${font})")
endforeach()
string(JOIN " " LVGL_FONT_DECLARE_FLAGS ${LVGL_FONT_DECLARES})

if(NOT DEFINED LVGL_FONT_DEFAULT)
    list(GET LVGL_FONTS 0 LVGL_FONT_DEFAULT)
endif()
list(FIND LVGL_FONTS ${LVGL_FONT_DEFAULT} font_default_index)
if(font_default_index EQUAL -1)
    message(FATAL_ERROR "LVGL_FONT_DEFAULT '${LVGL_FONT_DEFAULT}' 不在 LVGL_FONTS (${LVGL_FONTS_TEXT}) 中")
endif()

# binding 的 gen_mpy.py 用 gcc -E 预处理 lv_conf.h 生成 lv.font_* 绑定，
# 它只能通过 LV_CFLAGS 拿到字体列表（见 mkrules_usermod.cmake），
# 这样生成的绑定才和实际编译的字体一致。
set(LV_CFLAGS "-DLV_FONT_CUSTOM_DECLARE=${LVGL_FONT_DECLARE_FLAGS}")

# binding/micropython.cmake 在 configure 阶段会用 file(WRITE) 清空生成的 binding 源码。
# 清空后的文件比 lv_mp.c.pp 新，make 就不会重新生成它，增量编译最终链接不到 mp_module_lvgl。
# 这里在 configure 前备份、结束后恢复；没有可恢复内容（旧构建目录残留 0 字节文件）时
# 删掉 .pp，让构建重新生成一次。
set(LV_MP ${CMAKE_BINARY_DIR}/lv_mp.c)
set(LV_MP_BACKUP ${LV_MP}.bak)
set(LV_MP_EXISTED FALSE)

if(EXISTS ${LV_MP})
    set(LV_MP_EXISTED TRUE)
    file(SIZE ${LV_MP} LV_MP_SIZE)
    if(LV_MP_SIZE GREATER 0)
        configure_file(${LV_MP} ${LV_MP_BACKUP} COPYONLY)
    endif()
endif()

include(${CMAKE_CURRENT_LIST_DIR}/binding/micropython.cmake)

if(EXISTS ${LV_MP_BACKUP})
    configure_file(${LV_MP_BACKUP} ${LV_MP} COPYONLY)
elseif(LV_MP_EXISTED)
    file(REMOVE ${LV_MP}.pp)
endif()

# lv_conf.h 里字体声明和默认字体用 #ifndef 保护，这里通过编译宏覆盖，
# 保证所有编译单元（lvgl 内核、binding、字体）看到的是同一份字体列表。
target_compile_definitions(usermod_lvgl INTERFACE
        "LV_FONT_CUSTOM_DECLARE=${LVGL_FONT_DECLARE_FLAGS}"
        "LV_FONT_DEFAULT=&${LVGL_FONT_DEFAULT}"
)

add_library(lvgl_fonts INTERFACE)
target_sources(lvgl_fonts INTERFACE ${LVGL_FONT_SOURCES})
target_link_libraries(usermod_lvgl INTERFACE lvgl_fonts)
