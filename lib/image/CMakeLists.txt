# Images: the interface, its sets of codecs, the conversions between pixel formats, and the codecs that adapt the image
# format libraries, one backend for each. A program carries only the codecs that it creates, and so only their format
# libraries.
pr_library(image INCLUDE include
    src/convert.cpp
    src/image.cpp
    src/image_exif.cpp
    src/image_process.cpp
    src/image_texture_source.cpp
)
target_link_libraries(pr_image PUBLIC prax::core prax::color prax::compress prax::texture
                               PRIVATE prax::core_cpp)

# What the codecs share: an image's input in memory, the meaning of color code points, and Exif metadata.
pr_backend_shared(image codec SOURCES
    backends/shared/src/image_shared.cpp
    backends/shared/src/metadata.cpp
    LINK prax::color prax::image
)

# Prax's own codecs, one for each format, which the build includes together.
pr_backend(image builtin SHARED codec INCLUDE backends/png/include SOURCES
    backends/avif/src/image_avif.cpp
    backends/avif/src/image_avif_convert.cpp
    backends/bmp/src/image_bmp.cpp
    backends/dds/src/image_dds.cpp
    backends/emjc/src/image_emjc.cpp
    backends/exr/src/image_exr.cpp
    backends/gif/src/image_gif.cpp
    backends/hdr/src/image_hdr.cpp
    backends/ico/src/image_ico.cpp
    backends/jbig2/src/image_jbig2.cpp
    backends/jpeg2000/src/image_jpeg2000.cpp
    backends/jpeg/src/image_jpeg.cpp
    backends/ktx/src/image_ktx.cpp
    backends/png/src/image_png.cpp
    backends/psd/src/image_psd.cpp
    backends/qoi/src/image_qoi.cpp
    backends/tga/src/image_tga.cpp
    backends/tiff/src/image_tiff.cpp
    backends/webp/src/image_webp.cpp
    LINK prax::av1 prax::bmp prax::color prax::dds prax::emjc prax::exr prax::gif prax::hdr prax::heif prax::ico
         prax::isobmff prax::jbig2 prax::jpeg prax::jpeg2000 prax::ktx prax::png prax::psd prax::qoi prax::tga
         prax::tiff prax::webp
         PUBLIC prax::compress
)
if (TARGET pr_image_builtin)
    # The AVIF codec's conversion rounds each multiply and add as it writes them, so that its pixels are the same on
    # every platform.
    set_source_files_properties(backends/avif/src/image_avif_convert.cpp PROPERTIES COMPILE_OPTIONS
        "${PR_NO_FP_CONTRACT}")
    pr_headers(pr_image_builtin PUBLIC backends/avif/include)
    pr_headers(pr_image_builtin PUBLIC backends/bmp/include)
    pr_headers(pr_image_builtin PUBLIC backends/dds/include)
    pr_headers(pr_image_builtin PUBLIC backends/emjc/include)
    pr_headers(pr_image_builtin PUBLIC backends/exr/include)
    pr_headers(pr_image_builtin PUBLIC backends/gif/include)
    pr_headers(pr_image_builtin PUBLIC backends/hdr/include)
    pr_headers(pr_image_builtin PUBLIC backends/ico/include)
    pr_headers(pr_image_builtin PUBLIC backends/jbig2/include)
    pr_headers(pr_image_builtin PUBLIC backends/jpeg2000/include)
    pr_headers(pr_image_builtin PUBLIC backends/jpeg/include)
    pr_headers(pr_image_builtin PUBLIC backends/ktx/include)
    pr_headers(pr_image_builtin PUBLIC backends/psd/include)
    pr_headers(pr_image_builtin PUBLIC backends/qoi/include)
    pr_headers(pr_image_builtin PUBLIC backends/tga/include)
    pr_headers(pr_image_builtin PUBLIC backends/tiff/include)
    pr_headers(pr_image_builtin PUBLIC backends/webp/include)
endif()

# The codec of Apple's ImageIO, which a program chooses over Prax's own for a format.
pr_backend(image imageio SHARED codec INCLUDE backends/imageio/include SOURCES backends/imageio/src/image_imageio.cpp
    LINK "-framework ImageIO" "-framework CoreGraphics" "-framework CoreFoundation")

# The SVG codec, which draws documents with lib/svg and a renderer that the program provides, so only a program can
# create it.
pr_backend(image svg UNSELECTED SHARED codec INCLUDE backends/svg/include SOURCES backends/svg/src/image_svg.cpp
    LINK prax::css prax::dom prax::svg PUBLIC prax::draw prax::font prax::text)

# The selector: the choice of the backend of each format, and a set of every format.
pr_select(image INCLUDE select/include SOURCES select/src/image_select.cpp LINK prax::compress)

if (PR_DEVELOP)
    pr_module_tests(image
        tests/test_convert.cpp
        tests/test_image.cpp
        tests/test_image_process.cpp
        tests/test_image_c.c
        backends/avif/tests/test_image_avif.cpp
        backends/bmp/tests/test_image_bmp.cpp
        backends/dds/tests/test_image_dds.cpp
        backends/emjc/tests/test_image_emjc.cpp
        backends/exr/tests/test_image_exr.cpp
        backends/gif/tests/test_image_gif.cpp
        backends/hdr/tests/test_image_hdr.cpp
        backends/ico/tests/test_image_ico.cpp
        backends/jbig2/tests/test_image_jbig2.cpp
        backends/jpeg2000/tests/test_image_jpeg2000.cpp
        backends/jpeg/tests/test_image_jpeg.cpp
        backends/ktx/tests/test_image_ktx.cpp
        backends/png/tests/test_image_png.cpp
        backends/psd/tests/test_image_psd.cpp
        backends/qoi/tests/test_image_qoi.cpp
        backends/tga/tests/test_image_tga.cpp
        backends/tiff/tests/test_image_tiff.cpp
        backends/webp/tests/test_image_webp.cpp
    )
    target_sources(image_tests PRIVATE tests/test_image_texture_source.cpp tests/test_image_texture_stream.cpp)
    if (TARGET pr_image_codec)
        target_sources(image_tests PRIVATE backends/shared/tests/test_image_codecs.cpp
                                           backends/shared/tests/test_image_codecs_c.c)
        target_link_libraries(image_tests PRIVATE prax::image_codec)
        target_link_libraries(image_tests PRIVATE prax::compress_builtin prax::gpu_memory prax::image_builtin)
        if (TARGET pr_image_imageio)
            target_link_libraries(image_tests PRIVATE prax::image_imageio)
        endif()
    endif()
    # A progressive JPEG that the stream tests feed in pieces.
    pr_resources(image_tests
        ${PROJECT_SOURCE_DIR}/suites/prax/workloads/support/cat.jpg@stream/progressive.jpg
        ${PROJECT_SOURCE_DIR}/suites/prax/html-04-the-elements-of-html/support/flag-exif-144dpi.jpg@stream/baseline.jpg)
    target_link_libraries(image_tests PRIVATE harness_codecs prax::av1 prax::color prax::compress_select prax::gpu
                                              prax::heif prax::image_select prax::png prax::texture)
    if (TARGET pr_image_svg)
        target_sources(image_tests PRIVATE backends/svg/tests/test_image_svg.cpp)
        target_link_libraries(image_tests PRIVATE harness_textures prax::image_svg)
    endif()
    if (TARGET pr_image_imageio)
        target_sources(image_tests PRIVATE backends/imageio/tests/test_image_imageio.cpp)
        target_link_libraries(image_tests PRIVATE "-framework ImageIO" "-framework CoreGraphics"
                                                  "-framework CoreFoundation")
    endif()
    target_link_libraries(image_tests PRIVATE harness_resources)
    pr_module_stress(image backends/avif/tests/stress_image_avif.cpp)
    target_link_libraries(image_stress PRIVATE prax::image_builtin)
endif()
