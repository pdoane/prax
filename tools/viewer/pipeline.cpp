// The stages of a pane's pipeline (pipeline.h).

#include "tools/viewer/pipeline.h"

#include "tools/viewer/source_lottie.h"

#include <filesystem>

namespace viewer {

namespace {

namespace fs = std::filesystem;

constexpr const char* kThirdParty = PR_THIRD_PARTY_DIR;

// A Lottie player that plays an animation in the browser: its name, its page in tools/suite/lottie, and the file of
// third_party that it needs, which dev.sh fetches.
struct Player {
    const char* name;
    const char* page;
    const char* needs;
};

constexpr Player kPlayers[] = {
    {"lottie-web", "player.html", "lottie-web/lottie.min.js"},
    {"Skottie", "skottie.html", "canvaskit/canvaskit.wasm"},
    {"dotLottie", "dotlottie.html", "dotlottie-web/index.js"},
};

// Returns the players that are fetched, found once.
const std::vector<const Player*>& fetchedPlayers() {
    static const std::vector<const Player*> fetched = [] {
        std::vector<const Player*> players;
        std::error_code error;
        for (const Player& player : kPlayers) {
            if (fs::exists(fs::path(kThirdParty) / player.needs, error))
                players.push_back(&player);
        }
        return players;
    }();
    return fetched;
}

// Returns true if the system's browser prints a page of the format into a PDF.
bool browserPrints(Format format) {
    return format == Format_Html || format == Format_Svg;
}

// Returns the name of a stage that is offered.
const std::string& nameOf(const std::string& name) {
    return name;
}

template <typename Stage>
const std::string& nameOf(const Stage& stage) {
    return stage.name;
}

// Returns the index of the entry of `offered` that `name` names, or -1.
template <typename Stage>
int named(const std::vector<Stage>& offered, std::string_view name) {
    for (size_t i = 0; i < offered.size(); ++i) {
        if (names(name, nameOf(offered[i])))
            return int(i);
    }
    return -1;
}

// Returns the index of the entry of `offered` that `wanted` names, or else of the one that `fallback` names, or else 0.
template <typename Stage>
size_t chosen(const std::vector<Stage>& offered, const std::string& wanted, const std::string& fallback) {
    int index = named(offered, wanted);
    if (index < 0)
        index = named(offered, fallback);
    return size_t(index < 0 ? 0 : index);
}

// Returns the name of Prax's converter or the browser's into `format`, as "Prax → PDF".
std::string converterName(const char* converter, Format format) {
    return std::string(converter) + " → " + formatName(format);
}

} // namespace

std::vector<std::string> inputsOf(const Document& document) {
    std::vector<std::string> inputs;
    for (const Input& input : document.inputs)
        inputs.push_back(input.name);
    return inputs;
}

std::vector<Converter> convertersOf(Format format) {
    std::vector<Converter> converters = {Converter{.output = format}};
    // Prax writes a PDF as it is, and for archiving as PDF/A-4.
    converters.push_back(Converter{ConverterKind_Prax, converterName("Prax", Format_Pdf), Format_Pdf});
    converters.push_back(Converter{ConverterKind_Prax, converterName("Prax", Format_Pdf) + "/A", Format_Pdf, true});
    converters.push_back(Converter{ConverterKind_Prax, converterName("Prax", Format_Svg), Format_Svg});
    if (browserPrints(format))
        converters.push_back(Converter{ConverterKind_Browser, converterName("Browser", Format_Pdf), Format_Pdf});
    return converters;
}

std::vector<Renderer> renderersOf(Format format, const Converter& converter) {
    Format output = converter.kind == ConverterKind_None ? format : converter.output;
    std::vector<Renderer> renderers = {Renderer{}};
    if (browserShows(output))
        renderers.push_back(Renderer{.kind = RendererKind_Browser, .name = "Browser"});
    if (output == Format_Lottie) {
        for (const Player* player : fetchedPlayers())
            renderers.push_back(Renderer{.kind = RendererKind_Player, .name = player->name, .player = player->page});
    }
    return renderers;
}

bool names(std::string_view name, const std::string& offered) {
    return fileNameOf(std::string(name)) == fileNameOf(offered);
}

Resolved resolve(const Document& document, const Pipeline& wanted, const Pipeline& fallback) {
    Resolved resolved;
    resolved.input = uint32_t(chosen(inputsOf(document), wanted.input, fallback.input));
    Format format = document.inputs[resolved.input].source.format;
    std::vector<Converter> converters = convertersOf(format);
    resolved.converter = converters[chosen(converters, wanted.converter, fallback.converter)];
    std::vector<Renderer> renderers = renderersOf(format, resolved.converter);
    resolved.renderer = renderers[chosen(renderers, wanted.renderer, fallback.renderer)];
    return resolved;
}

std::string rendererUrl(const Renderer& renderer, const Source& stage) {
    if (renderer.kind == RendererKind_Browser)
        return browserUrl(stage);
    if (renderer.kind == RendererKind_Player && renderer.player != nullptr)
        return lottiePlayerUrl(renderer.player, stage.path);
    return {};
}

std::string pipelineName(const Document& document, const Resolved& pipeline) {
    std::string name = document.inputs.size() > 1 ? document.inputs[pipeline.input].name + " → " : "";
    if (pipeline.converter.kind != ConverterKind_None)
        name += pipeline.converter.name + " → ";
    return name + pipeline.renderer.name;
}

bool parsePipeline(std::string_view text, Pipeline* out) {
    std::vector<std::string> stages;
    for (size_t start = 0;;) {
        size_t slash = text.find('/', start);
        stages.emplace_back(text.substr(start, slash == std::string_view::npos ? slash : slash - start));
        if (stages.back().empty())
            return false;
        if (slash == std::string_view::npos)
            break;
        start = slash + 1;
    }
    // Every format offers None and Prax's converters, and HTML the browser's too, so HTML's are every converter.
    std::vector<Converter> converters = convertersOf(Format_Html);
    Pipeline pipeline{};
    if (stages.size() == 3) {
        if (named(converters, stages[1]) < 0)
            return false;
        pipeline.input = stages[0];
        pipeline.converter = stages[1];
    } else if (stages.size() == 2) {
        (named(converters, stages[0]) >= 0 ? pipeline.converter : pipeline.input) = stages[0];
    } else if (stages.size() != 1) {
        return false;
    }
    pipeline.renderer = stages.back();
    *out = pipeline;
    return true;
}

} // namespace viewer
