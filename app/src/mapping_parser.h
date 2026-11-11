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
 * Input key string format
 * -----------------------
 *
 *   Key names follow the format used in the spec examples.  A "key" field
 *   can be:
 *     • A named key:   "Key_W", "Key_Space", "Key_F8", "Key_LeftShift", …
 *     • A mouse button: "LeftButton", "RightButton", "MiddleButton",
 *                       "Button4", "Button5"
 *
 *   Modifier combos are expressed as an object:
 *     { "input": "Key_T", "mods": ["Ctrl"] }
 *   or as a plain string with no modifiers:
 *     "Key_T"
 *
 *   The parser accepts both forms wherever an input field appears.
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
