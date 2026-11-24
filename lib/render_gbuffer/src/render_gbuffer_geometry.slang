// The deferred renderer's G-buffer pass: a draw that computes the material of each visible point of a stored type and
// writes its surface into the G-buffer's targets, as the layout packs it (pr/render_gbuffer.slang).
// pr_render_pass_shaders compiles it with a shader set and a layout, with a vertex shader for each layout of the set's
// material types' attributes and a fragment shader for each variant of a stored type (render_gbuffer_shaders.cmake).

#include "pr/render_gbuffer.slang"

#include "render_gbuffer_frame.slang"

// Returns what the G-buffer holds of a fragment of a material of the type M: the material's surface, packed by the
// layout. A masked material's fragment is dropped where its alpha is below the cutoff.
[ForceInline]
RenderGbufferLayout geometryPixelOf<M : IRenderMaterial>(RenderSurfaceInputs inputs, M.Attributes attributes,
    M.Textures textures) where M.Surface : IRenderGbufferSurface {
    PrRenderMaterialRecord material = renderMaterial(inputs.material);
    M.Surface surface = renderMaterialSurface<M>(material, inputs, attributes, textures);
    uint mode = material.flags & kPrRenderMaterialAlphaMode;
    if (mode == kPrRenderMaterialMask && surface.alpha < material.alphaCutoff)
        discard;
    return surface.pack(inputs, renderVariantModel(material.variant), renderMaterialEmission(material));
}
