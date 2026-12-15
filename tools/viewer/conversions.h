// The conversions that the viewer's pipelines make (pipeline.h): each made once for an input, a converter and the
// settings that the input's format reads (conversionSettings), into a file of the viewer's cache, and kept for as long
// as the viewer runs, so that a document shown again, or by both panes, shows the same file. Prax's conversions run on
// a thread of their own, one at a time, so that no frame waits for one. The system's browser makes its own on the
// application's thread, which its caller drives.

#pragma once

#include "pr/draw_writer.h"
#include "pr/status.h"

#include "tools/viewer/pipeline.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

// A conversion of an input into a file: where it is written, and once it is done, how it ended.
class Conversion {
public:
    Conversion(std::filesystem::path path, PrDrawWriterBackend format, bool paged) :
            path_(std::move(path)), format_(format), paged_(paged) {}

    const std::filesystem::path& path() const { return path_; }
    PrDrawWriterBackend format() const { return format_; }

    // Returns true once the conversion has ended, and then its status: PrStatus_Ok if the file is written.
    bool done() const { return done_.load(std::memory_order_acquire); }
    PrStatus status() const { return status_; }

    // Ends the conversion with `status`, from any thread.
    void finish(PrStatus status);

    // Returns the source that shows the written file (writtenSource): its pages if the input converted into its pages
    // (convertsPaged), and otherwise its one page.
    Source output() const;

private:
    std::filesystem::path path_;
    PrDrawWriterBackend format_;
    bool paged_;
    PrStatus status_ = PrStatus_Ok;
    std::atomic<bool> done_{false};
};

// The conversions that the viewer made, by what each was made of.
class Conversions {
public:
    // Prax's conversions draw with `rasterizer` (convert), whose parts outlive the conversions.
    explicit Conversions(const Rasterizer& rasterizer);
    Conversions(const Conversions&) = delete;
    Conversions& operator=(const Conversions&) = delete;

    // Cancels the conversion that runs, and those that wait, and stops the thread.
    ~Conversions();

    // Returns the conversion of `input` by `converter`, Prax's or the browser's, with `settings`. The first request of
    // each makes it: Prax's is queued for the thread, and the browser's is the caller's to make and finish, which
    // `created` tells it.
    std::shared_ptr<Conversion> get(const Source& input, const Converter& converter, const ConversionSettings& settings,
        bool* PR_NULLABLE created = nullptr);

private:
    // A conversion of Prax's that waits for the thread.
    struct Job {
        Source input;
        PrDrawWriterBackend format;
        ConversionSettings settings;
        std::shared_ptr<Conversion> conversion;
    };

    void run();

    Rasterizer rasterizer_;
    std::map<std::string, std::shared_ptr<Conversion>> made_;     // by key, used on the caller's thread
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> jobs_;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};

} // namespace viewer

PR_ASSUME_NONNULL_END
