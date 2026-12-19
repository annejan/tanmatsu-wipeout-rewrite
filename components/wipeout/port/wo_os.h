// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// What the renderer needs from the system around it. The badge has it in
// wo_os_esp.c, the PC test build in tools/host/host_os.c.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void* wo_sem_t;

// A binary semaphore, empty at the start.
wo_sem_t wo_sem_create(void);
void     wo_sem_give(wo_sem_t sem);
void     wo_sem_take(wo_sem_t sem);

// A task on the second core that runs fn() and never returns.
bool wo_worker_start(void (*fn)(void));

// Memory in internal RAM (fast) or in PSRAM (large). NULL when there is none.
void* wo_alloc_fast(size_t size);
void* wo_alloc_large(size_t size);

int64_t wo_time_us(void);

// Two pictures of up to max_w * max_h RGB565 pixels.
uint16_t* wo_picture(int index);
// Waits until the panel has every picture that was offered.
void wo_present_wait(void);
// Offers a picture to the panel and returns at once.
void wo_present(const uint16_t* picture, int width, int height);

// The picture of the last wo_present(). For tests, with the renderer idle.
const uint16_t* wo_os_last_picture(int* width, int* height);

// The clock cycles and instructions of this core, for measurements.
void wo_counters(uint32_t* cycles, uint32_t* instructions);
