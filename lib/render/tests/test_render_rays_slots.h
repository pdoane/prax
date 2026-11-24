// The slots of the tests' tracer (test_render_rays.slang) on a device without bindless, which C++ binds at and Slang
// declares at. C++ and Slang both compile this file.

#pragma once

// Buffer slots: the scene in buffers (pr/render_rays.slang) and the rays.
#define PR_RENDER_SLOT_RAYS 0
#define TEST_RAYS_SLOT_INPUT 1

// RwBuffer slots: the hits.
#define TEST_RAYS_SLOT_OUTPUT 0
