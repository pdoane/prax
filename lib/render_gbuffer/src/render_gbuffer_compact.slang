// The deferred renderer's default layout of its G-buffer: the surfaces of the Khronos PBR model without its layers, in
// five targets of 24 bytes a pixel. It stores the library's core glTF type and its unlit type, whose surfaces keep the
// default dielectric reflection (render_gbuffer_shaders.cmake).
//
// The emission is stored, in half floats, rather than added to the lit color by the pass that writes the G-buffer: the
// lighting then shades the whole surface as every renderer does (renderShade), and an application's later passes see
// the emission apart from the light. Both normals are stored, each in two channels of 16 bits: the shading normal, and
// the point's own normal, which places the point in a light's shadow on the side of the surface that faces the light. A
// normal map that turns the one far from the other moves a shadow's edge where the lighting took one for the other.

#include "pr/render_gbuffer.slang"

struct GbufferCompact {
    float4 color : SV_Target0;      // the base color, and the metallic in alpha (Rgba8Srgb)
    float4 normal : SV_Target1;     // the shading normal, encoded into 0 to 1 (Rg16)
    float4 own : SV_Target2;        // the point's own normal, encoded into 0 to 1 (Rg16)
    float4 material : SV_Target3;   // the roughness, the occlusion, the specular, and the model's index / 255 (Rgba8)
    float4 emission : SV_Target4;   // the emitted radiance times the emission's factor (Rgba16F)
};

// Returns a unit vector as a target of the compact layout holds it, in its first two channels.
float4 gbufferCompactEncode(float3 n) {
    return float4(renderGbufferEncodeNormal(n) * 0.5 + 0.5, 0, 0);
}

// Returns the unit vector that a target of the compact layout holds.
float3 gbufferCompactDecode(float4 stored) {
    return renderGbufferDecodeNormal(stored.xy * 2 - 1);
}

extension RenderPbrSurface : IRenderGbufferSurface {
    RenderGbufferLayout pack(RenderSurfaceInputs inputs, uint model, float emission) {
        GbufferCompact stored;
        stored.color = float4(baseColor, metallic);
        stored.normal = gbufferCompactEncode(normal);
        stored.own = gbufferCompactEncode(inputs.normal);
        stored.material = float4(roughness, occlusion, specular, float(model) / 255);
        stored.emission = float4(emissive * emission, 0);
        return stored;
    }

    static RenderPbrSurface unpack(RenderGbufferLayout stored, inout RenderSurfaceInputs inputs, out float emission) {
        RenderPbrSurface surface = renderPbrSurfaceDefault(gbufferCompactDecode(stored.normal));
        surface.baseColor = stored.color.rgb;
        surface.metallic = stored.color.a;
        surface.roughness = stored.material.r;
        surface.occlusion = stored.material.g;
        surface.specular = stored.material.b;
        surface.emissive = stored.emission.rgb;
        surface.position = inputs.position;
        inputs.normal = gbufferCompactDecode(stored.own);
        surface.geometricNormal = inputs.normal;
        emission = 1;
        return surface;
    }
}

uint renderGbufferModel(RenderGbufferLayout stored) {
    return uint(round(stored.material.a * 255));
}

RenderGbufferLayout renderGbufferLoad(int2 pixel) {
    GbufferCompact stored;
    stored.color = renderGbufferTarget(0, pixel);
    stored.normal = renderGbufferTarget(1, pixel);
    stored.own = renderGbufferTarget(2, pixel);
    stored.material = renderGbufferTarget(3, pixel);
    stored.emission = renderGbufferTarget(4, pixel);
    return stored;
}
