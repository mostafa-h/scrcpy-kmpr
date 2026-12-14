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

#define SC_FPS_MAPPER_MAX_RADIAL_MENUS 8

/*
 * Execution model: exactly two kinds of state.
 *
 *   FREE_MOUSE — no mapping layer is active.  The mouse is released and
 *                visible and every event passes to scrcpy untouched: normal
 *                mouse (and keyboard) behaviour.  This is the initial state.
 *                It is an explicit state of its own, NOT a layer: it is not
 *                in the layer list, has no name, key or mappings, and
 *                active_layer holds SC_MAPPING_LAYER_NONE while it lasts.
 *
 *   ACTIVE     — exactly one mapping layer (active_layer) is live and its
 *                mappings fire.  If the layer has its camera on (the
 *                default) the mouse is also captured and drives the camera;
 *                if the layer has "camera": false the mouse is NOT captured:
 *                the cursor is visible and moves normally.
 *
 * Every layer's activation key is a TOGGLE:
 *
 *   FREE_MOUSE + key of layer L        → ACTIVE(L)
 *   ACTIVE(L)  + key of layer L        → FREE_MOUSE
 *   ACTIVE(L)  + key of another layer M→ ACTIVE(M)   (direct, no detour)
 *
 * There is only ever one active_layer, so two layers can never be live at
 * once.  Every transition runs the complete input cleanup (see
 * fps_mapper_release_layer_inputs) before the new state is published.
 */
typedef enum {
    SC_FPS_STATE_FREE_MOUSE = 0,
    SC_FPS_STATE_ACTIVE     = 1,
} sc_fps_state;

/* active_layer while in FREE_MOUSE: deliberately not a valid layer index */
#define SC_MAPPING_LAYER_NONE ((sc_mapping_layer) -1)

/**
 * Everything the runtime keeps per layer.  One entry per configured layer,
 * in layer-id order, in a single heap table owned by the fps_mapper (see
 * sc_fps_mapper_init / sc_fps_mapper_destroy).
 */
struct sc_fps_layer {
    char                name[SC_LAYER_NAME_MAX];
    sc_input_descriptor key;        /* activation key; valid if key_set   */
    bool                key_set;
    bool                key_held;   /* key DOWN seen, matching UP not yet */

    /* Mouse look.  true: while this layer is active the mouse is captured
     * and drives the camera.  false: no camera -- the cursor is free and
     * mouse motion passes to scrcpy; clicks/wheel the layer maps still fire
     * its mappings, unmapped ones pass through as ordinary clicks/scrolls. */
    bool                camera;

    /* The layer's (single) movement mapping.  The one movement_peer is
     * pointed at the active layer's entry on every layer switch. */
    struct {
        bool            present;    /* layer has a movement mapping          */
        bool            defaults;   /* present, but use compiled-in defaults */
        sc_cfg_movement cfg;        /* copy; valid when present && !defaults */
    } movement;
};

struct sc_fps_mapper {
    struct sc_controller *controller;
    struct sc_screen     *screen;

    /*
     * Set to false when a config file was specified but failed to load.
     * In this state F8 does nothing and the mapper is permanently inert.
     * Allows scrcpy to keep running normally without FPS mode.
     */
    bool allowed;

    sc_fps_state    state;           /* FREE_MOUSE or ACTIVE            */

    /*
     * active_layer: the one live layer when state == ACTIVE, otherwise
     * SC_MAPPING_LAYER_NONE.  Never read it without checking state.
     */
    sc_mapping_layer active_layer;

    /*
     * Layers and their activation keys, copied from the config (or the
     * built-in defaults).  Index == layer id; index 0 is the base layer.
     *
     * Each layer key is a toggle (see the execution model above) and is
     * live in every state, FREE_MOUSE included.  A key chord (e.g. Alt+1)
     * fires on the KEY_DOWN of its final key if exactly the required
     * modifiers are held at that moment.
     *
     * key_held is true from the KEY_DOWN that fired a layer's key until the
     * matching KEY_UP.  While it is set, auto-repeat of that key is ignored
     * (so holding the key can not flip the layer back and forth) and the
     * KEY_UP is swallowed even if the modifiers were already released.
     *
     * The table is heap-allocated to hold exactly layer_count entries (no
     * fixed maximum lives here).  It is owned by this struct: it is created
     * by sc_fps_mapper_init and released by sc_fps_mapper_destroy.
     */
    struct sc_fps_layer *layers;
    unsigned             layer_count;

    bool touch_down;     /* is a virtual finger currently pressed?  */

    /* Current virtual-finger position in frame coordinates */
    float cur_x;
    float cur_y;

    /* Camera settings — loaded from config or set to compiled defaults */
    float anchor_x;       /* camera touch anchor, fraction of frame width  */
    float anchor_y;       /* camera touch anchor, fraction of frame height */
    float camera_radius;  /* recentre circle radius, fraction of frame WIDTH */
    float sensitivity;    /* mouse delta multiplier                        */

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
     * Set when a layer key fires.  SDL generates SDL_EVENT_TEXT_INPUT right
     * after the KEY_DOWN of a printable key (` for instance); it is
     * swallowed so the character never reaches Android and opens the
     * keyboard.  Chords such as Alt+1 usually produce no text, so the flag
     * is also cleared on the next KEY_UP -- a stale flag must never eat a
     * character the user types later in Free Mouse mode.
     */
    bool suppress_next_text_input;

    /*
     * Cached window-to-frame scale factors, updated on SDL_EVENT_WINDOW_RESIZED
     * and at init time.
     */
    float win_scale_x;
    float win_scale_y;

    /*
     * Optional callback invoked whenever mapping-owned input state is torn
     * down (disable, free-cursor entry, layer switch, profile reload), for
     * dependents that are not registered as peers.  The built-in mappers are
     * all peers and are cleaned up directly.  Set via
     * sc_fps_mapper_set_disable_cb.
     */
    void (*on_disable)(void *userdata);
    void *on_disable_userdata;
};

/**
 * Initialise the mapper.  Allocates the per-layer table: @p layers is
 * copied (NULL = the built-in layers with their default keys).
 *
 * OWNERSHIP: the caller must pass a struct whose `layers` pointer is either
 * NULL or already released with sc_fps_mapper_destroy() -- init does not
 * free a previous table (the struct may hold uninitialised memory on first
 * use).  Pair every init with a destroy.
 */
void
sc_fps_mapper_init(struct sc_fps_mapper      *fm,
                   struct sc_controller      *controller,
                   struct sc_screen          *screen,
                   const sc_global_settings  *settings,
                   const sc_layer_list       *layers,
                   bool                       allowed);

/**
 * Release the per-layer table and leave the mapper with no layers.  Safe on
 * a struct whose `layers` is NULL, and idempotent.  The mapper must not be
 * used for event handling afterwards without a new init.
 */
void
sc_fps_mapper_destroy(struct sc_fps_mapper *fm);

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
 * The "freeCursor": "enter" role of a touch mapping: go to Free Mouse mode
 * (the cursor is released) and warp it to (win_x, win_y) in window pixels.
 * Like any switch to Free Mouse this releases everything the layer had
 * pressed, so the mapping's own touch becomes a tap.  Use a layer key (or
 * the fps key) to come back.  No-op unless a layer is active.
 */
void
sc_fps_mapper_enter_free_cursor(struct sc_fps_mapper *fm,
                                int win_x, int win_y);

/**
 * The "freeCursor": "exit" role of a touch mapping.  Such a mapping is only
 * live while a layer is active, i.e. when the cursor is already captured,
 * so there is nothing to exit and this does nothing.  Kept so existing
 * configs keep loading.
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
 * Declare the movement mapping of one layer.
 *
 *   cfg != NULL           the layer's (single) movement mapping; copied
 *   cfg == NULL, defaults the layer uses the compiled-in default movement
 *   cfg == NULL, !defaults the layer has NO movement mapping (empty)
 *
 * Requires the movement peer to be set.  If @p layer is the active layer the
 * movement mapper is reconfigured immediately.
 */
void
sc_fps_mapper_set_layer_movement(struct sc_fps_mapper  *fm,
                                 sc_mapping_layer        layer,
                                 const sc_cfg_movement *cfg,
                                 bool                   defaults);

/**
 * Make @p layer the one active layer.  From FREE_MOUSE this captures the
 * mouse and starts the camera; from another layer it switches directly.
 *
 * Everything the previous state had pressed (touch fingers, key-cycle
 * finger, open radial menus, joystick finger and held-key bitmask) is
 * released first, and only then is the new layer published.  Returns false
 * and does nothing if @p layer is unknown or already the active layer.
 * Must be called from the event-handling thread (or with the input
 * manager's profile mutex held).
 */
bool
sc_fps_mapper_activate_layer(struct sc_fps_mapper *fm,
                             sc_mapping_layer      layer);

/**
 * Enter Free Mouse mode: no layer active, mouse released, events pass to
 * scrcpy.  Runs the complete cleanup (all mapping inputs, camera finger).
 * No-op if already in Free Mouse mode.
 */
void
sc_fps_mapper_enter_free_mouse(struct sc_fps_mapper *fm);

/**
 * What pressing @p layer's activation key does -- the toggle:
 *   layer is the active one  -> Free Mouse mode
 *   anything else            -> that layer becomes active
 * Returns true if the state changed.
 */
bool
sc_fps_mapper_toggle_layer(struct sc_fps_mapper *fm, sc_mapping_layer layer);

/**
 * Release all input state owned by the mapping layer without changing the
 * active layer or the session state.  Idempotent; emits a touch-up only for
 * fingers a mapper itself has put down.  Used by profile reload.
 * Does not touch the camera finger.
 */
void
sc_fps_mapper_release_all_inputs(struct sc_fps_mapper *fm);

/**
 * Called from sc_input_manager_handle_event for every SDL event.
 * Returns true if the event was consumed (caller should skip normal handling).
 */
bool
sc_fps_mapper_handle_event(struct sc_fps_mapper *fm, const SDL_Event *event);

#endif /* SC_FPS_MAPPER_H */