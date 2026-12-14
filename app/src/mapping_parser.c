#include "mapping_parser.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>

#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_mouse.h>

#include "util/log.h"

/* =========================================================================
 * §1  KEY / BUTTON NAME TABLE
 *
 * Maps the string names used in JSON to (sc_input_type, keycode/button).
 * A single flat table covers both keyboard keys and mouse buttons so the
 * lookup function is one call regardless of input type.
 * ========================================================================= */

typedef struct {
    const char    *name;
    sc_input_type  type;
    union {
        SDL_Keycode keycode;
        uint8_t     button;
        int8_t      wheel_dir;  /* SC_INPUT_TYPE_WHEEL: +1 up, -1 down */
        uint32_t    _raw;  /* ensures union is zero-initialised on partial init */
    };
} sc_key_name_entry;

/*
 * Canonical name table.  Names are case-sensitive and match the format used
 * in the spec ("Key_W", "LeftButton", …).
 *
 * Adding a new key is one new row here — nothing else changes.
 */
static const sc_key_name_entry SC_KEY_NAME_TABLE[] = {
    /* ----- Letters ---------------------------------------------------- */
    { "Key_A",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_A          } },
    { "Key_B",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_B          } },
    { "Key_C",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_C          } },
    { "Key_D",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_D          } },
    { "Key_E",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_E          } },
    { "Key_F",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_F          } },
    { "Key_G",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_G          } },
    { "Key_H",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_H          } },
    { "Key_I",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_I          } },
    { "Key_J",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_J          } },
    { "Key_K",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_K          } },
    { "Key_L",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_L          } },
    { "Key_M",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_M          } },
    { "Key_N",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_N          } },
    { "Key_O",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_O          } },
    { "Key_P",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_P          } },
    { "Key_Q",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_Q          } },
    { "Key_R",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_R          } },
    { "Key_S",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_S          } },
    { "Key_T",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_T          } },
    { "Key_U",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_U          } },
    { "Key_V",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_V          } },
    { "Key_W",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_W          } },
    { "Key_X",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_X          } },
    { "Key_Y",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_Y          } },
    { "Key_Z",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_Z          } },

    /* ----- Digits ----------------------------------------------------- */
    { "Key_0",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_0          } },
    { "Key_1",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_1          } },
    { "Key_2",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_2          } },
    { "Key_3",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_3          } },
    { "Key_4",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_4          } },
    { "Key_5",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_5          } },
    { "Key_6",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_6          } },
    { "Key_7",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_7          } },
    { "Key_8",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_8          } },
    { "Key_9",          SC_INPUT_TYPE_KEY, { .keycode = SDLK_9          } },

    /* ----- Function keys ---------------------------------------------- */
    { "Key_F1",         SC_INPUT_TYPE_KEY, { .keycode = SDLK_F1         } },
    { "Key_F2",         SC_INPUT_TYPE_KEY, { .keycode = SDLK_F2         } },
    { "Key_F3",         SC_INPUT_TYPE_KEY, { .keycode = SDLK_F3         } },
    { "Key_F4",         SC_INPUT_TYPE_KEY, { .keycode = SDLK_F4         } },
    { "Key_F5",         SC_INPUT_TYPE_KEY, { .keycode = SDLK_F5         } },
    { "Key_F6",         SC_INPUT_TYPE_KEY, { .keycode = SDLK_F6         } },
    { "Key_F7",         SC_INPUT_TYPE_KEY, { .keycode = SDLK_F7         } },
    { "Key_F8",         SC_INPUT_TYPE_KEY, { .keycode = SDLK_F8         } },
    { "Key_F9",         SC_INPUT_TYPE_KEY, { .keycode = SDLK_F9         } },
    { "Key_F10",        SC_INPUT_TYPE_KEY, { .keycode = SDLK_F10        } },
    { "Key_F11",        SC_INPUT_TYPE_KEY, { .keycode = SDLK_F11        } },
    { "Key_F12",        SC_INPUT_TYPE_KEY, { .keycode = SDLK_F12        } },

    /* ----- Arrow keys ------------------------------------------------- */
    { "Key_Up",         SC_INPUT_TYPE_KEY, { .keycode = SDLK_UP         } },
    { "Key_Down",       SC_INPUT_TYPE_KEY, { .keycode = SDLK_DOWN       } },
    { "Key_Left",       SC_INPUT_TYPE_KEY, { .keycode = SDLK_LEFT       } },
    { "Key_Right",      SC_INPUT_TYPE_KEY, { .keycode = SDLK_RIGHT      } },

    /* ----- Modifier keys ---------------------------------------------- */
    { "Key_LeftShift",  SC_INPUT_TYPE_KEY, { .keycode = SDLK_LSHIFT     } },
    { "Key_RightShift", SC_INPUT_TYPE_KEY, { .keycode = SDLK_RSHIFT     } },
    { "Key_LeftCtrl",   SC_INPUT_TYPE_KEY, { .keycode = SDLK_LCTRL      } },
    { "Key_RightCtrl",  SC_INPUT_TYPE_KEY, { .keycode = SDLK_RCTRL      } },
    { "Key_LeftAlt",    SC_INPUT_TYPE_KEY, { .keycode = SDLK_LALT       } },
    { "Key_RightAlt",   SC_INPUT_TYPE_KEY, { .keycode = SDLK_RALT       } },

    /* ----- Common keys ------------------------------------------------ */
    { "Key_Space",      SC_INPUT_TYPE_KEY, { .keycode = SDLK_SPACE      } },
    { "Key_Tab",        SC_INPUT_TYPE_KEY, { .keycode = SDLK_TAB          } },
    { "Key_Escape",     SC_INPUT_TYPE_KEY, { .keycode = SDLK_ESCAPE       } },
    { "Key_Alt",        SC_INPUT_TYPE_KEY, { .keycode = SDLK_LALT         } },
    { "Key_BracketRight", SC_INPUT_TYPE_KEY, { .keycode = SDLK_RIGHTBRACKET } },
    { "Key_Slash",      SC_INPUT_TYPE_KEY, { .keycode = SDLK_SLASH        } },
    { "Key_Enter",      SC_INPUT_TYPE_KEY, { .keycode = SDLK_RETURN     } },
    { "Key_Backspace",  SC_INPUT_TYPE_KEY, { .keycode = SDLK_BACKSPACE  } },
    { "Key_Delete",     SC_INPUT_TYPE_KEY, { .keycode = SDLK_DELETE     } },
    { "Key_Insert",     SC_INPUT_TYPE_KEY, { .keycode = SDLK_INSERT     } },
    { "Key_Home",       SC_INPUT_TYPE_KEY, { .keycode = SDLK_HOME       } },
    { "Key_End",        SC_INPUT_TYPE_KEY, { .keycode = SDLK_END        } },
    { "Key_PageUp",     SC_INPUT_TYPE_KEY, { .keycode = SDLK_PAGEUP     } },
    { "Key_PageDown",   SC_INPUT_TYPE_KEY, { .keycode = SDLK_PAGEDOWN   } },
    { "Key_CapsLock",   SC_INPUT_TYPE_KEY, { .keycode = SDLK_CAPSLOCK   } },
    { "Key_Grave",      SC_INPUT_TYPE_KEY, { .keycode = SDLK_GRAVE      } },

    /* ----- Mouse buttons ---------------------------------------------- */
    /* Mouse wheel ticks -- only meaningful for CZN_TOUCH (tap at pos) */
    { "WheelUp",      SC_INPUT_TYPE_WHEEL,        { .wheel_dir =  1 } },
    { "WheelDown",    SC_INPUT_TYPE_WHEEL,        { .wheel_dir = -1 } },
    { "LeftButton",   SC_INPUT_TYPE_MOUSE_BUTTON, { .button = SDL_BUTTON_LEFT   } },
    { "RightButton",  SC_INPUT_TYPE_MOUSE_BUTTON, { .button = SDL_BUTTON_RIGHT  } },
    { "MiddleButton", SC_INPUT_TYPE_MOUSE_BUTTON, { .button = SDL_BUTTON_MIDDLE } },
    { "Button4",      SC_INPUT_TYPE_MOUSE_BUTTON, { .button = 4                 } },
    { "Button5",        SC_INPUT_TYPE_MOUSE_BUTTON, { .button = 5  } },
    { "Button6",        SC_INPUT_TYPE_MOUSE_BUTTON, { .button = 6  } },
    { "Button7",        SC_INPUT_TYPE_MOUSE_BUTTON, { .button = 7  } },
    { "Button8",        SC_INPUT_TYPE_MOUSE_BUTTON, { .button = 8  } },
    { "Button9",        SC_INPUT_TYPE_MOUSE_BUTTON, { .button = 9  } },
    { "ExtraButton1",   SC_INPUT_TYPE_MOUSE_BUTTON, { .button = 6  } },
    { "ExtraButton2",   SC_INPUT_TYPE_MOUSE_BUTTON, { .button = 7  } },
    { "ExtraButton21",  SC_INPUT_TYPE_MOUSE_BUTTON, { .button = 21 } },
};

#define SC_KEY_NAME_COUNT \
    (sizeof SC_KEY_NAME_TABLE / sizeof SC_KEY_NAME_TABLE[0])

/* Modifier name → SDL_Keymod bitmask */
typedef struct { const char *name; SDL_Keymod mod; } sc_mod_name_entry;
static const sc_mod_name_entry SC_MOD_NAME_TABLE[] = {
    { "Shift",      SDL_KMOD_SHIFT  },
    { "LeftShift",  SDL_KMOD_LSHIFT },
    { "RightShift", SDL_KMOD_RSHIFT },
    { "Ctrl",       SDL_KMOD_CTRL   },
    { "LeftCtrl",   SDL_KMOD_LCTRL  },
    { "RightCtrl",  SDL_KMOD_RCTRL  },
    { "Alt",        SDL_KMOD_ALT    },
    { "LeftAlt",    SDL_KMOD_LALT   },
    { "RightAlt",   SDL_KMOD_RALT   },
    { "Gui",        SDL_KMOD_GUI    },   /* Windows / Command / Super key */
    { "LeftGui",    SDL_KMOD_LGUI   },
    { "RightGui",   SDL_KMOD_RGUI   },
    { "Super",      SDL_KMOD_GUI    },
    { "Meta",       SDL_KMOD_GUI    },
};
#define SC_MOD_NAME_COUNT \
    (sizeof SC_MOD_NAME_TABLE / sizeof SC_MOD_NAME_TABLE[0])

/* =========================================================================
 * §2  INTERNAL LOOKUP HELPERS
 * ========================================================================= */

/*
 * Resolve a key name string to an sc_input_descriptor.
 * Returns false and logs a warning if the name is not in the table.
 */
static bool
parse_key_name(const char *name, sc_input_descriptor *out) {
    for (size_t i = 0; i < SC_KEY_NAME_COUNT; i++) {
        if (strcmp(SC_KEY_NAME_TABLE[i].name, name) == 0) {
            const sc_key_name_entry *e = &SC_KEY_NAME_TABLE[i];
            out->type = e->type;
            if (e->type == SC_INPUT_TYPE_KEY) {
                out->keycode = e->keycode;
            } else if (e->type == SC_INPUT_TYPE_WHEEL) {
                out->wheel_dir = e->wheel_dir;
            } else {
                out->button = e->button;
            }
            out->required_mods  = 0;
            out->forbidden_mods = 0;
            return true;
        }
    }
    LOGW("[mapping_parser] unknown key name: \"%s\"", name);
    return false;
}

/*
 * Resolve a modifier name string to an SDL_Keymod bit.
 * Returns 0 (no modifier) and logs a warning if not found.
 */
static bool
lookup_mod_name(const char *name, bool ci, SDL_Keymod *out);

static SDL_Keymod
parse_mod_name(const char *name) {
    SDL_Keymod m = 0;
    if (lookup_mod_name(name, false, &m)) {
        return m;
    }
    LOGW("[mapping_parser] unknown modifier name: \"%s\"", name);
    return 0;
}

/* Quiet modifier lookup; @p ci = ignore case (used for chord strings). */
static bool
lookup_mod_name(const char *name, bool ci, SDL_Keymod *out) {
    for (size_t i = 0; i < SC_MOD_NAME_COUNT; i++) {
        const char *n = SC_MOD_NAME_TABLE[i].name;
        if (ci ? SDL_strcasecmp(n, name) == 0 : strcmp(n, name) == 0) {
            *out = SC_MOD_NAME_TABLE[i].mod;
            return true;
        }
    }
    return false;
}

/*
 * Relaxed key lookup used for chord strings and bare names: besides the
 * canonical "Key_W" it accepts "W", "Grave", "1" (the "Key_" prefix is
 * optional) in any letter case.  Canonical names are tried first.
 */
static bool
lookup_key_relaxed(const char *name, sc_input_descriptor *out) {
    char prefixed[96];
    if (strlen(name) + 5 >= sizeof prefixed) {
        return false;
    }
    snprintf(prefixed, sizeof prefixed, "Key_%s", name);

    for (int pass = 0; pass < 2; pass++) {
        const char *want = pass == 0 ? name : prefixed;
        for (size_t i = 0; i < SC_KEY_NAME_COUNT; i++) {
            if (SDL_strcasecmp(SC_KEY_NAME_TABLE[i].name, want) == 0) {
                return parse_key_name(SC_KEY_NAME_TABLE[i].name, out);
            }
        }
    }
    return false;
}

static char *
trim_ws(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = '\0';
    return s;
}

/*
 * Parse a key chord string such as "Alt+1", "Ctrl+Shift+Key_1" or
 * "Ctrl + Alt + Grave":  zero or more modifier names, then exactly one key,
 * separated by '+'.  The modifiers become required_mods; modifier names are
 * matched case-insensitively.  Returns false (and logs why) on any unknown
 * token.  A chord is one key plus held modifiers -- not several plain keys.
 */
static bool
parse_key_chord_string(const char *s, sc_input_descriptor *out) {
    char buf[96];
    if (strlen(s) >= sizeof buf) {
        LOGW("[mapping_parser] key chord too long: \"%s\"", s);
        return false;
    }
    strcpy(buf, s);

    SDL_Keymod mods = 0;
    char *p = buf;
    char *plus;
    /* Every token before the LAST '+'-separated one must be a modifier.
     * A '+' with nothing before it is left in place (it ends the loop). */
    while ((plus = strchr(p, '+')) != NULL && plus != p) {
        *plus = '\0';
        char *tok = trim_ws(p);
        SDL_Keymod m = 0;
        if (!lookup_mod_name(tok, true, &m)) {
            LOGW("[mapping_parser] unknown modifier \"%s\" in key chord "
                 "\"%s\"", tok, s);
            return false;
        }
        mods |= m;
        p = plus + 1;
    }

    char *keytok = trim_ws(p);
    if (!*keytok || !lookup_key_relaxed(keytok, out)) {
        LOGW("[mapping_parser] unknown key \"%s\" in key chord \"%s\"",
             keytok, s);
        return false;
    }
    out->required_mods |= mods;
    return true;
}

/*
 * A key given as a plain string: canonical name ("Key_W"), a bare name
 * ("Grave"), or a chord ("Alt+1").  Plain canonical names behave exactly as
 * they always did.
 */
static bool
parse_key_string(const char *s, sc_input_descriptor *out) {
    if (strchr(s, '+') && strlen(s) > 1) {
        return parse_key_chord_string(s, out);
    }
    for (size_t i = 0; i < SC_KEY_NAME_COUNT; i++) {   /* canonical first */
        if (strcmp(SC_KEY_NAME_TABLE[i].name, s) == 0) {
            return parse_key_name(s, out);
        }
    }
    if (lookup_key_relaxed(s, out)) {
        return true;
    }
    LOGW("[mapping_parser] unknown key name: \"%s\"", s);
    return false;
}

/*
 * Parse an input field from a cJSON value.
 *
 * Accepts these forms:
 *   String:  "Key_W"                        (also "W", "Grave")
 *   Chord:   "Alt+1", "Ctrl+Shift+Key_1"    modifiers + one key
 *   Object:  { "input": "Key_W", "mods": ["Ctrl", "Shift"] }
 *
 * Returns false if the key name is invalid.
 */
static bool
parse_input(const cJSON *val, const char *field_name, int entry_idx,
            sc_input_descriptor *out) {
    if (cJSON_IsString(val)) {
        /* String form: plain name or "Mod+Key" chord */
        out->required_mods  = 0;
        out->forbidden_mods = 0;
        if (!parse_key_string(val->valuestring, out)) {
            LOGW("[mapping_parser] entry %d: invalid key name in \"%s\"",
                 entry_idx, field_name);
            return false;
        }
        return true;
    }

    if (cJSON_IsObject(val)) {
        const cJSON *input_str = cJSON_GetObjectItemCaseSensitive(val, "input");
        if (!cJSON_IsString(input_str)) {
            LOGW("[mapping_parser] entry %d: \"%s\" object missing \"input\" string",
                 entry_idx, field_name);
            return false;
        }
        if (!parse_key_name(input_str->valuestring, out)) {
            LOGW("[mapping_parser] entry %d: invalid key name in \"%s\".input",
                 entry_idx, field_name);
            return false;
        }

        /* Optional "mods" array */
        const cJSON *mods_arr = cJSON_GetObjectItemCaseSensitive(val, "mods");
        if (mods_arr && cJSON_IsArray(mods_arr)) {
            const cJSON *mod_item;
            cJSON_ArrayForEach(mod_item, mods_arr) {
                if (cJSON_IsString(mod_item)) {
                    out->required_mods |= parse_mod_name(mod_item->valuestring);
                }
            }
        }
        return true;
    }

    LOGW("[mapping_parser] entry %d: \"%s\" must be a string or object",
         entry_idx, field_name);
    return false;
}

/*
 * Parse a { "x": ..., "y": ... } position object.
 * Both values must be in (0.0, 1.0].
 */
static bool
parse_pos(const cJSON *obj, const char *field_name, int entry_idx,
          sc_frac_pos *out) {
    if (!cJSON_IsObject(obj)) {
        LOGW("[mapping_parser] entry %d: \"%s\" must be an object",
             entry_idx, field_name);
        return false;
    }

    const cJSON *jx = cJSON_GetObjectItemCaseSensitive(obj, "x");
    const cJSON *jy = cJSON_GetObjectItemCaseSensitive(obj, "y");

    if (!cJSON_IsNumber(jx) || !cJSON_IsNumber(jy)) {
        LOGW("[mapping_parser] entry %d: \"%s\" requires numeric x and y",
             entry_idx, field_name);
        return false;
    }

    float x = (float) jx->valuedouble;
    float y = (float) jy->valuedouble;

    if (x < 0.0f || x > 1.0f || y < 0.0f || y > 1.0f) {
        LOGW("[mapping_parser] entry %d: \"%s\" coordinates out of range "
             "(x=%.4f y=%.4f); must be in [0.0, 1.0]",
             entry_idx, field_name, (double) x, (double) y);
        return false;
    }

    out->x = x;
    out->y = y;
    return true;
}

/*
 * Parse a required numeric field from a JSON object.
 * min/max are inclusive bounds; pass -FLT_MAX / FLT_MAX for unconstrained.
 */
static bool
parse_float(const cJSON *obj, const char *field, int entry_idx,
            float min, float max, float *out) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, field);
    if (!cJSON_IsNumber(item)) {
        LOGW("[mapping_parser] entry %d: missing required numeric field \"%s\"",
             entry_idx, field);
        return false;
    }
    float v = (float) item->valuedouble;
    if (v < min || v > max) {
        LOGW("[mapping_parser] entry %d: field \"%s\" value %.4f out of range "
             "[%.4f, %.4f]",
             entry_idx, field, (double) v, (double) min, (double) max);
        return false;
    }
    *out = v;
    return true;
}


/* =========================================================================
 * §3  DUPLICATE DETECTION
 *
 * We check for duplicate (input, pos) pairs within the same mapping type AND
 * the same layer: only one layer is live at a time, so binding the same key
 * in different layers is the whole point of layers, not a mistake.
 * Duplicates are warned about but not dropped — the warning is enough to
 * help users notice accidental copy-paste errors in their config.
 * ========================================================================= */

static void
warn_duplicate_touch(const sc_mapping_config *cfg,
                     const sc_cfg_touch *candidate) {
    size_t count;
    const sc_cfg_touch *existing =
        sc_mapping_config_get_touches(cfg, &count);
    for (size_t i = 0; i < count; i++) {
        if (existing[i].layer == candidate->layer
                && existing[i].input.type == candidate->input.type) {
            bool same_key =
                (candidate->input.type == SC_INPUT_TYPE_KEY &&
                 existing[i].input.keycode == candidate->input.keycode) ||
                (candidate->input.type == SC_INPUT_TYPE_MOUSE_BUTTON &&
                 existing[i].input.button == candidate->input.button) ||
                (candidate->input.type == SC_INPUT_TYPE_WHEEL &&
                 existing[i].input.wheel_dir == candidate->input.wheel_dir);
            if (same_key &&
                existing[i].input.required_mods == candidate->input.required_mods) {
                LOGW("[mapping_parser] duplicate CZN_TOUCH: same input already "
                     "mapped to (%.4f, %.4f), new entry maps to (%.4f, %.4f)",
                     (double) existing[i].pos.x,
                     (double) existing[i].pos.y,
                     (double) candidate->pos.x,
                     (double) candidate->pos.y);
            }
        }
    }
}

static void
warn_duplicate_radial_menu(const sc_mapping_config *cfg,
                           const sc_cfg_radial_menu *candidate) {
    size_t count;
    const sc_cfg_radial_menu *existing =
        sc_mapping_config_get_radial_menus(cfg, &count);
    for (size_t i = 0; i < count; i++) {
        bool same_key =
            (candidate->activation.type == existing[i].activation.type) &&
            (candidate->activation.type == SC_INPUT_TYPE_KEY
             ? existing[i].activation.keycode == candidate->activation.keycode
             : existing[i].activation.button  == candidate->activation.button);
        if (same_key && existing[i].layer == candidate->layer) {
            LOGW("[mapping_parser] duplicate CZN_RADIAL_MENU: same activation "
                 "key already bound to center (%.4f, %.4f)",
                 (double) existing[i].center.x,
                 (double) existing[i].center.y);
        }
    }
}

/* =========================================================================
 * §4  PER-CATEGORY / PER-TYPE PARSERS
 * ========================================================================= */

/* ---- 4a.  CZN_POINTER / CZN_TOUCH ----------------------------------- */

/*
 * parse_layer_value -- resolve a layer NAME to a layer id.
 *
 * Names come from the layer list: the built-ins "fps" and "drive" plus any
 * layer declared in the "layers" array (which is parsed before the
 * mappings, so declaration order in the file does not matter).
 *
 * @p prop is the JSON property the value came from ("layer" or the
 * deprecated "mode"); it is used only for log messages.
 *
 * Invalid values (not a string / unknown name) log a warning and fall back
 * to FPS so configs written for future versions remain loadable.
 */
static sc_mapping_layer
parse_layer_value(const sc_mapping_config *cfg, const cJSON *jv,
                  const char *prop, int idx) {
    if (!cJSON_IsString(jv)) {
        LOGW("[mapping_parser] entry %d: \"%s\" must be a string; "
             "using default \"fps\"", idx, prop);
        return SC_MAPPING_LAYER_FPS;
    }

    int id = sc_layer_list_find(&cfg->layers, jv->valuestring);
    if (id >= 0) {
        return (sc_mapping_layer) id;
    }

    char valid[256] = "";
    for (unsigned i = 0; i < cfg->layers.count; i++) {
        size_t used = strlen(valid);
        snprintf(valid + used, sizeof valid - used, "%s\"%s\"",
                 i ? ", " : "", cfg->layers.items[i].name);
    }
    LOGW("[mapping_parser] entry %d: unknown layer \"%s\" in \"%s\"; "
         "defined layers are %s -- using default \"fps\"",
         idx, jv->valuestring, prop, valid);
    return SC_MAPPING_LAYER_FPS;
}

/*
 * parse_layer -- read the layer a mapping object belongs to.
 *
 *   "layer": "<name>"            preferred
 *   "mode":  "<name>"            DEPRECATED alias, still accepted
 *
 * Precedence and compatibility:
 *   - only "layer"            -> used
 *   - only "mode"             -> used, plus a deprecation warning
 *   - both                    -> "layer" wins, "mode" is ignored (warning)
 *   - neither                 -> FPS (the default)
 * An invalid "layer" value falls back to FPS; it does NOT fall back to
 * "mode", because "layer" takes precedence whenever it is present.
 */
static sc_mapping_layer
parse_layer(const sc_mapping_config *cfg, const cJSON *jobj, int idx) {
    const cJSON *jlayer = cJSON_GetObjectItemCaseSensitive(jobj, "layer");
    const cJSON *jmode  = cJSON_GetObjectItemCaseSensitive(jobj, "mode");

    if (jmode) {
        if (jlayer) {
            LOGW("[mapping_parser] entry %d: both \"layer\" and the "
                 "deprecated \"mode\" are set; \"layer\" takes precedence "
                 "and \"mode\" is ignored -- please remove \"mode\"", idx);
        } else {
            LOGW("[mapping_parser] entry %d: \"mode\" is deprecated and will "
                 "be removed in a future version; please migrate to "
                 "\"layer\" (e.g. \"layer\": \"drive\")", idx);
        }
    }

    if (jlayer) {
        return parse_layer_value(cfg, jlayer, "layer", idx);
    }
    if (jmode) {
        return parse_layer_value(cfg, jmode, "mode", idx);
    }
    return SC_MAPPING_LAYER_FPS;   /* field absent -- default */
}

/*
 * parse_layers -- the optional top-level "layers" array.
 *
 *   "layers": [ { "name": "fps",   "key": "Key_Grave" },
 *               { "name": "drive", "key": "Alt+Key_1" } ]
 *
 * Each entry declares (or reconfigures) one layer: its name and its
 * activation key.  "key" takes any form parse_input() accepts, so chords
 * work ("Ctrl+Shift+1" or { "input": "Key_1", "mods": ["Ctrl"] }).  It must
 * be a keyboard key.  An entry for "fps" or "drive" replaces that built-in's
 * default; any other valid name adds a layer (up to SC_MAX_USER_LAYERS).
 *
 * A layer without a "key" is allowed but cannot be activated (it logs a
 * warning).  An entry may also carry "camera": false (see mapping_config.h).
 */
static void
parse_layers(const cJSON *jlayers, sc_mapping_config *cfg) {
    if (!cJSON_IsArray(jlayers)) {
        LOGW("[mapping_parser] \"layers\" must be an array -- ignored");
        return;
    }

    int idx = 0;
    const cJSON *je;
    cJSON_ArrayForEach(je, jlayers) {
        int i = idx++;
        if (!cJSON_IsObject(je)) {
            LOGW("[mapping_parser] layers[%d]: not an object -- skipped", i);
            continue;
        }
        const cJSON *jname = cJSON_GetObjectItemCaseSensitive(je, "name");
        if (!cJSON_IsString(jname)
                || !sc_layer_name_is_valid(jname->valuestring)) {
            LOGW("[mapping_parser] layers[%d]: \"name\" is required and must "
                 "be 1-%d characters of [A-Za-z0-9_-] -- skipped",
                 i, SC_LAYER_NAME_MAX - 1);
            continue;
        }
        const char *name = jname->valuestring;

        sc_input_descriptor key;
        memset(&key, 0, sizeof key);
        bool have_key = false;

        const cJSON *jkey = cJSON_GetObjectItemCaseSensitive(je, "key");
        if (jkey) {
            if (!parse_input(jkey, "key", i, &key)) {
                LOGW("[mapping_parser] layers[%d] (\"%s\"): invalid \"key\" "
                     "-- the layer will have no activation key", i, name);
            } else if (key.type != SC_INPUT_TYPE_KEY) {
                LOGW("[mapping_parser] layers[%d] (\"%s\"): the activation "
                     "key must be a keyboard key, not a mouse input -- the "
                     "layer will have no activation key", i, name);
            } else {
                have_key = true;
            }
        }

        /* Optional "camera": false turns mouse look off for this layer.
         * Anything but a JSON boolean is ignored with a warning. */
        bool camera = true;
        const cJSON *jcam = cJSON_GetObjectItemCaseSensitive(je, "camera");
        if (jcam) {
            if (cJSON_IsBool(jcam)) {
                camera = cJSON_IsTrue(jcam);
            } else {
                LOGW("[mapping_parser] layers[%d] (\"%s\"): \"camera\" must "
                     "be true or false -- ignored, the camera stays on",
                     i, name);
            }
        }

        /* Was this layer already declared by an earlier entry of this
         * array?  (A built-in that is merely being configured for the first
         * time has not been declared yet.) */
        int prev = sc_layer_list_find(&cfg->layers, name);
        bool redeclared = prev >= 0 && cfg->layers.items[prev].declared;

        sc_mapping_layer id;
        if (!sc_layer_list_define(&cfg->layers, name,
                                  have_key ? &key : NULL, &id)) {
            LOGW("[mapping_parser] layers[%d] (\"%s\"): cannot add layer: "
                 "at most %u user-defined layers are supported in addition "
                 "to the built-in \"fps\" and \"drive\" -- skipped",
                 i, name, (unsigned) SC_MAX_USER_LAYERS);
            continue;
        }
        /* A re-declaration replaces the earlier one completely, so an
         * omitted "camera" means "on" again, not "whatever it was". */
        cfg->layers.items[id].camera = camera;

        if (redeclared) {
            LOGW("[mapping_parser] layers[%d]: layer \"%s\" is declared more "
                 "than once; the later declaration replaces the earlier", i,
                 name);
        }
        if (!have_key) {
            LOGW("[mapping_parser] layers[%d]: layer \"%s\" has no activation "
                 "key and cannot be switched to", i, name);
        }
    }
}

/*
 * validate_layer_keys -- run once everything is parsed.
 *
 * 1. The base layer's key.  Historically the FPS on/off key was configured
 *    with a CZN_MODE_TOGGLE entry (default F8).  That key is now simply the
 *    activation key of the "fps" layer: unless a "layers" entry declares the
 *    "fps" layer, a CZN_MODE_TOGGLE entry sets its key, and without one it
 *    stays at the built-in default.  If a "layers" entry declares "fps" it
 *    wins and CZN_MODE_TOGGLE is ignored (with a warning).
 *
 * 2. Activation keys must be unique: if two layers use the same chord the
 *    later one loses its key (with a warning) rather than silently shadowing
 *    the earlier.
 */
static void
validate_layer_keys(sc_mapping_config *cfg) {
    sc_layer_list *L = &cfg->layers;
    if (L->count <= SC_MAPPING_LAYER_FPS) {
        return;   /* no layer table (allocation failed): nothing to resolve */
    }

    if (cfg->mode_toggle_set) {
        if (L->items[SC_MAPPING_LAYER_FPS].declared) {
            LOGW("[mapping_parser] CZN_MODE_TOGGLE is ignored: the \"fps\" "
                 "layer declares its own key in \"layers\"");
        } else if (cfg->mode_toggle.key.type == SC_INPUT_TYPE_KEY) {
            L->items[SC_MAPPING_LAYER_FPS].key     = cfg->mode_toggle.key;
            L->items[SC_MAPPING_LAYER_FPS].key_set = true;
        } else {
            LOGW("[mapping_parser] CZN_MODE_TOGGLE must be a keyboard key; "
                 "the \"fps\" layer keeps its default key");
        }
    }

    for (unsigned i = 0; i < L->count; i++) {
        if (!L->items[i].key_set) {
            continue;
        }
        for (unsigned j = 0; j < i; j++) {
            if (L->items[j].key_set
                    && sc_input_chord_equal(&L->items[i].key,
                                            &L->items[j].key)) {
                LOGW("[mapping_parser] layer \"%s\" uses the same key as "
                     "layer \"%s\"; activation keys must be unique -- "
                     "\"%s\" has no activation key", L->items[i].name,
                     L->items[j].name, L->items[i].name);
                L->items[i].key_set = false;
                break;
            }
        }
    }
}

static bool
parse_czn_touch(const cJSON *jobj, int idx, sc_mapping_config *cfg) {
    sc_cfg_touch t;
    memset(&t, 0, sizeof t);

    const cJSON *jkey = cJSON_GetObjectItemCaseSensitive(jobj, "key");
    if (!jkey) {
        LOGW("[mapping_parser] entry %d (CZN_TOUCH): missing required \"key\"",
             idx);
        return false;
    }
    if (!parse_input(jkey, "key", idx, &t.input)) {
        return false;
    }

    const cJSON *jpos = cJSON_GetObjectItemCaseSensitive(jobj, "pos");
    if (!jpos) {
        LOGW("[mapping_parser] entry %d (CZN_TOUCH): missing required \"pos\"",
             idx);
        return false;
    }
    if (!parse_pos(jpos, "pos", idx, &t.pos)) {
        return false;
    }

    /* Optional: "freeCursor" — "enter", "exit", or absent (= none) */
    t.free_cursor = SC_FREE_CURSOR_NONE;
    const cJSON *jfc = cJSON_GetObjectItemCaseSensitive(jobj, "freeCursor");
    if (jfc) {
        if (!cJSON_IsString(jfc)) {
            LOGW("[mapping_parser] entry %d (CZN_TOUCH): "
                 "\"freeCursor\" must be a string (\"enter\" or \"exit\"); "
                 "ignoring field", idx);
        } else if (strcmp(jfc->valuestring, "enter") == 0) {
            t.free_cursor = SC_FREE_CURSOR_ENTER;
        } else if (strcmp(jfc->valuestring, "exit") == 0) {
            t.free_cursor = SC_FREE_CURSOR_EXIT;
        } else {
            LOGW("[mapping_parser] entry %d (CZN_TOUCH): "
                 "unknown \"freeCursor\" value \"%s\"; "
                 "expected \"enter\" or \"exit\"",
                 idx, jfc->valuestring);
        }
    }

    t.layer = parse_layer(cfg, jobj, idx);

    warn_duplicate_touch(cfg, &t);
    return sc_mapping_config_add_touch(cfg, &t);
}

/* ---- 4b.  CZN_STICK / CZN_MOVEMENT ---------------------------------- */

static bool
parse_czn_movement(const cJSON *jobj, int idx, sc_mapping_config *cfg) {
    sc_cfg_movement m;
    memset(&m, 0, sizeof m);

    /* Direction keys */
    struct { const char *field; sc_input_descriptor *desc; } dir_keys[] = {
        { "key_up",     &m.key_up     },
        { "key_down",   &m.key_down   },
        { "key_left",   &m.key_left   },
        { "key_right",  &m.key_right  },
        { "key_sprint", &m.key_sprint },
    };
    for (size_t i = 0; i < sizeof dir_keys / sizeof dir_keys[0]; i++) {
        const cJSON *jk = cJSON_GetObjectItemCaseSensitive(jobj,
                                                           dir_keys[i].field);
        if (!jk) {
            LOGW("[mapping_parser] entry %d (CZN_MOVEMENT): missing required "
                 "\"%s\"", idx, dir_keys[i].field);
            return false;
        }
        if (!parse_input(jk, dir_keys[i].field, idx, dir_keys[i].desc)) {
            return false;
        }
    }

    /* Joystick centre */
    const cJSON *jcenter = cJSON_GetObjectItemCaseSensitive(jobj, "center");
    if (!jcenter) {
        LOGW("[mapping_parser] entry %d (CZN_MOVEMENT): missing required "
             "\"center\"", idx);
        return false;
    }
    if (!parse_pos(jcenter, "center", idx, &m.center)) {
        return false;
    }

    /*
     * Per-direction offsets (fractions of the frame).  Optional: when a field
     * is absent the built-in default is used, so a missing offset no longer
     * rejects the entry (which silently moved the joystick to the default
     * centre as well).  A present-but-invalid value is still an error.
     */
    m.offset_up     = 0.09553f;   /* = SC_MOVE_DEFAULT_OFFSET_UP     */
    m.offset_down   = 0.11030f;   /* = SC_MOVE_DEFAULT_OFFSET_DOWN   */
    m.offset_left   = 0.04824f;   /* = SC_MOVE_DEFAULT_OFFSET_LEFT   */
    m.offset_right  = 0.04822f;   /* = SC_MOVE_DEFAULT_OFFSET_RIGHT  */
    m.offset_sprint = 0.179f;     /* = SC_MOVE_DEFAULT_OFFSET_SPRINT */
    struct { const char *field; float *val; } offsets[] = {
        { "offset_up",     &m.offset_up     },
        { "offset_down",   &m.offset_down   },
        { "offset_left",   &m.offset_left   },
        { "offset_right",  &m.offset_right  },
        { "offset_sprint", &m.offset_sprint },
    };
    for (size_t i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
        if (!cJSON_GetObjectItemCaseSensitive(jobj, offsets[i].field)) {
            continue;
        }
        if (!parse_float(jobj, offsets[i].field, idx,
                         0.0f, 1.0f, offsets[i].val)) {
            return false;
        }
    }

    /*
     * Every parsed movement entry is stored as-is.  Which one is USED is
     * decided per layer by sc_mapping_config_select_layer_movement(): the
     * first entry of each layer wins and extras are ignored with a warning.
     */
    m.layer = parse_layer(cfg, jobj, idx);
    return sc_mapping_config_add_movement(cfg, &m);
}

/* ---- 4c.  CZN_WHEEL / CZN_RADIAL_MENU ------------------------------- */

static bool
parse_czn_radial_menu(const cJSON *jobj, int idx, sc_mapping_config *cfg) {
    sc_cfg_radial_menu rm;
    memset(&rm, 0, sizeof rm);
    rm.mouse_sensitivity = 1.0f;  /* default if not specified */

    const cJSON *jkey = cJSON_GetObjectItemCaseSensitive(jobj, "key");
    if (!jkey) {
        LOGW("[mapping_parser] entry %d (CZN_RADIAL_MENU): missing required "
             "\"key\"", idx);
        return false;
    }
    if (!parse_input(jkey, "key", idx, &rm.activation)) {
        return false;
    }

    const cJSON *jpos = cJSON_GetObjectItemCaseSensitive(jobj, "pos");
    if (!jpos) {
        LOGW("[mapping_parser] entry %d (CZN_RADIAL_MENU): missing required "
             "\"pos\"", idx);
        return false;
    }
    if (!parse_pos(jpos, "pos", idx, &rm.center)) {
        return false;
    }

    if (!parse_float(jobj, "radius", idx, 0.001f, 1.0f, &rm.touch_radius)) {
        return false;
    }

    /* mouseSensitivity is optional — keep default of 1.0 if absent */
    const cJSON *jms = cJSON_GetObjectItemCaseSensitive(jobj, "mouseSensitivity");
    if (jms) {
        if (!cJSON_IsNumber(jms)) {
            LOGW("[mapping_parser] entry %d (CZN_RADIAL_MENU): "
                 "\"mouseSensitivity\" must be a number, using default 1.0",
                 idx);
        } else {
            float ms = (float) jms->valuedouble;
            if (ms <= 0.0f) {
                LOGW("[mapping_parser] entry %d (CZN_RADIAL_MENU): "
                     "\"mouseSensitivity\" must be positive (got %.4f), "
                     "using default 1.0", idx, (double) ms);
            } else {
                rm.mouse_sensitivity = ms;
            }
        }
    }

    rm.layer = parse_layer(cfg, jobj, idx);

    warn_duplicate_radial_menu(cfg, &rm);
    return sc_mapping_config_add_radial_menu(cfg, &rm);
}

/* ---- 4d.  CZN_SYSTEM / CZN_MODE_TOGGLE ------------------------------ */

static bool
parse_czn_mode_toggle(const cJSON *jobj, int idx, sc_mapping_config *cfg) {
    if (cfg->mode_toggle_set) {
        LOGW("[mapping_parser] entry %d (CZN_MODE_TOGGLE): mode toggle already "
             "set; only one is allowed — ignoring this entry", idx);
        return false;
    }

    const cJSON *jkey = cJSON_GetObjectItemCaseSensitive(jobj, "key");
    if (!jkey) {
        LOGW("[mapping_parser] entry %d (CZN_MODE_TOGGLE): missing required "
             "\"key\"", idx);
        return false;
    }
    if (!parse_input(jkey, "key", idx, &cfg->mode_toggle.key)) {
        return false;
    }

    cfg->mode_toggle_set = true;
    return true;
}

/* =========================================================================
 * §5  TAXONOMY ROUTING
 *
 * Resolves "category" + "type" strings to their parser functions.
 * Unknown values are logged with the unrecognised string included so users
 * get an actionable error message.
 * ========================================================================= */

/* ---- CZN_POINTER / CZN_KEY_CYCLE ------------------------------------ */

static bool
parse_czn_key_cycle(const cJSON *jobj, int idx, sc_mapping_config *cfg) {
    /* "pos" -- required */
    const cJSON *jpos = cJSON_GetObjectItemCaseSensitive(jobj, "pos");
    sc_cfg_key_cycle kc;
    if (!parse_pos(jpos, "pos", idx, &kc.pos)) {
        return false;
    }
    kc.key_count = 0;

    /* "keys" -- required non-empty array of key-name strings */
    const cJSON *jkeys = cJSON_GetObjectItemCaseSensitive(jobj, "keys");
    if (!jkeys || !cJSON_IsArray(jkeys)) {
        LOGW("[mapping_parser] entry %d (CZN_KEY_CYCLE): missing or invalid "
             "\"keys\" array", idx);
        return false;
    }

    unsigned arr_idx = 0;
    const cJSON *jk;
    cJSON_ArrayForEach(jk, jkeys) {
        if (kc.key_count >= SC_KEY_CYCLE_MAX_KEYS) {
            LOGW("[mapping_parser] entry %d (CZN_KEY_CYCLE): more than %d keys "
                 "-- extra entries ignored", idx, SC_KEY_CYCLE_MAX_KEYS);
            break;
        }
        if (!cJSON_IsString(jk)) {
            LOGW("[mapping_parser] entry %d (CZN_KEY_CYCLE): item %u is not "
                 "a string -- skipping", idx, arr_idx);
            arr_idx++;
            continue;
        }
        sc_input_descriptor desc;
        if (!parse_key_name(jk->valuestring, &desc)) {
            LOGW("[mapping_parser] entry %d (CZN_KEY_CYCLE): unknown key "
                 "\"%s\" at index %u -- skipping",
                 idx, jk->valuestring, arr_idx);
            arr_idx++;
            continue;
        }
        kc.keys[kc.key_count++] = desc;
        arr_idx++;
    }

    if (kc.key_count == 0) {
        LOGW("[mapping_parser] entry %d (CZN_KEY_CYCLE): no valid keys -- "
             "skipping mapping", idx);
        return false;
    }

    kc.layer = parse_layer(cfg, jobj, idx);
    return sc_mapping_config_add_key_cycle(cfg, &kc);
}

typedef struct {
    const char *category_str;
    const char *type_str;
    bool (*parse_fn)(const cJSON *, int, sc_mapping_config *);
} sc_mapping_parser_entry;

static const sc_mapping_parser_entry SC_PARSER_TABLE[] = {
    { "CZN_POINTER", "CZN_TOUCH",       parse_czn_touch       },
    { "CZN_STICK",   "CZN_MOVEMENT",    parse_czn_movement    },
    { "CZN_WHEEL",   "CZN_RADIAL_MENU", parse_czn_radial_menu },
    { "CZN_POINTER", "CZN_KEY_CYCLE",   parse_czn_key_cycle   },
    { "CZN_SYSTEM",  "CZN_MODE_TOGGLE", parse_czn_mode_toggle },
};
#define SC_PARSER_TABLE_COUNT \
    (sizeof SC_PARSER_TABLE / sizeof SC_PARSER_TABLE[0])

static bool
route_and_parse(const cJSON *jobj, int idx, sc_mapping_config *cfg) {
    const cJSON *jcat  = cJSON_GetObjectItemCaseSensitive(jobj, "category");
    const cJSON *jtype = cJSON_GetObjectItemCaseSensitive(jobj, "type");

    if (!cJSON_IsString(jcat)) {
        LOGW("[mapping_parser] entry %d: missing or non-string \"category\" "
             "— skipping", idx);
        return false;
    }
    if (!cJSON_IsString(jtype)) {
        LOGW("[mapping_parser] entry %d: missing or non-string \"type\" "
             "— skipping", idx);
        return false;
    }

    const char *cat_str  = jcat->valuestring;
    const char *type_str = jtype->valuestring;

    for (size_t i = 0; i < SC_PARSER_TABLE_COUNT; i++) {
        if (strcmp(SC_PARSER_TABLE[i].category_str, cat_str) == 0 &&
            strcmp(SC_PARSER_TABLE[i].type_str,     type_str) == 0) {
            return SC_PARSER_TABLE[i].parse_fn(jobj, idx, cfg);
        }
    }

    /*
     * Check if the category is known but the type is unrecognised, or if
     * both are unknown, to give the most helpful log message.
     */
    bool known_cat = false;
    for (size_t i = 0; i < SC_PARSER_TABLE_COUNT; i++) {
        if (strcmp(SC_PARSER_TABLE[i].category_str, cat_str) == 0) {
            known_cat = true;
            break;
        }
    }

    if (known_cat) {
        LOGI("[mapping_parser] entry %d: unrecognised type \"%s\" in category "
             "\"%s\" — this may be a future mapping type; skipping",
             idx, type_str, cat_str);
    } else {
        LOGI("[mapping_parser] entry %d: unrecognised category \"%s\" "
             "(type \"%s\") — this may be a future category; skipping",
             idx, cat_str, type_str);
    }

    return false; /* skipped, but not a fatal error */
}

/* =========================================================================
 * §6  GLOBAL SETTINGS PARSER
 * ========================================================================= */

static void
parse_global_settings(const cJSON *jsettings, sc_mapping_config *cfg) {
    if (!cJSON_IsObject(jsettings)) {
        return;
    }

    /* camera_anchor */
    const cJSON *janchor = cJSON_GetObjectItemCaseSensitive(jsettings,
                                                             "camera_anchor");
    if (janchor) {
        sc_frac_pos anchor;
        if (parse_pos(janchor, "camera_anchor", -1, &anchor)) {
            cfg->settings.camera_anchor = anchor;
        }
    }

    /* camera_sensitivity */
    const cJSON *jsens = cJSON_GetObjectItemCaseSensitive(jsettings,
                                                          "camera_sensitivity");
    if (jsens && cJSON_IsNumber(jsens)) {
        float v = (float) jsens->valuedouble;
        if (v > 0.0f) {
            cfg->settings.camera_sensitivity = v;
        } else {
            LOGW("[mapping_parser] \"camera_sensitivity\" must be positive "
                 "(got %.4f); using default %.2f",
                 (double) v,
                 (double) SC_DEFAULT_CAMERA_SENSITIVITY);
        }
    }

    /* camera_radius: circular recenter zone around the anchor */
    const cJSON *jradius = cJSON_GetObjectItemCaseSensitive(jsettings,
                                                             "camera_radius");
    if (jradius && cJSON_IsNumber(jradius)) {
        float v = (float) jradius->valuedouble;
        if (v > 0.0f && v <= 1.0f) {
            cfg->settings.camera_radius = v;
        } else {
            LOGW("[mapping_parser] \"camera_radius\" must be in (0.0, 1.0] "
                 "(got %.4f); using default %.2f",
                 (double) v,
                 (double) SC_DEFAULT_CAMERA_RADIUS);
        }
    }
}

/* =========================================================================
 * §7  TOP-LEVEL LOADER
 * ========================================================================= */

bool
sc_mapping_parser_load(const char *path, sc_mapping_config *cfg) {
    LOGI("[mapping_parser] loading \"%s\"", path);

    /* ---- 7a. Read the whole file into memory -------------------------- */

    FILE *f = fopen(path, "rb");
    if (!f) {
        LOGE("[mapping_parser] could not open \"%s\" -- "
             "FPS mapping mode will be disabled", path);
        return false;
    }

    if (fseek(f, 0, SEEK_END) != 0) {
        LOGE("[mapping_parser] could not seek in \"%s\"", path);
        fclose(f);
        return false;
    }

    long file_size = ftell(f);
    if (file_size < 0) {
        LOGE("[mapping_parser] could not determine size of \"%s\"", path);
        fclose(f);
        return false;
    }
    if (file_size == 0) {
        LOGE("[mapping_parser] \"%s\" is empty", path);
        fclose(f);
        return false;
    }

    rewind(f);

    char *buf = malloc((size_t) file_size + 1);
    if (!buf) {
        LOGE("[mapping_parser] out of memory reading \"%s\"", path);
        fclose(f);
        return false;
    }

    size_t bytes_read = fread(buf, 1, (size_t) file_size, f);
    fclose(f);  /* close immediately — never accessed again */
    f = NULL;

    if (bytes_read == 0) {
        LOGE("[mapping_parser] could not read \"%s\"", path);
        free(buf);
        return false;
    }
    if (bytes_read < (size_t) file_size) {
        LOGW("[mapping_parser] \"%s\": read %u of %u bytes; "
             "attempting to parse partial content",
             path, (unsigned) bytes_read, (unsigned) file_size);
    }
    buf[bytes_read] = '\0';

    /* ---- 7b. Parse JSON ----------------------------------------------- */

    cJSON *root = cJSON_Parse(buf);
    free(buf);

    if (!root) {
        const char *err = cJSON_GetErrorPtr();
        LOGE("[mapping_parser] JSON parse error in \"%s\"%s%s -- "
             "FPS mapping mode will be disabled",
             path,
             err ? " near: " : "",
             err ? err       : "");
        return false;
    }

    if (!cJSON_IsObject(root)) {
        LOGE("[mapping_parser] \"%s\": root element must be a JSON object",
             path);
        cJSON_Delete(root);
        return false;
    }

    /* ---- 7c. Global settings (optional) ------------------------------ */

    const cJSON *jsettings = cJSON_GetObjectItemCaseSensitive(root, "settings");
    if (jsettings) {
        parse_global_settings(jsettings, cfg);
    }

    /* ---- 7c'. Layers (optional) -- BEFORE the mappings, which refer to
     *           layers by name ----------------------------------------- */

    const cJSON *jlayers = cJSON_GetObjectItemCaseSensitive(root, "layers");
    if (jlayers) {
        parse_layers(jlayers, cfg);
    }

    /* ---- 7d. Mappings array ------------------------------------------ */

    const cJSON *jmappings = cJSON_GetObjectItemCaseSensitive(root, "mappings");
    if (!jmappings) {
        LOGW("[mapping_parser] \"%s\": no \"mappings\" array found; "
             "file loaded with 0 mappings", path);
        validate_layer_keys(cfg);
        cJSON_Delete(root);
        return true;  /* not a fatal error */
    }

    if (!cJSON_IsArray(jmappings)) {
        LOGE("[mapping_parser] \"%s\": \"mappings\" must be an array", path);
        cJSON_Delete(root);
        return false;
    }

    int total   = 0;
    int loaded  = 0;
    int skipped = 0;

    const cJSON *jentry;
    cJSON_ArrayForEach(jentry, jmappings) {
        if (!cJSON_IsObject(jentry)) {
            LOGW("[mapping_parser] entry %d: not a JSON object — skipping",
                 total);
            skipped++;
            total++;
            continue;
        }
        bool ok = route_and_parse(jentry, total, cfg);
        ok ? loaded++ : skipped++;
        total++;
    }

    validate_layer_keys(cfg);   /* needs the mode-toggle key, parsed above */

    cJSON_Delete(root);

    LOGI("[mapping_parser] \"%s\": %d/%d mappings loaded (%d skipped)",
         path, loaded, total, skipped);

    return true;
}