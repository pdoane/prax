// Studio Kit's profile chooser.

#include "pr/kit_input.h"
#include "pr/kit_profile.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/ui.h"

#include "tools/harness/kit_fixture.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A chooser of two profiles, whose caller keeps the new name and records the profile chosen.
struct Chooser {
    KitFixture f;
    String newName;
    String problem;
    String chosen;
    uint32_t choices = 0;

    Chooser() {
        static const PrStringView kNames[] = {"Personal", "Work"};
        f.build = [this](PrLayoutNode root) {
            PrLayoutNode node = prKitProfileChooser(f.kit, root, {
                .key = 1,
                .names = kNames,
                .nameCount = 2,
                .newName = newName,
                .nameValid = [](PrStringView name) { return !prStringContains(name, "/"); },
                .nameHint = "No slashes.",
                .problem = problem,
            });
            PrStringView text{};
            if (prKitTextChanged(f.kit, node, &text))
                newName = text;
            PrStringView name{};
            if (prKitProfileChosen(f.kit, node, &name)) {
                chosen = name;
                ++choices;
            }
        };
        f.frame();
    }

    // Returns true if a text node of the chooser shows `text`.
    bool shows(PrStringView text) const {
        return showsIn(f.root, text);
    }

    bool showsIn(PrLayoutNode node, PrStringView text) const {
        if (prLayoutNodeKind(f.tree, node) == PrLayoutNodeKind_Text && prLayoutNodeText(f.tree, node) == text)
            return true;
        for (PrLayoutNode child = prLayoutNodeFirstChild(f.tree, node); child != kPrLayoutNodeNone;
                child = prLayoutNodeNextSibling(f.tree, child)) {
            if (showsIn(child, text))
                return true;
        }
        return false;
    }

    // Moves focus forward `count` times, from the first control.
    void tab(uint32_t count) {
        for (uint32_t i = 0; i < count; ++i) {
            f.key(PrAppKey_Tab);
            f.frame();
        }
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a profile chooser opens a profile that the user picks") {
    Chooser c;
    CHECK(c.choices == 0);
    // The profiles come first, in their order.
    c.tab(2);
    c.f.key(PrAppKey_Enter);
    c.f.frame();
    CHECK(c.choices == 1);
    CHECK(c.chosen == "Work");
}

TEST_CASE("a profile chooser creates a profile under a name that can name one, and says what a name holds") {
    Chooser c;
    c.tab(3);
    REQUIRE(prUiFocus(c.f.ui) != kPrLayoutNodeNone);
    // A name that cannot name a profile creates nothing.
    c.f.type("a/b");
    c.f.frame();
    CHECK(c.newName == "a/b");
    CHECK(c.shows("No slashes."));
    c.f.key(PrAppKey_Enter);
    c.f.frame();
    CHECK(c.choices == 0);
    // The spaces around a name are not part of it.
    c.newName = " Test ";
    c.f.frame();
    c.f.key(PrAppKey_Enter);
    c.f.frame();
    CHECK(c.choices == 1);
    CHECK(c.chosen == "Test");
}

TEST_CASE("a profile chooser creates a profile under the name typed in the round that chooses it") {
    Chooser c;
    c.tab(3);
    REQUIRE(prUiFocus(c.f.ui) != kPrLayoutNodeNone);
    c.f.type("A");
    c.f.frame();
    // A longer name, and Enter, in one round: the caller takes the new text before it reads the choice.
    c.f.type(" much longer profile name");
    c.f.key(PrAppKey_Enter);
    c.f.frame();
    CHECK(c.choices == 1);
    CHECK(c.chosen == "A much longer profile name");
}

TEST_CASE("a profile chooser says why the profile chosen last did not open") {
    Chooser c;
    CHECK_FALSE(c.shows("The profile Work is open in another window."));
    c.problem = "The profile Work is open in another window.";
    c.f.frame();
    CHECK(c.shows("The profile Work is open in another window."));
    // The profiles stay to choose from.
    c.tab(2);
    c.f.key(PrAppKey_Enter);
    c.f.frame();
    CHECK(c.chosen == "Work");
}
