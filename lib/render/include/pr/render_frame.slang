// What a frame renderer's shader source owes lib/render's shading library: the functions that give the library's
// ambient functions the data of the frame that a pass draws.
//
// Each function of the library takes what it reads as parameters: the records' buffers, a camera, a shadow, a light,
// the tables (pr/render_records.h). A material type and a shading model call the ambient forms instead, which take none
// of these (pr/render_surface.slang), so that the same material draws in any renderer's pass. An ambient form calls the
// explicit one with what the functions below return.
//
// The library declares the functions and defines none. A renderer's source defines each from its own uniforms and push
// data, anywhere in the source that includes the library, before or after the library's headers. A source that calls no
// ambient form, directly or through a material, defines none of them. The values are those of the pass that calls them:
// a pass that stores no color has an exposure of 1, and one without a shadow has a shadow whose light is
// kPrRenderNoLight.
//
// The lights and the surroundings are not among them: a renderer gives the library's shading the lights of each point
// that it shades (IRenderLights, pr/render_lights.slang) and the point's surroundings (IRenderSurroundings,
// pr/render_surface.slang) as parameters.

#pragma once

#include "pr/render_records.h"

// The handle of the buffer of the renderer's materials' records, which every content's draws name their materials in.
uint renderFrameMaterials();

// The view that the pass draws: kPrRenderViewCamera, or kPrRenderViewLight for the light that casts the shadow.
uint renderFrameView();

// The camera of the view that the pass draws or shades.
PrRenderCameraRecord renderFrameCamera();

// The scene's shadow, and the view of the light that casts it.
PrRenderShadowRecord renderFrameShadow();

// The handle of the texture that holds the tables of the shader set (pr/render_table.slang).
uint renderFrameTables();


// The scene's time in seconds, which the application sets (prRenderSceneTimeSet).
float renderFrameTime();
