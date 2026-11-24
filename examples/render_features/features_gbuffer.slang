// The example's toon model in the deferred renderer's default layout (render_gbuffer_compact.slang), as an application
// stores a model of its own in a layout of the renderer's without changing the layout: the toon surface's fields in the
// compact structure's channels, and the model's index where the layout's other models write theirs.

#include "pr/render_gbuffer.slang"

extension FeaturesToonSurface : IRenderGbufferSurface {
    RenderGbufferLayout pack(RenderSurfaceInputs inputs, uint model, float emission) {
        GbufferCompact stored;
        stored.color = float4(color, bands / 255);
        stored.normal = gbufferCompactEncode(normal);
        stored.own = gbufferCompactEncode(inputs.normal);
        stored.material = float4(0, 0, 0, float(model) / 255);
        stored.emission = float4(highlight, highlightEdge, 0, 0);
        return stored;
    }

    static FeaturesToonSurface unpack(RenderGbufferLayout stored, inout RenderSurfaceInputs inputs,
        out float emission) {
        FeaturesToonSurface surface;
        surface.color = stored.color.rgb;
        surface.alpha = 1;
        surface.normal = gbufferCompactDecode(stored.normal);
        surface.bands = round(stored.color.a * 255);
        surface.highlight = stored.emission.r;
        surface.highlightEdge = stored.emission.g;
        inputs.normal = gbufferCompactDecode(stored.own);
        emission = 1;
        return surface;
    }
}
