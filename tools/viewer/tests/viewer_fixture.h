// What the viewer's tests share: drawing a source as the viewer's frames do.

#pragma once

#include "pr/app.h"
#include "pr/draw_list.h"

#include "tools/harness/wait.h"
#include "tools/viewer/documents.h"

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

using namespace harness;

// Runs the source and draws it in a `width` by `height` viewport, as the viewer's frames do, until it has loaded.
// Returns the bounds of its last draw.
inline PrRect drawLoaded(Loaded& source, float width = 600, float height = 800) {
    const PrDrawList* frozen = nullptr;
    waitUntil([&] {
        update(source, 0);
        prDrawListRelease(frozen);
        PrDrawList* list = prDrawListCreate();
        draw(source, list, width, height, prAppDisplayDefault(), prAppUserPreferencesDefault());
        frozen = prDrawListFreeze(list);
        return loaded(source);
    });
    PrRect bounds = prDrawListFacts(frozen).bounds;
    prDrawListRelease(frozen);
    return bounds;
}

} // namespace viewer

PR_ASSUME_NONNULL_END
