# Rendering in 3D

Prax draws 3D with four libraries. `lib/render` holds what every frame draws from and draws no frame: meshes, textures,
materials and environments on a GPU device, scenes of instances and lights, the shading functions, and the interface
between content and a renderer. `lib/render_forward`, `lib/render_visbuffer` and `lib/render_gbuffer` are frame
renderers: each adds the passes of a frame's views to a render graph ([gpu.md](gpu.md#render-graph)). The headers state
each call's contract. This file covers what the parts are for and what they promise each other.

## Composition

Most engines own the frame and offer hooks into it. Prax composes the other way, and the rest of this file follows from
five decisions.

- **The application owns the frame.** It builds a graph each frame, calls a frame renderer for its views, adds passes
  of its own that read the textures that the renderer returns, and records the graph. No library owns a window, a swap
  chain, a camera's controls or a frame loop.
- **A frame renderer is a library.** It is one function that composes a frame's passes in the order that it chooses.
  How passes fit together is an opinion, and a renderer states its opinion in plain code. An application that agrees
  uses the renderer as it is. One that does not copies the library and changes it. A renderer includes only
  `lib/render`'s public headers, so a copy needs nothing that the original had.
- **The shader is in charge.** Materials, shading models and geometry are Slang functions behind three interfaces. A
  renderer's entry points call them, and the build compiles a renderer's passes against the application's own
  materials. A pass that an application adds to its copy of a renderer calls the same functions.
- **Content is a parameter of the frame.** A renderer draws the contents that its description names and knows no kind
  of content. Meshes are one kind. An application writes others, such as a terrain, and each renderer draws them
  unchanged. The views, the lights, the environment and the time are parameters too.
- **What changes often is an input.** The deferred renderer takes the layout of its G-buffer from the application's
  build, so changing a target or a format is not a reason to copy the renderer.

Two kinds of application follow. One wants 3D to work and accepts a renderer's set of features: it calls a renderer,
adds its own materials and its own content, and draws its own passes before and after. The other wants every decision:
it copies a renderer, and still has the materials, the shading functions, the content and the shader build.

### The levels of a frame

A frame has work at three levels, and a resource belongs to one of them.

| level | lives | holds |
| --- | --- | --- |
| application | as long as the device | a renderer and its scenes, a frame renderer's pipelines, a content's own object |
| frame | one frame, known once every view is | deformed vertices, the lights, a shadow map, a terrain's detail |
| view | one view of one frame | what the view sees of each content, its targets |

- **A frame renderer takes every view of a frame in one call.** Work at the frame's level needs the views before any of
  them is drawn: a shadow is fitted to what the views see, and a terrain prepares the detail that each view will ask
  for. So a renderer does not draw one view for each call, and it does not detect a second call.
- **The levels are the structure of a renderer's function.** Its frame-level resources are locals above a loop over the
  views, and its view-level resources are locals inside the loop. A helper takes the graph's textures and buffers that
  it reads as parameters and returns those that it makes.
- **Work that is not one renderer's is the caller's.** The application prepares each content once in a frame for each
  graph (`prRenderContentPrepare`), and passes the frame state to every renderer that draws it. Two renderers then
  draw one scene in one frame, and neither knows of the other.
- **A resource that outlives a frame for one view** belongs to the view (`PrRenderView`, `pr/render_view.h`), an
  object that the application keeps for each view and steps once a frame (`prRenderViewFrame`). The step's result
  names the view in each renderer's description of it. A renderer keeps its histories in the view by name: the path
  tracer's sum of samples, the denoiser's sums and surfaces. A history continues while each frame uses it at the same
  extent with the same key, and begins again otherwise, or at a camera cut (`prRenderViewReset`). A pass that cannot
  follow a change of the scene puts the renderer's revision (`prRenderRevision`) in its key, as the path tracer does.

## Responsibilities

- **A scene is flat records in world space**: instances and lights, and an environment. There is no hierarchy, no
  entity system and no simulation. A producer, such as a loader of glTF, a game's own storage or an editor, owns the
  structure and writes the records.
- **Meshes, textures, materials and environments are resources of the renderer**, apart from scenes. A scene refers
  to them by id, and several scenes share them.
- **A scene's lights are a light set**, retained on the device. The scene keeps its lights' records in a buffer, which
  it uploads again only when an update changes a light (`prRenderSceneFrameLights`). A renderer's description names
  the scene whose lights light the frame (`lights`), and reads them there by the buffer's handle, so a frame copies no
  light. Any scene is a light set: an application lights one scene's contents with the lights of another, a scene of
  lights alone, and a stage adds its sun to the scene that it presents. A light set has no limit of lights.
- **A scene's environment and time are values that the application passes.** A frame renderer reads neither from a
  scene. The application reads them (`prRenderSceneFrameEnvironment`, `prRenderSceneTime`) and passes them, or passes
  its own.
- **The records and the shaders' functions are published.** An application's own passes read the scene's records, and
  its own shaders call the library's materials and shading models.
- **Content that is not an instance of a mesh**, such as terrain, hair or a volume, is a kind of content that the
  application writes ([Content](#content)). The scene is not a host for plugins.

`lib/render` does not load files, decode images or process geometry. A loader gives it vertices in its layout, textures,
material descriptions and an environment's image or sky.

**Space is `lib/geom`'s.** The world is right-handed with y up, and a camera looks along its negative z axis. An
instance's transform and a joint's matrix are a `PrAffine3`, a part's bounds and the sphere that a light's shadows
cover are a `PrSphere`, and a camera's matrices are the ones that `prMatrix4LookAt` and
`prMatrix4PerspectiveProjection` return: depth is reversed, 1 at the near distance and 0 infinitely far, with no far
plane. A producer that has a `PrMatrix4` takes its top three rows with `prAffine3FromMatrix4`.

## Objects and lifetimes

Everything is named by a small integer id, as `lib/gpu` names its resources. Zero is none.

| object | made by | lives until |
| --- | --- | --- |
| renderer (`PrRender`) | `prRenderCreate`, over a device that is ready, with a shader set | `prRenderDestroy` |
| shader set (`PrRenderShaderSet`) | the build, by `pr_render_shaders` | the program ends |
| frame renderer (`PrRenderForward` and the others) | its `Create` call, over a renderer, with its shaders for the renderer's set | its `Destroy` call |
| pipeline | a frame renderer, when a pass first draws with it | the frame renderer's `Destroy` call |
| mesh, texture, material, environment | its `Create` call, on any thread | its `Destroy` call |
| scene | `prRenderSceneCreate` | `prRenderSceneDestroy` |
| meter | `prRenderMeterCreate`, on any thread | `prRenderMeterDestroy` |
| instance, light | an update of their scene | an update removes them, or the scene is destroyed |
| an instance's deformed vertices | the frame after an update gives the instance a pose | the instance is removed, or its mesh has no data that deforms |
| update (`PrRenderUpdate`) | `prRenderUpdateBegin` | its commit or its discard |
| a content's state for a frame and for a view (`PrRenderContent`, `PrRenderContentView`) | the content's own call, and a renderer's selection for a view | the frame's graph is begun again |
| the textures that a view's passes write | a frame renderer's `Add` call | the frame's graph is begun again |

- **An id is valid at once.** Creating a resource, and adding an instance or a light to an update, return an id that
  other calls may name before the object has data or the update is committed.
- **An id names one object at a time.** A destroyed or removed object's id is given out again only after a frame has
  applied the destruction, so no frame draws a new object under an old reference by accident of timing. An object that
  still refers to a destroyed one is the application's to remove.
- **An id is a record's index.** An instance's id indexes the scene's instance records, and a material's id indexes
  the materials' records. Record zero of the materials is the neutral material that stands in for a missing one.
- **A lost device means every object is made again.** The application destroys the renderer, makes one on the new
  device, and fills it as it did at start-up. The renderer holds no data that survives a device. The host moves its
  texture cache to the new device, and the textures' sources realize there again as the new renderer asks for them.

## The update model

**Rendering never waits.** A frame draws what has arrived and stands in for what has not:

- An instance whose mesh has no data is not drawn.
- A texture that a material names and that has no texels yet reads as one texel of a stand-in value, which the
  material's type declares for that texture. A destroyed texture reads the same. For the Khronos PBR type the stand-ins
  are a white base color, a rough dielectric (roughness 1 and metallic 0, in the channels that glTF reads), the flat
  normal, no occlusion and no emission. So a surface whose images are still loading is never a metal for want of them,
  never glows by its emissive factor alone, and its normal is the mesh's own. The unlit type's stand-in is white.
- A texture that a material does not name is another case: it reads as white, so that the material's factor shows
  alone, as glTF specifies.
- A material that is not set, or that was destroyed, draws as a rough gray.
- An environment without light, and a scene without an environment, are black.

Filling an empty renderer piece by piece is therefore one path for start-up, for streaming and for recovery from a
lost device.

**Everything takes effect at a frame boundary**, which is `prRenderFrameBegin`:

- A resource's data is copied and its GPU objects are made by the call that sets it, on the caller's thread. The frames
  that begin after the call draw it.
- A scene changes only through updates. An update is a transaction: a producer begins it, fills it, and commits it.
  A frame draws all of an update's changes or none of them. Updates that are committed before a frame begins apply in
  the order of their commits.
- Each instance keeps the transform that it had in the frame before, as its previous transform, for passes that need
  motion. An instance that deforms keeps where each of its vertices was, too.

**Threads.** Any thread creates, sets and destroys resources, and begins and commits updates. One thread at a time
fills one update, and several updates of a scene may be open at once. One thread at a time builds frames. A loader on
another thread therefore never shows half of what it loads, and it takes no lock that a frame waits on for longer than
a queue's swap.

**Bulk forms exist for the paths that run every frame.** One call sets the transforms of many instances, and one call
sets every joint of an instance's skin. A pass of the application's may also write the instance records on the GPU
(`prRenderSceneInstanceBuffer`). The renderer then does not see those transforms on the CPU, where it orders blended
draws and fits the shadow map.

## Building a frame

```c
prGpuGraphBegin(graph);
prRenderFrameBegin(render);                     // the frame boundary

// The frame's contents, each prepared once for the graph. The scene's mesh content was created once, with the scene
// (prRenderMeshContentCreate), and a mesh content reads no area of interest.
PrRenderContentFrame* contents[] = {prRenderContentPrepare(content, graph, NULL, 0)};


PrRenderForwardViewDesc view = prRenderForwardViewDescDefault();
view.camera = prCameraLookAt(eye, target, prCameraPerspective(fov, aspect, nearDistance));
view.extent = extent;

PrRenderForwardDesc desc = prRenderForwardDescDefault();
desc.contents = contents;
desc.contentCount = 1;
desc.lights = scene;                            // the light set: here the scene's own lights
desc.environment = prRenderSceneFrameEnvironment(render, scene);
desc.time = prRenderSceneTime(render, scene);
desc.views = &view;
desc.viewCount = 1;
PrRenderForwardViewTextures textures;
prRenderForwardAdd(forward, graph, &desc, &textures);

// The application's own pass shows the view: here, over the swap chain's texture, with lib/draw's 2D after it.
PrGpuGraphPass pass = prGpuGraphAddPass(graph, &displayPass, drawDisplay, context);
prGpuGraphUseTexture(graph, pass, textures.color, PrGpuAccessFlag_FragmentRead);

prGpuGraphRecord(graph, commands);
```

- **One call adds a frame's views of its contents.** The description names the contents, the light set, the
  environment, the time and the views, and the call writes each view's textures. The other renderers take the same
  description with their own options: the visibility-buffer renderer has no sample count, and the deferred renderer
  returns the G-buffer's targets beside the color and the depth.
- **A view's color is scene-referred linear sRGB** times the view's exposure, in half floats, at one sample per pixel.
  The application decides what happens to it next: a pass of its own, or the display draw.
- **A frame may add several views**: two eyes, a reflection, an editor's viewports. The passes that the views share,
  such as the shadow map's, are added once.
- **The graph decides what runs.** A view whose color no pass reads is not drawn: the graph skips its passes, and the
  shadow map's passes if no recorded view reads the map.
- **The graph is the meeting point.** A renderer imports the device's buffers that it reads and holds each as a local.
  An import of a buffer that the frame already imported returns the same buffer of the graph, so a content, a renderer
  and a pass of the application's each import what they use, and the graph orders them by one resource.
- **The display draw** (`prRenderDisplayDraw`) draws a view's color into a pass of the application's, scaled, tone
  mapped and encoded as `lib/draw`'s targets hold color: extended sRGB, encoded. `lib/draw`'s 2D then composes over it
  in the same pass, and the application's usual mapping to its display follows ([draw.md](draw.md)). With the display's
  headroom, highlights keep values above SDR white, and every color up to diffuse white stays where an SDR display
  shows it.

## Content

Content is what a frame renderer draws. A renderer takes an array of contents' frame states and calls each through
one interface (`pr/render_content.h`). It does not know the kind of any of them.

- **A content is a retained object.** The application creates it once, as it creates a renderer, and destroys it
  (`prRenderContentDestroy`). What it draws stays on the device between frames: a mesh content draws its scene's
  records, which updates change.
- **The mesh content draws a scene's instances.** `prRenderMeshContentCreate` makes one for a scene. It is an object of
  its own rather than a part of the scene, so that every kind of content has the same life, and a scene may be drawn
  by several, as by two windows' graphs.
- **An application writes other kinds** against `pr/render_content_backend.h`. The terrain of
  `examples/render_features` is one, in about 450 lines of C++ and Slang.
- **The application prepares each content once in a frame for each graph**, with one call for every kind
  (`prRenderContentPrepare`). The call adds the content's work for the frame to the graph, such as deforming a scene's
  meshes or choosing a terrain's detail, and returns the content's state for the frame (`PrRenderContentFrame`), which
  lives in the graph's memory. The application passes the state to each renderer that draws the content.
- **A content learns the frame's areas of interest in that call.** An area of interest (`PrRenderArea`) is a frustum
  and the size of a pixel in it. Each view is one, and the volume of a light's shadow is another. A terrain chooses its
  detail from them.
- **A renderer asks a content four things.** For each view, it asks the content to select what the view sees. For each
  pass, it asks the content to declare what the pass reads, and to draw its opaque, masked or blended draws. For the
  shadow map, it asks for the bounds of what casts shadows.
- **A content brings no pipeline.** For each draw, the content asks the pass for a pipeline by the draw's geometry,
  its material's variant and its culling. The renderer makes that pipeline with its own states, formats and uniforms.
- **A pass selects its draws by the pipelines that it gives.** A content skips a draw that gets no pipeline. The
  deferred renderer's first pass gives a pipeline only for the material types that its G-buffer stores.
- **A draw's push data is the content's.** The geometry's shader reads it. What belongs to the renderer, such as the
  view, is in the renderer's uniforms.
- **Each content orders its own blended draws.** A renderer draws its contents in the order of the array, so the
  blended draws of two contents are not sorted against each other.
- **The mesh content issues one indirect draw for each of the scene's draws**, in each pass, whether or not the cull
  kept it. A view's cost therefore grows with the scene's draws, not with what the view sees.

## Geometry

A geometry is the Slang side of a kind of content (`pr/render_geometry.slang`).

- **A geometry implements `IRenderGeometry`**: its vertex stage, and the point of its surface that a fragment shows.
- **A point gives a material its attributes by semantic.** A material type declares sets of texture coordinates and
  colors. The mesh geometry fetches them from a vertex layout. A terrain computes its texture coordinates from the
  world position. An attribute that a geometry does not give takes the fallback that the type declares.
- **`IRenderGeometryTriangles` is optional.** A geometry that implements it can find a pixel's triangle again away
  from the draw, from the words that its vertex stage wrote. The visibility-buffer renderer needs this, and draws no
  geometry without it.
- **A shader set declares its geometries** beside its material types, with `GEOMETRY <Kind> STRUCT <structure>`. Every
  set has `Mesh`. The build then compiles each renderer's passes for each geometry and each material type that the
  geometry draws. The renderer does not change.
- **The mesh is a special case in the build.** It has one geometry for each vertex layout, because each layout fetches
  different attributes. Every other kind has one geometry.

## Frame renderers

| library | devices | where a surface is shaded | samples per pixel |
| --- | --- | --- | --- |
| `lib/render_forward` | every device | in its own draw, after a pass that draws depth alone | 1, 2, 4 or 8 |
| `lib/render_visbuffer` | with bindless | once for each pixel, from the triangle that the pixel shows | 1 |
| `lib/render_gbuffer` | with bindless | once for each pixel, from the surface that the G-buffer stores | 1 |
| `lib/render_pathtrace` | with bindless | at each vertex of paths through a ray scene | any, over frames |

What the three rasterizers share:

- **Blended draws are drawn forward**, after the opaque and masked draws, from the farthest to the nearest.
- **A blended draw casts the shadow of what it covers.** The shadow map's draw keeps a fragment where the surface's
  alpha is above a number that varies from texel to texel (interleaved gradient noise), so the filter of the map passes
  the part of the light that the surface does not cover, as the path tracer does (`renderAlphaStopsLight`). A probe
  ray meets the surface at random in the same proportion. A material that reads the scene behind it casts no shadow:
  it transmits the light that it passes.
- **A material that reads the scene behind it is drawn with the blended draws**, whatever its alpha mode. Before them,
  the renderer copies the view's color into a texture and blurs each of its levels from the one before. The renderer
  makes that texture only for a view that has such a draw.
- **One directional light casts shadows**, through one shadow map: the first light of the light set that asks to,
  which the set's records on the CPU name (`PrRenderFrameLights::shadowCaster`). Lights shade in the units and with
  the falloff of glTF's `KHR_lights_punctual`.
- **Lights are clustered on both binding tiers.** For each view, a compute pass bins the light set's point and spot
  lights into froxels: tiles of the view's target by slices of its depth, spaced exponentially as in Olsson,
  Billeter and Assarsson's clustered shading and as DOOM (2016) indexes them (`prRenderClustersAdd`,
  `pr/render_clusters.h`). A light's bounds are its range's sphere, or the sphere about a spot's cone. A light without
  a range, and a directional light, are in every cluster, unless the options give a cutoff illuminance that bounds the
  first. A pixel is shaded by its cluster's lights, which its depth finds, in the forward renderer's draws and in the
  other renderers' passes that shade from the depth that they reconstruct. A cluster lists every light that reaches
  any of its points, in the set's order, so clusters change no picture while no cluster is full
  (`PrRenderClusterOptions::capacity`). With slots, the light set's buffer and the clusters' buffer are two buffer
  slots of the passes that shade, and the binning writes the clusters through an RwBuffer slot, as the mesh content's
  cull writes its arguments. So every renderer on every tier shades a point by the same lights.
- **The shadow map covers what the light names, or what the contents report.** `prRenderShadowFit` fits a box of the
  light's space to a sphere that the light gives, or else to the contents' bounds. The box's width and position move
  in steps. The map's texels then stay fixed in the world while an animation changes the bounds, so a shadow's edge
  does not crawl.
- **A shadow's edge is the penumbra of the light's source.** A directional light has an angular size. The shading
  first searches the map for what stands between a point and the light. It then weighs the part of the source's disc
  that this hides, over a disc of the map whose radius grows with the distance to what casts the shadow (Fernando's
  percentage-closer soft shadows). An edge is sharp near what casts it and soft far from it. It is never sharper than
  a texel of the map or a pixel of the view.
- **Every renderer computes the same shadow for the same point.** The filter reads the map's texels by their indices
  and compares each with the depth of the surface's own plane there, on both binding tiers.
- **A point is placed in the shadow on the side of its surface that faces the light.** A surface lit from behind is
  lit only through a layer that transmits, and does not shadow that light.
- **The background is the environment** along each pixel's direction, wherever a view shows no surface.
- **A renderer makes a pipeline when a pass first draws with it**, and keeps it. The first creation of a pipeline on a
  system compiles its shader, which takes tens of milliseconds for a shader that shades. Each renderer counts its
  pipelines and the time that they took (`prRenderForwardPipelineInfo`), for an application that watches for a stall.

### The forward renderer

- **It draws depth alone first**, so that each pixel shades once, for its nearest opaque surface.
- **Each material type on each geometry has a pipeline of its own.** The fragment shader holds that type and its
  shading model alone, so it is small and the compiler folds what the type holds constant. The cost is one shader for
  each type.
- **The masked depth chooses the type in the shader.** It evaluates a material for its alpha alone, so one shader for
  each geometry is small whatever the set holds.
- **It draws on both binding tiers**, and is the renderer that a device without bindless has.
- **A view can show the frame's probe volume** (`PrRenderForwardViewDesc::probeView`): a sphere at each probe, where
  relocation moved it, that shows the probe's irradiance toward each of its normals, its kind, its offset from the
  grid, or the residual of its last update. It needs bindless.

### The visibility-buffer renderer

- **Its first pass stores which triangle each pixel shows**: the content, the draw and the triangle. It tests a masked
  material's alpha there. It also writes the pixel's shader to the stencil: the set's shader of the material's type on
  the triangle's geometry.
- **Its second pass shades each pixel once.** It draws the whole view once for each shader that the first pass drew
  with, and a stencil test keeps that shader's pixels. Each shader has its own pipeline, which holds one material type
  and its shading model, as the forward renderer's does. Its size does not grow with the set. The renderer makes a
  shader's pipeline when a view first shows the shader.
- **The shader finds the pixel's point on its triangle** from the content's records, with the exact derivatives of the
  texture coordinates at the pixel's center.
- **Its limits** are 16 contents in a frame, 2^24 draws in a content, one kind of geometry in a content, and 255
  shaders in a shader set.

### The deferred renderer

- **Its first pass writes surfaces into the G-buffer**, for the material types that the layout stores.
- **Its second pass lights each pixel once**, in one shader that dispatches on the pixel's shading model. It unpacks
  the model's surface from the G-buffer and calls the shading functions that every renderer calls.
- **Everything else is drawn forward over the lit color**: the material types that the layout does not store, the
  blended draws, and the draws that read the scene behind them. A small layout is therefore allowed.
- **The layout is an input of the build.** `pr_render_gbuffer_shaders` takes a layout: a Slang structure whose fields
  are the targets, the format of each target, and the material types that it stores. For each shading model that it
  stores, the layout's source implements `pack` and `unpack` for the model's surface (`pr/render_gbuffer.slang`).
- **To add a target or change a format**, an engineer edits the structure's field, writes it in `pack`, reads it in
  `unpack`, and changes its name in `TARGETS`. The C++ renderer reads the targets and formats from its shaders, and
  does not change.
- **Storing is declared for each material type, not for each model.** Two types may share one surface structure, as
  the library's core and layered types do, and a layout may hold what one of them sets and not the other.
- **Two layouts ship.** The default stores the Khronos PBR surface without its layers, in five targets of 24 bytes a
  pixel. The wide layout stores it in float targets, and exists so that tests can compare this renderer with the
  forward renderer closely.
- **The default layout stores two normals**: the shading normal, and the surface's own. The second places a point in
  the light's shadow. With the shading normal alone, a strong normal map moves a shadow's edge.
- **A view returns the G-buffer's targets** beside its color and depth, for an application's later passes.
- **A view can show a target** in place of the lit color (`PrRenderGbufferViewDesc::show`). A debug view is an option
  of the renderer that has the data, and `lib/render` takes no part in it.

### Copying a renderer

A renderer includes only public headers, so a copy builds as it stands under a new name. To add a pass that shades the
set's materials, the copy needs:

1. A Slang source with a generic function for the pass, which includes the renderer's own frame header.
2. One `pr_render_pass_shaders` call in the renderer's CMake file.
3. A field for the pass's library in the renderer's shaders structure.
4. A pipeline kind and the pass in the renderer's C++.

Nothing in `lib/render` changes.

## Light and exposure

Light is photometric, in the units of glTF's `KHR_lights_punctual` and of its emission, which UsdLux shares.

- **A light's intensity is lux for a directional light, and candela for a point or a spot light.** A surface's
  radiance, an emission and an environment's radiance are luminance in nits (cd/m²), each channel of linear sRGB
  weighted as the luminance of white. A producer keeps the unit of its asset: the renderer converts nothing.
- **The sky is daylight.** Its sun's illuminance above the atmosphere is the IES's solar constant, 127.5 klx
  (`kPrRenderSunIlluminance`), so a level surface under a clear sky with the sun high receives some 100 klx and the
  sky's zenith is a few thousand nits.
- **Exposure is a camera's, in EV100.** `prRenderExposureFromEv100` is the reciprocal of the luminance that saturates
  a sensor of ISO 100 by ISO 12232's saturation-based speed, 1.2 × 2^EV100 cd/m². No one way to choose it suits every
  scene, so the renderer offers three, and the application chooses among them and adds its own compensation:
  - **Manual.** The application gives an EV100.
  - **A meter of the scene's light.** `prRenderEv100FromIlluminance` is an incident-light meter with a flat receptor,
    whose calibration constant, 120π lx·s, is within ISO 2720's range for one and is the one at which a white surface
    without gloss that faces the metered light shows as diffuse white. `prRenderSceneIlluminance` reads a scene's lights
    and its environment as the shaders do, at a point, toward what lights it most. It reads no image, so the exposure of
    a frame does not depend on the frame before: a view holds still, and a capture is the same each time. It sees no
    emission, so a scene that its emission lights reads as dark as its lights leave it.
  - **A meter of the image** (`PrRenderMeter`). A view that names a meter reads back what it shows, emission and
    background included, as the mean logarithm of the luminance over each cell of a grid of 64 by 64, divided by the
    view's exposure. The meter sorts the cells and averages the middle eight tenths of what has light, so neither a
    black background nor the sun's highlight moves it, and `prRenderEv100FromLuminance`, a reflected-light meter with
    ISO 2720's constant of 12.5 cd·s/m², turns the mean into an EV100. Sorting 4,096 cells costs microseconds and is
    exact, where a histogram would round each cell to a bin. A reading arrives once its frame's work completes, so it
    lags the frame that it reads, and the exposure is a loop through the frames: `prRenderEv100Adapt` moves an EV100
    toward a reading by a half-life, on the time steps that the application gives, since the renderer reads no clock.
    The loop stays reproducible because each reading is a function of the view's color and its exposure alone: a view
    that holds still converges to one exposure, which a host waits for before it captures, and a test renders, waits
    for its work, and reads, which is exact. Content whose values are the view's, an unlit color or an emission in the
    view's unit, divides by the exposure that shows it, so it pulls the reading toward that exposure; the loop still
    converges while anything else has light, and a view of such content alone is shown the same at any exposure.
- **A view is exposed before its color is stored** (the `exposure` of a renderer's view). Daylight reaches tens of thousands
  of nits, and a smooth highlight of the sun far more than the largest half float, 65,504. Every surface and the
  background are scaled by the view's exposure as they are written, and a surface that reads the scene behind it
  divides the exposure out again. The display draw's exposure is what remains: a tone map's own calibration and a
  user's compensation.
- **An emission's unit is its material's** (`PrRenderEmission`). It is luminance, in nits, which the view's exposure
  scales as it scales light, or the view's own value, a share of diffuse white that no exposure changes: an emission of
  1 is then a value of 1 in the view's color, a fully exposed pixel. glTF's core material defines its emission in nits
  where a physical unit is needed and leaves the conversion to a pixel to the camera's exposure, and many engines read
  an emissive factor of 1 as a fully exposed pixel. An asset authored beside lights of its own wants the first, and one
  authored to glow on any screen wants the second, under a sky of 100 klx that exposes 1 nit as black. A scene may hold
  both kinds of asset at once, which a unit of the view's could not serve, so the unit is a render state of the
  material, as its alpha mode is, which a producer chooses for each asset.
- **An unlit color is the view's, not the scene's.** `KHR_materials_unlit` describes a surface that shows its color
  whatever lights it, so the unlit type emits its color in the view's unit, and a view at any exposure holds the color
  as it was authored.

## Materials and shading

Shaders are Slang. A shading model, a material type and a geometry are each a structure that implements an interface
(`pr/render_surface.slang`, `pr/render_geometry.slang`). A renderer's passes call them through generic functions that
the renderer writes once, and the build instantiates those functions for the application's shader set.

- **A shading model is its surface.** A shading model is a structure that implements `IRenderSurface`, or
  `IRenderSimpleSurface` if it prepares nothing for a pixel. Its fields are the model's surface: what the model reads
  at a point. Its methods take a surface to the radiance that leaves it.
- **A material type is a function** from what a point of a surface offers (`RenderSurfaceInputs`), the attributes that
  the type declares, a material's record and the textures that the type declares, to the surface of a shading model.
  It is a structure that implements `IRenderMaterial`, which declares the type's parameter record, names its shading
  model, and declares its textures and its attributes.
- **A geometry is the vertex stage of a kind of content**, and what a point of its surface offers a material
  (`IRenderGeometry`, [Geometry](#geometry)). The mesh geometry is the library's. A terrain's is its application's.
- **The shader is in charge of what it reads.** A type declares its parameters, by name with their values where a
  material does not set them, the attributes that it reads, their formats and their values where a geometry lacks
  them, and the textures that it samples, with what each holds, the channels that it reads and what stands in for it.
  The build reflects those declarations into the shader set, and a producer fills a material and converts its data into
  them on the CPU by their names (`prRenderMaterialParameterSet`, `prRenderVertexLayoutFill`). No shader decodes a
  layout that data describes at run time, and a loader needs no C structure of a type to fill its material.
- **A renderer decides where each one runs.** Every renderer calls the same material types and the same shading
  models, on any geometry.
- **A library function takes what it reads as parameters.** A function that lights a point takes the environment, a
  shadow or a light as a small record (`pr/render_records.h`), and reads no uniform block. A uniform block is how one
  renderer's shaders receive their data, so each renderer declares its own, and `lib/render` names none.
- **The lights are a parameter of the shading.** A renderer gives `renderShade` the lights of the point that it shades,
  as a type that implements `IRenderLights` (`pr/render_lights.slang`): a count, the index in the light set of each,
  and the record of a light by its index. The library implements a plain list of the set and the lights of a point's
  cluster, which read the buffers by handle with bindless and through slots without it. The shading is
  generic over the type, so each renderer's choice compiles to its own loop, with no dispatch at run time. The build's
  dispatch of materials (`IRenderTriangles::radiance`) passes the lights through.
- **The surroundings are a parameter of the shading.** The light that reaches a point from everything but the light
  set is the point's surroundings, which a renderer builds for each point that it shades and gives `renderShade` beside
  the lights, as a type that implements `IRenderSurroundings` (`pr/render_surface.slang`). A model asks them for three
  things: the diffuse light for a normal, the light of a direction gathered by a lobe of a roughness, and the scene
  behind a surface that transmits. The library's surroundings (`RenderSurroundings`, `pr/render_surroundings.slang`)
  are the environment, as a probe volume sees it where the frame has one ([Probe volumes](#probe-volumes)), and the
  scene behind the surfaces where the pass has it. A model's `indirectRadiance` is generic
  over the type, so a renderer that gives other surroundings, such as reflections that it traces, changes no model.
- **A material and a shading model reach the rest of the frame through six functions** that a renderer's source
  defines from its own uniforms (`pr/render_frame.slang`): the frame's camera, its shadow, its tables, its time and the
  rest. The same functions with their data as parameters are what a new entry point calls.
- **A pass reads one member of a surface: `alpha`.** The passes that draw depth test it against a masked material's
  cutoff, and a pass that blends blends by it. Every other field is between a material and its model. A pass that
  stores surfaces is the exception by design: the deferred renderer's layout says how each model that it stores is
  packed ([The deferred renderer](#the-deferred-renderer)).
- **The material types, the shading models and the geometries of a renderer are its shader set**
  ([Custom materials and shading models](#custom-materials-and-shading-models)).
- **A material samples its textures through the library's functions, with explicit derivatives.** A renderer that
  shades a pixel away from its triangle's own draw has no implicit derivatives, so no material may depend on them.
- **A renderer chooses the derivatives that it gives a material.** A draw's fragment shader takes the fine
  derivative: the difference between a pixel and its neighbor in its block of two by two. A renderer that shades away
  from the draw computes the exact derivative at the pixel's center from the triangle's corners. The two numbers differ
  wherever perspective bends a triangle within one pixel, so two renderers may filter one texture at slightly
  different levels. Renderers need not agree on derivatives.
- **A material's render states are glTF's**: an alpha mode (opaque, masked at a cutoff, or blended) and double sided.
  A masked material's alpha is tested wherever its surface is drawn, in depth and shadow passes too, by the same
  material type.

### The library's models

The library ships the Khronos PBR model, `RenderPbrSurface`, and four material types that it lights, which every
shader set has. A set may ask for a second model, OpenPBR Surface, with a material type of its own.

- **`RenderPbrSurface` is the Khronos PBR material model**, which is the material model of glTF 2.0 with Khronos's
  ratified material extensions: metallic and roughness, with a Lambertian diffuse lobe under a GGX specular lobe, and
  the layers that the extensions add, lit by the scene's lights and its environment.
- **Its fields are the inputs of glTF's core material and of the extensions' layers** (`pr/render_brdf.slang`): base
  color, alpha, metallic, roughness, the strength of a dielectric's reflection, a normal, occlusion and emission, and
  each layer's own. `pr/render_shading.slang` makes the structure a shading model, with the methods that light it.
- **An extension is a layer of this one model**, by the rule that its specification gives: a clear coat and a sheen
  over the base, an index of refraction, a specular color and a thin film in its Fresnel terms, two widths of its
  specular lobe, and light that passes through it, with the volume that it encloses. A surface without layers is shaded
  by the core model's arithmetic alone: the layers are behind one test, which a type that sets none of them folds away.
- **The glTF material type**, `RenderMaterialKhronosPbr`, computes the core surface from base color, metallic-roughness,
  normal, occlusion and emissive textures, each with a transform of its coordinates and a choice of the vertex's two
  sets of coordinates, and an emissive strength. The library's types read glTF's attributes, `TEXCOORD_0`,
  `TEXCOORD_1` and `COLOR_0`, so they share one layout. It samples five textures, each in the slot of its index, and its
  shader holds no layer.
- **The layered glTF material type**, `RenderMaterialKhronosPbrLayered`, computes the same surface with the layers of
  `KHR_materials_ior`, `_specular`, `_clearcoat`, `_sheen`, `_iridescence`, `_anisotropy`, `_transmission`, `_volume`,
  `_dispersion` and `_diffuse_transmission`. It samples a layer's textures only where the material's factor turns the
  layer on. It also draws the archived specular-glossiness workflow by its own definition, as this model's dielectric
  with a colored reflection. A loader chooses the core type for a material that sets nothing that only the layered type
  holds, by the names of the two types' parameters and textures. An application that knows the library's types sets
  them from their descriptions, and `prRenderMaterialSetKhronosPbr` chooses between the two by the same rule
  (`prRenderKhronosPbrMaterialIsLayered`), so a description is always drawn with every layer that it sets.
- **The unlit material type**, `RenderMaterialUnlit`, is a surface of the same model that reflects nothing and emits
  its color times its texture, so no light changes it.
- **The preview surface type**, `RenderMaterialUsdPreview`, is OpenUSD's UsdPreviewSurface as a surface of the same
  model: its metallic and its specular workflows, a clear coat, emission, opacity with its threshold, occlusion and a
  normal map. Its inputs are not glTF's: each reads a texture of its own, in the channel that its network reads, with
  UsdUVTexture's scale and bias, so an asset's textures draw without being packed into glTF's channels. Its emissive
  color is times an optional attribute of the vertices, which a mesh carries only where a material binds a primitive
  variable to it ([Attributes of the vertices](#attributes-of-the-vertices)).
- **OpenPBR Surface is a model that a set lists as it lists any type** (`MATERIAL OpenPbr STRUCT
  RenderMaterialOpenPbr`): a surface of its own that lights itself (`pr/render_openpbr.slang`), with a material type of
  OpenPBR's inputs, named as the specification names them, run together (`pr/render_material_openpbr.slang`). A loader
  finds it by its name (`prRenderMaterialTypeFromName`), its parameters and its textures by theirs
  (`prRenderMaterialParameterFromName`, `prRenderMaterialTextureFromName`), and needs no header of the application's. A
  set without it holds nothing of that model.
- **The OpenPBR type's inputs are what a MaterialX graph computes**: each texturable input reads a texture of its own,
  in the channels that the graph reads, scaled and biased as the graph scales them, and takes that value in place of
  its own, as the preview type's inputs do. A graph that reads roughness and metalness from two images, or one channel
  of an image of four, draws as it is written, without its images being packed into a layout of the type's. The
  textures that matter most come first, so a device with slots samples the base color, the normal, the roughness, the
  metalness and the opacity.
- **The models share their lobes** (`pr/render_lobes.slang`): Fresnel terms, the GGX lobe with one width and with two,
  the sheen and fuzz lobes, the diffuse lobes and a thin film's interference. The Khronos PBR model mixes them by
  Fresnel terms, as glTF's extensions specify, and OpenPBR by albedo scaling, as its specification mandates. The
  functions read numbers and directions alone, so an application's model may call them too.
- **A surface that transmits light reads the scene behind it** (`pr/render_behind.slang`): the camera's view of the
  surfaces that do not blend, with the background, blurred level by level, which the surface shows bent and blurred by
  its roughness. A material asks for it (`PrRenderMaterialFlag_ReadsBehind`) and is then drawn with the blended
  surfaces ([Frame renderers](#frame-renderers)). A renderer makes the texture only for a view that draws such a
  material. The texture holds the opaque scene alone, so such a surface does not show another behind it.
- **A shading model with a surface of its own is for a model that is a different one**, such as OpenPBR or the toon
  model of `examples/render_features`. A glTF extension grows `RenderPbrSurface`, its methods and the layered type.
- **`RenderPbrSurface` has no standing that another model lacks.** The build reads it as it reads an application's
  model, and no pass names it.

The Fresnel mix of the model's two lobes follows glTF's definition, by the half vector of each light. It conserves
energy for a metal at every angle. For a dielectric seen at a grazing angle it returns more than it receives, as that
definition does. A surface between a dielectric and a metal is glTF's mix of the two: its diffuse lobe is the
dielectric's, under the dielectric's own reflection, whatever the metallic value.

## Custom materials and shading models

An application adds material types, shading models and kinds of geometry at build time. It changes no source of the
library and copies no renderer. One CMake function compiles the application's Slang sources into a shader set, a second
compiles a frame renderer's passes against that set, and the application creates its renderer with the set and its
frame renderer with those passes. The same sources serve every renderer and both binding tiers.

### Adding a material type

1. **Write the material type** in a Slang source: a structure that implements `IRenderMaterial`. It declares its
   parameter record, each field marked with its value where a material does not set it, names the shading model that
   will light it, here the library's, declares the textures that it samples and the attributes of the vertices that it
   reads, and computes that model's surface. A record that C compiles too marks its fields with `PR_RENDER_PARAMETER`
   (`pr/render_records.h`), which C reads as nothing.

   ```slang
   #include "pr/render_material.slang"
   #include "pr/render_shading.slang"

   struct MyStripes : IRenderMaterial {
       typedef RenderPbrSurface Surface;

       // The colors of the stripes, linear, and their pairs to one unit of the distance.
       struct Parameters {
           [RenderParameter(1, 1, 1, 1)] float4 first;
           [RenderParameter(0, 0, 0, 1)] float4 second;
           [RenderParameter(8, 0, 0, 0)] float count;
           float _pad[3];
       };

       struct Textures {};

       // The distance along the stripes, which a vertex without it has at zero.
       struct Attributes {
           [RenderVertex("custom", "float", 0, 0, 0, 0)] float along;
       };

       static Surface surface(RenderSurfaceInputs inputs, Attributes attributes, Parameters parameters,
               Textures textures) {
           RenderPbrSurface surface = renderPbrSurfaceDefault(inputs.normal);
           float stripe = frac(attributes.along * parameters.count);
           surface.baseColor = stripe < 0.5 ? parameters.first.rgb : parameters.second.rgb;
           surface.specular = 1;
           return surface;
       }
   }
   ```

2. **Declare the set and the passes of each renderer that draws it** in CMake, and link them. Each is a static
   library. `MATERIAL` gives the type its name in C, and `STRUCT` names the Slang structure.

   ```cmake
   pr_render_shaders(my_shaders My
       SOURCES my_materials.slang
       MATERIAL Stripes STRUCT MyStripes)
   pr_render_forward_shaders(my_forward_shaders SET my_shaders)
   target_link_libraries(my_app PRIVATE my_shaders my_forward_shaders)
   ```

3. **Create the renderer with the set, the frame renderer with its passes, and materials with the type's id**, whose
   records a producer fills by the names of the type's parameters. The build generates `render_shaders/MyShaders.h`,
   which declares the set and an id for each type, with the index of each of its parameters, its textures and its
   attributes, and a header that declares the passes (`myForwardShaders`).

   ```c
   PrRenderOptions options = prRenderOptionsDefault();
   options.shaders = myShaderSet();
   prRenderCreate(device, &options, &render);
   prRenderForwardCreate(render, myForwardShaders(), &forward);

   const PrRenderMaterialType* stripes = &myShaderSet()->materialTypes[kMyMaterialStripes];
   uint8_t record[48];
   prRenderMaterialParametersDefault(stripes, record);
   const float count = 12;
   prRenderMaterialParameterSet(stripes, record, kMyStripesParameterCount, &count, 1);
   PrRenderMaterialDesc desc = prRenderMaterialDescDefault(kMyMaterialStripes, record, stripes->parameterBytes);
   prRenderMaterialSet(render, material, &desc);
   ```

4. **Give a mesh the type's attributes**, converted from the producer's own formats into the type's layout
   ([Attributes of the vertices](#attributes-of-the-vertices)).

   ```c
   const PrRenderShaderSet* set = prRenderShaderSet(render);
   const PrRenderVertexLayout* layout = prRenderMaterialTypeLayout(set, kMyMaterialStripes, 0);
   PrRenderAttributeSource along = {PrRenderSemantic_Custom, 0, "along",
       {distances, count, sizeof(double), {.component = PrMeshComponent_Float64, .count = 1}}};
   prRenderVertexLayoutFill(layout, &along, 1, count, bytes, NULL);
   PrRenderMeshStream stream = {layout, bytes};
   ```

That is five lines of CMake and about thirty of Slang. `tools/package` builds this set against the
installed package, and `examples/render_features` builds a larger one.

### The material type's contract

`IRenderMaterial` (`pr/render_surface.slang`) has five members, and the compiler holds a material type to them.

- **`Parameters` is the structure of the type's parameter record**, which C fills and the shaders load. Each field is
  a parameter marked `[RenderParameter(x, y, z, w)]` with its value where a material does not set it, or padding named
  `_pad`. The build reflects each parameter's name, offset, components and value (`PrRenderMaterialParameter`), so a
  loader fills a record of any type by name, starting from the declared values (`prRenderMaterialParametersDefault`).
- **`Surface` names the type's shading model**: a structure that implements `IRenderSurface`, such as
  `RenderPbrSurface`.
- **`Textures` is a structure of the type's textures**, each a `RenderTexture` marked with what it holds and its
  stand-in: `[RenderColor(r, g, b, a)]` for color, or `[RenderData(r, g, b, a)]` for values that a shader reads as
  stored. A texture's color is its transfer alone: the renderer samples a color texture through its Srgb form and a
  data texture through its plain form, and no texture carries primaries, so the shader reads its values as linear
  sRGB, the color of a view. A second mark, `[RenderReads("gb")]`, names the channels that the type reads, or
  `"chosen"` for the one that a material chooses for a scalar input, so a loader may store those alone; a texture
  without it reads all four (`PrRenderMaterialTexture::channels`). The build fills it, so a texture's index is a
  constant of the code.
- **`Attributes` is a structure of the attributes of the vertices that the type reads**, each marked
  `[RenderVertex(semantic, format, x, y, z, w)]`: `"uv"` for a set of texture coordinates, a `RenderTexCoord` with its
  derivatives, `"color"` for a color, and `"custom"` for an attribute that the type alone knows, matched by its name.
  The format is one of lib/gpu's vertex formats, and the four numbers are its value where a mesh lacks it. A second
  mark, `[RenderOptional]`, makes the attribute optional: a mesh carries it only where a material binds it.
- **`surface` receives** the point of the mesh (`RenderSurfaceInputs`: the position, the normal and the tangent in the
  world, the triangle's own normal, and the ids of the instance and the material), the attributes there, the
  material's parameter record, and the material's textures.
- **The triangle's own normal is `geometricNormal`**: the unit normal of the triangle's plane, on the side of
  `normal`. A draw's fragment shader takes it from the differences of the position between neighboring pixels, and a
  renderer that shades away from the draw takes it from the triangle's corners. A material uses it to keep a mapped
  normal from facing away from the eye, or to shade a faceted surface.
- **`surface` returns the surface of the type's shading model.** `renderPbrSurfaceDefault` gives a `RenderPbrSurface`
  that reflects and emits nothing, for a type that sets only some fields.
- **A type serves one model.** An application that wants a material lit by a second model writes a second type, whose
  `surface` may call the first's and fill the other surface from what it returns.
- **It samples its textures through `renderMaterialSample`, `renderMaterialScalar` and `renderMaterialNormal`**, which
  take the derivatives from a `RenderTexCoord`, and the set of coordinates, the channel, the scale and the bias that
  the material names for the texture. It calls no `Sample` of its own and takes no `ddx`. The
  visibility-buffer renderer shades a pixel away from the draw of its triangle, where no implicit derivative exists,
  and computes the derivatives there itself. The derivatives are the renderer's choice, and a material must not
  expect the same numbers from every renderer. A material that filters a pattern of its own, such as the checker of
  `examples/render_features`, filters it by the derivatives of its texture coordinates.
- **It declares no slots and no root data.** Every texture that it samples is one of the material's textures. A device
  without bindless binds those for each draw, and the passes have no other slot to give. A slot is a property of a
  whole pass source, so a slot of a material's would be a slot of every draw of every material. Numbers that many
  materials share are a table of the shader set ([Tables](#tables)).
- **It may read the scene's time** with `renderSceneTime`. An update sets the time (`prRenderSceneTimeSet`), so a frame
  draws materials at the time of the transforms of that update. The time is the application's number. The renderer
  has no clock, and an application wraps the time at the period of its materials, because a float loses precision as
  it grows.
- **It is the one source of the material's alpha.** A masked material's alpha is tested in the depth pass, in the
  shadow map and in the visibility pass by calling the same `surface` and reading `alpha` of what it returns. The
  compiler removes what the alpha does not depend on. There is no second function for alpha, so the pass that tests
  and the pass that shades cannot disagree.
- **It must compute the same surface in every pass.** It reads nothing but its arguments, the library's functions and
  the scene's time.

### Limits and layout

- **A parameter record has the size of its structure**, in a multiple of 16 bytes. It holds floats, 32-bit integers,
  vectors of two or four of them, and arrays of those. Each field starts at a multiple of its alignment without help:
  16 bytes for a 4-vector, 8 for a 2-vector. It has no 3-vector, matrix or boolean. Those are the rules of every record
  of `pr/gpu.slang`, under which C and each shading language read the same bytes. A color of three components is a
  4-vector whose fourth the type does not read.
- **A type declares its textures** in its `Textures`, in the order of their indices. A material reads a texture's
  stand-in while the texels have not arrived. The number of textures has no limit.
- **A material costs what its type declares.** A material's record on the GPU is 32 bytes. It names where the
  materials' buffer holds the material's textures, 96 bytes each, and its parameter record
  ([Records and the attributes](#records-and-the-attributes)). A material of a type with one texture and a
  small record does not pay for a type with thirty.
- **A device without bindless samples as many textures of one material as a pass gives it**, 9 in the forward
  renderer's passes, and one fewer of a material that reads the scene behind it ([Binding tiers](#binding-tiers)). A
  type with more textures lists first the ones that matter most, and a loader asks `prRenderMaterialTextureLimit` what
  the renderer's passes sample.
- **Types are numbered in the order of their declaration**, after the library's four. An id is valid for the set that
  declares it, and a loader that does not know the set finds a type by its name. A material whose type the renderer's
  set lacks draws as the Khronos PBR type.
- **A set is fixed when the program is built.** A renderer has one set for its life.

### Attributes of the vertices

A mesh's vertices have a geometry, which every pass reads, and the attributes that its materials' types read, in the
layout of each type.

- **The geometry is the renderer's** (`PrRenderGeometryVertex`, 28 bytes): a position as floats, and a normal and a
  tangent with its handedness as signed 16-bit values. Every pass reads it, deformation writes it, and no material
  type declares it.
- **A type's attributes are a layout** (`PrRenderVertexLayout`): each attribute's semantic, its format, its offset and
  its fallback, packed in the order of the declaration. Types whose declarations are equal share a layout, so the
  library's four types are one layout, and a pipeline is made for a layout and not for a type where it reads the
  attributes alone.
- **Only bound attributes cost.** A type's optional attributes (`[RenderOptional]`, at most four) make variants of the
  type, one for each set of them (`PrRenderMaterialVariant`). A variant's layout holds the attributes that are not
  optional and those of its set, and its shaders hold the value of each other optional attribute, where a vertex lacks
  it, as a constant. A material names the set that its meshes carry (`PrRenderMaterialDesc::attributes`), which chooses
  the variant (`prRenderMaterialTypeLayout`). So the preview type's variant without its emissive color is the Khronos
  types' layout, and a mesh pays for the attribute only where a material binds a primitive variable to it. A variant
  has pipelines of its own, made only where a material draws with it, and the dispatches of the masked depth and of
  the visibility-buffer renderer switch on the variant (`PrRenderMaterialRecord::variant`).
- **A mesh has a stream of each layout that its parts draw with** (`PrRenderMeshStream`). A producer converts its own
  data into a layout with `prRenderVertexLayoutFill`, from sources that it names by semantic or by name, in any of
  lib/mesh's formats (`prMeshAttributeConvert`): doubles become floats, 64-bit integers become 32-bit ones, and an
  attribute that no source gives is its fallback. The shader reads the layout that it declared, whatever the source
  held.
- **A draw of a layout that its mesh lacks reads the fallbacks**, which the renderer makes a stream of once for the mesh
  and the layout. A scene counts such draws (`prRenderSceneFallbackDrawCount`), so a producer learns of attributes
  that it did not give.
- **A draw interpolates attributes in hardware.** Each layout has a vertex shader that fetches the
  geometry and the attributes and passes them to the fragment shader of each type of the layout. The visibility-buffer
  renderer pulls the three corners of a pixel's triangle from the draw's stream in the case of the type's dispatch,
  and interpolates them with their derivatives.

### Adding a shading model

A shading model is a structure whose fields are the model's surface, and whose methods return the radiance that
leaves such a surface toward the eye. There are two interfaces. A model that computes each light from the surface
alone implements `IRenderSimpleSurface`:

```slang
#include "pr/render_material.slang"
#include "pr/render_shading.slang"

struct MyToonSurface : IRenderSimpleSurface {
    float3 color;
    float alpha;
    float3 normal;
    float bands;

    float3 directRadiance(float3 toEye, RenderShadingLight light) {
        float level = ceil(saturate(dot(normal, light.toLight)) * bands) / bands;
        return color * level * light.irradiance * light.visibility;
    }

    float3 indirectRadiance<A : IRenderSurroundings>(float3 toEye, A surroundings) {
        return color * surroundings.irradiance(normal);
    }
}

struct MyPaint : IRenderMaterial {
    typedef MyPaintParameters Parameters;
    typedef MyToonSurface Surface;

    static Surface surface(RenderSurfaceInputs inputs, Parameters parameters, RenderMaterialTextures textures) { ... }
}
```

```cmake
    MATERIAL Paint STRUCT MyPaint
```

A model with terms that depend on the surface and the eye alone implements `IRenderSurface`, which adds a stage that
runs once for a pixel:

```slang
struct MyGlossContext {
    float nv;           // the cosine of the normal with the eye
    float3 albedo;      // what the gloss reflects toward the eye of an even light
};

struct MyGlossSurface : IRenderSurface {
    typedef MyGlossContext Context;
    float3 color;
    float alpha;
    float3 normal;
    float roughness;

    Context prepare(float3 toEye) { ... }
    float3 directRadiance(Context context, float3 toEye, RenderShadingLight light) { ... }
    float3 indirectRadiance<A : IRenderSurroundings>(Context context, float3 toEye, A surroundings) { ... }
    override float3 emittedRadiance(Context context, float3 toEye) { ... }
}
```

- **The library shades a pixel in two stages** (`renderShade`). It calls `prepare` once with the direction to the eye,
  and passes the context that `prepare` returns to `indirectRadiance`, to `directRadiance` for each light, and to
  `emittedRadiance`. It sums what they return.
- **The context holds what no light changes**: a lobe's albedo toward the eye, a Fresnel term at the eye's angle, the
  terms of a thin film. A model computes them in `prepare`, not in `directRadiance`, which runs for each light. The
  compilers do not move them out of the loop over lights. For the OpenPBR model's first form, the SPIR-V of the
  forward shader had 2,858 instructions with the stage, and 3,575 with the same terms computed in `directRadiance`:
  the loop's body holds a second copy of them.
- **A simple model is a model with an empty context.** The library makes every structure that implements
  `IRenderSimpleSurface` an `IRenderSurface`, so a material type names either as its `Surface`.
- **The build description does not name a model.** A model is in a set because a material type of the set names it as
  its `Surface`. One scene mixes models, since each draw's material decides.
- **The surface holds what a material gives the model, and the context what the model derives from it.** A material
  fills every field of the surface and no field of the context, so a material pays only for the fields of its own
  model.
- **A surface has a float field `alpha`**: the part of the point that the surface covers. It is the one member that
  the passes read. A model whose surfaces are always opaque sets it to 1.
- **A `RenderShadingLight` holds** the direction to the light, its irradiance on a plane that faces it, the part of it
  that the scene's shadows let through, and the angular radius of its source as the point sees it. The shadow is apart
  from the irradiance so that a model may treat a shadow in its own way. The angular radius lets a model widen a
  smooth lobe's highlight to the source's size. A directional light's is the one that softens its shadows, and a point
  or spot light's follows from the radius of its source (`PrRenderLightDesc::radius`), which is zero for a light
  without size.
- **Occlusion and emission are the model's.** A model that has occlusion dims the light of its surroundings by it in
  its own `indirectRadiance`. A model that emits defines `emittedRadiance` with the keyword `override`, which the compiler
  requires of a method that replaces a default. The method takes the direction to the eye, since a coat over an
  emitter passes less of it toward a grazing angle.
- **The methods are named for what they return**, so that a field of a surface may be called `emission` or `direct`.
- **A structure of another header becomes a model by an extension.** `RenderPbrSurface` is plain data in
  `pr/render_brdf.slang`, which any shader may include, and `pr/render_shading.slang` extends it with the methods.
- **A shading model declares no slots either.** It reads the lights and the surroundings that it is given.
- **The library's own model shades a light as a source without size.** `RenderPbrSurface` does not read the angular
  radius. Its lobe is never narrower than a least width (`renderBrdfAlpha`), as before the lights carried a size.

### Tables

A shading model or a material type may read lookup tables: a lobe's albedo by roughness and angle, the matrices of a
linearly transformed cosine, the terms of an energy compensation. A table is a resource of the shader set.

```cmake
pr_render_shaders(MyShaders My
    SOURCES my_materials.slang
    TABLE Sheen EXTENT 32 32
    MATERIAL Cloth STRUCT MyCloth)
```

```c
// Writes four floats for each texel, row after row.
static void fillSheen(void* context, PrUVec2 extent, float* texels) { ... }

PrRenderTableSource tables[] = {{.table = kMyTableSheen, .fill = fillSheen}};
PrRenderOptions options = prRenderOptionsDefault();
options.shaders = myShaderSet();
options.tables = tables;
options.tableCount = 1;
prRenderCreate(device, &options, &render);
```

```slang
float albedo = renderTableSample(kRenderTableSheen, float2(roughness, nv)).r;
```

- **A set declares each table** with `TABLE`: a name, and a width and a height in texels. The build defines the
  constant `kRenderTable<Name>` for the set's sources, and the table's id, `k<Name>Table<Table>`, in the set's header.
- **The application gives each table's function when it creates a renderer** (`PrRenderOptions::tables`). The function
  computes the texels or copies them from an array, and takes a context of the application's.
- **The renderer owns the tables.** `prRenderCreate` calls each table's function once and uploads the result. A table
  holds four half floats a texel.
- **A shader reads a table with `renderTableSample`** (`pr/render_table.slang`), at two coordinates from 0 to 1. The
  first texel of an axis is at 0 and the last at 1, so a function tabulated at evenly spaced values, ends included,
  reads back exactly at those values and linearly between them.
- **The shader interpolates the four texels itself**, which it reads by their indices. A device's own filter weighs
  texels with 8 bits or so, which vary by device. With it, two surfaces that differ in the last bit of a normal
  could differ by a step of the table, and a test that compares two such renders exactly failed. Both binding tiers
  and every device now read the same value.
- **Every table of a set is a region of one texture**, one under another. With bindless, the uniforms hold its handle.
  With slots, it takes one texture slot, however many tables the set has.
- **The limits that one texture imposes**: every table has the same format, four half floats. A table has two axes,
  so a function of three variables is a table for each step of the third, which the model interpolates between. The
  sum of the tables' heights, and the widest table, fit the device's largest texture, which is 8192 texels or more.
  A renderer whose tables do not fit fails to create with `PrStatus_Limit`.
- **The library's own table is every set's first**: the split sum of its specular lobe
  ([Environments](#environments)), which `renderSplitSum` reads for the library's model and for any model that shares
  its GGX lobe, as the library's OpenPBR model does, and the albedo of glTF's sheen lobe beside it, which
  `renderSheenAlbedo` reads for the sheen's layering.

### The shader build

The build has two steps. The first knows the set and no renderer. The second knows one renderer's passes.

- **`pr_render_shaders(<target> <Name> ...)` builds a shader set.** It checks the set's sources, reflects each type's
  declarations, and adds the static library `<target>`. It compiles no pass.
- **A set is a target that others link.** The target that creates the renderer links it. So does every target that
  names the set's material types or tables, such as a library of an application's scenes, and its tests.
- **The set's header is `render_shaders/<Name>Shaders.h`.** It declares the function `<name>ShaderSet`, the ids
  `k<Name>Material<Type>`, `k<Name>Geometry<Kind>` and `k<Name>Table<Table>`, and the index of each type's
  parameters, textures and attributes.
- **`pr_render_pass_shaders` compiles one pass of a renderer against a set.** The renderer's source holds generic
  functions, such as a fragment function for any `IRenderMaterial`. The call names the entry points that the build
  writes from them: one for each geometry, one for each geometry and material type, or one shader that dispatches over
  the set's material types or its shading models. A dispatch groups the types by shading model, so a shader holds each
  model's shading once.
- **Each renderer wraps that function** for its own passes: `pr_render_forward_shaders`,
  `pr_render_visbuffer_shaders` and `pr_render_gbuffer_shaders`. Each adds a static library and a function that
  returns the renderer's passes for the set, which the application passes when it creates the frame renderer. A
  renderer library carries the passes for the library's own set.
- **The compiled shaders hold no generic code.** The compiler specializes each generic function for each type.
- **The library's own set is part of `lib/render`.** A renderer that is created with no set draws with it.

A mistake in a set fails the build, before the passes compile. The Slang compiler reports a structure that does not
implement its interface. Its message names the structure's line in the application's source, and the member of the
interface that the structure lacks or does not match:

- a material type without `Parameters`, `Surface` or `surface`, or whose `surface` takes other parameters;
- a `surface` that returns another structure than the type's `Surface`;
- a `Surface` that is not a shading model;
- a shading model without `alpha`, `directRadiance` or `indirectRadiance`, or with one of another form, and a model
  with a context that lacks `Context` or `prepare`;
- an `emittedRadiance` marked `override` that does not have the form of the interface's.

The build reports the rest, by reading the compiler's reflection of the set and its syntax tree of the sources:

- a `STRUCT` that the sources do not define, or that does not implement `IRenderMaterial`;
- a parameter record with a 3-vector, a matrix or a boolean, with a field that C would move, or of a size that is not
  a multiple of 16 bytes, and a parameter that is not marked `[RenderParameter]`;
- a source that declares a texture, a buffer or root data of its own;
- a texture that is not a `RenderTexture` marked `[RenderColor]` or `[RenderData]`, or whose `[RenderReads]` names
  other than channels in order or `chosen`, and an attribute that is not marked `[RenderVertex]`, whose semantic is
  none of uv, color and custom, whose format is not a vertex format, or whose type is not the one that its format
  reads as, and a type of more than four optional attributes;
- a member of a structure that is named `emittedRadiance` and is not marked `override`: a method of another form than
  the interface's, or a field. The compiler takes such a member for one of the structure's own and calls the
  interface's default, so the model would emit nothing without a word. The message names the member's line in the
  application's source;
- a type without a `STRUCT`, or a table without an extent, when CMake configures.

A method that an interface requires cannot be missed in this way: the compiler reports a `directRadiance` or a
`prepare` of another form as missing. Only a method with a default can stand unused beside it, and `emittedRadiance`
is the one such method. The check reads the syntax tree that slangc dumps, in the form that the pinned version of
slangc writes, and fails if a tree does not show the library's own methods.

The size of each type's record, as the shaders load it, and each parameter's offset are in the set.
`prRenderMaterialSet` asserts that a description's record has that size, which catches a C structure that has drifted
from its Slang twin.

The installed package has these functions too. `find_package(prax COMPONENTS render render_forward)` defines
`pr_render_shaders` and `pr_render_forward_shaders`, which compile the installed sources for the backends that the
package was built with.

## Environments

An environment is the light that arrives from every direction around a scene, as scene-referred linear sRGB. A scene
has one, turned and scaled for it by a color (`PrRenderSceneEnvironment::scale`), so a light's tint and intensity
apply without changing the environment. It lights the scene's surfaces, and it is the background of the scene's views.

- **Three sources, one form.** An environment is set from a texture source (`prRenderEnvironmentSetSource`), whose
  texture is an equirectangular image of a 2D texture or the six faces of a cube, or from an analytic sky. A source of
  any format serves: the renderer reads it as linear floats, decoding a Srgb form's values, so an HDR or EXR file that
  a texture format set opens, a KTX 2.0 cube, or an application's own pixels light a scene alike. Each becomes the
  first level of a cube of half floats. An equirectangular image is averaged down to the cube's texels, so that a small
  bright light keeps its energy.
- **Setting an environment never waits.** The source's read completes later, on its provider's thread, and the cube
  is made and filtered then, as a texture's realization is. Until it arrives, the environment keeps the light that it
  had, or none (`prRenderEnvironmentIsReady`). A model's environment and an application's are set the same way: no
  caller decodes an image to light a scene.
- **The specular lobe reads a filtered cube.** Each level after the first holds the environment as the GGX lobe of a
  rougher surface gathers it, up to a roughness of 1 at the last level, which is 8 texels wide. The device filters the
  levels by importance sampling when the environment is set, in a command buffer of its own that the call submits. No
  frame builds or waits for it, and the frames that begin after the call read the result.
- **A tracer samples the environment by its light.** When an environment is set, the calling thread divides each face
  of the first level into cells of up to 64 texels a side, weighs each cell by its luminance times its solid angle, and
  keeps the sums of the weights in a buffer (`PrRenderFrameEnvironment::sampling`), which
  `renderEnvironmentSampleDirection` searches.
- **The diffuse lobe reads nine colors.** The environment's diffuse light is its spherical harmonics of three bands,
  which the calling thread sums from the cube's first level and the uniforms carry. They hold a light that varies
  slowly exactly, and a light with one bright spot roughly.
- **The two lobes are combined by the split sum**, with the light that bounces between microfacets more than once added
  back (Fdez-Aguera, JCGT 2019), so that a white surface in an even environment returns all that it receives at any
  roughness and any metallic value. The reflection is the normal-incidence reflection times the table's scale plus the
  grazing reflection times its bias, whose integral already holds Schlick's rise toward a grazing angle. The glTF Sample
  Renderer also raises the scale's factor toward a grazing angle (`getIBLGGXFresnel`), which counts the rise twice; this
  library does not. A test integrates the lobe for every pixel of a sphere, in an even environment and over a bright
  ground, and the pixels' mean in each band of the eye's angle stays within 0.01 of the integral.
- **The reflection is occluded as well as the diffuse light.** A material's occlusion dims the environment's diffuse
  light. It dims the reflection by Lagarde and de Rousiers' fit of the occlusion, the roughness and the eye's angle
  (`renderSpecularOcclusion`), and a reflection that a normal map turns below the surface's own normal is hidden by
  Russell's horizon occlusion (`renderHorizonOcclusion`). Neither hides what another object stands in front of: a piece
  on a dark board reflects the environment's bright ground where the board is. That needs occlusion in screen space or
  by rays ([render_plan.md](render_plan.md)), or an environment whose ground is what lies under the model.
- **The scale and bias of the split sum are a table** of 32 by 32 entries, by the roughness and the square root of
  the cosine of the eye's angle (`renderSplitSum`). Each entry is the lobe's integral over the directions of light,
  with the sheen lobe's albedo by the same axes beside it, which `tools/gen/gen_render.py` computes and the library
  holds as 6 KB of constants. Read between its entries, the
  table is within 0.0064 of the integral for the scale and 0.017 for the bias, and within 0.0007 and 0.0002 on
  average. The largest errors lie where a smooth surface is seen at a grazing angle.
- **An environment costs one texture slot.** The cube is the only texture of an environment: the harmonics need none.
  With the shadow map, the nine textures of a material and the shader set's tables, a device without bindless binds 12
  textures for a draw, and both binding tiers run the same code.
- **Occlusion dims the environment's light alone.** A material's occlusion scales what the environment gives a surface,
  diffuse and specular, and nothing of a light's.

### The sky

The analytic sky is the light of a clear day as a viewer on the ground sees it, over a ground that reflects evenly.

- **The light has the magnitude of daylight.** Air scatters sunlight (Rayleigh), haze scatters it forward (Mie), and
  ozone absorbs it. The light that reaches the viewer after one scattering is integrated along each direction (Nishita
  et al., 1993). The light that scatters more than once, and the ground's light that the air scatters back, are added
  by Hillaire's approximation (EGSR 2020). Together they are a third or more of a clear sky's light, so a sky without
  them lights a shadow too little, and a scene needs no factor to make up for it.
- **A haze of 1 is a clear day** as the Illuminating Engineering Society's daylight tables state one (IES RP-21): the
  sun's illuminance on a plane that faces it is 127.5 klx times exp(-0.21 m) at an air mass of m. The haze's amount
  was chosen for the model's sun to be that. The sky's share of a level surface's light then follows: 15% with the sun
  60 degrees up, 22% at 30 degrees, and about half at 10 degrees.
- **Red, green and blue are three wavelengths**, and sunlight is white above the atmosphere. On the ground the sun is
  then warmer than the display's white and the sky bluer, as they are, and the two together are close to white.
- **The sun lights a surface once.** `prRenderSkySunIrradiance` gives the sunlight that the atmosphere lets through,
  for a directional light of the scene, which casts the shadows. The environment's cube and its harmonics hold the sky
  and the ground without the sun, so no surface gets the sun's light from both. A mirror shows the sun as the
  directional light's highlight, which carries the same light, and which a shadow hides as it hides the sun.
- **The sun's disc is drawn in the background alone**, by the function that draws the environment behind a view, at
  any resolution of the cube. Its radiance is the directional light's irradiance over the disc's solid angle, so the
  two are one light. It darkens toward its edge by the linear law of limb darkening, with one constant for every
  color.
- **Making a sky costs a few milliseconds on the calling thread**: its tables are made for each call, since the sun's
  place and the haze change them.

### An image's sun

An image of a sunny sky holds its sun in a few pixels, which can be half of the image's light. Integrated without
visibility, by the harmonics, the filtered levels or a probe volume, it lights every surface that faces it, through
walls and windows alike, and casts no shadow. The renderer takes it out of the image, and a frame lights with it as a
directional light (`pr/render_sun.h`).

- **The search is a function of the image** (`prRenderSunFind`). An image has a sun if its brightest pixel is at least
  100 times its median luminance, and the sun takes a tenth of the image's light at least. The sun is what the pixels
  within 0.1 radians of the brightest hold above the median of the ring beyond them, in the pixels brighter than four
  times that median. Its direction is the mean of their directions by that light, its size the disc of the same spread,
  and its irradiance the light times the cosine to its direction. The residual is the image less that light, so the two
  sum to the image at every pixel. An overcast sky, a few times brighter at the zenith than at the horizon, has none.
  The thresholds are options (`PrRenderSunOptions`). Blender's EEVEE takes a world's sun out by a threshold the same
  way, and an engine's sky light beside a directional light is the same split by hand.
- **An environment holds both lights** when its image has a sun (`PrRenderOptions::sun`): the whole image, and the
  residual, each with its filtered cube, harmonics and distribution. A frame chooses the part
  (`prRenderFrameEnvironmentFromScene`). The residual's background shows the sun as the sky's disc, of the sun's size
  and light. The sun as a light is `prRenderLightDescFromSun`.
- **Each consumer takes the part that matches its light set.** A rasterizer and a probe volume take the residual with
  the sun's light in their light set, so the sun lights a surface once, through its shadow, and a probe's ray that
  meets a surface lights it by the sun through a shadow ray. The path tracer samples the whole image and takes no sun
  light: given the residual and the light, it would see the sun as a disc of even radiance in place of the image's
  pixels.
- **One sun.** Finding a few would repeat the search on the residual away from each sun found, and give each a light;
  only the first directional light casts the shadow map, so the others would need traced shadows.
- **A mirror's sun is the light's highlight**, which the light's angular size widens (`renderLightWidened`). A smooth
  surface shows a soft-edged spot of the sun's size where the image showed its pixels.

## Records and the attributes

`pr/render_records.h` defines the records once, for C, C++ and Slang: instances, draws, mesh parts, materials, lights,
and the root data of the library's draws. Every record lays out as `pr/gpu.slang` requires, so each language reads the
same bytes.

- **A draw is one part of one instance.** A scene's draws are a buffer of records in the order that passes issue them,
  which the renderer builds again only when an instance, a mesh or a material's render state changes.
- **A mesh's vertices are its geometry and a stream of attributes for each layout**
  ([Attributes of the vertices](#attributes-of-the-vertices)). Indices are 32 bits. A mesh has one or more parts, each
  a range of its indices with a bounding sphere, so that a glTF mesh with several primitives is one mesh.
- **A part names its geometry, and a draw its attributes.** A part's record holds the buffers of its geometry and
  indices, and the first of its vertices in that buffer. A draw's record holds the stream of its material's layout and
  the first of the part's vertices there, since one part draws with the layouts of the materials of its instances. A
  pass binds the vertex buffers at that vertex, and a shader that pulls vertices adds it, so that many meshes' vertices
  may share one buffer and no draw needs a base vertex.
- **Ids are carried in data.** A draw's index is in its push data, never in a base instance or a base vertex, and a
  shader that needs a triangle's index pulls its vertices from vertex zero. The APIs disagree about the rest.
- **A material's size is its type's.** The materials' buffer begins with a record of 32 bytes for each material id:
  the type, the render states, and two offsets into the same buffer. The first offset leads to the material's
  textures, a record of 96 bytes for each texture that the type declares, with the texture's handles, its slot, its
  transform, the set of coordinates and the channel that it reads, its scale and bias, and its stand-in value. The
  second leads to the type's parameter record. A texture's sampler is its use's (`PrRenderTextureUse::sampler`), so
  two materials may read one texture differently, and whether its values decode as sRGB is the form that the texture
  was set to be read as, color or data.
- **A pass of the application's may write a material's parameters on the GPU.** It reads the offset from the
  material's record in the same pass, because the renderer writes the whole buffer again when a material or a texture
  changes, and what the pass wrote is then replaced by the parameters that the material was set with.

## Deformation

A mesh may have a skin, morph targets, or both. An instance of it deforms once an update gives it a pose: the matrices
of its joints (`prRenderInstanceSetJoints`), the weights of its morph targets (`prRenderInstanceSetMorphWeights`), or
both.

- **A deformed mesh is content that the GPU produces.** A compute pass of the frame reads the mesh's vertices as they
  were bound, their skin and their morph targets, and the instance's pose, and writes geometry of the instance's own.
  Deformation moves the geometry alone: the attributes that a material reads do not change with a pose. The mesh
  content adds the pass when the application prepares it for a frame (`prRenderContentPrepare`).
- **No other pass knows of deformation.** A deforming instance has parts of its own, which name its vertices and
  bound them in its pose, and its draws name those parts. So the cull, the shadow map, every renderer and a shader
  that pulls vertices draw a deformed instance as they draw any other, and a later producer of geometry on the GPU
  takes the same road.
- **The pass runs when a pose changes**, for the instances whose pose changed, and once more in the frame after, which
  brings their previous positions up to where they stopped. An instance at rest costs no work.
- **The vertices' previous positions are kept**, in a buffer beside them, for passes that need motion
  (`prRenderMeshContentDeformed`). The pass writes them from the vertices that it is about to replace.
- **A vertex is morphed and then skinned**, as glTF orders them. A morph target adds its displacements of the position,
  the normal and the tangent, times its weight. Up to four joints then move the vertex, by the sum of their matrices,
  each times its weight. The normal is mapped by that sum's cofactors, which keep it perpendicular under any scale.
- **The bounds hold the pose.** A skinned vertex lies at a weighted mean of where each of its joints would put it
  alone, so it lies among the images of the spheres that bound what each joint moves. The renderer keeps those spheres
  with the mesh, widens them by the farthest that the morph targets reach at their weights, and bounds every part of
  the instance by one sphere about them. It computes the sphere on the CPU when the pose is set, from the joints
  alone.
- **An instance that was given no pose draws its mesh's own vertices**, as the mesh was bound, and costs nothing more.

A deforming instance costs 40 bytes for each vertex of its mesh, 28 for the geometry and 12 for its previous position,
and 48 bytes for each joint of its pose. The vertices of a scene's deforming instances share two buffers, which grow
and are not given back until the scene is destroyed. The mesh holds 16 bytes of skin for each vertex, and 36 for each
vertex of each morph target, once for all of its instances.

## Ray scenes

A ray scene (`pr/render_rays.h`) is what a ray meets among a scene's instances of meshes. It is a retained object of
the application's, as a mesh content is, and passes ask it through `pr/render_rays.slang`.

- **The renderer keeps meshes for rays only when asked** (`PrRenderOptions::rayTracing`). With ray queries
  ([gpu.md](gpu.md#ray-queries)), a scene is the device's structures. Without them, or when asked, it is a scene in one
  buffer that shaders traverse.
- **The scene in buffers is lib/render's, not lib/gpu's.** lib/gpu abstracts devices: it has no copy of a buffer's
  bytes on the CPU, and no tree to build them into. lib/render has both: a mesh's data arrives on the CPU, and lib/mesh
  builds its tree. The traversal is a library's shader over buffers, as the cull and the deformation are, and it reads
  its buffer through a slot on a device without bindless. It implements lib/gpu's interface of scenes
  (`IPrGpuRayScene`), so a pass traces either form alike.
- **A mesh's tree is built when its data arrives**, on the thread that sets it (`prRenderMeshSetData`): lib/mesh's
  binned SAH hierarchy, laid out again in preorder with escapes. A node's first child follows it and its second is the
  first child's escape, and a subtree's triangles are consecutive. A bottom level is traversed nearer child first with a
  stack of the tree's depth, 64 nodes, and the top level by its escapes alone, which needs no stack. Both compile for
  every target, WGSL among them. A device's structure of a mesh is built in the first frame that draws it.
- **An instance that deforms has a level of its own**, refit in each frame that moves its vertices: on the device by an
  update of its structure, and in buffers by a dispatch that writes its triangles from the deformed vertices and a
  second that writes each node's box from its subtree's triangles.
- **The top level follows the scene's updates.** It is built again in a frame whose instances changed, and is left as it
  is otherwise, so a frame of static instances does nothing.
- **The frame step follows the content's pattern.** After the mesh content is prepared, the application calls
  `prRenderRaySceneFrame`, which adds the frame's builds and refits to the graph and returns the scene's state for the
  frame. A pass takes the state as a parameter, declares that it reads it, and gives its shaders the state's record.
- **A hit names a draw.** A ray instance's id is the first of its entries in a table of the scene's draws, by part, so a
  hit's instance and geometry give the draw, and its primitive the triangle of the draw's part.
- **A hit becomes a surface through the geometry's triangles.** `IRenderGeometryTriangles::triangleRayInputs` finds the
  point of a draw's triangle at a hit's barycentrics, as `triangleInputs` finds a pixel's, and the build's dispatch over
  the kinds of geometry (`TRIANGLES_DISPATCH`) gives each kind's `rayInputs`. The same materials and shading models then
  shade it. A texture's derivatives come from the ray's differentials (`RenderRayPoint`): the rays one pixel to the right
  and one down, for a camera's ray. A secondary ray would give the differentials of a cone instead.
- **A pass that traces compiles for both forms.** `pr_render_pass_shaders`' `RAYS` compiles a third library, with
  `PR_RENDER_RAYS_HARDWARE`, for a device with ray queries. The other libraries traverse the scene in buffers.
- **A kind of content other than meshes takes no part yet.** A terrain would give the ray scene levels and instances of
  its own through its backend, and implements `triangleRayInputs` already, so that its hits would shade.
- **A device without bindless reaches no vertex at a hit**, so its rays treat every triangle as opaque, and find a hit's
  normal from the triangle that the traversal met.

`lib/render_pathtrace` is the reference that the rasterizers are measured against ([The path tracer](#the-path-tracer)).
`lib/render_trace` is a debug renderer of rays. It shades what a ray through each pixel meets, with the sun's shadow
traced by a second ray, on a device with bindless, and accumulates ambient occlusion on both binding tiers.
`examples/render_features`' page `rays` compares it with the forward renderer.

### The path tracer

`lib/render_pathtrace` traces paths through a ray scene and shades every vertex with the scene's materials, through the
scattering of their shading models, so that a difference between it and a rasterizer is the rasterizer's
approximation and not a second copy of the equations.

- **A model's scattering is optional.** `IRenderSurface` declares five methods with defaults: the scattering's value
  times the cosine for a pair of directions on either side of the surface, the density with which the model chooses a
  direction, the choice itself, what the surface passes straight through, and the volume that it encloses. The
  library's two models define them, and share their reflection with `directRadiance`. A model that defines none is
  traced by `directRadiance` from one direction, with directions chosen evenly over the sphere, which is unbiased and
  slow.
- **A pass reaches a material's model through a visitor.** The build's dispatch over the material types calls a
  pass's `IRenderSurfaceVisitor` with the surface of each type's model (`IRenderTriangles::visit`), so a pass of an
  application's does with a model what the path tracer does.
- **The integrator** is unidirectional, with next-event estimation of the light set's lights, the environment by its
  distribution ([Environments](#environments)) and the triangles that emit, and multiple importance sampling of a
  light's sample and the scattering's. Lights of an area are emitters that a ray meets. A shadow ray passes glass, tinted
  by it, and the paths that such a shadow ray stands for are not counted again. Two other estimators gather a source's
  light by the light samples alone or by the scattered rays alone (`PrRenderPathtraceEstimator`). They converge to the
  same image, which tests the weights and the densities of the combined one.
- **A surface is shaded with its interpolated normal turned toward the eye** where the triangle faces the eye and that
  normal does not, as at a coarse mesh's silhouette, so that the eye is above the surface that the model scatters from.
- **The emitters** are the ray scene's triangles whose material emits. The tracer finds them on the device when the
  renderer's revision changes: each triangle's power, its area times its luminance at its centroid through a footprint
  as large as the triangle, which approximates a texture's mean over it, then the list of the triangles of nonzero power
  with the running sums of their powers. A sample chooses a triangle by its power and a point evenly over its area, and
  evaluates the material there, so the powers steer the choice and bias nothing.
- **Each frame adds samples to a view's history** (`PrRenderView`), until a limit, and a frame of a view that holds
  still costs nothing past it.
- **It runs with bindless alone**, by the device's ray queries or the scene in buffers.

## Motion and traced shadows

A view's frame knows the camera of the frame before, so a pass finds where a pixel's surface was
(`pr/render_reproject.slang`). Motion is the place in the frame before minus the place now, in pixels, without
jitter. The visibility-buffer renderer computes it exactly from the pixel's triangle: the instance's previous matrix
and the previous positions of a deformed instance's vertices. The deferred renderer's G-buffer layout is an input of
the application's build, and its lighting does not know which surface a pixel shows, so its motion is the camera's
alone, from the depth (`prRenderViewFrameMotion`). A history whose surface moved fails the tests of depth and normal,
and begins again. The same functions and the same motion serve a later temporal antialiasing.

Lights of an area are shaded analytically, by linearly transformed cosines, without a shadow. The visibility-buffer
and the deferred renderers shadow them by rays when a view asks (`areaShadows`), by the ratio estimator of Heitz, Hill
and McGuire (I3D 2018, `pr/render_ray_shadows.h`):

- **The trace** casts one ray from each pixel in a frame, toward a point of one of the pixel's cluster's lights of an
  area. It chooses the light in proportion to the irradiance that the light gives a plane that faces it times the
  cosine at the pixel, and the point as the path tracer samples it (`pr/render_light_sample.slang`). It writes the
  shadowed and the unshadowed sum of the estimator, weighed by the diffuse lobe.
- **The denoiser** accumulates the sums in the view's history and filters them in space, after SVGF (Schied et al.,
  HPG 2017) and AMD's FidelityFX shadow denoiser. Its ratio of the two sums is the visibility of each light of an area
  at the pixel, which the shading model receives in `RenderShadingLight::visibility`, so no model changes.
- **The two steps are separate.** A renderer calls the trace, then the denoiser, which an application may replace
  (`denoiser` of the description).
- **A pixel has one ratio** for all its lights of an area. The trace reads no material, so blended draws cast no
  shadow, masked ones are opaque, and blended surfaces are not shadowed. A directional light's shadow is the shadow
  map's, which cuts masked and blended draws by their alpha. The deferred renderer draws the depth of the types that
  its layout does not store before the trace, so the surfaces that it draws forward are shadowed too.
- **A debug view is an option of the renderer** (`show`): the samples, the ratio, the motion, the disocclusion and the
  history.

## Probe volumes

A probe volume (`pr/render_probes.h`) is a grid of probes over a box of the world. Each probe holds the irradiance that
arrives at it from every direction and the distances to the surfaces about it, and rays of a ray scene keep them up to
date. It is the first of the renderer's techniques of global illumination, because it needs rays alone, works with every
frame renderer, the forward renderer too, since a shaded point needs only its position and its normal, and needs no
temporal filter or denoiser. The method is Majercik et al., "Dynamic Diffuse Global Illumination with Ray-Traced
Irradiance Fields" (JCGT 2019), with the changes of Majercik et al., "Scaling Probe-Based Real-Time Dynamic Global
Illumination for Production" (JCGT 2021).

- **A volume is a retained object of the application's**, as a ray scene is. Its description is the grid: the first
  probe's place, the spacing and the count along each axis. `prRenderProbeVolumeDescFromBox` fits one to a box with a
  cell to spare on every side, since a volume weighs itself to zero over its outer cells. Each face of the box lies
  between two planes of probes. A room's walls on a plane of probes leave those probes to be placed and classified by
  how the ray scene rounds: in the probes page, ray queries and the scene in buffers woke 1576 and 1851 probes, and
  the floor in shade differed by 20% between them. With the faces between planes, they differ by 0.3%.
- **The frame step follows the content's pattern.** After the ray scene's step, the application calls
  `prRenderProbeVolumeFrame`, which adds the frame's update to the graph and returns the volume's state for the frame.
  The application passes the state to each renderer as `probes` of its description. A renderer without one lights its
  surfaces with the environment alone, as before.
- **Each probe has two maps in octahedral layout with a border of one texel**: its irradiance in 8 by 8 texels, and the
  mean and the mean square of the distance to the surfaces about it in 16 by 16 (2019, section 3). The maps are tiles
  of two atlases of half floats.
- **A round of updates is three passes.** The trace casts a spherical Fibonacci set of rays from each probe of the
  round, turned by a rotation chosen at random for each round (Marques et al., 2013; 2019, section 4.2), and shades
  what each ray meets with the scene's own materials, through the geometry's triangles as a ray scene's hit is shaded.
  The point is lit by its emission, by the light set, each light tested with a shadow ray (toward a point of its
  surface chosen at random for a light of an area), and by its surroundings: the volume as it was before the round,
  which carries the light that bounced before, so the bounces add up over rounds (2019, section 5.3). Where the
  environment has a distribution, the environment's part of that light is a sample of the distribution tested with a
  shadow ray, so a wall in the shade of the environment's sun passes none of it on. A ray that meets nothing reads the
  environment. One that meets a back face counts no light and a fifth of its distance (2021, section 4.1). The blend
  then mixes each texel's cosine-weighted mean of the rays into its map, by the hysteresis (2019, equation 1). The map
  holds the irradiance linearly, not in the 2021 paper's perceptual encoding (section 4.2): the encoding's blend of the
  fifth root of a noisy estimate darkens its mean, and rises slowly toward brighter light. The depth's weights are a
  power of the cosine. The last pass places and classifies new probes. After a frame's rounds, a pass measures the
  volume's convergence, which is read back (`prRenderProbeVolumeConvergence`).
- **The budget bounds a frame's cost.** A frame updates the next `budget` probes in the order of their indices, and
  wraps, so every probe is updated once in each ceil(probes / budget) frames. A probe that is off or asleep keeps its
  place in the order and traces nothing.
- **A volume settles when it begins, and when its light changes much.** Each update records the probe's residual: the
  change of its irradiance that the rays asked for, as a part of what it held. The mean residual of the awake probes is
  near zero once the volume has converged, and while it converges it is (1 - R) times the part of the light that the
  volume lacks, where R is the part of the light that the scene's surfaces return. A settling volume updates every
  probe in each frame, or `settleBudget` probes, at a hysteresis of 0.5, until the residual is below 0.005, and
  settles again if the residual passes 0.05. In the probes page's closed room, whose volume updates a quarter of its
  probes in a frame once settled, the floor in shade reached 90% of the path tracer's light after 19 frames with
  settling, and after about 400 frames without it.
- **A new probe is placed in its first five updates** (2021, sections 5 and 6), each of which replaces its maps. A probe
  that sees back faces in more than a quarter of its rays moves through the nearest one, and one that sees front faces
  in different directions moves toward the farthest. A probe never moves more than half the spacing along an axis.
  After the fifth update, a probe still inside geometry is off, one with a surface nearer than a cell's diagonal is
  awake, and the rest are asleep. Only an awake probe lights a point. The volume assumes static geometry: an
  application that moves it calls `prRenderProbeVolumeReset`.
- **A point reads the eight probes about it**, moved off its surface by the self-shadow bias (2021, equation 2). The
  renderer weighs each probe once for the point (`renderProbeCage`), by its trilinear weight and by the one-sided
  Chebyshev bound that the point lies within what the probe sees (2019, section 5.2). Each direction that the model
  asks for then weighs it by a smooth test of the side of the plane that it lies on, and by a falloff of the weights
  below 5% (`renderProbeCageRead`). The irradiance blends as its square root (2021, Listing 2).
- **The environment's light of a direction is occluded by what the probes know.** A probe's map holds, beside the
  irradiance E, the cosine-weighted part V of its rays that met nothing. About a direction d the environment is seen in
  the part V and the scene's surfaces elsewhere, so the radiance is V(d) Lenv(d) + max(E(d) - V(d) Eenv(d), 0), with
  the irradiance divided by pi (`pr/render_surroundings.slang`). In the open it is the environment, and in a closed room
  it is the room's mean light. It assumes that the environment is no brighter where the probes see it than elsewhere,
  and it fails as a cosine lobe in place of a narrow one fails: a smooth floor reflects a blur of the room, a small
  window is spread over the lobe, and something between the point and its probes is missed.
- **A volume needs bindless.** Shading what a ray meets needs the hit's vertices and its material's textures, which only
  a device with bindless reaches, and the forward renderer's passes have no Texture slot left for the atlases on a
  device without it (31 of Vulkan's 32 push descriptors). On such a device, WebGPU among them,
  `prRenderProbeVolumeCreate` returns NotSupported and the renderers light with the environment.

| option | default | source |
| --- | --- | --- |
| rays a probe | 128 | 2019: 64 to 256 |
| hysteresis | 0.97 | 2019, section 4.4: 0.85 to 0.98 |
| hysteresis while settling | 0.5 | the probes page against the path tracer |
| bounds of the residual | 0.005 and 0.05 | the probes page's noise of 0.001 in the mean |
| self-shadow bias | 0.3 | 2021, equation 2 |
| power of the depth's cosine | 50 | 2019, section 4.4, which gives no number |
| back faces of a probe inside geometry | 0.25 | 2021, Listing 4 |
| faster convergence of a changed texel | on | 2021, section 4.3: 0.25 and 0.8 |

## Binding tiers

A device with `PrGpuFeatureFlag_Bindless` reaches resources by the handles in the records and the uniforms. Any other
device reaches them through slots. One source serves both tiers: it compiles twice, and a macro switches only the small
functions that load a record or sample a texture.

- **Both tiers draw the same pixels, to within rounding.** The two libraries compile the same arithmetic beside
  different code to reach a texture, and fast math lets a compiler fuse and reassociate each where its code allows, so
  a pixel may differ by the last bit of a half float. The tests allow that much. A set that needs the same bits
  compiles with `PRECISE_MATH`, which costs some speed.
- **Entry points that should not share slots are separate sources**, one for each pass, because every entry point of
  a source has every slot that the source declares.
- **A pipeline numbers its own slots.** A slot assignment belongs to a pipeline: a pass's shader library and the C
  code that binds for it. A header that the pass's C and Slang share numbers each kind densely from zero, so the
  device's limits of one pipeline (`PrGpuSlotLimits`) apply to exactly what the pipeline declares. Two pipelines may
  give one resource different numbers. Nothing binds by name.
- **lib/render's files name the resources, and a pipeline says where they are.** Each file of lib/render's Slang that
  reads a resource through a slot declares the slot at a macro, such as `PR_RENDER_SLOT_INSTANCES`, which the
  pipeline's header defines before the include. The file's top comment lists its macros, and a file that misses one
  does not compile. A frame renderer's pass build includes the header first (`pr_render_pass_shaders`, `SLOTS`).
  lib/render's own pipelines, the mesh cull, the deformation, the light clustering, the display, the meter and the
  environment filter, have small headers of their own.
- **A content binds at the numbers that the pass gives it.** A pass hands each draw's content its pipeline with the
  pipeline's `PrRenderContentSlots`: where the scene's instances, draws and parts go, and the slots that it gives the
  material's textures. The renderer fills them from its header's constants. The renderer binds the rest: the materials'
  buffer, the lights and their clusters, the shadow map, the environment and the tables.
- **A pass gives a material as many texture slots as its budget leaves**, at most the tier's 16
  (`kPrRenderMaterialMaxTextureSlots`), as `PR_RENDER_SLOT_MATERIAL_TEXTURES` in its header. The forward renderer's
  passes give 9. A draw there binds the material's textures, the shadow map, the environment and the tables, 12
  Texture slots, and the 6 Buffer slots of the records, the materials, the lights and the clusters. With the uniform
  buffer, those take 31 of Vulkan's 32 push descriptors (a Texture slot is two), which bounds the material at 9.
- **The scene behind a surface takes the last of the material's slots**, in the passes that draw a material that
  reads it. Such a material samples one texture fewer with slots, and `prRenderMaterialTextureLimit` says so.
- **A material type with no more textures than a pass gives draws alike on both tiers.** Its texture of index i is in
  slot i, and the compiler knows the slot wherever a material type names a texture by a constant.
- **A larger type draws alike on both tiers while its material names no more textures than the pass gives**, whichever
  they are. The renderer records each texture's place among the different textures that a material names, in the
  order of the type's texture indices, in the material's data. A pass binds those textures in that order, and the
  shader reads each texture's slot from the material's data, so the data serves passes that give any number of slots.
  That choice of slot in the shader costs time: in Sponza, drawn with slots on an Apple M5 Max, it added 0.25 ms to a
  frame of 2.8 ms when the Khronos PBR type was drawn that way, which is why a type that fits uses its indices.
- **A material that names more textures than a pass's slots hold loses the rest in that pass, and says so.** Each
  texture past them reads as the stand-in that its type declares: what the material reads while texels have not
  arrived, so the surface is never a metal, and never glows, for want of them. `prRenderMaterialTextureLimit` returns
  the number of textures that the renderer's passes sample (`PrRenderOptions::materialTextureSlots`), so a loader
  knows before it sets a material. It can then pack several textures into one, or choose a type with fewer.
- **The materials are one buffer on both tiers.** A second buffer for the textures and the parameters would take
  another of the passes' storage buffers.
- **A scene's draws are in one order on both tiers**: by alpha mode and culling, then by material type, then by
  material, then by mesh. A pass therefore changes its pipeline once for each type, and within a type a device
  without bindless binds a material's textures once.

## The display

The display draw applies an exposure, a tone map and sRGB's encoding.

- **The display transform is replaceable.** A view's color is a scene-referred texture of the graph. The display draw
  is one pass that reads it. An application that wants another tone map, a color grade or its own encoding reads the
  texture in a pass of its own and does not call the display draw.
- **The display draw draws into a pass of the application's**, so that lib/draw's 2D composes over the view in the
  same pass.
- **Three tone maps** (`PrRenderToneMap`). None is right for every scene, and each distorts something.
  - **Neutral** is Khronos's PBR Neutral tone mapper, and the default. It shows a base color under even light as it
    was authored: it changes no value below 0.8 but for the 4% that a dielectric reflects, and it compresses only the
    highlights above that. It distorts dim colors, as described below.
  - **ACES on each channel** applies the ACES filmic curve to red, green and blue alone. It keeps neutrals neutral
    and gives a scene the contrast of film. It does not keep hue: a channel is compressed whatever the other two
    hold, so a bright orange turns yellow and a bright sky turns cyan, and the curve's toe saturates dark colors.
  - **ACES on luminance** applies the same curve to a color's luminance and scales the color by the ratio of the
    mapped luminance to the luminance. It keeps hue at every exposure, and saturation while the scaled color fits
    the display. A color that does not fit is mixed with the gray of its own luminance until it does, so bright
    saturated colors turn pale and the brightest turn white, without a change of hue. A saturated color is shown as
    dark as its luminance is: under the curve's toe, a dim pure blue is darker than the other two maps show it.
- **The ACES curve is the reference's, at the reference's exposure.** The curve is Narkowicz's fit, with its input
  scaled by one half. It is then within 0.014 of the tone scale of ACES 1.0's reference rendering for an sRGB display
  in a dim surround, on the neutral axis, over 8 stops either side of middle gray, as the reference's CTL computes it.
  Narkowicz's post gives 0.6 as the factor for the original curve, but the fit scaled by 0.6 is up to 0.063 from that
  tone scale. That rendering is darker than the scene: it shows middle gray, 0.18, as 0.10, and diffuse white as 0.62,
  and the curve shows them as 0.11 and 0.62. An exposure of 1.45 shows middle gray as middle gray, and an exposure of 2
  gives the curve as Narkowicz published it.
- **Headroom is for highlights.** A tone map's curve maps scene values into what a display without headroom shows. On
  a display with headroom, the part of the curve above diffuse white is scaled about that point, in its input and its
  output alike, until its ceiling is the headroom. So every color up to diffuse white is shown exactly as a display
  without headroom shows it, the curve keeps its slope there, and a headroom of 1 changes nothing.
- **The neutral map is made for even light.** It takes a dielectric's 4% from every channel, and from a color whose
  darkest channel is below 0.08 it takes more of that channel than a dielectric put there: a channel of 0.04 is shown
  as 0.01. So what a scene lights dimly, such as a shadow that only the sky fills, is shown darker and more saturated
  than it is. A scene under a sun wants its exposure and its surfaces chosen with that in mind, or the ACES curve on
  luminance, whose toe darkens such a shadow and leaves its saturation as it is.

## Testing

The tests render small views offscreen and read them back as floats. They run on each backend that the system has a
device for, with handles and with slots alone, under validation. A validation message fails a test. On the web, the
page tests run them on WebGPU, with slots.

- **Against the equations.** A test computes what a pixel should hold and compares: a white furnace over each lobe and
  each layer, a mask's cutoff, the falloff of a light, a shadow's penumbra against the part of the light's disc in
  view, exposure against ISO 12232 and ISO 2720, the sky against its own integral and against published daylight, and
  deformation against the same arithmetic on the CPU.
- **Against each other.** Slots are compared with handles, backend with backend, and each renderer with the forward
  renderer away from geometric edges. The deferred renderer is compared through its wide layout, which loses nothing
  that the comparison can see. A comparison allows a difference only where the renderers differ by design, such as the
  derivatives that they give a material.
- **The contracts.** The update model is tested with commits from several threads while frames render, resources that
  have not arrived, and a lost device. Each mistake that the shader build reports has a set that makes it, and the test
  reads the message.
- **A shader set of the tests' own** has material types, shading models and tables that the library does not, so the
  tests draw what an application would add.
- **`./dev.sh suite model`** draws each of Khronos's sample assets with every renderer and on both binding tiers.
- **`PR_TEST_GPU_BACKENDS`** narrows the devices of a run to the backends that it names, separated by commas, as in
  `PR_TEST_GPU_BACKENDS=metal,vulkan`. Every backend that the system has runs by default.

`examples/render_features` has a page for each feature, as a small procedural scene. Its shader set adds material
types, a shading model and a terrain of the example's own. `--page NAME --capture FILE` writes one page at a fixed
time, `--list` names the pages, and `--visibility` and `--deferred` choose the renderer. Its tests draw every page with
each renderer on each backend.
