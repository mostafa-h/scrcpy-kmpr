#ifndef SC_MOVEMENT_MAPPER_H
#define SC_MOVEMENT_MAPPER_H

/**
 * Movement Mapper – Phase 2
 *
 * Translates WASD + Left Shift keyboard input into a persistent Android touch
 * that mimics the left virtual joystick found in mobile FPS games.
 *
 * Only active while FPS Mapping Mode (fps_mapper) is enabled.
 *
 * Hardcoded joystick configuration
 * ---------------------------------
 * All positions are expressed as fractions of the Android frame size so they
 * scale automatically with any device resolution.
 *
 *   Center:  (0.2168, 0.8174)       — where the finger rests before dragging
 *   Offsets (fraction of frame):
 *     Up    0.09553   Down  0.11030
 *     Left  0.04824   Right 0.04822
 *   Sprint (Left Shift held):
 *     Extends the offset to 0.179 in every active axis
 *
 * Touch lifecycle
 * ---------------
 *   Idle      : no touch exists
 *   First key : ACTION_DOWN at center, then ACTION_MOVE to direction
 *   Key change: ACTION_MOVE to new combined direction (no lift)
 *   Last key  : ACTION_UP at current position → idle
 *
 * Pointer ID
 * ----------
 *   SC_POINTER_ID_MOVE_FINGER = -5  (one below the camera finger at -4)
 */

#include "common.h"

#include <stdbool.h>
#include <SDL3/SDL_events.h>

#include "controller.h"
#include "mapping_config.h"

/* Forward declarations to avoid include cycles */
struct sc_screen;
struct sc_fps_mapper;

/* Pointer ID — must not collide with existing IDs (-1 through -4) */
#define SC_POINTER_ID_MOVE_FINGER UINT64_C(-5)

/* -----------------------------------------------------------------------
 * Compiled-in fallback geometry — used only when no config file is loaded.
 * When fps_mapping.json is present these values are overridden by the
 * sc_cfg_movement struct passed to sc_movement_mapper_init().
 * --------------------------------------------------------------------- */
#define SC_MOVE_DEFAULT_CENTER_X      0.2168f
#define SC_MOVE_DEFAULT_CENTER_Y      0.8174f
#define SC_MOVE_DEFAULT_OFFSET_UP     0.09553f
#define SC_MOVE_DEFAULT_OFFSET_DOWN   0.11030f
#define SC_MOVE_DEFAULT_OFFSET_LEFT   0.04824f
#define SC_MOVE_DEFAULT_OFFSET_RIGHT  0.04822f
#define SC_MOVE_DEFAULT_OFFSET_SPRINT 0.179f

/* -----------------------------------------------------------------------
 * Key-state bitmask
 * --------------------------------------------------------------------- */
#define SC_MOVE_KEY_W     (1u << 0)
#define SC_MOVE_KEY_A     (1u << 1)
#define SC_MOVE_KEY_S     (1u << 2)
#define SC_MOVE_KEY_D     (1u << 3)
#define SC_MOVE_KEY_SHIFT (1u << 4)   /* Left Shift — sprint modifier */

/* -----------------------------------------------------------------------
 * Module struct
 * --------------------------------------------------------------------- */
struct sc_movement_mapper {
    struct sc_controller *controller;
    struct sc_screen     *screen;

    /*
     * Pointer to the fps_mapper so we can gate movement on FPS mode being
     * active.  Read-only: we only check fps_mapper->enabled, never write it.
     */
    const struct sc_fps_mapper *fps_mapper;

    /* Joystick geometry — set from config or compiled defaults */
    sc_frac_pos center;
    float offset_up;
    float offset_down;
    float offset_left;
    float offset_right;
    float offset_sprint;

    /* Direction key bindings — set from config or compiled defaults */
    SDL_Keycode key_up;
    SDL_Keycode key_down;
    SDL_Keycode key_left;
    SDL_Keycode key_right;
    SDL_Keycode key_sprint;

    sc_mapping_mode mode;  /* only active when fps_mapper->active_mode matches */

    unsigned key_state;   /* OR of SC_MOVE_KEY_* bits currently held */
    bool     touch_down;  /* is the movement finger currently pressed? */

    /* Last position sent to Android (frame pixels) */
    float cur_x;
    float cur_y;
};

/* -----------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

void
sc_movement_mapper_init(struct sc_movement_mapper  *mm,
                        struct sc_controller       *controller,
                        struct sc_screen           *screen,
                        const struct sc_fps_mapper *fps_mapper,
                        const sc_cfg_movement      *cfg);

/**
 * Feed every SDL event through this function before normal scrcpy handling.
 * Returns true if the event was consumed.
 */
bool
sc_movement_mapper_handle_event(struct sc_movement_mapper *mm,
                                const SDL_Event           *event);

/**
 * Release any active movement touch immediately.
 * Called by fps_mapper when FPS mode is disabled so the finger doesn't stick.
 */
void
sc_movement_mapper_release(struct sc_movement_mapper *mm);

#endif /* SC_MOVEMENT_MAPPER_H */