"""`./dev.sh pages`: the real pages under third_party/pages and third_party/pages-corpus, rolled forward, captured
again or checked."""

import os

from tools import dev

USAGE = {
    "pages": """\
./dev.sh pages roll
    the day's real pages into third_party/pages, each captured whole by headless Chrome with everything it loads, and
    the oldest dropped (tools/pages/pages.py)
./dev.sh pages refresh [--jobs N] [word...]
    capture again, from its URL, each page of third_party/pages and third_party/pages-corpus, or those with a word of
    the name. A page that no longer captures is removed
./dev.sh pages check [word...]
    the URLs that each capture's markup and sheets name and that it lacks
./dev.sh pages census run [--sites N] [--jobs N] [--timeout S] DIR
    load each of the most loaded sites live on lib/draw's GPU renderer and write the plan that it drew into DIR; and
    ./dev.sh pages census tally DIR..., the draws of those plans by the forms that they ask of the renderer, each by
    the sites that hold it (tools/pages/census.py). Build pr_shell first
./dev.sh pages take <url>...
    capture each page at its URL into third_party/pages-corpus, as roll captures, and print the path of its record,
    which pr_shell --html opens
The pages-invalidation suite checks changes to the pages of third_party/pages (./dev.sh suite pages-invalidation).""",
}


def pages(argv):
    commands = (["roll"], ["refresh"], ["check"], ["take"], ["census"])
    dev.usage(argv, USAGE["pages"], None if argv[:1] in commands else 1)
    if argv[:1] == ["census"]:
        dev.python("tools.pages.census", *argv[1:])
        return
    os.makedirs(os.path.join(dev.ROOT, "third_party", "pages"), exist_ok=True)
    dev.python("tools.pages.pages", *argv)
