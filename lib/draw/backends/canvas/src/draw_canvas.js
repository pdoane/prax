// The page's side of lib/draw's Canvas 2D executor, which Emscripten links into the program (--js-library). It keeps
// each executor's caches, and makes the calls of a play (draw_canvas.cpp). Each call draws on the top surface of the
// play in progress.

addToLibrary({
    // The executors' caches, by the number that prDrawCanvasOpen returns, or null for a free slot. An executor keeps
    // paths and images by the ids that it gives them, until it drops them, the canvases that layers reuse, and a
    // canvas and its ImageData that each call's texels pass through. `play` is the play in progress: its executor, its
    // stack of surfaces and its current path.
    $prDrawCanvas__deps: ["$prGpuCanvases"],
    $prDrawCanvas: {
        executors: [null],
        play: null,

        // The names of the composite operations, indexed by PrDrawComposite and then by PrDrawBlendMode after those.
        // Clear draws an opaque source with destination-out. The context has no plus-darker or hard mix, which the
        // executor rasterizes.
        operations: [
            "source-over", "destination-out", "copy", "source-in", "source-out", "source-atop", "destination-over",
            "destination-in", "destination-out", "destination-atop", "xor", "lighter", "lighter", "source-over",
            "source-over", "multiply", "screen", "overlay", "darken", "lighten", "color-dodge", "color-burn",
            "hard-light", "soft-light", "difference", "exclusion", "source-over", "hue", "saturation", "color",
            "luminosity",
        ],
        caps: ["butt", "round", "square"],
        joins: ["miter", "round", "bevel"],
        rules: ["nonzero", "evenodd"],

        makeCanvas: function(width, height) {
            if (typeof OffscreenCanvas !== "undefined")
                return new OffscreenCanvas(width, height);
            const canvas = document.createElement("canvas");
            canvas.width = width;
            canvas.height = height;
            return canvas;
        },

        css: function(r, g, b, a) {
            return `rgb(${r * 255} ${g * 255} ${b * 255} / ${a})`;
        },

        // Pushes a transparent surface from the executor's pool, at least `width` by `height`, with its context's state
        // reset. The surface's pixels are target pixels offset by (`x`, `y`).
        pushSurface: function(width, height, x, y) {
            const play = this.play;
            width = Math.max(width, 1);
            height = Math.max(height, 1);
            const pool = play.executor.pool;
            const index = pool.findIndex(s => s.canvas.width >= width && s.canvas.height >= height);
            let surface;
            if (index >= 0) {
                surface = pool.splice(index, 1)[0];
            } else {
                const canvas = this.makeCanvas(width, height);
                surface = {canvas, context: canvas.getContext("2d")};
            }
            const c = surface.context;
            if (c.reset)
                c.reset();
            c.resetTransform();
            c.clearRect(0, 0, surface.canvas.width, surface.canvas.height);
            Object.assign(surface, {x, y, width, height, root: true});
            play.surfaces.push(surface);
            play.top = surface;
            play.context = c;
            return surface;
        },

        popSurface: function() {
            const play = this.play;
            const surface = play.surfaces.pop();
            play.top = play.surfaces[play.surfaces.length - 1];
            play.context = play.top.context;
            return surface;
        },

        release: function(surface) {
            const pool = this.play.executor.pool;
            if (pool.length < 16)
                pool.push(surface);
        },

        // Returns a path of PrPathVerbs and their points.
        path: function(verbs, count, points) {
            const p = new Path2D();
            let at = points >>> 2;
            for (let i = 0; i < count; ++i) {
                switch (HEAPU8[verbs + i]) {
                    case 0: p.moveTo(HEAPF32[at], HEAPF32[at + 1]); at += 2; break;
                    case 1: p.lineTo(HEAPF32[at], HEAPF32[at + 1]); at += 2; break;
                    case 2: p.quadraticCurveTo(HEAPF32[at], HEAPF32[at + 1], HEAPF32[at + 2], HEAPF32[at + 3]);
                        at += 4; break;
                    case 3: p.bezierCurveTo(HEAPF32[at], HEAPF32[at + 1], HEAPF32[at + 2], HEAPF32[at + 3],
                        HEAPF32[at + 4], HEAPF32[at + 5]); at += 6; break;
                    default: p.closePath(); break;
                }
            }
            return p;
        },

        stops: function(gradient, stops, count) {
            let at = stops >>> 2;
            for (let i = 0; i < count; ++i, at += 5) {
                const color = this.css(HEAPF32[at + 1], HEAPF32[at + 2], HEAPF32[at + 3], HEAPF32[at + 4]);
                gradient.addColorStop(HEAPF32[at], color);
            }
            return gradient;
        },

        filters: function(filters, count) {
            let at = filters >>> 2;
            const out = [];
            for (let i = 0; i < count; ++i) {
                if (HEAPF32[at] === 0) {
                    out.push(`blur(${HEAPF32[at + 1]}px)`);
                    at += 2;
                } else {
                    const color = this.css(HEAPF32[at + 4], HEAPF32[at + 5], HEAPF32[at + 6], HEAPF32[at + 7]);
                    // The third length of drop-shadow() is the blur's standard deviation, not a blur radius as in
                    // box-shadow.
                    const dx = HEAPF32[at + 1], dy = HEAPF32[at + 2], sigma = HEAPF32[at + 3];
                    out.push(`drop-shadow(${dx}px ${dy}px ${sigma}px ${color})`);
                    at += 8;
                }
            }
            return out.length !== 0 ? out.join(" ") : "none";
        },

        // Writes 8-bit texels into `canvas`, from its top left: premultiplied RGBA, in BGRA order if flag 1 is set, and
        // straight if flag 2 is. ImageData holds them straight.
        writeTexels: function(canvas, pointer, stride, width, height, flags) {
            const executor = this.play.executor;
            let image = executor.texels;
            if (image === null || image.width !== width || image.height !== height)
                image = executor.texels = new ImageData(width, height);
            const out = image.data;
            const red = flags & 1 ? 2 : 0, blue = 2 - red;
            const straight = (flags & 2) !== 0;
            for (let y = 0; y < height; ++y) {
                let from = pointer + y * stride;
                let to = y * width * 4;
                for (let x = 0; x < width; ++x, from += 4, to += 4) {
                    const a = HEAPU8[from + 3];
                    const s = straight ? 1 : a > 0 ? 255 / a : 0;
                    out[to] = HEAPU8[from + red] * s;
                    out[to + 1] = HEAPU8[from + 1] * s;
                    out[to + 2] = HEAPU8[from + blue] * s;
                    out[to + 3] = a;
                }
            }
            canvas.getContext("2d").putImageData(image, 0, 0);
        },

        // Returns the canvas of a source (CanvasSource): a texture's, an image that the executor keeps, or the
        // executor's scratch canvas, which holds a call's texels from its top left until the next call.
        source: function(words) {
            const at = words >>> 2;
            const executor = this.play.executor;
            switch (HEAPU32[at]) {
                case 0: return prGpuCanvases[HEAPU32[at + 1]];
                case 2: return executor.kept.get(HEAPU32[at + 1]);
            }
            const width = HEAPU32[at + 3], height = HEAPU32[at + 4];
            let scratch = executor.scratch;
            if (scratch === null || scratch.width < width || scratch.height < height) {
                scratch = executor.scratch = this.makeCanvas(Math.max(width, scratch ? scratch.width : 0),
                    Math.max(height, scratch ? scratch.height : 0));
            }
            this.writeTexels(scratch, HEAPU32[at + 1], HEAPU32[at + 2], width, height, HEAPU32[at + 5]);
            return scratch;
        },

        // Returns a canvas of the texels of a source's canvas within a crop. If the crop covers the whole canvas,
        // returns the source's canvas itself.
        crop: function(canvas, x, y, width, height) {
            if (x === 0 && y === 0 && width === canvas.width && height === canvas.height)
                return canvas;
            const crop = this.makeCanvas(width, height);
            crop.getContext("2d").drawImage(canvas, x, y, width, height, 0, 0, width, height);
            return crop;
        },

        sampling: function(c, sampling) {
            c.imageSmoothingEnabled = sampling !== 0;
            if (sampling !== 0)
                c.imageSmoothingQuality = sampling === 2 ? "high" : "low";
        },
    },

    prDrawCanvasOpen__deps: ["$prDrawCanvas"],
    prDrawCanvasOpen: function() {
        const executors = prDrawCanvas.executors;
        let slot = executors.indexOf(null, 1);
        if (slot < 0)
            slot = executors.push(null) - 1;
        executors[slot] = {kept: new Map(), pool: [], scratch: null, texels: null};
        return slot;
    },

    prDrawCanvasClose__deps: ["$prDrawCanvas"],
    prDrawCanvasClose: function(executor) {
        prDrawCanvas.executors[executor] = null;
    },

    prDrawCanvasBegin__deps: ["$prDrawCanvas", "$prGpuCanvases"],
    prDrawCanvasBegin: function(executor, canvas, originX, originY) {
        const state = prDrawCanvas.executors[executor];
        const root = prGpuCanvases[canvas];
        const context = root.getContext("2d");
        const top = {canvas: root, context, x: originX, y: originY, root: true};
        prDrawCanvas.play = {executor: state, surfaces: [top], top, context, path: null};
        context.save();
    },

    prDrawCanvasEnd__deps: ["$prDrawCanvas"],
    prDrawCanvasEnd: function() {
        prDrawCanvas.play.context.restore();
        prDrawCanvas.play = null;
    },

    prDrawCanvasSave__deps: ["$prDrawCanvas"],
    prDrawCanvasSave: function() {
        prDrawCanvas.play.context.save();
    },

    prDrawCanvasRestore__deps: ["$prDrawCanvas"],
    prDrawCanvasRestore: function() {
        prDrawCanvas.play.context.restore();
    },

    prDrawCanvasTransform__deps: ["$prDrawCanvas"],
    prDrawCanvasTransform: function(a, b, c, d, e, f) {
        const play = prDrawCanvas.play;
        play.context.setTransform(a, b, c, d, e + play.top.x, f + play.top.y);
    },

    prDrawCanvasPath__deps: ["$prDrawCanvas"],
    prDrawCanvasPath: function(verbs, count, points) {
        prDrawCanvas.play.path = prDrawCanvas.path(verbs, count, points);
    },

    prDrawCanvasPolyline__deps: ["$prDrawCanvas"],
    prDrawCanvasPolyline: function(points, pointCount, contours, contourCount, closed) {
        const p = new Path2D();
        const base = points >>> 2;
        for (let c = 0; c < contourCount; ++c) {
            const start = HEAPU32[(contours >>> 2) + c];
            const end = c + 1 < contourCount ? HEAPU32[(contours >>> 2) + c + 1] : pointCount;
            for (let i = start; i < end; ++i) {
                const at = base + i * 2;
                if (i === start)
                    p.moveTo(HEAPF32[at], HEAPF32[at + 1]);
                else
                    p.lineTo(HEAPF32[at], HEAPF32[at + 1]);
            }
            if ((HEAPU32[(closed >>> 2) + (c >>> 5)] >>> (c & 31)) & 1)
                p.closePath();
        }
        prDrawCanvas.play.path = p;
    },

    prDrawCanvasRect__deps: ["$prDrawCanvas"],
    prDrawCanvasRect: function(left, top, right, bottom) {
        const p = new Path2D();
        p.rect(left, top, right - left, bottom - top);
        prDrawCanvas.play.path = p;
    },

    // Makes the path that the executor keeps by `id` the current path, made from its verbs and points the first time.
    prDrawCanvasKeptPath__deps: ["$prDrawCanvas"],
    prDrawCanvasKeptPath: function(id, verbs, count, points) {
        const play = prDrawCanvas.play;
        const kept = play.executor.kept;
        let path = kept.get(id);
        if (path === undefined) {
            path = prDrawCanvas.path(verbs, count, points);
            kept.set(id, path);
        }
        play.path = path;
    },

    // Keeps a canvas of a source's texels by `id`, in place of any that the executor kept by it.
    prDrawCanvasKeepImage__deps: ["$prDrawCanvas"],
    prDrawCanvasKeepImage: function(id, words) {
        const at = words >>> 2;
        const width = HEAPU32[at + 3], height = HEAPU32[at + 4];
        const canvas = prDrawCanvas.makeCanvas(width, height);
        prDrawCanvas.writeTexels(canvas, HEAPU32[at + 1], HEAPU32[at + 2], width, height, HEAPU32[at + 5]);
        prDrawCanvas.play.executor.kept.set(id, canvas);
    },

    // Drops the paths and images that the executor kept by the ids.
    prDrawCanvasDrop__deps: ["$prDrawCanvas"],
    prDrawCanvasDrop: function(executor, ids, count) {
        const kept = prDrawCanvas.executors[executor].kept;
        for (let i = 0; i < count; ++i)
            kept.delete(HEAPU32[(ids >>> 2) + i]);
    },

    prDrawCanvasMapPath__deps: ["$prDrawCanvas"],
    prDrawCanvasMapPath: function(a, b, c, d, e, f) {
        const play = prDrawCanvas.play;
        const mapped = new Path2D();
        mapped.addPath(play.path, new DOMMatrix([a, b, c, d, e, f]));
        play.path = mapped;
    },

    prDrawCanvasColor__deps: ["$prDrawCanvas"],
    prDrawCanvasColor: function(r, g, b, a) {
        const context = prDrawCanvas.play.context;
        context.fillStyle = context.strokeStyle = prDrawCanvas.css(r, g, b, a);
    },

    prDrawCanvasLinear__deps: ["$prDrawCanvas"],
    prDrawCanvasLinear: function(x0, y0, x1, y1, stops, count) {
        const context = prDrawCanvas.play.context;
        context.fillStyle = prDrawCanvas.stops(context.createLinearGradient(x0, y0, x1, y1), stops, count);
    },

    prDrawCanvasRadial__deps: ["$prDrawCanvas"],
    prDrawCanvasRadial: function(x0, y0, r0, x1, y1, r1, stops, count) {
        const context = prDrawCanvas.play.context;
        context.fillStyle = prDrawCanvas.stops(context.createRadialGradient(x0, y0, r0, x1, y1, r1), stops, count);
    },

    prDrawCanvasConic__deps: ["$prDrawCanvas"],
    prDrawCanvasConic: function(angle, x, y, stops, count) {
        const context = prDrawCanvas.play.context;
        context.fillStyle = prDrawCanvas.stops(context.createConicGradient(angle, x, y), stops, count);
    },

    // Sets a pattern of the crop's texels, which repeats along each axis or ends, as PrDrawExtend says. The matrix
    // maps the crop's texels into the space of the transform. Reflect repeats the crop beside its mirror image.
    prDrawCanvasPattern__deps: ["$prDrawCanvas"],
    prDrawCanvasPattern: function(words, x, y, width, height, extendX, extendY, a, b, c, d, e, f, sampling) {
        const context = prDrawCanvas.play.context;
        const source = prDrawCanvas.source(words);
        if (source === null || source === undefined) {
            context.fillStyle = "transparent";
            return;
        }
        const Repeat = 1, Reflect = 2;
        let image = prDrawCanvas.crop(source, x, y, width, height);
        if (extendX === Reflect || extendY === Reflect) {
            const across = extendX === Reflect ? 2 : 1, down = extendY === Reflect ? 2 : 1;
            const mirrored = prDrawCanvas.makeCanvas(width * across, height * down);
            const m = mirrored.getContext("2d");
            for (let j = 0; j < down; ++j) {
                for (let i = 0; i < across; ++i) {
                    m.setTransform(i ? -1 : 1, 0, 0, j ? -1 : 1, i ? width * 2 : 0, j ? height * 2 : 0);
                    m.drawImage(image, 0, 0);
                }
            }
            image = mirrored;
        }
        prDrawCanvas.sampling(context, sampling);
        const repeatX = extendX === Repeat || extendX === Reflect, repeatY = extendY === Repeat || extendY === Reflect;
        const repetition = repeatX ? (repeatY ? "repeat" : "repeat-x") : (repeatY ? "repeat-y" : "no-repeat");
        const pattern = context.createPattern(image, repetition);
        pattern.setTransform(new DOMMatrix([a, b, c, d, e, f]));
        context.fillStyle = pattern;
    },

    prDrawCanvasComposite__deps: ["$prDrawCanvas"],
    prDrawCanvasComposite: function(operation) {
        prDrawCanvas.play.context.globalCompositeOperation = prDrawCanvas.operations[operation];
    },

    prDrawCanvasAlpha__deps: ["$prDrawCanvas"],
    prDrawCanvasAlpha: function(alpha) {
        prDrawCanvas.play.context.globalAlpha = alpha;
    },

    prDrawCanvasFill__deps: ["$prDrawCanvas"],
    prDrawCanvasFill: function(rule) {
        const play = prDrawCanvas.play;
        play.context.fill(play.path, prDrawCanvas.rules[rule]);
    },

    prDrawCanvasStroke__deps: ["$prDrawCanvas"],
    prDrawCanvasStroke: function(width, cap, join, miterLimit, dashOffset, dashes, dashCount) {
        const play = prDrawCanvas.play;
        const context = play.context;
        context.lineWidth = width;
        context.lineCap = prDrawCanvas.caps[cap];
        context.lineJoin = prDrawCanvas.joins[join];
        context.miterLimit = miterLimit;
        if (dashCount !== 0) {
            context.setLineDash(Array.from(HEAPF32.subarray(dashes >>> 2, (dashes >>> 2) + dashCount)));
            context.lineDashOffset = dashOffset;
        }
        context.stroke(play.path);
        if (dashCount !== 0)
            context.setLineDash([]);
    },

    prDrawCanvasClip__deps: ["$prDrawCanvas"],
    prDrawCanvasClip: function(rule) {
        const play = prDrawCanvas.play;
        play.context.clip(play.path, prDrawCanvas.rules[rule]);
    },

    // Draws only the shadow of the current path, in target pixels. The path itself is drawn `shift` pixels along x, off
    // the surface, and its shadow is offset back by `shift`.
    prDrawCanvasShadowFill__deps: ["$prDrawCanvas"],
    prDrawCanvasShadowFill: function(shift, sigma, r, g, b, a, rule) {
        const play = prDrawCanvas.play;
        const context = play.context;
        context.save();
        context.setTransform(1, 0, 0, 1, play.top.x + shift, play.top.y);
        context.shadowOffsetX = -shift;
        context.shadowOffsetY = 0;
        context.shadowBlur = sigma * 2;
        context.shadowColor = prDrawCanvas.css(r, g, b, a);
        context.fillStyle = "#000";
        context.fill(play.path, prDrawCanvas.rules[rule]);
        context.restore();
    },

    // Pushes a transparent layer over a box of target pixels, for a layer that is a backdrop root if `root` is set.
    prDrawCanvasPushLayer__deps: ["$prDrawCanvas"],
    prDrawCanvasPushLayer: function(left, top, width, height, root) {
        const surface = prDrawCanvas.pushSurface(width, height, -left, -top);
        surface.left = left;
        surface.top = top;
        surface.root = root;
    },

    // Composites the layer onto the surface below, filtered, within the layer's box.
    prDrawCanvasPopLayer__deps: ["$prDrawCanvas"],
    prDrawCanvasPopLayer: function(alpha, operation, filters, count) {
        const layer = prDrawCanvas.popSurface();
        const play = prDrawCanvas.play;
        const context = play.context;
        const x = layer.left + play.top.x, y = layer.top + play.top.y;
        context.save();
        context.resetTransform();
        context.beginPath();
        context.rect(x, y, layer.width, layer.height);
        context.clip();
        context.globalAlpha = alpha;
        context.globalCompositeOperation = prDrawCanvas.operations[operation];
        context.filter = prDrawCanvas.filters(filters, count);
        context.imageSmoothingEnabled = false;
        context.drawImage(layer.canvas, 0, 0, layer.width, layer.height, x, y, layer.width, layer.height);
        context.restore();
        prDrawCanvas.release(layer);
    },

    // Draws what lies beneath the layer just pushed, filtered, into the layer within the given box. What lies beneath
    // is the surfaces below the layer, composited bottom to top, starting from the nearest surface that belongs to a
    // backdrop root, or from the target.
    prDrawCanvasBackdrop__deps: ["$prDrawCanvas"],
    prDrawCanvasBackdrop: function(filters, count, shownLeft, shownTop, shownWidth, shownHeight) {
        const play = prDrawCanvas.play;
        const top = play.top;
        const surfaces = play.surfaces;
        let first = surfaces.length - 2;
        while (first > 0 && !surfaces[first].root)
            --first;
        let beneath = surfaces[first].canvas;
        let x = top.left + surfaces[first].x;
        let y = top.top + surfaces[first].y;
        if (first !== surfaces.length - 2) {
            beneath = prDrawCanvas.makeCanvas(top.width, top.height);
            const stacked = beneath.getContext("2d");
            for (let i = first; i < surfaces.length - 1; ++i) {
                const s = surfaces[i];
                stacked.drawImage(s.canvas, top.left + s.x, top.top + s.y, top.width, top.height, 0, 0, top.width,
                    top.height);
            }
            x = 0;
            y = 0;
        }
        const context = play.context;
        context.save();
        context.beginPath();
        context.rect(shownLeft, shownTop, shownWidth, shownHeight);
        context.clip();
        context.filter = prDrawCanvas.filters(filters, count);
        context.drawImage(beneath, x, y, top.width, top.height, 0, 0, top.width, top.height);
        context.restore();
    },

    prDrawCanvasPushMask__deps: ["$prDrawCanvas"],
    prDrawCanvasPushMask: function() {
        const layer = prDrawCanvas.play.top;
        const mask = prDrawCanvas.pushSurface(layer.width, layer.height, layer.x, layer.y);
        mask.left = layer.left;
        mask.top = layer.top;
    },

    // Multiplies the layer by the mask's alpha or luminance, or by one minus either.
    prDrawCanvasPopMask__deps: ["$prDrawCanvas"],
    prDrawCanvasPopMask: function(luminance, invert) {
        const mask = prDrawCanvas.popSurface();
        if (luminance) {
            const image = mask.context.getImageData(0, 0, mask.width, mask.height);
            const d = image.data;
            for (let i = 0; i < d.length; i += 4) {
                const l = (0.2126 * d[i] + 0.7152 * d[i + 1] + 0.0722 * d[i + 2]) * d[i + 3] / 255;
                d[i] = d[i + 1] = d[i + 2] = 0;
                d[i + 3] = l;
            }
            mask.context.putImageData(image, 0, 0);
        }
        const context = prDrawCanvas.play.context;
        context.save();
        context.resetTransform();
        context.globalAlpha = 1;
        context.globalCompositeOperation = invert ? "destination-out" : "destination-in";
        context.drawImage(mask.canvas, 0, 0, mask.width, mask.height, 0, 0, mask.width, mask.height);
        context.restore();
        prDrawCanvas.release(mask);
    },

    prDrawCanvasDrawImage__deps: ["$prDrawCanvas"],
    prDrawCanvasDrawImage: function(words, sx, sy, sw, sh, dx, dy, dw, dh, sampling) {
        const source = prDrawCanvas.source(words);
        if (source === null || source === undefined)
            return;
        const context = prDrawCanvas.play.context;
        prDrawCanvas.sampling(context, sampling);
        context.drawImage(source, sx, sy, sw, sh, dx, dy, dw, dh);
    },
});
