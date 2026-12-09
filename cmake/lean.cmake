# A lean build (PR_LEAN): a development build of the tests, the examples and the apps, which fetches only what the
# tests read, as ./dev.sh ci builds (tools/build/build.py). It has no tools. Of the font bundles, it fetches Standard14,
# which pr_shell's pages set text in; the tests read the bundles' files that they need from the test data
# (cmake/test_data.cmake). An example or an app packages the files of its bundles that the build fetched, so it builds
# and its tests run, though it sets its text in fewer fonts than a development build's. It leaves out lib/syntax's
# tree-sitter languages, whose grammars are much of a build's compile and are tested by tree-sitter's own projects;
# their tests run in a full development build.
#
# What a lean build fetches is decided here, beside the pins of what it fetches, and these values replace the options
# that they name.
if (PR_LEAN)
    set(PR_TOOLS OFF)
    set(PR_FONT_BUNDLES Standard14)
    set(PR_SYNTAX_TREESITTER OFF)
endif()
