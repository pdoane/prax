// The JavaScript half of web page surfaces (PrSurfaceKind_HtmlElement, pr/surface.h), which Emscripten links into every
// program that links lib/surface (--js-library). A swap chain that draws into an element looks the element up once,
// when the swap chain is created, and keeps its canvas.

addToLibrary({
    // Returns the canvas that a swap chain draws into for the page element whose ID is the `idSize` bytes at `id`: the
    // element itself if it is a canvas, and otherwise a new canvas added to fill the element. Returns null if the page
    // has no such element.
    $prSurfaceHtmlCanvas__deps: ["$prWebString"],
    $prSurfaceHtmlCanvas: function(id, idSize) {
        const element = document.getElementById(prWebString(id, idSize));
        if (element === null)
            return null;
        if (element instanceof HTMLCanvasElement)
            return element;
        const canvas = document.createElement("canvas");
        canvas.style.display = "block";
        canvas.style.width = "100%";
        canvas.style.height = "100%";
        canvas.prSurfacePlaced = true;
        element.appendChild(canvas);
        return canvas;
    },

    // Releases a canvas from prSurfaceHtmlCanvas, and removes it from the page if prSurfaceHtmlCanvas added it.
    $prSurfaceHtmlCanvasRelease: function(canvas) {
        if (canvas.prSurfacePlaced)
            canvas.remove();
    },
});
