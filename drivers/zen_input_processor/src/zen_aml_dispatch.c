// SPDX-License-Identifier: GPL-2.0-or-later
#include <string.h>
#include <zephyr/kernel.h>
#include <zmk/keymap.h>
#include <zmk/matrix.h>
#include "zen_aml_internal.h"
#include <zmk/hid.h>
#include "aml_keypress_exit_rules.h"

/* In v0.3-zen (30849c7), keymap.c passes the live slot itself to
 * zmk_behavior_invoke_binding. Queued macros, combos, pointing behaviors
 * and nested behaviors have their own bindings, even if the event carries
 * the very same position and keycode. Never infer origin from HID alone. */
static bool direct_keypress(const struct zmk_behavior_binding *binding,
                            struct zmk_behavior_binding_event event) {
    /* The dispatcher already resolved transparency and layer order. event.layer
     * is the layer ID, not an index into the current layer order. */
    return binding && event.layer >= 0 && event.layer < ZMK_KEYMAP_LAYERS_LEN &&
           event.position < ZMK_KEYMAP_LEN && binding->behavior_dev &&
           binding == zmk_keymap_get_layer_binding_at_idx(event.layer, event.position) &&
           strcmp(binding->behavior_dev, DEVICE_DT_NAME(DT_NODELABEL(kp))) == 0;
}

int __wrap_zmk_behavior_invoke_binding(const struct zmk_behavior_binding *binding,
                                       struct zmk_behavior_binding_event event, bool pressed) {
    if (zen_pair_binding(binding, event, pressed)) {
        return 0;
    }
    if (pressed && direct_keypress(binding, event)) {
        /* Freeze the resolved key across reentrant layer notifications.
         * ZMK retains the original layer snapshot for the eventual release. */
        const struct zmk_behavior_binding key = *binding;
        zen_pair_before_key(event.timestamp);
        /* Sample modifiers after flushing the preceding tap, as in #14. */
        if (ZMK_HID_USAGE_PAGE(key.param1) == HID_USAGE_KEY &&
            aml_should_exit_on_keypress(key.param1, zmk_hid_get_explicit_mods() |
                                           zmk_hid_get_keyboard_report()->body.modifiers)) {
            zen_aml_exit_owned(event.timestamp);
        }
        return __real_zmk_behavior_invoke_binding(&key, event, true);
    }
    return __real_zmk_behavior_invoke_binding(binding, event, pressed);
}
