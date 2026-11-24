// The deferred renderer's forward surfaces: a draw that computes the material of each visible point of a draw that the
// G-buffer does not hold and shades it in one fragment shader, over what the lighting drew. pr_render_pass_shaders
// compiles it with a shader set, with a vertex shader for each layout of the set's material types' attributes and a
// fragment shader for each variant of a type, each of which shades its type by surfacePixelOf
// (render_gbuffer_shaders.cmake).

#include "pr/render_reproject.slang"

#include "render_gbuffer_frame.slang"

// Returns what a fragment of `material` draws for the radiance and the alpha that its surface was shaded to: the
// radiance as scene-referred linear sRGB times the view's exposure, premultiplied by its alpha. A material that does
// not blend has an alpha of 1. A masked material's fragment is dropped where its alpha is below the cutoff.
float4 surfaceColor(PrRenderMaterialRecord material, float4 shaded) {
    uint mode = material.flags & kPrRenderMaterialAlphaMode;
    if (mode == kPrRenderMaterialMask && shaded.a < material.alphaCutoff)
        discard;
    float alpha = mode == kPrRenderMaterialBlend ? shaded.a : 1.0;
    return float4(shaded.rgb * (alpha * frame.camera.exposure), alpha);
}

// Returns what a fragment draws of a material of the type M, with the attributes that it interpolated and the textures
// that the build fills for the type: the material's surface, shaded by the type's shading model. It is inlined so that
// a type's entry point is its body.
[ForceInline]
float4 surfacePixelOf<M : IRenderMaterial>(RenderSurfaceInputs inputs, M.Attributes attributes, M.Textures textures) {
    PrRenderMaterialRecord material = renderMaterial(inputs.material);
    float3 toEye = renderShadingToEye(frame.camera, inputs);
    // A surface that does not blend is the one that its pixel shows, whose traced shadow the view holds.
    RenderClusterLights lights = gbufferLightsAt(inputs.position);
    if (frame.areaShadows != 0 && (material.flags & kPrRenderMaterialAlphaMode) != kPrRenderMaterialBlend) {
        float2 pixel = renderReprojectPixel(renderClipPoint(frame.camera.view, inputs.position),
            frame.camera.targetExtent.xy);
        lights.areaVisibility = prGpuGet<Texture2D<float>>(frame.areaShadows).Load(int3(int2(pixel), 0));
    }
    return surfaceColor(material, renderShadeAlpha(renderMaterialSurface<M>(material, inputs, attributes, textures),
        inputs, toEye, renderMaterialEmission(material), lights, gbufferSurroundingsAt(inputs, toEye)));
}
