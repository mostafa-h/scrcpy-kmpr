#include "movement_mapper.h"

#include <assert.h>
#include <math.h>
#include <SDL3/SDL.h>

#include "android/input.h"
#include "control_msg.h"
#include "fps_mapper.h"   /* only for sc_fps_mapper.enabled — read-only */
#include "mapping_config.h"
#include "screen.h"
#include "util/log.h"

/* -----------------------------------------------------------------------
 * Touch helpers
 * --------------------------------------------------------------------- */

static bool
push_move_touch(struct sc_movement_mapper *mm,
                enum android_motionevent_action action,
                float x, float y) {
    struct sc_size sz = mm->screen->frame_size;

    struct sc_control_msg msg;
    msg.type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT;
    msg.inject_touch_event.action               = action;
    msg.inject_touch_event.pointer_id           = SC_POINTER_ID_MOVE_FINGER;
    msg.inject_touch_event.position.screen_size = sz;
    msg.inject_touch_event.position.point.x     = (int32_t) x;
    msg.inject_touch_event.position.point.y     = (int32_t) y;
    msg.inject_touch_event.pressure             =
        (action == AMOTION_EVENT_ACTION_UP) ? 0.0f : 1.0f;
    msg.inject_touch_event.action_button        = 0;
    msg.inject_touch_event.buttons              = 0;

    if (!sc_controller_push_msg(mm->controller, &msg)) {
        LOGW("[movement_mapper] Could not push touch event");
        return false;
    }
    return true;
}

/* -----------------------------------------------------------------------
 * Direction calculation
 *
 * Each axis is calculated independently so that asymmetric offsets (e.g.
 * Up ≠ Down) work correctly.  For diagonal movement we scale both axes by
 * 1/√2 so the combined vector length equals the single-axis offset — this
 * makes diagonal movement feel the same speed as cardinal movement, matching
 * how a real analogue stick works.
 * --------------------------------------------------------------------- */

static void
compute_target(struct sc_movement_mapper *mm, float *out_x, float *out_y) {
    struct sc_size sz = mm->screen->frame_size;
    bool sprint = (mm->key_state & SC_MOVE_KEY_SHIFT) != 0;

    /* Determine which cardinal axes are active */
    bool up    = (mm->key_state & SC_MOVE_KEY_W) != 0;
    bool down  = (mm->key_state & SC_MOVE_KEY_S) != 0;
    bool left  = (mm->key_state & SC_MOVE_KEY_A) != 0;
    bool right = (mm->key_state & SC_MOVE_KEY_D) != 0;

    /* Resolve opposites: W+S = no vertical movement, A+D = no horizontal */
    bool vert  = up  != down;   /* XOR: true if exactly one is pressed */
    bool horiz = left != right;

    /* Diagonal scale: 1/√2 ≈ 0.7071 when both axes active, 1.0 otherwise */
    float scale = (vert && horiz) ? 0.70710678f : 1.0f;

    /* Vertical offset */
    float dy = 0.0f;
    if (vert) {
        float base_offset = up
            ? (sprint ? mm->offset_sprint : mm->offset_up)
            : (sprint ? mm->offset_sprint : mm->offset_down);
        dy = up ? -(base_offset * scale * sz.height)
                :  (base_offset * scale * sz.height);
    }

    /* Horizontal offset */
    float dx = 0.0f;
    if (horiz) {
        float base_offset = left
            ? (sprint ? mm->offset_sprint : mm->offset_left)
            : (sprint ? mm->offset_sprint : mm->offset_right);
        dx = left ? -(base_offset * scale * sz.width)
                  :  (base_offset * scale * sz.width);
    }

    *out_x = sz.width  * mm->center.x + dx;
    *out_y = sz.height * mm->center.y + dy;
}

/* -----------------------------------------------------------------------
 * Internal state machine
 * --------------------------------------------------------------------- */

/* Returns the set of movement bits only (strips the shift modifier) */
static inline unsigned
direction_bits(unsigned key_state) {
    return key_state & (SC_MOVE_KEY_W | SC_MOVE_KEY_A |
                        SC_MOVE_KEY_S | SC_MOVE_KEY_D);
}

static void
update_touch(struct sc_movement_mapper *mm) {
    bool any_direction = direction_bits(mm->key_state) != 0;

    if (!any_direction) {
        /* No direction keys held: release the finger */
        sc_movement_mapper_release(mm);
        return;
    }

    float tx, ty;
    compute_target(mm, &tx, &ty);

    if (!mm->touch_down) {
        /*
         * First key pressed: plant finger at center, then move it.
         * Two events so the game registers the joystick area correctly.
         */
        struct sc_size sz = mm->screen->frame_size;
        float cx = sz.width  * mm->center.x;
        float cy = sz.height * mm->center.y;

        push_move_touch(mm, AMOTION_EVENT_ACTION_DOWN, cx, cy);
        mm->touch_down = true;
        mm->cur_x = cx;
        mm->cur_y = cy;

        LOGI("[movement_mapper] joystick DOWN at center (%.0f, %.0f)", cx, cy);
    }

    /* Only send MOVE when the target position has actually changed */
    if ((int32_t) tx != (int32_t) mm->cur_x ||
        (int32_t) ty != (int32_t) mm->cur_y) {
        push_move_touch(mm, AMOTION_EVENT_ACTION_MOVE, tx, ty);
        mm->cur_x = tx;
        mm->cur_y = ty;
    }
}

/* -----------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

void
sc_movement_mapper_configure(struct sc_movement_mapper *mm,
                             const sc_cfg_movement     *cfg) {
    /* No finger or held key may survive a change of geometry / bindings */
    sc_movement_mapper_reset(mm);
    mm->configured = true;

    if (cfg) {
        /* Geometry from parsed config */
        mm->layer          = cfg->layer;
        mm->center        = cfg->center;
        mm->offset_up     = cfg->offset_up;
        mm->offset_down   = cfg->offset_down;
        mm->offset_left   = cfg->offset_left;
        mm->offset_right  = cfg->offset_right;
        mm->offset_sprint = cfg->offset_sprint;

        /*
         * Key bindings from parsed config.
         * Movement keys must be SC_INPUT_TYPE_KEY — the movement mapper
         * only handles keyboard input.  Log a warning and fall back to the
         * default for any binding that was parsed as a mouse button.
         */
#define EXTRACT_KEY(field, default_key)                                      \
        do {                                                                  \
            if (cfg->field.type == SC_INPUT_TYPE_KEY) {                      \
                mm->field = cfg->field.keycode;                              \
            } else {                                                          \
                LOGW("[movement_mapper] binding '" #field "' is not a "      \
                     "keyboard key — using default");                        \
                mm->field = (default_key);                                   \
            }                                                                 \
        } while (0)

        EXTRACT_KEY(key_up,     SDLK_W);
        EXTRACT_KEY(key_down,   SDLK_S);
        EXTRACT_KEY(key_left,   SDLK_A);
        EXTRACT_KEY(key_right,  SDLK_D);
        EXTRACT_KEY(key_sprint, SDLK_LSHIFT);

#undef EXTRACT_KEY
    } else {
        /* Compiled-in fallback values */
        mm->layer          = SC_MAPPING_LAYER_FPS;
        mm->center.x      = SC_MOVE_DEFAULT_CENTER_X;
        mm->center.y      = SC_MOVE_DEFAULT_CENTER_Y;
        mm->offset_up     = SC_MOVE_DEFAULT_OFFSET_UP;
        mm->offset_down   = SC_MOVE_DEFAULT_OFFSET_DOWN;
        mm->offset_left   = SC_MOVE_DEFAULT_OFFSET_LEFT;
        mm->offset_right  = SC_MOVE_DEFAULT_OFFSET_RIGHT;
        mm->offset_sprint = SC_MOVE_DEFAULT_OFFSET_SPRINT;
        mm->key_up     = SDLK_W;
        mm->key_down   = SDLK_S;
        mm->key_left   = SDLK_A;
        mm->key_right  = SDLK_D;
        mm->key_sprint = SDLK_LSHIFT;
    }
}

void
sc_movement_mapper_clear(struct sc_movement_mapper *mm) {
    sc_movement_mapper_reset(mm);
    mm->configured = false;
}

void
sc_movement_mapper_init(struct sc_movement_mapper  *mm,
                        struct sc_controller       *controller,
                        struct sc_screen           *screen,
                        const struct sc_fps_mapper *fps_mapper,
                        const sc_cfg_movement      *cfg) {
    assert(controller && screen && fps_mapper);
    mm->controller = controller;
    mm->screen     = screen;
    mm->fps_mapper = fps_mapper;
    mm->key_state  = 0;
    mm->touch_down = false;
    mm->cur_x      = 0.0f;
    mm->cur_y      = 0.0f;
    mm->configured = false;
    sc_movement_mapper_configure(mm, cfg);
}

void
sc_movement_mapper_release(struct sc_movement_mapper *mm) {
    if (!mm->touch_down) {
        return;
    }
    push_move_touch(mm, AMOTION_EVENT_ACTION_UP, mm->cur_x, mm->cur_y);
    mm->touch_down = false;
    LOGI("[movement_mapper] joystick UP");
}

void
sc_movement_mapper_reset(struct sc_movement_mapper *mm) {
    sc_movement_mapper_release(mm);   /* touch-up only if finger is down */
    mm->key_state = 0;
}

bool
sc_movement_mapper_handle_event(struct sc_movement_mapper *mm,
                                const SDL_Event           *event) {
    /* Gate everything on FPS mode being active */
    if (mm->fps_mapper->state != SC_FPS_STATE_ACTIVE) {
        return false;
    }

    /* The active layer has no movement mapping */
    if (!mm->configured) {
        return false;
    }

    switch (event->type) {

        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            /* Ignore auto-repeat: we track state, not individual presses */
            if (event->key.repeat) {
                /*
                 * Still consume the event so scrcpy doesn't forward it to
                 * the device while FPS mode is active.
                 */
                return true;
            }

            bool down = (event->type == SDL_EVENT_KEY_DOWN);
            unsigned bit = 0;

            SDL_Keycode k = event->key.key;
            if      (k == mm->key_up)     bit = SC_MOVE_KEY_W;
            else if (k == mm->key_down)   bit = SC_MOVE_KEY_S;
            else if (k == mm->key_left)   bit = SC_MOVE_KEY_A;
            else if (k == mm->key_right)  bit = SC_MOVE_KEY_D;
            else if (k == mm->key_sprint) bit = SC_MOVE_KEY_SHIFT;
            else return false; /* not our key */

            unsigned old_dir = direction_bits(mm->key_state);

            if (down) {
                mm->key_state |= bit;
            } else {
                mm->key_state &= ~bit;
            }

            unsigned new_dir = direction_bits(mm->key_state);

            /*
             * Only call update_touch when the movement direction actually
             * changed.  Sprint-only changes (Shift with no direction keys
             * pressed) still update so the offset is applied immediately
             * when a direction key is added.
             *
             * Exception: if only Shift changed and there are no direction
             * keys at all, there is nothing to update.
             */
            bool dir_changed   = (old_dir != new_dir);
            bool sprint_toggled = (bit == SC_MOVE_KEY_SHIFT) && (new_dir != 0);

            if (dir_changed || sprint_toggled) {
                update_touch(mm);
            }

            return true; /* consumed — do not forward to device */
        }

        case SDL_EVENT_WINDOW_FOCUS_LOST:
            /*
             * Release the joystick touch if the window loses focus.
             * Also reset key state so no phantom keys are held after focus
             * returns.
             */
            sc_movement_mapper_reset(mm);
            return false; /* don't consume; let fps_mapper handle it too */

        default:
            return false;
    }
}