#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: MIT
#
# The gamepad part of port/wo_input.c on a PC, with the state that
# tpk_badge_hid gives: a pad that stays while another USB device goes must stay
# alive, and a pad that goes must let go of its buttons.
#
#   tools/host/pad_test.sh        or: make -C tools/host pad
#
# It needs managed_components/badgeteam__hid-host: build for the badge once.

set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
port=$root/components/wipeout/port
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

echo 'typedef int esp_err_t;' > "$work/esp_err.h"
cat > "$work/badge_hid_host.h" <<'EOF'
#include "badge_hid_drivers.h"
typedef struct {
    bool             device_connected, gamepad_seen;
    gamepad_report_t gamepad;
} badge_hid_state_t;
void badge_hid_get_state(badge_hid_state_t* out);
EOF
# The keyboard part needs FreeRTOS and the BSP: only the gamepad part is taken.
{
    cat <<'EOF'
#include <stdio.h>
#include <string.h>
#include "badge_hid_host.h"
#include "input.h"
#include "wipeout/game.h"
#define ESP_LOGI(tag, ...) ((void)0)
EOF
    sed -n '/^\/\/ Gamepad -/,/^\/\/ Game side -/p' "$port/wo_input.c"
    cat <<'EOF'

static badge_hid_state_t state;
static bool              thrust;
static int               failed;

void    badge_hid_get_state(badge_hid_state_t* out) { *out = state; }
void    input_set_button_state(button_t button, float s) { thrust = button == INPUT_GAMEPAD_A ? s > 0 : thrust; }
uint8_t input_bound_to_action(button_t button) { return (void)button, INPUT_ACTION_NONE; }
void    input_bind(input_layer_t layer, button_t button, uint8_t action) { (void)layer, (void)button, (void)action; }

// `connected` is false after any USB device went, also with the pad still in.
static void check(const char* what, bool connected, bool pad, bool a) {
    state                   = (badge_hid_state_t){.device_connected = connected, .gamepad_seen = pad};
    state.gamepad.valid     = pad;
    state.gamepad.buttons.a = a;
    state.gamepad.lx = state.gamepad.ly = state.gamepad.rx = state.gamepad.ry = 128;
    pump_gamepad();
    const bool ok = thrust == (pad && a);
    printf("%s  %s\n", ok ? "ok    " : "FAILED", what);
    failed |= !ok;
}

int main(void) {
    check("no pad", false, false, false);
    check("a pad, A down", true, true, true);
    check("A up", true, true, false);
    check("another device goes, A down", false, true, true);
    check("the pad goes with A down: let go", false, false, false);
    return failed;
}
EOF
} > "$work/test.c"
${CC:-cc} -std=gnu17 -Wall -Wno-missing-braces -I"$work" -I"$root/components/wipeout/wipeout-rewrite/src" \
    -I"$root/port-kit/components/tpk_badge_hid/include" -I"$root/managed_components/badgeteam__hid-host/include" \
    "$work/test.c" -o "$work/test" -lm
"$work/test"
