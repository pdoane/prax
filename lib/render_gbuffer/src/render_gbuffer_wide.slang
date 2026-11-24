// The deferred renderer's wide layout of its G-buffer: the surfaces of the Khronos PBR model without its layers, in
// four targets of 32-bit floats, which hold what the model's shading reads of a surface as the material computed it. It
// stores the library's core glTF type and its unlit type (render_gbuffer_shaders.cmake), whose surfaces keep the
// default dielectric reflection, and serves to compare the renderer with the forward renderer, which shades the same
// surfaces where it draws them. A layout of another set may store the surfaces of its own models in this structure
// beside these, by extensions of their own that write the model's index where this layout does (renderGbufferModel).

#include "pr/render_gbuffer.slang"

struct GbufferWide {
    float4 color : SV_Target0;      // the base color, and the metallic in w
    float4 emission : SV_Target1;   // the emitted radiance times the emission's factor, and the occlusion in w
    float4 normals : SV_Target2;    // the shading normal in xy and the point's own normal in zw, encoded
    float4 material : SV_Target3;   // the roughness, the specular, and the model's index
};

extension RenderPbrSurface : IRenderGbufferSurface {
    RenderGbufferLayout pack(RenderSurfaceInputs inputs, uint model, float emission) {
        GbufferWide stored;
        stored.color = float4(baseColor, metallic);
        stored.emission = float4(emissive * emission, occlusion);
        stored.normals = float4(renderGbufferEncodeNormal(normal), renderGbufferEncodeNormal(inputs.normal));
        stored.material = float4(roughness, specular, float(model), 0);
        return stored;
    }

    static RenderPbrSurface unpack(RenderGbufferLayout stored, inout RenderSurfaceInputs inputs, out float emission) {
        RenderPbrSurface surface = renderPbrSurfaceDefault(renderGbufferDecodeNormal(stored.normals.xy));
        surface.baseColor = stored.color.rgb;
        surface.metallic = stored.color.w;
        surface.emissive = stored.emission.rgb;
        surface.occlusion = stored.emission.w;
        surface.roughness = stored.material.x;
        surface.specular = stored.material.y;
        surface.position = inputs.position;
        inputs.normal = renderGbufferDecodeNormal(stored.normals.zw);
        surface.geometricNormal = inputs.normal;
        emission = 1;
        return surface;
    }
}

uint renderGbufferModel(RenderGbufferLayout stored) {
    return uint(stored.material.z);
}

RenderGbufferLayout renderGbufferLoad(int2 pixel) {
    GbufferWide stored;
    stored.color = renderGbufferTarget(0, pixel);
    stored.emission = renderGbufferTarget(1, pixel);
    stored.normals = renderGbufferTarget(2, pixel);
    stored.material = renderGbufferTarget(3, pixel);
    return stored;
}
