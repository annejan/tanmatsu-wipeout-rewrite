// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// wo_os.h on the badge.

#include "wo_os.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tpk_display.h"
#include "wo_render.h"

static const char TAG[] = "wo-os";

wo_sem_t wo_sem_create(void) {
    return xSemaphoreCreateBinary();
}

void wo_sem_give(wo_sem_t sem) {
    xSemaphoreGive((SemaphoreHandle_t)sem);
}

void wo_sem_take(wo_sem_t sem) {
    xSemaphoreTake((SemaphoreHandle_t)sem, portMAX_DELAY);
}

static void worker_task(void* arg) {
    ((void (*)(void))arg)();
    vTaskDelete(NULL);
}

// Below the audio (10), the present task (8) and the input (6).
bool wo_worker_start(void (*fn)(void)) {
    return xTaskCreatePinnedToCore(worker_task, "wo-raster", 4096, (void*)fn, 4, NULL, 1) == pdPASS;
}

void* wo_alloc_fast(size_t size) {
    void* p = heap_caps_aligned_alloc(64, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p == NULL) {
        ESP_LOGW(TAG, "%u bytes do not fit in internal RAM: the picture will be slow", (unsigned)size);
        p = wo_alloc_large(size);
    }
    return p;
}

void* wo_alloc_large(size_t size) {
    return heap_caps_aligned_alloc(128, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

int64_t wo_time_us(void) {
    return esp_timer_get_time();
}

uint16_t* wo_picture(int index) {
    static uint16_t* pictures[2];
    if (pictures[index] == NULL) {
        pictures[index] = tpk_display_alloc_buffer(WO_MAX_WIDTH, WO_MAX_HEIGHT);
    }
    return pictures[index];
}

void wo_present_wait(void) {
    tpk_display_present_wait();
}

static const uint16_t* last_picture;
static int             last_width, last_height;

const uint16_t* wo_os_last_picture(int* width, int* height) {
    *width  = last_width;
    *height = last_height;
    return last_picture;
}

void wo_present(const uint16_t* picture, int width, int height) {
    last_picture = picture;
    last_width   = width;
    last_height  = height;
    tpk_display_present_async_sized(picture, (size_t)width, (size_t)height, 0);
}

void wo_counters(uint32_t* cycles, uint32_t* instructions) {
    __asm__ volatile("csrr %0, mcycle" : "=r"(*cycles));
    __asm__ volatile("csrr %0, minstret" : "=r"(*instructions));
}
