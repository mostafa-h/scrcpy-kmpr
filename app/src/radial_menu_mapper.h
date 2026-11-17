#ifndef SC_RADIAL_MENU_MAPPER_H
#define SC_RADIAL_MENU_MAPPER_H

/**
 * Radial Menu Mapper – Phase 3
 *
 * Maps a single keyboard key to a persistent touch that controls a mobile
 * radial/wheel menu.  While the key is held:
 *
 *   • A virtual finger is pressed at the configured centre position.
 *   • Mouse movement accumulates as a pixel offset from that centre.
 *   • The offset is clamped to a configurable radius so the finger never
 *     leaves the menu circle.
 *   • Mouse movement is stolen from the camera (fps_mapper) for the
 *     duration — the camera touch remains alive but does not move.
 *   • The movement joystick (movement_mapper) is unaffected.
 *
 * On key release the finger is lifted and camera mouse control resumes
 * automatically.
 *
 * Configuration (hardcoded, future phases can load from JSON):
 * ------------------------------------------------------------
 *   Key              SDLK_n  ("N")
 *   Centre position  (0.219, 0.216) — fractions of frame size
 *   Touch radius     0.10           — fraction of frame *width*
 *   Mouse sensitivity 1.0           — mouse px per touch px at the edge;
 *                                    increase to reach the edge with less
 *                                    physical mouse movement
 *
 * Pointer ID
 * ----------
 *   SC_POINTER_ID_RADIAL_FINGER = -6  (one below the movement finger at -5)
 *
 * Camera suspension protocol
 * --------------------------
 *   radial_menu_mapper does NOT touch the camera touch directly.  Instead it
 *   sets a flag on fps_mapper (fps_mapper->radial_active) that fps_mapper
 *   checks before processing MOUSE_MOTION.  This keeps the two modules
 *   decoupled: fps_mapper still owns its touch; it simply pauses dragging it.
 */

#include "common.h"

#include <stdbool.h>
#include <SDL3/SDL_events.h>

#include "controller.h"
#include "mapping_config.h"

/* Forward declarations — see fps_mapper.h for the cycle note */
struct sc_screen;
struct sc_fps_mapper;

/* Pointer ID — must not collide with -1 through -5 */
#define SC_POINTER_ID_RADIAL_FINGER UINT64_C(-6)

/* -----------------------------------------------------------------------
 * Compiled-in fallback values — used only when no config file is loaded.
 * --------------------------------------------------------------------- */
#define SC_RADIAL_DEFAULT_KEY         SDLK_N
#define SC_RADIAL_DEFAULT_CENTER_X    0.219f
#define SC_RADIAL_DEFAULT_CENTER_Y    0.216f
#define SC_RADIAL_DEFAULT_RADIUS      0.10f
#define SC_RADIAL_DEFAULT_SENSITIVITY 1.0f

/* -----------------------------------------------------------------------
 * Module struct
 * --------------------------------------------------------------------- */
struct sc_radial_menu_mapper {
    struct sc_controller *controller;
    struct sc_screen     *screen;

    /*
     * Back-pointer to fps_mapper so we can set/clear its radial_active
     * flag when we need to steal or return mouse control.
     */
    struct sc_fps_mapper *fps_mapper;

    /* Runtime config — set from sc_cfg_radial_menu or compiled defaults */
    SDL_Keycode activation_key;
    sc_frac_pos center;
    float       touch_radius;
    float       mouse_sensitivity;

    sc_mapping_layer layer;  /* only active when fps_mapper->active_layer matches */

    bool  active;       /* is the activation key currently held?     */
    bool  touch_down;   /* is the radial finger currently pressed?   */

    /*
     * Accumulated mouse offset from the menu centre, in frame pixels.
     * Reset to (0, 0) on every key press.
     */
    float offset_x;
    float offset_y;
};

/* -----------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------- */

void
sc_radial_menu_mapper_init(struct sc_radial_menu_mapper *rm,
                           struct sc_controller         *controller,
                           struct sc_screen             *screen,
                           struct sc_fps_mapper         *fps_mapper,
                           const sc_cfg_radial_menu     *cfg);

/**
 * Process one SDL event.
 * Returns true if the event was consumed and must not be forwarded further.
 * Call this from fps_mapper's key-event handler, after movement_mapper and
 * before the generic swallow.
 */
bool
sc_radial_menu_mapper_handle_event(struct sc_radial_menu_mapper *rm,
                                   const SDL_Event              *event);

/**
 * Forcibly release the radial touch and clear the active flag.
 * Called by fps_mapper when FPS mode is disabled so the finger doesn't stick.
 */
void
sc_radial_menu_mapper_release(struct sc_radial_menu_mapper *rm);

#endif /* SC_RADIAL_MENU_MAPPER_H */