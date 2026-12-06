"""`./dev.sh gen`: the public headers that the generators write, which the repository holds."""

from tools import dev
from tools.gen import generate

USAGE = {
    "gen": """\
./dev.sh gen [name...]
    write the public headers of the generators, or of those named, as css for tools/gen/gen_css.py, from their
    pinned sources. The build writes the rest of what they write, and fails while a header differs from its
    generator's""",
}


def gen(argv):
    dev.usage(argv, USAGE["gen"])
    dev.python("tools.gen.generate", "headers", *argv)
