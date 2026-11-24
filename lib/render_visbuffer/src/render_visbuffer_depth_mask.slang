// The visibility buffer renderer's masked depth: the draws that write only the shadow's depth for the materials that
// cut their surface out where their alpha is low. The fragment shader computes the material's surface as every other
// pass does, and keeps the fragment if the surface's alpha reaches the material's cutoff. pr_render_pass_shaders
// compiles it with a shader set, with a vertex and a fragment shader for each layout of the set's material types'
// attributes, and the fragment shader of a layout draws each of the layout's types by the set's dispatch
// (render_visbuffer_shaders.cmake).

#include "render_visbuffer_frame.slang"

// Drops a fragment whose material's alpha at the fragment's point is below the material's cutoff, or, for a blended
// draw of the shadow map, where the surface lets the light pass (renderAlphaStopsLight, renderShadowDither).
void depthMaskPixelOf<P : IRenderPoint>(RenderSurfaceInputs inputs, P point) {
    PrRenderMaterialRecord material = renderMaterial(inputs.material);
    if (!renderAlphaStopsLight(material, point.alpha(material, inputs), renderShadowDither(inputs.position)))
        discard;
}
