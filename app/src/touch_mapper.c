#include "touch_mapper.h"

#include <assert.h>
#include <SDL3/SDL.h>

#include "android/input.h"
#include "control_msg.h"
#include "fps_mapper.h"
#include "mapping_config.h"
#include "screen.h"
#include "util/log.h"

/* -----------------------------------------------------------------------
 * Hardcoded mapping table
 *
 * To add a new mapping add one more entry here.  When JSON loading is
 * implemented this table is replaced by the parsed result — nothing else
 * in the module changes.
 *
 * { .type=SC_INPUT_TYPE_MOUSE_BUTTON, .button=SDL_BUTTON_LEFT }   → bare left click, no modifiers
 * { .type=SC_INPUT_TYPE_KEY, .keycode=SDLK_T }             → bare T key, no modifiers
 * { .type=SC_INPUT_TYPE_MOUSE_BUTTON, .button=B, .required_mods=MOD }    → button + required modifier
 * --------------------------------------------------------------------- */

static const sc_touch_mapping SC_TOUCH_DEFAULT_MAPPINGS[] = {
    /* Left mouse button  → shoot position */
    {
        .input = { .type = SC_INPUT_TYPE_MOUSE_BUTTON,
                   .button = SDL_BUTTON_LEFT,
                   .required_mods = 0, .forbidden_mods = 0 },
        .pos_x = 0.8585f,
        .pos_y = 0.7329f,
    },
    /* Right mouse button → ADS / scope position */
    {
        .input = { .type = SC_INPUT_TYPE_MOUSE_BUTTON,
                   .button = SDL_BUTTON_RIGHT,
                   .required_mods = 0, .forbidden_mods = 0 },
        .pos_x = 0.9321f,
        .pos_y = 0.5424f,
    },
    /* Middle mouse button → ability / grenade position */
    {
        .input = { .type = SC_INPUT_TYPE_MOUSE_BUTTON,
                   .button = SDL_BUTTON_MIDDLE,
                   .required_mods = 0, .forbidden_mods = 0 },
        .pos_x = 0.9454f,
        .pos_y = 0.8798f,
    },
};

#define SC_TOUCH_DEFAULT_COUNT \
    (sizeof SC_TOUCH_DEFAULT_MAPPINGS / sizeof SC_TOUCH_DEFAULT_MAPPINGS[0])

/* -----------------------------------------------------------------------
 * Internal: pointer ID for a given slot index
 *
 * Slot 0 → SC_POINTER_ID_TOUCH_BASE     (= (uint64_t)-7)
 * Slot 1 → SC_POINTER_ID_TOUCH_BASE - 1 (= (uint64_t)-8)
 * …
 * --------------------------------------------------------------------- */

static inline uint64_t
slot_pointer_id(unsigned slot) {
    return SC_POINTER_ID_TOUCH_BASE - (uint64_t) slot;
}

/* -----------------------------------------------------------------------
 * Internal: push one touch event to the controller
 * --------------------------------------------------------------------- */

static bool
push_touch(struct sc_touch_mapper             *tm,
           unsigned                            slot,
           enum android_motionevent_action     action,
           float                               x,
           float                               y) {
    struct sc_size sz = tm->screen->frame_size;

    struct sc_control_msg msg;
    msg.type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT;
    msg.inject_touch_event.action               = action;
    msg.inject_touch_event.pointer_id           = slot_pointer_id(slot);
    msg.inject_touch_event.position.screen_size = sz;
    msg.inject_touch_event.position.point.x     = (int32_t) x;
    msg.inject_touch_event.position.point.y     = (int32_t) y;
    msg.inject_touch_event.pressure             =
        (action == AMOTION_EVENT_ACTION_UP) ? 0.0f : 1.0f;
    msg.inject_touch_event.action_button        = 0;
    msg.inject_touch_event.buttons              = 0;

    if (!sc_controller_push_msg(tm->controller, &msg)) {
        LOGW("[touch_mapper] slot %u: could not push touch event", slot);
        return false;
    }
    return true;
}

/* -----------------------------------------------------------------------
 * Internal: modifier matching
 *
 * Strips lock bits (NUM / CAPS / SCROLL) before comparing so users never
 * need to account for Num Lock state.
 * --------------------------------------------------------------------- */

#define SC_TOUCH_LOCK_BITS (SDL_KMOD_NUM | SDL_KMOD_CAPS | SDL_KMOD_SCROLL)

static inline SDL_Keymod
strip_lock_bits(SDL_Keymod mod) {
    return mod & (SDL_Keymod) ~SC_TOUCH_LOCK_BITS;
}

/*
 * A generic modifier name ("Shift", "Ctrl", "Alt") is parsed to the combined
 * mask SDL_KMOD_SHIFT = LSHIFT|RSHIFT.  It must mean "either one", not "both",
 * so each left/right pair is checked as a group: if both bits are required
 * (generic name) one of them being down is enough; if only one side is
 * required (LeftShift / RightShift) that exact side must be down.
 */
static bool
mod_group_ok(SDL_Keymod mods, SDL_Keymod required,
             SDL_Keymod left, SDL_Keymod right) {
    SDL_Keymod req = required & (left | right);
    if (!req) {
        return true;
    }
    if (req == (left | right)) {
        return (mods & (left | right)) != 0;
    }
    return (mods & req) == req;
}

static bool
mods_match(const sc_input_descriptor *input, SDL_Keymod current_mods) {
    SDL_Keymod mods = strip_lock_bits(current_mods);
    SDL_Keymod req  = input->required_mods;

    if (!mod_group_ok(mods, req, SDL_KMOD_LSHIFT, SDL_KMOD_RSHIFT) ||
        !mod_group_ok(mods, req, SDL_KMOD_LCTRL,  SDL_KMOD_RCTRL)  ||
        !mod_group_ok(mods, req, SDL_KMOD_LALT,   SDL_KMOD_RALT)   ||
        !mod_group_ok(mods, req, SDL_KMOD_LGUI,   SDL_KMOD_RGUI)) {
        return false;
    }
    /* All forbidden bits must be clear */
    if (mods & input->forbidden_mods) {
        return false;
    }
    return true;
}

/* Number of modifier *groups* an input requires (Shift, Ctrl, Alt, GUI). */
static int
mod_specificity(const sc_input_descriptor *input) {
    SDL_Keymod r = input->required_mods;
    return ((r & SDL_KMOD_SHIFT) != 0) + ((r & SDL_KMOD_CTRL) != 0)
         + ((r & SDL_KMOD_ALT)   != 0) + ((r & SDL_KMOD_GUI)  != 0);
}

/* -----------------------------------------------------------------------
 * Internal: find the slot index whose input matches an event
 *
 * Returns the slot index, or SC_TOUCH_MAPPER_MAX_MAPPINGS if not found.
 * --------------------------------------------------------------------- */

/*
 * Only mappings that belong to the currently active layer are candidates, so
 * the same key / button may be bound differently in different layers without
 * an entry of an inactive layer shadowing the one that should fire.
 *
 * Among all mappings matching the event, pick the most specific one (most
 * required modifier groups); ties go to the first in the table.  This makes
 * "F" and "Shift+F" independent of their order in the JSON: holding Shift
 * selects the Shift+F mapping, otherwise plain F.
 */
static unsigned
find_slot_for_key(const struct sc_touch_mapper *tm,
                  SDL_Keycode keycode, SDL_Keymod mods) {
    unsigned best = SC_TOUCH_MAPPER_MAX_MAPPINGS;
    int best_spec = -1;
    for (unsigned i = 0; i < tm->mapping_count; i++) {
        const sc_input_descriptor *in = &tm->mappings[i].input;
        if (tm->mappings[i].layer != tm->fps_mapper->active_layer) {
            continue; /* belongs to another layer */
        }
        if (in->type == SC_INPUT_TYPE_KEY &&
                in->keycode == keycode &&
                mods_match(in, mods)) {
            int spec = mod_specificity(in);
            if (spec > best_spec) {
                best = i;
                best_spec = spec;
            }
        }
    }
    return best;
}

static unsigned
find_slot_for_button(const struct sc_touch_mapper *tm,
                     uint8_t button, SDL_Keymod mods) {
    unsigned best = SC_TOUCH_MAPPER_MAX_MAPPINGS;
    int best_spec = -1;
    for (unsigned i = 0; i < tm->mapping_count; i++) {
        const sc_input_descriptor *in = &tm->mappings[i].input;
        if (tm->mappings[i].layer != tm->fps_mapper->active_layer) {
            continue; /* belongs to another layer */
        }
        if (in->type == SC_INPUT_TYPE_MOUSE_BUTTON &&
                in->button == button &&
                mods_match(in, mods)) {
            int spec = mod_specificity(in);
            if (spec > best_spec) {
                best = i;
                best_spec = spec;
            }
        }
    }
    return best;
}

static unsigned
find_slot_for_wheel(const struct sc_touch_mapper *tm,
                    int dir, SDL_Keymod mods) {
    unsigned best = SC_TOUCH_MAPPER_MAX_MAPPINGS;
    int best_spec = -1;
    for (unsigned i = 0; i < tm->mapping_count; i++) {
        const sc_input_descriptor *in = &tm->mappings[i].input;
        if (tm->mappings[i].layer != tm->fps_mapper->active_layer) {
            continue; /* belongs to another layer */
        }
        if (in->type == SC_INPUT_TYPE_WHEEL &&
                in->wheel_dir == dir &&
                mods_match(in, mods)) {
            int spec = mod_specificity(in);
            if (spec > best_spec) {
                best = i;
                best_spec = spec;
            }
        }
    }
    return best;
}

/* -----------------------------------------------------------------------
 * Internal: touch lifecycle for a single slot
 * --------------------------------------------------------------------- */

static void
slot_press(struct sc_touch_mapper *tm, unsigned slot) {
    sc_touch_slot    *s = &tm->slots[slot];
    sc_touch_mapping *m = &tm->mappings[slot];

    if (s->active) {
        return; /* already down — ignore (no auto-repeat) */
    }

    /* Layer gate: only fire if mappings_enabled and layer matches */
    if (tm->fps_mapper->state != SC_FPS_STATE_ACTIVE ||
            m->layer != tm->fps_mapper->active_layer) {
        return;
    }

    struct sc_size sz = tm->screen->frame_size;
    float px = m->pos_x * sz.width;
    float py = m->pos_y * sz.height;

    /*
     * Free-cursor EXIT: deactivate before sending touch so the touch lands
     * at the configured position with the camera already resumed.
     */
    if (m->free_cursor == SC_FREE_CURSOR_EXIT) {
        sc_fps_mapper_exit_free_cursor(tm->fps_mapper);
    }

    if (push_touch(tm, slot, AMOTION_EVENT_ACTION_DOWN, px, py)) {
        s->active = true;
        s->cur_x  = px;
        s->cur_y  = py;
        LOGI("[touch_mapper] slot %u DOWN (%.0f, %.0f)", slot, px, py);

        /*
         * Free-cursor ENTER: activate after touch DOWN so the finger is
         * already on screen before the cursor appears.
         * Warp cursor to the touch position in frame pixels — close enough
         * for MVP since scrcpy window usually matches frame aspect ratio.
         */
        if (m->free_cursor == SC_FREE_CURSOR_ENTER) {
            int wx = (int) px;
            int wy = (int) py;
            sc_fps_mapper_enter_free_cursor(tm->fps_mapper, wx, wy);
        }
    }
}

static void
slot_release(struct sc_touch_mapper *tm, unsigned slot) {
    sc_touch_slot *s = &tm->slots[slot];

    if (!s->active) {
        return;
    }

    push_touch(tm, slot, AMOTION_EVENT_ACTION_UP, s->cur_x, s->cur_y);
    s->active = false;
    LOGI("[touch_mapper] slot %u UP", slot);
}

/* -----------------------------------------------------------------------
 * Wheel tap: a wheel tick has no "release", so the finger goes DOWN at the
 * mapped position and is lifted SC_TOUCH_WHEEL_TAP_MS later by an SDL timer
 * (an instant DOWN+UP is dropped by many games).  While a tap is in flight
 * further ticks on the same mapping are ignored, so a fast scroll cannot
 * send a second DOWN for a pointer that is already down.
 * --------------------------------------------------------------------- */

#define SC_TOUCH_WHEEL_TAP_MS 40

struct wheel_tap {
    struct sc_touch_mapper *tm;
    unsigned                slot;
    float                   x, y;
};

static Uint32 SDLCALL
wheel_tap_release(void *userdata, SDL_TimerID id, Uint32 interval) {
    (void) id;
    (void) interval;
    struct wheel_tap *tap = userdata;
    push_touch(tap->tm, tap->slot, AMOTION_EVENT_ACTION_UP, tap->x, tap->y);
    SDL_SetAtomicInt(&tap->tm->slots[tap->slot].wheel_busy, 0);
    SDL_free(tap);
    return 0; /* one-shot */
}

static void
slot_wheel_tap(struct sc_touch_mapper *tm, unsigned slot) {
    sc_touch_slot    *s = &tm->slots[slot];
    sc_touch_mapping *m = &tm->mappings[slot];

    if (tm->fps_mapper->state != SC_FPS_STATE_ACTIVE ||
            m->layer != tm->fps_mapper->active_layer) {
        return;
    }
    if (!SDL_CompareAndSwapAtomicInt(&s->wheel_busy, 0, 1)) {
        return; /* previous tap of this mapping still in flight */
    }

    struct sc_size sz = tm->screen->frame_size;
    float px = m->pos_x * sz.width;
    float py = m->pos_y * sz.height;

    if (!push_touch(tm, slot, AMOTION_EVENT_ACTION_DOWN, px, py)) {
        SDL_SetAtomicInt(&s->wheel_busy, 0);
        return;
    }
    LOGI("[touch_mapper] slot %u WHEEL TAP (%.0f, %.0f)", slot, px, py);

    struct wheel_tap *tap = SDL_malloc(sizeof *tap);
    if (tap) {
        tap->tm = tm; tap->slot = slot; tap->x = px; tap->y = py;
        if (SDL_AddTimer(SC_TOUCH_WHEEL_TAP_MS, wheel_tap_release, tap)) {
            return;
        }
        SDL_free(tap);
    }
    /* No timer available: lift immediately rather than leave a stuck finger */
    push_touch(tm, slot, AMOTION_EVENT_ACTION_UP, px, py);
    SDL_SetAtomicInt(&s->wheel_busy, 0);
}

/* -----------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

void
sc_touch_mapper_init(struct sc_touch_mapper     *tm,
                     struct sc_controller       *controller,
                     struct sc_screen           *screen,
                     struct sc_fps_mapper       *fps_mapper,
                     const sc_cfg_touch         *touches,
                     size_t                      touch_count) {
    assert(controller && screen && fps_mapper);

    tm->controller = controller;
    tm->screen     = screen;
    tm->fps_mapper = fps_mapper;

    if (touches && touch_count > 0) {
        /* Config-driven mappings: translate sc_cfg_touch → sc_touch_mapping */
        if (touch_count > SC_TOUCH_MAPPER_MAX_MAPPINGS) {
            LOGW("[touch_mapper] config has %u touch mappings but max is %u; "
                 "extra entries ignored",
                 (unsigned) touch_count,
                 (unsigned) SC_TOUCH_MAPPER_MAX_MAPPINGS);
            touch_count = SC_TOUCH_MAPPER_MAX_MAPPINGS;
        }
        tm->mapping_count = (unsigned) touch_count;
        for (unsigned i = 0; i < tm->mapping_count; i++) {
            tm->mappings[i].input       = touches[i].input;
            tm->mappings[i].pos_x       = touches[i].pos.x;
            tm->mappings[i].pos_y       = touches[i].pos.y;
            tm->mappings[i].free_cursor = touches[i].free_cursor;
            tm->mappings[i].layer        = touches[i].layer;
            tm->slots[i] = (sc_touch_slot){ .active = false,
                                            .cur_x = 0.0f, .cur_y = 0.0f };
        }
    } else {
        /* Compiled-in fallback table */
        assert(SC_TOUCH_DEFAULT_COUNT <= SC_TOUCH_MAPPER_MAX_MAPPINGS);
        tm->mapping_count = SC_TOUCH_DEFAULT_COUNT;
        for (unsigned i = 0; i < SC_TOUCH_DEFAULT_COUNT; i++) {
            tm->mappings[i] = SC_TOUCH_DEFAULT_MAPPINGS[i];
            tm->slots[i]    = (sc_touch_slot){ .active = false,
                                               .cur_x = 0.0f, .cur_y = 0.0f };
        }
    }

    /* Zero-init any unused slots */
    for (unsigned i = tm->mapping_count;
         i < SC_TOUCH_MAPPER_MAX_MAPPINGS; i++) {
        tm->slots[i] = (sc_touch_slot){ .active = false };
    }
}

void
sc_touch_mapper_release_all(struct sc_touch_mapper *tm) {
    for (unsigned i = 0; i < tm->mapping_count; i++) {
        slot_release(tm, i);
    }
}

bool
sc_touch_mapper_handle_event_exit_only(struct sc_touch_mapper *tm,
                                       const SDL_Event        *event) {
    /*
     * Identical logic to sc_touch_mapper_handle_event but skips any
     * mapping whose free_cursor role is not SC_FREE_CURSOR_EXIT.
     * This lets fps_mapper call us during free-cursor mode without
     * triggering regular shoot/ADS/etc. mappings.
     */
    if (tm->fps_mapper->state != SC_FPS_STATE_ACTIVE) {
        return false;
    }

    switch (event->type) {
        case SDL_EVENT_KEY_DOWN: {
            if (event->key.repeat) {
                unsigned slot = find_slot_for_key(tm, event->key.key,
                                                  event->key.mod);
                if (slot >= tm->mapping_count) return false;
                return tm->mappings[slot].free_cursor == SC_FREE_CURSOR_EXIT;
            }
            unsigned slot = find_slot_for_key(tm, event->key.key,
                                              event->key.mod);
            if (slot >= tm->mapping_count) return false;
            if (tm->mappings[slot].free_cursor != SC_FREE_CURSOR_EXIT)
                return false;
            slot_press(tm, slot);
            return true;
        }
        case SDL_EVENT_KEY_UP: {
            bool consumed = false;
            for (unsigned i = 0; i < tm->mapping_count; i++) {
                const sc_input_descriptor *in = &tm->mappings[i].input;
                if (tm->mappings[i].free_cursor != SC_FREE_CURSOR_EXIT)
                    continue;
                if (in->type == SC_INPUT_TYPE_KEY &&
                        in->keycode == event->key.key &&
                        tm->slots[i].active) {
                    slot_release(tm, i);
                    consumed = true;
                }
            }
            return consumed;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            SDL_Keymod mods = SDL_GetModState();
            unsigned slot = find_slot_for_button(tm, event->button.button,
                                                 mods);
            if (slot >= tm->mapping_count) return false;
            if (tm->mappings[slot].free_cursor != SC_FREE_CURSOR_EXIT)
                return false;
            slot_press(tm, slot);
            return true;
        }
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            bool consumed = false;
            for (unsigned i = 0; i < tm->mapping_count; i++) {
                const sc_input_descriptor *in = &tm->mappings[i].input;
                if (tm->mappings[i].free_cursor != SC_FREE_CURSOR_EXIT)
                    continue;
                if (in->type == SC_INPUT_TYPE_MOUSE_BUTTON &&
                        in->button == event->button.button &&
                        tm->slots[i].active) {
                    slot_release(tm, i);
                    consumed = true;
                }
            }
            return consumed;
        }
        default:
            return false;
    }
}

bool
sc_touch_mapper_handle_event(struct sc_touch_mapper *tm,
                             const SDL_Event        *event) {
    /*
     * Only operate while FPS mode is active.  fps_mapper calls us from
     * inside its own event handler (after the mode check) so this guard is
     * redundant in normal flow, but it makes the module safe to call from
     * any context.
     */
    if (tm->fps_mapper->state != SC_FPS_STATE_ACTIVE) {
        return false;
    }

    switch (event->type) {

        /* ----------------------------------------------------------------
         * Keyboard key down
         * -------------------------------------------------------------- */
        case SDL_EVENT_KEY_DOWN: {
            if (event->key.repeat) {
                /*
                 * Swallow auto-repeat only for keys we own, to prevent the
                 * key propagating and triggering scrcpy shortcuts.
                 */
                unsigned slot = find_slot_for_key(tm, event->key.key,
                                                  event->key.mod);
                return slot < tm->mapping_count;
            }
            unsigned slot = find_slot_for_key(tm, event->key.key,
                                              event->key.mod);
            if (slot >= tm->mapping_count) {
                return false; /* not our key */
            }
            slot_press(tm, slot);
            return true;
        }

        /* ----------------------------------------------------------------
         * Keyboard key up
         * -------------------------------------------------------------- */
        case SDL_EVENT_KEY_UP: {
            /*
             * On key-up we don't check modifiers: the user may have released
             * a modifier before the main key, so the modifier state at UP time
             * can differ from what it was at DOWN time.  Instead we check
             * whether any active slot owns this key at all.
             */
            bool consumed = false;
            for (unsigned i = 0; i < tm->mapping_count; i++) {
                const sc_input_descriptor *in = &tm->mappings[i].input;
                if (in->type == SC_INPUT_TYPE_KEY &&
                        in->keycode == event->key.key &&
                        tm->slots[i].active) {
                    slot_release(tm, i);
                    consumed = true;
                }
            }
            return consumed;
        }

        /* ----------------------------------------------------------------
         * Mouse button down
         * -------------------------------------------------------------- */
        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            /*
             * SDL provides the current modifier state via SDL_GetModState()
             * rather than in the button event itself.  We call it here so
             * modifier-qualified mouse mappings (e.g. Shift+RightClick) can
             * be matched correctly.
             */
            SDL_Keymod mods = SDL_GetModState();
            unsigned slot = find_slot_for_button(tm, event->button.button,
                                                 mods);
            if (slot >= tm->mapping_count) {
                return false;
            }
            slot_press(tm, slot);
            return true;
        }

        /* ----------------------------------------------------------------
         * Mouse button up
         * -------------------------------------------------------------- */
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            /*
             * Same rationale as KEY_UP: don't check modifiers on release,
             * only match by button and active state.
             */
            bool consumed = false;
            for (unsigned i = 0; i < tm->mapping_count; i++) {
                const sc_input_descriptor *in = &tm->mappings[i].input;
                if (in->type == SC_INPUT_TYPE_MOUSE_BUTTON &&
                        in->button == event->button.button &&
                        tm->slots[i].active) {
                    slot_release(tm, i);
                    consumed = true;
                }
            }
            return consumed;
        }

        /* ----------------------------------------------------------------
         * Mouse wheel: tap at the mapped position (WheelUp / WheelDown)
         * -------------------------------------------------------------- */
        case SDL_EVENT_MOUSE_WHEEL: {
            float y = event->wheel.y;
            if (y == 0.0f) {
                return false; /* horizontal scroll: not mappable */
            }
            int dir = y > 0.0f ? 1 : -1;
            if (event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
                dir = -dir; /* natural-scrolling: report physical direction */
            }
            unsigned slot = find_slot_for_wheel(tm, dir, SDL_GetModState());
            if (slot >= tm->mapping_count) {
                return false;
            }
            slot_wheel_tap(tm, slot);
            return true;
        }

        default:
            return false;
    }
}