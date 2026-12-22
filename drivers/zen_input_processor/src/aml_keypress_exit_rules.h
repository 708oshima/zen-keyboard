// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AML_KEYPRESS_EXIT_RULES_H
#define AML_KEYPRESS_EXIT_RULES_H

#include <stdbool.h>
#include <stdint.h>

/* Resolved ZMK usage (including encoded mods) and the current HID modifiers. */
bool aml_should_exit_on_keypress(uint32_t code, uint8_t held_mods);

#endif /* AML_KEYPRESS_EXIT_RULES_H */
