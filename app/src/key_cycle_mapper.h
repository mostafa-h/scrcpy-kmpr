#ifndef SC_KEY_CYCLE_MAPPER_H
#define SC_KEY_CYCLE_MAPPER_H

/**
 * Key Cycle Mapper  (CZN_POINTER / CZN_KEY_CYCLE)
 *
 * Maintains an ordered list of keys.  The currently selected key is always
 * held as a virtual touch at the configured position.
 *
 * Selection changes by:
 *   • Mouse Wheel Down   → advance to next item (wraps)
 *   • Mouse Wheel Up     → go to previous item (wraps)
 *   • Pressing any key   → that key becomes the selected item
 *
 * On every selection change:
 *   1. ACTION_UP  on the previous touch (if any)
 *   2. ACTION_DOWN at pos for the new selection
 *
 * Multiple independent key cycle instances are supported — each uses its own
 * pointer ID from the pool starting at SC_POINTER_ID_KEY_CYCLE_BASE.
 *
 * Pointer IDs: -80, -81, -82, … (one per instance, descending)
 */

#include "common.h"

#include <stdbool.h>
#include <SDL3/SDL_events.h>

#include "controller.h"
#include "mapping_config.h"

struct sc_screen;
struct sc_fps_mapper;

#define SC_POINTER_ID_KEY_CYCLE_BASE  UINT64_C(-80)
#define SC_KEY_CYCLE_MAPPER_MAX       8   /* max simultaneous instances */

struct sc_key_cycle_mapper {
    struct sc_controller      *controller;
    struct sc_screen          *screen;
    const struct sc_fps_mapper *fps_mapper;

    /* Runtime state per instance */
    struct {
        sc_frac_pos         pos;
        sc_input_descriptor keys[SC_KEY_CYCLE_MAX_KEYS];
        unsigned            key_count;
        unsigned            selected;    /* index of current selection     */
        bool                touch_down;  /* is the touch currently active? */
        sc_mapping_layer     layer;        /* only active when active_layer matches */
    } instances[SC_KEY_CYCLE_MAPPER_MAX];

    unsigned instance_count;
};

void
sc_key_cycle_mapper_init(struct sc_key_cycle_mapper  *km,
                         struct sc_controller        *controller,
                         struct sc_screen            *screen,
                         const struct sc_fps_mapper  *fps_mapper,
                         const sc_cfg_key_cycle      *cycles,
                         size_t                       cycle_count);

/**
 * Process one SDL event.
 * Returns true if the event was consumed.
 * Called from fps_mapper after movement/radial peers.
 */
bool
sc_key_cycle_mapper_handle_event(struct sc_key_cycle_mapper *km,
                                 const SDL_Event            *event);

/**
 * Release all active touches.  Called on FPS mode disable.
 */
void
sc_key_cycle_mapper_release_all(struct sc_key_cycle_mapper *km);

#endif /* SC_KEY_CYCLE_MAPPER_H */