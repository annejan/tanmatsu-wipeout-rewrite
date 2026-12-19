// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// A test run with nobody at the badge, debug builds only. /sd/wipeout/
// autorun.txt: line 1 the keys (wo_script.h), line 2 the number of frames and
// every how many frames a picture goes to /sd/wipeout/shot/fNNNNN.raw
// (RGB565, 400x240). Time runs at 30 frames a second, as in tools/host: the
// pictures can be compared with the PC's.

#pragma once

#include <stdbool.h>

#ifdef WO_RELEASE
static inline bool wo_autorun_begin(void) { return false; }
static inline bool wo_autorun_active(void) { return false; }
static inline double wo_autorun_time(void) { return 0; }
static inline void wo_autorun_keys(void) {}
static inline bool wo_autorun_frame_done(void) { return false; }
#else
bool   wo_autorun_begin(void);        // reads and renames the file
bool   wo_autorun_active(void);
double wo_autorun_time(void);
void   wo_autorun_keys(void);         // before a frame
bool   wo_autorun_frame_done(void);   // after it; true after the last one
#endif
