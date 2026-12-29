// Forma's message: a row of a conversation, with its sender's avatar, a header above its bubbles, and a footer below
// them.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A message: its key, whether it sits at the end of the line, as the user's own messages do, the header above it, as
// its sender's name, or none, the name whose initials its avatar shows, or none for no avatar, and whether it leaves
// the room of an avatar that it does not show, as the earlier messages of a group whose last shows the avatar.
typedef struct PrFormaMessage {
    PrUiKey key;
    bool end;
    PrStringView header;
    PrStringView avatar;
    bool avatarRoom;
} PrFormaMessage;

// Creates a message, as wide as its parent gives it, which a reader of the screen hears as an article named by its
// header, or else its avatar's name, and returns its content, a column below its header where the caller creates its
// bubbles (prFormaBubble). The avatar is at the message's side, level with the bottom of its content.
PrLayoutNode prFormaMessage(PrUiBuilder* builder, PrLayoutNode parent, PrFormaMessage message);

// Creates the footer of the message whose content is `content`, below it at the message's side, and returns it, where
// the caller creates its status or its actions.
PrLayoutNode prFormaMessageFooter(PrUiBuilder* builder, PrLayoutNode content);

// Creates a column of consecutive messages from one sender, closer together than the messages around them, and returns
// it.
PrLayoutNode prFormaMessageGroup(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
