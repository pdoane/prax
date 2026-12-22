"""The version of the Unicode Standard whose data the generators, the suites and their fetches read."""

VERSION = "18.0.0"

# The checkout of the version's files, under third_party. Its name holds the version, because worktrees at different
# versions share third_party.
DIRECTORY = "unicode-" + VERSION

URL = "https://www.unicode.org/Public/%s/" % VERSION
UCD_URL = URL + "ucd/"
EMOJI_URL = URL + "emoji/"
IDNA_URL = URL + "idna/"
