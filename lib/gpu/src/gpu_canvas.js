// The table of a web page's canvases that PrGpuCanvas indexes (pr/gpu.h), which Emscripten links into every program
// that links lib/gpu (--js-library). Devices that hand out canvases, and the backends of other modules that draw into
// them or hand out images for them, share it through lib/gpu rather than through one another.

addToLibrary({
    // The entries, by PrGpuCanvas. An entry holds `canvas` and its 2D `context`, or an image that a context can draw,
    // such as a VideoFrame, as `canvas` with no context. A free slot is null, and zero means no canvas.
    $prGpuCanvases: [null],

    // Adds an entry for `canvas`, whose 2D context it creates with `options`, and returns its PrGpuCanvas, or zero if
    // the canvas has no 2D context.
    $prGpuCanvasAdd__deps: ["$prGpuCanvases"],
    $prGpuCanvasAdd: function(canvas, options) {
        const context = canvas.getContext("2d", options);
        if (context === null)
            return 0;
        let slot = prGpuCanvases.indexOf(null, 1);
        if (slot < 0)
            slot = prGpuCanvases.push(null) - 1;
        prGpuCanvases[slot] = {canvas, context};
        return slot;
    },

    // Adds an entry for an image that a context can draw, such as a VideoFrame, and returns its PrGpuCanvas. If `owned`
    // is true, removing the entry closes the image.
    $prGpuCanvasAddImage__deps: ["$prGpuCanvases"],
    $prGpuCanvasAddImage: function(image, owned) {
        let slot = prGpuCanvases.indexOf(null, 1);
        if (slot < 0)
            slot = prGpuCanvases.push(null) - 1;
        prGpuCanvases[slot] = {canvas: image, context: null, owned: owned === true};
        return slot;
    },

    // Frees an entry, and closes its image if the entry owns it.
    $prGpuCanvasRemove__deps: ["$prGpuCanvases"],
    $prGpuCanvasRemove: function(canvas) {
        const entry = prGpuCanvases[canvas];
        if (entry && entry.owned && entry.canvas.close)
            entry.canvas.close();
        prGpuCanvases[canvas] = null;
    },
});
