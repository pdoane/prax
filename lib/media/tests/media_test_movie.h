// The movie that the codecs' tests decode (fixtures/movie.mp4): kFrames frames of kWidth by kHeight at
// kFramesPerSecond, in H.264's Constrained Baseline profile, each a solid color whose red tells it apart, with a key
// frame every ten frames. Its height is one that H.264 codes in more rows than display, so that a frame must crop to
// the area that displays. It was encoded with:
//
//   python3 -c "import sys; [sys.stdout.buffer.write(bytes([i * 8, 128, 0]) * 64 * 50) for i in range(30)]" |
//   ffmpeg -f rawvideo -pix_fmt rgb24 -s 64x50 -r 30 -i - -c:v libx264 -profile:v baseline -pix_fmt yuv420p -g 10
//       -keyint_min 10 -sc_threshold 0 -bf 0 -crf 18 -movflags +faststart -map_metadata -1 -fflags +bitexact
//       -flags:v +bitexact movie.mp4

#pragma once

#include "pr/array.h"
#include "pr/blob.h"

#include "tools/harness/harness_resources.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace harness;

// The movie's rate, its number of frames, and its extent.
constexpr int32_t kFramesPerSecond = 30;
constexpr int32_t kFrames = 30;
constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 50;

// The red level of frame `index`, which tells the frames apart after lossy compression.
inline uint8_t redOf(int32_t index) {
    return uint8_t(index * 8);
}

// The bytes of the movie, read once for the binary.
inline const Array<uint8_t>& movie() {
    static const Array<uint8_t> bytes = [] {
        Array<uint8_t> read;
        if (const PrBlob* blob = prResourcesOpen(programResources(), "media/movie.mp4")) {
            read.append(prBlobBytes(blob));
            prBlobRelease(blob);
        }
        return read;
    }();
    return bytes;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
