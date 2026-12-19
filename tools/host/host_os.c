// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// port/wo_os.h on the PC: pthreads, and a "panel" that keeps the last picture.

#include <pthread.h>
#include <semaphore.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "host.h"
#include "wo_os.h"
#include "wo_render.h"

wo_sem_t wo_sem_create(void) {
    sem_t* s = malloc(sizeof(sem_t));
    sem_init(s, 0, 0);
    return s;
}
void wo_sem_give(wo_sem_t s) { sem_post(s); }
void wo_sem_take(wo_sem_t s) { while (sem_wait(s) != 0) {} }

static void* entry(void* fn) {
    ((void (*)(void))fn)();
    return NULL;
}
bool wo_worker_start(void (*fn)(void)) {
    pthread_t t;
    return pthread_create(&t, NULL, entry, (void*)fn) == 0;
}
void* wo_alloc_fast(size_t size) { return malloc(size); }
void* wo_alloc_large(size_t size) { return malloc(size); }

int64_t wo_time_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000ll + ts.tv_nsec / 1000;
}

static uint16_t pictures[2][WO_MAX_WIDTH * WO_MAX_HEIGHT];
uint16_t        host_shown[WO_MAX_WIDTH * WO_MAX_HEIGHT];
int             host_shown_w, host_shown_h, host_shown_count;

uint16_t* wo_picture(int i) { return pictures[i]; }
void      wo_present_wait(void) {}
void      wo_present(const uint16_t* p, int w, int h) {
    memcpy(host_shown, p, (size_t)w * h * 2);
    host_shown_w = w;
    host_shown_h = h;
    host_shown_count++;
}

void host_write_ppm(const char* path, const uint16_t* p, int w, int h) {
    FILE* f = fopen(path, "wb");
    if (!f) { perror(path); return; }
    fprintf(f, "P6 %d %d 255\n", w, h);
    for (int i = 0; i < w * h; i++) {
        fputc((p[i] >> 11) * 255 / 31, f);
        fputc(((p[i] >> 5) & 63) * 255 / 63, f);
        fputc((p[i] & 31) * 255 / 31, f);
    }
    fclose(f);
}

void wo_counters(uint32_t* cycles, uint32_t* instructions) {
    *cycles = *instructions = 0;
}
