# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: MIT
idf_component_register(
    SRCS "main.c"
    PRIV_REQUIRES esp_app_format nvs_flash badge-bsp pax-gfx wipeout tpk_audio tpk_sdlog
    INCLUDE_DIRS "."
)
if(WO_RELEASE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE WO_RELEASE=1)
endif()
