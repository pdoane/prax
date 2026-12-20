// The keys of a Mac keyboard (pr/app_mac_keys.h).

#include "pr/app_mac_keys.h"

namespace pr_impl {

namespace {

constexpr PrAppMacKey kMacKeys[] = {
    {0, PrAppKeyCode_KeyA}, {1, PrAppKeyCode_KeyS}, {2, PrAppKeyCode_KeyD}, {3, PrAppKeyCode_KeyF},
    {4, PrAppKeyCode_KeyH}, {5, PrAppKeyCode_KeyG}, {6, PrAppKeyCode_KeyZ}, {7, PrAppKeyCode_KeyX},
    {8, PrAppKeyCode_KeyC}, {9, PrAppKeyCode_KeyV}, {10, PrAppKeyCode_IntlBackslash}, {11, PrAppKeyCode_KeyB},
    {12, PrAppKeyCode_KeyQ}, {13, PrAppKeyCode_KeyW}, {14, PrAppKeyCode_KeyE}, {15, PrAppKeyCode_KeyR},
    {16, PrAppKeyCode_KeyY}, {17, PrAppKeyCode_KeyT}, {18, PrAppKeyCode_Digit1}, {19, PrAppKeyCode_Digit2},
    {20, PrAppKeyCode_Digit3}, {21, PrAppKeyCode_Digit4}, {22, PrAppKeyCode_Digit6}, {23, PrAppKeyCode_Digit5},
    {24, PrAppKeyCode_Equal}, {25, PrAppKeyCode_Digit9}, {26, PrAppKeyCode_Digit7}, {27, PrAppKeyCode_Minus},
    {28, PrAppKeyCode_Digit8}, {29, PrAppKeyCode_Digit0}, {30, PrAppKeyCode_BracketRight}, {31, PrAppKeyCode_KeyO},
    {32, PrAppKeyCode_KeyU}, {33, PrAppKeyCode_BracketLeft}, {34, PrAppKeyCode_KeyI}, {35, PrAppKeyCode_KeyP},
    {36, PrAppKeyCode_Enter, PrAppKey_Enter}, {37, PrAppKeyCode_KeyL}, {38, PrAppKeyCode_KeyJ},
    {39, PrAppKeyCode_Quote}, {40, PrAppKeyCode_KeyK}, {41, PrAppKeyCode_Semicolon}, {42, PrAppKeyCode_Backslash},
    {43, PrAppKeyCode_Comma}, {44, PrAppKeyCode_Slash}, {45, PrAppKeyCode_KeyN}, {46, PrAppKeyCode_KeyM},
    {47, PrAppKeyCode_Period}, {48, PrAppKeyCode_Tab, PrAppKey_Tab}, {49, PrAppKeyCode_Space},
    {50, PrAppKeyCode_Backquote}, {51, PrAppKeyCode_Backspace, PrAppKey_Backspace},
    {53, PrAppKeyCode_Escape, PrAppKey_Escape}, {54, PrAppKeyCode_MetaRight, PrAppKey_Meta},
    {55, PrAppKeyCode_MetaLeft, PrAppKey_Meta}, {56, PrAppKeyCode_ShiftLeft, PrAppKey_Shift},
    {57, PrAppKeyCode_CapsLock, PrAppKey_CapsLock}, {58, PrAppKeyCode_AltLeft, PrAppKey_Alt},
    {59, PrAppKeyCode_ControlLeft, PrAppKey_Control}, {60, PrAppKeyCode_ShiftRight, PrAppKey_Shift},
    {61, PrAppKeyCode_AltRight, PrAppKey_Alt}, {62, PrAppKeyCode_ControlRight, PrAppKey_Control},
    {63, PrAppKeyCode_Fn, PrAppKey_Fn}, {64, PrAppKeyCode_F17, PrAppKey_F17}, {65, PrAppKeyCode_NumpadDecimal},
    {67, PrAppKeyCode_NumpadMultiply}, {69, PrAppKeyCode_NumpadAdd}, {71, PrAppKeyCode_NumLock, PrAppKey_Clear},
    {75, PrAppKeyCode_NumpadDivide}, {76, PrAppKeyCode_NumpadEnter, PrAppKey_Enter}, {78, PrAppKeyCode_NumpadSubtract},
    {79, PrAppKeyCode_F18, PrAppKey_F18}, {80, PrAppKeyCode_F19, PrAppKey_F19}, {81, PrAppKeyCode_NumpadEqual},
    {82, PrAppKeyCode_Numpad0}, {83, PrAppKeyCode_Numpad1}, {84, PrAppKeyCode_Numpad2}, {85, PrAppKeyCode_Numpad3},
    {86, PrAppKeyCode_Numpad4}, {87, PrAppKeyCode_Numpad5}, {88, PrAppKeyCode_Numpad6}, {89, PrAppKeyCode_Numpad7},
    {90, PrAppKeyCode_F20, PrAppKey_F20}, {91, PrAppKeyCode_Numpad8}, {92, PrAppKeyCode_Numpad9},
    {93, PrAppKeyCode_IntlYen}, {94, PrAppKeyCode_IntlRo}, {95, PrAppKeyCode_NumpadComma},
    {96, PrAppKeyCode_F5, PrAppKey_F5}, {97, PrAppKeyCode_F6, PrAppKey_F6}, {98, PrAppKeyCode_F7, PrAppKey_F7},
    {99, PrAppKeyCode_F3, PrAppKey_F3}, {100, PrAppKeyCode_F8, PrAppKey_F8}, {101, PrAppKeyCode_F9, PrAppKey_F9},
    {102, PrAppKeyCode_Lang2}, {103, PrAppKeyCode_F11, PrAppKey_F11}, {104, PrAppKeyCode_Lang1},
    {105, PrAppKeyCode_F13, PrAppKey_F13}, {106, PrAppKeyCode_F16, PrAppKey_F16}, {107, PrAppKeyCode_F14, PrAppKey_F14},
    {109, PrAppKeyCode_F10, PrAppKey_F10}, {110, PrAppKeyCode_ContextMenu, PrAppKey_ContextMenu},
    {111, PrAppKeyCode_F12, PrAppKey_F12}, {113, PrAppKeyCode_F15, PrAppKey_F15},
    {114, PrAppKeyCode_Insert, PrAppKey_Insert}, {115, PrAppKeyCode_Home, PrAppKey_Home},
    {116, PrAppKeyCode_PageUp, PrAppKey_PageUp}, {117, PrAppKeyCode_Delete, PrAppKey_Delete},
    {118, PrAppKeyCode_F4, PrAppKey_F4}, {119, PrAppKeyCode_End, PrAppKey_End}, {120, PrAppKeyCode_F2, PrAppKey_F2},
    {121, PrAppKeyCode_PageDown, PrAppKey_PageDown}, {122, PrAppKeyCode_F1, PrAppKey_F1},
    {123, PrAppKeyCode_ArrowLeft, PrAppKey_Left}, {124, PrAppKeyCode_ArrowRight, PrAppKey_Right},
    {125, PrAppKeyCode_ArrowDown, PrAppKey_Down}, {126, PrAppKeyCode_ArrowUp, PrAppKey_Up},
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrAppMacKey prAppMacKeyOfVirtualKey(uint16_t virtualKey) {
    for (const PrAppMacKey& key : kMacKeys) {
        if (key.virtualKey == virtualKey)
            return key;
    }
    return PrAppMacKey{virtualKey, PrAppKeyCode_Unidentified, PrAppKey_Unknown};
}

bool prAppMacVirtualKey(PrAppKeyCode code, uint16_t* out) {
    for (const PrAppMacKey& key : kMacKeys) {
        if (key.code == code) {
            *out = key.virtualKey;
            return true;
        }
    }
    return false;
}
