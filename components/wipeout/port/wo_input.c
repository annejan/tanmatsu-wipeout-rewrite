// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// The badge's keyboard, a USB keyboard and a USB gamepad, as buttons of the
// game (src/input.h).
//
// The BSP reports keys as PC scancodes (set 1). The game numbers its keys as
// USB HID does. Its default keys are all on the badge: the arrows steer, X is
// thrust, Z fires, C and V brake left and right, A changes the view.

#include "wo_input.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

#include "badge_hid_host.h"
#include "bsp/input.h"
#include "bsp/power.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "input.h"
#include "tpk_audio.h"
#include "wipeout/game.h"
#include "wo_tanmatsu.h"

static const char TAG[] = "wo-input";

static const uint8_t from_scancode[128] = {
    [0x01] = INPUT_KEY_ESCAPE, [0x02] = INPUT_KEY_1, [0x03] = INPUT_KEY_2, [0x04] = INPUT_KEY_3,
    [0x05] = INPUT_KEY_4, [0x06] = INPUT_KEY_5, [0x07] = INPUT_KEY_6, [0x08] = INPUT_KEY_7,
    [0x09] = INPUT_KEY_8, [0x0a] = INPUT_KEY_9, [0x0b] = INPUT_KEY_0, [0x0c] = INPUT_KEY_MINUS,
    [0x0d] = INPUT_KEY_EQUALS, [0x0e] = INPUT_KEY_BACKSPACE, [0x0f] = INPUT_KEY_TAB,
    [0x10] = INPUT_KEY_Q, [0x11] = INPUT_KEY_W, [0x12] = INPUT_KEY_E, [0x13] = INPUT_KEY_R,
    [0x14] = INPUT_KEY_T, [0x15] = INPUT_KEY_Y, [0x16] = INPUT_KEY_U, [0x17] = INPUT_KEY_I,
    [0x18] = INPUT_KEY_O, [0x19] = INPUT_KEY_P, [0x1a] = INPUT_KEY_LEFTBRACKET, [0x1b] = INPUT_KEY_RIGHTBRACKET,
    [0x1c] = INPUT_KEY_RETURN, [0x1d] = INPUT_KEY_LCTRL, [0x1e] = INPUT_KEY_A, [0x1f] = INPUT_KEY_S,
    [0x20] = INPUT_KEY_D, [0x21] = INPUT_KEY_F, [0x22] = INPUT_KEY_G, [0x23] = INPUT_KEY_H,
    [0x24] = INPUT_KEY_J, [0x25] = INPUT_KEY_K, [0x26] = INPUT_KEY_L, [0x27] = INPUT_KEY_SEMICOLON,
    [0x28] = INPUT_KEY_APOSTROPHE, [0x29] = INPUT_KEY_TILDE, [0x2a] = INPUT_KEY_LSHIFT, [0x2b] = INPUT_KEY_BACKSLASH,
    [0x2c] = INPUT_KEY_Z, [0x2d] = INPUT_KEY_X, [0x2e] = INPUT_KEY_C, [0x2f] = INPUT_KEY_V,
    [0x30] = INPUT_KEY_B, [0x31] = INPUT_KEY_N, [0x32] = INPUT_KEY_M, [0x33] = INPUT_KEY_COMMA,
    [0x34] = INPUT_KEY_PERIOD, [0x35] = INPUT_KEY_SLASH, [0x36] = INPUT_KEY_RSHIFT, [0x37] = INPUT_KEY_KP_MULTIPLY,
    [0x38] = INPUT_KEY_LALT, [0x39] = INPUT_KEY_SPACE, [0x3a] = INPUT_KEY_CAPSLOCK,
    [0x3b] = INPUT_KEY_F1, [0x3c] = INPUT_KEY_F2, [0x3d] = INPUT_KEY_F3, [0x3e] = INPUT_KEY_F4,
    [0x3f] = INPUT_KEY_F5, [0x40] = INPUT_KEY_F6, [0x41] = INPUT_KEY_F7, [0x42] = INPUT_KEY_F8,
    [0x43] = INPUT_KEY_F9, [0x44] = INPUT_KEY_F10, [0x45] = INPUT_KEY_NUMLOCK, [0x46] = INPUT_KEY_SCROLLLOCK,
    [0x47] = INPUT_KEY_KP_7, [0x48] = INPUT_KEY_KP_8, [0x49] = INPUT_KEY_KP_9, [0x4a] = INPUT_KEY_KP_MINUS,
    [0x4b] = INPUT_KEY_KP_4, [0x4c] = INPUT_KEY_KP_5, [0x4d] = INPUT_KEY_KP_6, [0x4e] = INPUT_KEY_KP_PLUS,
    [0x4f] = INPUT_KEY_KP_1, [0x50] = INPUT_KEY_KP_2, [0x51] = INPUT_KEY_KP_3, [0x52] = INPUT_KEY_KP_0,
    [0x53] = INPUT_KEY_KP_PERIOD, [0x57] = INPUT_KEY_F11, [0x58] = INPUT_KEY_F12,
};

static uint8_t from_escaped(uint8_t code) {
    switch (code) {
        case 0x1c: return INPUT_KEY_KP_ENTER;
        case 0x1d: return INPUT_KEY_RCTRL;
        case 0x35: return INPUT_KEY_KP_DIVIDE;
        case 0x38: return INPUT_KEY_RALT;
        case 0x47: return INPUT_KEY_HOME;
        case 0x48: return INPUT_KEY_UP;
        case 0x49: return INPUT_KEY_PAGEUP;
        case 0x4b: return INPUT_KEY_LEFT;
        case 0x4d: return INPUT_KEY_RIGHT;
        case 0x4f: return INPUT_KEY_END;
        case 0x50: return INPUT_KEY_DOWN;
        case 0x51: return INPUT_KEY_PAGEDOWN;
        case 0x52: return INPUT_KEY_INSERT;
        case 0x53: return INPUT_KEY_DELETE;
        default: return 0;  // volume and media keys
    }
}

// The BSP's queue has 32 places and what does not fit is lost. The game does
// not look while it loads a track: a task takes the events at once.
static QueueHandle_t bsp_queue, game_queue;
static TaskHandle_t  drain_handle;
static atomic_bool   stopping, events_lost;

static bool key_down[INPUT_BUTTON_MAX];

static void drain_task(void* arg) {
    (void)arg;
    bsp_input_event_t event;
    while (!atomic_load(&stopping)) {
        if (xQueueReceive(bsp_queue, &event, pdMS_TO_TICKS(100)) != pdTRUE) {
            continue;
        }
        if (event.type == INPUT_EVENT_TYPE_ACTION) {
            // Here, not on the game task: it must also work while the game
            // loads or hangs.
            if (event.args_action.type == BSP_INPUT_ACTION_TYPE_POWER_BUTTON && event.args_action.state) {
                wo_tanmatsu_leave();
            }
        } else if (event.type == INPUT_EVENT_TYPE_NAVIGATION) {
            const bsp_input_navigation_key_t key = event.args_navigation.key;
            if (event.args_navigation.state &&
                (key == BSP_INPUT_NAVIGATION_KEY_VOLUME_UP || key == BSP_INPUT_NAVIGATION_KEY_VOLUME_DOWN)) {
                tpk_audio_set_volume(tpk_audio_get_volume() + (key == BSP_INPUT_NAVIGATION_KEY_VOLUME_UP ? 5 : -5));
            } else if (key == BSP_INPUT_NAVIGATION_KEY_SPACE_L || key == BSP_INPUT_NAVIGATION_KEY_SPACE_M ||
                       key == BSP_INPUT_NAVIGATION_KEY_SPACE_R) {
                if (xQueueSend(game_queue, &event, 0) != pdTRUE) {
                    atomic_store(&events_lost, true);
                }
            }
        } else if (event.type == INPUT_EVENT_TYPE_SCANCODE) {
            if (xQueueSend(game_queue, &event, 0) != pdTRUE) {
                atomic_store(&events_lost, true);
            }
        }
    }
    drain_handle = NULL;
    vTaskDelete(NULL);
}

static void set_key(uint8_t key, bool down) {
    if (key != 0 && key_down[key] != down) {  // no repeats
        key_down[key] = down;
        input_set_button_state(key, down ? 1.0f : 0.0f);
    }
}

// Gamepad ---------------------------------------------------------------------

static float pad_state[INPUT_BUTTON_MAX];

static void set_pad(button_t button, float state) {
    if (pad_state[button] != state) {
        pad_state[button] = state;
        input_set_button_state(button, state);
    }
}

// The rest of the way counts from the edge of the dead zone. Wide, so that the
// ship does not pitch when it only steers.
static float past_dead_zone(float v) {
    const float dead = 0.2f;
    v                = (v - dead) / (1.0f - dead);
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static void set_axis(button_t low, button_t high, uint8_t value) {
    const float v = ((float)value - 128.0f) / 127.0f;
    set_pad(low, past_dead_zone(-v));
    set_pad(high, past_dead_zone(v));
}

// The engine has one gamepad button for each action, and gives steering to the
// d-pad: in a race the sticks and triggers do nothing. They get these actions as
// well, as long as the player has not bound them to something else in the menu.
static void bind_free_axes(void) {
    static const struct {
        uint8_t button, action;
    } extra[] = {
        {INPUT_GAMEPAD_L_STICK_UP, A_UP},           {INPUT_GAMEPAD_L_STICK_DOWN, A_DOWN},
        {INPUT_GAMEPAD_L_STICK_LEFT, A_LEFT},       {INPUT_GAMEPAD_L_STICK_RIGHT, A_RIGHT},
        {INPUT_GAMEPAD_L_TRIGGER, A_BRAKE_LEFT},    {INPUT_GAMEPAD_R_TRIGGER, A_BRAKE_RIGHT},
    };
    for (size_t i = 0; i < sizeof(extra) / sizeof(extra[0]); i++) {
        if (input_bound_to_action(extra[i].button) == INPUT_ACTION_NONE) {
            input_bind(INPUT_LAYER_USER, extra[i].button, extra[i].action);
        }
    }
}

// For the log: which axes of this pad have moved, once each.
static void log_axes(const gamepad_report_t* g, bool present) {
    static uint8_t seen;
    const uint8_t  now = (uint8_t)((g->lx < 64 || g->lx > 192) | (g->ly < 64 || g->ly > 192) << 1 |
                                  (g->rx < 64 || g->rx > 192) << 2 | (g->ry < 64 || g->ry > 192) << 3 |
                                  (g->lt > 128) << 4 | (g->rt > 128) << 5);
    if (!present) {
        seen = 0;
    } else if (now & ~seen) {
        seen |= now;
        ESP_LOGI(TAG, "Gamepad axes: left %d %d, right %d %d, triggers %d %d", g->lx, g->ly, g->rx, g->ry, g->lt, g->rt);
    }
}

static void pump_gamepad(void) {
    badge_hid_state_t st;
    badge_hid_get_state(&st);
    // Not st.device_connected: that goes when any USB device goes, also the
    // mouse next to a pad that stays. gamepad_seen is the pad's own.
    const bool present = st.gamepad_seen;
    if (present && !st.gamepad.valid) {
        return;
    }
    gamepad_report_t g = st.gamepad;
    if (!present) {  // unplugged: let go of everything
        memset(&g, 0, sizeof(g));
        g.lx = g.ly = g.rx = g.ry = 128;
    }
    log_axes(&g, present);
    if (present) {
        bind_free_axes();
    }
    set_pad(INPUT_GAMEPAD_A, g.buttons.a);
    set_pad(INPUT_GAMEPAD_B, g.buttons.b);
    set_pad(INPUT_GAMEPAD_X, g.buttons.x);
    set_pad(INPUT_GAMEPAD_Y, g.buttons.y);
    set_pad(INPUT_GAMEPAD_START, g.buttons.start);
    set_pad(INPUT_GAMEPAD_SELECT, g.buttons.select);
    set_pad(INPUT_GAMEPAD_HOME, g.buttons.home);
    set_pad(INPUT_GAMEPAD_L_SHOULDER, g.buttons.l1);
    set_pad(INPUT_GAMEPAD_R_SHOULDER, g.buttons.r1);
    set_pad(INPUT_GAMEPAD_L_STICK_PRESS, g.buttons.l3);
    set_pad(INPUT_GAMEPAD_R_STICK_PRESS, g.buttons.r3);
    set_pad(INPUT_GAMEPAD_DPAD_UP, g.dpad_up);
    set_pad(INPUT_GAMEPAD_DPAD_DOWN, g.dpad_down);
    set_pad(INPUT_GAMEPAD_DPAD_LEFT, g.dpad_left);
    set_pad(INPUT_GAMEPAD_DPAD_RIGHT, g.dpad_right);
    set_pad(INPUT_GAMEPAD_L_TRIGGER, g.buttons.l2 && g.lt == 0 ? 1.0f : (float)g.lt / 255.0f);
    set_pad(INPUT_GAMEPAD_R_TRIGGER, g.buttons.r2 && g.rt == 0 ? 1.0f : (float)g.rt / 255.0f);
    set_axis(INPUT_GAMEPAD_L_STICK_LEFT, INPUT_GAMEPAD_L_STICK_RIGHT, g.lx);
    set_axis(INPUT_GAMEPAD_L_STICK_UP, INPUT_GAMEPAD_L_STICK_DOWN, g.ly);
    set_axis(INPUT_GAMEPAD_R_STICK_LEFT, INPUT_GAMEPAD_R_STICK_RIGHT, g.rx);
    set_axis(INPUT_GAMEPAD_R_STICK_UP, INPUT_GAMEPAD_R_STICK_DOWN, g.ry);
}

// Game side -------------------------------------------------------------------

// Which of the badge's three space keys are down. They come as navigation
// events; the scancode of the same press says nothing more.
static uint8_t spaces_down;

void wo_input_pump(void) {
    if (game_queue == NULL) {
        return;
    }
    if (atomic_exchange(&events_lost, false)) {
        ESP_LOGW(TAG, "Input events lost: letting go of every key");
        for (int key = 1; key < INPUT_BUTTON_MAX; key++) {
            set_key((uint8_t)key, false);
        }
        spaces_down = 0;
    }
    bsp_input_event_t event;
    // A key that goes down and up in one frame: the engine keeps "pressed"
    // until the end of the frame, so menus see it.
    while (xQueueReceive(game_queue, &event, 0) == pdTRUE) {
        if (event.type == INPUT_EVENT_TYPE_NAVIGATION) {
            const uint8_t bit = (uint8_t)(1u << (event.args_navigation.key - BSP_INPUT_NAVIGATION_KEY_SPACE_L));
            spaces_down       = event.args_navigation.state ? spaces_down | bit : spaces_down & (uint8_t)~bit;
            set_key(INPUT_KEY_SPACE, spaces_down != 0);
            continue;
        }
        const uint32_t raw  = event.args_scancode.scancode;
        const bool     down = (raw & BSP_INPUT_SCANCODE_RELEASE_MODIFIER) == 0;
        const uint8_t  low  = raw & 0x7f;
        const uint8_t  key  = (raw & 0xff00) == 0xe000 ? from_escaped(low) : from_scancode[low];
        if (key == INPUT_KEY_SPACE && spaces_down != 0) {
            continue;
        }
        set_key(key, down);
    }
    pump_gamepad();
}

void wo_input_start(void) {
    if (bsp_input_get_queue(&bsp_queue) != ESP_OK || bsp_queue == NULL) {
        ESP_LOGE(TAG, "No input queue");
        return;
    }
    game_queue = xQueueCreate(128, sizeof(bsp_input_event_t));
    if (game_queue == NULL) {
        ESP_LOGE(TAG, "No memory for the input queue");
        return;
    }
    // The key that started the app in the launcher is not for the game.
    xQueueReset(bsp_queue);
    xTaskCreatePinnedToCore(drain_task, "wo-input", 4096, NULL, 6, &drain_handle, 1);
    // A USB keyboard sends its keys through the same queue.
    if (bsp_power_set_usb_host_boost_enabled(true) == ESP_OK && badge_hid_init(bsp_queue) != ESP_OK) {
        ESP_LOGW(TAG, "No USB host");
        bsp_power_set_usb_host_boost_enabled(false);
    }
}

void wo_input_stop(void) {
    atomic_store(&stopping, true);
    if (xTaskGetCurrentTaskHandle() == drain_handle) {
        return;  // it ends after this event
    }
    for (int i = 0; i < 30 && drain_handle != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
