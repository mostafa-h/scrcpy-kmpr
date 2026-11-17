#ifndef SC_TOUCH_MAPPER_H
#define SC_TOUCH_MAPPER_H

/**
 * Touch Mapper – Phase 4  (KMT_TOUCH)
 *
 * Binds desktop input events (keyboard keys, mouse buttons, or modifier
 * combinations) directly to the lifecycle of a virtual Android touch.
 *
 * While the mapped input is held the virtual finger stays pressed.
 * Releasing the input lifts the finger immediately.
 *
 * Design goals
 * ------------
 *  • No special-case logic for mouse buttons vs. keys — both go through the
 *    same sc_touch_input descriptor and the same state machine.
 *  • Multiple mappings can be active simultaneously; each owns an independent
 *    virtual touch pointer drawn from a fixed pool.
 *  • Camera movement (fps_mapper) is never suspended by a KMT_TOUCH mapping.
 *  • The hardcoded table is the ONLY thing that changes when JSON loading is
 *    added in a future phase — all other code is table-driven already.
 *
 * Pointer IDs
 * -----------
 *   The pool starts at SC_POINTER_ID_TOUCH_BASE (-7) and descends one per
 *   slot: -7, -8, -9 … up to SC_TOUCH_MAPPER_MAX_MAPPINGS slots.
 *   Existing IDs: camera -4, movement -5, radial -6.
 *
 * Input descriptor  (sc_touch_input)
 * -----------------------------------
 *   type        SC_TOUCH_INPUT_KEY or SC_TOUCH_INPUT_MOUSE_BUTTON
 *   keycode     SDL_Keycode  (used when type == KEY)
 *   button      uint8_t      (used when type == MOUSE_BUTTON;
 *                             SDL_BUTTON_LEFT / _RIGHT / _MIDDLE / …)
 *   required_mods  SDL_Keymod bitmask that must ALL be set
 *   forbidden_mods SDL_Keymod bitmask that must ALL be clear
 *                 (lock bits — NUM, CAPS, SCROLL — are stripped before
 *                  checking so they don't interfere)
 *
 * Hardcoded mappings (replace with JSON in a future phase)
 * ---------------------------------------------------------
 *   Left   mouse button  →  (0.8585, 0.7329)
 *   Right  mouse button  →  (0.9321, 0.5424)
 *   Middle mouse button  →  (0.9454, 0.8798)
 */

#include "common.h"

#include <stdint.h>
#include <stdbool.h>
#include <SDL3/SDL_atomic.h>
#include "controller.h"
#include "mapping_config.h"

/* Forward declarations */
struct sc_screen;
struct sc_fps_mapper;  /* touch_mapper checks fps_mapper->enabled as gate */

/* -----------------------------------------------------------------------
 * Pointer ID pool
 * --------------------------------------------------------------------- */

/* Maximum simultaneous KMT_TOUCH mappings */
#define SC_TOUCH_MAPPER_MAX_MAPPINGS  64

/*
 * Base pointer ID.  Slot 0 uses SC_POINTER_ID_TOUCH_BASE, slot 1 uses
 * SC_POINTER_ID_TOUCH_BASE - 1, etc.
 * Must be below the existing IDs (-4, -5, -6):
 *   -7, -8, -9 … -70  (64 slots, well clear of any existing ID)
 */
#define SC_POINTER_ID_TOUCH_BASE  UINT64_C(-7)

/* -----------------------------------------------------------------------
 * Input descriptor
 *
 * touch_mapper uses sc_input_descriptor from mapping_config.h directly.
 * The old local sc_touch_input type has been retired; callers that
 * previously used it should use sc_input_descriptor instead.
 *
 * sc_input_descriptor fields:
 *   type           SC_INPUT_TYPE_KEY or SC_INPUT_TYPE_MOUSE_BUTTON
 *   keycode        SDL_Keycode  (when type == KEY)
 *   button         uint8_t      (when type == MOUSE_BUTTON)
 *   required_mods  SDL_Keymod bits that must ALL be set
 *   forbidden_mods SDL_Keymod bits that must ALL be clear
 * --------------------------------------------------------------------- */

/* -----------------------------------------------------------------------
 * Mapping entry
 * --------------------------------------------------------------------- */

/*
 * One CZN_TOUCH mapping: an input descriptor bound to a screen position.
 * Position is expressed as fractions of the frame size so it scales with
 * any device resolution.
 *
 * This is a view over sc_cfg_touch from mapping_config.h but stored
 * inline so the mapper does not hold a pointer into the (already freed)
 * sc_mapping_config after init.
 */
typedef struct {
    sc_input_descriptor input;          /* what triggers this touch    */
    float               pos_x;          /* fraction of frame width     */
    float               pos_y;          /* fraction of frame height    */
    sc_free_cursor_role free_cursor;     /* cursor/camera side-effect   */
    sc_mapping_layer     layer;            /* SC_MAPPING_LAYER_FPS default */
} sc_touch_mapping;

/* -----------------------------------------------------------------------
 * Per-slot runtime state  (one per mapping entry)
 * --------------------------------------------------------------------- */

typedef struct {
    bool  active;       /* is this slot's virtual finger currently down? */
    float cur_x;        /* last sent position (frame pixels)             */
    float cur_y;
    /* Wheel taps only: non-zero while a tap's DOWN..UP is in flight
     * (UP is sent from an SDL timer thread, hence atomic). */
    SDL_AtomicInt wheel_busy;
} sc_touch_slot;

/* -----------------------------------------------------------------------
 * Module struct
 * --------------------------------------------------------------------- */

struct sc_touch_mapper {
    struct sc_controller *controller;
    struct sc_screen     *screen;

    /*
     * Gate: we only process events when fps_mapper is in FPS mode.
     * Read-only — we never write to fps_mapper.
     */
    struct sc_fps_mapper *fps_mapper;  /* non-const: calls enter/exit free-cursor */

    /* Table of mappings and their runtime state */
    sc_touch_mapping mappings[SC_TOUCH_MAPPER_MAX_MAPPINGS];
    sc_touch_slot    slots[SC_TOUCH_MAPPER_MAX_MAPPINGS];
    unsigned         mapping_count;
};

/* -----------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

void
sc_touch_mapper_init(struct sc_touch_mapper     *tm,
                     struct sc_controller       *controller,
                     struct sc_screen           *screen,
                     struct sc_fps_mapper       *fps_mapper,
                     const sc_cfg_touch         *touches,
                     size_t                      touch_count);

/**
 * Process one SDL event.
 * Returns true if the event was consumed by this module.
 * Call from fps_mapper's mouse-button handler (same forwarding pattern used
 * for movement_mapper and radial_menu_mapper).
 */
bool
sc_touch_mapper_handle_event(struct sc_touch_mapper *tm,
                             const SDL_Event        *event);

/**
 * Release all active virtual touches immediately.
 * Called when FPS mode is disabled so no fingers stay stuck.
 */
void
sc_touch_mapper_release_all(struct sc_touch_mapper *tm);

/**
 * Like sc_touch_mapper_handle_event but ONLY processes mappings whose
 * free_cursor role is SC_FREE_CURSOR_EXIT.  All other mappings are silently
 * skipped.
 *
 * Used by fps_mapper during free-cursor mode so that regular button mappings
 * (e.g. left-click → shoot position) don't fire while the cursor is free,
 * but a dedicated "close menu" button can still work.
 */
bool
sc_touch_mapper_handle_event_exit_only(struct sc_touch_mapper *tm,
                                       const SDL_Event        *event);

#endif /* SC_TOUCH_MAPPER_H */