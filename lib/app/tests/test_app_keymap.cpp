#include "pr/app_keymap.h"
#include "pr/string.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

String stringOf(PrRawString* string) {
    String out = String::adopt(*string);
    *string = PrRawString{};
    return out;
}

PrAppChord chordOf(const char* text) {
    PrAppChord chord{};
    CHECK(prAppChordParse(text, &chord));
    return chord;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a chord reads from modifiers and a key, and shows as the platform shows shortcuts") {
    CHECK(chordOf("Cmd Shift P").key == 'P');
    PrAppModifierFlags primary = kPrAppPrimaryModifier;
    CHECK(chordOf("Cmd Shift P").modifiers == (primary | PrAppModifierFlag_Shift));
    CHECK(chordOf("cmd p").key == 'P');
    CHECK(chordOf("Cmd =").key == '=');
    CHECK(chordOf("Ctrl Alt Enter").key == PrAppKey_Enter);
    CHECK(chordOf("Ctrl Alt Enter").modifiers == (PrAppModifierFlag_Control | PrAppModifierFlag_Alt));
    CHECK(chordOf("Opt Up").key == PrAppKey_Up);
    CHECK(chordOf("ArrowLeft").key == PrAppKey_Left);
    CHECK(chordOf("F5").key == PrAppKey_F5);
    CHECK(chordOf("Space").key == ' ');
    CHECK(chordOf("I").modifiers == 0);
    PrAppChord chord{};
    const char* bads[] = {"", "Cmd", "Cmd Shift", "P Cmd", "Hyper P", "Cmd PP"};
    for (const char* bad : bads)
        CHECK_FALSE(prAppChordParse(bad, &chord));

    PrRawString text = prAppChordText(chordOf("Cmd Shift P"));
#if defined(__APPLE__)
    CHECK(stringOf(&text) == "\xE2\x87\xA7\xE2\x8C\x98P");
#else
    CHECK(stringOf(&text) == "Ctrl+Shift+P");
#endif
    text = prAppChordText(chordOf("Backspace"));
#if defined(__APPLE__)
    CHECK(stringOf(&text) == "\xE2\x8C\xAB");
#else
    CHECK(stringOf(&text) == "Backspace");
#endif
}

TEST_CASE("a keymap binds a chord once per context, and a later binding replaces an earlier one") {
    PrAppKeymap* keymap = prAppKeymapCreate();
    uint64_t generation = prAppKeymapGeneration(keymap);
    prAppKeymapBind(keymap, "Cmd Enter", "app.run", "", PrAppKeyBindingKind_Normal);
    CHECK(prAppKeymapGeneration(keymap) != generation);
    prAppKeymapBind(keymap, "Cmd Enter", "panel.run", "panel", PrAppKeyBindingKind_Normal);
    generation = prAppKeymapGeneration(keymap);
    prAppKeymapBind(keymap, "Cmd Enter", "app.other", "", PrAppKeyBindingKind_Override);
    CHECK(prAppKeymapGeneration(keymap) != generation);
    prAppKeymapBind(keymap, "Cmd R", "panel.run", "", PrAppKeyBindingKind_Normal);
    REQUIRE(prAppKeymapCount(keymap) == 3);
    PrAppKeyBinding first = prAppKeymapBinding(keymap, 0);
    CHECK(first.commandId == "app.other");
    CHECK(first.kind == PrAppKeyBindingKind_Override);
    CHECK(prAppKeymapBinding(keymap, 1).context == "panel");
    PrAppChord chord{};
    REQUIRE(prAppKeymapChord(keymap, "panel.run", &chord));
    CHECK(chord.key == PrAppKey_Enter);
    CHECK_FALSE(prAppKeymapChord(keymap, "app.run", &chord));
    prAppKeymapDestroy(keymap);
}

TEST_CASE("a binding of text that spells no chord binds nothing, and says so") {
    PrAppKeymap* keymap = prAppKeymapCreate();
    CHECK(prAppKeymapBind(keymap, "Cmd Shift P", "view.palette", "", PrAppKeyBindingKind_Normal));
    CHECK_FALSE(prAppKeymapBind(keymap, "Cmd Nowhere", "app.quit", "", PrAppKeyBindingKind_Normal));
    CHECK_FALSE(prAppKeymapBind(keymap, "", "app.quit", "", PrAppKeyBindingKind_Normal));
    CHECK(prAppKeymapCount(keymap) == 1);
    prAppKeymapDestroy(keymap);
}

TEST_CASE("a chord looks up the command that it is bound to in a context") {
    PrAppKeymap* keymap = prAppKeymapCreate();
    prAppKeymapBind(keymap, "Cmd Enter", "app.run", "", PrAppKeyBindingKind_Normal);
    prAppKeymapBind(keymap, "Cmd Enter", "panel.run", "panel", PrAppKeyBindingKind_Normal);
    CHECK(prAppKeymapCommand(keymap, chordOf("Cmd Enter"), "") == "app.run");
    CHECK(prAppKeymapCommand(keymap, chordOf("Cmd Enter"), "panel") == "panel.run");
    CHECK(prAppKeymapCommand(keymap, chordOf("Cmd Enter"), "other").data == nullptr);
    CHECK(prAppKeymapCommand(keymap, chordOf("Cmd Shift Enter"), "").data == nullptr);
    prAppKeymapDestroy(keymap);
}
