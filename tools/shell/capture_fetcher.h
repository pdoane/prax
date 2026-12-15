// Captured pages: the local copy of what a page loads from other origins, as tools/pages/pages.py saves it, answered in
// place of the network, so that a captured page never reaches the network and loads the same on every run.
//
// A fetcher composes captures in front of another fetcher (pr/fetch.h): it answers the captured URLs from their files,
// fails the URLs that a capture left out as network errors, and passes any other request on.

#pragma once

#include "pr/base.h"
#include "pr/fetch.h"
#include "pr/fetch_intercept.h"
#include "pr/net.h"

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>

PR_ASSUME_NONNULL_BEGIN

namespace page_host {

// The resources of the captures added to it, which its fetchers answer. Adding is safe while a fetcher answers on its
// network's loop. It outlives its fetchers.
class Captures {
public:
    // Adds the capture `capture`, a JSON file that holds the page's URL ("url") and the Content-Type it was served with
    // ("type"), each resource that was captured ("resources": an array of {"url", "file", "type"}, each file relative
    // to the JSON's directory), and each that was left out ("omitted": an array of {"url", "reason"}). A request for a
    // captured URL is answered from its file with its type, whatever its host, and a request for an omitted URL is a
    // network error. A captured response is the local copy of what the page loads, so it is answered as a local one is:
    // as from the request's own origin, with no CORS check. The page's URL is answered from `page`, or from the HTML
    // file beside the JSON if `page` is empty. Writes the page's URL to `pageUrl`. Returns false, saying why on stderr,
    // if the file cannot be read.
    bool add(const std::filesystem::path& capture, std::string* pageUrl, const std::filesystem::path& page = {});

    // Serves `file` with `type`, and with `language` as its Content-Language, each of which may be empty, for the URL
    // `location`, or a network error if `file` is empty. Does nothing if `location` is not a URL.
    void add(PrStringView location, const std::filesystem::path& file, PrStringView type,
        PrStringView language = PrStringView{nullptr, 0});

    // Stops serving the URL `location`, which a fetcher then passes on.
    void remove(PrStringView location);

    // Returns a fetcher on `net` that answers the captured URLs and passes any other request to `next`, which outlives
    // it. The caller destroys it on the network's loop (prFetchNetworkDestroy), before `next`.
    PrFetchNetwork* fetcher(PrNet* net, PrFetchNetwork* next);

    // Returns the MIME type that a server serves a file as, by its extension, or the empty string for an extension that
    // it does not know.
    static const char* contentTypeOf(const std::filesystem::path& file);

private:
    // A captured resource: its file, or empty if the capture omitted it, and the Content-Type and the Content-Language
    // that it is served with, if known.
    struct Resource {
        std::filesystem::path file;
        std::string type;
        std::string language;
    };

    // Returns `location` serialized without its fragment, as requests are keyed, or the empty string if it is not a
    // URL.
    static std::string keyOf(PrStringView location);

    static void answer(void* PR_NULLABLE context, PrFetchInterceptRequest* request);

    std::mutex mutex_;                              // guards `resources_`, which the loop reads
    std::map<std::string, Resource> resources_;     // by serialized URL
};

} // namespace page_host

PR_ASSUME_NONNULL_END
