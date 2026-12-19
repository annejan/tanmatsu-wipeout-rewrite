// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// The platform of wipEout Rewrite (src/platform.h) on the Tanmatsu, and the
// game task. In the place of upstream's platform_sdl.c.

#include "wo_tanmatsu.h"

#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "badge_hid_host.h"
#include "bsp/device.h"
#include "bsp/power.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "input.h"
#include "platform.h"
#include "sdkconfig.h"
#include "system.h"
#include "tpk_audio.h"
#include "tpk_display.h"
#include "tpk_sdlog.h"
#include "utils.h"
#include "wipeout/sfx.h"
#include "wo_autorun.h"
#include "wo_input.h"
#include "wo_render.h"

static const char TAG[] = "wipeout";

// lzss_decompress() has an 8 KB window on the stack, the MPEG decoder a few
// KB more.
#define GAME_STACK_SIZE  (40 * 1024)
#define LEAVE_TIMEOUT_MS 3000

static TaskHandle_t game_handle;
static wo_fatal_fn  show_error;
static atomic_bool  wants_to_exit;
static atomic_bool  exiting;
static bool         fullscreen;

// The last line the engine printed: after a die() it is the reason.
static char last_line[160];

int wo_printf(const char* format, ...) {
    char    line[160];
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    const size_t len = strcspn(line, "\n");
    line[len]        = 0;
    if (len > 0) {
        strlcpy(last_line, line, sizeof(last_line));
        ESP_LOGI(TAG, "%s", line);
    }
    return n;
}

// platform.h ------------------------------------------------------------------

void platform_exit(void) {
    atomic_store(&wants_to_exit, true);
}

vec2i_t platform_screen_size(void) {
    return vec2i(400, 240);
}

double platform_now(void) {
    return wo_autorun_active() ? wo_autorun_time() : (double)esp_timer_get_time() * 1e-6;
}

bool platform_get_fullscreen(void) {
    return fullscreen;
}

void platform_set_fullscreen(bool on) {
    fullscreen = on;
}

// The engine's names start with "wipeout/", "wipeout2/" or "wipeout64/": the
// folders are in the root of the card. FAT does not mind upper or lower case.
static const char* card_path(const char* name) {
    static char path[160];
    snprintf(path, sizeof(path), WO_SD_MOUNT "/%s", name);
    const size_t len = strlen(path);
    if (len > 0 && path[len - 1] == '/') {
        path[len - 1] = 0;  // FatFS does not stat() "folder/"
    }
    return path;
}

// Called from the audio task too, for the next music track.
FILE* platform_open_asset(const char* name, const char* mode) {
    char path[160];
    snprintf(path, sizeof(path), WO_SD_MOUNT "/%s", name);
    FILE* f = fopen(path, mode);
    int   track;
    if (f == NULL && sscanf(name, "wipeout/music/track%d.qoa", &track) == 1 && track > 8) {
        // The engine picks from 11 songs and the NTSC disc has 8: play one
        // of those instead of silence.
        snprintf(path, sizeof(path), WO_DATA_DIR "/music/track%02d.qoa", track - 8);
        f = fopen(path, mode);
    }
    return f;
}

bool platform_asset_exists(const char* name) {
    return file_exists(card_path(name));
}

uint8_t* platform_load_asset(const char* name, uint32_t* bytes_read) {
    const int64_t start = esp_timer_get_time();
    uint8_t*      bytes = file_load(card_path(name), bytes_read);
    ESP_LOGD(TAG, "load %s: %lu bytes, %lld ms", name, (unsigned long)*bytes_read,
             (esp_timer_get_time() - start) / 1000);
    return bytes;
}

uint8_t* platform_load_userdata(const char* name, uint32_t* bytes_read) {
    char path[64];
    snprintf(path, sizeof(path), "wipeout/%s", name);
    if (!platform_asset_exists(path)) {
        *bytes_read = 0;
        return NULL;
    }
    return file_load(card_path(path), bytes_read);
}

// A card that is full or write-protected must not stop the game, as upstream's
// file_store() would.
uint32_t platform_store_userdata(const char* name, void* bytes, int32_t len) {
    FILE* f = fopen(WO_DATA_DIR "/save.new", "wb");
    if (f == NULL) {
        ESP_LOGW(TAG, "Could not write %s", name);
        return 0;
    }
    const size_t written = fwrite(bytes, 1, (size_t)len, f);
    const bool   ok      = fclose(f) == 0 && written == (size_t)len;
    if (ok) {
        char path[64];
        snprintf(path, sizeof(path), "wipeout/%s", name);
        remove(card_path(path));
        rename(WO_DATA_DIR "/save.new", card_path(path));
        return (uint32_t)len;
    }
    ESP_LOGW(TAG, "Could not write %s", name);
    return 0;
}

// Sound -----------------------------------------------------------------------

#define MIX_FRAMES CONFIG_TPK_AUDIO_BLOCK_FRAMES

static void (*mix_cb)(float* buffer, uint32_t len);
static float             mix_buffer[MIX_FRAMES * 2];
static SemaphoreHandle_t mix_lock;
static atomic_int        mix_us;

static void audio_fill(int16_t* samples, int frames) {
    const int64_t start = esp_timer_get_time();
    xSemaphoreTake(mix_lock, portMAX_DELAY);
    mix_cb(mix_buffer, (uint32_t)frames * 2);
    xSemaphoreGive(mix_lock);
    for (int i = 0; i < frames * 2; i++) {
        const float s = mix_buffer[i] * 32767.0f;
        samples[i]    = (int16_t)(s > 32767.0f ? 32767.0f : (s < -32768.0f ? -32768.0f : s));
    }
    atomic_fetch_add(&mix_us, (int)(esp_timer_get_time() - start));
}

void platform_set_audio_mix_cb(void (*cb)(float* buffer, uint32_t len)) {
    mix_cb = cb;
    if (tpk_audio_start(audio_fill) != ESP_OK) {
        ESP_LOGW(TAG, "No sound");
    }
}

// The game changes the music file and the intro's mixer while the audio task
// may be in them. Linked with -Wl,--wrap: calls inside sfx.c, from the mixer
// itself, do not come here.
void __real_sfx_music_play(uint32_t index);
void __wrap_sfx_music_play(uint32_t index) {
    xSemaphoreTake(mix_lock, portMAX_DELAY);
    __real_sfx_music_play(index);
    xSemaphoreGive(mix_lock);
}

void __real_sfx_set_external_mix_cb(void (*cb)(float*, uint32_t));
void __wrap_sfx_set_external_mix_cb(void (*cb)(float*, uint32_t)) {
    xSemaphoreTake(mix_lock, portMAX_DELAY);
    __real_sfx_set_external_mix_cb(cb);
    xSemaphoreGive(mix_lock);
}

// The game task ---------------------------------------------------------------

static void game_task(void* arg) {
    (void)arg;
    wo_autorun_begin();
    system_init();
    while (!atomic_load(&wants_to_exit)) {
        wo_input_pump();
        wo_autorun_keys();
        system_update();
        if (wo_autorun_frame_done()) {
            break;
        }
    }
    system_cleanup();
    ESP_LOGI(TAG, "The game stopped");
    atomic_store(&exiting, true);
    wo_tanmatsu_quit();
}

static void alloc_failed(size_t size, uint32_t caps, const char* function) {
    ESP_LOGW(TAG, "Allocation of %u bytes (caps 0x%x) failed in %s; internal %u free, PSRAM %u free", (unsigned)size,
             (unsigned)caps, function ? function : "?", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

#ifndef WO_RELEASE
// Free sizes only: a walk over the heap makes the panel blink.
static void heartbeat_task(void* arg) {
    (void)arg;
    uint32_t last_shown = 0;
    int64_t  last_us    = esp_timer_get_time();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(4000));
        const int64_t       now = esp_timer_get_time();
        tpk_display_stats_t shown;
        tpk_display_get_stats(&shown);
        wo_render_stats_t r;
        wo_render_take_stats(&r);
        const float secs = (float)(now - last_us) / 1e6f;
        const float f    = r.frames ? (float)r.frames : 1.0f;
        ESP_LOGI(TAG,
                 "alive: %.1f fps, %.1f shown; a frame: game %.1f ms, raster %.1f ms on two cores, idle %.1f ms, "
                 "panel %.1f ms, %.0f of %.0f triangles; %lu dropped",
                 f / secs, (float)(shown.presented - last_shown) / secs, (float)r.game_us / 1000.0f / f,
                 (float)r.raster_us / 1000.0f / f, (float)r.wait_us / 1000.0f / f, (float)r.present_us / 1000.0f / f,
                 (float)r.drawn / f, (float)r.pushed / f, (unsigned long)r.dropped);
        ESP_LOGI(TAG, "mixing %.1f ms a second; internal %u free, PSRAM %u free, game stack %u left",
                 (float)atomic_exchange(&mix_us, 0) / 1000.0f / secs,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 game_handle ? (unsigned)uxTaskGetStackHighWaterMark(game_handle) : 0u);
        last_shown = shown.presented;
        last_us    = now;
        tpk_sdlog_sync();
    }
}
#endif

void wo_tanmatsu_start(wo_fatal_fn fatal) {
    show_error = fatal;
    mix_lock   = xSemaphoreCreateMutex();
#if CONFIG_PM_ENABLE
    // The sdkconfig turns on frequency scaling. The game wants full speed.
    static esp_pm_lock_handle_t pm_lock;
    if (esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "wipeout", &pm_lock) == ESP_OK) {
        esp_pm_lock_acquire(pm_lock);
    }
#endif
    heap_caps_register_failed_alloc_callback(alloc_failed);
    if (tpk_display_init(400, 240) != ESP_OK) {
        fatal("Could not start the display.");
    }
    wo_input_start();
    if (xTaskCreatePinnedToCoreWithCaps(game_task, "wo-game", GAME_STACK_SIZE, NULL, 5, &game_handle, 0,
                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
        fatal("Not enough memory to start the game.");
    }
#ifndef WO_RELEASE
    xTaskCreatePinnedToCore(heartbeat_task, "wo-heartbeat", 4096, NULL, 7, NULL, 1);
#endif
}

void wo_tanmatsu_quit(void) {
    // The game that stops and the power button's timer can both get here.
    static atomic_flag quitting = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&quitting)) {
        for (;;) {
            vTaskDelay(portMAX_DELAY);
        }
    }
    ESP_LOGI(TAG, "Quitting to the launcher");
    tpk_audio_stop();
    if (!tpk_display_present_wait_ms(500)) {
        ESP_LOGW(TAG, "The last picture did not finish in 500 ms");
    }
    wo_input_stop();
    if (badge_hid_deinit() == ESP_OK) {
        bsp_power_set_usb_host_boost_enabled(false);
    }
    tpk_sdlog_flush();
    tpk_sdlog_stop();
    bsp_device_restart_to_launcher();
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

static TaskHandle_t leave_handle;

static void leave_task(void* arg) {
    (void)arg;
    const bool again = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(LEAVE_TIMEOUT_MS)) != 0;
    if (again || !atomic_load(&exiting)) {
        ESP_LOGW(TAG, "%s", again ? "Power button again: leaving now" : "The game did not stop");
        wo_tanmatsu_quit();
    }
    vTaskDelete(NULL);
}

void wo_tanmatsu_leave(void) {
    if (leave_handle != NULL) {
        xTaskNotifyGive(leave_handle);
        return;
    }
    ESP_LOGI(TAG, "Power button");
    platform_exit();
    // The quit flushes files and stops USB on this stack.
    if (xTaskCreatePinnedToCore(leave_task, "wo-leave", 8192, NULL, 7, &leave_handle, 1) != pdPASS) {
        leave_handle = NULL;
    }
}

// The engine's die(): a printf() and exit(1). Linked with -Wl,--wrap=exit.
__attribute__((noreturn)) void __wrap_exit(int status) {
    ESP_LOGE(TAG, "exit(%d)", status);
    if (!atomic_exchange(&exiting, true) && show_error != NULL) {
        // The mixer may have called this itself: do not wait for its task.
        if (xTaskGetCurrentTaskHandle() == game_handle) {
            tpk_audio_stop();
        }
        tpk_display_present_wait_ms(500);
        wo_input_stop();
        char message[sizeof(last_line) + 64];
        // "Abort at <file> line <n>: <text>": the text is for the player.
        snprintf(message, sizeof(message), "The game stopped.\n\n%.60s\n%.60s", last_line,
                 strlen(last_line) > 60 ? last_line + 60 : "");
        show_error(message);
    }
    wo_tanmatsu_quit();
}
