// The Lottie corpora that dev.sh fetches, as one collection each (suite_lottie.h). Each holds every animation in its
// corpus, drawn as its suite renders it (suites/<suite>/render.txt), and compared with the player that its suite
// compares the engine with (tools/suite/reftest.py). lottie-web, Skottie and dotLottie's player play in the browser
// (pipeline.h). An animation is a document whose inputs are its JSON and the snapshots that players took of it, each a
// page of stills on the page's clock: the snapshots of lottie-ios's tests, and rlottie's renders, which `./dev.sh
// compare lottie` captures.

#include "tools/viewer/suite_lottie.h"

#include "pr/count_of.h"
#include "pr/json.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace viewer {

using namespace pr;

namespace {

namespace fs = std::filesystem;

constexpr const char* kThirdParty = PR_THIRD_PARTY_DIR;
constexpr const char* kSuites = PR_SUITES_DIR;

// The animation's timing, as the snapshots' frames need it: the in point, the length in frames, and the frame rate.
struct Timing {
    double inPoint = 0;
    double length = 0;
    double rate = 30;
};

Timing timingOf(const fs::path& path) {
    Timing timing;
    PrJson* json = prJsonCreate();
    std::string text = readFile(path);
    if (prJsonParse(json, text, nullptr)) {
        timing.inPoint = prJsonNumber(json, prJsonMember(json, 0, "ip"), 0);
        timing.length = prJsonNumber(json, prJsonMember(json, 0, "op"), 0) - timing.inPoint;
        timing.rate = prJsonNumber(json, prJsonMember(json, 0, "fr"), 30);
    }
    prJsonDestroy(json);
    return timing;
}

// A snapshot that lottie-ios's tests took: where in the animation it is, as a progress in percent or a frame, and its
// file.
struct Snapshot {
    int at;
    bool frame;
    fs::path path;
};

// Returns the snapshots that lottie-ios's tests took with `engine`, by the name that the tests give a sample: its path
// within the samples, without its extension and with dashes for slashes.
std::map<std::string, std::vector<Snapshot>> snapshotsOf(const std::string& engine) {
    std::map<std::string, std::vector<Snapshot>> snapshots;
    fs::path directory = fs::path(kThirdParty) / "lottie" / "lottie-ios" / "Tests" / "__Snapshots__" / "SnapshotTests";
    std::error_code error;
    for (fs::directory_iterator it(directory, error), end; it != end; it.increment(error)) {
        if (error)
            break;
        std::string file = it->path().filename().string();
        if (!file.starts_with(engine + ".") || !file.ends_with(".png"))
            continue;
        std::string name = file.substr(engine.size() + 1, file.size() - engine.size() - 5);
        size_t dash = name.rfind('-');
        if (dash == std::string::npos)
            continue;
        Snapshot snapshot{std::atoi(name.c_str() + dash + 1), false, it->path()};
        name.resize(dash);
        if (name.ends_with("-Frame")) {
            name.resize(name.size() - 6);
            snapshot.frame = true;
        }
        snapshots[name].push_back(snapshot);
    }
    return snapshots;
}

// Adds lottie-ios's snapshots of the animation, of its main thread engine and of its Core Animation engine, at the
// times they show, to its inputs. A progress of 100% shows the animation's end.
void addLottieIos(Document& d, const fs::path& path, const fs::path& root) {
    static const std::pair<const char*, std::map<std::string, std::vector<Snapshot>>> engines[] = {
        {"lottie-ios snapshots", snapshotsOf("testMainThreadRenderingEngine")},
        {"lottie-ios (Core Animation) snapshots", snapshotsOf("testCoreAnimationRenderingEngine")},
    };
    std::string name = fs::relative(path, root).replace_extension().string();
    std::replace(name.begin(), name.end(), '/', '-');
    Timing timing = timingOf(path);
    for (const auto& [title, snapshots] : engines) {
        std::map<std::string, std::vector<Snapshot>>::const_iterator found = snapshots.find(name);
        if (found == snapshots.end() || !(timing.rate > 0))
            continue;
        double length = timing.length / timing.rate;
        std::vector<std::pair<double, fs::path>> shots;
        for (const Snapshot& snapshot : found->second) {
            double frame = snapshot.frame ? snapshot.at - timing.inPoint : snapshot.at / 100.0 * timing.length;
            shots.emplace_back(std::min(frame / timing.rate, length), snapshot.path);
        }
        std::sort(shots.begin(), shots.end());
        d.inputs.push_back(Input{title, Source{.path = snapshotPage(shots, length)}});
    }
}

// The frames of an animation that the Lottie suites compare, as fractions of its length (tools/suite/reftest.py).
constexpr double kSuiteFractions[] = {0, 0.25, 0.5, 0.75};

// Adds rlottie's renders of the animation at `path` under `root` to its inputs, as the references of the rlottie suite
// that ./dev.sh compare lottie captured, at each frame that the suite compares, if they were captured.
void addRlottie(Document& d, const fs::path& path, const fs::path& root) {
    fs::path captures = fs::path(kThirdParty) / "lottie-references" / "rlottie";
    std::error_code error;
    fs::path newest;
    fs::file_time_type newestTime{};
    for (fs::directory_iterator it(captures, error), end; !error && it != end; it.increment(error)) {
        if (it->is_directory() && (newest.empty() || it->last_write_time() > newestTime)) {
            newest = it->path();
            newestTime = it->last_write_time();
        }
    }
    Timing timing = timingOf(path);
    if (newest.empty() || !(timing.rate > 0))
        return;
    double length = std::max(timing.length, 0.0) / timing.rate;
    std::string relative = fs::relative(path, root).string();
    std::vector<std::pair<double, fs::path>> shots;
    for (size_t i = 0; i < countOf(kSuiteFractions); ++i) {
        fs::path shot = newest / (relative + "@" + std::to_string(i) + ".png");
        if (fs::exists(shot))
            shots.emplace_back(std::round(kSuiteFractions[i] * std::max(timing.length, 0.0)) / timing.rate, shot);
    }
    if (!shots.empty())
        d.inputs.push_back(Input{"rlottie snapshots", Source{.path = snapshotPage(shots, length)}});
}

// A corpus: the suite that runs it, its directory, and the pipeline that the suite compares the engine with: its player
// playing the animation, or its player's snapshots, an input.
struct Corpus {
    const char* name;
    const char* suite;
    fs::path root;
    const char* description;
    Pipeline compared;
};

// Returns a collection of every animation under the corpus's root, in path order.
Collection collectionOf(const Corpus& c) {
    Collection collection{
        c.name,
        512,
        512,
        [c] {
            std::vector<fs::path> files;
            std::error_code error;
            for (fs::recursive_directory_iterator it(c.root, error), end; it != end; it.increment(error)) {
                if (error)
                    break;
                if (it->is_regular_file() && it->path().extension() == ".json")
                    files.push_back(it->path());
            }
            std::sort(files.begin(), files.end());
            fs::path settings = fs::path(kSuites) / c.suite / "render.txt";
            std::vector<Document> documents;
            for (const fs::path& path : files) {
                Document d{
                    fs::relative(path, c.root).string(), c.description, {formatInput(fileSource(path, settings))},
                };
                addLottieIos(d, path, c.root);
                addRlottie(d, path, c.root);
                documents.push_back(std::move(d));
            }
            return documents;
        },
    };
    collection.panes[1] = c.compared;
    return collection;
}

} // namespace

std::vector<Collection> lottieCollections() {
    fs::path lottie = fs::path(kThirdParty) / "lottie";
    const Corpus corpora[] = {
        {
            "Lottie: lottie-ios", "lottie-ios", lottie / "lottie-ios" / "Tests" / "Samples", "lottie-ios's samples",
            Pipeline{.input = "lottie-ios snapshots"},
        },
        {
            "Lottie: Skottie", "skottie", lottie / "skia" / "resources" / "skottie", "Skottie's tests",
            Pipeline{.renderer = "Skottie"},
        },
        {
            "Lottie: rlottie", "rlottie", lottie / "rlottie" / "example" / "resource", "rlottie's examples",
            Pipeline{.input = "rlottie snapshots"},
        },
        {
            "Lottie: lottie-web", "lottie-web", lottie / "lottie-web", "lottie-web's animations",
            Pipeline{.renderer = "lottie-web"},
        },
    };
    std::vector<Collection> collections;
    for (const Corpus& c : corpora)
        if (fs::exists(c.root))
            collections.push_back(collectionOf(c));
    return collections;
}

} // namespace viewer
