#include "mapping_config.h"

#include <stdlib.h>
#include <string.h>

#include "util/log.h"

/* =========================================================================
 * Internal: generic growable array helper
 *
 * All four lists use the same append pattern: double capacity when full,
 * memcpy the new item in.  Wrapping it in a macro avoids four copies of
 * the same realloc logic while keeping the code readable.
 *
 * Parameters:
 *   list_ptr  -- pointer to the sc_*_list struct
 *   item_ptr  -- pointer to the item to append (copied by value)
 *   item_type -- the C type of a single item (for sizeof)
 *
 * Returns false and leaves list unchanged on allocation failure.
 * ========================================================================= */

#define SC_LIST_APPEND(list_ptr, item_ptr, item_type)                        \
    do {                                                                      \
        if ((list_ptr)->count == (list_ptr)->capacity) {                     \
            size_t new_cap = (list_ptr)->capacity == 0                       \
                             ? 4                                              \
                             : (list_ptr)->capacity * 2;                     \
            item_type *new_items = realloc((list_ptr)->items,                \
                                           new_cap * sizeof(item_type));     \
            if (!new_items) {                                                 \
                LOGE("[mapping_config] allocation failed");                  \
                return false;                                                 \
            }                                                                 \
            (list_ptr)->items    = new_items;                                \
            (list_ptr)->capacity = new_cap;                                  \
        }                                                                     \
        (list_ptr)->items[(list_ptr)->count] = *(item_ptr);                  \
        (list_ptr)->count++;                                                  \
    } while (0)

/* =========================================================================
 * sc_mapping_config_init
 * ========================================================================= */

/* Everything except the layer list: zeroed, plus the global-settings
 * defaults.  Shared by init and destroy so destroy never allocates. */
static void
config_reset_to_empty(sc_mapping_config *cfg) {
    /* Zero everything first so pointers are NULL and counts are 0.
     * This also sets every mapping's .layer to 0 = SC_MAPPING_LAYER_FPS,
     * which is the correct default for backwards compatibility. */
    memset(cfg, 0, sizeof *cfg);

    /* Apply sensible defaults for global settings */
    cfg->settings.camera_anchor.x    = SC_DEFAULT_CAMERA_ANCHOR_X;
    cfg->settings.camera_anchor.y    = SC_DEFAULT_CAMERA_ANCHOR_Y;
    cfg->settings.camera_sensitivity  = SC_DEFAULT_CAMERA_SENSITIVITY;
    cfg->settings.camera_radius       = SC_DEFAULT_CAMERA_RADIUS;

    /*
     * mode_toggle_set = false means the runtime will use the compiled-in
     * default (F8) rather than a config-supplied key.
     */
    cfg->mode_toggle_set = false;
}

void
sc_mapping_config_init(sc_mapping_config *cfg) {
    config_reset_to_empty(cfg);

    /* Built-in layers: "fps" (base) and "drive", each with its default key */
    if (!sc_layer_list_init_defaults(&cfg->layers)) {
        LOGE("[mapping_config] could not allocate the built-in layers; "
             "layer switching will not work");
    }
}

/* =========================================================================
 * sc_mapping_config_destroy
 * ========================================================================= */

void
sc_mapping_config_destroy(sc_mapping_config *cfg) {
    free(cfg->touches.items);
    free(cfg->drags.items);
    free(cfg->movements.items);
    free(cfg->radial_menus.items);
    free(cfg->key_cycles.items);
    sc_layer_list_destroy(&cfg->layers);

    /*
     * Reset to an empty state (no dangling pointers, no layers).  The struct
     * must be passed through sc_mapping_config_init() again before it is
     * used for anything else.
     */
    config_reset_to_empty(cfg);
}

/* =========================================================================
 * Builder API  (called by the loader; not by the runtime)
 * ========================================================================= */

bool
sc_mapping_config_add_touch(sc_mapping_config  *cfg,
                            const sc_cfg_touch *touch) {
    SC_LIST_APPEND(&cfg->touches, touch, sc_cfg_touch);
    return true;
}

bool
sc_mapping_config_add_drag(sc_mapping_config *cfg,
                           const sc_cfg_drag *drag) {
    SC_LIST_APPEND(&cfg->drags, drag, sc_cfg_drag);
    return true;
}

bool
sc_mapping_config_add_movement(sc_mapping_config     *cfg,
                               const sc_cfg_movement *movement) {
    SC_LIST_APPEND(&cfg->movements, movement, sc_cfg_movement);
    return true;
}

/* =========================================================================
 * Layer registry
 * ========================================================================= */

static void
layer_set_name(sc_cfg_layer *l, const char *name) {
    memset(l->name, 0, sizeof l->name);
    strncpy(l->name, name, sizeof l->name - 1);
}

bool
sc_layer_list_init_defaults(sc_layer_list *layers) {
    memset(layers, 0, sizeof *layers);

    /* Index 0: the base layer.  Its default key is the classic FPS toggle
     * (F8); a CZN_MODE_TOGGLE entry or a "layers" entry replaces it. */
    sc_cfg_layer fps;
    memset(&fps, 0, sizeof fps);
    layer_set_name(&fps, "fps");
    fps.key.type    = SC_INPUT_TYPE_KEY;
    fps.key.keycode = SC_DEFAULT_FPS_LAYER_KEYCODE;
    fps.key_set     = true;
    fps.camera      = true;

    /* Index 1: "drive", reachable with its default key until a "layers"
     * entry in the config replaces it. */
    sc_cfg_layer drive;
    memset(&drive, 0, sizeof drive);
    layer_set_name(&drive, "drive");
    drive.key.type    = SC_INPUT_TYPE_KEY;
    drive.key.keycode = SC_DEFAULT_DRIVE_LAYER_KEYCODE;
    drive.key_set     = true;
    drive.camera      = true;

    /* Append in id order; the ids are a fixed part of the format */
    sc_cfg_layer *builtin[SC_BUILTIN_LAYER_COUNT];
    builtin[SC_MAPPING_LAYER_FPS]   = &fps;
    builtin[SC_MAPPING_LAYER_DRIVE] = &drive;
    for (unsigned i = 0; i < SC_BUILTIN_LAYER_COUNT; i++) {
        if (layers->count == layers->capacity) {
            unsigned new_cap = layers->capacity ? layers->capacity * 2
                                                : SC_BUILTIN_LAYER_COUNT;
            sc_cfg_layer *items = realloc(layers->items,
                                          new_cap * sizeof *items);
            if (!items) {
                sc_layer_list_destroy(layers);
                return false;
            }
            layers->items    = items;
            layers->capacity = new_cap;
        }
        layers->items[layers->count++] = *builtin[i];
    }
    return true;
}

void
sc_layer_list_destroy(sc_layer_list *layers) {
    free(layers->items);
    memset(layers, 0, sizeof *layers);
}

int
sc_layer_list_find(const sc_layer_list *layers, const char *name) {
    for (unsigned i = 0; i < layers->count; i++) {
        if (strcmp(layers->items[i].name, name) == 0) {
            return (int) i;
        }
    }
    return -1;
}

bool
sc_layer_name_is_valid(const char *name) {
    size_t len = name ? strlen(name) : 0;
    if (len == 0 || len >= SC_LAYER_NAME_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
               || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool
sc_layer_list_define(sc_layer_list *layers, const char *name,
                     const sc_input_descriptor *key, sc_mapping_layer *out_id) {
    if (!sc_layer_name_is_valid(name)) {
        return false;
    }

    int idx = sc_layer_list_find(layers, name);
    if (idx < 0) {
        if (layers->count >= SC_MAX_LAYERS) {
            return false;
        }
        sc_cfg_layer fresh;
        memset(&fresh, 0, sizeof fresh);
        layer_set_name(&fresh, name);
        fresh.camera = true;       /* camera on unless the config says off */
        SC_LIST_APPEND(layers, &fresh, sc_cfg_layer);   /* false on OOM */
        idx = (int) layers->count - 1;
    }

    sc_cfg_layer *l = &layers->items[idx];
    l->declared = true;
    if (key) {
        l->key     = *key;
        l->key_set = true;
    } else {
        memset(&l->key, 0, sizeof l->key);
        l->key_set = false;
    }
    if (out_id) {
        *out_id = (sc_mapping_layer) idx;
    }
    return true;
}

/* =========================================================================
 * Key chords
 * ========================================================================= */

/* Bits that never take part in matching: lock keys and AltGr / Level-5. */
#define SC_IGNORED_MOD_BITS \
    (SDL_KMOD_NUM | SDL_KMOD_CAPS | SDL_KMOD_SCROLL | SDL_KMOD_MODE \
     | SDL_KMOD_LEVEL5)

/* The modifier bit a modifier KEY contributes to the state, 0 if not one. */
static SDL_Keymod
own_mod_bit(SDL_Keycode key) {
    switch (key) {
        case SDLK_LSHIFT: return SDL_KMOD_LSHIFT;
        case SDLK_RSHIFT: return SDL_KMOD_RSHIFT;
        case SDLK_LCTRL:  return SDL_KMOD_LCTRL;
        case SDLK_RCTRL:  return SDL_KMOD_RCTRL;
        case SDLK_LALT:   return SDL_KMOD_LALT;
        case SDLK_RALT:   return SDL_KMOD_RALT;
        case SDLK_LGUI:   return SDL_KMOD_LGUI;
        case SDLK_RGUI:   return SDL_KMOD_RGUI;
        default:          return 0;
    }
}

bool
sc_keymod_chord_match(SDL_Keymod required, SDL_Keycode key, SDL_Keymod mods) {
    static const SDL_Keymod groups[4][2] = {
        { SDL_KMOD_LSHIFT, SDL_KMOD_RSHIFT },
        { SDL_KMOD_LCTRL,  SDL_KMOD_RCTRL  },
        { SDL_KMOD_LALT,   SDL_KMOD_RALT   },
        { SDL_KMOD_LGUI,   SDL_KMOD_RGUI   },
    };

    mods &= (SDL_Keymod) ~SC_IGNORED_MOD_BITS;
    mods &= (SDL_Keymod) ~own_mod_bit(key);   /* the key's own modifier */

    for (int g = 0; g < 4; g++) {
        SDL_Keymod both = (SDL_Keymod) (groups[g][0] | groups[g][1]);
        SDL_Keymod req  = required & both;
        SDL_Keymod held = mods & both;

        if (req == 0) {
            if (held) {
                return false;              /* an extra modifier is down */
            }
        } else if (req == both) {
            if (!held) {
                return false;              /* generic: either side will do */
            }
        } else if ((held & req) != req) {
            return false;                  /* a specific side is required */
        }
    }
    return true;
}

bool
sc_input_chord_match(const sc_input_descriptor *in, SDL_Keycode key,
                     SDL_Keymod mods) {
    return in->type == SC_INPUT_TYPE_KEY
        && in->keycode == key
        && sc_keymod_chord_match(in->required_mods, key, mods);
}

bool
sc_input_chord_equal(const sc_input_descriptor *a,
                     const sc_input_descriptor *b) {
    if (a->type != SC_INPUT_TYPE_KEY || b->type != SC_INPUT_TYPE_KEY) {
        return false;
    }
    SDL_Keymod mask = (SDL_Keymod) ~SC_IGNORED_MOD_BITS;
    return a->keycode == b->keycode
        && (a->required_mods & mask) == (b->required_mods & mask);
}

const sc_cfg_movement *
sc_mapping_config_select_layer_movement(const sc_mapping_config *cfg,
                                        sc_mapping_layer          layer) {
    const sc_cfg_movement *first = NULL;
    size_t count = 0;

    for (size_t i = 0; i < cfg->movements.count; i++) {
        const sc_cfg_movement *m = &cfg->movements.items[i];
        if (m->layer != layer) {
            continue;                 /* belongs to another layer */
        }
        if (!first) {
            first = m;                /* the one and only that is used */
        }
        count++;
    }

    if (count > 1) {
        LOGW("[mapping_config] Multiple movement mappings found in layer \"%s\" "
             "(%zu). Only the first movement mapping will be used. "
             "Additional mappings are ignored.",
             layer < cfg->layers.count ? cfg->layers.items[layer].name : "?",
             count);
    }
    return first;
}

bool
sc_mapping_config_add_radial_menu(sc_mapping_config        *cfg,
                                  const sc_cfg_radial_menu *menu) {
    SC_LIST_APPEND(&cfg->radial_menus, menu, sc_cfg_radial_menu);
    return true;
}

bool
sc_mapping_config_add_key_cycle(sc_mapping_config      *cfg,
                                const sc_cfg_key_cycle *cycle) {
    SC_LIST_APPEND(&cfg->key_cycles, cycle, sc_cfg_key_cycle);
    return true;
}
