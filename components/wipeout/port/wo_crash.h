// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>

/// True when the previous run crashed. Call first thing: from then on a crash
/// goes to the launcher. The caller then logs the crash with crash_report()
/// and restarts to the launcher instead of starting the game.
bool crash_pending(void);

/// Log what is known about the crash: the reason, the task and the code
/// addresses (look them up with addr2line). Call once the log file is open.
void crash_report(void);

#ifdef __cplusplus
}
#endif
