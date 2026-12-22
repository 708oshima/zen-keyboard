// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Resolved ZMK usage (including encoded mods) and the current HID modifiers. */
bool zen_aml_should_exit(uint32_t code, uint8_t held_mods);
