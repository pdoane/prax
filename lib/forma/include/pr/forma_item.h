// Forma's item: a row that shows one thing, as a person, a file or a setting, with a picture of it, its title and
// description, and what to do with it.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The look of an item: on the surface it is on, outlined, or on a muted fill.
enum {
    PrFormaItemVariant_Plain,
    PrFormaItemVariant_Outlined,
    PrFormaItemVariant_Muted,
};
typedef uint8_t PrFormaItemVariant;

// A list of items, and its name.
typedef struct PrFormaItemGroup {
    PrUiKey key;
    PrStringView name;
} PrFormaItemGroup;

// Creates a list of items, and returns it. The caller creates its items in it, with separators between them if it wants
// them (prFormaSeparator).
PrLayoutNode prFormaItemGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaItemGroup group);

// An item: its key, its look, its size, regular or small, and whether the whole item is a link, which takes focus and
// activates (prFormaActivated), as an item that opens what it shows.
typedef struct PrFormaItem {
    PrUiKey key;
    PrFormaItemVariant variant;
    PrFormaSize size;
    bool link;
} PrFormaItem;

// Creates an item, and returns it. The caller creates its parts in it, in the order that they show: its media, its text
// and its actions. An item in a group is one of the group's list. A link's parts are what the link shows, and take no
// focus, as nothing that takes focus belongs inside a link: its actions are such as a chevron that says where it leads.
PrLayoutNode prFormaItem(PrUiBuilder* builder, PrLayoutNode parent, PrFormaItem item);

// The media of an item: its key, and the icon that it shows in a soft square, or none for media that the caller
// creates, as an avatar or an image.
typedef struct PrFormaItemMedia {
    PrUiKey key;
    PrIconKind icon;
} PrFormaItemMedia;

// Creates the media at the start of `item`, and returns it.
PrLayoutNode prFormaItemMedia(PrUiBuilder* builder, PrLayoutNode item, PrFormaItemMedia media);

// The text of an item: its key, its title, and its description, which shows two lines at most.
typedef struct PrFormaItemText {
    PrUiKey key;
    PrStringView title;
    PrStringView description;
} PrFormaItemText;

// Creates the text of `item`, which takes the room that its media and actions leave, and returns it. The caller may
// create more in it after the description.
PrLayoutNode prFormaItemText(PrUiBuilder* builder, PrLayoutNode item, PrFormaItemText text);

// Creates the place at the end of `item` where the caller creates what to do with it, as buttons, a badge or a switch,
// and returns it.
PrLayoutNode prFormaItemActions(PrUiBuilder* builder, PrLayoutNode item, PrUiKey key);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
