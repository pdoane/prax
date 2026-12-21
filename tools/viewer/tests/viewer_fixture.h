// What the viewer's tests share: drawing a source as the viewer's frames do.

#pragma once

#include "pr/app.h"
#include "pr/draw_picture.h"

#include "tools/harness/wait.h"
#include "tools/viewer/documents.h"

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

using namespace harness;

// Runs the source and draws it in a `width` by `height` viewport, as the viewer's frames do, until it has loaded.
// Returns the bounds of its last draw.
inline PrRect drawLoaded(Loaded& source, float width = 600, float height = 800) {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = nullptr;
    waitUntil([&] {
        update(source, 0);
        prDrawPictureRelease(picture);
        prDrawRecorderBegin(recorder);
        draw(source, recorder, width, height, prAppDisplayDefault(), prAppUserPreferencesDefault());
        picture = prDrawRecorderFinish(recorder);
        return loaded(source);
    });
    PrRect bounds = prDrawPictureFacts(picture).bounds;
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
    return bounds;
}

} // namespace viewer

PR_ASSUME_NONNULL_END
