// The selector for lib/texture's formats: it creates a set of every texture format that Prax supports. Only programs
// link it, because a library never creates a backend. A program that wants only some formats creates them itself
// (prKtxTextureFormatCreate, prDdsTextureFormatCreate, prImageTextureFormatCreate), builds its own set, and so links
// only those formats.

#pragma once

#include "pr/base.h"
#include "pr/compress.h"
#include "pr/image.h"
#include "pr/image_texture_source.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a set of three formats: KTX 2.0, DDS, and then every image that `images` decodes. The texture containers come
// first because an image codec set may also decode their pixels, which loses their blocks. KTX 2.0 sources inflate with
// `compress`. Image sources treat color as `color` says (prImageTextureFormatCreate). A null `images` leaves the image
// format out. Both codec sets must outlive the set's sources.
PrTextureFormatSet* prTextureFormatSetCreateDefault(const PrCompressCodecSet* PR_NULLABLE compress,
    const PrImageCodecSet* PR_NULLABLE images, PrImageTextureColor color);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
