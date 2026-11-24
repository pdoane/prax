// The tests' toon model in the deferred renderer's wide layout (render_gbuffer_wide.slang), as an application stores a
// model of its own in a layout of the renderer's without changing the layout: the toon surface's fields in the wide
// structure's channels, and the model's index where the layout's other models write theirs.

#include "pr/render_gbuffer.slang"

extension TestToonSurface : IRenderGbufferSurface {
    RenderGbufferLayout pack(RenderSurfaceInputs inputs, uint model, float emission) {
        GbufferWide stored;
        stored.color = float4(color, bands);
        stored.emission = float4(highlight, ambient);
        stored.normals = float4(renderGbufferEncodeNormal(normal), renderGbufferEncodeNormal(inputs.normal));
        stored.material = float4(highlightEdge, 0, float(model), 0);
        return stored;
    }

    static TestToonSurface unpack(RenderGbufferLayout stored, inout RenderSurfaceInputs inputs, out float emission) {
        TestToonSurface surface;
        surface.color = stored.color.rgb;
        surface.alpha = 1;
        surface.normal = renderGbufferDecodeNormal(stored.normals.xy);
        surface.bands = stored.color.w;
        surface.ambient = stored.emission.w;
        surface.highlight = stored.emission.rgb;
        surface.highlightEdge = stored.material.x;
        inputs.normal = renderGbufferDecodeNormal(stored.normals.zw);
        emission = 1;
        return surface;
    }
}
