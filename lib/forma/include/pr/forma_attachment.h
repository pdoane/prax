// Forma's attachment: a file or an image that a message carries or that the user attaches to one, with its name, what
// it is, how its upload goes, and the actions on it.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Where an attachment is: attached, ready to upload, uploading, processed once uploaded, or failed, as its description
// says why.
enum {
    PrFormaAttachmentState_Done,
    PrFormaAttachmentState_Idle,
    PrFormaAttachmentState_Uploading,
    PrFormaAttachmentState_Processing,
    PrFormaAttachmentState_Error,
};
typedef uint8_t PrFormaAttachmentState;

// An attachment: its key, its name, what it is, as its kind and size, or how its upload goes, the icon of its kind, or
// none for a file's, the image that it shows in place of the icon, as its thumbnail, or none, where it is, its size,
// whether its media is above its text, as in a row of thumbnails, and what activating it does, as "Preview report.pdf",
// or none for an attachment that is no control.
typedef struct PrFormaAttachment {
    PrUiKey key;
    PrStringView title;
    PrStringView description;
    PrIconKind icon;
    const PrTextureSource* PR_NULLABLE image;
    PrFormaAttachmentState state;
    PrFormaSize size;
    bool vertical;
    PrStringView open;
} PrFormaAttachment;

// Creates an attachment and returns it. One that opens is opened by a press of all of it but its actions, which come
// after it in the order of focus. While it uploads or is processed its name pulses, and a failed one shows the danger
// color, and its description says why.
PrLayoutNode prFormaAttachment(PrUiBuilder* builder, PrLayoutNode parent, PrFormaAttachment attachment);

// Returns whether the user opened `attachment` since the last build, as prFormaActivated says of a control. One with
// nothing to open is never opened.
bool prFormaAttachmentOpened(PrUiBuilder* builder, PrLayoutNode attachment);

// Creates the actions of `attachment` at its end, and returns them, where the caller creates its buttons, as one that
// removes it, each named for its action and the attachment, as "Remove report.pdf".
PrLayoutNode prFormaAttachmentActions(PrUiBuilder* builder, PrLayoutNode attachment);

// A group of attachments: its key, and its name, which a reader of the screen hears.
typedef struct PrFormaAttachmentGroup {
    PrUiKey key;
    PrStringView name;
} PrFormaAttachmentGroup;

// Creates a row of attachments, a list that scrolls across, which Tab reaches while it scrolls, and returns it, where
// the caller creates its attachments.
PrLayoutNode prFormaAttachmentGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaAttachmentGroup group);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
