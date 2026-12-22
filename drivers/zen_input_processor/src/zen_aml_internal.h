// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <zmk/behavior.h>

struct input_event;

void zen_aml_exit_owned(int64_t timestamp);

bool zen_pair_binding(const struct zmk_behavior_binding *binding,
                      struct zmk_behavior_binding_event event, bool pressed);
void zen_pair_before_key(int64_t timestamp);
bool zen_pair_fast(void);
void zen_pair_apply_gain(struct input_event *event);

/* Forward to ZMK without re-entering the single dispatch wrapper. */
int __real_zmk_behavior_invoke_binding(const struct zmk_behavior_binding *binding,
                                       struct zmk_behavior_binding_event event, bool pressed);
