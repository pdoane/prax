// The keyboard of the Linux backends (app_shared_xkb.h).

#include "app/backends/shared/src/app_shared_xkb.h"

#include "pr/count_of.h"
#include "pr/mem.h"
#include "pr/string_ops.h"

#include <linux/input-event-codes.h>
#include <locale.h>
#include <stdlib.h>

namespace pr_impl {

namespace {

// xkbcommon numbers a key by its evdev code plus 8, as X11 does.
constexpr uint32_t kXkbOffset = 8;

// The key codes by evdev code.
struct EvdevCode {
    uint16_t evdev;
    PrAppKeyCode code;
};

constexpr EvdevCode kEvdevCodes[] = {
    {KEY_GRAVE, PrAppKeyCode_Backquote},
    {KEY_BACKSLASH, PrAppKeyCode_Backslash},
    {KEY_LEFTBRACE, PrAppKeyCode_BracketLeft},
    {KEY_RIGHTBRACE, PrAppKeyCode_BracketRight},
    {KEY_COMMA, PrAppKeyCode_Comma},
    {KEY_0, PrAppKeyCode_Digit0},
    {KEY_1, PrAppKeyCode_Digit1},
    {KEY_2, PrAppKeyCode_Digit2},
    {KEY_3, PrAppKeyCode_Digit3},
    {KEY_4, PrAppKeyCode_Digit4},
    {KEY_5, PrAppKeyCode_Digit5},
    {KEY_6, PrAppKeyCode_Digit6},
    {KEY_7, PrAppKeyCode_Digit7},
    {KEY_8, PrAppKeyCode_Digit8},
    {KEY_9, PrAppKeyCode_Digit9},
    {KEY_EQUAL, PrAppKeyCode_Equal},
    {KEY_102ND, PrAppKeyCode_IntlBackslash},
    {KEY_RO, PrAppKeyCode_IntlRo},
    {KEY_YEN, PrAppKeyCode_IntlYen},
    {KEY_A, PrAppKeyCode_KeyA},
    {KEY_B, PrAppKeyCode_KeyB},
    {KEY_C, PrAppKeyCode_KeyC},
    {KEY_D, PrAppKeyCode_KeyD},
    {KEY_E, PrAppKeyCode_KeyE},
    {KEY_F, PrAppKeyCode_KeyF},
    {KEY_G, PrAppKeyCode_KeyG},
    {KEY_H, PrAppKeyCode_KeyH},
    {KEY_I, PrAppKeyCode_KeyI},
    {KEY_J, PrAppKeyCode_KeyJ},
    {KEY_K, PrAppKeyCode_KeyK},
    {KEY_L, PrAppKeyCode_KeyL},
    {KEY_M, PrAppKeyCode_KeyM},
    {KEY_N, PrAppKeyCode_KeyN},
    {KEY_O, PrAppKeyCode_KeyO},
    {KEY_P, PrAppKeyCode_KeyP},
    {KEY_Q, PrAppKeyCode_KeyQ},
    {KEY_R, PrAppKeyCode_KeyR},
    {KEY_S, PrAppKeyCode_KeyS},
    {KEY_T, PrAppKeyCode_KeyT},
    {KEY_U, PrAppKeyCode_KeyU},
    {KEY_V, PrAppKeyCode_KeyV},
    {KEY_W, PrAppKeyCode_KeyW},
    {KEY_X, PrAppKeyCode_KeyX},
    {KEY_Y, PrAppKeyCode_KeyY},
    {KEY_Z, PrAppKeyCode_KeyZ},
    {KEY_MINUS, PrAppKeyCode_Minus},
    {KEY_DOT, PrAppKeyCode_Period},
    {KEY_APOSTROPHE, PrAppKeyCode_Quote},
    {KEY_SEMICOLON, PrAppKeyCode_Semicolon},
    {KEY_SLASH, PrAppKeyCode_Slash},
    {KEY_LEFTALT, PrAppKeyCode_AltLeft},
    {KEY_RIGHTALT, PrAppKeyCode_AltRight},
    {KEY_BACKSPACE, PrAppKeyCode_Backspace},
    {KEY_CAPSLOCK, PrAppKeyCode_CapsLock},
    {KEY_COMPOSE, PrAppKeyCode_ContextMenu},
    {KEY_LEFTCTRL, PrAppKeyCode_ControlLeft},
    {KEY_RIGHTCTRL, PrAppKeyCode_ControlRight},
    {KEY_ENTER, PrAppKeyCode_Enter},
    {KEY_LEFTMETA, PrAppKeyCode_MetaLeft},
    {KEY_RIGHTMETA, PrAppKeyCode_MetaRight},
    {KEY_LEFTSHIFT, PrAppKeyCode_ShiftLeft},
    {KEY_RIGHTSHIFT, PrAppKeyCode_ShiftRight},
    {KEY_SPACE, PrAppKeyCode_Space},
    {KEY_TAB, PrAppKeyCode_Tab},
    {KEY_HANGEUL, PrAppKeyCode_Lang1},
    {KEY_HANJA, PrAppKeyCode_Lang2},
    {KEY_DELETE, PrAppKeyCode_Delete},
    {KEY_END, PrAppKeyCode_End},
    {KEY_HELP, PrAppKeyCode_Help},
    {KEY_HOME, PrAppKeyCode_Home},
    {KEY_INSERT, PrAppKeyCode_Insert},
    {KEY_PAGEDOWN, PrAppKeyCode_PageDown},
    {KEY_PAGEUP, PrAppKeyCode_PageUp},
    {KEY_DOWN, PrAppKeyCode_ArrowDown},
    {KEY_LEFT, PrAppKeyCode_ArrowLeft},
    {KEY_RIGHT, PrAppKeyCode_ArrowRight},
    {KEY_UP, PrAppKeyCode_ArrowUp},
    {KEY_NUMLOCK, PrAppKeyCode_NumLock},
    {KEY_KP0, PrAppKeyCode_Numpad0},
    {KEY_KP1, PrAppKeyCode_Numpad1},
    {KEY_KP2, PrAppKeyCode_Numpad2},
    {KEY_KP3, PrAppKeyCode_Numpad3},
    {KEY_KP4, PrAppKeyCode_Numpad4},
    {KEY_KP5, PrAppKeyCode_Numpad5},
    {KEY_KP6, PrAppKeyCode_Numpad6},
    {KEY_KP7, PrAppKeyCode_Numpad7},
    {KEY_KP8, PrAppKeyCode_Numpad8},
    {KEY_KP9, PrAppKeyCode_Numpad9},
    {KEY_KPPLUS, PrAppKeyCode_NumpadAdd},
    {KEY_KPCOMMA, PrAppKeyCode_NumpadComma},
    {KEY_KPDOT, PrAppKeyCode_NumpadDecimal},
    {KEY_KPSLASH, PrAppKeyCode_NumpadDivide},
    {KEY_KPENTER, PrAppKeyCode_NumpadEnter},
    {KEY_KPEQUAL, PrAppKeyCode_NumpadEqual},
    {KEY_KPASTERISK, PrAppKeyCode_NumpadMultiply},
    {KEY_KPMINUS, PrAppKeyCode_NumpadSubtract},
    {KEY_ESC, PrAppKeyCode_Escape},
    {KEY_FN, PrAppKeyCode_Fn},
    {KEY_F1, PrAppKeyCode_F1},
    {KEY_F2, PrAppKeyCode_F2},
    {KEY_F3, PrAppKeyCode_F3},
    {KEY_F4, PrAppKeyCode_F4},
    {KEY_F5, PrAppKeyCode_F5},
    {KEY_F6, PrAppKeyCode_F6},
    {KEY_F7, PrAppKeyCode_F7},
    {KEY_F8, PrAppKeyCode_F8},
    {KEY_F9, PrAppKeyCode_F9},
    {KEY_F10, PrAppKeyCode_F10},
    {KEY_F11, PrAppKeyCode_F11},
    {KEY_F12, PrAppKeyCode_F12},
    {KEY_F13, PrAppKeyCode_F13},
    {KEY_F14, PrAppKeyCode_F14},
    {KEY_F15, PrAppKeyCode_F15},
    {KEY_F16, PrAppKeyCode_F16},
    {KEY_F17, PrAppKeyCode_F17},
    {KEY_F18, PrAppKeyCode_F18},
    {KEY_F19, PrAppKeyCode_F19},
    {KEY_F20, PrAppKeyCode_F20},
    {KEY_SYSRQ, PrAppKeyCode_PrintScreen},
    {KEY_SCROLLLOCK, PrAppKeyCode_ScrollLock},
    {KEY_PAUSE, PrAppKeyCode_Pause},
};

// The named keys by keysym.
struct NamedKey {
    xkb_keysym_t sym;
    PrAppKey key;
};

constexpr NamedKey kNamedKeys[] = {
    {XKB_KEY_Left, PrAppKey_Left},
    {XKB_KEY_KP_Left, PrAppKey_Left},
    {XKB_KEY_Right, PrAppKey_Right},
    {XKB_KEY_KP_Right, PrAppKey_Right},
    {XKB_KEY_Up, PrAppKey_Up},
    {XKB_KEY_KP_Up, PrAppKey_Up},
    {XKB_KEY_Down, PrAppKey_Down},
    {XKB_KEY_KP_Down, PrAppKey_Down},
    {XKB_KEY_Home, PrAppKey_Home},
    {XKB_KEY_KP_Home, PrAppKey_Home},
    {XKB_KEY_End, PrAppKey_End},
    {XKB_KEY_KP_End, PrAppKey_End},
    {XKB_KEY_Page_Up, PrAppKey_PageUp},
    {XKB_KEY_KP_Page_Up, PrAppKey_PageUp},
    {XKB_KEY_Page_Down, PrAppKey_PageDown},
    {XKB_KEY_KP_Page_Down, PrAppKey_PageDown},
    {XKB_KEY_Return, PrAppKey_Enter},
    {XKB_KEY_KP_Enter, PrAppKey_Enter},
    {XKB_KEY_ISO_Enter, PrAppKey_Enter},
    {XKB_KEY_Escape, PrAppKey_Escape},
    {XKB_KEY_BackSpace, PrAppKey_Backspace},
    {XKB_KEY_Delete, PrAppKey_Delete},
    {XKB_KEY_KP_Delete, PrAppKey_Delete},
    {XKB_KEY_Tab, PrAppKey_Tab},
    {XKB_KEY_ISO_Left_Tab, PrAppKey_Tab},
    {XKB_KEY_KP_Tab, PrAppKey_Tab},
    {XKB_KEY_Insert, PrAppKey_Insert},
    {XKB_KEY_KP_Insert, PrAppKey_Insert},
    {XKB_KEY_Shift_L, PrAppKey_Shift},
    {XKB_KEY_Shift_R, PrAppKey_Shift},
    {XKB_KEY_Control_L, PrAppKey_Control},
    {XKB_KEY_Control_R, PrAppKey_Control},
    {XKB_KEY_Alt_L, PrAppKey_Alt},
    {XKB_KEY_Alt_R, PrAppKey_Alt},
    {XKB_KEY_ISO_Level3_Shift, PrAppKey_Alt},
    {XKB_KEY_Meta_L, PrAppKey_Meta},
    {XKB_KEY_Meta_R, PrAppKey_Meta},
    {XKB_KEY_Super_L, PrAppKey_Meta},
    {XKB_KEY_Super_R, PrAppKey_Meta},
    {XKB_KEY_Caps_Lock, PrAppKey_CapsLock},
    {XKB_KEY_Num_Lock, PrAppKey_NumLock},
    {XKB_KEY_Menu, PrAppKey_ContextMenu},
    {XKB_KEY_Help, PrAppKey_Help},
    {XKB_KEY_Clear, PrAppKey_Clear},
    {XKB_KEY_KP_Begin, PrAppKey_Clear},
    {XKB_KEY_F1, PrAppKey_F1},
    {XKB_KEY_F2, PrAppKey_F2},
    {XKB_KEY_F3, PrAppKey_F3},
    {XKB_KEY_F4, PrAppKey_F4},
    {XKB_KEY_F5, PrAppKey_F5},
    {XKB_KEY_F6, PrAppKey_F6},
    {XKB_KEY_F7, PrAppKey_F7},
    {XKB_KEY_F8, PrAppKey_F8},
    {XKB_KEY_F9, PrAppKey_F9},
    {XKB_KEY_F10, PrAppKey_F10},
    {XKB_KEY_F11, PrAppKey_F11},
    {XKB_KEY_F12, PrAppKey_F12},
    {XKB_KEY_F13, PrAppKey_F13},
    {XKB_KEY_F14, PrAppKey_F14},
    {XKB_KEY_F15, PrAppKey_F15},
    {XKB_KEY_F16, PrAppKey_F16},
    {XKB_KEY_F17, PrAppKey_F17},
    {XKB_KEY_F18, PrAppKey_F18},
    {XKB_KEY_F19, PrAppKey_F19},
    {XKB_KEY_F20, PrAppKey_F20},
    {XKB_KEY_XF86Back, PrAppKey_GoBack},
};

// The character that a key types on a US layout, for a layout whose own character for it is not ASCII.
char usCharacterOf(PrAppKeyCode code) {
    if (code >= PrAppKeyCode_KeyA && code <= PrAppKeyCode_KeyZ)
        return char('A' + (code - PrAppKeyCode_KeyA));
    if (code >= PrAppKeyCode_Digit0 && code <= PrAppKeyCode_Digit9)
        return char('0' + (code - PrAppKeyCode_Digit0));
    switch (code) {
        case PrAppKeyCode_Backquote: return '`';
        case PrAppKeyCode_Backslash: return '\\';
        case PrAppKeyCode_BracketLeft: return '[';
        case PrAppKeyCode_BracketRight: return ']';
        case PrAppKeyCode_Comma: return ',';
        case PrAppKeyCode_Equal: return '=';
        case PrAppKeyCode_Minus: return '-';
        case PrAppKeyCode_Period: return '.';
        case PrAppKeyCode_Quote: return '\'';
        case PrAppKeyCode_Semicolon: return ';';
        case PrAppKeyCode_Slash: return '/';
        case PrAppKeyCode_Space: return ' ';
        default: return 0;
    }
}

bool isDead(xkb_keysym_t sym) {
    return sym >= XKB_KEY_dead_grave && sym <= XKB_KEY_dead_greek;
}

// Returns the keysym of the key's first level in the layout that the state is in, or NoSymbol.
xkb_keysym_t baseSymOf(const AppLinuxKeyboard& keyboard, xkb_keycode_t key) {
    if (keyboard.keymap == nullptr || keyboard.state == nullptr)
        return XKB_KEY_NoSymbol;
    xkb_layout_index_t layout = xkb_state_key_get_layout(keyboard.state, key);
    if (layout == XKB_LAYOUT_INVALID)
        layout = 0;
    const xkb_keysym_t* syms = nullptr;
    int count = xkb_keymap_key_get_syms_by_level(keyboard.keymap, key, layout, 0, &syms);
    return count > 0 ? syms[0] : XKB_KEY_NoSymbol;
}

// The meaning of a key: a named key by its keysym, a printable key by the ASCII character that its first level types,
// uppercase for a letter, and otherwise the character that it types on a US layout.
PrAppKey keyOf(const AppLinuxKeyboard& keyboard, xkb_keycode_t key, xkb_keysym_t sym, PrAppKeyCode code) {
    for (const NamedKey& named : kNamedKeys) {
        if (named.sym == sym)
            return named.key;
    }
    if (isDead(sym))
        return PrAppKey_Dead;
    uint32_t character = xkb_keysym_to_utf32(baseSymOf(keyboard, key));
    if (character > ' ' && character < 0x7F) {
        if (character >= 'a' && character <= 'z')
            character -= 'a' - 'A';
        return PrAppKey(character);
    }
    char us = usCharacterOf(code);
    return us != 0 ? PrAppKey(us) : PrAppKey_Unknown;
}

// Writes the UTF-8 of a string that types something visible to `out`, which holds `size` bytes, or an empty string for
// a control character.
void printableCopy(const char* text, char* out, size_t size) {
    size_t length = 0;
    while (text[length] != '\0' && length + 1 < size)
        ++length;
    out[0] = '\0';
    if (length == 0)
        return;
    unsigned char first = static_cast<unsigned char>(text[0]);
    if (length == 1 && (first < 0x20 || first == 0x7F))
        return;
    prMemCopy(out, text, length);
    out[length] = '\0';
}

// Copies the modifiers that PrAppKeyboardEvent::text keeps, Shift and the layout's third level, to the text state.
void updateTextState(AppLinuxKeyboard& keyboard) {
    if (keyboard.state == nullptr || keyboard.textState == nullptr)
        return;
    xkb_mod_mask_t ignored = 0;
    if (keyboard.control != XKB_MOD_INVALID)
        ignored |= 1u << keyboard.control;
    if (keyboard.super != XKB_MOD_INVALID)
        ignored |= 1u << keyboard.super;
    if (keyboard.alt != XKB_MOD_INVALID)
        ignored |= 1u << keyboard.alt;
    xkb_mod_mask_t depressed = xkb_state_serialize_mods(keyboard.state, XKB_STATE_MODS_DEPRESSED) & ~ignored;
    xkb_mod_mask_t latched = xkb_state_serialize_mods(keyboard.state, XKB_STATE_MODS_LATCHED) & ~ignored;
    xkb_mod_mask_t locked = xkb_state_serialize_mods(keyboard.state, XKB_STATE_MODS_LOCKED) & ~ignored;
    xkb_layout_index_t group = xkb_state_serialize_layout(keyboard.state, XKB_STATE_LAYOUT_EFFECTIVE);
    xkb_state_update_mask(keyboard.textState, depressed, latched, locked, 0, 0, group);
}

void resetLabels(AppLinuxKeyboard& keyboard) {
    for (uint32_t i = 0; i < PrAppKeyCode_Count; ++i) {
        prRawStringReset(&keyboard.labels[i]);
        keyboard.labeled[i] = false;
    }
}

} // namespace

void appLinuxKeyboardInit(AppLinuxKeyboard& keyboard) {
    keyboard = AppLinuxKeyboard{};
    keyboard.shift = XKB_MOD_INVALID;
    keyboard.control = XKB_MOD_INVALID;
    keyboard.alt = XKB_MOD_INVALID;
    keyboard.super = XKB_MOD_INVALID;
    keyboard.caps = XKB_MOD_INVALID;
    keyboard.context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (keyboard.context == nullptr)
        return;
    // The compose table is the user's locale's, as LC_ALL, LC_CTYPE and LANG choose it, and the C locale's otherwise.
    const char* locale = getenv("LC_ALL");
    if (locale == nullptr || locale[0] == '\0')
        locale = getenv("LC_CTYPE");
    if (locale == nullptr || locale[0] == '\0')
        locale = getenv("LANG");
    if (locale == nullptr || locale[0] == '\0')
        locale = "C";
    keyboard.composeTable = xkb_compose_table_new_from_locale(keyboard.context, locale, XKB_COMPOSE_COMPILE_NO_FLAGS);
    if (keyboard.composeTable != nullptr)
        keyboard.compose = xkb_compose_state_new(keyboard.composeTable, XKB_COMPOSE_STATE_NO_FLAGS);
}

void appLinuxKeyboardReset(AppLinuxKeyboard& keyboard) {
    appLinuxKeyboardSetKeymap(keyboard, nullptr, nullptr);
    if (keyboard.compose != nullptr)
        xkb_compose_state_unref(keyboard.compose);
    if (keyboard.composeTable != nullptr)
        xkb_compose_table_unref(keyboard.composeTable);
    if (keyboard.context != nullptr)
        xkb_context_unref(keyboard.context);
    keyboard = AppLinuxKeyboard{};
}

void appLinuxKeyboardSetKeymap(AppLinuxKeyboard& keyboard, xkb_keymap* PR_NULLABLE keymap, xkb_state* PR_NULLABLE state) {
    if (keyboard.textState != nullptr)
        xkb_state_unref(keyboard.textState);
    if (keyboard.state != nullptr)
        xkb_state_unref(keyboard.state);
    if (keyboard.keymap != nullptr)
        xkb_keymap_unref(keyboard.keymap);
    keyboard.keymap = keymap;
    keyboard.state = state;
    keyboard.textState = keymap != nullptr ? xkb_state_new(keymap) : nullptr;
    keyboard.shift = keymap != nullptr ? xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_SHIFT) : XKB_MOD_INVALID;
    keyboard.control = keymap != nullptr ? xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_CTRL) : XKB_MOD_INVALID;
    keyboard.alt = keymap != nullptr ? xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_ALT) : XKB_MOD_INVALID;
    keyboard.super = keymap != nullptr ? xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_LOGO) : XKB_MOD_INVALID;
    keyboard.caps = keymap != nullptr ? xkb_keymap_mod_get_index(keymap, XKB_MOD_NAME_CAPS) : XKB_MOD_INVALID;
    if (keyboard.compose != nullptr)
        xkb_compose_state_reset(keyboard.compose);
    resetLabels(keyboard);
}

void appLinuxKeyboardUpdateMask(AppLinuxKeyboard& keyboard, uint32_t depressed, uint32_t latched, uint32_t locked,
        uint32_t group) {
    if (keyboard.state == nullptr)
        return;
    xkb_state_update_mask(keyboard.state, depressed, latched, locked, 0, 0, group);
    updateTextState(keyboard);
}

void appLinuxKeyboardUpdateKey(AppLinuxKeyboard& keyboard, uint32_t code, bool pressed) {
    if (keyboard.state == nullptr)
        return;
    xkb_state_update_key(keyboard.state, code + kXkbOffset, pressed ? XKB_KEY_DOWN : XKB_KEY_UP);
    updateTextState(keyboard);
}

PrAppModifierFlags appLinuxKeyboardModifiers(const AppLinuxKeyboard& keyboard) {
    if (keyboard.state == nullptr)
        return 0;
    auto active = [&](xkb_mod_index_t index, xkb_state_component component) {
        return index != XKB_MOD_INVALID && xkb_state_mod_index_is_active(keyboard.state, index, component) > 0;
    };
    PrAppModifierFlags flags = 0;
    if (active(keyboard.shift, XKB_STATE_MODS_EFFECTIVE))
        flags |= PrAppModifierFlag_Shift;
    if (active(keyboard.control, XKB_STATE_MODS_EFFECTIVE))
        flags |= PrAppModifierFlag_Control;
    if (active(keyboard.alt, XKB_STATE_MODS_EFFECTIVE))
        flags |= PrAppModifierFlag_Alt;
    if (active(keyboard.super, XKB_STATE_MODS_EFFECTIVE))
        flags |= PrAppModifierFlag_Super;
    if (active(keyboard.caps, XKB_STATE_MODS_LOCKED))
        flags |= PrAppModifierFlag_CapsLock;
    return flags;
}

AppLinuxKey appLinuxKeyboardKey(AppLinuxKeyboard& keyboard, uint32_t code, bool pressed) {
    AppLinuxKey result{};
    result.code = appLinuxKeyCodeOfEvdev(code);
    if (keyboard.state == nullptr) {
        char us = usCharacterOf(result.code);
        result.key = us != 0 ? PrAppKey(us) : PrAppKey_Unknown;
        return result;
    }
    xkb_keycode_t key = code + kXkbOffset;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(keyboard.state, key);
    result.key = keyOf(keyboard, key, sym, result.code);
    result.dead = isDead(sym);
    if (!result.dead && keyboard.textState != nullptr) {
        char text[sizeof(result.text)];
        xkb_state_key_get_utf8(keyboard.textState, key, text, sizeof(text));
        printableCopy(text, result.text, sizeof(result.text));
    }
    if (!pressed)
        return result;
    prMemCopy(result.committed, result.text, sizeof(result.text));
    if (keyboard.compose == nullptr || xkb_compose_state_feed(keyboard.compose, sym) != XKB_COMPOSE_FEED_ACCEPTED)
        return result;
    switch (xkb_compose_state_get_status(keyboard.compose)) {
        case XKB_COMPOSE_COMPOSING:
            result.composing = true;
            result.committed[0] = '\0';
            break;
        case XKB_COMPOSE_COMPOSED: {
            char composed[sizeof(result.committed)];
            xkb_compose_state_get_utf8(keyboard.compose, composed, sizeof(composed));
            printableCopy(composed, result.committed, sizeof(result.committed));
            xkb_compose_state_reset(keyboard.compose);
            break;
        }
        case XKB_COMPOSE_CANCELLED:
            result.committed[0] = '\0';
            xkb_compose_state_reset(keyboard.compose);
            break;
        default:
            break;
    }
    return result;
}

bool appLinuxKeyboardRepeats(const AppLinuxKeyboard& keyboard, uint32_t code) {
    return keyboard.keymap != nullptr && xkb_keymap_key_repeats(keyboard.keymap, code + kXkbOffset) != 0;
}

PrStringView appLinuxKeyboardLabel(const AppLinuxKeyboard& keyboard, PrAppKeyCode code) {
    if (code >= PrAppKeyCode_Count)
        return prAppKeyCodeName(PrAppKeyCode_Unidentified);
    if (!keyboard.labeled[code]) {
        keyboard.labeled[code] = true;
        prRawStringReset(&keyboard.labels[code]);
        uint32_t evdev = appLinuxEvdevOfKeyCode(code);
        xkb_keysym_t sym = evdev != 0 ? baseSymOf(keyboard, evdev + kXkbOffset) : XKB_KEY_NoSymbol;
        // A dead key's label is the accent that it adds.
        if (isDead(sym)) {
            char name[64];
            xkb_keysym_get_name(sym, name, sizeof(name));
            sym = xkb_keysym_from_name(name + 5, XKB_KEYSYM_NO_FLAGS);
        }
        uint32_t character = xkb_keysym_to_utf32(xkb_keysym_to_upper(sym));
        if (character > ' ' && character != 0x7F) {
            char text[8];
            int length = xkb_keysym_to_utf8(xkb_keysym_to_upper(sym), text, sizeof(text));
            if (length > 1)
                keyboard.labels[code] = prRawStringCopy(PrStringView(text, size_t(length - 1)));
        }
    }
    if (!prRawStringIsEmpty(&keyboard.labels[code]))
        return prRawStringView(&keyboard.labels[code]);
    return prAppKeyCodeName(code);
}

bool appLinuxKeyboardLayoutChanged(AppLinuxKeyboard& keyboard, uint32_t* layout) {
    uint32_t now = keyboard.state != nullptr ? xkb_state_serialize_layout(keyboard.state, XKB_STATE_LAYOUT_EFFECTIVE) : 0;
    if (now == *layout)
        return false;
    *layout = now;
    resetLabels(keyboard);
    return true;
}

PrAppKeyCode appLinuxKeyCodeOfEvdev(uint32_t code) {
    for (const EvdevCode& entry : kEvdevCodes) {
        if (entry.evdev == code)
            return entry.code;
    }
    return PrAppKeyCode_Unidentified;
}

uint32_t appLinuxEvdevOfKeyCode(PrAppKeyCode code) {
    for (const EvdevCode& entry : kEvdevCodes) {
        if (entry.code == code)
            return entry.evdev;
    }
    return 0;
}

} // namespace pr_impl
