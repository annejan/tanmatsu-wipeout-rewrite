# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: MIT
#
# wipEout Rewrite as an ESP-IDF component. The engine is the submodule
# wipeout-rewrite/, unchanged. The port replaces its platform_*.c
# (port/wo_tanmatsu.c) and render_*.c (port/wo_render.c).

set(UP ${CMAKE_CURRENT_LIST_DIR}/wipeout-rewrite/src)
if(NOT EXISTS ${UP}/system.c)
    message(FATAL_ERROR "wipeout-rewrite is missing. Run: git submodule update --init")
endif()

file(GLOB engine ${UP}/wipeout/*.c)
list(APPEND engine ${UP}/input.c ${UP}/mem.c ${UP}/system.c ${UP}/types.c ${UP}/utils.c)
set(port port/wo_render.c port/wo_os_esp.c port/wo_input.c port/wo_tanmatsu.c port/wo_crash.c)

idf_component_register(
    SRCS ${engine} ${port}
    INCLUDE_DIRS port
    PRIV_INCLUDE_DIRS ${UP} ${UP}/libs
    PRIV_REQUIRES badge-bsp esp_timer esp_pm bootloader_support tpk_display tpk_audio tpk_sdlog tpk_badge_hid
    LDFRAGMENTS linker.lf
)

# -std=gnu17: C23 makes "()" mean "no arguments".
set_source_files_properties(${engine} PROPERTIES COMPILE_OPTIONS
    "-w;-O2;-std=gnu17;-fno-math-errno;-fsingle-precision-constant;-fpermissive;-include;${CMAKE_CURRENT_LIST_DIR}/port/wo_prefix.h")
set_source_files_properties(port/wo_render.c PROPERTIES COMPILE_OPTIONS
    "-O2;-std=gnu17;-fno-math-errno;-fsingle-precision-constant;-Wno-missing-braces;-Wno-parentheses")

if(WO_RELEASE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE WO_RELEASE=1)
endif()

target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=exit"
    "-Wl,--wrap=esp_panic_handler"
    "-Wl,--wrap=sfx_music_play"
    "-Wl,--wrap=sfx_set_external_mix_cb")
