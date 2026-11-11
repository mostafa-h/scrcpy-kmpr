#ifndef SC_INPUTMANAGER_H
#define SC_INPUTMANAGER_H

#include "common.h"

#include <stdbool.h>
#include <stdint.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keycode.h>

#include "controller.h"
#include "file_pusher.h"
#include "fps_mapper.h"
#include "mapping_config.h"
#include "mapping_parser.h"
#include "movement_mapper.h"
#include "radial_menu_mapper.h"
#include <SDL3/SDL.h>
#include "fps_pipe_server.h"
#include "key_cycle_mapper.h"
#include "touch_mapper.h"
#include "options.h"
#include "trait/gamepad_processor.h"
#include "trait/key_processor.h"
#include "trait/mouse_processor.h"

struct sc_input_manager {
    struct sc_controller *controller;
    struct sc_file_pusher *fp;
    struct sc_screen *screen;

    struct sc_key_processor *kp;
    struct sc_mouse_processor *mp;
    struct sc_gamepad_processor *gp;

    bool camera;

    struct sc_mouse_bindings mouse_bindings;
    bool legacy_paste;
    bool clipboard_autosync;

    uint16_t sdl_shortcut_mods;

    bool vfinger_down;
    bool vfinger_invert_x;
    bool vfinger_invert_y;

    uint8_t mouse_buttons_state; // OR of enum sc_mouse_button values

    // Tracks the number of identical consecutive shortcut key down events.
    // Not to be confused with event->repeat, which counts the number of
    // system-generated repeated key presses.
    unsigned key_repeat;
    SDL_Keycode last_keycode;
    uint16_t last_mod;

    uint64_t next_sequence; // used for request acknowledgements

    bool disconnected;

    /* Phase-1 FPS camera mapper (F8 to toggle) */
    struct sc_fps_mapper fps_mapper;

    /* Phase-2 WASD movement joystick (active while FPS mode is on) */
    struct sc_movement_mapper movement_mapper;

    /* Phase-3 radial menu mappers — one per configured radial menu */
    struct sc_radial_menu_mapper radial_menu_mappers[SC_FPS_MAPPER_MAX_RADIAL_MENUS];
    unsigned                     radial_menu_mapper_count;

    /* Phase-4 KMT_TOUCH mapper (active while FPS mode is on) */
    struct sc_touch_mapper touch_mapper;

    /* Phase-4 Key Cycle mapper (active while FPS mode is on) */
    struct sc_key_cycle_mapper key_cycle_mapper;

    /* IPC: Windows Named Pipe server (background thread) */
    struct sc_fps_pipe_server pipe_server;

    /*
     * Guards the FPS mapper state during hot-reload from the pipe thread.
     * The SDL event thread holds this while processing events.
     * The pipe thread holds this while reinitialising mappers.
     */
    SDL_Mutex *profile_mutex;
};

struct sc_input_manager_params {
    struct sc_controller *controller;
    struct sc_file_pusher *fp;
    struct sc_screen *screen;
    struct sc_key_processor *kp;
    struct sc_mouse_processor *mp;
    struct sc_gamepad_processor *gp;
    bool camera;

    struct sc_mouse_bindings mouse_bindings;
    bool legacy_paste;
    bool clipboard_autosync;
    uint8_t shortcut_mods; // OR of enum sc_shortcut_mod values

    /*
     * Path to fps_mapping.json.  NULL disables JSON loading and every
     * mapper uses its compiled-in defaults.
     */
    const char *mapping_config_path;
};

void
sc_input_manager_init(struct sc_input_manager *im,
                      const struct sc_input_manager_params *params);

void
sc_input_manager_destroy(struct sc_input_manager *im);

/**
 * Hot-reload the FPS mapping profile from a JSON file at runtime.
 * Safe to call from any thread — acquires profile_mutex internally.
 * Returns true on success, false with reason filled in on failure.
 * reason_out must point to a buffer of at least reason_size bytes.
 */
bool
sc_input_manager_load_profile(struct sc_input_manager *im,
                              const char              *path,
                              char                    *reason_out,
                              size_t                   reason_size);

void
sc_input_manager_handle_event(struct sc_input_manager *im,
                              const SDL_Event *event);

#endif
