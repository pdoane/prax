# The implementations that the comparisons measure Prax beside, each an archive at a pinned release or commit, checked
# against its hash. They are fetched through the installed package's pr_dependency.cmake, into the download cache that
# Prax's builds share. Moving a pin means changing its URL and its hash together, and a comparison's results move with
# it.

include(${PRAX_ROOT}/cmake/pr_patch.cmake)

# zlib 1.3.1, Brotli 1.2.0 and Zstandard v1.5.7, the reference implementations of Deflate, Brotli and Zstandard.
pr_dependency(zlib
    URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
    URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
    SOURCE_SUBDIR none
)
pr_dependency(brotli
    URL https://github.com/google/brotli/archive/refs/tags/v1.2.0.tar.gz
    URL_HASH SHA256=816c96e8e8f193b40151dad7e8ff37b1221d019dbcb9c35cd3fadbfe6477dfec
    DOWNLOAD_NAME brotli-1.2.0.tar.gz
    SOURCE_SUBDIR none
)
pr_dependency(zstd
    URL https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz
    URL_HASH SHA256=eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3
    SOURCE_SUBDIR none
)

# FreeType 2.14.3, whose readers lib/font's are compared with, built as Prax's FreeType hinter builds it.
pr_dependency(freetype
    URL https://github.com/freetype/freetype/archive/refs/tags/VER-2-14-3.tar.gz
    URL_HASH SHA256=dc49de6b01a266eef4876a4dd34d9842c475d3e28ff2eff63bd2fb760ab56261
    EXCLUDE_FROM_ALL
    SYSTEM
)

# Yoga v3.2.1 and Taffy v0.14.0, flex layouts.
pr_dependency(yoga
    URL https://github.com/facebook/yoga/archive/042f5013152eb81c1552dec945b88f7b95ca350f.tar.gz
    URL_HASH SHA256=4742f41722a16f181e3da37abf943390db1e928f00f26402cb154662ae7f110f
    SOURCE_SUBDIR none
)
pr_dependency(taffy
    URL https://github.com/DioxusLabs/taffy/archive/77f385683c1d698c91a23a259f87fdddf26925fb.tar.gz
    URL_HASH SHA256=0e61a69c6b4f1722df706f9985bc5ec6c0813ba9f43630451cb5cffaef5382e0
    SOURCE_SUBDIR none
)

# libvterm 0.3.3, a terminal emulator. The release archive includes the tables that its Makefile generates, so the
# sources compile without running the Makefile.
pr_dependency(libvterm
    URL https://www.leonerd.org.uk/code/libvterm/libvterm-0.3.3.tar.gz
    URL_HASH SHA256=09156f43dd2128bd347cbeebe50d9a571d32c64e0cf18d211197946aff7226e0
    SOURCE_SUBDIR none
)

# wasm3 v0.5.0, a WebAssembly interpreter.
pr_dependency(wasm3
    URL https://github.com/wasm3/wasm3/archive/refs/tags/v0.5.0.tar.gz
    URL_HASH SHA256=b778dd72ee2251f4fe9e2666ee3fe1c26f06f517c3ffce572416db067546536c
    DOWNLOAD_NAME wasm3-0.5.0.tar.gz
    SOURCE_SUBDIR none
)

# OpenEXR v3.3.15, the reference implementation of OpenEXR: its core library's decoders and encoders. libdeflate v1.18
# is the Deflate library that OpenEXR's build compiles into the core library at that version. The change in
# patches/openexr makes DWA decoding use the scalar inverse DCT on every processor. OpenEXR otherwise chooses an SSE2 or
# AVX version on x86, whose results differ from the scalar version's in the last bits.
pr_patch_arguments(PR_OPENEXR_PATCH openexr ${CMAKE_CURRENT_SOURCE_DIR}/patches/openexr)
pr_dependency(openexr
    URL https://github.com/AcademySoftwareFoundation/openexr/archive/refs/tags/v3.3.15.tar.gz
    URL_HASH SHA256=21bd9e029185f4da7f6a662be18a13ccaf698d5c9bd8964c40e0a4227cbc7e1b
    DOWNLOAD_NAME openexr-3.3.15.tar.gz
    ${PR_OPENEXR_PATCH}
    SOURCE_SUBDIR none
)
pr_dependency(libdeflate
    URL https://github.com/ebiggers/libdeflate/archive/refs/tags/v1.18.tar.gz
    URL_HASH SHA256=225d982bcaf553221c76726358d2ea139bb34913180b20823c782cede060affd
    DOWNLOAD_NAME libdeflate-1.18.tar.gz
    SOURCE_SUBDIR none
)

# SQLite 3.55.0, as its amalgamation: the library in one C file.
pr_dependency(sqlite
    URL https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
    URL_HASH SHA256=c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782
    SOURCE_SUBDIR none
)

# rlottie, a Lottie player, at the commit of the rlottie suite's corpus.
pr_dependency(rlottie
    URL https://github.com/Samsung/rlottie/archive/683bbaa39dd0d366cf6b4bc300b4dfbee677ea6b.tar.gz
    URL_HASH SHA256=1a1919ad7dd09c59f133469b35020efbda1d408a6ea1e3869f00bec553f92555
    EXCLUDE_FROM_ALL
    SYSTEM
)

# cmark-gfm 0.29.0.gfm.13, which GitHub renders Markdown with.
pr_dependency(cmark_gfm
    URL https://github.com/github/cmark-gfm/archive/587a12bb54d95ac37241377e6ddc93ea0e45439b.tar.gz
    URL_HASH SHA256=9214b42f13a471fc2984e9806c37bf0f42a13027854ab19103bd6d8085eb3416
    SOURCE_SUBDIR none
)

# ICU 78.1's sources, for the headers of its C API, which the intl comparison compiles against the platform's ICU of
# that release: Apple's libicucore.
pr_dependency(icu
    URL https://github.com/unicode-org/icu/releases/download/release-78.1/icu4c-78.1-sources.tgz
    URL_HASH SHA256=6217f58ca39b23127605cfc6c7e0d3475fe4b0d63157011383d716cb41617886
    SOURCE_SUBDIR none
)

# dav1d 1.5.5, VideoLAN's AV1 decoder, and libavif v1.4.2, the AVIF reference library, which decodes with dav1d.
pr_dependency(dav1d
    URL https://downloads.videolan.org/pub/videolan/dav1d/1.5.5/dav1d-1.5.5.tar.xz
    URL_HASH SHA256=ca96b1d0ba3f01f55de7231d775892b64994ba061aaeeaaa4f662a390b3abf9e
    SOURCE_SUBDIR none
)
pr_dependency(libavif
    URL https://github.com/AOMediaCodec/libavif/archive/refs/tags/v1.4.2.tar.gz
    URL_HASH SHA256=2b645287340ba5a631d268b551dc2d72bd73ac33335962dd36dcdb6d8366921d
    DOWNLOAD_NAME libavif-1.4.2.tar.gz
    SOURCE_SUBDIR none
)

# NASM 3.02, the assembler of dav1d's x86-64 assembly, for Windows, where no package manager installs it for the build.
pr_dependency(nasm_windows
    URL https://www.nasm.us/pub/nasm/releasebuilds/3.02/win64/nasm-3.02-win64.zip
    URL_HASH SHA256=161d0bfaff53c2f9e9f3e69fd0672323ebabafd1268976a5cec11be92a19aee7
    SOURCE_SUBDIR none
)

# Blend2D v0.21.3, a 2D vector renderer, built without its JIT (compare/draw).
pr_dependency(blend2d
    URL https://github.com/blend2d/blend2d/archive/58ca9460b4138af6e793184682e9324e0a8053b2.tar.gz
    URL_HASH SHA256=b7887f581dc1340ce4c7198a4ccc96c79fd832fe099367db065c3b9ff5dfffd8
    EXCLUDE_FROM_ALL
    SYSTEM
)
