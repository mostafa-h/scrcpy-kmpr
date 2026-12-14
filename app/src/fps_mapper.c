#include "fps_mapper.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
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
 * Centralised teardown of all input state owned by the mapping layer.
 *
 * This is the ONE place that knows how to bring every mapper back to
 * "nothing pressed".  It is used by every transition that stops a set of
 * mappings from receiving events: layer switch, free-cursor entry, full
 * deactivation and profile reload.  Each mapper owns its own cleanup
 * (the peers below) and each cleanup is idempotent: a touch-up is emitted
 * only for a finger the mapper itself has put down, so calling this when
 * nothing is pressed sends nothing, and no touch is ever released twice.
 *
 *   touch_mapper     every pressed key / mouse-button slot -> UP
 *   key_cycle_mapper the held selection finger             -> UP
 *   radial menus     open menu: finger UP, state + offsets cleared
 *   movement_mapper  joystick finger UP, held-key bitmask cleared
 *   on_disable cb    any other dependent registered by the owner
 *
 * Deliberately NOT touched: the camera finger (it belongs to the session,
 * not to a layer -- entering Free Mouse lifts it separately) and wheel taps
 * already in flight (their own timer lifts them; releasing here would
 * double the UP).
 */
static void
fps_mapper_release_layer_inputs(struct sc_fps_mapper *fm) {
    if (fm->touch_peer) {
        sc_touch_mapper_release_all(fm->touch_peer);
    }
    if (fm->key_cycle_peer) {
        sc_key_cycle_mapper_release_all(fm->key_cycle_peer);
    }
    for (unsigned i = 0; i < fm->radial_peer_count; i++) {
        sc_radial_menu_mapper_release(fm->radial_peers[i]);
    }
    if (fm->movement_peer) {
        sc_movement_mapper_reset(fm->movement_peer);
    }
    if (fm->on_disable) {
        fm->on_disable(fm->on_disable_userdata);
    }
    /* Mouse ownership goes back to the camera */
    fm->radial_active = false;
}

void
sc_fps_mapper_release_all_inputs(struct sc_fps_mapper *fm) {
    fps_mapper_release_layer_inputs(fm);
}

static const char *
layer_name(const struct sc_fps_mapper *fm, sc_mapping_layer layer) {
    if (layer == SC_MAPPING_LAYER_NONE) {
        return "FREE MOUSE";            /* not a layer: the absence of one */
    }
    return layer < fm->layer_count ? fm->layers[layer].name : "?";
}

/*
 * Layer activation keys
 * ---------------------
 * A layer key fires on the KEY_DOWN of its final key, provided exactly the
 * required modifiers are held at that moment (sc_keymod_chord_match): the
 * modifiers must already be down when the key goes down, so Alt+1 means
 * "hold Alt, press 1", not "press 1, then Alt".  Auto-repeat never
 * re-fires, and the matching KEY_UP is always swallowed.
 */

/** Index of the layer whose key chord matches this KEY_DOWN, or -1. */
static int
fps_mapper_find_layer_for_key(const struct sc_fps_mapper *fm,
                              SDL_Keycode key, SDL_Keymod mods) {
    for (unsigned i = 0; i < fm->layer_count; i++) {
        if (fm->layers[i].key_set
                && sc_input_chord_match(&fm->layers[i].key, key, mods)) {
            return (int) i;
        }
    }
    return -1;
}

/** Is any layer key currently held (DOWN seen, UP not yet)? */
static bool
fps_mapper_any_layer_key_held(const struct sc_fps_mapper *fm) {
    for (unsigned i = 0; i < fm->layer_count; i++) {
        if (fm->layers[i].key_held) {
            return true;
        }
    }
    return false;
}

/** Forget that any layer key is held (the window lost focus). */
static void
fps_mapper_clear_held_layer_keys(struct sc_fps_mapper *fm) {
    for (unsigned i = 0; i < fm->layer_count; i++) {
        fm->layers[i].key_held = false;
    }
}

/**
 * Handle a KEY_DOWN that might be a layer key.  Returns true if the event
 * belongs to the layer-key system and must be swallowed.
 */
static bool
fps_mapper_handle_layer_key_down(struct sc_fps_mapper *fm,
                                 const SDL_KeyboardEvent *ev) {
    /* A key we already acted on is still down: this is auto-repeat. */
    for (unsigned i = 0; i < fm->layer_count; i++) {
        if (fm->layers[i].key_held && fm->layers[i].key.keycode == ev->key) {
            return true;
        }
    }
    if (ev->repeat) {
        return false;   /* repeat of a key that is not a layer key */
    }

    int hit = fps_mapper_find_layer_for_key(fm, ev->key, ev->mod);
    if (hit < 0) {
        return false;
    }

    fm->layers[hit].key_held = true;

    /* Toggle: the active layer's key leaves it (-> Free Mouse); any other
     * layer's key switches straight to that layer. */
    sc_fps_mapper_toggle_layer(fm, (sc_mapping_layer) hit);

    /* A printable layer key would otherwise leak through as text */
    fm->suppress_next_text_input = true;
    return true;
}

/**
 * Handle a KEY_UP that might release a held layer key.  Matches on the
 * keycode alone: the modifiers may have been released first.
 */
static bool
fps_mapper_handle_layer_key_up(struct sc_fps_mapper *fm, SDL_Keycode key) {
    bool was_held = false;
    for (unsigned i = 0; i < fm->layer_count; i++) {
        if (fm->layers[i].key_held && fm->layers[i].key.keycode == key) {
            fm->layers[i].key_held = false;
            was_held = true;
        }
    }
    return was_held;
}

/*
 * Point the single movement mapper at the active layer's movement mapping
 * (or make it inert if the layer has none).  Called after the previous
 * layer's inputs were released, so the mapper starts from a clean state.
 */
static void
fps_mapper_apply_layer_movement(struct sc_fps_mapper *fm) {
    if (!fm->movement_peer) {
        return;
    }
    sc_mapping_layer m = fm->active_layer;
    if (m >= fm->layer_count || !fm->layers[m].movement.present) {
        /* Free Mouse (no layer), or a layer without a movement mapping */
        sc_movement_mapper_clear(fm->movement_peer);
    } else {
        sc_movement_mapper_configure(fm->movement_peer,
            fm->layers[m].movement.defaults ? NULL
                                            : &fm->layers[m].movement.cfg);
        /* gate in handle_event compares this with active_layer */
        fm->movement_peer->layer = fm->active_layer;
    }
}

void
sc_fps_mapper_set_layer_movement(struct sc_fps_mapper  *fm,
                                 sc_mapping_layer        layer,
                                 const sc_cfg_movement *cfg,
                                 bool                   defaults) {
    if (layer >= fm->layer_count) {
        LOGW("[fps_mapper] movement for unknown layer %u ignored", layer);
        return;
    }
    fm->layers[layer].movement.present  = cfg != NULL || defaults;
    fm->layers[layer].movement.defaults = cfg == NULL && defaults;
    if (cfg) {
        fm->layers[layer].movement.cfg = *cfg;
    }
    if (layer == fm->active_layer) {
        fps_mapper_apply_layer_movement(fm);
    }
}

/*
 * State transitions
 *
 * Two kinds of state exist (see fps_mapper.h): FREE_MOUSE, and ACTIVE with
 * exactly one layer.  The three functions below are the ONLY places that
 * change fm->state or fm->active_layer, and every one of them runs the
 * complete cleanup (fps_mapper_release_layer_inputs) BEFORE it publishes the
 * new state:
 *
 *   sc_fps_mapper_activate_layer     any state -> ACTIVE(layer)
 *   sc_fps_mapper_enter_free_mouse   ACTIVE    -> FREE_MOUSE
 *   sc_fps_mapper_toggle_layer       the layer-key rule, built on both
 */

/* Does the active layer have its camera on?  False in Free Mouse. */
static bool
fps_mapper_layer_has_camera(const struct sc_fps_mapper *fm) {
    return fm->state == SC_FPS_STATE_ACTIVE
        && fm->active_layer < fm->layer_count
        && fm->layers[fm->active_layer].camera;
}

/*
 * Bring mouse capture and the camera finger in line with the ACTIVE layer's
 * "camera" setting.  Called after every change of layer:
 *
 *   camera on : mouse captured (relative mode) and the camera finger is put
 *               down at the anchor -- unless it already is (layer -> layer
 *               with the camera on keeps the camera exactly where it is).
 *   camera off: camera finger lifted and the mouse released, so the cursor is
 *               visible and moves normally.  Idempotent.
 */
static void
fps_mapper_apply_camera_mode(struct sc_fps_mapper *fm) {
    if (fps_mapper_layer_has_camera(fm)) {
        if (!fm->touch_down) {
            /* Refresh window scale cache */
            int ww = 0, wh = 0;
            SDL_GetWindowSize(fm->screen->window, &ww, &wh);
            if (ww > 0) fm->win_scale_x = (float)fm->screen->frame_size.width  / ww;
            if (wh > 0) fm->win_scale_y = (float)fm->screen->frame_size.height / wh;

            SDL_SetWindowRelativeMouseMode(fm->screen->window, true);
            start_touch_at_anchor(fm);
        }
    } else {
        release_touch(fm);                  /* no-op if no camera finger */
        SDL_SetWindowRelativeMouseMode(fm->screen->window, false);
    }
}

bool
sc_fps_mapper_activate_layer(struct sc_fps_mapper *fm,
                             sc_mapping_layer      layer) {
    if (!fm->allowed) {
        return false;
    }
    if (layer >= fm->layer_count) {
        LOGW("[fps_mapper] cannot activate unknown layer %u", layer);
        return false;
    }
    if (fm->state == SC_FPS_STATE_ACTIVE && fm->active_layer == layer) {
        return false;   /* already the active layer: nothing to do */
    }

    LOGI("[fps_mapper] %s -> layer \"%s\"",
         layer_name(fm, fm->active_layer), layer_name(fm, layer));

    /* 1. Release everything the previous layer had pressed, while the
     *    previous state is still the published one. */
    fps_mapper_release_layer_inputs(fm);

    /* 2. Publish the new layer and load its (single) movement mapping.
     *    Events are dispatched from one thread, under the profile mutex,
     *    so no event can observe a half-switched state. */
    fm->active_layer = layer;
    fps_mapper_apply_layer_movement(fm);

    /* 3. A layer is now active; capture the mouse (or free it) as this
     *    layer's "camera" setting says */
    fm->state = SC_FPS_STATE_ACTIVE;
    fps_mapper_apply_camera_mode(fm);
    return true;
}

void
sc_fps_mapper_enter_free_mouse(struct sc_fps_mapper *fm) {
    if (fm->state == SC_FPS_STATE_FREE_MOUSE) {
        return;
    }
    LOGI("[fps_mapper] layer \"%s\" -> FREE MOUSE",
         layer_name(fm, fm->active_layer));

    /* 1. All mapping-owned input state (touches, cycle, radial, joystick) */
    fps_mapper_release_layer_inputs(fm);
    release_touch(fm);   /* ... and the camera finger */

    /* 2. Publish: no layer is active any more */
    fm->state        = SC_FPS_STATE_FREE_MOUSE;
    fm->active_layer = SC_MAPPING_LAYER_NONE;
    fps_mapper_apply_layer_movement(fm);   /* no layer -> no movement mapping */

    /* 3. Give the mouse back */
    SDL_SetWindowRelativeMouseMode(fm->screen->window, false);
}

bool
sc_fps_mapper_toggle_layer(struct sc_fps_mapper *fm, sc_mapping_layer layer) {
    if (fm->state == SC_FPS_STATE_ACTIVE && fm->active_layer == layer) {
        sc_fps_mapper_enter_free_mouse(fm);      /* its own key: switch off */
        return true;
    }
    return sc_fps_mapper_activate_layer(fm, layer);  /* any other: switch to */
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
                   const sc_layer_list       *layers,
                   bool                       allowed) {
    assert(controller && screen);
    fm->controller  = controller;
    fm->screen      = screen;
    fm->allowed     = allowed;
    /* Start in Free Mouse mode: no layer active, mouse behaves normally */
    fm->state       = SC_FPS_STATE_FREE_MOUSE;
    fm->active_layer = SC_MAPPING_LAYER_NONE;
    if (!allowed) {
        LOGW("[fps_mapper] mapping layers are DISABLED "
             "(config file was specified but could not be loaded). "
             "Layer keys will have no effect.");
    }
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

    /*
     * Layers and their activation keys: from the config, or the built-in
     * defaults when none was given.  The defaults live in exactly one place
     * (sc_layer_list_init_defaults); nothing here hardcodes a layer key.
     */
    sc_layer_list default_layers;
    bool own_defaults = false;
    if (!layers) {
        own_defaults = sc_layer_list_init_defaults(&default_layers);
        layers = &default_layers;   /* empty (count 0) if allocation failed */
    }

    /* One table entry per configured layer -- sized to fit, no fixed max */
    fm->layers      = NULL;
    fm->layer_count = 0;
    if (layers->count > 0) {
        fm->layers = calloc(layers->count, sizeof *fm->layers);
        if (fm->layers) {
            fm->layer_count = layers->count;
        } else {
            LOGE("[fps_mapper] could not allocate the layer table; "
                 "layer switching is disabled");
        }
    }
    for (unsigned i = 0; i < fm->layer_count; i++) {
        memcpy(fm->layers[i].name, layers->items[i].name,
               sizeof fm->layers[i].name);
        fm->layers[i].name[SC_LAYER_NAME_MAX - 1] = '\0';
        fm->layers[i].key      = layers->items[i].key;
        fm->layers[i].key_set  = layers->items[i].key_set;
        fm->layers[i].key_held = false;
        fm->layers[i].camera   = layers->items[i].camera;
        if (fm->layers[i].key_set) {
            LOGI("[fps_mapper] layer %u \"%s\": key 0x%x, required mods 0x%x%s",
                 i, fm->layers[i].name,
                 (unsigned) fm->layers[i].key.keycode,
                 (unsigned) fm->layers[i].key.required_mods,
                 fm->layers[i].camera ? "" : ", camera OFF (free cursor)");
        } else {
            LOGI("[fps_mapper] layer %u \"%s\": no activation key%s",
                 i, fm->layers[i].name,
                 fm->layers[i].camera ? "" : ", camera OFF (free cursor)");
        }
    }

    if (own_defaults) {
        sc_layer_list_destroy(&default_layers);
    }

    fm->movement_peer       = NULL;
    fm->radial_peer_count   = 0;
    fm->radial_active       = false;
    fm->suppress_next_text_input = false;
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
sc_fps_mapper_destroy(struct sc_fps_mapper *fm) {
    free(fm->layers);
    fm->layers      = NULL;
    fm->layer_count = 0;
}

void
sc_fps_mapper_enter_free_cursor(struct sc_fps_mapper *fm,
                                int win_x, int win_y) {
    if (fm->state != SC_FPS_STATE_ACTIVE) {
        return;
    }
    sc_fps_mapper_enter_free_mouse(fm);
    SDL_WarpMouseInWindow(fm->screen->window, (float) win_x, (float) win_y);
}

void
sc_fps_mapper_exit_free_cursor(struct sc_fps_mapper *fm) {
    /* An "exit" mapping is only live while a layer is active, so the cursor
     * is already captured: there is nothing to exit. */
    (void) fm;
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
         * Keyboard.
         *
         * Layer activation keys are live in EVERY state, Free Mouse
         * included: they are how you get out of it.  (F8, the classic FPS
         * key, is simply the default key of the "fps" layer.)  Anything that
         * is not a layer key belongs to scrcpy while in Free Mouse mode and
         * to the active layer's mappings otherwise.
         * -------------------------------------------------------------- */
        case SDL_EVENT_KEY_DOWN: {
            if (fps_mapper_handle_layer_key_down(fm, &event->key)) {
                return true; /* consumed */
            }
            if (fm->state == SC_FPS_STATE_FREE_MOUSE) {
                return false; /* normal scrcpy keyboard handling */
            }

            /*
             * A layer is active: its mappings get first crack at the key,
             * then whatever is left is swallowed so scrcpy doesn't forward
             * raw keys to the device.  The decision to swallow is taken
             * HERE, before the mappers run: one of them (a touch mapping
             * with the "enter free cursor" role) may switch to Free Mouse
             * in the middle of this very event, and its key must still not
             * leak through.
             */
#define FPS_LAYER_OK(m) (fm->state == SC_FPS_STATE_ACTIVE && (m) == fm->active_layer)
            if (fm->movement_peer && FPS_LAYER_OK(fm->movement_peer->layer)) {
                sc_movement_mapper_handle_event(fm->movement_peer, event);
            }
            for (unsigned i = 0; i < fm->radial_peer_count; i++) {
                if (FPS_LAYER_OK(fm->radial_peers[i]->layer))
                    sc_radial_menu_mapper_handle_event(fm->radial_peers[i], event);
            }
            if (fm->state == SC_FPS_STATE_ACTIVE && fm->touch_peer) {
                /* touch_mapper filters per-slot by layer internally */
                sc_touch_mapper_handle_event(fm->touch_peer, event);
            }
            if (fm->state == SC_FPS_STATE_ACTIVE && fm->key_cycle_peer) {
                sc_key_cycle_mapper_handle_event(fm->key_cycle_peer, event);
            }
#undef FPS_LAYER_OK
            return true;
        }

        case SDL_EVENT_KEY_UP:
            /* Text for a key is generated with its KEY_DOWN, so by the time
             * any key is released a pending suppression is stale. */
            fm->suppress_next_text_input = false;

            /* Release of a layer key: swallow it (its DOWN was swallowed),
             * whatever the modifier state is by now. */
            if (fps_mapper_handle_layer_key_up(fm, event->key.key)) {
                return true;
            }
            if (fm->state == SC_FPS_STATE_FREE_MOUSE) {
                return false;
            }
#define FPS_LAYER_OK(m) (fm->state == SC_FPS_STATE_ACTIVE && (m) == fm->active_layer)
            if (fm->movement_peer && FPS_LAYER_OK(fm->movement_peer->layer)) {
                sc_movement_mapper_handle_event(fm->movement_peer, event);
            }
            for (unsigned i = 0; i < fm->radial_peer_count; i++) {
                if (FPS_LAYER_OK(fm->radial_peers[i]->layer))
                    sc_radial_menu_mapper_handle_event(fm->radial_peers[i], event);
            }
            if (fm->state == SC_FPS_STATE_ACTIVE && fm->touch_peer) {
                sc_touch_mapper_handle_event(fm->touch_peer, event);
            }
#undef FPS_LAYER_OK
            return true;

        /* ----------------------------------------------------------------
         * Mouse motion: translate delta → touch MOVE
         * -------------------------------------------------------------- */
        case SDL_EVENT_MOUSE_MOTION: {
            if (fm->state == SC_FPS_STATE_FREE_MOUSE) {
                return false;   /* normal mouse: scrcpy handles it */
            }

            /*
             * When a radial menu is active it owns the mouse — forward the
             * motion to it and skip camera movement entirely.  The radial
             * mapper also consumes the event (returns true), but we check
             * radial_active here as an explicit guard so the camera touch
             * never accidentally moves while a menu is open.
             */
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
            /* A layer with "camera": false has no camera: the cursor is free
             * and the motion belongs to scrcpy (hover, drag, ...) */
            if (!fps_mapper_layer_has_camera(fm)) {
                return false;
            }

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
         * Free Mouse: not ours, scrcpy handles the click normally.
         * A layer is active: forward to touch_mapper so CZN_TOUCH button
         * mappings of that layer fire at their configured fixed positions;
         * the click never reaches scrcpy.
         * -------------------------------------------------------------- */
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            if (fm->state == SC_FPS_STATE_FREE_MOUSE) {
                return false;
            }

            /* touch_mapper filters per-slot by layer internally. */
            /* Decide BEFORE dispatching: a mapping with the "enter free
             * cursor" role may switch to Free Mouse during this very event */
            bool captured = fps_mapper_layer_has_camera(fm);
            bool mapped = fm->touch_peer
                && sc_touch_mapper_handle_event(fm->touch_peer, event);
            /* Camera on: the mouse is captured, every click is ours.
             * Camera off: only clicks the layer maps are ours (and their
             * release); the rest are ordinary clicks for scrcpy. */
            return captured || mapped;
        }

        case SDL_EVENT_MOUSE_WHEEL: {
            if (fm->state == SC_FPS_STATE_FREE_MOUSE) {
                return false;   /* normal scrolling: scrcpy handles it */
            }
            bool captured = fps_mapper_layer_has_camera(fm);
            bool wheel_consumed = false;
            /* WheelUp/WheelDown CZN_TOUCH mappings take precedence */
            if (fm->state == SC_FPS_STATE_ACTIVE && fm->touch_peer) {
                wheel_consumed =
                    sc_touch_mapper_handle_event(fm->touch_peer, event);
            }
            if (!wheel_consumed && fm->state == SC_FPS_STATE_ACTIVE
                    && fm->key_cycle_peer) {
                wheel_consumed =
                    sc_key_cycle_mapper_handle_event(fm->key_cycle_peer, event);
            }
            /* Camera on: the wheel never reaches scrcpy.  Camera off: only
             * a wheel the layer maps is ours; otherwise it scrolls normally. */
            return captured || wheel_consumed;
        }

        /* ----------------------------------------------------------------
         * Text input: swallow in three situations:
         *
         *  a) A layer is active -- all text is suppressed so no key
         *     accidentally types into Android.
         *
         *  b) A layer key was just pressed (suppress_next_text_input).  The
         *     key itself (e.g. ` ) may be printable, so SDL fires TEXT_INPUT
         *     right after its KEY_DOWN, even in Free Mouse mode.  Without
         *     this guard the ` character would reach Android and open the
         *     on-screen keyboard.
         *
         *  c) A layer key is still held: auto-repeat of a printable key
         *     generates text for every repeat, not only for the first press.
         *
         * Otherwise (Free Mouse mode) text flows to scrcpy normally.
         * -------------------------------------------------------------- */
        case SDL_EVENT_TEXT_INPUT: {
            if (fm->suppress_next_text_input) {
                fm->suppress_next_text_input = false;
                return true; /* consume this one event unconditionally */
            }
            if (fps_mapper_any_layer_key_held(fm)) {
                return true;
            }
            return fm->state != SC_FPS_STATE_FREE_MOUSE;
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
         * Focus loss: go to Free Mouse so the cursor isn't permanently
         * trapped, and forget held layer keys -- their KEY_UP will go to
         * whichever window has focus now.
         * -------------------------------------------------------------- */
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            sc_fps_mapper_enter_free_mouse(fm);
            fps_mapper_clear_held_layer_keys(fm);
            fm->suppress_next_text_input = false;
            return false; /* don't consume; let scrcpy handle it too */

        default:
            return false;
    }
}