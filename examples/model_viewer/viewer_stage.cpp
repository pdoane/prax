// The model viewer's stages: a model's way from a file's path to a scene, in three steps. readModel reads the file and
// makes a model and a placement of it, stageEnter populates a renderer with the model and puts the placement in a
// scene, and the window draws the scene each frame.

#include "examples/model_viewer/viewer_stage.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/construct.h"
#include "pr/format.h"
#include "pr/memory.h"
#include "pr/render_mesh_content.h"
#include "pr/text_buffer.h"
#include "pr/thread.h"

namespace model_viewer {

namespace {

// Opens a model of the stage's file, and waits for its description, with one placement, which plays the stage's
// animation if the model has it. The placement is in no scene until the stage enters a renderer. A file that is not an
// asset that the loader's formats read leaves the stage without a model, with the reason.
void readModel(Stage& stage) {
    PrModelOptions options = prModelOptionsDefault();
    options.textures = stage.loader->textures;
    options.pool = stage.loader->pool;
    PrModel* model = prModelOpenFile(stage.path, stage.loader->formats, &options);
    prModelWait(model);
    PrModelProgress progress = prModelProgress(model);
    if (progress.source != PrModelLoad_Ready) {
        if (progress.sourceStatus == PrStatus_Io)
            stage.reason = "the file cannot be read";
        else
            stage.reason = format("it is not an asset that the viewer reads ({})", prStatusName(progress.sourceStatus));
        prModelDestroy(model);
        return;
    }
    stage.model = model;
    PrModelPlacementDesc placed = prModelPlacementDescDefault(PrRenderScene{});
    stage.placement = prModelPlacementCreate(stage.model, &placed);
    if (stage.animation < prModelAnimationCount(stage.model))
        prModelPlacementSetAnimation(stage.placement, stage.animation, PrModelLoop_Repeat);
}

void readJob(void* PR_NULLABLE context) {
    Stage& stage = *static_cast<Stage*>(context);
    if (!stage.abandoned.load())
        readModel(stage);
    stage.isRead.store(true);
    stage.loader->jobs.fetchSub(1);
}

// Destroys what the stage made in its renderer beside the model's resources, which the model destroys.
void destroyScene(Stage& stage) {
    if (stage.render == nullptr)
        return;
    prStageDestroy(stage.presentation);
    prRenderContentDestroy(stage.content);
    prRenderSceneDestroy(stage.render, stage.scene);
    stage.presentation = nullptr;
    stage.content = nullptr;
    stage.render = nullptr;
}

void freeJob(void* PR_NULLABLE context) {
    Stage* stage = static_cast<Stage*>(context);
    Loader* loader = stage->loader;
    // The model leaves its renderer as it is destroyed, which waits for its running jobs.
    prModelDestroy(stage->model);
    destroyScene(*stage);
    destroy(stage);
    loader->jobs.fetchSub(1);
}

} // namespace

Stage* stageCreate(Loader& loader, PrStringView path, uint32_t animation) {
    Stage* stage = create<Stage>();
    stage->loader = &loader;
    stage->path = path;
    stage->animation = animation;
    stage->isRead.store(false);
    stage->abandoned.store(false);
    loader.jobs.fetchAdd(1);
    prTaskPoolPost(loader.serial, readJob, stage);
    return stage;
}

void stageDestroy(Stage* PR_NULLABLE stage) {
    if (stage == nullptr)
        return;
    stage->abandoned.store(true);
    stage->loader->jobs.fetchAdd(1);
    prTaskPoolPost(stage->loader->serial, freeJob, stage);
}

void stageEnter(Stage& stage, PrRender* render, const PrTextureSource* PR_NULLABLE environment, const PrStageDesc& desc) {
    PR_ASSERT(stage.isRead.load() && stage.render == nullptr);
    if (stage.model == nullptr)
        return;
    stage.render = render;
    stage.scene = prRenderSceneCreate(render);
    stage.content = prRenderMeshContentCreate(render, stage.scene);
    stage.presentation = prStageCreate(render, stage.scene, &desc);
    if (environment != nullptr)
        prStageSetEnvironment(stage.presentation, environment);
    prModelPopulate(stage.model, render);
    prModelPlacementSetScene(stage.placement, stage.scene);
    prStageAdd(stage.presentation, stage.placement);
}

void stageLeave(Stage& stage) {
    if (stage.render == nullptr)
        return;
    prModelPopulate(stage.model, nullptr);
    destroyScene(stage);
}

bool stageIsDrawn(const Stage& stage) {
    return stage.render != nullptr;
}

bool stageHasShape(const Stage& stage) {
    if (!stage.isRead.load())
        return false;
    if (stage.model == nullptr)
        return true;
    PrModelProgress progress = prModelProgress(stage.model);
    return stage.render != nullptr && progress.meshesReady + progress.meshesFailed == progress.meshCount;
}

bool stageIsLoaded(const Stage& stage) {
    return stage.isRead.load() && (stage.model == nullptr || prModelIsLoaded(stage.model));
}

void loaderWait(Loader& loader) {
    while (loader.jobs.load() != 0)
        prThreadSleep(1);
}

} // namespace model_viewer
