// The JavaScript half of the web media codec, which Emscripten links into the program (--js-library). It plays
// resources in video elements, and draws their frames into the canvases of a device's textures (PrGpuCanvas, pr/gpu.h).

addToLibrary({
    // The players, indexed by the number that prMediaWebOpen returns; a free slot is null. A player holds the video
    // element, its resource's object URL, and an image of its latest frame, or null. `presented` counts the frames that
    // the video has presented, and `time` is the media time of the latest; `serial` is the value of `presented` when
    // the image was captured.
    $prMediaWebPlayers: [null],

    prMediaWebAvailable: function() {
        return typeof document !== "undefined";
    },

    // Returns 2 for "probably", 1 for "maybe" and 0 for no, which are the values of PrMediaSupport.
    prMediaWebCanPlay__deps: ["$prWebString"],
    prMediaWebCanPlay: function(type, typeSize) {
        const answer = document.createElement("video").canPlayType(prWebString(type, typeSize));
        return answer === "probably" ? 2 : answer === "maybe" ? 1 : 0;
    },

    // Plays a copy of the bytes, muted and looping, from the start.
    prMediaWebOpen__deps: ["$prMediaWebPlayers", "$prWebString"],
    prMediaWebOpen: function(bytes, size, type, typeSize) {
        const blob = new Blob([HEAPU8.slice(bytes, bytes + size)], {type: prWebString(type, typeSize)});
        const video = document.createElement("video");
        video.muted = true;
        video.loop = true;
        video.playsInline = true;
        video.preload = "auto";
        const url = URL.createObjectURL(blob);
        video.src = url;
        video.play().catch(() => {});
        let slot = prMediaWebPlayers.indexOf(null, 1);
        if (slot < 0)
            slot = prMediaWebPlayers.push(null) - 1;
        const state = {video, url, frame: null, serial: 0, presented: 0, time: 0, watched: false};
        prMediaWebPlayers[slot] = state;
        // The video reports each frame that it presents, if the browser has requestVideoFrameCallback. Without it, a
        // frame counts as presented when the video's time moves.
        if (video.requestVideoFrameCallback) {
            state.watched = true;
            const presented = (now, metadata) => {
                if (prMediaWebPlayers[slot] !== state)
                    return;
                ++state.presented;
                state.time = metadata.mediaTime;
                video.requestVideoFrameCallback(presented);
            };
            video.requestVideoFrameCallback(presented);
        }
        return slot;
    },

    prMediaWebClose__deps: ["$prMediaWebPlayers"],
    prMediaWebClose: function(player) {
        const state = prMediaWebPlayers[player];
        if (state.frame !== null && state.frame.close)
            state.frame.close();
        state.video.pause();
        state.video.removeAttribute("src");
        state.video.load();
        URL.revokeObjectURL(state.url);
        prMediaWebPlayers[player] = null;
    },

    // Returns true once the video has a frame to show, and writes the frame's time, serial and extent. Seeks if the
    // video is far from `seconds`; between calls, the video keeps playing on its own.
    prMediaWebFrame__deps: ["$prMediaWebPlayers"],
    prMediaWebFrame: function(player, seconds, time, serial, width, height) {
        const state = prMediaWebPlayers[player];
        const video = state.video;
        if (video.readyState < 2)
            return false;
        if (!video.seeking && Math.abs(video.currentTime - seconds) > 0.5 &&
                !(isFinite(video.duration) && seconds >= video.duration))
            video.currentTime = seconds;
        if (video.paused)
            video.play().catch(() => {});
        if (!state.watched && video.currentTime !== state.time) {
            state.time = video.currentTime;
            ++state.presented;
        }
        // Capture a new image only for a frame that has not been captured yet. Where the browser supports VideoFrame, a
        // VideoFrame captures the current picture; otherwise the element is drawn directly and shows whatever is
        // current at that moment.
        if (state.frame === null || state.serial !== state.presented) {
            if (state.frame !== null && state.frame.close)
                state.frame.close();
            state.frame = typeof VideoFrame !== "undefined" ? new VideoFrame(video) : video;
            state.serial = state.presented;
        }
        const frame = state.frame;
        HEAPF64[time >>> 3] = state.time;
        HEAPU32[serial >>> 2] = state.serial;
        HEAPU32[width >>> 2] = frame === video ? video.videoWidth : frame.displayWidth;
        HEAPU32[height >>> 2] = frame === video ? video.videoHeight : frame.displayHeight;
        return true;
    },

    // Draws the player's latest frame over the whole of a device texture's canvas.
    prMediaWebDraw__deps: ["$prMediaWebPlayers", "$prGpuCanvases"],
    prMediaWebDraw: function(player, canvas) {
        const target = prGpuCanvases[canvas];
        const context = target.getContext("2d");
        context.save();
        context.resetTransform();
        context.globalCompositeOperation = "copy";
        context.globalAlpha = 1;
        context.drawImage(prMediaWebPlayers[player].frame, 0, 0, target.width, target.height);
        context.restore();
    },
});
