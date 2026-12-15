// AV1 (the AV1 Bitstream & Decoding Process Specification): the syntax of a bitstream's frames, and the pictures of its
// frames decoded one temporal unit at a time, as a still image such as AVIF's codes them.
//
// The syntax is for a decoder that decodes the tiles of frames itself, as a video API does: a parser walks the frames
// of one temporal unit after another, and gives each frame's headers and where its tiles lie, keeping the reference
// frames that the headers read as a decoder keeps them. Its structures hold the syntax elements as the specification
// names them, with their `_minus1` and `_plus1` resolved, and the variables that the specification derives from them
// where a decoder takes those.
//
// The decoder decodes a temporal unit on its own: its frames predict only from the frames before them in it, as the
// layers of a still image do.
//
// A parser and a decoder are each used by one thread at a time.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Configurations

// The configuration of an AV1 bitstream that a container carries beside it (AV1 Codec ISO Media File Format Binding,
// 2.3.3): the AV1CodecConfigurationRecord of an av1C box.
typedef struct PrAv1Config {
    uint8_t profile;                    // seq_profile
    uint8_t level;                      // seq_level_idx of the first operating point
    uint8_t tier;                       // seq_tier of the first operating point
    uint8_t bitDepth;                   // 8, 10 or 12
    bool monochrome;
    PrUVec2 subsampling;                // the shifts of the luma extent that give the chroma extent: 0 or 1
    uint8_t chromaSamplePosition;
    uint8_t initialPresentationDelay;   // in frames, or zero if the record does not give it
    PrByteView obus;                    // the configuration OBUs that follow the record, such as its sequence header
} PrAv1Config;

// Reads `payload`, an av1C box's. Returns false if it is not a version 1 record.
bool prAv1ConfigRead(PrByteView payload, PrAv1Config* out);

// ---------------------------------------------------------------------------------------------------------------------
// Constants (AV1 3) and the values of syntax elements (AV1 6)

// The constants that the syntax's structures are sized and valued by.
enum {
    kPrAv1RefsPerFrame = 7,             // LAST_FRAME to ALTREF_FRAME
    kPrAv1NumRefFrames = 8,             // the slots of reference frames
    kPrAv1TotalRefsPerFrame = 8,        // INTRA_FRAME and the references, by PrAv1RefFrame
    kPrAv1PrimaryRefNone = 7,           // the primary_ref_frame of a frame that loads no state
    kPrAv1MaxSegments = 8,
    kPrAv1SegLvlMax = 8,                // the features of a segment
    kPrAv1MaxTileCols = 64,
    kPrAv1MaxTileRows = 64,
    kPrAv1SelectScreenContentTools = 2, // seq_force_screen_content_tools where each frame chooses
    kPrAv1SelectIntegerMv = 2,          // seq_force_integer_mv where each frame chooses
    kPrAv1WarpedmodelPrecBits = 16,     // the fraction bits of a warp's parameters
    kPrAv1SuperresNum = 8,              // the numerator of superres's scale, and its denominator without superres
    kPrAv1MaxOperatingPoints = 32,      // that a sequence header describes
};

// The types of frame (frame_type).
enum {
    PrAv1FrameType_Key = 0,
    PrAv1FrameType_Inter = 1,
    PrAv1FrameType_IntraOnly = 2,
    PrAv1FrameType_Switch = 3,
};
typedef uint8_t PrAv1FrameType;

// The frames that a block predicts from (RefFrame): none, its own frame, or a reference. The arrays of a frame's
// references are indexed by it.
enum {
    PrAv1RefFrame_None = -1,
    PrAv1RefFrame_Intra = 0,
    PrAv1RefFrame_Last = 1,
    PrAv1RefFrame_Last2 = 2,
    PrAv1RefFrame_Last3 = 3,
    PrAv1RefFrame_Golden = 4,
    PrAv1RefFrame_Bwdref = 5,
    PrAv1RefFrame_Altref2 = 6,
    PrAv1RefFrame_Altref = 7,
};
typedef int8_t PrAv1RefFrame;

// The filters of inter prediction (interpolation_filter), of which a frame may let each block choose.
enum {
    PrAv1InterpFilter_Eighttap = 0,
    PrAv1InterpFilter_EighttapSmooth = 1,
    PrAv1InterpFilter_EighttapSharp = 2,
    PrAv1InterpFilter_Bilinear = 3,
    PrAv1InterpFilter_Switchable = 4,
};
typedef uint8_t PrAv1InterpFilter;

// How a frame chooses the sizes of its transforms (TxMode).
enum {
    PrAv1TxMode_Only4x4 = 0,
    PrAv1TxMode_Largest = 1,
    PrAv1TxMode_Select = 2,
};
typedef uint8_t PrAv1TxMode;

// The types of loop restoration of a plane (FrameRestorationType).
enum {
    PrAv1RestorationType_None = 0,
    PrAv1RestorationType_Wiener = 1,
    PrAv1RestorationType_Sgrproj = 2,
    PrAv1RestorationType_Switchable = 3,
};
typedef uint8_t PrAv1RestorationType;

// The types of warp of global motion and warped motion (GmType).
enum {
    PrAv1Warp_Identity = 0,
    PrAv1Warp_Translation = 1,
    PrAv1Warp_Rotzoom = 2,
    PrAv1Warp_Affine = 3,
};
typedef uint8_t PrAv1Warp;

// ---------------------------------------------------------------------------------------------------------------------
// Sequence headers

// An operating point (AV1 6.4.1): the layers that it decodes, and the level that the sequence meets when it does.
typedef struct PrAv1OperatingPoint {
    uint16_t idc;                       // operating_point_idc: bit k takes temporal layer k, bit 8 + k spatial layer k
    uint8_t level;                      // seq_level_idx
    uint8_t tier;                       // seq_tier
    bool hasDecoderModel;               // decoder_model_present_for_this_op
} PrAv1OperatingPoint;

// The color config of a sequence header (AV1 5.5.2, 6.4.2). The code points are those of Rec. ITU-T H.273.
typedef struct PrAv1ColorConfig {
    uint8_t bitDepth;                   // BitDepth: 8, 10 or 12
    bool monochrome;
    uint8_t planeCount;                 // NumPlanes: 1 if monochrome, and 3 otherwise
    bool colorDescriptionPresent;       // color_description_present_flag: the header codes the three that follow
    uint8_t primaries;                  // color_primaries
    uint8_t transfer;                   // transfer_characteristics
    uint8_t matrix;                     // matrix_coefficients
    bool fullRange;                     // color_range
    uint8_t subsamplingX;               // the shift of the luma extent that gives the chroma extent: 0 or 1
    uint8_t subsamplingY;
    uint8_t chromaSamplePosition;
    bool separateUvDeltaQ;
} PrAv1ColorConfig;

// A sequence header (AV1 5.5, 6.4), with the values that the syntax infers for what it leaves out.
typedef struct PrAv1SequenceHeader {
    uint8_t profile;                    // seq_profile
    bool stillPicture;
    bool reducedStillPictureHeader;

    // The timing info (AV1 5.5.3), and of the decoder model info (AV1 5.5.4), what the frame headers depend on.
    bool timingInfoPresent;
    uint32_t unitsInDisplayTick;        // num_units_in_display_tick
    uint32_t timeScale;
    bool equalPictureInterval;
    uint32_t ticksPerPicture;           // num_ticks_per_picture_minus_1 + 1, if equalPictureInterval
    bool decoderModelInfoPresent;
    uint8_t bufferRemovalTimeLength;     // in bits
    uint8_t framePresentationTimeLength; // in bits
    bool initialDisplayDelayPresent;

    uint32_t operatingPointCount;
    PrAv1OperatingPoint operatingPoints[kPrAv1MaxOperatingPoints];

    uint8_t frameWidthBits;             // frame_width_bits_minus_1 + 1
    uint8_t frameHeightBits;
    uint32_t maxFrameWidth;             // max_frame_width_minus_1 + 1
    uint32_t maxFrameHeight;

    // The lengths of frame IDs, in bits, if frameIdNumbersPresent.
    bool frameIdNumbersPresent;
    uint8_t deltaFrameIdLength;         // delta_frame_id_length_minus_2 + 2
    uint8_t frameIdLength;              // idLen

    bool use128x128Superblock;
    bool enableFilterIntra;
    bool enableIntraEdgeFilter;
    bool enableInterintraCompound;
    bool enableMaskedCompound;
    bool enableWarpedMotion;
    bool enableDualFilter;
    bool enableOrderHint;
    bool enableJntComp;
    bool enableRefFrameMvs;
    uint8_t forceScreenContentTools;    // seq_force_screen_content_tools: 0, 1 or kPrAv1SelectScreenContentTools
    uint8_t forceIntegerMv;             // seq_force_integer_mv: 0, 1 or kPrAv1SelectIntegerMv
    uint8_t orderHintBits;              // OrderHintBits: zero without order hints
    bool enableSuperres;
    bool enableCdef;
    bool enableRestoration;
    PrAv1ColorConfig color;
    bool filmGrainParamsPresent;
} PrAv1SequenceHeader;

// Reads the first sequence header of `config`, or else of `obus`, which are the OBUs that prAv1DecoderDecode and
// prAv1ParserBegin take. Returns NotFound if neither holds one, InvalidData for OBUs or a sequence header that break
// the specification, and Truncated for an OBU that its bytes end inside.
PrStatus prAv1SequenceHeaderRead(PrByteView config, PrByteView obus, PrAv1SequenceHeader* out);

// ---------------------------------------------------------------------------------------------------------------------
// Frame headers

// The tiles of a frame (AV1 5.9.15, 6.8.14).
typedef struct PrAv1TileInfo {
    uint32_t cols;                      // TileCols
    uint32_t rows;                      // TileRows
    uint32_t colsLog2;                  // TileColsLog2
    uint32_t rowsLog2;                  // TileRowsLog2

    // The first mode info column and row of each tile column and row, followed by MiCols and MiRows.
    uint32_t miColStarts[kPrAv1MaxTileCols + 1];
    uint32_t miRowStarts[kPrAv1MaxTileRows + 1];

    uint32_t contextUpdateTileId;       // the tile whose CDFs the frame saves
    uint8_t tileSizeBytes;              // TileSizeBytes: the size of a tile's size field
    bool uniform;                       // uniform_tile_spacing_flag
} PrAv1TileInfo;

// The quantizer indices of a frame (AV1 5.9.12, 6.8.11).
typedef struct PrAv1Quantization {
    uint8_t baseQIdx;                   // base_q_idx

    // The offsets from a block's quantizer index of each plane's DC and AC coefficients. Luma's AC has none.
    int8_t deltaQYDc;
    int8_t deltaQUDc;
    int8_t deltaQUAc;
    int8_t deltaQVDc;
    int8_t deltaQVAc;

    bool diffUvDelta;                   // diff_uv_delta: V has deltas of its own

    // The levels of the quantizer matrices of each plane, if usingQmatrix.
    bool usingQmatrix;
    uint8_t qmY;
    uint8_t qmU;
    uint8_t qmV;
} PrAv1Quantization;

// The segmentation of a frame (AV1 5.9.14, 6.8.13), with the features that it loads from its primary reference frame.
typedef struct PrAv1Segmentation {
    bool enabled;
    bool updateMap;
    bool temporalUpdate;
    bool updateData;

    // The features of each segment: bit j of a mask enables feature j (SEG_LVL_*), whose value is its data.
    uint8_t featureMasks[kPrAv1MaxSegments];
    int16_t featureData[kPrAv1MaxSegments][kPrAv1SegLvlMax];

    bool segIdPreSkip;                  // SegIdPreSkip: a segment ID precedes a block's skip flag
    uint8_t lastActiveSegId;            // LastActiveSegId
} PrAv1Segmentation;

// Whether blocks change the quantizer index and the loop filter levels, and the scale of each change (AV1 5.9.17,
// 5.9.18).
typedef struct PrAv1Delta {
    bool qPresent;                      // delta_q_present
    uint8_t qRes;                       // delta_q_res: the log2 of the quantizer index's step
    bool lfPresent;                     // delta_lf_present
    uint8_t lfRes;                      // delta_lf_res: the log2 of a loop filter level's step
    bool lfMulti;                       // delta_lf_multi: one change for each of FRAME_LF_COUNT levels
} PrAv1Delta;

// The loop filter of a frame (AV1 5.9.11, 6.8.10). The deltas start from those of the frame's primary reference frame,
// or from the defaults without one, and the header updates those that its update masks name.
typedef struct PrAv1LoopFilter {
    uint8_t levels[4];                  // loop_filter_level: luma's vertical and horizontal edges, U, V
    uint8_t sharpness;
    bool deltaEnabled;
    bool deltaUpdate;
    uint8_t updateRefDeltas;                   // update_ref_delta of reference frame i in bit i
    uint8_t updateModeDeltas;                  // update_mode_delta of mode i in bit i
    int8_t refDeltas[kPrAv1TotalRefsPerFrame]; // loop_filter_ref_deltas, by PrAv1RefFrame
    int8_t modeDeltas[2];                      // loop_filter_mode_deltas
} PrAv1LoopFilter;

// The CDEF strengths of a frame (AV1 5.9.19, 6.10.14). A block chooses one of 1 << bits presets.
typedef struct PrAv1Cdef {
    uint8_t damping;                    // CdefDamping
    uint8_t bits;                       // cdef_bits
    uint8_t yPrimaryStrengths[8];
    uint8_t ySecondaryStrengths[8];     // 0, 1, 2 or 4: the code 3 is 4
    uint8_t uvPrimaryStrengths[8];
    uint8_t uvSecondaryStrengths[8];
} PrAv1Cdef;

// The loop restoration of a frame (AV1 5.9.20, 6.10.15).
typedef struct PrAv1LoopRestoration {
    PrAv1RestorationType types[3];      // FrameRestorationType, by plane
    uint16_t unitSizes[3];              // LoopRestorationSize, by plane, in samples of the plane
    bool usesLr;                        // UsesLr: some plane is restored
} PrAv1LoopRestoration;

// The global motion of a reference frame (AV1 5.9.24, 7.11.3.1): the type of its warp, its parameters, of which 2 and 5
// hold 1 << kPrAv1WarpedmodelPrecBits for the identity, and whether the warp is valid, which one that shears too far is
// not (AV1 7.11.3.6, warpValid).
typedef struct PrAv1GlobalMotion {
    PrAv1Warp type;                     // GmType
    bool valid;
    int32_t params[6];                  // gm_params
} PrAv1GlobalMotion;

// The film grain of a frame (AV1 5.9.30, 6.8.20), whose synthesis follows the frame's decoding. A frame that does not
// update its grain takes the parameters of a reference frame, all but the seed.
typedef struct PrAv1FilmGrain {
    bool applyGrain;
    uint16_t grainSeed;
    bool updateGrain;                   // update_grain
    uint8_t paramsRefIdx;               // film_grain_params_ref_idx, without updateGrain

    // The points of the piecewise linear scaling function of each plane, as values then their scalings.
    uint8_t yPointCount;
    uint8_t yPointValues[14];
    uint8_t yPointScalings[14];
    bool chromaScalingFromLuma;
    uint8_t cbPointCount;
    uint8_t cbPointValues[10];
    uint8_t cbPointScalings[10];
    uint8_t crPointCount;
    uint8_t crPointValues[10];
    uint8_t crPointScalings[10];

    uint8_t grainScalingMinus8;
    uint8_t arCoeffLag;

    // The autoregressive coefficients of each plane: ar_coeffs_*_plus_128 less 128.
    int8_t arCoeffsY[24];
    int8_t arCoeffsCb[25];
    int8_t arCoeffsCr[25];

    uint8_t arCoeffShiftMinus6;
    uint8_t grainScaleShift;
    uint8_t cbMult;
    uint8_t cbLumaMult;
    uint16_t cbOffset;
    uint8_t crMult;
    uint8_t crLumaMult;
    uint16_t crOffset;
    bool overlap;                       // overlap_flag
    bool clipToRestrictedRange;
} PrAv1FilmGrain;

// The uncompressed header of a frame (AV1 5.9, 6.8), with the variables that the specification derives from it. A
// header that shows an existing frame (showExistingFrame) holds the frame to show, its type, its extents and its film
// grain, as the reference frame that holds it gives them, and nothing else.
typedef struct PrAv1FrameHeader {
    bool showExistingFrame;
    uint8_t frameToShowMapIdx;          // frame_to_show_map_idx, with showExistingFrame
    PrAv1FrameType frameType;
    bool showFrame;
    bool showableFrame;
    bool errorResilientMode;
    bool disableCdfUpdate;
    bool allowScreenContentTools;
    bool forceIntegerMv;
    uint32_t currentFrameId;
    bool frameSizeOverride;             // frame_size_override_flag
    bool bufferRemovalTimePresent;      // buffer_removal_time_present_flag
    uint32_t orderHint;
    uint8_t primaryRefFrame;            // primary_ref_frame: kPrAv1PrimaryRefNone, or an index of refFrameIdx
    uint8_t refreshFrameFlags;          // the slots that the frame refreshes, slot i in bit i

    // The reference frames of an inter frame: the slot of each of LAST_FRAME to ALTREF_FRAME, as the header gives them
    // or derives them (frame_refs_short_signaling), the frame IDs that they are expected to have, and by PrAv1RefFrame,
    // their order hints and whether they follow the frame in display order. Intra frames have none, and zero hints.
    bool frameRefsShortSignaling;
    uint8_t refFrameIdx[kPrAv1RefsPerFrame];        // ref_frame_idx
    uint32_t expectedFrameIds[kPrAv1RefsPerFrame];  // expectedFrameId, with frame IDs
    uint8_t orderHints[kPrAv1TotalRefsPerFrame];    // OrderHints
    bool refFrameSignBias[kPrAv1TotalRefsPerFrame]; // RefFrameSignBias

    // The frame's extents (AV1 5.9.5 to 5.9.9). The frame is coded at frameWidth, and superres upscales it to
    // upscaledWidth.
    uint32_t frameWidth;
    uint32_t frameHeight;
    uint32_t upscaledWidth;
    uint32_t renderWidth;
    uint32_t renderHeight;
    bool renderAndFrameSizeDifferent;   // render_and_frame_size_different
    bool useSuperres;
    uint8_t superresDenom;              // SuperresDenom: kPrAv1SuperresNum without superres
    uint32_t miCols;
    uint32_t miRows;

    bool allowIntrabc;
    bool disableFrameEndUpdateCdf;

    // The tools of an inter frame's prediction (AV1 5.9.2, 5.9.10, 5.9.22, 5.9.23).
    bool allowHighPrecisionMv;
    PrAv1InterpFilter interpolationFilter;  // Switchable where each block chooses (is_filter_switchable)
    bool isMotionModeSwitchable;
    bool useRefFrameMvs;
    bool referenceSelect;               // reference_select: blocks may predict from two frames
    bool skipModePresent;
    uint8_t skipModeFrames[2];          // SkipModeFrame, by PrAv1RefFrame, if skipModePresent
    bool allowWarpedMotion;
    PrAv1GlobalMotion globalMotion[kPrAv1TotalRefsPerFrame];  // by PrAv1RefFrame: the identity for INTRA_FRAME

    PrAv1TileInfo tileInfo;
    PrAv1Quantization quantization;
    PrAv1Segmentation segmentation;
    PrAv1Delta delta;

    // Whether every segment codes its blocks losslessly (CodedLossless), and whether the frame is lossless after
    // superres too (AllLossless).
    bool codedLossless;
    bool allLossless;

    PrAv1LoopFilter loopFilter;
    PrAv1Cdef cdef;
    PrAv1LoopRestoration restoration;
    PrAv1TxMode txMode;
    bool reducedTxSet;
    PrAv1FilmGrain filmGrain;
} PrAv1FrameHeader;

// ---------------------------------------------------------------------------------------------------------------------
// Parsers

// A slot of reference frames, as the reference frame update process leaves it (AV1 7.20): what the headers of the
// frames after it read of the frame that it holds. A slot that holds no frame is not valid.
typedef struct PrAv1Reference {
    bool valid;                                       // RefValid
    uint32_t frameId;                                 // RefFrameId
    PrAv1FrameType frameType;                         // RefFrameType
    bool showableFrame;                               // RefShowableFrame
    uint32_t upscaledWidth;                           // RefUpscaledWidth
    uint32_t frameWidth;                              // RefFrameWidth
    uint32_t frameHeight;                             // RefFrameHeight
    uint32_t renderWidth;                             // RefRenderWidth
    uint32_t renderHeight;                            // RefRenderHeight
    uint32_t miCols;                                  // RefMiCols
    uint32_t miRows;                                  // RefMiRows
    uint8_t bitDepth;                                 // RefBitDepth
    uint8_t subsamplingX;                             // RefSubsamplingX
    uint8_t subsamplingY;                             // RefSubsamplingY
    uint8_t orderHint;                                // RefOrderHint
    uint8_t savedOrderHints[kPrAv1TotalRefsPerFrame]; // SavedOrderHints: the frame's OrderHints
    bool savedSignBias[kPrAv1TotalRefsPerFrame];      // the frame's RefFrameSignBias
    bool disableFrameEndUpdateCdf;                    // of the frame's header: its slot saves the CDFs that it starts
                                                      // with
    bool segmentationEnabled;                         // of the frame's header
} PrAv1Reference;

// A tile of a frame: its coded bytes, within the temporal unit's, after its size, which the symbol decoder reads (AV1
// 8.2.2, init_symbol), and its place: its mode info lies in rows [miRowStart, miRowEnd) and columns [miColStart,
// miColEnd).
typedef struct PrAv1Tile {
    PrByteView data;
    uint32_t miRowStart;
    uint32_t miRowEnd;
    uint32_t miColStart;
    uint32_t miColEnd;
} PrAv1Tile;

// A frame of a temporal unit: its headers, the reference frames that it reads, and its tiles, by tile number in raster
// order of the frame's tile columns. A frame that shows an existing frame has no tiles.
typedef struct PrAv1Frame {
    const PrAv1SequenceHeader* sequence;
    const PrAv1FrameHeader* header;
    const PrAv1Reference* PR_NONNULL references[kPrAv1NumRefFrames]; // the slots before the frame
    size_t headerOffset;                                             // of the OBU that holds the frame header, in the
                                                                     // bytes of the temporal unit
    uint8_t temporalId;
    uint8_t spatialId;
    const PrAv1Tile* PR_NULLABLE tiles;
    uint32_t tileCount;
} PrAv1Frame;

// A parser of the frames of a bitstream.
typedef struct PrAv1Parser PrAv1Parser;

// Creates a parser, which holds no reference frames.
PrAv1Parser* prAv1ParserCreate(void);

// Frees the parser.
void prAv1ParserDestroy(PrAv1Parser* PR_NULLABLE parser);

// Forgets the reference frames, as where the parsing resumes at another place in the bitstream, such as at a key frame
// after a seek.
void prAv1ParserForget(PrAv1Parser* parser);

// Begins a temporal unit `obus`, in the low overhead bitstream format (AV1 5.2), of the operating point
// `operatingPoint` (AV1 6.4.1). `config` holds the configuration OBUs that the container carries beside the bitstream,
// such as an av1C's, or is empty. Its sequence header stands in for the bitstream's until the parser holds one, and the
// parser reads `config` only until then: a container's copy may differ from the headers in the bitstream, which govern
// the frames after them. The parser keeps the last sequence header that it read, and its reference frames, from one
// temporal unit to the next. The bytes of both stay valid until the next call of prAv1ParserBegin.
void prAv1ParserBegin(PrAv1Parser* parser, PrByteView config, PrByteView obus, uint32_t operatingPoint);

// Reads the temporal unit's next frame of the operating point into `*out`, whose structures are valid until the next
// call. The frame that the call before gave updates the reference frames first, as its decoding would. Returns NotFound
// past the temporal unit's last frame, Truncated if the unit ends inside a frame, InvalidState for a frame that
// predicts from a slot that holds no frame, as one does where the parsing starts after the frames that it predicts
// from, and InvalidData for a bitstream that breaks the specification or an operating point that its sequence header
// does not have.
PrStatus prAv1ParserNext(PrAv1Parser* parser, PrAv1Frame* out);

// ---------------------------------------------------------------------------------------------------------------------
// Pictures

// The largest amounts of resources that a decode may use. Each is a hard limit.
typedef struct PrAv1Limits {
    uint64_t pixels;                    // of the frame, at its coded and its upscaled extents
    uint64_t workingBytes;              // the total bytes that the decoder holds
} PrAv1Limits;

// Returns the default limits, which bound the resources that the images of a page can reasonably use.
PrAv1Limits prAv1LimitsDefault(void);

// Returns the most bytes that a decoder holds to decode a frame of `sequence`, whatever it decoded before.
uint64_t prAv1DecoderWorkingBytes(const PrAv1SequenceHeader* sequence);

// A plane of a picture: its samples, each of the picture's sample size, in rows of `stride` bytes.
typedef struct PrAv1Plane {
    const uint8_t* PR_NULLABLE bytes;
    size_t stride;                      // in bytes
    PrUVec2 extent;
} PrAv1Plane;

// A decoded picture: the frame after its loop filter, CDEF, upscaling, loop restoration and film grain, in planes Y,
// then U and V unless it is monochrome.
typedef struct PrAv1Picture {
    PrUVec2 extent;                     // of the luma plane: the frame's upscaled width and its height
    PrUVec2 renderExtent;               // the extent that the frame asks to be shown at
    PrAv1ColorConfig color;             // of its sequence header
    uint8_t spatialId;                  // the spatial layer of the frame (AV1 6.2.3, spatial_id)

    // The size of a sample: one byte at a bit depth of 8, and a uint16_t, in the host's byte order, at 10 and 12.
    uint8_t sampleBytes;
    PrAv1Plane planes[3];
} PrAv1Picture;

// A decoder of AV1 pictures. It keeps its storage from one picture to the next, and holds no more than the storage of
// the picture that it decodes: a picture that needs less, or other storage, gives back what it does not need.
typedef struct PrAv1Decoder PrAv1Decoder;

// Creates a decoder within `limits`, or the defaults if null.
PrAv1Decoder* prAv1DecoderCreate(const PrAv1Limits* PR_NULLABLE limits);

// Frees the decoder.
void prAv1DecoderDestroy(PrAv1Decoder* PR_NULLABLE decoder);

// Decodes the first frame that `obus` shows, a temporal unit of OBUs in the low overhead bitstream format (AV1 5.2), of
// the operating point `operatingPoint` (AV1 6.4.1). `config` holds the configuration OBUs that the container carries
// beside the bitstream, such as an av1C's, which come before the temporal unit, or is empty. One of the two holds the
// sequence header. The last OBU of either may omit its size, and then extends to the end of its bytes. Writes the
// picture to `*out`, whose planes are valid until the next decode. Returns NotSupported for a frame that predicts from
// a frame of an earlier temporal unit, InvalidData for a bitstream that breaks the specification or an operating point
// that its sequence header does not have, Truncated for one that ends before its frame does, and Limit past the limits.
PrStatus prAv1DecoderDecode(PrAv1Decoder* decoder, PrByteView config, PrByteView obus, uint32_t operatingPoint,
    PrAv1Picture* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
