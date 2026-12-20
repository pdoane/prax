// Forma's text, in the roles that a view's text takes.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a run of text is in a view: its title, the heading of a section, a control's label, the body, or a caption, each
// in its own size, weight and color. A title and a heading are headings to a screen reader.
enum {
    PrFormaTextRole_Body,
    PrFormaTextRole_Title,
    PrFormaTextRole_Heading,
    PrFormaTextRole_Label,
    PrFormaTextRole_Caption,
};
typedef uint8_t PrFormaTextRole;

// The text, its role, and whether it is shown in the muted color whatever its role.
typedef struct PrFormaText {
    PrStringView text;
    PrFormaTextRole role;
    bool muted;
} PrFormaText;

// Creates a block of text in its role, which wraps, and returns its node.
PrLayoutNode prFormaText(PrUiBuilder* builder, PrLayoutNode parent, PrFormaText text);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
