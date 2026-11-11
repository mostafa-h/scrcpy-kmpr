#include "fps_mapper.h"

#include <assert.h>
#include <SDL3/SDL.h>

#include "android/input.h"
#include "control_msg.h"
#include "mapping_config.h"
#include "movement_mapper.h"
#include "radial_menu_mapper.h"
#include "key_cycle_mapper.h"
#include "touch_mapper.h"
#include "screen.h"
#include "util/log.h"

/*
 * If the controller's outgoing queue already holds this many messages,
 * treat it as backed up (e.g. a stalled socket send) and skip emitting
 * further camera MOVE updates until it drains; see the queue-size check in
 * the MOUSE_MOTION handler below.
 */
#define SC_FPS_MAPPER_BACKLOG_SKIP_THRESHOLD 8

/* -----------------------------------------------------------------------
 * Internal helpers
 * --------------------------------------------------------------------- */

static bool
push_touch(struct sc_fps_mapper *fm,
           enum android_motionevent_action action,
           float x, float y) {
    struct sc_size sz = fm->screen->frame_size;

    struct sc_control_msg msg;
    msg.type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT;
    msg.inject_touch_event.action         = action;
    msg.inject_touch_event.pointer_id     = SC_POINTER_ID_FPS_FINGER;
    msg.inject_touch_event.position.screen_size = sz;
    msg.inject_touch_event.position.point.x = (int32_t) x;
    msg.inject_touch_event.position.point.y = (int32_t) y;
    msg.inject_touch_event.pressure        =
        (action == AMOTION_EVENT_ACTION_UP) ? 0.0f : 1.0f;
    msg.inject_touch_event.action_button   = 0;
    msg.inject_touch_event.buttons         = 0;

    if (!sc_controller_push_msg(fm->controller, &msg)) {
        LOGW("[fps_mapper] Could not push touch event");
        return false;
    }
    return true;
}

static void
release_touch(struct sc_fps_mapper *fm) {
    if (!fm->touch_down) {
        return;
    }
    push_touch(fm, AMOTION_EVENT_ACTION_UP, fm->cur_x, fm->cur_y);
    fm->touch_down = false;
}

static void
start_touch_at_anchor(struct sc_fps_mapper *fm) {
    struct sc_size sz = fm->screen->frame_size;
    fm->cur_x = sz.width  * fm->anchor_x;
    fm->cur_y = sz.height * fm->anchor_y;
    push_touch(fm, AMOTION_EVENT_ACTION_DOWN, fm->cur_x, fm->cur_y);
    fm->touch_down = true;
}

/* Recenter if the finger has drifted outside the circular camera zone */
static bool
needs_recenter(struct sc_fps_mapper *fm) {
    struct sc_size sz = fm->screen->frame_size;
    /* Radius in pixels; uses frame WIDTH so the zone is a true circle */
    float max_r = sz.width * fm->camera_radius;
    float ax = sz.width  * fm->anchor_x;
    float ay = sz.height * fm->anchor_y;
    float dx = fm->cur_x - ax;
    float dy = fm->cur_y - ay;
    return (dx * dx + dy * dy) > (max_r * max_r);
}

/* -----------------------------------------------------------------------
 * Enable / disable
 * --------------------------------------------------------------------- */

/*
 * State transition helpers
 *
 * fps_mapper_go_active:      INACTIVE or FREE_CURSOR → ACTIVE
 * fps_mapper_go_free_cursor: ACTIVE → FREE_CURSOR
 * fps_mapper_go_inactive:    any → INACTIVE (full shutdown)
 *
 * These are the ONLY places that change fm->state.
 */

static void
fps_mapper_go_active(struct sc_fps_mapper *fm) {
    if (fm->state == SC_FPS_STATE_ACTIVE) {
        return;
    }
    LOGI("[fps_mapper] → ACTIVE (mode: %s)",
         fm->active_mode == SC_MAPPING_MODE_FPS ? "FPS" : "DRIVE");

    /* Refresh window scale cache */
    {
        int ww = 0, wh = 0;
        SDL_GetWindowSize(fm->screen->window, &ww, &wh);
        if (ww > 0) fm->win_scale_x = (float)fm->screen->frame_size.width  / ww;
        if (wh > 0) fm->win_scale_y = (float)fm->screen->frame_size.height / wh;
    }

    fm->state       = SC_FPS_STATE_ACTIVE;
    fm->free_cursor = false;
    SDL_SetWindowRelativeMouseMode(fm->screen->window, true);
    start_touch_at_anchor(fm);
}

static void
fps_mapper_go_free_cursor(struct sc_fps_mapper *fm) {
    if (fm->state != SC_FPS_STATE_ACTIVE) {
        return;
    }
    LOGI("[fps_mapper] → FREE_CURSOR (active_mode preserved: %s)",
         fm->active_mode == SC_MAPPING_MODE_FPS ? "FPS" : "DRIVE");

    /* Release all sub-mapper touches */
    if (fm->touch_peer)     sc_touch_mapper_release_all(fm->touch_peer);
    if (fm->key_cycle_peer) sc_key_cycle_mapper_release_all(fm->key_cycle_peer);
    for (unsigned i = 0; i < fm->radial_peer_count; i++)
        sc_radial_menu_mapper_release(fm->radial_peers[i]);
    if (fm->on_disable) fm->on_disable(fm->on_disable_userdata);

    release_touch(fm);   /* lift camera finger */
    fm->state            = SC_FPS_STATE_FREE_CURSOR;
    fm->free_cursor      = true;
    fm->free_cursor_down = false;
    SDL_SetWindowRelativeMouseMode(fm->screen->window, false);
}

static void
fps_mapper_go_inactive(struct sc_fps_mapper *fm) {
    if (fm->state == SC_FPS_STATE_INACTIVE) {
        return;
    }
    LOGI("[fps_mapper] → INACTIVE");

    /* Release all KMT_TOUCH fingers first */
    if (fm->touch_peer) {
        sc_touch_mapper_release_all(fm->touch_peer);
    }
    if (fm->key_cycle_peer) {
        sc_key_cycle_mapper_release_all(fm->key_cycle_peer);
    }

    /* Release all radial menu touches (they hold radial_active) */
    for (unsigned i = 0; i < fm->radial_peer_count; i++) {
        sc_radial_menu_mapper_release(fm->radial_peers[i]);
    }

    /* Notify other dependents (e.g. movement_mapper) */
    if (fm->on_disable) {
        fm->on_disable(fm->on_disable_userdata);
    }

    release_touch(fm);
    fm->state            = SC_FPS_STATE_INACTIVE;
    fm->free_cursor      = false;
    fm->free_cursor_down = false;

    SDL_SetWindowRelativeMouseMode(fm->screen->window, false);
}

void
sc_fps_mapper_set_movement_peer(struct sc_fps_mapper      *fm,
                                struct sc_movement_mapper *peer) {
    fm->movement_peer = peer;
}

void
sc_fps_mapper_set_touch_peer(struct sc_fps_mapper   *fm,
                             struct sc_touch_mapper *peer) {
    fm->touch_peer = peer;
}

void
sc_fps_mapper_add_radial_peer(struct sc_fps_mapper         *fm,
                              struct sc_radial_menu_mapper *peer) {
    if (fm->radial_peer_count >= SC_FPS_MAPPER_MAX_RADIAL_MENUS) {
        LOGW("[fps_mapper] radial peer limit (%d) reached; ignoring extra",
             SC_FPS_MAPPER_MAX_RADIAL_MENUS);
        return;
    }
    fm->radial_peers[fm->radial_peer_count++] = peer;
}

void
sc_fps_mapper_set_key_cycle_peer(struct sc_fps_mapper       *fm,
                                 struct sc_key_cycle_mapper *peer) {
    fm->key_cycle_peer = peer;
}

void
sc_fps_mapper_set_disable_cb(struct sc_fps_mapper *fm,
                             void (*cb)(void *userdata),
                             void *userdata) {
    fm->on_disable          = cb;
    fm->on_disable_userdata = userdata;
}

/* -----------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

void
sc_fps_mapper_init(struct sc_fps_mapper      *fm,
                   struct sc_controller      *controller,
                   struct sc_screen          *screen,
                   const sc_global_settings  *settings,
                   const sc_cfg_mode_toggle  *toggle,
                   bool                       allowed) {
    assert(controller && screen);
    fm->controller  = controller;
    fm->screen      = screen;
    fm->allowed     = allowed;
    fm->state       = SC_FPS_STATE_INACTIVE;
    fm->active_mode = SC_MAPPING_MODE_FPS;
    if (!allowed) {
        LOGW("[fps_mapper] FPS mapping mode is DISABLED "
             "(config file was specified but could not be loaded). "
             "Press F8 will have no effect.");
    }
    fm->state       = SC_FPS_STATE_INACTIVE;
    fm->touch_down  = false;
    fm->cur_x       = 0.0f;
    fm->cur_y       = 0.0f;

    /* Camera settings: use parsed values or fall back to compiled defaults */
    if (settings) {
        fm->anchor_x      = settings->camera_anchor.x;
        fm->anchor_y      = settings->camera_anchor.y;
        fm->camera_radius = settings->camera_radius;
        fm->sensitivity   = settings->camera_sensitivity;
        LOGI("[fps_mapper] camera sensitivity=%.3f radius=%.3f anchor=(%.3f,%.3f)",
             (double)fm->sensitivity, (double)fm->camera_radius,
             (double)fm->anchor_x, (double)fm->anchor_y);
    } else {
        fm->anchor_x      = SC_FPS_MAPPER_ANCHOR_X;
        fm->anchor_y      = SC_FPS_MAPPER_ANCHOR_Y;
        fm->camera_radius = SC_FPS_MAPPER_CAMERA_RADIUS;
        fm->sensitivity   = 1.0f;
        LOGI("[fps_mapper] camera: using compiled-in defaults");
    }

    /* Toggle key: use parsed value or fall back to F8 with no modifiers */
    if (toggle) {
        fm->toggle_key           = toggle->key.keycode;
        fm->toggle_required_mods = toggle->key.required_mods;
        LOGI("[fps_mapper] mode toggle key loaded from config: keycode 0x%x",
             (unsigned) fm->toggle_key);
    } else {
        fm->toggle_key           = SDLK_F8;
        LOGI("[fps_mapper] mode toggle key: using default F8 (0x%x)",
             (unsigned) SDLK_F8);
        fm->toggle_required_mods = 0;
    }

    /* Drive toggle key: from settings or default F2 */
    if (settings && settings->drive_toggle_key_set &&
            settings->drive_toggle_key.type == SC_INPUT_TYPE_KEY) {
        fm->drive_toggle_key           = settings->drive_toggle_key.keycode;
        fm->drive_toggle_required_mods = settings->drive_toggle_key.required_mods;
        LOGI("[fps_mapper] drive toggle key from config: keycode 0x%x",
             (unsigned) fm->drive_toggle_key);
    } else {
        fm->drive_toggle_key           = SDLK_F2;
        fm->drive_toggle_required_mods = 0;
        LOGI("[fps_mapper] drive toggle key: using default F2");
    }

    fm->movement_peer       = NULL;
    fm->radial_peer_count   = 0;
    fm->radial_active       = false;
    fm->free_cursor              = false;
    fm->free_cursor_down         = false;
    fm->suppress_next_text_input = false;
    fm->free_cursor_x       = 0.0f;
    fm->free_cursor_y       = 0.0f;
    fm->win_scale_x         = 1.0f;
    fm->win_scale_y         = 1.0f;
    for (unsigned i = 0; i < SC_FPS_MAPPER_MAX_RADIAL_MENUS; i++) {
        fm->radial_peers[i] = NULL;
    }
    fm->touch_peer          = NULL;
    fm->key_cycle_peer      = NULL;
    fm->on_disable          = NULL;
    fm->on_disable_userdata = NULL;
}

void
sc_fps_mapper_enter_free_cursor(struct sc_fps_mapper *fm,
                                int win_x, int win_y) {
    if (fm->state != SC_FPS_STATE_ACTIVE) {
        return;
    }
    fm->free_cursor = true;
    SDL_SetWindowRelativeMouseMode(fm->screen->window, false);
    SDL_WarpMouseInWindow(fm->screen->window, (float) win_x, (float) win_y);
    LOGI("[fps_mapper] free-cursor ON");
}

void
sc_fps_mapper_exit_free_cursor(struct sc_fps_mapper *fm) {
    if (fm->state != SC_FPS_STATE_FREE_CURSOR) {
        return;
    }
    if (fm->free_cursor_down) {
        struct sc_control_msg lm;
        lm.type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT;
        lm.inject_touch_event.action               = AMOTION_EVENT_ACTION_UP;
        lm.inject_touch_event.pointer_id           = SC_POINTER_ID_FREE_CURSOR_FINGER;
        lm.inject_touch_event.position.screen_size = fm->screen->frame_size;
        lm.inject_touch_event.position.point.x     = (int32_t)fm->free_cursor_x;
        lm.inject_touch_event.position.point.y     = (int32_t)fm->free_cursor_y;
        lm.inject_touch_event.pressure             = 0.0f;
        lm.inject_touch_event.action_button        = 0;
        lm.inject_touch_event.buttons              = 0;
        sc_controller_push_msg(fm->controller, &lm);
        fm->free_cursor_down = false;
    }
    fm->state       = SC_FPS_STATE_ACTIVE;
    fm->free_cursor = false;
    SDL_SetWindowRelativeMouseMode(fm->screen->window, true);
    LOGI("[fps_mapper] free-cursor OFF — camera resumed");
}

bool
sc_fps_mapper_handle_event(struct sc_fps_mapper *fm, const SDL_Event *event) {
    /*
     * If FPS mode is not allowed (config file was given but failed to load)
     * pass all events through untouched so scrcpy behaves normally.
     */
    if (!fm->allowed) {
        return false;
    }

    switch (event->type) {

        /* ----------------------------------------------------------------
         * Bail out immediately if FPS mode was disabled because the config
         * file failed to load.  This check is fast and branch-predicted
         * away at runtime — no overhead during normal gameplay.
         * -------------------------------------------------------------- */

        /* ----------------------------------------------------------------
         * Toggle key: F8, no modifiers
         * -------------------------------------------------------------- */
        case SDL_EVENT_KEY_DOWN: {
            /* Mask out lock-key bits (Num Lock, Caps Lock, Scroll Lock) before
             * checking for modifiers.  On Windows Num Lock is almost always on,
             * so a raw !event->key.mod check would never fire. */
            uint16_t mod_no_locks = event->key.mod
                & ~(SDL_KMOD_NUM | SDL_KMOD_CAPS | SDL_KMOD_SCROLL);
            bool is_toggle = (event->key.key == fm->toggle_key)
                && !event->key.repeat
                && (mod_no_locks & fm->toggle_required_mods) == fm->toggle_required_mods
                && (mod_no_locks & ~fm->toggle_required_mods) == 0;
            if (is_toggle) {
                switch (fm->state) {
                    case SC_FPS_STATE_INACTIVE:
                        fps_mapper_go_active(fm);
                        break;
                    case SC_FPS_STATE_ACTIVE:
                        fps_mapper_go_free_cursor(fm);
                        break;
                    case SC_FPS_STATE_FREE_CURSOR:
                        fps_mapper_go_active(fm);
                        break;
                }
                /*
                 * The toggle key (e.g. ` ) is printable — SDL will
                 * fire a TEXT_INPUT event right after this KEY_DOWN.
                 * Flag it for suppression so the character never
                 * reaches Android and triggers the on-screen keyboard.
                 */
                fm->suppress_next_text_input = true;
                return true; /* consumed */
            }

            /* --------------------------------------------------------
             * Drive toggle key: switches active_mode FPS<->DRIVE.
             * Only fires when mappings_enabled and FPS mode is active.
             * -------------------------------------------------------- */
            if (fm->state == SC_FPS_STATE_ACTIVE
                    && !event->key.repeat
                    && event->key.key == fm->drive_toggle_key
                    && (mod_no_locks & fm->drive_toggle_required_mods)
                           == fm->drive_toggle_required_mods
                    && (mod_no_locks & ~fm->drive_toggle_required_mods) == 0) {
                if (fm->active_mode == SC_MAPPING_MODE_FPS) {
                    fm->active_mode = SC_MAPPING_MODE_DRIVE;
                    LOGI("[fps_mapper] mode → DRIVE");
                } else {
                    fm->active_mode = SC_MAPPING_MODE_FPS;
                    LOGI("[fps_mapper] mode → FPS");
                }
                return true; /* consumed */
            }

            /*
             * While FPS mode is active, give the movement peer first crack at
             * key events, then swallow whatever is left so scrcpy doesn't
             * forward raw keys to the device.
             */
            /* FPS_MODE_OK: mapping fires only when mode matches and mappings enabled */
#define FPS_MODE_OK(m) (fm->state == SC_FPS_STATE_ACTIVE && (m) == fm->active_mode)
            if (fm->state == SC_FPS_STATE_ACTIVE && fm->movement_peer &&
                    FPS_MODE_OK(fm->movement_peer->mode)) {
                sc_movement_mapper_handle_event(fm->movement_peer, event);
            }
            if (fm->state == SC_FPS_STATE_ACTIVE) {
                for (unsigned i = 0; i < fm->radial_peer_count; i++) {
                    if (FPS_MODE_OK(fm->radial_peers[i]->mode))
                        sc_radial_menu_mapper_handle_event(fm->radial_peers[i], event);
                }
            }
            if (fm->state == SC_FPS_STATE_ACTIVE && fm->touch_peer) {
                /* touch_mapper filters per-slot by mode internally */
                sc_touch_mapper_handle_event(fm->touch_peer, event);
            }
            if (fm->state == SC_FPS_STATE_ACTIVE && fm->key_cycle_peer) {
                sc_key_cycle_mapper_handle_event(fm->key_cycle_peer, event);
            }
#undef FPS_MODE_OK
            return (fm->state != SC_FPS_STATE_INACTIVE);
        }

        case SDL_EVENT_KEY_UP:
#define FPS_MODE_OK(m) (fm->state == SC_FPS_STATE_ACTIVE && (m) == fm->active_mode)
            if (fm->state == SC_FPS_STATE_ACTIVE && fm->movement_peer &&
                    FPS_MODE_OK(fm->movement_peer->mode)) {
                sc_movement_mapper_handle_event(fm->movement_peer, event);
            }
            if (fm->state == SC_FPS_STATE_ACTIVE) {
                for (unsigned i = 0; i < fm->radial_peer_count; i++) {
                    if (FPS_MODE_OK(fm->radial_peers[i]->mode))
                        sc_radial_menu_mapper_handle_event(fm->radial_peers[i], event);
                }
            }
            if (fm->state == SC_FPS_STATE_ACTIVE && fm->touch_peer) {
                sc_touch_mapper_handle_event(fm->touch_peer, event);
            }
#undef FPS_MODE_OK
            return (fm->state != SC_FPS_STATE_INACTIVE);

        /* ----------------------------------------------------------------
         * Mouse motion: translate delta → touch MOVE
         * -------------------------------------------------------------- */
        case SDL_EVENT_MOUSE_MOTION: {
            if (fm->state == SC_FPS_STATE_INACTIVE) {
                return false;
            }

            /*
             * When a radial menu is active it owns the mouse — forward the
             * motion to it and skip camera movement entirely.  The radial
             * mapper also consumes the event (returns true), but we check
             * radial_active here as an explicit guard so the camera touch
             * never accidentally moves while a menu is open.
             */
            /* Free-cursor: camera suspended; drag if finger is down */
            if (fm->state == SC_FPS_STATE_FREE_CURSOR) {
                if (fm->free_cursor_down) {
                    /* Convert via the canonical window->frame mapping so
                     * letterboxing/pillarboxing and orientation are
                     * accounted for (matches normal click handling). */
                    struct sc_point p = sc_screen_convert_window_to_frame_coords(
                        fm->screen, (int32_t) event->motion.x,
                        (int32_t) event->motion.y);
                    fm->free_cursor_x = (float) p.x;
                    fm->free_cursor_y = (float) p.y;
                    struct sc_control_msg mm;
                    mm.type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT;
                    mm.inject_touch_event.action               = AMOTION_EVENT_ACTION_MOVE;
                    mm.inject_touch_event.pointer_id           = SC_POINTER_ID_FREE_CURSOR_FINGER;
                    mm.inject_touch_event.position.screen_size = fm->screen->frame_size;
                    mm.inject_touch_event.position.point.x     = (int32_t)fm->free_cursor_x;
                    mm.inject_touch_event.position.point.y     = (int32_t)fm->free_cursor_y;
                    mm.inject_touch_event.pressure             = 1.0f;
                    mm.inject_touch_event.action_button        = 0;
                    mm.inject_touch_event.buttons              = 0;
                    sc_controller_push_msg(fm->controller, &mm);
                }
                return false;
            }

            if (fm->radial_active) {
                for (unsigned i = 0; i < fm->radial_peer_count; i++) {
                    if (sc_radial_menu_mapper_handle_event(fm->radial_peers[i], event))
                        return true;
                }
            }

            /*
             * In SDL relative mode event->motion.xrel / yrel are the pixel
             * deltas since the last event.  We apply sensitivity and
             * accumulate into our current position.
             *
             * Coalesce any further MOUSE_MOTION events already sitting in
             * the SDL event queue behind this one before turning them into
             * control messages. A high-polling-rate mouse (or a burst that
             * built up during a rendering hitch) can otherwise generate many
             * motion events per processed frame; forwarding each one as its
             * own touch MOVE floods the bounded controller queue with
             * stale positions, which then have to be drained in order
             * before the camera reflects the real, current mouse position
             * (perceived as a growing input delay). Collapsing a burst into
             * a single accumulated delta keeps at most one MOVE message per
             * batch of queued motion.
             */
            Sint32 total_xrel = event->motion.xrel;
            Sint32 total_yrel = event->motion.yrel;
            Uint32 motion_window_id = event->motion.windowID;

            SDL_Event pending[16];
            int n;
            while ((n = SDL_PeepEvents(pending, 16, SDL_GETEVENT,
                                       SDL_EVENT_MOUSE_MOTION,
                                       SDL_EVENT_MOUSE_MOTION)) > 0) {
                for (int i = 0; i < n; i++) {
                    if (pending[i].motion.windowID == motion_window_id) {
                        total_xrel += pending[i].motion.xrel;
                        total_yrel += pending[i].motion.yrel;
                    } else {
                        // Different window: not ours to coalesce, put back
                        SDL_PushEvent(&pending[i]);
                    }
                }
                if (n < 16) {
                    break;
                }
            }

            float dx = (float) total_xrel * fm->sensitivity;
            float dy = (float) total_yrel * fm->sensitivity;

            if (!fm->touch_down) {
                /*
                 * This shouldn't happen in normal operation (we plant the
                 * finger in fps_mapper_enable), but guard against edge cases
                 * such as the first event arriving before frame_size is set.
                 */
                if (fm->screen->frame_size.width == 0 ||
                    fm->screen->frame_size.height == 0) {
                    return true;
                }
                start_touch_at_anchor(fm);
            }

            fm->cur_x += dx;
            fm->cur_y += dy;

            /* Clamp to actual screen bounds (safety net) */
            struct sc_size sz = fm->screen->frame_size;
            if (fm->cur_x < 0)              fm->cur_x = 0;
            if (fm->cur_y < 0)              fm->cur_y = 0;
            if (fm->cur_x >= sz.width)      fm->cur_x = (float)(sz.width  - 1);
            if (fm->cur_y >= sz.height)     fm->cur_y = (float)(sz.height - 1);

            /*
             * If the controller is already backed up (e.g. its socket send
             * is stalled), avoid piling on more messages: keep accumulating
             * fm->cur_x/cur_y locally (already done above) but skip emitting
             * this particular MOVE. The next motion event will coalesce
             * (Fix 1) and carry the up-to-date position once the backlog
             * clears, instead of adding another stale entry that would only
             * lengthen the drain.
             */
            if (sc_controller_get_queue_size(fm->controller) >=
                    SC_FPS_MAPPER_BACKLOG_SKIP_THRESHOLD) {
                return true;
            }

            if (needs_recenter(fm)) {
                /*
                 * Seamless recentering:
                 *  1. Lift the finger at its current position.
                 *  2. Put it back at the center.
                 *  3. The next MOVE will continue from there.
                 *
                 * The game sees a tiny pause at worst; in practice at 60+ fps
                 * it's imperceptible.
                 */
                release_touch(fm);
                start_touch_at_anchor(fm);
            } else {
                push_touch(fm, AMOTION_EVENT_ACTION_MOVE, fm->cur_x, fm->cur_y);
            }

            return true; /* consumed */
        }

        /* ----------------------------------------------------------------
         * Mouse buttons
         *
         * Two modes depending on free_cursor state:
         *
         * A) Normal FPS mode (free_cursor == false):
         *      Forward to touch_mapper so CZN_TOUCH button mappings fire
         *      at their configured fixed positions.
         *
         * B) Free-cursor mode (free_cursor == true):
         *      The cursor is visible and positioned by the user.
         *      Clicks should land exactly where the cursor is — NOT at a
         *      hardcoded position.  We inject a direct touch at the cursor
         *      coordinates scaled from window pixels to frame pixels,
         *      bypassing touch_mapper entirely.
         *      The one exception: a CZN_TOUCH mapping with freeCursor=exit
         *      may still be bound to a button — those must still fire so
         *      the user can close the free-cursor UI.  touch_mapper is
         *      called first; if it consumed the event we skip the cursor
         *      tap.
         * -------------------------------------------------------------- */
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (fm->state == SC_FPS_STATE_INACTIVE) {
                return false;
            }

            if (fm->state == SC_FPS_STATE_FREE_CURSOR) {
                /*
                 * In free-cursor mode, mouse buttons with no free_cursor
                 * role (e.g. left-click → shoot position) must NOT fire
                 * their fixed positions — the user is clicking freely.
                 * Only EXIT-role button mappings are allowed through so a
                 * dedicated "close menu" button can still work.
                 * All other clicks land at the cursor position below.
                 */
                bool consumed = false;
                if (fm->touch_peer) {
                    consumed = sc_touch_mapper_handle_event_exit_only(
                                   fm->touch_peer, event);
                }

                if (!consumed) {
                    struct sc_point p = sc_screen_convert_window_to_frame_coords(
                        fm->screen, (int32_t) event->button.x,
                        (int32_t) event->button.y);
                    float fx = (float) p.x;
                    float fy = (float) p.y;
                    bool is_down = (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN);

                    if (is_down && !fm->free_cursor_down) {
                        fm->free_cursor_down = true;
                        fm->free_cursor_x    = fx;
                        fm->free_cursor_y    = fy;
                        struct sc_control_msg dm;
                        dm.type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT;
                        dm.inject_touch_event.action               = AMOTION_EVENT_ACTION_DOWN;
                        dm.inject_touch_event.pointer_id           = SC_POINTER_ID_FREE_CURSOR_FINGER;
                        dm.inject_touch_event.position.screen_size = fm->screen->frame_size;
                        dm.inject_touch_event.position.point.x     = (int32_t)fx;
                        dm.inject_touch_event.position.point.y     = (int32_t)fy;
                        dm.inject_touch_event.pressure             = 1.0f;
                        dm.inject_touch_event.action_button        = 0;
                        dm.inject_touch_event.buttons              = 0;
                        sc_controller_push_msg(fm->controller, &dm);
                    } else if (!is_down && fm->free_cursor_down) {
                        fm->free_cursor_down = false;
                        struct sc_control_msg um;
                        um.type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT;
                        um.inject_touch_event.action               = AMOTION_EVENT_ACTION_UP;
                        um.inject_touch_event.pointer_id           = SC_POINTER_ID_FREE_CURSOR_FINGER;
                        um.inject_touch_event.position.screen_size = fm->screen->frame_size;
                        um.inject_touch_event.position.point.x     = (int32_t)fm->free_cursor_x;
                        um.inject_touch_event.position.point.y     = (int32_t)fm->free_cursor_y;
                        um.inject_touch_event.pressure             = 0.0f;
                        um.inject_touch_event.action_button        = 0;
                        um.inject_touch_event.buttons              = 0;
                        sc_controller_push_msg(fm->controller, &um);
                    }
                }
                return true; /* always swallow in free-cursor mode */
            }

            /* Normal FPS mode: forward to touch_mapper.
             * touch_mapper filters per-slot by mode internally. */
            if (fm->touch_peer && fm->state == SC_FPS_STATE_ACTIVE) {
                sc_touch_mapper_handle_event(fm->touch_peer, event);
            }
            return true;
        }

        case SDL_EVENT_MOUSE_WHEEL: {
            bool wheel_consumed = false;
            /* WheelUp/WheelDown CZN_TOUCH mappings take precedence */
            if (fm->state == SC_FPS_STATE_ACTIVE && fm->touch_peer) {
                wheel_consumed =
                    sc_touch_mapper_handle_event(fm->touch_peer, event);
            }
            if (!wheel_consumed && fm->state == SC_FPS_STATE_ACTIVE
                    && fm->key_cycle_peer) {
                sc_key_cycle_mapper_handle_event(fm->key_cycle_peer, event);
            }
            return (fm->state != SC_FPS_STATE_INACTIVE);
        }

        /* ----------------------------------------------------------------
         * Text input: swallow in two situations:
         *
         *  a) FPS mode is active — all text is suppressed so no key
         *     accidentally types into Android.
         *
         *  b) The toggle key was just pressed (suppress_next_text_input).
         *     The toggle key itself (e.g. ` ) may be printable, so SDL
         *     fires TEXT_INPUT even before FPS mode is enabled.  Without
         *     this guard, the ` character reaches Android and opens the
         *     on-screen keyboard on the very first F8/Grave press.
         * -------------------------------------------------------------- */
        case SDL_EVENT_TEXT_INPUT: {
            if (fm->suppress_next_text_input) {
                fm->suppress_next_text_input = false;
                return true; /* consume this one event unconditionally */
            }
            return (fm->state != SC_FPS_STATE_INACTIVE);
        }

        /* ----------------------------------------------------------------
         * Window resized: refresh cached window-to-frame scale.
         * -------------------------------------------------------------- */
        case SDL_EVENT_WINDOW_RESIZED: {
            int ww = 0, wh = 0;
            SDL_GetWindowSize(fm->screen->window, &ww, &wh);
            if (ww > 0) fm->win_scale_x = (float)fm->screen->frame_size.width  / ww;
            if (wh > 0) fm->win_scale_y = (float)fm->screen->frame_size.height / wh;
            return false;
        }

        /* ----------------------------------------------------------------
         * Focus loss: disable FPS mode so cursor isn't permanently trapped
         * -------------------------------------------------------------- */
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            if (fm->state != SC_FPS_STATE_INACTIVE) {
                fps_mapper_go_inactive(fm);
            }
            return false; /* don't consume; let scrcpy handle it too */

        default:
            return false;
    }
}