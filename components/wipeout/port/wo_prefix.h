// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// Included in front of every engine source (-include, CMakeLists.txt), so
// that the engine itself stays as upstream has it.

#pragma once

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

// The FPU has single precision only: double runs in software. Literals are
// float through -fsingle-precision-constant; these are the calls.
#define atan2(y, x) atan2f(y, x)
#define sqrt(x)     sqrtf(x)
#define sin(x)      sinf(x)
#define cos(x)      cosf(x)
#define tan(x)      tanf(x)

// The engine's messages go to the log. die() is a printf() and an exit():
// the last line is what the error screen shows.
int wo_printf(const char* format, ...) __attribute__((format(printf, 1, 2)));
#define printf wo_printf
