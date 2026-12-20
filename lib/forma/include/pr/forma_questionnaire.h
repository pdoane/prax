// Forma's questionnaire: questions asked one at a time, each answered by choices or in words, which the user steps
// through, skips where a question allows it, and submits.

#pragma once

#include "pr/forma.h"
#include "pr/forma_text_field.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The keys that choose a question's choices: none, the letters from A, or the digits from 1, in the order of the
// choices that are not disabled.
enum {
    PrFormaQuestionnaireShortcuts_None,
    PrFormaQuestionnaireShortcuts_Letters,
    PrFormaQuestionnaireShortcuts_Numbers,
};
typedef uint8_t PrFormaQuestionnaireShortcuts;

// A questionnaire: its key, its name, which a reader of the screen hears, the index of the question that shows, which
// the questionnaire moves as the user steps through it, how many questions it asks, and the keys that choose choices.
typedef struct PrFormaQuestionnaire {
    PrUiKey key;
    PrStringView name;
    uint32_t* item;
    uint32_t count;
    PrFormaQuestionnaireShortcuts shortcuts;
} PrFormaQuestionnaire;

// Creates a questionnaire, with its progress above, and returns it, where the caller creates the question that shows,
// the one at *item (prFormaQuestion), and then the questionnaire's actions (prFormaQuestionnaireActions). While focus
// is in it and not in a written answer, the arrow toward the start steps to the previous question, and the arrow toward
// the end to the next, if the question that shows is valid. The primary modifier with Enter continues from anywhere in
// it, as Next or Submit does.
PrLayoutNode prFormaQuestionnaire(PrUiBuilder* builder, PrLayoutNode parent, PrFormaQuestionnaire questionnaire);

// A question: its key, its title, which names it, what describes it, which says whether it is required, the message
// that shows while it is invalid, or none for forma's, the choices that are chosen, a bit each in the order of its
// choices, whether the user skipped it, for a question that is not required, or none, whether more than one choice may
// be chosen, and whether it requires an answer.
typedef struct PrFormaQuestion {
    PrUiKey key;
    PrStringView title;
    PrStringView description;
    PrStringView error;
    uint64_t* chosen;
    bool* PR_NULLABLE skipped;
    bool multiple;
    bool required;
} PrFormaQuestion;

// Creates the question that shows in `questionnaire`, and returns it, where the caller creates its choices, at most 64
// (prFormaQuestionChoice), and its written answer (prFormaQuestionInput). It is answered while a choice is chosen or
// its written answer has text, and it is valid while it is answered, or skipped. An answer ends a skip.
PrLayoutNode prFormaQuestion(PrUiBuilder* builder, PrLayoutNode questionnaire, PrFormaQuestion question);

// A choice of a question: its label, and whether it is disabled.
typedef struct PrFormaQuestionChoice {
    PrStringView label;
    bool disabled;
} PrFormaQuestionChoice;

// Creates the next choice of `question`, and returns it. Up and Down move between the choices, and choose the choice
// that they move to where only one may be chosen. Space chooses it, or where several may, chooses or unchooses it;
// Enter chooses it and continues. Its shortcut chooses it as Space does.
PrLayoutNode prFormaQuestionChoice(PrUiBuilder* builder, PrLayoutNode question, PrFormaQuestionChoice choice);

// The written answer of a question: its text, its name, or none for the question's title, and its placeholder.
typedef struct PrFormaQuestionInput {
    PrStringView text;
    PrStringView name;
    PrStringView placeholder;
} PrFormaQuestionInput;

// Creates the written answer of `question`, after its choices, writes what the user did to its text to `out`, as a text
// field does (prFormaTextField), and returns it. Enter continues while it has text.
PrLayoutNode prFormaQuestionInput(PrUiBuilder* builder, PrLayoutNode question, PrFormaQuestionInput input,
    PrFormaTextChange* out);

// Creates the actions of `questionnaire`, below the question that shows: Previous, but on the first question; Skip, on
// a question that does not require an answer; and Next, or Submit on the last question. Next and Submit check that the
// question is valid. If it is, Next steps to the next question, and Submit returns true. If not, the question shows its
// error, and focus moves to its first answer. Each step moves focus to the first answer of the question that then
// shows. A questionnaire steps forward only past valid questions, so that all of them are valid as Submit returns true.
bool prFormaQuestionnaireActions(PrUiBuilder* builder, PrLayoutNode questionnaire);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
