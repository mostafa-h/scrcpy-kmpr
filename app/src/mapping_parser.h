#ifndef SC_MAPPING_PARSER_H
#define SC_MAPPING_PARSER_H

/**
 * Mapping Parser – Phase 4.2
 *
 * Loads fps_mapping.json from disk once at startup, parses every mapping
 * entry, validates the fields, and populates a sc_mapping_config with
 * the results.
 *
 * After sc_mapping_parser_load() returns the JSON file is closed and never
 * read again.  Every caller receives normal C structs from mapping_config.h.
 *
 * JSON schema overview
 * --------------------
 *
 *  {
 *    "settings": {                         // optional global overrides
 *      "camera_anchor":  { "x": 0.75, "y": 0.50 },
 *      "camera_sensitivity":  1.0,
 *      "camera_edge_margin":  0.15
 *    },
 *
 *    "mappings": [                         // array of mapping objects
 *      {
 *        "category": "CZN_POINTER",        // required — routing key
 *        "type":     "CZN_TOUCH",          // required — mechanism
 *        ... type-specific fields ...
 *      },
 *      ...
 *    ]
 *  }
 *
 * Category / type string values (the CZN_ namespace)
 * ---------------------------------------------------
 *
 *   CZN_POINTER   CZN_TOUCH         key + pos
 *                 CZN_DRAG          key + origin + clamp_w/h + sensitivity
 *
 *   CZN_STICK     CZN_MOVEMENT      key_up/down/left/right/sprint + center +
 *                                   offsets
 *                 CZN_CAMERA        (reserved, logged + skipped for now)
 *
 *   CZN_WHEEL     CZN_RADIAL_MENU   key + pos + radius + mouseSensitivity
 *
 *   CZN_SYSTEM    CZN_MODE_TOGGLE   key
 *
 *   (anything else)                 logged with category/type name, skipped
 *
 * Layers
 * ------
 *
 *   A top-level "layers" array (next to "settings" and "mappings") declares
 *   the layers and the key that activates each one:
 *
 *     "layers": [
 *       { "name": "fps",   "key": "Grave" },
 *       { "name": "drive", "key": "Alt+1" },
 *       { "name": "menu",  "key": "Ctrl+Shift+1" }
 *     ]
 *
 *   "fps" (index 0) and "drive" always exist; any other valid name
 *   ([A-Za-z0-9_-], up to 31 chars) adds a user-defined layer, up to
 *   SC_MAX_USER_LAYERS of them (mapping_config.h; 5 by default).  Names are
 *   unique: declaring a name twice replaces the first declaration.
 *   An entry replaces the layer's default key.
 *
 *   An entry may also carry  "camera": false  (default true).  A layer with
 *   the camera off does not capture the mouse: the cursor stays visible and
 *   moves normally, clicks and wheel that the layer does not map go to
 *   scrcpy as ordinary clicks and scrolling, and no camera finger is put
 *   down.  The layer's other mappings (keys, mapped clicks) work as usual.
 *   The camera settings in "settings" are global and apply only to layers
 *   whose camera is on.  A non-boolean value is ignored with a warning.
 *
 *   Every layer key is a TOGGLE, and the application is always in exactly
 *   one of two kinds of state: one layer active, or Free Mouse mode (no
 *   layer active: normal mouse and keyboard behaviour, nothing mapped).
 *   It starts in Free Mouse mode.
 *
 *     Free Mouse  + key of layer L        ->  layer L active
 *     layer L     + key of layer L        ->  Free Mouse
 *     layer L     + key of another layer M->  layer M active (directly)
 *
 *   Layer keys work in every state.  Activation keys must be keyboard keys
 *   and unique; a duplicate is dropped (the later layer loses its key) with
 *   a warning.
 *
 *   Default keys: "fps" = F8, "drive" = F2.  The classic CZN_MODE_TOGGLE
 *   entry still works: it sets the "fps" key unless "layers" declares "fps".
 *
 *   CZN_TOUCH, CZN_MOVEMENT, CZN_RADIAL_MENU and CZN_KEY_CYCLE entries accept
 *   an optional  "layer": "<name>"  (default "fps").  Only the active
 *   layer's mappings are live; each layer has at most one movement mapping.
 *   The "layers" array may appear before or after "mappings" in the file.
 *
 *   "mode" is a deprecated alias of "layer": still accepted, but it logs a
 *   deprecation warning.  If an entry has both, "layer" takes precedence.
 *
 * Input key string format
 * -----------------------
 *
 *   Key names follow the format used in the spec examples.  A "key" field
 *   can be:
 *     • A named key:   "Key_W", "Key_Space", "Key_F8", "Key_LeftShift", …
 *     • A mouse button: "LeftButton", "RightButton", "MiddleButton",
 *                       "Button4", "Button5"
 *
 *   Modifier combos ("chords": one key plus modifiers held with it) can be
 *   written three ways:
 *     { "input": "Key_T", "mods": ["Ctrl"] }       object form
 *     "Ctrl+Key_T",  "Ctrl+Shift+T",  "Alt+1"      chord string
 *     "Key_T"                                       no modifiers
 *
 *   In chord strings the modifier names are case-insensitive and the
 *   "Key_" prefix is optional ("Grave" == "Key_Grave").  Modifiers: Shift,
 *   Ctrl, Alt, Gui (also Super / Meta), and LeftX / RightX variants for one
 *   specific side; the plain name means either side.
 *
 *   The parser accepts all forms wherever an input field appears.
 *
 * Error handling
 * --------------
 *   • Missing required fields   → LOGW with entry index + field name, skip entry
 *   • Invalid coordinates       → LOGW with value, skip entry
 *   • Unknown key name          → LOGW with name, skip entry
 *   • Unknown category / type   → LOGI with string, skip entry (forward-compat)
 *   • Duplicate mappings        → LOGW comparison, still added (not fatal)
 *   • JSON parse error          → LOGE, return false
 *   • File not found            → LOGE, return false
 */

#include "common.h"

#include <stdbool.h>

#include "mapping_config.h"

/**
 * Load and parse fps_mapping.json at the given path.
 *
 * On success, fills *cfg (which must have been sc_mapping_config_init'd by
 * the caller) and returns true.  Partial configs are possible when some
 * entries are invalid — the caller receives whatever was successfully parsed.
 *
 * On fatal error (file not found, JSON syntax error) returns false.  *cfg
 * is left in whatever state it was in before the call; the caller should
 * still sc_mapping_config_destroy it.
 *
 * The JSON file is closed before this function returns regardless of outcome.
 */
bool sc_mapping_parser_load(const char        *path,
                            sc_mapping_config *cfg);

#endif /* SC_MAPPING_PARSER_H */
