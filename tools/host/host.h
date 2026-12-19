// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdio.h>
extern uint16_t host_shown[];
extern int      host_shown_w, host_shown_h, host_shown_count;
void            host_write_ppm(const char* path, const uint16_t* p, int w, int h);
