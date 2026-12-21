// The conversation: its page, shown in a window's slot through the window's compositor.

#include "pr/file.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_font.h"

#include "examples/agent_harness/conversation.h"
#include "examples/agent_harness/transcript.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/kit_fixture.h"

#include "tools/harness/test.h"

using namespace harness;

namespace {

// A session of one prompt and its answer, as Claude Code writes it.
constexpr const char* kSession =
    R"({"type":"user","uuid":"u1","message":{"role":"user","content":"Hello from the user"}})"
    "\n"
    R"({"type":"assistant","uuid":"a1","parentUuid":"u1","message":{"id":"m1","role":"assistant",)"
    R"("content":[{"type":"text","text":"An answer from the assistant"}]}})"
    "\n";

// Returns the number of pixels of `rgba`, kRenderWidth by kRenderHeight, that differ from the first pixel, which shows
// the canvas where nothing covers it.
uint32_t drawnPixels(const Array<uint8_t>& rgba) {
    uint32_t drawn = 0;
    for (size_t i = 4; i < rgba.count(); i += 4)
        drawn += prMemEquals(rgba.data() + i, rgba.data(), 4) ? 0 : 1;
    return drawn;
}

} // namespace

TEST_CASE("a conversation that a window shows draws its page in the slot that it places") {
    KitFixture fixture;
    fixture.background = PrKitBackground_None;
    String path = format("{}/conversation_session.jsonl", testFolder());
    REQUIRE(prFileWrite(systemFiles(), path, prStringBytes(kSession)));
    Transcript transcript;
    REQUIRE(transcript.load(systemFiles(), path));
    REQUIRE(transcript.conversation.count() == 2);

    PrTextFontDesc fontDesc{.set = fixture.fonts, .style = prFontStyleDefault()};
    PrTextFont* font = prTextFontCreate(&fontDesc);
    Conversation conversation;
    conversation.start(systemClock());
    conversation.openPage(font, fixture.shaper, nullptr, nullptr, fixture.compositor);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, fixture.fonts);
    conversation.setTheme(theme);
    conversation.show(ConversationModel{.transcript = &transcript});
    fixture.build = [&](PrLayoutNode root) { conversation.place(fixture.kit, root, 1); };

    // Nothing is placed in the first frame's tree, so the page shows from the frame after the slot is laid out.
    for (uint32_t i = 0; i < 4; ++i) {
        conversation.runTasks();
        fixture.frame();
    }
    Array<uint8_t> rgba;
    REQUIRE(fixture.render(&rgba));
    // The page's text covers part of the slot, which is otherwise the canvas.
    CHECK(drawnPixels(rgba) > 100);

    conversation.closePage();
    prTextFontRelease(font);
}
