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

void
sc_mapping_config_init(sc_mapping_config *cfg) {
    /* Zero everything first so pointers are NULL and counts are 0.
     * This also sets every mapping's .mode to 0 = SC_MAPPING_MODE_FPS,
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

    /*
     * Reset to init state so the struct can be safely re-initialised or
     * inspected after destroy without dangling pointers.
     */
    sc_mapping_config_init(cfg);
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
