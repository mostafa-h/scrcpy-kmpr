#ifndef SC_FPS_MAPPER_H
#define SC_FPS_MAPPER_H

/**
 * FPS Mapping Mode – Phase 1 (camera-only prototype)
 *
 * Converts raw mouse-motion deltas into a persistent Android touch drag so
 * that FPS camera rotation feels continuous.  The module is entirely
 * self-contained: it only needs a pointer to the sc_controller (to push touch
 * messages) and to the sc_screen (to read frame_size and the SDL window
 * handle for relative-mouse toggling).
 *
 * Toggle:  F8  (hardcoded, no modifier required)
 *
 * Algorithm
 * ---------
 *  • One persistent virtual touch point lives at pointer-id
 *    SC_POINTER_ID_FPS_FINGER (= -4, one below the existing virtual ones).
 *  • On every SDL_EVENT_MOUSE_MOTION delta we move that touch via
 *    AMOTION_EVENT_ACTION_MOVE.
 *  • When the accumulated position would leave a configurable safe-zone
 *    (default: 15 % margin from each edge) we:
 *      1. Send ACTION_UP on the current finger.
 *      2. Send ACTION_DOWN at the screen centre.
 *      3. Continue MOVE from the centre.
 *    This recentering is invisible to the game and keeps rotation going
 *    indefinitely.
 *  • On mode disable we send ACTION_UP if a touch is active.
 */

#include "common.h"

#include <stdbool.h>
#include <SDL3/SDL_events.h>

#include "controller.h"
#include "mapping_config.h"

/*
 * Forward declaration only.  fps_mapper.h must NOT include screen.h here
 * because screen.h → input_manager.h → fps_mapper.h would form a cycle.
 * The full definition is only needed in fps_mapper.c, which includes
 * screen.h directly.
 */
struct sc_screen;

/*
 * Forward declaration of movement_mapper so fps_mapper can forward key events
 * to it before consuming them.  This avoids dispatch-order issues in
 * input_manager: fps_mapper owns the FPS mode and is the natural gatekeeper.
 */
struct sc_movement_mapper;

/*
 * Forward declaration of radial_menu_mapper.  fps_mapper forwards key and
 * mouse events to it (same pattern as movement_mapper) and checks
 * sc_fps_mapper.radial_active before moving the camera touch on
 * MOUSE_MOTION so the radial menu can steal mouse ownership temporarily.
 */
struct sc_radial_menu_mapper;

/*
 * Forward declaration of touch_mapper.  fps_mapper forwards both key and
 * mouse-button events to it (same peer pattern) so KMT_TOUCH mappings work
 * without interfering with camera movement.
 */
struct sc_touch_mapper;
struct sc_key_cycle_mapper;

/* Dedicated pointer ID – must not collide with the three existing ones */
#define SC_POINTER_ID_FPS_FINGER UINT64_C(-4)

/*
 * Default camera radius: the virtual finger recentres when it drifts farther
 * than this from the anchor.  Fraction of frame WIDTH so the zone is a true
 * circle on portrait devices.
 */
#define SC_FPS_MAPPER_CAMERA_RADIUS 0.30f

/*
 * Anchor point for the camera touch zone, as fractions of the frame size.
 * This is where the virtual finger is placed on DOWN and after every recenter.
 */
#define SC_FPS_MAPPER_ANCHOR_X 0.75f
#define SC_FPS_MAPPER_ANCHOR_Y 0.50f

/*
 * Dedicated pointer ID for direct cursor taps in free-cursor mode.
 * Must not collide with existing IDs:
 *   -4  camera, -5 movement, -6 radial, -7..-70 touch_mapper slots
 * Using -71 gives plenty of room.
 */
#define SC_POINTER_ID_FREE_CURSOR_FINGER UINT64_C(-71)

#define SC_FPS_MAPPER_MAX_RADIAL_MENUS 8

/*
 * Three-state execution model
 *
 *   INACTIVE     — FPS system off; all events pass to scrcpy normally.
 *   ACTIVE       — Mouse captured, camera live, mappings run.
 *   FREE_CURSOR  — Mouse released and visible, camera and mappings
 *                  suspended, active_mode preserved for resume.
 *
 * Toggle key transitions:
 *   INACTIVE    → ACTIVE       (active_mode unchanged)
 *   ACTIVE      → FREE_CURSOR
 *   FREE_CURSOR → ACTIVE       (active_mode unchanged, resume same mode)
 */
typedef enum {
    SC_FPS_STATE_INACTIVE    = 0,
    SC_FPS_STATE_ACTIVE      = 1,
    SC_FPS_STATE_FREE_CURSOR = 2,
} sc_fps_state;

struct sc_fps_mapper {
    struct sc_controller *controller;
    struct sc_screen     *screen;

    /*
     * Set to false when a config file was specified but failed to load.
     * In this state F8 does nothing and the mapper is permanently inert.
     * Allows scrcpy to keep running normally without FPS mode.
     */
    bool allowed;

    sc_fps_state    state;           /* current three-state value       */

    /*
     * active_mode: which sc_mapping_mode is live when state == ACTIVE.
     * Preserved across FREE_CURSOR so toggling back returns to same mode.
     */
    sc_mapping_mode active_mode;

    /* Drive toggle key — switches FPS<->DRIVE while mappings_enabled */
    SDL_Keycode drive_toggle_key;
    SDL_Keymod  drive_toggle_required_mods;
    bool touch_down;     /* is a virtual finger currently pressed?  */

    /* Current virtual-finger position in frame coordinates */
    float cur_x;
    float cur_y;

    /* Camera settings — loaded from config or set to compiled defaults */
    float anchor_x;       /* camera touch anchor, fraction of frame width  */
    float anchor_y;       /* camera touch anchor, fraction of frame height */
    float camera_radius;  /* recentre circle radius, fraction of frame WIDTH */
    float sensitivity;    /* mouse delta multiplier                        */

    /* Toggle key — defaults to SDLK_F8 when no config is loaded */
    SDL_Keycode toggle_key;
    SDL_Keymod  toggle_required_mods;

    /*
     * Peer pointer to the movement_mapper.  When set, fps_mapper forwards
     * key events to it before consuming them, so WASD is processed even
     * though fps_mapper swallows all keys while active.
     * Set via sc_fps_mapper_set_movement_peer() after both are initialised.
     */
    struct sc_movement_mapper *movement_peer;

    /*
     * Array of radial_menu_mapper peers — one per configured radial menu.
     * Populated via sc_fps_mapper_add_radial_peer().
     */
    struct sc_radial_menu_mapper *radial_peers[SC_FPS_MAPPER_MAX_RADIAL_MENUS];
    unsigned                      radial_peer_count;

    /*
     * Peer pointer to the touch_mapper.  Receives both key and mouse-button
     * events before fps_mapper swallows them.
     */
    struct sc_touch_mapper     *touch_peer;
    struct sc_key_cycle_mapper *key_cycle_peer;

    /*
     * Set to true by radial_menu_mapper while a radial menu is active.
     * fps_mapper skips moving the camera touch on MOUSE_MOTION when this
     * is true — the radial mapper consumes those events itself.
     */
    bool radial_active;

    /*
     * Free-cursor mode: camera suspended, mouse cursor visible and warped
     * to the touch position of the key that activated it.
     * Set/cleared by sc_fps_mapper_enter_free_cursor / _exit_free_cursor.
     */
    /* free_cursor_* fields are used only when state == FREE_CURSOR */
    bool free_cursor;

    /*
     * Set to true for one event cycle when the toggle key fires.
     * The immediately following SDL_EVENT_TEXT_INPUT (which SDL
     * generates automatically for printable keys like ` ) is
     * swallowed before it can reach Android and open the keyboard.
     * Cleared as soon as the first TEXT_INPUT after the keypress
     * is consumed.
     */
    bool suppress_next_text_input;

    /*
     * Tracks whether the free-cursor virtual finger is currently pressed.
     * Set on MOUSE_BUTTON_DOWN, cleared on MOUSE_BUTTON_UP / mode exit.
     * Needed so MOUSE_MOTION can send ACTION_MOVE to follow the cursor.
     */
    bool  free_cursor_down;
    float free_cursor_x;    /* last sent position in frame pixels */
    float free_cursor_y;

    /*
     * Cached window-to-frame scale factors, updated on SDL_EVENT_WINDOW_RESIZED
     * and at init time.  Used by free-cursor motion so SDL_GetWindowSize is
     * never called in the hot MOUSE_MOTION path.
     */
    float win_scale_x;
    float win_scale_y;

    /*
     * Optional callback invoked when FPS mode is disabled.
     * Used by Phase-2 to release the movement joystick touch so it doesn't
     * stick when the user toggles off.  Set via sc_fps_mapper_set_disable_cb.
     */
    void (*on_disable)(void *userdata);
    void *on_disable_userdata;
};

void
sc_fps_mapper_init(struct sc_fps_mapper      *fm,
                   struct sc_controller      *controller,
                   struct sc_screen          *screen,
                   const sc_global_settings  *settings,
                   const sc_cfg_mode_toggle  *toggle,
                   bool                       allowed);

/**
 * Register the movement_mapper peer so key events are forwarded to it
 * before fps_mapper consumes them.  Call after both modules are initialised.
 */
void
sc_fps_mapper_set_movement_peer(struct sc_fps_mapper      *fm,
                                struct sc_movement_mapper *peer);

/**
 * Register one radial_menu_mapper peer.  Call once per configured radial
 * menu — up to SC_FPS_MAPPER_MAX_RADIAL_MENUS.
 */
void
sc_fps_mapper_add_radial_peer(struct sc_fps_mapper         *fm,
                              struct sc_radial_menu_mapper *peer);

/**
 * Register the touch_mapper peer so key and mouse-button events are
 * forwarded to it before fps_mapper swallows them.
 */
void
sc_fps_mapper_set_touch_peer(struct sc_fps_mapper  *fm,
                             struct sc_touch_mapper *peer);

void
sc_fps_mapper_set_key_cycle_peer(struct sc_fps_mapper       *fm,
                                 struct sc_key_cycle_mapper *peer);

/**
 * Enter free-cursor mode: suspend camera, show cursor warped to (win_x, win_y)
 * in window pixel coordinates.  win_x/win_y should be the touch pos scaled to
 * the window size so the cursor appears exactly where the finger lands.
 * No-op if already in free-cursor mode.
 */
void
sc_fps_mapper_enter_free_cursor(struct sc_fps_mapper *fm,
                                int win_x, int win_y);

/**
 * Exit free-cursor mode: hide cursor, resume camera.
 * No-op if not in free-cursor mode.
 */
void
sc_fps_mapper_exit_free_cursor(struct sc_fps_mapper *fm);

/**
 * Register a callback to be invoked when FPS mode is disabled.
 * Phase-2 uses this to release the movement joystick touch cleanly.
 * Pass NULL to clear a previously registered callback.
 */
void
sc_fps_mapper_set_disable_cb(struct sc_fps_mapper *fm,
                             void (*cb)(void *userdata),
                             void *userdata);

/**
 * Called from sc_input_manager_handle_event for every SDL event.
 * Returns true if the event was consumed (caller should skip normal handling).
 */
bool
sc_fps_mapper_handle_event(struct sc_fps_mapper *fm, const SDL_Event *event);

#endif /* SC_FPS_MAPPER_H */