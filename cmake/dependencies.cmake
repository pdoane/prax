# What the build fetches: the libraries that Prax builds on, the programs that its build runs, and the development
# build's test framework. Each is an archive at a pinned release or commit, checked against its hash. A build
# that has its own copy of one points FETCHCONTENT_SOURCE_DIR_<NAME> at it, as FetchContent provides.
#
# A dependency is declared here and made available where a target needs it, so a build fetches only what its options
# build. Moving a pin means changing its URL and its hash together.

include(${CMAKE_CURRENT_LIST_DIR}/pr_dependency.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/pr_patch.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/dependencies_tree_sitter.cmake)

# A dependency whose sources a target of the engine compiles, or whose headers it reads, is fetched without its own
# build: SOURCE_SUBDIR names a directory that has no CMakeLists.txt.

# HarfBuzz, which lib/text/backends/harfbuzz is built on, built as its single-source amalgamation.
pr_dependency(harfbuzz
    URL https://github.com/harfbuzz/harfbuzz/releases/download/14.5.0/harfbuzz-14.5.0.tar.xz
    URL_HASH SHA256=b7132e148358a45185c9feafd049dbaf243649d3c44414b3534d9c95d18592b9
    SOURCE_SUBDIR none
)

# kb, the header-only shaper that lib/text/backends/kb is built on.
pr_dependency(kb
    URL https://github.com/JimmyLefevre/kb/archive/ed1eed87307c4c5915d3b7918dc3750e2683f36d.tar.gz
    URL_HASH SHA256=b37bddee04757f0cdb3abfa650829c51ed6461626c05683e6538437b36e908e9
    SOURCE_SUBDIR none
)

# The Vulkan API's headers, which lib/gpu's Vulkan backend is built against. The backend loads the system's Vulkan
# loader when it creates a device, so nothing links to an SDK.
pr_dependency(vulkan_headers
    URL https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.366.tar.gz
    URL_HASH SHA256=577b90c208e6fd39ec9a1460e48772f63c76f6f5afb441df2a977a0fdb3f618c
    SOURCE_SUBDIR none
)

# FreeType, which the FreeType hinter is built on, without any of the optional libraries that it can use.
pr_dependency(freetype
    URL https://github.com/freetype/freetype/archive/refs/tags/VER-2-14-3.tar.gz
    URL_HASH SHA256=dc49de6b01a266eef4876a4dd34d9842c475d3e28ff2eff63bd2fb760ab56261
    EXCLUDE_FROM_ALL
    SYSTEM
)

# mimalloc, the allocator that core's mimalloc backend is built on, with the changes in patches/mimalloc. On macOS, the
# patch tags its memory with the first application-specific tag. vmmap and footprint then report it as the
# application's heap, not as GPU memory (VM_MEMORY_IOACCELERATOR, which mimalloc uses by default).
pr_patch_arguments(PR_MIMALLOC_PATCH mimalloc ${PROJECT_SOURCE_DIR}/patches/mimalloc)
pr_dependency(mimalloc
    URL https://github.com/microsoft/mimalloc/archive/refs/tags/v3.5.3.tar.gz
    URL_HASH SHA256=3b4a15153a59905995f7070296ed604bb5ccc00cabb8b93446931aff77224d47
    ${PR_MIMALLOC_PATCH}
    EXCLUDE_FROM_ALL
    SYSTEM
)

include(${CMAKE_CURRENT_LIST_DIR}/slang.cmake)

# The development build's dependencies.

# doctest, with the changes that patches/doctest makes: its header declares the streams it names through <iosfwd> with
# libc++, rather than including <ostream> and <istream>, which are most of the standard library and so most of a test's
# compile. It is a header alone, whose target the build declares, so its own CMake does not run.
pr_patch_arguments(PR_DOCTEST_PATCH doctest ${PROJECT_SOURCE_DIR}/patches/doctest)
pr_dependency(doctest
    URL https://github.com/doctest/doctest/archive/refs/tags/v2.4.12.tar.gz
    URL_HASH SHA256=73381c7aa4dee704bd935609668cf41880ea7f19fa0504a200e13b74999c2d70
    ${PR_DOCTEST_PATCH}
    SOURCE_SUBDIR none
)

