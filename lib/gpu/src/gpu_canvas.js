// The table of a web page's canvases that PrGpuCanvas indexes (pr/gpu.h), which Emscripten links into every program
// that links lib/gpu (--js-library). Devices that hand out canvases, and the backends of other modules that draw into
// them, share it through lib/gpu rather than through one another.

addToLibrary({
    // The canvases, each an OffscreenCanvas or a canvas element, indexed by PrGpuCanvas. A free slot is null, and index
    // zero means no canvas.
    $prGpuCanvases: [null],

    // Adds an entry for `canvas` and returns its PrGpuCanvas, or zero if the canvas has no 2D context. Creates the
    // canvas's 2D context with `options`, so that every later getContext("2d") returns that context.
    $prGpuCanvasAdd__deps: ["$prGpuCanvases"],
    $prGpuCanvasAdd: function(canvas, options) {
        if (canvas.getContext("2d", options) === null)
            return 0;
        let slot = prGpuCanvases.indexOf(null, 1);
        if (slot < 0)
            slot = prGpuCanvases.push(null) - 1;
        prGpuCanvases[slot] = canvas;
        return slot;
    },
});
