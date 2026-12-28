// The pages of motion.

#include "examples/ui_features/pages_motion.h"

#include "pr/count_of.h"
#include "pr/string.h"

#include "examples/ui_features/theme.h"

namespace ui_features {

namespace {

// A call that styles a sample's element.
struct Styled {
    const char* code;
    void (*apply)(UiElement& e);
};

// A call that styles a sample's element in one of two states: at rest, or moved.
struct Moving {
    const char* code;
    void (*apply)(UiElement& e, bool moved);
};

// A box moved by a transition: it slides along its track, turns from one tone to another, and grows its shadow.
void slide(UiElement& e, bool moved) {
    e.size(40).rounded(8).bg(moved ? kTones[1][1] : kTones[0][1]).translateX(moved ? 120 : 0);
    if (moved)
        e.shadowLg();
}

// Samples of a box styled as each call says, at rest or moved, on a track.
void moving(UiBuilder& ui, PrLayoutNode parent, const Moving* calls, uint32_t count, bool moved) {
    for (uint32_t i = 0; i < count; ++i) {
        UiElement s = sample(ui, parent, calls[i].code, 220, 80).justifyStart();
        UiElement e = ui.div(s);
        calls[i].apply(e, moved);
    }
}

// The transforms' samples: a box `size` px square over its outline at rest, so that what moves shows. The outline is
// the box's parent, and so holds the perspective that the box is seen through, `distance` px away, or none for 0.
UiElement transformed(UiBuilder& ui, PrLayoutNode stage, uint32_t tone, float size = 64, float distance = 0) {
    UiElement ghost = ui.div(stage).relative().size(size).rounded(4).border(1).borderDashed().borderColor(kGuide);
    if (distance > 0)
        ghost.perspective(distance);
    return box(ui, ghost, tone, "Box").absolute().inset(-1).size(size).opacity(0.9f);
}

} // namespace

void pageTransitions(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Transitions",
        "Properties that move to their new values over time. Press the button to move every sample, or hover over the cards.");

    UiElement controls = section(ui, page, "State");
    UiElement r = row(ui, controls);
    if (button(ui, r, f.moved ? "Move back" : "Move"))
        f.moved = !f.moved;

    static const Moving kProperties[] = {
        {".transition()", [](UiElement& e, bool m) { e.transition().duration(500); slide(e, m); }},
        {".transitionColors()", [](UiElement& e, bool m) { e.transitionColors().duration(500); slide(e, m); }},
        {
            ".transitionOpacity()",
            [](UiElement& e, bool m) { e.transitionOpacity().duration(500); slide(e, m); e.opacity(m ? 0.3f : 1); },
        },
        {".transitionShadow()", [](UiElement& e, bool m) { e.transitionShadow().duration(500); slide(e, m); }},
        {
            ".transitionTransform()",
            [](UiElement& e, bool m) { e.transitionTransform().duration(500); slide(e, m); },
        },
        {".transitionAll()", [](UiElement& e, bool m) { e.transitionAll().duration(500); slide(e, m); e.w(m ? 64 : 40); }},
        {
            ".transition() width",
            [](UiElement& e, bool m) { e.transition().duration(500); slide(e, m); e.w(m ? 64 : 40); },
        },
        {".transitionNone()", [](UiElement& e, bool m) { e.transitionNone(); slide(e, m); }},
        {
            ".transitionProperty(Colors | Transform)",
            [](UiElement& e, bool m) {
                e.transitionProperty(PrUiTransitionFlag_Colors | PrUiTransitionFlag_Transform).duration(500);
                slide(e, m);
            },
        },
    };
    moving(ui, samples(ui, section(ui, page, "Properties")), kProperties, countOf(kProperties), f.moved);

    static const Moving kDurations[] = {
        {".duration(75)", [](UiElement& e, bool m) { e.transition().duration(75); slide(e, m); }},
        {".duration(150)", [](UiElement& e, bool m) { e.transition().duration(150); slide(e, m); }},
        {".duration(300)", [](UiElement& e, bool m) { e.transition().duration(300); slide(e, m); }},
        {".duration(700)", [](UiElement& e, bool m) { e.transition().duration(700); slide(e, m); }},
        {".duration(1500)", [](UiElement& e, bool m) { e.transition().duration(1500); slide(e, m); }},
        {".delay(500)", [](UiElement& e, bool m) { e.transition().duration(300).delay(500); slide(e, m); }},
    };
    moving(ui, samples(ui, section(ui, page, "Duration and delay")), kDurations, countOf(kDurations), f.moved);

    static const Moving kEasings[] = {
        {".easeLinear()", [](UiElement& e, bool m) { e.transition().duration(1000).easeLinear(); slide(e, m); }},
        {".easeIn()", [](UiElement& e, bool m) { e.transition().duration(1000).easeIn(); slide(e, m); }},
        {".easeOut()", [](UiElement& e, bool m) { e.transition().duration(1000).easeOut(); slide(e, m); }},
        {".easeInOut()", [](UiElement& e, bool m) { e.transition().duration(1000).easeInOut(); slide(e, m); }},
        {
            ".ease(uiCubicBezier(...))",
            [](UiElement& e, bool m) {
                e.transition().duration(1000).ease(uiCubicBezier(0.68, -0.6, 0.32, 1.6));
                slide(e, m);
            },
        },
    };
    moving(ui, samples(ui, section(ui, page, "Easing")), kEasings, countOf(kEasings), f.moved);

    static const Styled kHovers[] = {
        {".hoverBg(c)", [](UiElement& e) { e.hoverBg(kTones[0][1]).hoverText(kPanel); }},
        {".hoverScale(1.1f)", [](UiElement& e) { e.hoverScale(1.1f); }},
        {".hoverOpacity(0.5f)", [](UiElement& e) { e.hoverOpacity(0.5f); }},
        {".hover(shadowXl, translateY)", [](UiElement& e) { e.hover([](UiElement& h) { h.shadowXl().translateY(-4); }); }},
        {".activeScale(0.95f)", [](UiElement& e) { e.activeScale(0.95f).activeBg(kTones[0][0]); }},
    };
    UiElement hovers = samples(ui, section(ui, page, "Under the pointer"));
    for (const Styled& h : kHovers) {
        UiElement s = sample(ui, hovers, format(".transition(){}", h.code), 200, 104);
        UiElement card = ui.div(s).px(16).py(12).rounded(8).bg(kPanel).border(1).borderColor(kBorder).textSm()
            .cursorPointer().transition().shadowSm();
        h.apply(card);
        card.text("Hover me");
    }
}

void pageAnimations(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Animations",
        "Animations that the compositor plays with no build: those that repeat while the element shows, a track of "
            "keyframes, and elements that animate in and out.");

    UiPathPart arc[] = {{"M12 3a9 9 0 1 0 9 9", 2.5f}};
    UiElement animations = samples(ui, section(ui, page, "Animations"));
    UiElement s = sample(ui, animations, ".animateSpin()", 200, 120);
    UiPath spinner{.parts = arc, .viewBox = PrVec2{24, 24}, .color = kAccent};
    ui.path(s, spinner).size(40).animateSpin();
    s = sample(ui, animations, ".animatePing()", 200, 120);
    UiElement dot = ui.div(s).relative().size(16);
    ui.div(dot).absolute().inset(0).roundedFull().bg(kTones[1][1]).animatePing();
    ui.div(dot).absolute().inset(0).roundedFull().bg(kTones[1][2]);
    s = sample(ui, animations, ".animatePulse()", 200, 120);
    UiElement skeleton = ui.div(s).w(140).flexCol().gap(8).animatePulse();
    ui.div(skeleton).h(12).rounded(4).bg(kGuide);
    ui.div(skeleton).h(12).w(100).rounded(4).bg(kGuide);
    ui.div(skeleton).h(12).w(120).rounded(4).bg(kGuide);
    s = sample(ui, animations, ".animateBounce()", 200, 120);
    box(ui, s, 2, "↓").size(36).roundedFull().animateBounce();

    // A fade between full and a fifth opacity, back and forth every 1.2 seconds, from the timeline's start.
    static const PrLayoutKeyframe kFade[] = {
        {.offset = 0, .opacity = 1, .easing = prLayoutEasingLinear()},
        {.offset = 1, .opacity = 0.2f},
    };
    PrLayoutTrack track{
        .effect = PrLayoutEffect_Opacity,
        .playback = prLayoutPlaybackDefault(),
        .timing = prLayoutEffectTimingDefault(),
        .keyframes = kFade,
        .keyframeCount = countOf(kFade),
    };
    track.playback.startTime = 0;
    track.timing.duration = 1200;
    track.timing.iterations = kPrF64Infinity;
    track.timing.direction = PrLayoutPlaybackDirection_Alternate;
    s = sample(ui, animations, ".animate(track)", 200, 120);
    box(ui, s, 4, "Fades").px(12).animate(track);

    UiElement away = section(ui, page, "In and out");
    UiElement r = row(ui, away);
    if (button(ui, r, f.shown ? "Animate out" : "Animate in")) {
        f.shown = !f.shown;
        f.toggled = ui.time();
    }
    UiElement places = samples(ui, away);
    PrStringView call = ".animateIn(animation, {.opacity = 0, .scale = 0.8f})";
    if (!f.shown)
        call = ".animateOut(animation, {.opacity = 0, .translateY = 24})";
    s = sample(ui, places, call, 360, 120);
    UiElement card = box(ui, s, 2, "A card").w(160).h(64);
    if (!prClockTimeIsNone(f.toggled)) {
        UiAnimation animation{.start = f.toggled, .duration = 400, .ease = UiEase_Out};
        if (f.shown)
            card.animateIn(animation, UiAway{.opacity = 0, .scale = 0.8f});
        else
            card.animateOut(animation, UiAway{.opacity = 0, .translateY = 24});
    }
    note(ui, away, "An element that animates out holds where the animation ends until its build no longer makes it; "
        "this one stays in the tree, unseen, until it animates in again.");

    UiElement reduced = samples(ui, section(ui, page, "Reduced motion"));
    s = sample(ui, reduced, ".motionSafe(animateSpin)", 240, 120);
    ui.path(s, spinner).size(40).motionSafe([](UiElement& e) { e.animateSpin(); });
    s = sample(ui, reduced, ".motionReduce(animatePulse)", 240, 120);
    ui.path(s, spinner).size(40).animateSpin().motionReduce([](UiElement& e) { e.animatePulse(); });
    note(ui, reduced, "With the system's setting to reduce motion, the first spinner stops and the second pulses.");
}

void pageTransforms(Features&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Transforms",
        "Rotation, scale, skew and translation about an origin, which compose in a fixed order whatever order the "
            "calls come in.");

    static const Styled kRotations[] = {
        {".rotate(15)", [](UiElement& e) { e.rotate(15); }},
        {".rotate(45)", [](UiElement& e) { e.rotate(45); }},
        {".rotate(-30)", [](UiElement& e) { e.rotate(-30); }},
        {".rotate(180)", [](UiElement& e) { e.rotate(180); }},
    };
    static const Styled kScales[] = {
        {".scale(0.75f)", [](UiElement& e) { e.scale(0.75f); }},
        {".scale(1.25f)", [](UiElement& e) { e.scale(1.25f); }},
        {".scaleX(1.5f)", [](UiElement& e) { e.scaleX(1.5f); }},
        {".scaleY(0.5f)", [](UiElement& e) { e.scaleY(0.5f); }},
        {".scaleX(-1)", [](UiElement& e) { e.scaleX(-1); }},
    };
    static const Styled kSkews[] = {
        {".skew(12)", [](UiElement& e) { e.skew(12); }},
        {".skewX(20)", [](UiElement& e) { e.skewX(20); }},
        {".skewY(-12)", [](UiElement& e) { e.skewY(-12); }},
    };
    static const Styled kTranslations[] = {
        {".translate(16, 8)", [](UiElement& e) { e.translate(16, 8); }},
        {".translateX(uiPct(50))", [](UiElement& e) { e.translateX(uiPct(50)); }},
        {".translateY(-16)", [](UiElement& e) { e.translateY(-16); }},
        {".translate(uiPct(-25), uiPct(25))", [](UiElement& e) { e.translate(uiPct(-25), uiPct(25)); }},
    };
    struct Group {
        const char* title;
        const Styled* calls;
        uint32_t count;
    };
    const Group kGroups[] = {
        {"Rotate", kRotations, countOf(kRotations)},
        {"Scale", kScales, countOf(kScales)},
        {"Skew", kSkews, countOf(kSkews)},
        {"Translate", kTranslations, countOf(kTranslations)},
    };
    uint32_t tone = 0;
    for (const Group& g : kGroups) {
        UiElement group = samples(ui, section(ui, page, g.title));
        for (uint32_t i = 0; i < g.count; ++i) {
            UiElement e = transformed(ui, sample(ui, group, g.calls[i].code, 180, 128), tone);
            g.calls[i].apply(e);
        }
        tone = (tone + 1) % 6;
    }

    static const Styled kOrigins[] = {
        {".originCenter()", [](UiElement& e) { e.originCenter(); }},
        {".originTop()", [](UiElement& e) { e.originTop(); }},
        {".originTopRight()", [](UiElement& e) { e.originTopRight(); }},
        {".originRight()", [](UiElement& e) { e.originRight(); }},
        {".originBottomRight()", [](UiElement& e) { e.originBottomRight(); }},
        {".originBottom()", [](UiElement& e) { e.originBottom(); }},
        {".originBottomLeft()", [](UiElement& e) { e.originBottomLeft(); }},
        {".originLeft()", [](UiElement& e) { e.originLeft(); }},
        {".originTopLeft()", [](UiElement& e) { e.originTopLeft(); }},
        {".origin(16, 48)", [](UiElement& e) { e.origin(16, 48); }},
    };
    UiElement origins = samples(ui, section(ui, page, "Origin, with .rotate(30)"));
    for (const Styled& o : kOrigins) {
        UiElement e = transformed(ui, sample(ui, origins, o.code, 180, 128), 4).rotate(30);
        o.apply(e);
    }

    UiElement boxes = samples(ui, section(ui, page, "Reference box, with .rotate(30).originTopLeft()"));
    static const Styled kBoxes[] = {
        {".transformBox(BorderBox)", [](UiElement& e) { e.transformBox(PrLayoutTransformBox_BorderBox); }},
        {".transformBox(ContentBox)", [](UiElement& e) { e.transformBox(PrLayoutTransformBox_ContentBox); }},
    };
    for (const Styled& b : kBoxes) {
        UiElement e = transformed(ui, sample(ui, boxes, b.code, 180, 128), 3).border(12).borderColor(kTones[3][2])
            .rotate(30).originTopLeft();
        b.apply(e);
    }

    UiElement order = samples(ui, section(ui, page, "Composition"));
    UiElement e = transformed(ui, sample(ui, order, ".translateX(24).rotate(45).scale(0.75f)", 260, 128), 5);
    e.translateX(24).rotate(45).scale(0.75f);
    e = transformed(ui, sample(ui, order, ".scale(0.75f).rotate(45).translateX(24)", 260, 128), 5);
    e.scale(0.75f).rotate(45).translateX(24);
    note(ui, order, "Both compose as translate, then rotate, then scale, so they match.");
}

void pageTransforms3d(Features& f, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "3D transforms", "Rotation about each axis and depth, seen through a perspective.");

    UiElement controls = section(ui, page, "Angle");
    static const PrStringView kAngles[] = {"0°", "30°", "60°", "150°"};
    static const float kDegrees[] = {0, 30, 60, 150};
    segmented(ui, row(ui, controls), kAngles, countOf(kAngles), &f.angle);
    float a = kDegrees[f.angle];

    struct Turned {
        const char* code;
        void (*apply)(UiElement& e, float a);
    };
    static const Turned kTurns[] = {
        {".rotateX(a)", [](UiElement& e, float a) { e.rotateX(a); }},
        {".rotateY(a)", [](UiElement& e, float a) { e.rotateY(a); }},
        {".rotateZ(a)", [](UiElement& e, float a) { e.rotateZ(a); }},
        {".rotateX(a).rotateY(a)", [](UiElement& e, float a) { e.rotateX(a).rotateY(a); }},
        {".translateZ(-60).rotateY(a)", [](UiElement& e, float a) { e.translateZ(-60).rotateY(a); }},
        {".scaleZ(2).rotateX(a)", [](UiElement& e, float a) { e.scaleZ(2).rotateX(a).translateZ(10); }},
        {".backfaceHidden().rotateY(a)", [](UiElement& e, float a) { e.backfaceHidden().rotateY(a); }},
        {".backfaceVisible().rotateY(a)", [](UiElement& e, float a) { e.backfaceVisible().rotateY(a); }},
    };
    UiElement turns = samples(ui, section(ui, page, "Under .perspective(400) on the parent"));
    uint32_t tone = 0;
    for (const Turned& t : kTurns) {
        UiElement e = transformed(ui, sample(ui, turns, t.code, 200, 144), tone, 80, 400);
        t.apply(e, a);
        tone = (tone + 1) % 6;
    }

    UiElement perspective = samples(ui, section(ui, page, "Perspective"));
    static const float kDistances[] = {150, 400, 1000};
    for (float d : kDistances)
        transformed(ui, sample(ui, perspective, format(".perspective({})", d), 200, 144), 1, 80, d).rotateY(a);
    struct Origin {
        const char* code;
        UiLength x;
        UiLength y;
    };
    static const Origin kOrigins[] = {
        {".perspectiveOrigin(0, 0)", 0, 0},
        {".perspectiveOrigin(uiFull(), uiFull())", uiFull(), uiFull()},
    };
    for (const Origin& o : kOrigins) {
        UiElement s = sample(ui, perspective, o.code, 260, 144);
        UiElement ghost = ui.div(s).relative().size(80).rounded(4).border(1).borderDashed().borderColor(kGuide)
            .perspective(300).perspectiveOrigin(o.x, o.y);
        box(ui, ghost, 2, "Box").absolute().inset(-1).size(80).opacity(0.9f).rotateX(a);
    }

    UiElement style = samples(ui, section(ui, page, "Descendants"));
    static const Styled kStyles[] = {
        {".transform3d()", [](UiElement& e) { e.transform3d(); }},
        {".transformFlat()", [](UiElement& e) { e.transformFlat(); }},
    };
    for (const Styled& st : kStyles) {
        UiElement s = sample(ui, style, st.code, 240, 160);
        UiElement card =
            ui.div(ui.div(s).perspective(500)).size(96).rounded(6).bg(kTones[4][0]).border(1).borderColor(kTones[4][2])
            .rotateY(a);
        st.apply(card);
        box(ui, card, 4, "child").size(64).m(16).translateZ(40).rotateX(30);
    }
}

} // namespace ui_features
