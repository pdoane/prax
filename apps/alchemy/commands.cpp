// Alchemy's commands and key bindings.

#include "apps/alchemy/commands.h"

#include "pr/array.h"
#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/lock.h"
#include "pr/min_max.h"
#include "pr/string.h"
#include "pr/ui_text_edit.h"

#include "apps/alchemy/prompt_text.h"

namespace alchemy {

using namespace pr;

struct CommandSpec;

// The context that the registry passes to a command: the shell and the command's spec.
struct CommandContext {
    Shell* shell;
    const CommandSpec* spec;
};

// A command's implementation: what it does with the shell and its arguments, and its state, if it has one.
typedef void (*RunFn)(Shell& shell, PrCommandCall* call);
typedef PrCommandStateFlags (*StateFn)(Shell& shell);

// A command of the table.
struct CommandSpec {
    const char* id;
    const char* title;
    const char* category;
    RunFn run;
    StateFn PR_NULLABLE state = nullptr;
    const PrCommandField* PR_NULLABLE params = nullptr;
    uint32_t paramCount = 0;
    const PrCommandField* PR_NULLABLE result = nullptr;
    PrCommandFlags flags = 0;
    const char* description = "";
};

namespace {

// The platform's chord for fullscreen: Control-Command-F on Apple's platforms, and F11 elsewhere.
#if defined(__APPLE__)
constexpr const char* kFullscreenChord = "Ctrl Cmd F";
#else
constexpr const char* kFullscreenChord = "F11";
#endif

// Makes the window fullscreen, or a Normal window again.
void toggleFullscreen(Shell& s) {
    if (s.window == nullptr)
        return;
    bool full = prAppWindowState(s.window) == PrAppWindowState_Fullscreen;
    prAppWindowSetState(s.window, full ? PrAppWindowState_Normal : PrAppWindowState_Fullscreen);
}

PrCommandStateFlags disabledUnless(bool enabled) {
    return enabled ? 0 : PrCommandStateFlag_Disabled;
}

PrCommandStateFlags whenConnected(Shell& s) {
    return disabledUnless(s.state->connection == ConnectionState_Connected);
}

PrCommandStateFlags whenSelected(Shell& s) {
    return disabledUnless(gallerySelected(s.state->gallery) != nullptr);
}

PrCommandStateFlags whenRecorded(Shell& s) {
    return disabledUnless(selectedRecord(*s.state) != nullptr);
}

// Returns the prompt field that holds the keyboard, as an index into the shell's fields, or -1.
int focusedPrompt(const Shell& s) {
    if (s.ui == nullptr)
        return -1;
    for (int i = 0; i < 2; ++i) {
        if (s.promptFields[i] != kPrLayoutNodeNone && prUiIsFocusWithin(s.ui, s.promptFields[i]))
            return i;
    }
    return -1;
}

String& promptText(Shell& s, int field) {
    return field == 0 ? s.state->params.prompt : s.state->params.negativePrompt;
}

// Adds `steps` presses of the weight chords to the attention of the run at the focused prompt's caret.
void adjustWeight(Shell& s, int steps) {
    int field = focusedPrompt(s);
    if (field < 0)
        return;
    PrUi* ui = s.ui;
    String& text = promptText(s, field);
    PrUiTextSelection selection = prUiTextEditSelection(ui, s.promptFields[field]);
    uint32_t start = min(selection.anchor, selection.caret);
    uint32_t end = max(selection.anchor, selection.caret);
    WeightEdit edit;
    if (!promptWeightAdjust(text, start, end, steps * kPromptWeightStep, &edit))
        return;
    text.replace(edit.begin, edit.end - edit.begin, edit.text);
    uint32_t written = edit.begin + edit.text.count();
    prUiTextEditSetSelection(ui, s.promptFields[field], PrUiTextSelection{.anchor = edit.begin, .caret = written});
}

// The parts of a recorded operation that alchemy.use takes, as parseUseWhat reads them.
constexpr PrStringView kUseWhats[] = {
    "prompt", "negative", "promptLine", "negativeLine", "model", "loras", "sampling", "aspect", "seed", "strength",
    "upscale", "outpaint", "detector", "source", "all",
};

// The parameters of alchemy.insertEmbedding and alchemy.use.
constexpr PrCommandField kInsertEmbedding[] = {
    {.name = "name", .kind = PrCommandValueKind_String, .required = true, .description = "A part of an embedding's name"},
    {.name = "negative", .kind = PrCommandValueKind_Bool, .description = "Insert into the negative prompt"},
};
constexpr PrCommandField kUse[] = {
    {
        .name = "operation",
        .kind = PrCommandValueKind_Integer,
        .required = true,
        .description = "The operation of the record, from the oldest",
    },
    {
        .name = "what",
        .kind = PrCommandValueKind_Enum,
        .required = true,
        .description = "What of the operation to use",
        .values = kUseWhats,
        .valueCount = uint32_t(countOf(kUseWhats)),
    },
    {.name = "line", .kind = PrCommandValueKind_Integer, .description = "The line of promptLine or negativeLine"},
};

void runInsertEmbedding(Shell& s, PrCommandCall* call) {
    PrStringView part = prCommandCallString(call, "name", "");
    for (const String& name : s.state->catalog.embeddings) {
        if (prAsciiContainsFold(name, part)) {
            insertEmbedding(s, prCommandCallBool(call, "negative", false) ? 1 : 0, name);
            return;
        }
    }
    setStatus(*s.state, "No embedding on the server matches that name.");
}

void runUse(Shell& s, PrCommandCall* call) {
    UseWhat what = parseUseWhat(prCommandCallString(call, "what", ""));
    int64_t operation = prCommandCallInteger(call, "operation", -1);
    int64_t line = prCommandCallInteger(call, "line", 0);
    if (what == UseWhat_Count || operation < 0 || line < 0 ||
            !useRecorded(*s.state, uint32_t(operation), what, uint32_t(line)))
        setStatus(*s.state, "The record does not state that.");
}

void copyImage(Shell& s) {
    Array<uint8_t> pixels;
    PrUVec2 extent = selectedPixels(*s.state, &pixels);
    PrAppDataContent content{
        .forms = PrAppDataFormFlag_Image,
        .image = PrPixelView{pixels.data(), size_t(extent.x) * 4, extent},
    };
    bool copied = extent.x != 0 && s.app != nullptr &&
        prAppDataWrite(s.app, kPrAppDataSourceClipboard, &content) == PrStatus_Ok;
    setStatus(*s.state, copied ? "Copied the image." : "The image could not be copied.");
}

// Stages the clipboard's image in the import's dialog, and requests the frame that shows it.
void imageRead(void* PR_NULLABLE context, PrStatus status, PrPixelView pixels) {
    Shell& s = *static_cast<Shell*>(context);
    if (status == PrStatus_Ok) {
        stageImport(*s.state, pixels);
    } else {
        s.state->import.open = true;
        s.state->import.message = "The clipboard could not be read.";
    }
    if (s.window != nullptr)
        prAppWindowRequestFrame(s.window);
}

void pasteImage(Shell& s) {
    openImport(*s.state);
    if (s.app != nullptr)
        prAppDataReadImage(s.app, kPrAppDataSourceClipboard, imageRead, &s);
}

void setMode(Shell& s, OperationMode mode) {
    s.state->mode = mode;
}

PrCommandStateFlags checkedIf(bool checked) {
    return checked ? PrCommandStateFlag_Checked : 0;
}

// The modes of a run, as modeName names them.
constexpr PrStringView kModes[] = {"generate", "upscale", "outpaint", "detail"};

// The parameters that alchemy.setParameters takes, which automation uses to describe a run.
constexpr PrCommandField kParameters[] = {
    {
        .name = "mode",
        .kind = PrCommandValueKind_Enum,
        .description = "The operation of the next run",
        .values = kModes,
        .valueCount = uint32_t(countOf(kModes)),
    },
    {.name = "prompt", .kind = PrCommandValueKind_String, .description = "The positive prompt"},
    {.name = "negative", .kind = PrCommandValueKind_String, .description = "The negative prompt"},
    {.name = "checkpoint", .kind = PrCommandValueKind_String, .description = "A part of a checkpoint's name"},
    {.name = "sampler", .kind = PrCommandValueKind_String, .description = "A sampler's name"},
    {.name = "scheduler", .kind = PrCommandValueKind_String, .description = "A scheduler's name"},
    {.name = "steps", .kind = PrCommandValueKind_Integer, .description = "Sampling steps, 1 to 150"},
    {.name = "cfg", .kind = PrCommandValueKind_Number, .description = "Guidance scale, 1 to 30"},
    {.name = "seed", .kind = PrCommandValueKind_Integer, .description = "The seed, which locks it"},
    {.name = "batch", .kind = PrCommandValueKind_Integer, .description = "Images per run, 1 to 8"},
    {.name = "width", .kind = PrCommandValueKind_Integer, .description = "Width in pixels, which overrides the ladder"},
    {.name = "height", .kind = PrCommandValueKind_Integer, .description = "Height in pixels, which overrides the ladder"},
};

// Returns the first of `names` that contains `part`, or `current` if none does.
String matchName(const Array<String>& names, PrStringView part, PrStringView current) {
    for (const String& name : names) {
        if (prAsciiContainsFold(name, part))
            return name;
    }
    return current;
}

void setParameters(Shell& s, PrCommandCall* call) {
    AppState& st = *s.state;
    GenerateParams& p = st.params;
    if (prCommandCallHas(call, "mode"))
        st.mode = parseMode(prCommandCallString(call, "mode", ""), st.mode);
    if (prCommandCallHas(call, "prompt"))
        p.prompt = prCommandCallString(call, "prompt", "");
    if (prCommandCallHas(call, "negative"))
        p.negativePrompt = prCommandCallString(call, "negative", "");
    if (prCommandCallHas(call, "checkpoint"))
        p.checkpoint = matchName(st.catalog.checkpoints, prCommandCallString(call, "checkpoint", ""), p.checkpoint);
    if (prCommandCallHas(call, "sampler"))
        p.sampler = matchName(st.catalog.samplers, prCommandCallString(call, "sampler", ""), p.sampler);
    if (prCommandCallHas(call, "scheduler"))
        p.scheduler = matchName(st.catalog.schedulers, prCommandCallString(call, "scheduler", ""), p.scheduler);
    if (prCommandCallHas(call, "steps"))
        p.steps = uint32_t(clamp<int64_t>(prCommandCallInteger(call, "steps", p.steps), 1, 150));
    if (prCommandCallHas(call, "cfg"))
        p.cfg = clamp(prCommandCallNumber(call, "cfg", p.cfg), 1.0, 30.0);
    if (prCommandCallHas(call, "seed")) {
        int64_t seed = prCommandCallInteger(call, "seed", 0);
        p.seed = seed > 0 ? uint64_t(seed) : 0;
        p.seedLocked = true;
    }
    if (prCommandCallHas(call, "batch"))
        p.batch = uint32_t(clamp<int64_t>(prCommandCallInteger(call, "batch", p.batch), 1, 8));
    if (prCommandCallHas(call, "width") || prCommandCallHas(call, "height")) {
        setCustomSize(st.dims, true);
        st.dims.size.width = uint32_t(clamp<int64_t>(prCommandCallInteger(call, "width", st.dims.size.width), 64, 4096));
        st.dims.size.height = uint32_t(clamp<int64_t>(prCommandCallInteger(call, "height", st.dims.size.height), 64, 4096));
    }
}

// What alchemy.status reports.
constexpr PrCommandField kStatusMembers[] = {
    {.name = "connected", .kind = PrCommandValueKind_Bool, .required = true, .description = "Connected to the server"},
    {.name = "status", .kind = PrCommandValueKind_String, .required = true, .description = "The status line"},
    {.name = "runs", .kind = PrCommandValueKind_Integer, .required = true, .description = "The runs in flight"},
    {.name = "images", .kind = PrCommandValueKind_Integer, .required = true, .description = "The images of the gallery"},
    {
        .name = "selected",
        .kind = PrCommandValueKind_String,
        .required = true,
        .description = "The path of the selected image, or empty",
    },
};
constexpr PrCommandField kStatus = {
    .kind = PrCommandValueKind_Object,
    .fields = kStatusMembers,
    .fieldCount = uint32_t(countOf(kStatusMembers)),
};

void reportStatus(Shell& s, PrCommandCall* call) {
    PrJsonWriter* w = prCommandCallResult(call);
    if (w == nullptr)
        return;
    AppState& st = *s.state;
    prJsonWriterBeginObject(w);
    prJsonWriterKey(w, "connected");
    prJsonWriterBool(w, st.connection == ConnectionState_Connected);
    prJsonWriterKey(w, "status");
    prJsonWriterString(w, st.status);
    prJsonWriterKey(w, "runs");
    prJsonWriterNumber(w, runsInFlight(st));
    prJsonWriterKey(w, "images");
    prJsonWriterNumber(w, double(st.gallery.entries.count()));
    const GalleryEntry* selected = gallerySelected(st.gallery);
    prJsonWriterKey(w, "selected");
    prJsonWriterString(w, selected != nullptr ? selected->path : String());
    prJsonWriterEndObject(w);
}

constexpr CommandSpec kSpecs[] = {
    // Runs.
    {
        .id = "alchemy.generate",
        .title = "Generate",
        .category = "Run",
        .run = [](Shell& s, PrCommandCall*) { generate(*s.state); },
        .state = whenConnected,
    },
    {
        .id = "alchemy.interrupt",
        .title = "Stop the Run",
        .category = "Run",
        .run = [](Shell& s, PrCommandCall*) { interruptRun(*s.state); },
        .state = [](Shell& s) { return disabledUnless(runsInFlight(*s.state) != 0); },
    },
    {
        .id = "alchemy.connect",
        .title = "Connect to the Server",
        .category = "Server",
        .run = [](Shell& s, PrCommandCall*) { connectServer(*s.state); },
    },
    {
        .id = "alchemy.disconnect",
        .title = "Disconnect",
        .category = "Server",
        .run = [](Shell& s, PrCommandCall*) { disconnectServer(*s.state); },
        .state = whenConnected,
    },
    {
        .id = "alchemy.mode.generate",
        .title = "Generate Mode",
        .category = "Mode",
        .run = [](Shell& s, PrCommandCall*) { setMode(s, OperationMode_Generate); },
        .state = [](Shell& s) { return checkedIf(s.state->mode == OperationMode_Generate); },
        .flags = PrCommandFlag_Checkable,
    },
    {
        .id = "alchemy.mode.upscale",
        .title = "Upscale Mode",
        .category = "Mode",
        .run = [](Shell& s, PrCommandCall*) { setMode(s, OperationMode_Upscale); },
        .state = [](Shell& s) { return checkedIf(s.state->mode == OperationMode_Upscale); },
        .flags = PrCommandFlag_Checkable,
    },
    {
        .id = "alchemy.mode.outpaint",
        .title = "Outpaint Mode",
        .category = "Mode",
        .run = [](Shell& s, PrCommandCall*) { setMode(s, OperationMode_Outpaint); },
        .state = [](Shell& s) { return checkedIf(s.state->mode == OperationMode_Outpaint); },
        .flags = PrCommandFlag_Checkable,
    },
    {
        .id = "alchemy.mode.detail",
        .title = "Detail Mode",
        .category = "Mode",
        .run = [](Shell& s, PrCommandCall*) { setMode(s, OperationMode_Detail); },
        .state = [](Shell& s) { return checkedIf(s.state->mode == OperationMode_Detail); },
        .flags = PrCommandFlag_Checkable,
    },

    // Parameters.
    {
        .id = "alchemy.newSeed",
        .title = "New Seed",
        .category = "Parameters",
        .run = [](Shell& s, PrCommandCall*) {
            s.state->params.seed = drawSeed(*s.state);
            s.state->params.seedLocked = true;
        },
    },
    {
        .id = "alchemy.lockSeed",
        .title = "Lock the Seed",
        .category = "Parameters",
        .run = [](Shell& s, PrCommandCall*) { s.state->params.seedLocked = !s.state->params.seedLocked; },
        .state = [](Shell& s) { return checkedIf(s.state->params.seedLocked); },
        .flags = PrCommandFlag_Checkable,
    },
    {
        .id = "alchemy.swapDimensions",
        .title = "Swap Width and Height",
        .category = "Parameters",
        .run = [](Shell& s, PrCommandCall*) { swapDimensions(s.state->dims); },
    },
    {
        .id = "alchemy.clearSource",
        .title = "Clear the Source Image",
        .category = "Parameters",
        .run = [](Shell& s, PrCommandCall*) { clearSource(*s.state); },
        .state = [](Shell& s) { return disabledUnless(!s.state->params.sourcePath.isEmpty()); },
    },
    {
        .id = "alchemy.increaseWeight",
        .title = "Increase Attention",
        .category = "Prompt",
        .run = [](Shell& s, PrCommandCall*) { adjustWeight(s, 1); },
        .flags = PrCommandFlag_Hidden,
    },
    {
        .id = "alchemy.decreaseWeight",
        .title = "Decrease Attention",
        .category = "Prompt",
        .run = [](Shell& s, PrCommandCall*) { adjustWeight(s, -1); },
        .flags = PrCommandFlag_Hidden,
    },
    {
        .id = "alchemy.setParameters",
        .title = "Set Parameters",
        .category = "Parameters",
        .run = setParameters,
        .params = kParameters,
        .paramCount = uint32_t(countOf(kParameters)),
        .description = "Sets the parameters of the next run. Each argument that is given replaces one parameter.",
    },
    {
        .id = "alchemy.status",
        .title = "Status",
        .category = "Server",
        .run = reportStatus,
        .result = &kStatus,
        .flags = PrCommandFlag_Hidden | PrCommandFlag_Query,
        .description = "Reports the connection, the status line, the runs in flight and the selected image.",
    },

    {
        .id = "alchemy.insertEmbedding",
        .title = "Insert Embedding",
        .category = "Prompt",
        .run = runInsertEmbedding,
        .params = kInsertEmbedding,
        .paramCount = uint32_t(countOf(kInsertEmbedding)),
        .description = "Writes the token of the first embedding whose name holds `name` into a prompt.",
    },
    {
        .id = "alchemy.configureServer",
        .title = "Server...",
        .category = "Server",
        .run = [](Shell& s, PrCommandCall*) { s.state->serverOpen = true; },
    },

    // The gallery.
    {
        .id = "alchemy.back",
        .title = "Back",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { historyBack(*s.state); },
        .state = [](Shell& s) { return disabledUnless(canGoBack(*s.state)); },
    },
    {
        .id = "alchemy.forward",
        .title = "Forward",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { historyForward(*s.state); },
        .state = [](Shell& s) { return disabledUnless(canGoForward(*s.state)); },
    },
    {
        .id = "alchemy.previousImage",
        .title = "Previous Image",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { galleryStep(s.state->gallery, -1); },
    },
    {
        .id = "alchemy.nextImage",
        .title = "Next Image",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { galleryStep(s.state->gallery, 1); },
    },
    {
        .id = "alchemy.useAsSource",
        .title = "Use as Source",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { useAsSource(*s.state); },
        .state = whenSelected,
    },
    {
        .id = "alchemy.usePrompt",
        .title = "Use Prompt",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { usePrompt(*s.state); },
        .state = whenRecorded,
    },
    {
        .id = "alchemy.useSeed",
        .title = "Use Seed",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { useSeed(*s.state); },
        .state = whenRecorded,
    },
    {
        .id = "alchemy.useAspect",
        .title = "Use Aspect Ratio",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { useAspect(*s.state); },
        .state = whenRecorded,
    },
    {
        .id = "alchemy.useAll",
        .title = "Use All Settings",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { useAll(*s.state); },
        .state = whenRecorded,
    },
    {
        .id = "alchemy.use",
        .title = "Use Recorded Settings",
        .category = "Image",
        .run = runUse,
        .state = whenRecorded,
        .params = kUse,
        .paramCount = uint32_t(countOf(kUse)),
        .flags = PrCommandFlag_Hidden,
        .description = "Carries a group of one operation of the selected image's record into the parameters.",
    },
    {
        .id = "alchemy.copyImage",
        .title = "Copy Image",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { copyImage(s); },
        .state = whenSelected,
    },
    {
        .id = "alchemy.importImage",
        .title = "Import Image...",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { openImport(*s.state); },
    },
    {
        .id = "alchemy.pasteImage",
        .title = "Paste Image...",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { pasteImage(s); },
    },
    {
        .id = "alchemy.revealSource",
        .title = "Reveal the Source in the Browser",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) {
            gallerySelect(s.state->gallery, galleryIndexOf(s.state->gallery, s.state->params.sourcePath));
        },
        .state = [](Shell& s) {
            const Gallery& gallery = s.state->gallery;
            return disabledUnless(galleryIndexOf(gallery, s.state->params.sourcePath) < gallery.entries.count());
        },
    },
    {
        .id = "alchemy.deleteImage",
        .title = "Delete Image...",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { requestDelete(*s.state); },
        .state = whenSelected,
    },
    {
        .id = "alchemy.rescan",
        .title = "Rescan the Gallery",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) { galleryRescan(s.state->gallery); },
    },
    {
        .id = "alchemy.openGallery",
        .title = "Open the Gallery Folder",
        .category = "Image",
        .run = [](Shell& s, PrCommandCall*) {
            if (s.app != nullptr)
                prAppOpenUrl(s.app, format("file://{}", s.state->gallery.dir));
        },
    },

    // The view.
    {
        .id = "alchemy.toggleInfo",
        .title = "Image Info",
        .category = "View",
        .run = [](Shell& s, PrCommandCall*) { s.state->showInfo = !s.state->showInfo; },
        .state = [](Shell& s) { return checkedIf(s.state->showInfo); },
        .flags = PrCommandFlag_Checkable,
    },
    {
        .id = "alchemy.togglePreview",
        .title = "Live Preview",
        .category = "View",
        .run = [](Shell& s, PrCommandCall*) { s.state->showPreview = !s.state->showPreview; },
        .state = [](Shell& s) { return checkedIf(s.state->showPreview); },
        .flags = PrCommandFlag_Checkable,
    },
    {
        .id = "view.fullscreen",
        .title = "Full Screen",
        .category = "View",
        .run = [](Shell& s, PrCommandCall*) { toggleFullscreen(s); },
        .state = [](Shell& s) {
            return checkedIf(s.window != nullptr && prAppWindowState(s.window) == PrAppWindowState_Fullscreen);
        },
        .flags = PrCommandFlag_Checkable,
    },
    {
        .id = "view.palette",
        .title = "Command Palette...",
        .category = "View",
        .run = [](Shell& s, PrCommandCall*) { s.paletteRequested = true; },
        .flags = PrCommandFlag_Hidden,
    },
};

constexpr size_t kSpecCount = countOf(kSpecs);

// A default binding of a chord to a command, the shell's own or the application's, in a context.
struct DefaultBinding {
    const char* chord;
    const char* command;
    PrStringView context;
    PrAppKeyBindingKind kind = PrAppKeyBindingKind_Normal;
};

// The shell's default bindings.
constexpr DefaultBinding kBindings[] = {
    {"Cmd Enter", "alchemy.generate", ""},
    {"Cmd .", "alchemy.interrupt", ""},
    {"Cmd Shift C", "alchemy.connect", ""},
    {"Cmd 1", "alchemy.mode.generate", ""},
    {"Cmd 2", "alchemy.mode.upscale", ""},
    {"Cmd 3", "alchemy.mode.outpaint", ""},
    {"Cmd 4", "alchemy.mode.detail", ""},
    {"Cmd Alt Up", "alchemy.increaseWeight", kContextParameters},
    {"Cmd Alt Down", "alchemy.decreaseWeight", kContextParameters},
    {"Cmd [", "alchemy.back", ""},
    {"Cmd ]", "alchemy.forward", ""},
    {"Left", "alchemy.previousImage", kContextGallery},
    {"Right", "alchemy.nextImage", kContextGallery},
    {"Cmd C", "alchemy.copyImage", kContextGallery},
    {"Cmd V", "alchemy.pasteImage", kContextGallery},
    {"Cmd Backspace", "alchemy.deleteImage", "", PrAppKeyBindingKind_Override},
    {"I", "alchemy.toggleInfo", ""},
    {"P", "alchemy.togglePreview", ""},
    {kFullscreenChord, "view.fullscreen", ""},
    {"Cmd Shift P", "view.palette", ""},
    // The dialog of an import takes the same paste as the gallery.
    {"Cmd V", "alchemy.pasteImage", kContextImport},
    {"Cmd Q", "app.quit", ""},
};

void runBinding(void* PR_NULLABLE context, PrCommandCall* call) {
    const CommandContext* binding = static_cast<const CommandContext*>(context);
    binding->spec->run(*binding->shell, call);
}

PrCommandStateFlags stateBinding(void* PR_NULLABLE context) {
    const CommandContext* binding = static_cast<const CommandContext*>(context);
    return binding->spec->state != nullptr ? binding->spec->state(*binding->shell) : 0;
}

} // namespace

Commands* commandsCreate(Shell* shell, PrCommandRegistry* registry) {
    CommandContext* contexts = new CommandContext[kSpecCount];
    Commands* commands = new Commands{registry, prAppKeymapCreate(), shell, contexts};
    for (size_t i = 0; i < kSpecCount; ++i) {
        const CommandSpec& spec = kSpecs[i];
        contexts[i] = CommandContext{shell, &spec};
        PrCommandDesc desc{
            .id = spec.id,
            .title = spec.title,
            .category = spec.category,
            .description = spec.description,
            .flags = spec.flags,
            .params = spec.params,
            .paramCount = spec.paramCount,
            .result = spec.result,
            .run = runBinding,
            .state = stateBinding,
            .context = &contexts[i],
        };
        prCommandRegistryAdd(commands->registry, &desc);
    }
    for (const DefaultBinding& binding : kBindings)
        prAppKeymapBind(commands->keymap, binding.chord, binding.command, binding.context, binding.kind);
    return commands;
}

void commandsDestroy(Commands* PR_NULLABLE commands) {
    if (commands == nullptr)
        return;
    prAppKeymapDestroy(commands->keymap);
    for (size_t i = 0; i < kSpecCount; ++i)
        prCommandRegistryRemove(commands->registry, kSpecs[i].id);
    delete[] commands->contexts;
    delete commands;
}

void insertEmbedding(Shell& shell, int field, PrStringView filename) {
    String& text = promptText(shell, field);
    uint32_t start = text.count();
    uint32_t end = start;
    PrLayoutNode node = shell.promptFields[field];
    bool placed = shell.ui != nullptr && node != kPrLayoutNodeNone && shell.promptTouched[field];
    if (placed) {
        PrUiTextSelection selection = prUiTextEditSelection(shell.ui, node);
        start = min(min(selection.anchor, selection.caret), start);
        end = min(max(selection.anchor, selection.caret), end);
    }
    String token = embeddingInsertText(text, start, end, filename);
    text.replace(start, end - start, token);
    if (shell.ui != nullptr && node != kPrLayoutNodeNone) {
        uint32_t caret = start + token.count();
        prUiTextEditSetSelection(shell.ui, node, PrUiTextSelection{.anchor = caret, .caret = caret});
        prUiSetFocus(shell.ui, node);
    }
}

void runCommand(const Commands& commands, PrStringView id) {
    PrCommandIndex index = prCommandRegistryFind(commands.registry, id);
    if (index == kPrCommandMissing || (prCommandRegistryState(commands.registry, index) & PrCommandStateFlag_Disabled))
        return;
    prCommandRegistryRunDirect(commands.registry, id);
}

} // namespace alchemy
