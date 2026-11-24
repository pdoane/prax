# Stages

`lib/stage` presents one or a few models: what they stand on, what lights them, how they are exposed, and the sphere
that frames them. It is the policy that a model viewer, a product page and an editor's preview share, so showing an
asset well takes no code of the application's. It links `lib/model`, `lib/render` and `lib/geom`. The header
`pr/stage.h` states each call's contract. This file covers what the library is for, how its parts relate, and what it
promises.

## What a stage is

- **A stage hands values to the application.** Content, lights and the environment are parameters of the frame
  ([render.md](render.md#composition)). Each frame, a stage gives what a frame renderer's description takes: the
  lights, the environment, the time, the view's exposure and a probe volume (`PrStageFrame`, `prStageFrame`). The
  application passes them to the renderer, beside anything of its own.
- **A stage keeps one thing in the application's scene: the ground.** The ground is an instance in the scene of the
  placements that the stage presents. So the scene's one mesh content draws the ground with the models, and the
  shadow map covers both. A scene of the stage's own would make the application add a second content to every frame.
- **A stage presents placements** (`prStageAdd`), any number, and follows them: their bounds through their
  animations, the lighting that their assets bring, and their arrival as their models load (`prStageUpdate`).
- **A stage knows no camera and no input.** It gives the sphere of what it presents (`prStageSphere`), which a camera
  controller fits ([camera.md](camera.md#framing)), and a revision that changes with the sphere (`prStageRevision`).

## Light

- **The light follows what the assets bring** (`PrStageEnvironment_Auto`). An asset with an environment is lit by
  it. One with lights of its own is lit by them alone. One that brings neither is lit by the analytic sky of a clear
  day ([render.md](render.md#the-sky)), whose sun casts the shadows on the ground. A stage may be told which to use
  (`PrStageLighting`), or be given an environment of its own as a texture source (`prStageSetEnvironment`), which it
  reads as the renderer reads any environment.
- **An image's sun is a light** ([render.md](render.md#an-images-sun)). Where the environment's image has a sun, the
  stage lights with it as a directional light that casts the shadows, in a scene of the stage's own that includes the
  scene's lights (`prRenderSceneIncludeLights`), and with the image's residual. The frame hands a tracer the scene's
  lights and the whole image (`PrStageFrame::tracedLights`). `PrStageLighting::environmentSun` turns it off.
- **Exposure follows the light** (`PrStageExposure`). By default the stage reads the frame's light as an incident-light
  meter at the sphere's center: a clear day's daylight, an asset's own lights at their units, or an environment by its
  luminance. A meter of the view's image refines it when the application gives the stage one (`prStageSetMeter`). A
  manual EV100 overrides both.
- **A probe volume gives the indirect light** ([render.md](render.md#probe-volumes)). The stage fits a volume to the
  box of what it presents, with probes about a sixteenth of its longest side apart, at most 8192 of them, and a frame
  updates 1024 of them with 128 rays each. The volume carries the light that the scene's surfaces bounce, its emission
  among it, and hides the environment from what the scene encloses, so the inside of a room is lit through its windows
  and by its lamps. The stage keeps a ray scene of its scene for it, and fits the volume again when the sphere changes.
  It needs a renderer that keeps its meshes for rays (`PrRenderOptions::rayTracing`) on a device with bindless, and is
  on by default where it has them (`PrStageLighting::probes`).
- **Emission's unit follows the light** (`PrStageEmission_Auto`): nits for an asset that brings light of its own, and
  the display's white otherwise, so an asset that glows does not vanish under a sky of 100,000 lux.

## The ground

- **The ground is a matte plane under what the stage presents**, at the lowest point of its bounds through its
  animations, with the albedo of the sky's own ground (`kPrStageGroundAlbedo`). It reaches far enough that its edge lies
  within a few pixels of the horizon, where the sky's ground takes over, so it shows no edge.
- **It receives the shadows** of the stage's sun and casts none. It is absent where the stage is told to show none
  (`prStageSetGround`).

## Framing

- **The sphere holds what the stage presents through its animations**, which lib/model samples at steps over each
  animation without moving the placement (`prModelPlacementAnimationBounds`). So a camera fit once does not cut off a
  limb that swings out later.
- **It changes as models arrive.** A model whose description has not arrived has no bounds. The sphere grows when it
  does, and the revision tells a controller to fit again.

## A model on screen

`examples/model_minimal` opens a file, presents it on a stage, orbits it and draws it in a GPU view of a Studio window
(`pr/studio_window.h`). The Studio application makes the device, the swap chain, the texture cache and each frame's
graph. The program keeps its renderer as an object of the application's device (`prStudioAppDeviceObject`), which the
application makes again on a new device. Before each frame's rounds, the model, the stage and the camera move on:

```c
prModelUpdate(model);
prStageUpdate(stage, delta);
if (prStageRevision(stage) != fitted && prStageSphere(stage, &sphere)) {
    prCameraOrbitFit(&orbit, sphere);
    fitted = prStageRevision(stage);
}
prCameraOrbitAdvance(&orbit, &input, delta);
```

The view's render adds the stage's light, the scene's content and one view to the frame's graph, and the display pass
maps the result into the texture that the window shows:

```c
PrRenderContentFrame* content = prRenderContentPrepare(meshContent, graph, NULL, 0);
PrStageFrame lit;
prStageFrame(stage, graph, content, &lit);
PrRenderForwardViewDesc view = prRenderForwardViewDescDefault();
view.camera = prCameraOrbitCamera(&orbit, aspect);
view.extent = extent;
view.exposure = lit.exposure;
PrRenderForwardDesc desc = prRenderForwardDescDefault();
desc.contents = &content;
desc.contentCount = 1;
desc.lights = lit.lights;
desc.environment = lit.environment;
desc.time = lit.time;
desc.probes = lit.probes;
desc.views = &view;
desc.viewCount = 1;
prRenderForwardAdd(forward, graph, &desc, &textures);
prRenderDisplayAdd(render, graph, textures.color, shown, &display);
```
