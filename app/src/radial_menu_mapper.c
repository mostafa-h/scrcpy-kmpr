#include "radial_menu_mapper.h"

#include <assert.h>
#include <math.h>
#include <SDL3/SDL.h>

#include "android/input.h"
#include "control_msg.h"
#include "fps_mapper.h"   /* to set/clear fps_mapper->radial_active */
#include "mapping_config.h"
#include "screen.h"
#include "util/log.h"

/* -----------------------------------------------------------------------
 * Touch helpers
 * --------------------------------------------------------------------- */

static bool
push_radial_touch(struct sc_radial_menu_mapper        *rm,
                  enum android_motionevent_action  action,
                  float x, float y) {
    struct sc_size sz = rm->screen->frame_size;

    struct sc_control_msg msg;
    msg.type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT;
    msg.inject_touch_event.action               = action;
    msg.inject_touch_event.pointer_id           = SC_POINTER_ID_RADIAL_FINGER;
    msg.inject_touch_event.position.screen_size = sz;
    msg.inject_touch_event.position.point.x     = (int32_t) x;
    msg.inject_touch_event.position.point.y     = (int32_t) y;
    msg.inject_touch_event.pressure             =
        (action == AMOTION_EVENT_ACTION_UP) ? 0.0f : 1.0f;
    msg.inject_touch_event.action_button        = 0;
    msg.inject_touch_event.buttons              = 0;

    if (!sc_controller_push_msg(rm->controller, &msg)) {
        LOGW("[radial_menu] Could not push touch event");
        return false;
    }
    return true;
}

/* -----------------------------------------------------------------------
 * Geometry helpers
 * --------------------------------------------------------------------- */

/*
 * Compute the clamped finger position in frame pixels.
 *
 * The virtual offset (rm->offset_x, rm->offset_y) is accumulated raw mouse
 * deltas scaled by sensitivity.  We clamp its length to the configured touch
 * radius (in pixels) so the finger never leaves the menu circle, then add the
 * result to the menu centre.
 *
 * Using frame WIDTH for the pixel radius keeps the circle truly circular on
 * portrait frames (where height > width).
 */
static void
compute_finger_pos(const struct sc_radial_menu_mapper *rm,
                   float *out_x, float *out_y) {
    struct sc_size sz = rm->screen->frame_size;

    float cx = sz.width  * rm->center.x;
    float cy = sz.height * rm->center.y;

    float ox = rm->offset_x;
    float oy = rm->offset_y;

    /* Radius in frame pixels */
    float max_r = sz.width * rm->touch_radius;

    /* Clamp the offset vector to max_r */
    float dist_sq = ox * ox + oy * oy;
    if (dist_sq > max_r * max_r) {
        float dist  = sqrtf(dist_sq);
        float scale = max_r / dist;
        ox *= scale;
        oy *= scale;
    }

    *out_x = cx + ox;
    *out_y = cy + oy;
}

/* -----------------------------------------------------------------------
 * Activation / deactivation
 * --------------------------------------------------------------------- */

static void
radial_activate(struct sc_radial_menu_mapper *rm) {
    assert(!rm->active);

    rm->active   = true;
    rm->offset_x = 0.0f;
    rm->offset_y = 0.0f;

    /*
     * Tell fps_mapper to stop moving the camera touch while we own the mouse.
     * fps_mapper checks this flag in its MOUSE_MOTION handler.
     */
    rm->fps_mapper->radial_active = true;

    /* Plant the finger at the menu centre */
    struct sc_size sz = rm->screen->frame_size;
    float cx = sz.width  * rm->center.x;
    float cy = sz.height * rm->center.y;

    push_radial_touch(rm, AMOTION_EVENT_ACTION_DOWN, cx, cy);
    rm->touch_down = true;

    LOGI("[radial_menu] activated — finger DOWN at centre (%.0f, %.0f)", cx, cy);
}

static void
radial_deactivate(struct sc_radial_menu_mapper *rm) {
    if (!rm->active) {
        return;
    }

    /* Release the finger wherever it currently is */
    if (rm->touch_down) {
        float fx, fy;
        compute_finger_pos(rm, &fx, &fy);
        push_radial_touch(rm, AMOTION_EVENT_ACTION_UP, fx, fy);
        rm->touch_down = false;
        LOGI("[radial_menu] finger UP");
    }

    /* Give mouse control back to the camera */
    rm->fps_mapper->radial_active = false;
    rm->active = false;

    LOGI("[radial_menu] deactivated — camera resumes");
}

/* -----------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

void
sc_radial_menu_mapper_init(struct sc_radial_menu_mapper *rm,
                           struct sc_controller         *controller,
                           struct sc_screen             *screen,
                           struct sc_fps_mapper         *fps_mapper,
                           const sc_cfg_radial_menu     *cfg) {
    assert(controller && screen && fps_mapper);
    rm->controller = controller;
    rm->screen     = screen;
    rm->fps_mapper = fps_mapper;
    rm->active     = false;
    rm->touch_down = false;
    rm->offset_x   = 0.0f;
    rm->offset_y   = 0.0f;

    if (cfg) {
        /*
         * Activation input from parsed config.
         * Radial menus support both keyboard keys and mouse buttons — store
         * the full descriptor and match it at event time rather than
         * extracting a bare keycode now.  For now the runtime field is still
         * a keycode; log a warning if a non-key binding was configured so
         * the user knows it won't fire.
         *
         * TODO (future phase): replace rm->activation_key with a full
         * sc_input_descriptor so mouse-button activation works here too.
         */
        if (cfg->activation.type == SC_INPUT_TYPE_KEY) {
            rm->activation_key = cfg->activation.keycode;
        } else {
            LOGW("[radial_menu_mapper] activation binding is not a keyboard "
                 "key — mouse-button activation is not yet supported; "
                 "using default key");
            rm->activation_key = SC_RADIAL_DEFAULT_KEY;
        }
        rm->layer              = cfg->layer;
        rm->center            = cfg->center;
        rm->touch_radius      = cfg->touch_radius;
        rm->mouse_sensitivity = cfg->mouse_sensitivity;
    } else {
        rm->layer              = SC_MAPPING_LAYER_FPS;
        rm->activation_key    = SC_RADIAL_DEFAULT_KEY;
        rm->center.x          = SC_RADIAL_DEFAULT_CENTER_X;
        rm->center.y          = SC_RADIAL_DEFAULT_CENTER_Y;
        rm->touch_radius      = SC_RADIAL_DEFAULT_RADIUS;
        rm->mouse_sensitivity = SC_RADIAL_DEFAULT_SENSITIVITY;
    }
}

void
sc_radial_menu_mapper_release(struct sc_radial_menu_mapper *rm) {
    radial_deactivate(rm);   /* touch-up only if the finger is down */
    /* Also clear any stale key-hold state so re-enabling is clean */
    rm->active     = false;
    rm->touch_down = false;
    rm->offset_x   = 0.0f;
    rm->offset_y   = 0.0f;
}

bool
sc_radial_menu_mapper_handle_event(struct sc_radial_menu_mapper *rm,
                                   const SDL_Event              *event) {
    /*
     * We only care about events when FPS mode is active — fps_mapper checks
     * that before calling us, so we don't duplicate the guard here.
     */
    switch (event->type) {

        /* ----------------------------------------------------------------
         * Key down: activate on the configured key
         * -------------------------------------------------------------- */
        case SDL_EVENT_KEY_DOWN: {
            if (event->key.repeat) {
                /*
                 * Swallow auto-repeat for our key to prevent re-activating;
                 * don't consume other keys (return false so movement_mapper
                 * and the generic swallow can handle them).
                 */
                return event->key.key == rm->activation_key;
            }

            if (event->key.key != rm->activation_key) {
                return false; /* not our key */
            }

            if (!rm->active) {
                radial_activate(rm);
            }
            return true; /* consumed */
        }

        /* ----------------------------------------------------------------
         * Key up: deactivate
         * -------------------------------------------------------------- */
        case SDL_EVENT_KEY_UP: {
            if (event->key.key != rm->activation_key) {
                return false;
            }
            if (rm->active) {
                radial_deactivate(rm);
            }
            return true; /* consumed */
        }

        /* ----------------------------------------------------------------
         * Mouse motion: accumulate offset, clamp to radius, send MOVE
         * -------------------------------------------------------------- */
        case SDL_EVENT_MOUSE_MOTION: {
            if (!rm->active || !rm->touch_down) {
                return false;
            }

            rm->offset_x += (float)event->motion.xrel * rm->mouse_sensitivity;
            rm->offset_y += (float)event->motion.yrel * rm->mouse_sensitivity;

            /*
             * Clamp the accumulator itself, not just the local copy that
             * compute_finger_pos() uses for rendering. Without this,
             * offset_x/offset_y grow unboundedly for as long as the key is
             * held and the mouse moves. The rendered finger position still
             * looks clamped to the circle (compute_finger_pos limits that),
             * but once one axis's raw accumulated value dwarfs a normal
             * per-event delta, further motion on the OTHER axis barely
             * changes atan2(offset_y, offset_x) anymore — the selection
             * "sticks" toward whichever axis already dominates. That is the
             * root cause of vertical (or horizontal) selection becoming
             * unresponsive after a few seconds of sustained use.
             */
            {
                struct sc_size sz = rm->screen->frame_size;
                float max_r = sz.width * rm->touch_radius;
                float dist_sq = rm->offset_x * rm->offset_x
                              + rm->offset_y * rm->offset_y;
                if (dist_sq > max_r * max_r) {
                    float dist  = sqrtf(dist_sq);
                    float scale = max_r / dist;
                    rm->offset_x *= scale;
                    rm->offset_y *= scale;
                }
            }

            float fx, fy;
            compute_finger_pos(rm, &fx, &fy);
            push_radial_touch(rm, AMOTION_EVENT_ACTION_MOVE, fx, fy);

            /*
             * Consume the event so fps_mapper does NOT also move the camera
             * touch.  (fps_mapper checks radial_active as a belt-and-suspenders
             * guard, but consuming here is the primary mechanism.)
             */
            return true;
        }

        /* ----------------------------------------------------------------
         * Focus loss: clean up so the finger doesn't stick
         * -------------------------------------------------------------- */
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            if (rm->active) {
                radial_deactivate(rm);
            }
            return false; /* don't consume: fps_mapper needs this too */

        default:
            return false;
    }
}