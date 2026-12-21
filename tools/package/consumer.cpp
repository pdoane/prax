// A program over the libraries' public headers, as an application includes them: it makes and frees what it calls in
// the C API, on the backends that the package's build has, and keeps a function of the HTML engine's script layer, so
// that the link resolves that layer and everything that it links. It reads back the resource that its build staged
// (resource.txt), as an application reads the files that it is packaged with.

#include "pr/draw_picture.h"
#include "pr/font_hinter.h"
#include "pr/font_select.h"
#include "pr/html_js.h"
#include "pr/resource.h"
#include "pr/resource_select.h"
#include "pr/text.h"
#include "pr/text_select.h"

#include <stdio.h>
#include <string.h>

using namespace pr;

int main() {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    prDrawPictureRelease(prDrawRecorderFinish(recorder));
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrFontHinter* hinter = prFontHinterCreate(PrFontHinterBackend_Default);
    PrHtmlJsEngine* (*volatile create)(const PrHtmlJsEngineDesc*) = &prHtmlJsEngineCreate;
    // its text, whatever line ending a checkout gave the file
    static const char kResource[] = "a resource of the consumer";
    PrResources* resources = prResourcesCreate(PrResourceBackend_Default);
    const PrBlob* resource = resources != nullptr ? prResourcesOpen(resources, "package/resource.txt") : nullptr;
    bool read = resource != nullptr && prBlobBytes(resource).size >= sizeof kResource - 1 &&
        memcmp(prBlobBytes(resource).data, kResource, sizeof kResource - 1) == 0;
    prBlobRelease(resource);
    prResourcesDestroy(resources);
    bool ok = shaper != nullptr && create != nullptr && read;
    prFontHinterDestroy(hinter);
    prTextShaperDestroy(shaper);
    prDrawRecorderDestroy(recorder);
    printf("consumer: %s\n", ok                  ? "ok" : shaper == nullptr ? "no shaper" : create == nullptr ? "no HTML engine" :
        "its resource does not read back");
    return ok ? 0 : 1;
}
