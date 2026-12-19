// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT

#pragma once

void wo_input_start(void);
void wo_input_stop(void);
// Hands the keys and the gamepad to the game. Once a frame, on the game task.
void wo_input_pump(void);
