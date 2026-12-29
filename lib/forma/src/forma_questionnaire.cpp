#include "pr/forma_questionnaire.h"

#include "pr/forma_button.h"
#include "pr/forma_kbd.h"
#include "pr/forma_progress.h"
#include "pr/format.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The keys of a questionnaire's parts under it, past the keys of its questions.
constexpr PrUiKey kProgressKey = 1u << 30;
constexpr PrUiKey kActionsKey = kProgressKey + 1;

// The key of a question's written answer under it, past the keys of its choices.
constexpr PrUiKey kWrittenKey = 1u << 30;

// How many shortcuts there are of each kind: the letters from A, and the digits from 1.
constexpr uint32_t kLetters = 26;
constexpr uint32_t kDigits = 9;

// Returns the key of the shortcut `shortcut`, from 1, of `kind`.
char shortcutKey(PrFormaQuestionnaireShortcuts kind, uint32_t shortcut) {
    uint32_t first = kind == PrFormaQuestionnaireShortcuts_Letters ? 'A' : '1';
    return char(first + shortcut - 1);
}

// What a questionnaire keeps: what it shows from round to round, and what its question, choices, written answer and
// actions tell each other in a build, which the questionnaire resets as the build creates it.
struct QuestionnaireKept {
    uint32_t invalid;                       // 1 + the index of the question that shows its error, or 0
    bool focusFirst;                        // focus moves to the first answer of the question that shows next
    PrLayoutNode input;                     // the written answer of the last build, or none
    uint32_t shortcuts;                     // how many choices had a shortcut in the last build

    uint32_t* item;                         // of the build: the questionnaire's
    uint32_t count;
    PrFormaQuestionnaireShortcuts kind;
    uint32_t shortcut;                      // 1 + the shortcut that the user pressed, or 0
    bool back;                              // the user asked for the previous question
    bool advance;                           // the user asked to continue
    bool quietly;                           // ... where the question is valid, and to show nothing otherwise

    PrLayoutNode question;                  // of the build: the question that shows, and its parts
    PrLayoutNode choices;
    PrLayoutNode written;
    PrLayoutNode first;
    PrStringView title;
    PrStringView error;
    uint64_t* chosen;
    bool* PR_NULLABLE skipped;
    bool multiple;
    bool required;
    bool filled;
    uint32_t choiceCount;
    uint32_t shortcutCount;
};

// What a questionnaire and its question provide: the questionnaire.
struct QuestionnaireFrame {
    PrLayoutNode node;
};

// Returns what the questionnaire of `node`, the questionnaire or its question, keeps.
QuestionnaireKept& keptOf(UiBuilder& ui, PrLayoutNode node) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    const QuestionnaireFrame* frame = ui.context<QuestionnaireFrame>(node, 0, &provider);
    PR_ASSERT(frame != nullptr && provider == node);
    return ui.state<QuestionnaireKept>(frame->node);
}

// Returns whether the question that shows is answered.
bool answered(const QuestionnaireKept& kept) {
    return (kept.chosen != nullptr && *kept.chosen != 0) || kept.filled;
}

// Returns whether the question that shows is valid.
bool valid(const QuestionnaireKept& kept) {
    return answered(kept) || (!kept.required && kept.skipped != nullptr && *kept.skipped);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaQuestionnaire(PrUiBuilder* builder, PrLayoutNode parent, PrFormaQuestionnaire questionnaire) {
    PR_ASSERT(questionnaire.item != nullptr && questionnaire.count > 0);
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    UiElement e = ui.div(parent, questionnaire.key).flexCol().gap(s.gap * 3).w(uiFull()).minW(0);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Form, .name = questionnaire.name});
    ui.provide<QuestionnaireFrame>(e.node()) = QuestionnaireFrame{.node = e.node()};
    QuestionnaireKept& kept = ui.state<QuestionnaireKept>(e.node());
    PrLayoutNode input = kept.input;
    kept = QuestionnaireKept{
        .invalid = kept.invalid,
        .focusFirst = kept.focusFirst,
        .shortcuts = kept.shortcuts,
        .item = questionnaire.item,
        .count = questionnaire.count,
        .kind = questionnaire.shortcuts,
    };
    if (*questionnaire.item >= questionnaire.count)
        *questionnaire.item = questionnaire.count - 1;

    // Its progress: which question shows, of how many.
    uint32_t at = *questionnaire.item + 1;
    UiElement progress = ui.div(e, kProgressKey).flexCol().gap(s.gap);
    char buffer[48];
    PrStringView place = formatToBuffer(Span<char>(buffer), "Question {} of {}", at, questionnaire.count);
    ui.div(progress).textSize(s.textSmall).textColor(t.colors.textMuted).text(place);
    float done = float(at) / float(questionnaire.count);
    prFormaProgress(builder, progress.node(), {.value = done, .label = "Questionnaire progress"});

    // Its keys, which a written answer keeps for itself while it has focus.
    bool writing = input != kPrLayoutNodeNone && prUiFocus(context) == input;
    bool rtl = ui.nodeDirection(parent) == PrTextDirection_Rtl;
    PrAppKey toStart = PrAppKey(rtl ? PrAppKey_Right : PrAppKey_Left);
    PrAppKey toEnd = PrAppKey(rtl ? PrAppKey_Left : PrAppKey_Right);
    if (!writing && prUiKeyPressed(context, e.node(), toStart, 0))
        kept.back = true;
    if (!writing && prUiKeyPressed(context, e.node(), toEnd, 0)) {
        kept.advance = true;
        kept.quietly = true;
    }
    if (prUiKeyPressed(context, e.node(), PrAppKey_Enter, kPrAppPrimaryModifier)) {
        kept.advance = true;
        kept.quietly = false;
    }
    if (!writing && questionnaire.shortcuts != PrFormaQuestionnaireShortcuts_None) {
        for (uint32_t shortcut = 1; shortcut <= kept.shortcuts; ++shortcut) {
            PrAppKey key = PrAppKey(shortcutKey(questionnaire.shortcuts, shortcut));
            if (prUiKeyPressed(context, e.node(), key, 0))
                kept.shortcut = shortcut;
        }
    }
    return e.node();
}

PrLayoutNode prFormaQuestion(PrUiBuilder* builder, PrLayoutNode questionnaire, PrFormaQuestion question) {
    PR_ASSERT(question.chosen != nullptr);
    UiBuilder ui(builder);
    QuestionnaireKept& kept = keptOf(ui, questionnaire);
    PR_ASSERT(kept.question == kPrLayoutNodeNone);
    const PrFormaTokens& t = formaTokens(ui, questionnaire);
    const PrFormaSizes& s = t.sizes;
    UiElement e = ui.div(questionnaire, question.key).flexCol().gap(s.gap * 2).minW(0);
    ui.provide<QuestionnaireFrame>(e.node()) = QuestionnaireFrame{.node = questionnaire};
    kept.question = e.node();
    kept.title = question.title;
    kept.error = question.error;
    kept.chosen = question.chosen;
    kept.skipped = question.skipped;
    kept.multiple = question.multiple;
    kept.required = question.required;

    UiElement heading = ui.div(e).flexCol().gap(s.gap * 0.5f);
    ui.div(heading).textSize(s.textSize * 1.15f).semibold().textColor(t.colors.text).text(question.title);
    if (question.description.size > 0)
        ui.div(heading).textSize(s.textSmall).textColor(t.colors.textMuted).text(question.description);
    PrSemanticStateFlags states = 0;
    if (question.required)
        states |= PrSemanticStateFlag_Required;
    if (kept.invalid == *kept.item + 1)
        states |= PrSemanticStateFlag_Invalid;
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_Group,
        .states = states,
        .name = question.title,
        .description = question.description,
    };
    e.semantics(semantics);
    return e.node();
}

PrLayoutNode prFormaQuestionChoice(PrUiBuilder* builder, PrLayoutNode question, PrFormaQuestionChoice choice) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    QuestionnaireKept& kept = keptOf(ui, question);
    PR_ASSERT(kept.question == question && kept.choiceCount < 64 && kept.written == kPrLayoutNodeNone);
    const PrFormaTokens& t = formaTokens(ui, question);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    // The choices are a focus group, whose arrows choose where only one may be chosen.
    if (kept.choices == kPrLayoutNodeNone) {
        UiElement choices = ui.div(question).flexCol().gap(s.gap).focusGroup(PrUiFlag_FocusGroupY, !kept.multiple);
        if (!kept.multiple)
            choices.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_RadioGroup, .name = kept.title});
        kept.choices = choices.node();
    }
    uint32_t index = kept.choiceCount++;
    uint64_t bit = uint64_t(1) << index;
    bool checked = (*kept.chosen & bit) != 0;
    UiElement row = ui.div(kept.choices, index + 1).flex().itemsCenter().gap(s.gap * 1.5f).px(s.padding)
        .py(s.padding * 0.75f).rounded(s.radius).border(1).cursorPointer().transitionColors().pressable().focusable()
        .focusDefault(checked).disabled(choice.disabled);
    bool disabled = row.isDisabled();
    uint32_t shortcut = 0;
    if (!disabled && kept.kind != PrFormaQuestionnaireShortcuts_None) {
        uint32_t limit = kept.kind == PrFormaQuestionnaireShortcuts_Letters ? kLetters : kDigits;
        if (kept.shortcutCount < limit)
            shortcut = ++kept.shortcutCount;
    }
    if (!disabled && kept.first == kPrLayoutNodeNone)
        kept.first = row.node();

    // Space, a click, an arrow that moves here where one is chosen, or the shortcut chooses it, and Enter chooses it
    // and continues.
    bool enter = !disabled && prUiKeyPressed(context, row.node(), PrAppKey_Enter, 0);
    bool activated = !disabled && (prUiActivated(context, row.node()) || (shortcut != 0 && kept.shortcut == shortcut));
    if (activated || (enter && !checked)) {
        formaEditOnce(context, row.node(), [&] {
            if (kept.multiple)
                *kept.chosen ^= bit;
            else
                *kept.chosen = bit;
            if (kept.skipped != nullptr)
                *kept.skipped = false;
        });
        checked = (*kept.chosen & bit) != 0;
    }
    if (enter)
        kept.advance = true;

    bool hovered = !disabled && row.hovered();
    if (checked)
        row.borderColor(c.accent).bg(formaOver(formaFade(c.accent, 0.08f), c.surface));
    else
        row.borderColor(hovered ? c.borderStrong : c.border).bg(hovered ? c.hover : c.surface);
    formaFocusRing(row, t, row.focusVisible());
    if (disabled)
        row.opacity(0.5f).cursorNotAllowed();

    // A ring that a dot fills, or a box that a check fills, then the label, and the shortcut at the end.
    UiElement mark = ui.div(row).flex().itemsCenter().justifyCenter().shrink0().size(s.check).border(1);
    if (kept.multiple)
        mark.rounded(s.radius * 0.6f);
    else
        mark.roundedFull();
    if (checked && kept.multiple) {
        mark.bg(c.accent).borderColor(c.accent).textColor(c.onAccent);
        formaIcon(ui, mark.node(), PrIconKind_Check, s.check * 0.8f);
    } else if (checked) {
        mark.bg(c.surface).borderColor(c.accent);
        ui.div(mark).size(s.check * 0.45f).roundedFull().bg(c.accent);
    } else {
        mark.bg(c.surface).borderColor(c.borderStrong);
    }
    ui.div(row).flex1().minW(0).textColor(c.text).text(choice.label);
    if (shortcut != 0) {
        char key = shortcutKey(kept.kind, shortcut);
        prFormaKbd(builder, row.node(), {.keys = PrStringView(&key, 1)});
    }
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole(kept.multiple ? PrSemanticRole_Checkbox : PrSemanticRole_Radio),
        .states = PrSemanticStateFlag_Checkable | PrSemanticStateFlags(checked ? PrSemanticStateFlag_Checked : 0),
        .actions = PrSemanticActionFlag_Press,
        .name = choice.label,
    };
    row.semantics(semantics);
    return row.node();
}

PrLayoutNode prFormaQuestionInput(PrUiBuilder* builder, PrLayoutNode question, PrFormaQuestionInput input,
        PrFormaTextChange* out) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    QuestionnaireKept& kept = keptOf(ui, question);
    PR_ASSERT(kept.question == question && kept.written == kPrLayoutNodeNone);
    *out = PrFormaTextChange{};
    PrFormaTextField field{
        .key = kWrittenKey,
        .text = input.text,
        .placeholder = input.placeholder,
        .name = input.name.size > 0 ? input.name : kept.title,
        .invalid = kept.invalid == *kept.item + 1,
    };
    PrLayoutNode node = prFormaTextField(builder, question, field, out);
    PrStringView text = out->changed ? out->text : input.text;
    kept.filled = text.size > 0;
    if (out->changed && kept.filled && kept.skipped != nullptr)
        *kept.skipped = false;
    kept.written = node;
    kept.input = node;
    if (kept.first == kPrLayoutNodeNone)
        kept.first = node;
    if (kept.filled && prUiKeyPressed(context, node, PrAppKey_Enter, 0))
        kept.advance = true;
    return node;
}

bool prFormaQuestionnaireActions(PrUiBuilder* builder, PrLayoutNode questionnaire) {
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    QuestionnaireKept& kept = keptOf(ui, questionnaire);
    PR_ASSERT(kept.question != kPrLayoutNodeNone);
    const PrFormaTokens& t = formaTokens(ui, questionnaire);
    const PrFormaSizes& s = t.sizes;
    uint32_t& item = *kept.item;
    bool last = item + 1 == kept.count;
    if (kept.focusFirst && kept.first != kPrLayoutNodeNone)
        prUiSetFocus(context, kept.first);
    kept.focusFirst = false;
    if (answered(kept) && kept.invalid == item + 1)
        kept.invalid = 0;

    // The error of an invalid question is the last of what it shows, which a reader of the screen hears as it shows.
    if (kept.invalid == item + 1) {
        PrStringView error = kept.error.size > 0 ? kept.error : PrStringView("Answer this question to continue.");
        UiElement message = ui.div(kept.question).flex().itemsCenter().gap(s.gap).textSize(s.textSmall)
            .textColor(t.colors.danger);
        formaIcon(ui, message.node(), PrIconKind_Alert, s.icon * 0.85f).shrink0();
        ui.div(message).text(error);
        message.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Alert});
    }

    UiElement row = ui.div(questionnaire, kActionsKey).flex().itemsCenter().gap(s.gap);
    PrFormaButtonStyle quiet{.variant = PrFormaButtonVariant_Ghost};
    PrFormaButtonStyle primary{.variant = PrFormaButtonVariant_Primary};
    bool back = kept.back;
    if (item > 0) {
        PrLayoutNode previous = prFormaButton(builder, row.node(), {.key = 1, .label = "Previous"}, quiet);
        back = back || prFormaActivated(builder, previous);
    }
    ui.div(row).flex1();
    bool skip = false;
    if (!kept.required && kept.skipped != nullptr) {
        PrLayoutNode skipper = prFormaButton(builder, row.node(), {.key = 2, .label = "Skip"}, quiet);
        skip = prFormaActivated(builder, skipper);
    }
    const char* label = last ? "Submit" : "Next";
    PrLayoutNode next = prFormaButton(builder, row.node(), {.key = 3, .label = label}, primary);
    bool advance = kept.advance || prFormaActivated(builder, next);

    bool submitted = false;
    if (back && item > 0) {
        --item;
        kept.invalid = 0;
        kept.focusFirst = true;
    } else if (skip) {
        formaEditOnce(context, row.node(), [&] {
            *kept.skipped = true;
            *kept.chosen = 0;
        });
        kept.invalid = 0;
        if (!last) {
            ++item;
            kept.focusFirst = true;
        }
    } else if (advance && valid(kept)) {
        kept.invalid = 0;
        if (last) {
            submitted = true;
        } else {
            ++item;
            kept.focusFirst = true;
        }
    } else if (advance && !kept.quietly) {
        kept.invalid = item + 1;
        if (kept.first != kPrLayoutNodeNone)
            prUiSetFocus(context, kept.first);
    }
    kept.shortcuts = kept.shortcutCount;
    if (kept.written == kPrLayoutNodeNone)
        kept.input = kPrLayoutNodeNone;
    return submitted;
}
