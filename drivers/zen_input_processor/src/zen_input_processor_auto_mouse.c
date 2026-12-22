// SPDX-License-Identifier: GPL-2.0-or-later
//
// Phase 3 trial: use a fixed inactivity deadline without changing the
// Configurator payload or saved amBack. Only cursor motion can activate AML.
// Wheel output and mouse button transitions extend an existing session.
#define AML_IDLE_MS 30000
/* Post-rotation, post-live-scale relative counts, not host pixels. */
#define AML_START_COUNTS 48
#define AML_START_WINDOW_MS 100

#define DT_DRV_COMPAT zen_input_processor_auto_mouse

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <drivers/input_processor.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>

#include <zephyr/logging/log.h>

#include <zmk/keymap.h>
#include <zmk/event_manager.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/events/layer_state_changed.h>

#include "zen_pointer_settings.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

/* Nothing here unless a board actually wires one of these up. */
#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

/* ...and nothing that touches the keymap unless this build has one.
 *
 * ZMK compiles keymap.c, and the keycode and layer-state events, only for a
 * standalone board or a split central -- so zmk_keymap_layer_activate() and
 * friends do not exist on a peripheral. The comment that used to sit here said
 * the peripheral never instantiates this node, which was true only of the left
 * half without a sensor: input-trackball-* references &zen_auto_mouse, and the
 * same snippet serves both halves, so a left-hand trackball brought the node
 * (and the undefined references) along with it.
 *
 * Holding a layer on is not something a peripheral could do anyway -- the
 * layers live on the central, which is where its reports end up being
 * processed. So the node still becomes a device, to keep the input chain in
 * the overlay resolvable, and that device passes events straight through. */
#define ZEN_HAS_KEYMAP                                                                             \
    (!IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL))

#if ZEN_HAS_KEYMAP

#include <string.h>
#include <zmk/behavior.h>
#include <zmk/hid.h>
#include <zmk/matrix.h>
#include <dt-bindings/zmk/modifiers.h>

struct zen_auto_mouse_config {
    uint8_t layer;
};

struct aml_start {
    int64_t until;
    int32_t x, y;
    int32_t pending_x;
    int64_t pending_at;
    uint8_t source;
};

struct zen_auto_mouse_data {
    struct aml_start start;
    const struct device *dev;
    struct k_mutex lock;
    /* Whether *we* turned the layer on. Something else activating the same
     * layer is not ours to turn off again. */
    bool active;
    uint8_t buttons; /* Physical state persists across explicit dismissal. */
    /* Uptime at which the layer should come off, extended by every motion
     * event. The work item below chases this rather than being rescheduled on
     * every single report. */
    int64_t off_at;
    int64_t last_key_time;
    struct k_work_delayable work;
};

int __real_zmk_keymap_layer_activate(zmk_keymap_layer_id_t layer);

/* Turning a layer on raises ZMK events, so it does not belong in the input
 * callback. Everything that touches the keymap happens here instead -- the
 * same split ZMK's own temp-layer processor makes. */
static void auto_mouse_work_cb(struct k_work *work) {
    struct k_work_delayable *delayable = k_work_delayable_from_work(work);
    struct zen_auto_mouse_data *data = CONTAINER_OF(delayable, struct zen_auto_mouse_data, work);
    const struct zen_auto_mouse_config *cfg = data->dev->config;

    if (k_mutex_lock(&data->lock, K_FOREVER) < 0) {
        return;
    }

    const int64_t now = k_uptime_get();
    if (!zen_pointer_settings_payload()->auto_mouse_enabled) {
        data->off_at = 0;
    }
    const int64_t remaining = data->off_at - now;
    /* A release rearms the timer. Zero is an explicit cancellation and
     * takes precedence even in the middle of a drag. */
    if (data->active && data->off_at != 0 && remaining <= 0 && data->buttons) {
        k_mutex_unlock(&data->lock);
        return;
    }

    if (remaining > 0) {
        if (!data->active) {
            if (zmk_keymap_layer_active(cfg->layer)) {
                data->off_at = 0;
                k_mutex_unlock(&data->lock);
                return;
            }
            data->start = (struct aml_start){0};
            data->active = true;
            __real_zmk_keymap_layer_activate(cfg->layer);
            LOG_DBG("auto-mouse: layer %d on", cfg->layer);
        }
        /* Come back when the current deadline runs out; motion since the last
         * wake-up will have pushed it further out. */
        /* Synchronous layer listeners may have dismissed AML or taken
         * ownership during activation. Do not delay a queued dismissal. */
        if (data->active && data->off_at != 0) {
            k_work_reschedule(&data->work, K_MSEC(remaining));
        }
    } else if (data->active) {
        data->active = false;
        zmk_keymap_layer_deactivate(cfg->layer);
        LOG_DBG("auto-mouse: layer %d off", cfg->layer);
    }

    k_mutex_unlock(&data->lock);
}

/* PMW3610 reports X then Y, setting sync on the last reported axis.
 * Evaluate the signed net displacement only at the end of a report, even
 * when live scaling rounded its last axis to zero. No input is buffered
 * for HID. The fixed window never slides on subsequent tiny movements. */
static bool start_reached(struct aml_start *s, const struct input_event *event,
                          uint8_t source, int64_t now) {
    if (s->source != source) {
        *s = (struct aml_start){.source = source};
    }
    if (event->code == INPUT_REL_X && !event->sync) {
        s->pending_x = event->value;
        s->pending_at = now;
        return false;
    }
    int32_t dx = event->code == INPUT_REL_X ? event->value : 0;
    int32_t dy = event->code == INPUT_REL_Y ? event->value : 0;
    if (event->code == INPUT_REL_Y && now - s->pending_at < AML_START_WINDOW_MS) {
        dx = s->pending_x;
    }
    s->pending_x = 0;
    if (!dx && !dy) {
        return false;
    }
    if (now >= s->until) {
        s->x = s->y = 0;
        s->until = now + AML_START_WINDOW_MS;
    }
    int64_t x = (int64_t)s->x + dx;
    int64_t y = (int64_t)s->y + dy;
    /* Bound the operands before squaring, even for extreme input values. */
    if (x >= AML_START_COUNTS || x <= -AML_START_COUNTS ||
        y >= AML_START_COUNTS || y <= -AML_START_COUNTS ||
        x * x + y * y >= (int64_t)AML_START_COUNTS * AML_START_COUNTS) {
        *s = (struct aml_start){0};
        return true;
    }
    s->x = x;
    s->y = y;
    return false;
}

static int track_auto_mouse(const struct device *dev, struct input_event *event,
                                       uint32_t param1, uint32_t param2,
                                       struct zmk_input_processor_state *state) {
    ARG_UNUSED(param1);
    ARG_UNUSED(param2);

    const struct zen_auto_mouse_config *cfg = dev->config;
    struct zen_auto_mouse_data *data = dev->data;
    const struct zen_pointer_settings_payload *settings = zen_pointer_settings_payload();

    const bool button = event->type == INPUT_EV_KEY && event->code >= INPUT_BTN_0 &&
                        event->code <= INPUT_BTN_4;
    const bool cursor = event->type == INPUT_EV_REL &&
                        (event->code == INPUT_REL_X || event->code == INPUT_REL_Y);
    const bool wheel = event->type == INPUT_EV_REL && event->value != 0 &&
                       (event->code == INPUT_REL_WHEEL || event->code == INPUT_REL_HWHEEL);
    if (!button && !cursor && !wheel) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    /* The input thread must not lose a button release to a busy worker. */
    if (k_mutex_lock(&data->lock, button ? K_FOREVER : K_NO_WAIT) < 0) {
        return ZMK_INPUT_PROC_CONTINUE;
    }
    if (button) {
        WRITE_BIT(data->buttons, event->code - INPUT_BTN_0, event->value != 0);
    }
    if ((!cursor && !data->active) || (cursor && data->active && !event->value)) {
        k_mutex_unlock(&data->lock);
        return ZMK_INPUT_PROC_CONTINUE;
    }

    /* A motion racing a queued dismissal must not overwrite it. */
    if (data->active && data->off_at == 0) {
        k_mutex_unlock(&data->lock);
        return ZMK_INPUT_PROC_CONTINUE;
    }

    if (!settings->auto_mouse_enabled) {
        data->start = (struct aml_start){0};
        /* Switched off mid-use: let the work item take the layer back down. */
        if (data->active) {
            data->off_at = 0;
            k_work_reschedule(&data->work, K_NO_WAIT);
        }
        k_mutex_unlock(&data->lock);
        return ZMK_INPUT_PROC_CONTINUE;
    }

    const int64_t now = k_uptime_get();
    const bool typing = settings->auto_mouse_idle_ms > 0 &&
                        now < data->last_key_time + settings->auto_mouse_idle_ms;

    /* Mid-word: do not switch layers, but do not cut short a layer that is
     * already up either -- the hand is clearly on the ball by then. */
    if (!data->active && (typing || zmk_keymap_layer_active(cfg->layer))) {
        data->start = (struct aml_start){0};
        k_mutex_unlock(&data->lock);
        return ZMK_INPUT_PROC_CONTINUE;
    }
    if (!data->active && !start_reached(&data->start, event,
                                        state ? state->input_device_index : 0, now)) {
        k_mutex_unlock(&data->lock);
        return ZMK_INPUT_PROC_CONTINUE;
    }

    data->off_at = now + AML_IDLE_MS;
    if (!data->active) {
        k_work_reschedule(&data->work, K_NO_WAIT);
    } else if (button && !data->buttons) {
        /* The old deadline may already have passed while held. */
        k_work_reschedule(&data->work, K_MSEC(AML_IDLE_MS));
    }
    k_mutex_unlock(&data->lock);

    return ZMK_INPUT_PROC_CONTINUE;
}

/* Apply gain only after the unmodified input has passed AML detection. */
#define PAIR_GAIN_PERCENT 300
static atomic_t pair_fast;

static int zen_auto_mouse_handle_event(const struct device *dev, struct input_event *event,
                                       uint32_t param1, uint32_t param2,
                                       struct zmk_input_processor_state *state) {
    const bool fast = atomic_get(&pair_fast);
    int ret = track_auto_mouse(dev, event, param1, param2, state);
    if (fast && event->type == INPUT_EV_REL &&
        (event->code == INPUT_REL_X || event->code == INPUT_REL_Y)) {
        int64_t scaled = (int64_t)event->value * PAIR_GAIN_PERCENT / 100;
        event->value = CLAMP(scaled, INT16_MIN, INT16_MAX);
    }
    return ret;
}

static const struct zmk_input_processor_driver_api zen_auto_mouse_driver_api = {
    .handle_event = zen_auto_mouse_handle_event,
};

#define ZEN_AUTO_MOUSE_INST(n)                                                                     \
    static struct zen_auto_mouse_data zen_auto_mouse_data_##n;                                     \
    static const struct zen_auto_mouse_config zen_auto_mouse_config_##n = {                        \
        .layer = DT_INST_PROP(n, layer),                                                           \
    };                                                                                             \
    static int zen_auto_mouse_init_##n(const struct device *dev) {                                 \
        struct zen_auto_mouse_data *data = dev->data;                                              \
        data->dev = dev;                                                                           \
        k_mutex_init(&data->lock);                                                                 \
        k_work_init_delayable(&data->work, auto_mouse_work_cb);                                    \
        return 0;                                                                                  \
    }                                                                                              \
    DEVICE_DT_INST_DEFINE(n, zen_auto_mouse_init_##n, NULL, &zen_auto_mouse_data_##n,              \
                          &zen_auto_mouse_config_##n, POST_KERNEL,                                 \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &zen_auto_mouse_driver_api);

DT_INST_FOREACH_STATUS_OKAY(ZEN_AUTO_MOUSE_INST)

/* &mo (also the hold side of &lt) calls activate even if the layer is
 * already on. Serialize that handoff with the timer. The recursive Zephyr
 * mutex also admits synchronous layer notifications on this thread. */
BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1);
int __wrap_zmk_keymap_layer_activate(zmk_keymap_layer_id_t layer) {
    struct zen_auto_mouse_data *data = &zen_auto_mouse_data_0;
    if (layer != zen_auto_mouse_config_0.layer || !data->dev) {
        return __real_zmk_keymap_layer_activate(layer);
    }

    k_mutex_lock(&data->lock, K_FOREVER);
    data->active = false;
    data->off_at = 0;
    data->start = (struct aml_start){0};
    int ret = __real_zmk_keymap_layer_activate(layer);
    k_mutex_unlock(&data->lock);
    return ret;
}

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

enum aml_exit_category {
    AML_EXIT_ALPHA = BIT(0),
    AML_EXIT_KEYPAD = BIT(1),
    AML_EXIT_NUMBER_ROW = BIT(2),
    AML_EXIT_SYMBOL = BIT(3),
};

#define AML_EXIT_ENABLED (AML_EXIT_ALPHA | AML_EXIT_KEYPAD | AML_EXIT_NUMBER_ROW)

static unsigned exit_category(uint32_t code) {
    if (ZMK_HID_USAGE_PAGE(code) != HID_USAGE_KEY) {
        return 0;
    }
    const uint16_t id = ZMK_HID_USAGE_ID(code);
    const uint8_t mods = SELECT_MODS(code) | zmk_hid_get_explicit_mods() |
                         zmk_hid_get_keyboard_report()->body.modifiers;
    if (id >= HID_USAGE_KEY_KEYBOARD_A && id <= HID_USAGE_KEY_KEYBOARD_Z) {
        return (mods & ~(MOD_LSFT | MOD_RSFT)) ? 0 : AML_EXIT_ALPHA;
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

static void exit_owned_aml(int64_t timestamp) {
    struct zen_auto_mouse_data *data = &zen_auto_mouse_data_0;
    const uint8_t layer = zen_auto_mouse_config_0.layer;
    if (!data->dev || k_mutex_lock(&data->lock, K_FOREVER) != 0) {
        return;
    }

    if (data->active && zmk_keymap_layer_active(layer)) {
        /* Drop ownership before synchronous layer events and before the
         * next position in the same scan can resolve against L1. */
        data->active = false;
        data->off_at = 0;
        data->start = (struct aml_start){0};
        data->last_key_time = timestamp;
        zmk_keymap_layer_deactivate(layer);
    }
    k_mutex_unlock(&data->lock);
}

int __real_zmk_behavior_invoke_binding(const struct zmk_behavior_binding *binding,
                                       struct zmk_behavior_binding_event event, bool pressed);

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

static bool pair_binding(const struct zmk_behavior_binding *binding,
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
static void pair_before_key(int64_t timestamp) {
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

int __wrap_zmk_behavior_invoke_binding(const struct zmk_behavior_binding *binding,
                                       struct zmk_behavior_binding_event event, bool pressed) {
    if (pair_binding(binding, event, pressed)) {
        return 0;
    }
    if (pressed && direct_keypress(binding, event)) {
        /* Freeze the resolved key across reentrant layer notifications.
         * ZMK retains the original layer snapshot for the eventual release. */
        const struct zmk_behavior_binding key = *binding;
        pair_before_key(event.timestamp);
        if (exit_category(key.param1) & AML_EXIT_ENABLED) {
            exit_owned_aml(event.timestamp);
        }
        return __real_zmk_behavior_invoke_binding(&key, event, true);
    }
    return __real_zmk_behavior_invoke_binding(binding, event, pressed);
}

/* --- Keeping track of what the rest of the keyboard is doing ----------------
 *
 * Two things we have to hear about:
 *   - keystrokes, for the guard window. Subscribed unconditionally, because
 *     unlike ZMK's build-time property this is a setting someone can turn on
 *     at any moment.
 *   - our layer being turned off by something else, so `active` does not go
 *     stale and leave us refusing to turn it on again.
 */

#define ZEN_AUTO_MOUSE_FOR_EACH(fn)                                                                \
    DT_INST_FOREACH_STATUS_OKAY(fn)

static void dismiss_locked(struct zen_auto_mouse_data *data) {
    data->start = (struct aml_start){0};
    /* Invalidate even motion that hasn't reached the worker yet. */
    data->off_at = 0;
    if (data->active) {
        k_work_reschedule(&data->work, K_NO_WAIT);
    }
}

void zen_auto_mouse_disable(void) {
    struct zen_auto_mouse_data *data = &zen_auto_mouse_data_0;
    if (data->dev && k_mutex_lock(&data->lock, K_FOREVER) == 0) {
        dismiss_locked(data);
        k_mutex_unlock(&data->lock);
    }
}

static void note_keystroke(const struct zmk_keycode_state_changed *key) {
    struct zen_auto_mouse_data *data = &zen_auto_mouse_data_0;
    const bool dismiss = key->usage_page == HID_USAGE_KEY &&
                         (key->keycode == HID_USAGE_KEY_KEYBOARD_LANG1 ||
                          key->keycode == HID_USAGE_KEY_KEYBOARD_LANG2);
    if (k_mutex_lock(&data->lock, dismiss ? K_FOREVER : K_MSEC(10)) != 0) {
        return;
    }
    data->last_key_time = key->timestamp;
    if (!data->active && zen_pointer_settings_payload()->auto_mouse_idle_ms > 0) {
        data->start = (struct aml_start){0};
    }
    if (dismiss) {
        dismiss_locked(data);
    }
    k_mutex_unlock(&data->lock);
}

#define NOTE_LAYER_CHANGE(n)                                                                       \
    {                                                                                              \
        struct zen_auto_mouse_data *data = &zen_auto_mouse_data_##n;                               \
        const struct zen_auto_mouse_config *cfg = &zen_auto_mouse_config_##n;                      \
        if (k_mutex_lock(&data->lock, K_MSEC(10)) == 0) {                                          \
            if (data->active && !zmk_keymap_layer_active(cfg->layer)) {                            \
                data->active = false;                                                              \
                data->off_at = 0;                                                                  \
            }                                                                                      \
            k_mutex_unlock(&data->lock);                                                           \
        }                                                                                          \
    }

static int zen_auto_mouse_event_listener(const zmk_event_t *eh) {
    const struct zmk_keycode_state_changed *key = as_zmk_keycode_state_changed(eh);
    if (key != NULL) {
        if (key->state) {
            note_keystroke(key);
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    if (as_zmk_layer_state_changed(eh) != NULL) {
        ZEN_AUTO_MOUSE_FOR_EACH(NOTE_LAYER_CHANGE)
    }

    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(zen_auto_mouse, zen_auto_mouse_event_listener);
ZMK_SUBSCRIPTION(zen_auto_mouse, zmk_keycode_state_changed);
ZMK_SUBSCRIPTION(zen_auto_mouse, zmk_layer_state_changed);

#else /* split peripheral: a device, but one that does nothing */

static int zen_auto_mouse_handle_event(const struct device *dev, struct input_event *event,
                                       uint32_t param1, uint32_t param2,
                                       struct zmk_input_processor_state *state) {
    ARG_UNUSED(dev);
    ARG_UNUSED(event);
    ARG_UNUSED(param1);
    ARG_UNUSED(param2);
    ARG_UNUSED(state);
    return ZMK_INPUT_PROC_CONTINUE;
}

static const struct zmk_input_processor_driver_api zen_auto_mouse_driver_api = {
    .handle_event = zen_auto_mouse_handle_event,
};

#define ZEN_AUTO_MOUSE_STUB(n)                                                                     \
    DEVICE_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL,                                  \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &zen_auto_mouse_driver_api);

DT_INST_FOREACH_STATUS_OKAY(ZEN_AUTO_MOUSE_STUB)

#endif /* ZEN_HAS_KEYMAP */

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */
