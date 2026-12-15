// The tests of the frame headers of inter frames, on streams that SVT-AV1 encoded (data/), whose expectations FFmpeg's
// trace of their headers gives: the bits of each frame's uncompressed header, and its type, order, references and warps
// of global motion.
//
// - ra.obu: 40 frames of 128 x 128 of random access, with a hierarchy of B frames, frames that show existing frames,
//   overlays, and film grain that frames load from their reference frames.
// - ld.obu: 30 frames of 10 bits of low delay.
// - zoom.obu and rotate.obu: 20 frames of 256 x 144 of a still of Sintel's trailer (© Blender Foundation, CC BY 3.0)
//   that zooms in by 1% a frame, and that turns by 0.01 radians a frame, whose global motion SVT-AV1 codes as
//   translations and rotations with zoom.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/blob_ref.h"
#include "pr/count_of.h"
#include "pr/resource.h"

#include "av1/src/av1_bits.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_obu.h"
#include "av1/src/av1_sequence.h"
#include "tools/harness/harness_resources.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;
using namespace pr;

namespace {

// What FFmpeg's trace gives of a frame header: the bits of its uncompressed header, and its values, -1 for those that
// the header does not code.
struct Expected {
    uint32_t bits;
    int32_t showExisting;
    int32_t frameType;
    int32_t orderHint;
    int32_t primaryRefFrame;
    int32_t refresh;
    int32_t refFrameIdx[7];
    int32_t grainRef;
    int32_t warpTypes[7];           // of LAST_FRAME to ALTREF_FRAME: identity, translation, rotzoom, affine
};

// The camera's motion in a stream, which the warps of its frames' global motion follow: a zoom of about 0.87% a frame,
// as the warp from a frame to its reference measures it, up to the largest zoom that a warp codes, 12.5%, and a turn of
// about 1,700 units of the warp's sine a frame.
enum { Motion_None, Motion_Zoom, Motion_Rotate };
typedef uint8_t Motion;
constexpr int32_t kUnit = 1 << kPrAv1WarpedmodelPrecBits;
constexpr double kZoomPerFrame = 1.0087;
constexpr double kZoomMin = 0.875;
constexpr double kZoomMax = 1.125;
constexpr double kTurnPerFrame = 1700;

const Expected kRa[] = {
    {1089, 0, 0, 0, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1260, 0, 1, 8, 0, 2, {0, 0, 0, 0, 0, 0, 0}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1309, 0, 1, 4, 0, 16, {0, 0, 0, 0, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1293, 0, 1, 2, 4, 32, {0, 0, 0, 0, 4, 1, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1268, 0, 1, 1, 4, 0, {0, 0, 0, 0, 5, 4, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1268, 0, 1, 3, 0, 0, {5, 0, 5, 5, 4, 1, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1233, 0, 1, 6, 1, 32, {4, 5, 0, 4, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1268, 0, 1, 5, 4, 0, {4, 0, 4, 4, 5, 1, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1284, 0, 1, 7, 0, 0, {5, 4, 6, 5, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {153, 0, 1, 8, 0, 0, {1, 1, 1, 1, 1, 1, 1}, 1, {0, 0, 0, 0, 0, 0, 0}},
    {1201, 0, 1, 12, 0, 4, {1, 2, 1, 1, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1297, 0, 1, 10, 1, 8, {1, 4, 0, 1, 2, 2, 2}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1332, 0, 1, 9, 1, 0, {1, 4, 0, 1, 3, 2, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1328, 0, 1, 11, 2, 0, {3, 1, 5, 3, 2, 2, 2}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {141, 0, 1, 12, 0, 0, {2, 2, 2, 2, 2, 2, 2}, 2, {0, 0, 0, 0, 0, 0, 0}},
    {1341, 0, 1, 14, 0, 1, {2, 0, 2, 2, 2, 1, 2}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1264, 0, 1, 13, 0, 0, {2, 1, 2, 2, 0, 0, 0}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {141, 0, 1, 14, 0, 0, {0, 0, 0, 0, 0, 0, 0}, 0, {0, 0, 0, 0, 0, 0, 0}},
    {1211, 0, 1, 15, 0, 0, {0, 2, 0, 0, 0, 0, 0}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1153, 0, 0, 16, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1276, 0, 1, 24, 0, 2, {0, 0, 0, 0, 0, 0, 0}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1249, 0, 1, 20, 0, 16, {0, 0, 0, 0, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1261, 0, 1, 18, 4, 32, {0, 0, 0, 0, 4, 1, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1312, 0, 1, 17, 4, 0, {0, 0, 0, 0, 5, 4, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1268, 0, 1, 19, 0, 0, {5, 0, 5, 5, 4, 1, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1277, 0, 1, 22, 1, 32, {4, 5, 0, 4, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1300, 0, 1, 21, 4, 0, {4, 0, 4, 4, 5, 1, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1268, 0, 1, 23, 0, 0, {5, 4, 6, 5, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {141, 0, 1, 24, 0, 0, {1, 1, 1, 1, 1, 1, 1}, 1, {0, 0, 0, 0, 0, 0, 0}},
    {1293, 0, 1, 28, 0, 4, {1, 2, 1, 1, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1281, 0, 1, 26, 1, 8, {1, 4, 0, 1, 2, 2, 2}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1284, 0, 1, 25, 1, 0, {1, 4, 0, 1, 3, 2, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1264, 0, 1, 27, 2, 0, {3, 1, 5, 3, 2, 2, 2}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {141, 0, 1, 28, 0, 0, {2, 2, 2, 2, 2, 2, 2}, 2, {0, 0, 0, 0, 0, 0, 0}},
    {1281, 0, 1, 30, 0, 1, {2, 0, 2, 2, 2, 1, 2}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1328, 0, 1, 29, 0, 0, {2, 1, 2, 2, 0, 0, 0}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {141, 0, 1, 30, 0, 0, {0, 0, 0, 0, 0, 0, 0}, 0, {0, 0, 0, 0, 0, 0, 0}},
    {1295, 0, 1, 31, 0, 0, {0, 2, 0, 0, 0, 0, 0}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1153, 0, 0, 32, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1356, 0, 1, 36, 0, 2, {0, 0, 0, 0, 0, 0, 0}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1325, 0, 1, 34, 0, 16, {0, 0, 0, 0, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1268, 0, 1, 33, 4, 0, {0, 0, 0, 0, 4, 1, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1316, 0, 1, 35, 0, 0, {4, 0, 4, 4, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {141, 0, 1, 36, 0, 0, {1, 1, 1, 1, 1, 1, 1}, 1, {0, 0, 0, 0, 0, 0, 0}},
    {1281, 0, 1, 38, 0, 4, {1, 2, 1, 1, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {1316, 0, 1, 37, 0, 0, {1, 0, 1, 1, 2, 2, 2}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {141, 0, 1, 38, 0, 0, {2, 2, 2, 2, 2, 2, 2}, 2, {0, 0, 0, 0, 0, 0, 0}},
    {1243, 0, 1, 39, 0, 0, {2, 1, 2, 2, 2, 2, 2}, -1, {0, 0, 0, 0, 0, 0, 0}},
};

const Expected kLd[] = {
    {37, 0, 0, 0, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {120, 0, 1, 1, 0, 0, {0, 0, 0, 0, 3, 3, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {120, 0, 1, 2, 0, 16, {0, 0, 0, 0, 3, 3, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 3, 4, 0, {0, 0, 0, 0, 4, 4, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 4, 0, 32, {0, 0, 0, 0, 4, 4, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 5, 1, 0, {0, 4, 0, 0, 5, 5, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 6, 1, 8, {0, 4, 0, 0, 5, 5, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 7, 4, 0, {0, 5, 0, 0, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {145, 0, 1, 8, 0, 2, {0, 5, 0, 0, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 9, 4, 0, {1, 5, 7, 1, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 10, 4, 16, {1, 5, 7, 1, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 11, 1, 0, {1, 3, 7, 1, 4, 5, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 12, 5, 32, {1, 3, 7, 1, 4, 5, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 13, 1, 0, {1, 4, 7, 1, 5, 3, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 14, 1, 8, {1, 4, 7, 1, 5, 3, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 15, 4, 0, {1, 5, 7, 1, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {145, 0, 1, 16, 0, 4, {1, 5, 7, 1, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 17, 4, 0, {2, 5, 7, 2, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 18, 4, 16, {2, 5, 7, 2, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 19, 1, 0, {2, 3, 7, 2, 4, 5, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 20, 5, 32, {2, 3, 7, 2, 4, 5, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 21, 1, 0, {2, 4, 7, 2, 5, 3, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 22, 1, 8, {2, 4, 7, 2, 5, 3, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 23, 4, 0, {2, 5, 7, 2, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {145, 0, 1, 24, 0, 1, {2, 5, 7, 2, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 25, 4, 0, {0, 5, 7, 0, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 26, 4, 16, {0, 5, 7, 0, 3, 4, 3}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 27, 1, 0, {0, 3, 7, 0, 4, 5, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 28, 5, 32, {0, 3, 7, 0, 4, 5, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 29, 1, 0, {0, 4, 7, 0, 5, 3, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
};

const Expected kZoom[] = {
    {127, 0, 0, 0, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {294, 0, 1, 16, 0, 2, {0, 0, 0, 0, 0, 0, 0}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {213, 0, 1, 8, 0, 16, {0, 0, 0, 0, 1, 1, 1}, -1, {1, 0, 0, 0, 2, 0, 0}},
    {182, 0, 1, 4, 4, 32, {0, 0, 0, 0, 4, 1, 4}, -1, {1, 0, 0, 0, 1, 0, 0}},
    {252, 0, 1, 2, 4, 64, {0, 0, 0, 0, 5, 4, 1}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {149, 0, 1, 1, 4, 128, {0, 0, 0, 0, 6, 5, 4}, -1, {1, 0, 0, 0, 1, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {155, 0, 1, 3, 2, 128, {6, 0, 7, 6, 5, 4, 1}, -1, {1, 0, 0, 0, 1, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {176, 0, 1, 6, 1, 64, {5, 6, 0, 5, 4, 1, 7}, -1, {2, 0, 0, 0, 1, 0, 0}},
    {155, 0, 1, 5, 2, 128, {5, 0, 7, 5, 6, 4, 1}, -1, {1, 0, 0, 0, 1, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {141, 0, 1, 7, 2, 128, {6, 5, 7, 0, 4, 1, 4}, -1, {1, 0, 0, 0, 1, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {205, 0, 1, 12, 1, 32, {4, 5, 0, 6, 1, 7, 1}, -1, {1, 0, 0, 0, 2, 0, 0}},
    {160, 0, 1, 10, 1, 64, {4, 6, 0, 4, 5, 1, 5}, -1, {1, 0, 0, 0, 1, 0, 0}},
    {155, 0, 1, 9, 2, 128, {4, 0, 7, 4, 6, 5, 1}, -1, {1, 0, 0, 0, 1, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {121, 0, 1, 11, 2, 128, {6, 4, 7, 0, 5, 1, 5}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {197, 0, 1, 14, 1, 64, {5, 6, 4, 0, 1, 7, 1}, -1, {2, 0, 0, 0, 1, 0, 0}},
    {161, 0, 1, 13, 2, 128, {5, 4, 7, 0, 6, 1, 6}, -1, {1, 0, 0, 0, 1, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {155, 0, 1, 15, 2, 128, {6, 5, 7, 4, 1, 0, 1}, -1, {1, 0, 0, 0, 1, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {205, 0, 1, 18, 0, 4, {1, 2, 1, 1, 1, 1, 1}, -1, {1, 0, 0, 0, 2, 0, 0}},
    {175, 0, 1, 17, 1, 8, {1, 4, 0, 1, 2, 2, 2}, -1, {1, 0, 0, 0, 1, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {168, 0, 1, 19, 1, 16, {2, 3, 1, 2, 2, 2, 2}, -1, {2, 0, 0, 0, 0, 0, 0}},
};

const Expected kRotate[] = {
    {103, 0, 0, 0, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {175, 0, 1, 16, 0, 2, {0, 0, 0, 0, 0, 0, 0}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {172, 0, 1, 8, 0, 16, {0, 0, 0, 0, 1, 1, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {294, 0, 1, 4, 4, 32, {0, 0, 0, 0, 4, 1, 4}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {134, 0, 1, 2, 4, 64, {0, 0, 0, 0, 5, 4, 1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {133, 0, 1, 1, 4, 128, {0, 0, 0, 0, 6, 5, 4}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {249, 0, 1, 3, 2, 128, {6, 0, 7, 6, 5, 4, 1}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {268, 0, 1, 6, 1, 64, {5, 6, 0, 5, 4, 1, 7}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {171, 0, 1, 5, 2, 128, {5, 0, 7, 5, 6, 4, 1}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {181, 0, 1, 7, 2, 128, {6, 5, 7, 0, 4, 1, 4}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {229, 0, 1, 12, 1, 32, {4, 5, 0, 6, 1, 7, 1}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {183, 0, 1, 10, 1, 64, {4, 6, 0, 4, 5, 1, 5}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {189, 0, 1, 9, 2, 128, {4, 0, 7, 4, 6, 5, 1}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {185, 0, 1, 11, 2, 128, {6, 4, 7, 0, 5, 1, 5}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {184, 0, 1, 14, 1, 64, {5, 6, 4, 0, 1, 7, 1}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {192, 0, 1, 13, 2, 128, {5, 4, 7, 0, 6, 1, 6}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {187, 0, 1, 15, 2, 128, {6, 5, 7, 4, 1, 0, 1}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {270, 0, 1, 18, 0, 4, {1, 2, 1, 1, 1, 1, 1}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {251, 0, 1, 17, 1, 8, {1, 4, 0, 1, 2, 2, 2}, -1, {2, 0, 0, 0, 2, 0, 0}},
    {4, 1, -1, -1, 7, -1, {-1, -1, -1, -1, -1, -1, -1}, -1, {0, 0, 0, 0, 0, 0, 0}},
    {157, 0, 1, 19, 1, 16, {2, 3, 1, 2, 2, 2, 2}, -1, {2, 0, 0, 0, 0, 0, 0}},
};

// Reads each frame header of the stream `name`, keeping the references that each frame leaves, and checks it against
// `expected`, and its warps against the camera's `motion`.
void checkStream(const char* name, const Expected* expected, uint32_t count, Motion motion = Motion_None) {
    BlobRef blob = BlobRef::adopt(prResourcesOpen(programResources(), name));
    REQUIRE(blob != nullptr);
    Av1ObuReader obus = {.bytes = prBlobBytes(blob.get())};
    PrAv1SequenceHeader sequence = {};
    Av1References references = {};
    uint32_t frame = 0;
    Av1Obu obu = {};
    while (av1ObuRead(obus, &obu) == PrStatus_Ok) {
        if (obu.header.type == Av1ObuType_SequenceHeader) {
            REQUIRE(av1SequenceHeaderRead(obu.payload, &sequence) == PrStatus_Ok);
            continue;
        }
        if (obu.header.type != Av1ObuType_FrameHeader && obu.header.type != Av1ObuType_Frame)
            continue;
        REQUIRE(frame < count);
        const Expected& e = expected[frame];
        CAPTURE(frame);
        Av1BitReader reader = av1BitReaderCreate(obu.payload);
        PrAv1FrameHeader header = {};
        REQUIRE(av1FrameHeaderRead(reader, sequence, obu.header, references, &header) == PrStatus_Ok);
        CHECK(reader.position == e.bits);
        CHECK(int32_t(header.showExistingFrame) == e.showExisting);
        if (!header.showExistingFrame) {
            CHECK(int32_t(header.frameType) == e.frameType);
            CHECK(int32_t(header.orderHint) == e.orderHint);
            CHECK(int32_t(header.primaryRefFrame) == e.primaryRefFrame);
            if (e.refresh >= 0)
                CHECK(int32_t(header.refreshFrameFlags) == e.refresh);
            for (uint32_t i = 0; i < 7; ++i) {
                if (e.refFrameIdx[i] >= 0)
                    CHECK(int32_t(header.refFrameIdx[i]) == e.refFrameIdx[i]);
            }
            if (e.grainRef >= 0) {
                CHECK(!header.filmGrain.updateGrain);
                CHECK(int32_t(header.filmGrain.paramsRefIdx) == e.grainRef);
            }
            // Each warp is of the type that the header codes, and a rotation with zoom is one: its matrix keeps shapes,
            // near the identity.
            for (uint32_t i = 0; i < 7; ++i) {
                const PrAv1GlobalMotion& gm = header.globalMotion[PrAv1RefFrame_Last + i];
                CAPTURE(i);
                CHECK(int32_t(gm.type) == e.warpTypes[i]);
                if (gm.type != uint8_t(PrAv1Warp_Rotzoom))
                    continue;
                CHECK(gm.params[5] == gm.params[2]);
                CHECK(gm.params[4] == -gm.params[3]);
                // The warp grows with the frames between the frame and its reference, and turns with their order.
                const int32_t frames =
                    av1RelativeDistance(sequence, header.orderHints[PrAv1RefFrame_Last + i], header.orderHint);
                if (motion == Motion_Zoom) {
                    double scale = 1;
                    for (int32_t d = 0; d < (frames < 0 ? -frames : frames); ++d)
                        scale = frames < 0 ? scale / kZoomPerFrame : scale * kZoomPerFrame;
                    const double zoom = scale < kZoomMin ? kZoomMin : scale > kZoomMax ? kZoomMax : scale;
                    CHECK(double(gm.params[2]) / kUnit == doctest::Approx(zoom).epsilon(0.015));
                }
                if (motion == Motion_Rotate) {
                    const double turn = -kTurnPerFrame * frames;
                    CHECK(double(gm.params[3]) == doctest::Approx(turn).epsilon(0.3));
                }
            }
        }
        av1ReferencesUpdate(references, sequence, header);
        ++frame;
    }
    CHECK(frame == count);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("inter frames' headers read as FFmpeg reads them, with references, shown frames and loaded film grain") {
    checkStream("av1/ra.obu", kRa, uint32_t(countOf(kRa)));
}

TEST_CASE("a low delay stream of 10 bits reads its frames' headers as FFmpeg does") {
    checkStream("av1/ld.obu", kLd, uint32_t(countOf(kLd)));
}

TEST_CASE("frames whose camera zooms and turns code their global motion as FFmpeg reads it, near the identity") {
    checkStream("av1/zoom.obu", kZoom, uint32_t(countOf(kZoom)), Motion_Zoom);
    checkStream("av1/rotate.obu", kRotate, uint32_t(countOf(kRotate)), Motion_Rotate);
}
