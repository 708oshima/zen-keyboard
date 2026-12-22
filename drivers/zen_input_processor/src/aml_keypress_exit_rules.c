// SPDX-License-Identifier: GPL-2.0-or-later
#include "aml_keypress_exit_rules.h"
#include <dt-bindings/zmk/hid_usage.h>
#include <dt-bindings/zmk/hid_usage_pages.h>
#include <dt-bindings/zmk/modifiers.h>

enum aml_exit_category {
    AML_EXIT_ALPHA = 1u << 0,
    AML_EXIT_KEYPAD = 1u << 1,
    AML_EXIT_NUMBER_ROW = 1u << 2,
    AML_EXIT_SYMBOL = 1u << 3,
    AML_EXIT_ARROW = 1u << 4,
};

#define AML_EXIT_ENABLED (AML_EXIT_ALPHA | AML_EXIT_KEYPAD | AML_EXIT_NUMBER_ROW | AML_EXIT_ARROW)

static unsigned exit_category(uint32_t code, uint8_t held_mods) {
    if (ZMK_HID_USAGE_PAGE(code) != HID_USAGE_KEY) {
        return 0;
    }
    const uint16_t id = ZMK_HID_USAGE_ID(code);
    const uint8_t mods = SELECT_MODS(code) | held_mods;
    if (id >= HID_USAGE_KEY_KEYBOARD_A && id <= HID_USAGE_KEY_KEYBOARD_Z) {
        return (mods & ~(MOD_LSFT | MOD_RSFT)) ? 0 : AML_EXIT_ALPHA;
    }
    if (id >= HID_USAGE_KEY_KEYBOARD_RIGHTARROW && id <= HID_USAGE_KEY_KEYBOARD_UPARROW) {
        return (mods & ~(MOD_LSFT | MOD_RSFT)) ? 0 : AML_EXIT_ARROW;
    }
    if (mods) {
        return 0;
    }
    /* HID orders both groups 1..9,0. No Num Lock or host layout inference. */
    if (id >= HID_USAGE_KEY_KEYPAD_1_AND_END && id <= HID_USAGE_KEY_KEYPAD_0_AND_INSERT) {
        return AML_EXIT_KEYPAD;
    }
    if (id >= HID_USAGE_KEY_KEYBOARD_1_AND_EXCLAMATION &&
        id <= HID_USAGE_KEY_KEYBOARD_0_AND_RIGHT_PARENTHESIS) {
        return AML_EXIT_NUMBER_ROW;
    }
    /* Opt-in list of individual unmodified usages, disabled by default. */
    switch (id) {
    case HID_USAGE_KEY_KEYBOARD_COMMA_AND_LESS_THAN:
        return AML_EXIT_SYMBOL;
    default:
        return 0;
    }
}

bool aml_should_exit_on_keypress(uint32_t code, uint8_t held_mods) {
    return (exit_category(code, held_mods) & AML_EXIT_ENABLED) != 0;
}
