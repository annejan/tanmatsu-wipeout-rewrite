// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// wipEout Rewrite for the Tanmatsu: brings up the badge, reports a crash of
// the previous run, finds the game's data on the SD card and starts the game
// (components/wipeout).

#include <stdio.h>
#include <sys/stat.h>

#include "bsp/device.h"
#include "bsp/display.h"
#include "bsp/input.h"
#include "bsp/storage.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "pax_fonts.h"
#include "pax_gfx.h"
#include "pax_text.h"
#include "tpk_audio.h"
#include "tpk_sdlog.h"
#include "wo_crash.h"
#include "wo_tanmatsu.h"

static const char TAG[] = "main";

// A full screen with a title, a text and a line at the bottom. Only while the
// game does not draw.
static void show_screen(const char* text, const char* footer) {
    size_t                       width = 0, height = 0;
    bsp_display_color_format_t   format = 0;
    bsp_display_endianness_t     endian = 0;
    pax_buf_t                    fb     = {0};
    if (bsp_display_get_parameters(&width, &height, &format, &endian) != ESP_OK) {
        return;
    }
    pax_buf_init(&fb, NULL, width, height, PAX_BUF_16_565RGB);
    pax_buf_reversed(&fb, endian == BSP_DISPLAY_ENDIAN_BIG);
    switch (bsp_display_get_default_rotation()) {
        case BSP_DISPLAY_ROTATION_90: pax_buf_set_orientation(&fb, PAX_O_ROT_CCW); break;
        case BSP_DISPLAY_ROTATION_180: pax_buf_set_orientation(&fb, PAX_O_ROT_HALF); break;
        case BSP_DISPLAY_ROTATION_270: pax_buf_set_orientation(&fb, PAX_O_ROT_CW); break;
        default: break;
    }
    pax_background(&fb, 0xFF000000);
    pax_draw_text(&fb, 0xFFF0C020, pax_font_sky_mono, 24, 48, 40, "wipEout");
    pax_draw_text(&fb, 0xFFFFFFFF, pax_font_sky_mono, 16, 48, 80, text);
    pax_draw_text(&fb, 0xFFA0A0A0, pax_font_sky_mono, 16, 48, pax_buf_get_height(&fb) - 56, footer);
    bsp_display_blit(0, 0, width, height, pax_buf_get_pixels(&fb));
    bsp_display_wait(UINT32_MAX);
    pax_buf_destroy(&fb);
}

// Shows a message until a key goes down, then returns to the launcher.
static void fatal_message(const char* message) {
    ESP_LOGE(TAG, "%s", message);
    tpk_sdlog_flush();
    show_screen(message, "Press any key to return to the launcher");
    QueueHandle_t queue = NULL;
    if (bsp_input_get_queue(&queue) == ESP_OK) {
        // A key that was down when the game stopped is released about now.
        vTaskDelay(pdMS_TO_TICKS(500));
        xQueueReset(queue);
        bsp_input_event_t event;
        while (xQueueReceive(queue, &event, portMAX_DELAY) == pdTRUE) {
            if (event.type == INPUT_EVENT_TYPE_SCANCODE &&
                (event.args_scancode.scancode & BSP_INPUT_SCANCODE_RELEASE_MODIFIER) == 0) {
                break;
            }
        }
    }
    tpk_sdlog_stop();
    bsp_device_restart_to_launcher();
}

// A card that was busy in the launcher a moment ago can need a second try.
static esp_err_t mount_sd_card(void) {
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 3; attempt++) {
        err = bsp_storage_mount(BSP_STORAGE_TYPE_SDCARD, WO_SD_MOUNT);
        if (err == ESP_OK) {
            return ESP_OK;
        }
        ESP_LOGW(TAG, "SD mount attempt %d failed: %s", attempt + 1, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    return err;
}

static bool exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

// A file that only the PC version has, and some from the PlayStation's CD.
static const char* missing_file(void) {
    static const char* const files[] = {
        "common/allsh.prm", "common/msdos.prm", "sound/wipeout.vb", "textures/drfonts.cmp", "track02/scene.prm",
    };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        char path[64];
        snprintf(path, sizeof(path), WO_DATA_DIR "/%s", files[i]);
        if (!exists(path)) {
            return files[i];
        }
    }
    return NULL;
}

// The keys, for a few seconds or until one goes down.
static void show_controls(void) {
    show_screen("Up, Down      nose down, nose up\n"
                "Left, Right   steer\n"
                "X             thrust, select in menus\n"
                "C, V          air brake left, right\n"
                "Z             fire\n"
                "A             change the view\n"
                "Enter, Esc    pause\n"
                "Volume keys   volume\n"
                "Power button  leave the game\n\n"
                "Change them in Options, Controls.",
                "Press any key to start");
    QueueHandle_t queue = NULL;
    struct stat   st;
    if (stat(WO_DATA_DIR "/autorun.txt", &st) == 0 || bsp_input_get_queue(&queue) != ESP_OK) {
        return;
    }
    xQueueReset(queue);
    const TickType_t  start = xTaskGetTickCount();
    bsp_input_event_t event;
    while (xTaskGetTickCount() - start < pdMS_TO_TICKS(6000)) {
        if (xQueueReceive(queue, &event, pdMS_TO_TICKS(100)) == pdTRUE && event.type == INPUT_EVENT_TYPE_SCANCODE &&
            (event.args_scancode.scancode & BSP_INPUT_SCANCODE_RELEASE_MODIFIER) == 0) {
            break;
        }
    }
}

void app_main(void) {
    const bool crashed = crash_pending();

    esp_err_t res = nvs_flash_init();
    if (res == ESP_ERR_NVS_NO_FREE_PAGES || res == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    const bsp_configuration_t bsp_configuration = {
        .display =
            {
                .requested_color_format = BSP_DISPLAY_COLOR_FORMAT_16_565RGB,
                .num_fbs                = 2,  // the PPA draws into one while the other is on screen
            },
    };
    res = bsp_device_initialize(&bsp_configuration);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize the BSP: %s", esp_err_to_name(res));
        return;
    }

    if (mount_sd_card() != ESP_OK) {
        if (crashed) {
            bsp_device_restart_to_launcher();
        }
        fatal_message("No SD card found.\n\nThe game's data goes in the folder " WO_FOLDER "\non the SD card.");
        return;
    }

#ifndef WO_RELEASE
    mkdir(WO_DATA_DIR, 0777);
    tpk_sdlog_start(WO_DATA_DIR "/log.txt", WO_DATA_DIR "/log.old.txt");
#endif
    esp_log_level_set("BADGE_HID_HOST", ESP_LOG_WARN);

    char elf[17];
    esp_app_get_elf_sha256(elf, sizeof(elf));
    ESP_LOGI(TAG, "wipEout Rewrite for Tanmatsu %s, ELF %s, reset reason %d", esp_app_get_description()->version, elf,
             (int)esp_reset_reason());
    if (crashed) {
        // This run only reports the crash of the previous one (wo_crash.c).
        crash_report();
        tpk_sdlog_flush();
        tpk_sdlog_stop();
        bsp_device_restart_to_launcher();
        return;
    }

    const char* missing = missing_file();
    if (missing != NULL) {
        char text[400];
        snprintf(text, sizeof(text),
                 "Game data not found: " WO_FOLDER "/%s\n\n"
                 "Copy your own copy of the game's data to the\n"
                 "folder " WO_FOLDER " on the SD card: common, sound,\n"
                 "textures and track01 to track14. See README.md\n"
                 "for where each file comes from.",
                 missing);
        fatal_message(text);
        return;
    }

    show_controls();
    tpk_sdlog_flush();
    // The volume that the player set in the launcher: the game saves none of
    // its own. Here and not in the game's task, because it reads the flash
    // chip, which a task with its stack in PSRAM must not do.
    tpk_audio_set_volume(tpk_audio_launcher_volume());
    wo_tanmatsu_start(fatal_message);
}
