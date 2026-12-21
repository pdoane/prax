// The engines that compare/draw renders each drawing with. Prax's renderers render lib/draw's plays themselves; every
// other engine is a format of lib/draw's translator walk (pr/draw_translate.h), which draws what the engine has a form
// of through it, lowers what it lacks into what it has, and rasterizes the rest with Prax's CPU renderer.

#pragma once

#include "pr/draw.h"
#include "pr/draw_lower.h"
#include "pr/draw_renderer.h"
#include "pr/draw_translate.h"
#include "pr/geom.h"
#include "pr/pixels.h"

#include <memory>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace draw_compare {

// An engine, which renders plays onto premultiplied BGRA pixels in memory over what they hold.
class Engine {
public:
    virtual ~Engine() = default;

    // Renders the play over the pixels, whose units are the root's.
    virtual void render(const PrDrawPlay& play, PrPixels pixels) = 0;

    // The images that the last render drew from what the walk rasterized with Prax: the items that the engine drew
    // through Prax instead of drawing them itself. Zero for Prax's own renderers.
    virtual uint32_t rasterized() const { return 0; }
};

// An engine of the translator walk: the format's hooks draw on the engine, and what the format lacks rasterizes with
// `rasterizer`, Prax's CPU renderer on the memory device whose textures the plays draw. Counts the images of rasterized
// texels that each render draws.
class TranslatedEngine : public Engine {
public:
    // Takes `rasterizer`, which the translator rasterizes with.
    TranslatedEngine(PrDrawRenderer* rasterizer) : rasterizer_(rasterizer) {}
    ~TranslatedEngine() override;

    uint32_t rasterized() const override { return rasterized_; }

protected:
    // Creates the translator over `format`, whose hooks the subclass sets. The root's units are target pixels.
    void start(const PrDrawTranslateFormat& format);

    // Draws the play through the format over `area` of the root's space, counting what it rasterizes.
    void walk(const PrDrawPlay& play, PrRect area);

    // Counts an image that the walk rasterized, which a format's image hook sees as texels of no texture.
    void countImage(const PrDrawTranslateImage& image) {
        if (image.key.texture.id == 0)
            ++rasterized_;
    }

private:
    PrDrawRenderer* rasterizer_;
    PrDrawTranslator* PR_NULLABLE translator_ = nullptr;
    uint32_t rasterized_ = 0;
};

// Creates the Blend2D engine, rasterizing with `rasterizer`, which it takes.
std::unique_ptr<Engine> createBlend2d(PrDrawRenderer* rasterizer);

// Creates the CoreGraphics engine, rasterizing with `rasterizer`, which it takes. Only macOS has it.
std::unique_ptr<Engine> createCoreGraphics(PrDrawRenderer* rasterizer);

// Writes the stops that paint the brush's gradient times `color` (straight alpha) from 0 to 1, for an engine that
// interpolates straight colors between stops and extends the end stops (prDrawGradientStops).
void gradientStops(const PrDrawBrush& brush, PrColor color, std::vector<PrDrawGradientStop>& out);

// Writes `pixels` of the image, converted to premultiplied BGRA, into `out`, which holds the image's extent.
void imageToBgra(const PrDrawTranslateImage& image, PrPixels out);

} // namespace draw_compare

PR_ASSUME_NONNULL_END
