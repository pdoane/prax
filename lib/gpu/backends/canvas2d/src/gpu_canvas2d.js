// The JavaScript half of the Canvas 2D backend, which Emscripten links into the program (--js-library). It keeps the
// canvases of the device's textures in lib/gpu's table `prGpuCanvases` (gpu_canvas.js), and copies texels into and out
// of them.

addToLibrary({
    prGpuCanvas2dAvailable: function() {
        return typeof OffscreenCanvas !== "undefined" || typeof document !== "undefined";
    },

    prGpuCanvas2dCreateCanvas__deps: ["$prGpuCanvasAdd"],
    prGpuCanvas2dCreateCanvas: function(width, height) {
        let canvas;
        if (typeof OffscreenCanvas !== "undefined") {
            canvas = new OffscreenCanvas(width, height);
        } else {
            canvas = document.createElement("canvas");
            canvas.width = width;
            canvas.height = height;
        }
        return prGpuCanvasAdd(canvas);
    },

    // Returns an entry for the canvas of the page element whose ID is the `idSize` bytes at `id` (prSurfaceHtmlCanvas),
    // or zero if the page has no such element. The canvas is opaque unless `alpha` is set, in which case the page shows
    // through it.
    prGpuCanvas2dAttach__deps: ["$prGpuCanvasAdd", "$prSurfaceHtmlCanvas", "$prSurfaceHtmlCanvasRelease"],
    prGpuCanvas2dAttach: function(id, idSize, alpha) {
        const canvas = prSurfaceHtmlCanvas(id, idSize);
        if (canvas === null)
            return 0;
        const entry = prGpuCanvasAdd(canvas, {alpha: !!alpha});
        if (entry === 0)
            prSurfaceHtmlCanvasRelease(canvas);
        return entry;
    },

    // Resizes the canvas of an entry from prGpuCanvas2dAttach to the given extent, which clears it, and returns a new
    // entry for the canvas, for a texture of that extent.
    prGpuCanvas2dResize__deps: ["$prGpuCanvases"],
    prGpuCanvas2dResize: function(canvas, width, height) {
        const element = prGpuCanvases[canvas];
        element.width = width;
        element.height = height;
        let slot = prGpuCanvases.indexOf(null, 1);
        if (slot < 0)
            slot = prGpuCanvases.push(null) - 1;
        prGpuCanvases[slot] = element;
        return slot;
    },

    // Frees an entry from prGpuCanvas2dAttach and releases its canvas (prSurfaceHtmlCanvasRelease).
    prGpuCanvas2dDetach__deps: ["$prGpuCanvases", "$prSurfaceHtmlCanvasRelease"],
    prGpuCanvas2dDetach: function(canvas) {
        prSurfaceHtmlCanvasRelease(prGpuCanvases[canvas]);
        prGpuCanvases[canvas] = null;
    },

    // Frees the canvas's slot, so the canvas can be garbage-collected once nothing else references it.
    prGpuCanvas2dRelease__deps: ["$prGpuCanvases"],
    prGpuCanvas2dRelease: function(canvas) {
        prGpuCanvases[canvas] = null;
    },

    // Replaces the canvas's contents with a premultiplied color.
    prGpuCanvas2dClear__deps: ["$prGpuCanvases"],
    prGpuCanvas2dClear: function(canvas, r, g, b, a) {
        const context = prGpuCanvases[canvas].getContext("2d");
        context.save();
        context.resetTransform();
        context.globalCompositeOperation = "copy";
        context.globalAlpha = 1;
        context.filter = "none";
        const s = a > 0 ? 255 / a : 0;
        context.fillStyle = `rgb(${r * s} ${g * s} ${b * s} / ${a})`;
        context.fillRect(0, 0, context.canvas.width, context.canvas.height);
        context.restore();
    },

    // Puts premultiplied texels into the canvas. ImageData holds them unpremultiplied.
    prGpuCanvas2dWrite__deps: ["$prGpuCanvases"],
    prGpuCanvas2dWrite: function(canvas, texels, stride, width, height, bgra) {
        const context = prGpuCanvases[canvas].getContext("2d");
        const image = new ImageData(width, height);
        const out = image.data;
        const red = bgra ? 2 : 0;
        const blue = bgra ? 0 : 2;
        for (let y = 0; y < height; ++y) {
            let from = texels + y * stride;
            let to = y * width * 4;
            for (let x = 0; x < width; ++x, from += 4, to += 4) {
                const a = HEAPU8[from + 3];
                const s = a > 0 ? 255 / a : 0;
                out[to] = HEAPU8[from + red] * s;
                out[to + 1] = HEAPU8[from + 1] * s;
                out[to + 2] = HEAPU8[from + blue] * s;
                out[to + 3] = a;
            }
        }
        context.putImageData(image, 0, 0);
    },

    // Reads the canvas into premultiplied texels.
    prGpuCanvas2dRead__deps: ["$prGpuCanvases"],
    prGpuCanvas2dRead: function(canvas, texels, stride, width, height, bgra) {
        const context = prGpuCanvases[canvas].getContext("2d");
        const data = context.getImageData(0, 0, width, height).data;
        const red = bgra ? 2 : 0;
        const blue = bgra ? 0 : 2;
        for (let y = 0; y < height; ++y) {
            let to = texels + y * stride;
            let from = y * width * 4;
            for (let x = 0; x < width; ++x, from += 4, to += 4) {
                const a = data[from + 3];
                HEAPU8[to + red] = Math.round(data[from] * a / 255);
                HEAPU8[to + 1] = Math.round(data[from + 1] * a / 255);
                HEAPU8[to + blue] = Math.round(data[from + 2] * a / 255);
                HEAPU8[to + 3] = a;
            }
        }
    },
});
