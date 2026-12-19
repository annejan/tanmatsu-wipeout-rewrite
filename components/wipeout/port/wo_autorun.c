// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT

#ifndef WO_RELEASE

#include "wo_autorun.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "render.h"
#include "wo_os.h"
#include "wo_render.h"
#include "wo_script.h"
#include "wo_tanmatsu.h"

static const char TAG[] = "autorun";

static bool    active;
static char    keys[1024];
static int     frames, every, frame = 1;
static int64_t started;

bool wo_autorun_begin(void) {
    FILE* f = fopen(WO_DATA_DIR "/autorun.txt", "r");
    if (f == NULL) {
        return false;
    }
    char line[64] = "";
    active        = fgets(keys, sizeof(keys), f) != NULL && fgets(line, sizeof(line), f) != NULL &&
             sscanf(line, "%d %d", &frames, &every) == 2 && frames > 0;
    fclose(f);
    // Renamed first: a crash must not start the same run again.
    remove(WO_DATA_DIR "/autorun-done.txt");
    if (rename(WO_DATA_DIR "/autorun.txt", WO_DATA_DIR "/autorun-done.txt") != 0) {
        active = false;
    }
    if (active) {
        mkdir(WO_DATA_DIR "/shot", 0777);
        ESP_LOGI(TAG, "%d frames, a picture every %d, keys %s", frames, every, keys);
        started = esp_timer_get_time();
    }
    return active;
}

bool wo_autorun_active(void) {
    return active;
}

double wo_autorun_time(void) {
    return frame / 30.0;
}

void wo_autorun_keys(void) {
    if (active) {
        wo_script_keys(keys, frame);
    }
}

static void report(const char* name, uint32_t cycles, uint32_t instructions, uint32_t triangles) {
    ESP_LOGI(TAG, "bench %d, %lu triangles, %s: %.2f M cycles, %.2f M instructions", frame, (unsigned long)triangles,
             name, (float)cycles * 1e-6f, (float)instructions * 1e-6f);
}

bool wo_autorun_frame_done(void) {
    if (!active) {
        return false;
    }
    if (every > 0 && frame % every == 0) {
        wo_render_wait_idle();
        int             width, height;
        const uint16_t* picture = wo_os_last_picture(&width, &height);
        char            path[64];
        snprintf(path, sizeof(path), WO_DATA_DIR "/shot/f%05d.raw", frame);
        FILE* f = picture ? fopen(path, "wb") : NULL;
        if (f != NULL) {
            fwrite(picture, 2, (size_t)width * (size_t)height, f);
            fclose(f);
        }
        wo_render_bench(report);
    }
    if (frame++ < frames) {
        return false;
    }
    ESP_LOGI(TAG, "AUTORUN done, %d frames in %lld ms", frames, (esp_timer_get_time() - started) / 1000);
    return true;
}

#endif
