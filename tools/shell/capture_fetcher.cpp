// Captured pages (capture_fetcher.h).

#include "tools/shell/capture_fetcher.h"

#include "pr/json.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/url.h"

#include "tools/harness/harness.h"

#include <cstdio>

using namespace harness;
using namespace pr;

namespace page_host {

bool Captures::add(const std::filesystem::path& capture, std::string* pageUrl, const std::filesystem::path& page) {
    PrTextBuffer text = {};
    PrJson* json = prJsonCreate();
    bool ok = harnessReadFile(&text, capture.string().c_str()) && prJsonParse(json, prTextBufferView(&text), nullptr);
    if (!ok) {
        std::fprintf(stderr, "%s: not a capture\n", capture.string().c_str());
        prTextBufferReset(&text);
        prJsonDestroy(json);
        return false;
    }
    PrStringView url = prJsonString(json, prJsonMember(json, 0, "url"));
    *pageUrl = std::string(url.data != nullptr ? url.data : "", url.size);
    // The page itself is served from its file, with the type that it was served with.
    std::filesystem::path html = !page.empty() ? page : std::filesystem::path(capture).replace_extension(".html");
    add(url, html, prJsonString(json, prJsonMember(json, 0, "type")));
    uint32_t resources = prJsonMember(json, 0, "resources");
    for (uint32_t i = 0;; ++i) {
        uint32_t entry = prJsonElement(json, resources, i);
        if (entry == kPrJsonMissing)
            break;
        PrStringView file = prJsonString(json, prJsonMember(json, entry, "file"));
        if (file.data != nullptr) {
            add(prJsonString(json, prJsonMember(json, entry, "url")),
                capture.parent_path() / std::string(file.data, file.size), prJsonString(json, prJsonMember(json, entry, "type")));
        }
    }
    // What the capture omitted fails, rather than reaching the network.
    uint32_t omitted = prJsonMember(json, 0, "omitted");
    for (uint32_t i = 0;; ++i) {
        uint32_t entry = prJsonElement(json, omitted, i);
        if (entry == kPrJsonMissing)
            break;
        add(prJsonString(json, prJsonMember(json, entry, "url")), {}, PrStringView{nullptr, 0});
    }
    prTextBufferReset(&text);
    prJsonDestroy(json);
    return true;
}

std::string Captures::keyOf(PrStringView location) {
    PrUrl* url = nullptr;
    if (location.data == nullptr || prUrlCreate(location, nullptr, PrCharset_Utf8, &url) != PrStatus_Ok)
        return {};
    PrRawString serialized = prUrlSerialize(url, PrUrlSerialization_ExcludeFragment);
    PrStringView href = prRawStringView(&serialized);
    std::string key(href.data, href.size);
    prRawStringReset(&serialized);
    prUrlDestroy(url);
    return key;
}

void Captures::add(PrStringView location, const std::filesystem::path& file, PrStringView type, PrStringView language) {
    std::string key = keyOf(location);
    if (key.empty())
        return;
    std::lock_guard<std::mutex> lock(mutex_);
    resources_[key] = {
        file,
        std::string(type.data != nullptr ? type.data : "", type.size),
        std::string(language.data != nullptr ? language.data : "", language.size),
    };
}

void Captures::remove(PrStringView location) {
    std::string key = keyOf(location);
    std::lock_guard<std::mutex> lock(mutex_);
    resources_.erase(key);
}

PrFetchNetwork* Captures::fetcher(PrNet* net, PrFetchNetwork* next) {
    PrFetchInterceptDesc desc{.net = net, .request = answer, .context = this, .next = next};
    return prFetchInterceptCreate(&desc);
}

const char* Captures::contentTypeOf(const std::filesystem::path& file) {
    struct ContentType {
        const char* extension;
        const char* type;
    };
    constexpr ContentType kTypes[] = {
        {".html", "text/html"},
        {".htm", "text/html"},
        {".xhtml", "application/xhtml+xml"},
        {".xht", "application/xhtml+xml"},
        {".svg", "image/svg+xml"},
        {".md", "text/markdown"},
        {".markdown", "text/markdown"},
        {".xml", "application/xml"},
        {".css", "text/css"},
        {".js", "text/javascript"},
        {".mjs", "text/javascript"},
        {".json", "application/json"},
        {".png", "image/png"},
        {".gif", "image/gif"},
        {".jpg", "image/jpeg"},
    };
    std::string extension = file.extension().string();
    for (const ContentType& entry : kTypes) {
        if (extension == entry.extension)
            return entry.type;
    }
    return "";
}

// Answers a request on the loop: a captured resource from its file, with the type that it was served with, and any
// other request by passing it on. A captured response is basic, with no CORS check, as a fetcher answers a file: URL,
// whatever the request's mode. A resource that the capture omitted, or whose file does not load, is a network error.
void Captures::answer(void* PR_NULLABLE context, PrFetchInterceptRequest* request) {
    Captures& captures = *static_cast<Captures*>(context);
    Resource resource;
    {
        std::lock_guard<std::mutex> lock(captures.mutex_);
        std::map<std::string, Resource>::const_iterator found =
            captures.resources_.find(std::string(request->desc.url.data, request->desc.url.size));
        if (found == captures.resources_.end()) {
            prFetchInterceptRequestPass(request);
            return;
        }
        resource = found->second;
    }
    PrTextBuffer text = {};
    if (resource.file.empty() || !harnessReadFile(&text, resource.file.string().c_str())) {
        prTextBufferReset(&text);
        prFetchInterceptRequestFail(request, PrNetError_Refused);
        return;
    }
    std::string type = resource.type.empty() ? contentTypeOf(resource.file) : resource.type;
    PrFetchHeader headers[2];
    uint32_t headerCount = 0;
    if (!type.empty())
        headers[headerCount++] = PrFetchHeader{"Content-Type", type};
    if (!resource.language.empty())
        headers[headerCount++] = PrFetchHeader{"Content-Language", resource.language};
    PrFetchInterceptResponse response{
        .status = 200,
        .headers = headers,
        .headerCount = headerCount,
        .body = prStringBytes(prTextBufferView(&text)),
    };
    prFetchInterceptRequestRespond(request, &response);
    prTextBufferReset(&text);
}

} // namespace page_host
