// The conversions that the viewer's pipelines make (conversions.h).

#include "tools/viewer/conversions.h"

#include "pr/hash.h"

#include <cstdio>

namespace viewer {

namespace fs = std::filesystem;

namespace {

// Returns the key of a conversion: everything that its output depends on.
std::string keyOf(const Source& input, const Converter& converter, const ConversionSettings& settings) {
    char numbers[160];
    std::snprintf(numbers, sizeof(numbers), "%u %u %u %u %u %u %.6f %gx%g %u", uint32_t(input.format),
        uint32_t(input.scripts), uint32_t(input.fitted), uint32_t(settings.text.shaper),
        uint32_t(settings.text.hinting), uint32_t(settings.media), settings.time, double(settings.viewport.x),
        double(settings.viewport.y), uint32_t(settings.archival));
    return converter.name + "\n" + fs::absolute(input.path).string() + "\n" + input.query + "\n" +
        input.settings.string() + "\n" + input.capture.string() + "\n" + numbers;
}

// Returns the file that the conversion keyed `key` writes to: in the cache's conversions, named for its input's file
// and its key.
fs::path pathOf(const Source& input, const std::string& key, PrDrawWriterBackend format) {
    char hash[24];
    std::snprintf(hash, sizeof(hash), "-%016llx", static_cast<unsigned long long>(prHashBytes(key.data(), key.size(), 0)));
    const char* extension = format == PrDrawWriterBackend_Svg ? ".svg" : ".pdf";
    return viewerCache() / "conversions" / (fileNameOf(input.path.stem().string()) + hash + extension);
}

} // namespace

void Conversion::finish(PrStatus status) {
    status_ = status;
    done_.store(true, std::memory_order_release);
}

Source Conversion::output() const {
    return writtenSource(path_, format_, paged_);
}

Conversions::Conversions(const Rasterizer& rasterizer) : rasterizer_(rasterizer), thread_([this] { run(); }) {}

Conversions::~Conversions() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    thread_.join();
    for (Job& job : jobs_)
        job.conversion->finish(PrStatus_Cancelled);
}

std::shared_ptr<Conversion> Conversions::get(const Source& input, const Converter& converter,
        const ConversionSettings& given, bool* PR_NULLABLE created) {
    ConversionSettings settings = conversionSettings(input.format, given);
    settings.archival = converter.archival;
    std::string key = keyOf(input, converter, settings);
    if (created != nullptr)
        *created = false;
    std::shared_ptr<Conversion>& conversion = made_[key];
    if (conversion != nullptr)
        return conversion;
    PrDrawWriterBackend format = converter.output == Format_Svg ? PrDrawWriterBackend_Svg : PrDrawWriterBackend_Pdf;
    // The browser prints its pages, as Prax prints a page for print media.
    bool paged = converter.kind == ConverterKind_Browser || convertsPaged(input.format, settings.media);
    conversion = std::make_shared<Conversion>(pathOf(input, key, format), format, paged);
    if (converter.kind == ConverterKind_Prax) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            jobs_.push_back(Job{input, format, settings, conversion});
        }
        wake_.notify_one();
    } else if (created != nullptr) {
        *created = true;
    }
    return conversion;
}

void Conversions::run() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (stopping_)
                return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        job.conversion->finish(convert(job.input, job.format, job.settings, rasterizer_, job.conversion->path(),
            &stopping_));
    }
}

} // namespace viewer
