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
idf_build_get_property(PYTHON PYTHON)
# Two files with small changes, as copies in the build folder (tools/patch.py).
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
set(PATCH ${CMAKE_CURRENT_LIST_DIR}/../../tools/patch.py)
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    file(MAKE_DIRECTORY ${GEN})
    foreach(name sfx.c intro.c)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${UP}/wipeout/${name} ${PATCH})
        execute_process(COMMAND ${PYTHON} ${PATCH} ${UP}/wipeout/${name} ${GEN}/${name} COMMAND_ERROR_IS_FATAL ANY)
        list(REMOVE_ITEM engine ${UP}/wipeout/${name})
        list(APPEND engine ${GEN}/${name})
    endforeach()
endif()
set(port port/wo_render.c port/wo_cull.c port/wo_autorun.c port/wo_os_esp.c port/wo_input.c port/wo_tanmatsu.c port/wo_crash.c)

idf_component_register(
    SRCS ${engine} ${port}
    INCLUDE_DIRS port
    PRIV_INCLUDE_DIRS ${UP} ${UP}/libs ${UP}/wipeout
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
    "-Wl,--wrap=object_draw"
    "-Wl,--wrap=track_draw"
    "-Wl,--wrap=sfx_music_play"
    "-Wl,--wrap=sfx_set_external_mix_cb")
