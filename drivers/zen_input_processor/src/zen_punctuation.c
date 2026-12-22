// SPDX-License-Identifier: GPL-2.0-or-later
#include <string.h>
#include <zephyr/kernel.h>
#include <zmk/keymap.h>
#include <zmk/matrix.h>
#include "zen_aml_internal.h"
#include <drivers/input_processor.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>
#include <dt-bindings/zmk/hid_usage.h>
#include <dt-bindings/zmk/hid_usage_pages.h>
#include <dt-bindings/zmk/modifiers.h>

#define PAIR_GAIN_PERCENT 300
static atomic_t pair_fast;

bool zen_pair_fast(void) {
    return atomic_get(&pair_fast);
}

void zen_pair_apply_gain(struct input_event *event) {
    if (event->type == INPUT_EV_REL &&
        (event->code == INPUT_REL_X || event->code == INPUT_REL_Y)) {
        int64_t scaled = (int64_t)event->value * PAIR_GAIN_PERCENT / 100;
        event->value = CLAMP(scaled, INT16_MIN, INT16_MAX);
    }
}

/* These two physical slots retain their Configurator-visible layer taps.
 * Bypass generic hold-tap only for the exact live bindings on L0/L1.
 * A chord means actual overlap, never just two taps inside a time window. */
#define PAIR_FIRST_POS 34
#define PAIR_HOLD_MS DT_PROP(DT_NODELABEL(lt), tapping_term_ms)

static struct {
    uint8_t down;        /* comma = 1, period = 2 */
    uint8_t owned_layer;
    bool pending;
    uint32_t tap;
    struct zmk_behavior_binding_event origin;
    int64_t deadline;
} pair;
static K_MUTEX_DEFINE(pair_lock);
static void pair_timeout(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(pair_work, pair_timeout);

/* Called under pair_lock. Do not remove a layer already active on entry. */
static void pair_mode(void) {
    uint8_t scroll = 0;
    if (!pair.pending && (pair.down == 1 || pair.down == 2)) {
        scroll = pair.down == 1 ? 5 : 6;
    }
    atomic_set(&pair_fast, 0);
    if (pair.owned_layer && pair.owned_layer != scroll) {
        uint8_t old = pair.owned_layer;
        pair.owned_layer = 0;
        zmk_keymap_layer_deactivate(old);
    }
    if (scroll && !zmk_keymap_layer_active(scroll)) {
        pair.owned_layer = scroll;
        zmk_keymap_layer_activate(scroll);
        if (!zmk_keymap_layer_active(scroll)) {
            pair.owned_layer = 0;
        }
    }
    atomic_set(&pair_fast, pair.down == 3);
}

static void pair_timeout(struct k_work *work) {
    ARG_UNUSED(work);
    k_mutex_lock(&pair_lock, K_FOREVER);
    if (pair.pending) {
        /* Old callbacks can outlive a release and a fresh press. */
        int64_t left = pair.deadline - k_uptime_get();
        if (left > 0) {
            k_work_reschedule(&pair_work, K_MSEC(left));
        } else {
            pair.pending = false;
            pair_mode();
        }
    }
    k_mutex_unlock(&pair_lock);
}

static void pair_tap(uint32_t code, struct zmk_behavior_binding_event event) {
    /* One complete encoded &kp, no overlapping modifier macro queues. */
    const struct zmk_behavior_binding key = {
        .behavior_dev = DEVICE_DT_NAME(DT_NODELABEL(kp)), .param1 = code,
    };
    __real_zmk_behavior_invoke_binding(&key, event, true);
    __real_zmk_behavior_invoke_binding(&key, event, false);
}

bool zen_pair_binding(const struct zmk_behavior_binding *binding,
                         struct zmk_behavior_binding_event event, bool pressed) {
    if (event.position < PAIR_FIRST_POS || event.position > PAIR_FIRST_POS + 1 ||
        event.layer < 0 || event.layer >= ZMK_KEYMAP_LAYERS_LEN || !binding ||
        binding != zmk_keymap_get_layer_binding_at_idx(event.layer, event.position)) {
        return false;
    }
    const unsigned index = event.position - PAIR_FIRST_POS;
    const uint8_t bit = BIT(index);
    const uint32_t punctuation =
        ZMK_HID_USAGE(HID_USAGE_KEY, HID_USAGE_KEY_KEYBOARD_COMMA_AND_LESS_THAN) + index;
    if (pressed && (event.layer > 1 || !binding->behavior_dev ||
                    strcmp(binding->behavior_dev, DEVICE_DT_NAME(DT_NODELABEL(lt))) != 0 ||
                    binding->param1 != 5 + index || binding->param2 != punctuation)) {
        return false;
    }

    uint32_t tap = 0;
    k_mutex_lock(&pair_lock, K_FOREVER);
    if (pressed) {
        if (!(pair.down & bit)) {
            pair.down |= bit;
            pair.pending = pair.down != 3;
            if (pair.pending) {
                const uint32_t tab = ZMK_HID_USAGE(HID_USAGE_KEY, HID_USAGE_KEY_KEYBOARD_TAB);
                pair.tap = event.layer == 1 ? (index ? LC(tab) : LC(LS(tab))) : punctuation;
                pair.origin = event;
                pair.deadline = event.timestamp + PAIR_HOLD_MS;
                int64_t left = pair.deadline - k_uptime_get();
                k_work_reschedule(&pair_work, K_MSEC(left > 0 ? left : 0));
            } else {
                pair_mode();
            }
        }
    } else if (pair.down & bit) {
        /* The saved press snapshot can visit a transparent upper layer first.
         * Consume the release once, even if the live slot has since changed. */
        if (pair.pending && event.timestamp < pair.deadline) {
            tap = pair.tap;
        }
        pair.pending = false;
        pair.down &= ~bit;
        pair_mode();
    } else {
        k_mutex_unlock(&pair_lock);
        return false;
    }
    k_mutex_unlock(&pair_lock);
    if (tap) {
        pair_tap(tap, event);
    }
    return true;
}

/* When rolling from punctuation into ordinary typing, publish the pending
 * tap first. Pair presses never enter this path. A committed tap must not
 * repeat on release or turn into a delayed hold. */
void zen_pair_before_key(int64_t timestamp) {
    uint32_t tap = 0;
    struct zmk_behavior_binding_event origin;
    k_mutex_lock(&pair_lock, K_FOREVER);
    if (pair.pending && timestamp < pair.deadline) {
        tap = pair.tap;
        origin = pair.origin;
        origin.timestamp = timestamp;
        pair.pending = false;
    }
    k_mutex_unlock(&pair_lock);
    if (tap) {
        pair_tap(tap, origin);
    }
}
