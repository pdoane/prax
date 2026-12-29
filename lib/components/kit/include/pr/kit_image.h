// Studio Kit's images: pictures fitted into their boxes. A picture is an image's texture source, a texture on the GPU
// device that renders the window, such as the color of a 3D view, or a drawing, such as a page of a document.

#pragma once

#include "pr/draw.h"
#include "pr/kit.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How an image fills its box. The fit never changes the box's size.
enum {
    PrKitImageFit_Fill,             // stretched over the box; the image's ratio is not kept
    PrKitImageFit_Contain,          // the whole image, as large as fits, with the ratio kept
    PrKitImageFit_Cover,            // the whole box, cropping the image, with the ratio kept
    PrKitImageFit_None,             // the image's own size, cropped by the box
    PrKitImageFit_ScaleDown,        // as Contain, but never larger than the image's own size
};
typedef uint8_t PrKitImageFit;

// The content of an image widget: the image that it shows, and the timeline that an image whose picture changes plays
// on, such as a video that its client pauses while it waits for more of its bytes. A zero timeline plays the image on
// the texture cache's own timeline of it. The image is shown upright, as its orientation says
// (PrTextureDesc::orientation).
typedef struct PrKitImage {
    PrUiKey key;
    const PrTextureSource* image;
    PrTextureTimeline timeline;
} PrKitImage;

// The style of an image widget: the image fitted into its box as `fit` says, at `alignX` and `alignY` in the room that
// the fit leaves or crops (Start, Center or End; Auto centers), in a box that `place` places in its parent. A box with
// no size of its own takes the image's size, a px for each pixel.
typedef struct PrKitImageStyle {
    PrKitImageFit fit;
    PrKitAlign alignX;
    PrKitAlign alignY;
    PrKitPlace place;
} PrKitImageStyle;

// Creates an image widget under `parent`.
PrLayoutNode prKitImage(PrKit* kit, PrLayoutNode parent, PrKitImage image, PrKitImageStyle style);

// The content of an avatar: a circle that represents a person. If `image` is given, it fills the circle. Otherwise the
// circle shows the initials of `name` on a background color chosen by `seed`, so the same seed always gives the same
// color. The initials are the first characters of the first and last words of the name, which ASCII whitespace
// separates, with ASCII letters in uppercase.
typedef struct PrKitAvatar {
    PrUiKey key;
    PrStringView name;
    uint64_t seed;
    const PrTextureSource* PR_NULLABLE image;
} PrKitAvatar;

// The style of an avatar: its diameter in px, or zero for 32.
typedef struct PrKitAvatarStyle {
    float size;
} PrKitAvatarStyle;

// Creates an avatar under `parent`.
PrLayoutNode prKitAvatar(PrKit* kit, PrLayoutNode parent, PrKitAvatar avatar, PrKitAvatarStyle style);

// The content of a texture widget: a texture (PrTexture) on the device that renders the window's list, which the widget
// holds while it shows it.
//
// The widget draws what the texture holds when the list renders. A texture that the application renders into every
// frame therefore shows each frame's texels, if the application sets it again after each render (prTextureSet), which
// counts the change, and asks for each frame. Such a texture animates (PrTextureFlag_Animates).
typedef struct PrKitTexture {
    PrUiKey key;
    const PrTexture* texture;
} PrKitTexture;

// Creates a texture widget under `parent`. It is styled as an image widget is. The texture is fitted into its box and
// clipped to it. It is layered, scrolled and clipped with the rest of the tree, as any image is.
PrLayoutNode prKitTexture(PrKit* kit, PrLayoutNode parent, PrKitTexture texture, PrKitImageStyle style);

// The content of a drawing widget: a list drawn over `extent`, from the origin, such as a page of a document that a
// list of thumbnails shows, over `background`, which fills the extent, as a page's paper, unless it is transparent.
// Without a list, the widget shows the background alone, as for a page not drawn yet.
typedef struct PrKitDrawing {
    PrUiKey key;
    const PrDrawList* PR_NULLABLE list;
    PrVec2 extent;
    PrColor background;
} PrKitDrawing;

// Creates a drawing widget under `parent`, which holds a reference to the list while it shows it. It is styled as an
// image widget is, whose image is `extent` px. The widget shows the list as a list source (prDrawSourceList): a
// renderer renders the list once at the size that the widget shows it, and draws that rendering while the list and the
// size stay the same, so that a drawing of much detail, shown small, costs an image's draw in each frame.
PrLayoutNode prKitDrawing(PrKit* kit, PrLayoutNode parent, PrKitDrawing drawing, PrKitImageStyle style);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
