#include "key_cycle_mapper.h"

#include <assert.h>
#include <SDL3/SDL.h>

#include "android/input.h"
#include "control_msg.h"
#include "fps_mapper.h"
#include "mapping_config.h"
#include "screen.h"
#include "util/log.h"

/* -----------------------------------------------------------------------
 * Internal: pointer ID for a given instance slot
 * --------------------------------------------------------------------- */

static inline uint64_t
instance_pointer_id(unsigned inst) {
    return SC_POINTER_ID_KEY_CYCLE_BASE - (uint64_t) inst;
}

/* -----------------------------------------------------------------------
 * Internal: send one touch event for an instance
 * --------------------------------------------------------------------- */

static void
push_touch(struct sc_key_cycle_mapper         *km,
           unsigned                            inst,
           enum android_motionevent_action     action) {
    struct sc_size sz = km->screen->frame_size;
    float px = km->instances[inst].pos.x * sz.width;
    float py = km->instances[inst].pos.y * sz.height;

    struct sc_control_msg msg;
    msg.type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT;
    msg.inject_touch_event.action               = action;
    msg.inject_touch_event.pointer_id           = instance_pointer_id(inst);
    msg.inject_touch_event.position.screen_size = sz;
    msg.inject_touch_event.position.point.x     = (int32_t) px;
    msg.inject_touch_event.position.point.y     = (int32_t) py;
    msg.inject_touch_event.pressure             =
        (action == AMOTION_EVENT_ACTION_UP) ? 0.0f : 1.0f;
    msg.inject_touch_event.action_button        = 0;
    msg.inject_touch_event.buttons              = 0;

    if (!sc_controller_push_msg(km->controller, &msg)) {
        LOGW("[key_cycle] inst %u: could not push touch", inst);
    }
}

/* -----------------------------------------------------------------------
 * Internal: select a new item by index, updating touch accordingly
 * --------------------------------------------------------------------- */

static void
select_item(struct sc_key_cycle_mapper *km, unsigned inst, unsigned new_idx) {
    /* Layer gate: only fire if mappings_enabled and layer matches */
    if (km->fps_mapper->state != SC_FPS_STATE_ACTIVE ||
            km->instances[inst].layer != km->fps_mapper->active_layer) {
        return;
    }
    if (new_idx == km->instances[inst].selected && km->instances[inst].touch_down) {
        return; /* already selected and held */
    }

    /* Lift previous touch */
    if (km->instances[inst].touch_down) {
        push_touch(km, inst, AMOTION_EVENT_ACTION_UP);
        km->instances[inst].touch_down = false;
    }

    km->instances[inst].selected = new_idx;

    /* Press new touch */
    push_touch(km, inst, AMOTION_EVENT_ACTION_DOWN);
    km->instances[inst].touch_down = true;

    LOGI("[key_cycle] inst %u: selected item %u of %u",
         inst, new_idx, km->instances[inst].key_count);
}

/* -----------------------------------------------------------------------
 * Internal: find which instance (if any) owns a given keycode.
 * Returns instance index and key-within-cycle index via out params.
 * Returns false if not found.
 * --------------------------------------------------------------------- */

static bool
find_key(const struct sc_key_cycle_mapper *km,
         SDL_Keycode keycode,
         unsigned   *out_inst,
         unsigned   *out_key_idx) {
    for (unsigned i = 0; i < km->instance_count; i++) {
        for (unsigned k = 0; k < km->instances[i].key_count; k++) {
            const sc_input_descriptor *d = &km->instances[i].keys[k];
            if (d->type == SC_INPUT_TYPE_KEY && d->keycode == keycode) {
                *out_inst    = i;
                *out_key_idx = k;
                return true;
            }
        }
    }
    return false;
}

/* -----------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

void
sc_key_cycle_mapper_init(struct sc_key_cycle_mapper *km,
                         struct sc_controller       *controller,
                         struct sc_screen           *screen,
                         const struct sc_fps_mapper *fps_mapper,
                         const sc_cfg_key_cycle     *cycles,
                         size_t                      cycle_count) {
    assert(controller && screen && fps_mapper);

    km->controller    = controller;
    km->screen        = screen;
    km->fps_mapper    = fps_mapper;
    km->instance_count = 0;

    if (!cycles || cycle_count == 0) {
        return; /* no key cycles configured */
    }

    unsigned limit = (unsigned) cycle_count;
    if (limit > SC_KEY_CYCLE_MAPPER_MAX) {
        LOGW("[key_cycle] config has %u key cycles but max is %d; "
             "extra entries ignored", limit, SC_KEY_CYCLE_MAPPER_MAX);
        limit = SC_KEY_CYCLE_MAPPER_MAX;
    }

    for (unsigned i = 0; i < limit; i++) {
        km->instances[i].pos        = cycles[i].pos;
        km->instances[i].key_count  = cycles[i].key_count;
        km->instances[i].selected   = 0;
        km->instances[i].touch_down = false;
        km->instances[i].layer       = cycles[i].layer;

        for (unsigned k = 0; k < cycles[i].key_count; k++) {
            km->instances[i].keys[k] = cycles[i].keys[k];
        }
    }
    km->instance_count = limit;
}

void
sc_key_cycle_mapper_release_all(struct sc_key_cycle_mapper *km) {
    for (unsigned i = 0; i < km->instance_count; i++) {
        if (km->instances[i].touch_down) {
            push_touch(km, i, AMOTION_EVENT_ACTION_UP);
            km->instances[i].touch_down = false;
        }
    }
}

bool
sc_key_cycle_mapper_handle_event(struct sc_key_cycle_mapper *km,
                                 const SDL_Event            *event) {
    if (km->fps_mapper->state != SC_FPS_STATE_ACTIVE || km->instance_count == 0) {
        return false;
    }

    switch (event->type) {

        /* ----------------------------------------------------------------
         * KEY_DOWN: if any cycle key is pressed, sync selection to it
         * -------------------------------------------------------------- */
        case SDL_EVENT_KEY_DOWN: {
            if (event->key.repeat) {
                return false;
            }
            unsigned inst, key_idx;
            if (!find_key(km, event->key.key, &inst, &key_idx)) {
                return false;
            }
            /*
             * Don't consume the event — the key may also have a CZN_TOUCH
             * mapping that should fire normally.  We just sync our selection.
             */
            select_item(km, inst, key_idx);
            return false;
        }

        /* ----------------------------------------------------------------
         * MOUSE_WHEEL: scroll through cycle
         *   SDL: event->wheel.y > 0 = scroll up, < 0 = scroll down
         *   Spec: Wheel Up = previous, Wheel Down = next
         * -------------------------------------------------------------- */
        case SDL_EVENT_MOUSE_WHEEL: {
            if (km->instance_count == 0) {
                return false;
            }

            /*
             * Wheel events affect ALL configured cycles simultaneously.
             * If you have two independent cycles, both advance together.
             * A future phase could add a "wheel_group" field to target
             * specific cycles.
             */
            bool consumed = false;
            for (unsigned i = 0; i < km->instance_count; i++) {
                unsigned n = km->instances[i].key_count;
                if (n == 0) continue;

                unsigned cur = km->instances[i].selected;
                unsigned next;

                if (event->wheel.y > 0) {
                    /* Wheel Up = previous (wrap around) */
                    next = (cur == 0) ? (n - 1) : (cur - 1);
                } else if (event->wheel.y < 0) {
                    /* Wheel Down = next (wrap around) */
                    next = (cur + 1) % n;
                } else {
                    continue; /* horizontal scroll, ignore */
                }

                select_item(km, i, next);
                consumed = true;
            }
            return consumed;
        }

        default:
            return false;
    }
}