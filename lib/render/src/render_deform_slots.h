// The slots of lib/render's deformation (render_deform.slang) on a device without bindless, which C++ binds at and
// Slang declares at. C++ and Slang both compile this file.

#pragma once

// Buffer slots: the mesh's geometry, its skin and its morph targets, and the scene's poses.
#define RENDER_DEFORM_SLOT_VERTICES 0
#define RENDER_DEFORM_SLOT_SKIN 1
#define RENDER_DEFORM_SLOT_MORPHS 2
#define RENDER_DEFORM_SLOT_POSE 3

// RwBuffer slots: the scene's deformed geometry, and its previous positions.
#define RENDER_DEFORM_SLOT_DEFORMED 0
#define RENDER_DEFORM_SLOT_PREVIOUS 1
