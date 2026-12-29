#include "pr/draw.h"
#include "pr/draw_filter.h"
#include "pr/draw_glyph.h"
#include "pr/draw_glyph_backend.h"
#include "pr/draw_items.h"
#include "pr/draw_list.h"
#include "pr/draw_lower.h"
#include "pr/draw_place.h"
#include "pr/draw_plan.h"
#include "pr/draw_play.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/draw_translate.h"

int prTestDrawCApi(void);

// The public headers compile as C. A list is recorded and read back and translated, and a ramp is computed.
int prTestDrawCApi(void) {
    int result = 0;
    PrDrawList* list = prDrawListCreate();
    PrDrawTransform scale = {.affine = prDAffine2FromAffine2(prAffine2Scale((PrVec2){2, 2}))};
    PrDrawGeometry rect = prDrawGeometryRect((PrRect){0, 0, 1, 1});
    PrDrawStroke stroke = prDrawStrokeDefault();
    prDrawPushTransform(list, scale);
    prDrawShape(list, rect, (PrDrawPaint){.color = PR_COLOR16(1, 0, 0, 1)});
    prDrawShape(list, rect, (PrDrawPaint){.color = PR_COLOR16(1, 0, 0, 1), .stroke = &stroke});
    prDrawPop(list);
    const PrDrawList* frozen = prDrawListFreeze(list);
    PrDrawItems items = prDrawListItems(frozen);
    PrDrawItem transform = {items.first};
    PrDrawItems children = prDrawItemChildren(transform);
    PrDrawItem fill = {children.first};
    PrDrawItem stroked = prDrawItemNext(fill);
    result |= prDrawItemKind(transform) != PrDrawItemKind_Transform;
    result |= prDrawItemNext(transform).record != items.last;
    result |= prDrawItemGeometry(fill).rect.right != 1 || prDrawItemStroke(fill) != NULL;
    result |= prDrawItemStroke(stroked) == NULL || prDrawItemNext(stroked).record != children.last;
    PrRect bounds = prDrawListFacts(frozen).bounds;
    result |= bounds.left != -4 || bounds.right != 6;
    PrDrawTranslateImageKey key = {.alpha = PrTextureAlpha_Premultiplied, .level = 1};
    result |= key.part != 0 || key.texture.id != 0;
    prDrawListRelease(frozen);

    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PR_COLOR16(1, 0, 0, 1)},
        {.offset = 1, .color = PR_COLOR16(0, 0, 1, 1)},
    };
    PrDrawBrush brush = prDrawBrushLinear((PrVec2){0, 0}, (PrVec2){10, 0}, stops, 2);
    PrDrawRampPiece pieces[5];
    PrColor colors[16];
    uint32_t count = prDrawGradientRamp(&brush, (PrColor){1, 1, 1, 1}, PrColorSpace_Srgb, 4, pieces, colors);
    PrColor middle = prDrawRampColor(&pieces[prDrawRampPieceAt(pieces, count, 0.5f, 0)], colors, 0.5f);
    result |= count != 3 || !(middle.r > 0.4f && middle.r < 0.6f);
    return result;
}
