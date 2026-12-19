// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: BSD-2-Clause
//
// A crash ends in the launcher, not in a loop of wipEout crashing again. The
// launcher leaves the app to boot in RTC memory and a restart keeps it, so
// without care a crash at start-up would loop, and badgelink could not reach
// the badge. esp_panic_handler is wrapped (-Wl,--wrap=esp_panic_handler, see
// components/wipeout/CMakeLists.txt): note what happened, then let ESP-IDF print and restart
// (CONFIG_ESP_SYSTEM_PANIC_PRINT_REBOOT).
//
// The restart goes into the game once more, on purpose: the launcher uses the
// free RTC memory as heap and would overwrite the note. That run only writes
// the note to the log and goes to the launcher (crash_report()). If it crashes
// too, the app slot is cleared, and the next restart is the launcher. The
// file is tanmatsu-lara main/crash.c (4c9d616).

#include "wo_crash.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bootloader_common.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_private/panic_internal.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "riscv/rvruntime-frames.h"

#define CRASH_MAGIC  0x4352574f  // "OWRC": crashed, report on the next run
#define CRASH_CODE_WORDS 16
#define REPORT_MAGIC 0x5052574f  // "OWRP": the run that reports has started

typedef struct {
    uint32_t magic;
    int      core;
    uint32_t mepc, ra, mcause, mtval;
    char     reason[48];
    char     task[16];
    uint32_t code[CRASH_CODE_WORDS];  // code addresses found on the stack
} crash_record_t;

// Survives the restart, not a power cycle
static RTC_NOINIT_ATTR crash_record_t record;
static const char                     TAG[] = "crash";

void __real_esp_panic_handler(panic_info_t* info);

static void clear_app_slot(void) {
#if CONFIG_BOOTLOADER_RESERVE_RTC_MEM
    memset(bootloader_common_get_rtc_retain_mem()->custom, 0, sizeof(uint64_t));
#endif
}

void __wrap_esp_panic_handler(panic_info_t* info) {
    if (record.magic == REPORT_MAGIC || record.magic == CRASH_MAGIC) {
        // Crashed again before the last crash was reported: give up on the
        // report and go to the launcher.
        record.magic = 0;
        clear_app_slot();
        __real_esp_panic_handler(info);
        return;
    }
    memset(&record, 0, sizeof(record));
    record.core = info->core;
    if (info->reason != NULL) {
        strlcpy(record.reason, info->reason, sizeof(record.reason));
    }
    const RvExcFrame* frame = (const RvExcFrame*)info->frame;
    if (frame != NULL) {
        record.mepc   = frame->mepc;
        record.ra     = frame->ra;
        record.mcause = frame->mcause;
        record.mtval  = frame->mtval;
        // Words on the stack that point into code are likely return
        // addresses: the closest thing to a backtrace without frame pointers.
        const uint32_t* stack = (const uint32_t*)frame->sp;
        int             found = 0;
        for (int i = 0; i < 256 && found < CRASH_CODE_WORDS; i++) {
            if (!esp_ptr_byte_accessible(stack + i)) {
                break;
            }
            if (esp_ptr_executable((void*)stack[i])) {
                record.code[found++] = stack[i];
            }
        }
    }
    TaskHandle_t task = xTaskGetCurrentTaskHandleForCore(info->core);
    if (task != NULL) {
        strlcpy(record.task, pcTaskGetName(task), sizeof(record.task));
    }
    record.magic = CRASH_MAGIC;
    __real_esp_panic_handler(info);
}

bool crash_pending(void) {
    if (record.magic != CRASH_MAGIC) {
        record.magic = 0;  // also clears the noise RTC memory holds after power-on
        return false;
    }
    record.magic = REPORT_MAGIC;
    return true;
}

void crash_report(void) {
    if (record.magic != REPORT_MAGIC) {
        return;
    }
    record.magic = 0;
    ESP_LOGE(TAG, "The previous run crashed: '%.48s' on core %d in task '%.16s'", record.reason, record.core,
             record.task);
    ESP_LOGE(TAG, "MEPC 0x%08lx RA 0x%08lx MCAUSE 0x%08lx MTVAL 0x%08lx", (unsigned long)record.mepc,
             (unsigned long)record.ra, (unsigned long)record.mcause, (unsigned long)record.mtval);
    char line[CRASH_CODE_WORDS * 11 + 1];
    int  len = 0;
    for (int i = 0; i < CRASH_CODE_WORDS && record.code[i] != 0; i++) {
        len += snprintf(line + len, sizeof(line) - len, " 0x%08lx", (unsigned long)record.code[i]);
    }
    if (len > 0) {
        ESP_LOGE(TAG, "Code addresses on the stack:%s", line);
    }
}
