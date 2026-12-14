#ifndef SC_MAPPING_CONFIG_H
#define SC_MAPPING_CONFIG_H

/**
 * Mapping Configuration – Phase 4.1
 *
 * This module owns every data structure that describes how desktop input
 * maps to Android touch events.  It is the single source of truth for
 * configuration data.
 *
 * Design rules
 * ------------
 *  1. NO JSON here.  This header has no cJSON / jansson / any parser
 *     dependency.  A future mapping_config_json.c will parse JSON and
 *     produce these structs; this header never changes for that reason.
 *
 *  2. The runtime (fps_mapper, movement_mapper, …) receives only pointers
 *     to the C structs below — never a JSON object, never a string key.
 *
 *  3. Every mapping is heap-allocated and owned by sc_mapping_config.
 *     Callers get read-only views through the typed lists.
 *
 *  4. New mapping types are added by:
 *       a. Adding a member to the right sc_cfg_* params struct, OR
 *       b. Adding a new sc_cfg_* params struct and a new typed list, OR
 *       c. Adding a new CZN_MAPPING_CATEGORY_* value.
 *     Nothing else in the file needs to change.
 *
 * -------------------------------------------------------------------------
 * Taxonomy
 * -------------------------------------------------------------------------
 *
 * Mappings are organised in two levels:
 *
 *   Category  — the FAMILY of interaction.  Answers: "what kind of thing
 *               does this mapping control?"
 *
 *   Type      — the specific MECHANISM within that family.  Answers: "how
 *               does the control work?"
 *
 *   POINTER     Things that place or move a finger on the screen
 *     TOUCH           Hold-while-pressed finger at a fixed point
 *     DRAG            (future) finger follows mouse movement
 *
 *   STICK       Things that simulate analogue joystick behaviour
 *     MOVEMENT        WASD -> left virtual joystick
 *     CAMERA          (future) right virtual joystick via mouse
 *
 *   WHEEL       Things that operate circular / radial UI widgets
 *     RADIAL_MENU     Hold key + mouse -> radial selection ring
 *
 *   SYSTEM      Meta-mappings that control scrcpy-fps itself
 *     MODE_TOGGLE     Activation key of the "fps" layer (default F8)
 *
 *   UNKNOWN     Parsed category string not recognised by this version.
 *               Stored but skipped at runtime so configs stay forward-
 *               compatible as new categories are added.
 *
 * -------------------------------------------------------------------------
 * Common building blocks
 * -------------------------------------------------------------------------
 */

#include "common.h"

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <SDL3/SDL_events.h>   /* SDL_Keycode, SDL_Keymod */

/* =========================================================================
 * 1.  INPUT DESCRIPTOR
 *
 *     Describes which desktop input (key, mouse button, or combination)
 *     triggers a mapping.  Shared by all mapping types.
 *
 *     This is the same sc_touch_input used in touch_mapper.h today; a
 *     future refactor will make touch_mapper.h import it from here.
 * ========================================================================= */

typedef enum {
    SC_INPUT_TYPE_KEY,           /* SDL keyboard key        */
    SC_INPUT_TYPE_MOUSE_BUTTON,  /* SDL mouse button        */
    SC_INPUT_TYPE_WHEEL,         /* mouse wheel tick (touch tap only) */
    /* future: SC_INPUT_TYPE_GAMEPAD_BUTTON, ... */
} sc_input_type;

/**
 * One triggering input with optional modifier requirements.
 *
 * required_mods  -- SDL_Keymod bits that MUST all be set.
 * forbidden_mods -- SDL_Keymod bits that MUST all be clear.
 *
 * Lock bits (NUM / CAPS / SCROLL) are stripped before matching by the
 * runtime so they never interfere.  A zero value for either field means
 * "no constraint".
 *
 * Examples:
 *   Bare left click:           { MOUSE_BUTTON, .button=1, 0, 0 }
 *   Shift + right click:       { MOUSE_BUTTON, .button=3,
 *                                .required=LSHIFT, .forbidden=0 }
 *   Ctrl + T, not while Alt:   { KEY, .keycode=SDLK_T,
 *                                .required=CTRL, .forbidden=ALT }
 */
typedef struct {
    sc_input_type type;

    union {
        SDL_Keycode keycode;  /* SC_INPUT_TYPE_KEY          */
        uint8_t     button;   /* SC_INPUT_TYPE_MOUSE_BUTTON */
        int8_t      wheel_dir;/* SC_INPUT_TYPE_WHEEL: +1 = up, -1 = down */
    };

    SDL_Keymod required_mods;
    SDL_Keymod forbidden_mods;
} sc_input_descriptor;

/* =========================================================================
 * 2.  MAPPING LAYER
 *
 *     Every mapping belongs to a layer.  The active layer determines which
 *     mappings are live at any given moment; switching layers releases
 *     everything the previous layer had pressed (see fps_mapper).
 *
 *     A layer is identified at runtime by its index into sc_layer_list.
 *     Two layers always exist:
 *
 *     SC_MAPPING_LAYER_FPS    — index 0, the base layer (default)
 *     SC_MAPPING_LAYER_DRIVE  — index 1
 *
 *     Further layers can be declared in the config ("layers" array), up to
 *     SC_MAX_USER_LAYERS of them (see below).
 *
 *     Each layer has a name and ONE activation key (a key or a chord such
 *     as Alt+1), and every key is a TOGGLE:
 *       - key of the active layer    -> Free Mouse mode (no layer active)
 *       - key of any other layer     -> switch straight to that layer
 *     Free Mouse mode is not a layer: it is the explicit absence of one (see
 *     fps_mapper.h), has no name, no key and no mappings.
 *
 *     JSON (top level, next to "settings" / "mappings"):
 *
 *       "layers": [
 *         { "name": "fps",   "key": "Key_Grave" },
 *         { "name": "drive", "key": "Alt+Key_1" },
 *         { "name": "menu",  "key": { "input": "Key_2", "mods": ["Ctrl"] } }
 *       ]
 *
 *     Optional per-layer setting, on a "layers" entry:
 *
 *       { "name": "inventory", "key": "Tab", "camera": false }
 *
 *     "camera": true (the default) -- while the layer is active the mouse is
 *     captured and its movement drives the camera.  "camera": false -- the
 *     layer has NO camera: the mouse is not captured, the cursor stays
 *     visible and moves normally, and clicks / wheel that the layer does not
 *     map go to scrcpy as ordinary clicks and scrolling.  The camera
 *     settings (anchor, sensitivity, radius) are global and only matter to
 *     layers with the camera on.
 *
 *     JSON field on a mapping:  "layer": "<layer name>"
 *     Omitting the field is equivalent to "fps".
 *
 *     Deprecated alias:  "mode": "fps" | "drive"
 *     Older configs use "mode" for the same thing.  It is still accepted
 *     (with a deprecation warning); if both are present "layer" wins.
 *     This is the layer only -- unrelated to the FPS on/off state or to the
 *     MODE_TOGGLE system key.
 * ========================================================================= */

/* A layer id: index into sc_layer_list.  Zero is the base (FPS) layer, so a
 * zero-initialised mapping belongs to it, which keeps old configs working. */
typedef unsigned sc_mapping_layer;

#define SC_MAPPING_LAYER_FPS    0u   /* built-in base layer, always index 0 */
#define SC_MAPPING_LAYER_DRIVE  1u   /* built-in, always index 1            */
#define SC_LAYER_NAME_MAX       32   /* incl. terminating NUL               */

/*
 * HOW MANY LAYERS
 *
 * The two built-in layers ("fps", "drive") always exist.  Users may add more
 * in the config; SC_MAX_USER_LAYERS is THE limit on how many.  It is the
 * only place the limit is written down: raise it here (or build with
 * -DSC_MAX_USER_LAYERS=N) and nothing else needs to change, because every
 * table sized by the layer count is allocated to fit the layers actually
 * configured.
 *
 * Free Mouse mode is not a layer and counts toward neither number.
 */
#define SC_BUILTIN_LAYER_COUNT  2u   /* "fps" and "drive" */

#ifndef SC_MAX_USER_LAYERS
#define SC_MAX_USER_LAYERS      5u   /* layers a config may add beyond them */
#endif

/** Most layers a config can hold in total (derived; do not edit). */
#define SC_MAX_LAYERS           (SC_BUILTIN_LAYER_COUNT + SC_MAX_USER_LAYERS)

/* The built-in ids must lie inside the built-in range */
typedef char sc_assert_builtin_layer_ids
    [(SC_MAPPING_LAYER_FPS < SC_BUILTIN_LAYER_COUNT
      && SC_MAPPING_LAYER_DRIVE < SC_BUILTIN_LAYER_COUNT) ? 1 : -1];

/** Default activation keys of the built-in layers.  A "layers" entry in the
 *  config replaces them; for "fps" a CZN_MODE_TOGGLE entry does too. */
#define SC_DEFAULT_FPS_LAYER_KEYCODE   SDLK_F8
#define SC_DEFAULT_DRIVE_LAYER_KEYCODE SDLK_F2

/** One layer: its name and its activation key. */
typedef struct {
    char                name[SC_LAYER_NAME_MAX];
    sc_input_descriptor key;       /* valid only if key_set                */
    bool                key_set;   /* false: the layer has no activation key */
    bool                declared;  /* set by a "layers" entry in the config;
                                    * false = still the built-in default    */
    bool                camera;    /* mouse look: true (default) = the mouse
                                    * is captured and drives the camera;
                                    * false = cursor free, mouse moves
                                    * normally (see fps_mapper.h)            */
} sc_cfg_layer;

/**
 * All layers.  Index == layer id.  The built-ins occupy the first
 * SC_BUILTIN_LAYER_COUNT indices; user-defined layers follow in the order
 * they were declared.  Heap-allocated and grown on demand like the other
 * config lists, up to SC_MAX_LAYERS entries.
 */
typedef struct {
    sc_cfg_layer *items;
    unsigned      count;
    unsigned      capacity;   /* internal: allocated slots */
} sc_layer_list;

/**
 * Fill an EMPTY list with the built-in layers, each with its default key:
 * "fps" (F8) and "drive" (F2).  Returns false (list left empty) if memory
 * could not be allocated.  Do not call on a list that already owns memory.
 */
bool
sc_layer_list_init_defaults(sc_layer_list *layers);

/** Free the list's memory and leave it empty. */
void
sc_layer_list_destroy(sc_layer_list *layers);

/** Index of the layer called @p name, or -1 if there is none. */
int
sc_layer_list_find(const sc_layer_list *layers, const char *name);

/**
 * Define a layer, or replace the key of an existing one.  @p key may be NULL
 * (the layer then has no activation key).  Returns false, and changes
 * nothing, if the name is invalid or the list already holds SC_MAX_LAYERS
 * layers (or memory ran out).  On success the
 * layer's index is stored in @p out_id (if not NULL).
 */
bool
sc_layer_list_define(sc_layer_list *layers, const char *name,
                     const sc_input_descriptor *key, sc_mapping_layer *out_id);

/** Is @p name a legal layer name?  1..31 chars of [A-Za-z0-9_-]. */
bool
sc_layer_name_is_valid(const char *name);

/**
 * Does a KEY_DOWN of @p key with modifier state @p mods trigger the key
 * chord described by @p required (modifier bits) + the keycode that was
 * compared by the caller?
 *
 * Modifiers are matched EXACTLY, per modifier group (Shift, Ctrl, Alt, Gui):
 *   - a group that is required must be held; the generic bits (SDL_KMOD_ALT
 *     = left|right) mean "either side", a specific side means that side;
 *   - a group that is NOT required must NOT be held, so Alt+1 does not fire
 *     for Ctrl+Alt+1, and a bare key does not fire when Shift is down;
 *   - lock keys (Num/Caps/Scroll lock, AltGr/Level5) are ignored;
 *   - if @p key is itself a modifier key, its own group is ignored (SDL
 *     already reports that modifier as held while it is being pressed).
 */
bool
sc_keymod_chord_match(SDL_Keymod required, SDL_Keycode key, SDL_Keymod mods);

/** sc_keymod_chord_match() for a keyboard descriptor, including the keycode. */
bool
sc_input_chord_match(const sc_input_descriptor *in, SDL_Keycode key,
                     SDL_Keymod mods);

/** Do two descriptors denote the same key chord? */
bool
sc_input_chord_equal(const sc_input_descriptor *a,
                     const sc_input_descriptor *b);

/* =========================================================================
 * 3.  SCREEN POSITION
 *
 *     All positions are fractions of the frame dimension so configs are
 *     resolution-independent.  (0.0, 0.0) = top-left corner.
 * ========================================================================= */

typedef struct {
    float x;  /* fraction of frame width  */
    float y;  /* fraction of frame height */
} sc_frac_pos;

/* =========================================================================
 * 3.  MAPPING TAXONOMY
 * ========================================================================= */

typedef enum {
    CZN_MAPPING_CATEGORY_POINTER,  /* places / moves a finger             */
    CZN_MAPPING_CATEGORY_STICK,    /* simulates an analogue stick         */
    CZN_MAPPING_CATEGORY_WHEEL,    /* operates a circular UI widget       */
    CZN_MAPPING_CATEGORY_SYSTEM,   /* meta: controls scrcpy-fps itself    */
    CZN_MAPPING_CATEGORY_UNKNOWN,  /* unrecognised -- skip at runtime     */
} czn_mapping_category;

typedef enum {
    /* POINTER family */
    CZN_MAPPING_TYPE_TOUCH,          /* hold-while-pressed at fixed pos   */
    CZN_MAPPING_TYPE_DRAG,           /* (future) finger tracks mouse      */

    /* STICK family */
    CZN_MAPPING_TYPE_MOVEMENT,       /* WASD -> movement joystick         */
    CZN_MAPPING_TYPE_CAMERA,         /* (future) mouse -> camera joystick */

    /* WHEEL family */
    CZN_MAPPING_TYPE_RADIAL_MENU,    /* hold key + mouse -> radial ring   */
    CZN_MAPPING_TYPE_KEY_CYCLE,      /* wheel/key cycles through items    */

    /* SYSTEM family */
    CZN_MAPPING_TYPE_MODE_TOGGLE,    /* activation key of the fps layer   */

    /* Sentinel */
    CZN_MAPPING_TYPE_UNKNOWN,
} czn_mapping_type;

/* =========================================================================
 * 4.  PER-TYPE PARAMETER STRUCTS
 *
 *     One struct per mapping type.  Only the fields that are meaningful
 *     for that type exist -- no "optional" fields left zeroed in a fat
 *     union.  New types get a new struct; existing structs never change
 *     shape for backwards-compat reasons.
 * ========================================================================= */

/* -------------------------------------------------------------------------
 * 4a.  POINTER / TOUCH
 *
 *      A single virtual finger pressed at a fixed screen position for as
 *      long as the triggering input is held.
 * --------------------------------------------------------------------- */
/*
 * Free-cursor behaviour for a CZN_TOUCH mapping.
 *
 * SC_FREE_CURSOR_NONE   — normal touch, no effect on cursor/camera
 * SC_FREE_CURSOR_ENTER  — pressing this key taps its position and then
 *                         enters Free Mouse mode (no layer active, the
 *                         cursor is released and warped to that position).
 *                         Use a layer key to come back.
 * SC_FREE_CURSOR_EXIT   — accepted for compatibility but has no effect: an
 *                         "exit" mapping is only live while a layer is
 *                         active, i.e. when the cursor is already captured.
 *
 * JSON field:  "freeCursor": "enter"  /  "exit"  /  omit for none
 * A key cannot be both radial and free-cursor at the same time.
 */
typedef enum {
    SC_FREE_CURSOR_NONE  = 0,
    SC_FREE_CURSOR_ENTER = 1,
    SC_FREE_CURSOR_EXIT  = 2,
} sc_free_cursor_role;

typedef struct {
    sc_input_descriptor input;          /* what triggers this touch       */
    sc_frac_pos         pos;            /* where the finger lands         */
    sc_free_cursor_role free_cursor;    /* cursor/camera side-effect      */
    sc_mapping_layer     layer;           /* SC_MAPPING_LAYER_FPS (default)  */
} sc_cfg_touch;

/* -------------------------------------------------------------------------
 * 4b.  POINTER / DRAG  (reserved for a future phase)
 *
 *      A virtual finger that follows relative mouse movement from an
 *      initial position, with optional clamping to a bounding box.
 * --------------------------------------------------------------------- */
typedef struct {
    sc_input_descriptor input;
    sc_frac_pos         origin;       /* where drag starts                 */
    float               clamp_w;      /* half-width of bounding box (frac) */
    float               clamp_h;      /* half-height                       */
    float               sensitivity;  /* mouse px -> touch px multiplier   */
    sc_mapping_layer     layer;         /* SC_MAPPING_LAYER_FPS (default)     */
} sc_cfg_drag;

/* -------------------------------------------------------------------------
 * 4c.  STICK / MOVEMENT
 *
 *      Four directional keys + one sprint modifier -> virtual joystick.
 *      Offsets are per-axis and asymmetric to match the game's joystick
 *      geometry exactly.
 * --------------------------------------------------------------------- */
typedef struct {
    /* Activation keys (one per direction + sprint modifier) */
    sc_input_descriptor key_up;
    sc_input_descriptor key_down;
    sc_input_descriptor key_left;
    sc_input_descriptor key_right;
    sc_input_descriptor key_sprint;   /* modifier: extends offsets         */

    /* Joystick centre on the Android screen */
    sc_frac_pos center;

    /*
     * Per-direction drag offsets as fractions of the frame size.
     * Asymmetric values let the config match the game's actual joystick
     * dead-zone and edge layout precisely.
     */
    float offset_up;
    float offset_down;
    float offset_left;
    float offset_right;

    /* Sprint extends every active axis to this offset */
    float offset_sprint;
    sc_mapping_layer layer;  /* SC_MAPPING_LAYER_FPS (default) */
} sc_cfg_movement;

/* -------------------------------------------------------------------------
 * 4d.  WHEEL / RADIAL_MENU
 *
 *      Hold a key to open a radial menu; mouse movement selects the item.
 *      Multiple independent radial menus can exist in one config.
 * --------------------------------------------------------------------- */
typedef struct {
    sc_input_descriptor activation;    /* key / button to hold             */
    sc_frac_pos         center;        /* menu centre on the Android screen */

    /*
     * touch_radius: how far the virtual finger can move from the centre,
     * expressed as a fraction of the frame WIDTH (so the circle stays
     * circular on portrait devices).
     */
    float touch_radius;

    /*
     * mouse_sensitivity: raw SDL delta px -> touch offset px multiplier.
     * Separating this from touch_radius lets users tune physical mouse
     * travel independently of the in-game menu size.
     */
    float mouse_sensitivity;
    sc_mapping_layer layer;  /* SC_MAPPING_LAYER_FPS (default) */
} sc_cfg_radial_menu;

/* -------------------------------------------------------------------------
 * 4e.  POINTER / KEY_CYCLE
 *
 *      Mouse wheel scrolls through an ordered list of keys.  The currently
 *      selected key's touch position is pressed; pressing one of the listed
 *      keys directly also syncs the selection.
 *
 *      keys / key_count: the ordered cycle array (heap-allocated, owned here).
 *      pos:              where the virtual finger lands (same for all items).
 *
 *      JSON:
 *        { "category": "CZN_POINTER", "type": "CZN_KEY_CYCLE",
 *          "pos": { "x": 0.5, "y": 0.5 },
 *          "keys": ["Key_1", "Key_2", "Key_3", "Key_4"] }
 * --------------------------------------------------------------------- */

#define SC_KEY_CYCLE_MAX_KEYS 32

typedef struct {
    sc_frac_pos         pos;              /* touch position for all items   */
    sc_input_descriptor keys[SC_KEY_CYCLE_MAX_KEYS];
    unsigned            key_count;
    sc_mapping_layer     layer;  /* SC_MAPPING_LAYER_FPS (default) */
} sc_cfg_key_cycle;

/* -------------------------------------------------------------------------
 * 4f.  SYSTEM / MODE_TOGGLE
 *
 *      The classic FPS on/off key (default F8).  It is now simply the
 *      activation key of the "fps" layer: a CZN_MODE_TOGGLE entry sets that
 *      layer's key unless the "layers" array declares the "fps" layer, in
 *      which case the layers entry wins.  Like every layer key it toggles:
 *      Free Mouse -> fps layer -> Free Mouse, and from any other layer it
 *      switches straight to fps.
 * --------------------------------------------------------------------- */
typedef struct {
    sc_input_descriptor key;
} sc_cfg_mode_toggle;

/* =========================================================================
 * 5.  GLOBAL SETTINGS
 *
 *     Options that apply to the whole FPS mapping session, not to any
 *     individual mapping.
 * ========================================================================= */

typedef struct {
    /*
     * Camera anchor: where the virtual camera-drag finger is placed at
     * start and after every edge recentre.  Fraction of frame size.
     */
    sc_frac_pos camera_anchor;

    /*
     * Camera sensitivity: scales raw SDL mouse deltas before they are
     * applied to the camera touch position.
     */
    float camera_sensitivity;

    /*
     * Camera radius: the virtual finger recentres when it drifts farther
     * than this from the anchor.  Expressed as a fraction of frame WIDTH
     * so the zone is a true circle on portrait devices.
     * Typical range: 0.10 – 0.40.
     */
    float camera_radius;
} sc_global_settings;

/* Sensible defaults -- used when a field is absent from the JSON */
#define SC_DEFAULT_CAMERA_ANCHOR_X    0.75f
#define SC_DEFAULT_CAMERA_ANCHOR_Y    0.50f
#define SC_DEFAULT_CAMERA_SENSITIVITY 1.0f
#define SC_DEFAULT_CAMERA_RADIUS      0.30f

/* =========================================================================
 * 6.  TYPED MAPPING LISTS
 *
 *     Each mapping type gets its own heap-allocated array so the runtime
 *     modules receive a typed pointer + count -- no casting, no void*.
 *
 *     Ownership: sc_mapping_config allocates and frees all these arrays.
 *     Callers receive const pointers and must not free them.
 * ========================================================================= */

typedef struct {
    sc_cfg_touch *items;
    size_t        count;
    size_t        capacity;  /* internal: allocated slots, not exposed    */
} sc_touch_list;

typedef struct {
    sc_cfg_drag *items;
    size_t       count;
    size_t       capacity;
} sc_drag_list;

typedef struct {
    sc_cfg_movement *items;
    size_t           count;
    size_t           capacity;
} sc_movement_list;

typedef struct {
    sc_cfg_radial_menu *items;
    size_t              count;
    size_t              capacity;
} sc_radial_menu_list;

/* =========================================================================
 * 7.  TOP-LEVEL CONFIG  (sc_mapping_config)
 *
 *     The single object produced by the loader and consumed by the runtime.
 *     Everything the mappers need lives here.
 * ========================================================================= */

/**
 * The complete, parsed, runtime-ready configuration for one FPS mapping
 * profile.
 *
 * Lifecycle:
 *   sc_mapping_config_init()     -- zero-initialise, set defaults
 *   (loader fills the fields)    -- mapping_config_json.c in a future phase
 *   sc_mapping_config_destroy()  -- free all heap-allocated arrays
 *
 * The runtime modules call sc_mapping_config_get_*() accessors (see below)
 * rather than accessing the lists directly, so internal layout changes never
 * propagate to callers.
 */
typedef struct {
    sc_global_settings  settings;

    /* Layers and their activation keys (built-ins always present) */
    sc_layer_list       layers;

    sc_touch_list       touches;       /* POINTER / TOUCH mappings         */
    sc_drag_list        drags;         /* POINTER / DRAG  mappings         */
    sc_movement_list    movements;     /* STICK   / MOVEMENT mappings      */
    sc_radial_menu_list radial_menus;  /* WHEEL   / RADIAL_MENU mappings   */

    /* POINTER / KEY_CYCLE mappings — stored as a flat array */
    struct {
        sc_cfg_key_cycle *items;
        size_t            count;
        size_t            capacity;
    } key_cycles;

    /*
     * The mode-toggle key is a singleton: there is exactly one at runtime
     * (or the hardcoded default is used).  It lives directly in the struct
     * rather than in a list.
     */
    sc_cfg_mode_toggle  mode_toggle;
    bool                mode_toggle_set;  /* false -> use compiled default */
} sc_mapping_config;

/* =========================================================================
 * 8.  PUBLIC API
 * ========================================================================= */

/**
 * Initialise an sc_mapping_config to empty state with default settings.
 * Must be called before the loader populates the struct.
 * All list pointers are set to NULL, all counts to 0.
 */
void sc_mapping_config_init(sc_mapping_config *cfg);

/**
 * Free all heap-allocated arrays inside cfg.
 * After this call cfg is in the same state as after sc_mapping_config_init.
 * Does NOT free cfg itself (the caller owns the struct).
 */
void sc_mapping_config_destroy(sc_mapping_config *cfg);

/* -------------------------------------------------------------------------
 * Accessor helpers
 *
 * Runtime modules call these instead of accessing list fields directly.
 * The returned pointer is valid until sc_mapping_config_destroy is called.
 * --------------------------------------------------------------------- */

static inline const sc_cfg_touch *
sc_mapping_config_get_touches(const sc_mapping_config *cfg,
                              size_t *out_count) {
    *out_count = cfg->touches.count;
    return cfg->touches.items;
}

static inline const sc_cfg_movement *
sc_mapping_config_get_movements(const sc_mapping_config *cfg,
                                size_t *out_count) {
    *out_count = cfg->movements.count;
    return cfg->movements.items;
}

static inline const sc_cfg_radial_menu *
sc_mapping_config_get_radial_menus(const sc_mapping_config *cfg,
                                   size_t *out_count) {
    *out_count = cfg->radial_menus.count;
    return cfg->radial_menus.items;
}

static inline const sc_cfg_key_cycle *
sc_mapping_config_get_key_cycles(const sc_mapping_config *cfg,
                                 size_t *out_count) {
    *out_count = cfg->key_cycles.count;
    return cfg->key_cycles.items;
}

static inline const sc_cfg_drag *
sc_mapping_config_get_drags(const sc_mapping_config *cfg,
                            size_t *out_count) {
    *out_count = cfg->drags.count;
    return cfg->drags.items;
}

/* =========================================================================
 * 9.  INTERNAL BUILDER API
 *     (used only by the loader, not by the runtime)
 *
 *     These functions grow the heap-allocated lists one entry at a time.
 *     They are declared here so the loader can call them without needing
 *     to know the internal layout of the lists.
 *
 *     Return false on allocation failure.
 * ========================================================================= */

bool sc_mapping_config_add_touch(sc_mapping_config  *cfg,
                                 const sc_cfg_touch *touch);

bool sc_mapping_config_add_drag(sc_mapping_config *cfg,
                                const sc_cfg_drag *drag);

bool sc_mapping_config_add_movement(sc_mapping_config     *cfg,
                                    const sc_cfg_movement *movement);

/**
 * Pick the movement mapping of one layer.
 *
 * A layer has at most ONE movement mapping: the first entry (in file order)
 * whose layer is @p layer.  Any further entries of the same layer are ignored
 * -- they are neither merged nor otherwise processed -- and a warning is
 * logged.  Entries of other layers never count.
 *
 * Returns NULL if the layer has no movement mapping.  The returned pointer
 * refers into @p cfg and is valid as long as @p cfg is.
 */
const sc_cfg_movement *
sc_mapping_config_select_layer_movement(const sc_mapping_config *cfg,
                                        sc_mapping_layer          layer);

bool sc_mapping_config_add_radial_menu(sc_mapping_config        *cfg,
                                       const sc_cfg_radial_menu *menu);

bool sc_mapping_config_add_key_cycle(sc_mapping_config      *cfg,
                                     const sc_cfg_key_cycle *cycle);

#endif /* SC_MAPPING_CONFIG_H */