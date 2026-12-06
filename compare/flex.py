"""The flex domain: lib/layout's flex boxes beside Yoga and Taffy, on the trees of Prax's flex benchmark, whose harness
compare/flex builds with the other engines; and the check that Yoga sets Prax's text (flex/text_yoga_check.cpp)."""

import argparse

from compare import agreement, build, speed


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare flex")
    parser.add_argument("trees", nargs="*", help="trees by the start of the name; every tree by default")
    args = parser.parse_args(argv)
    timed = speed.table([build.program("flex_compare"), *args.trees], "flex_compare", measure)
    text = agreement.whole(build.program("text_yoga_check"), "text in Yoga")
    return text and timed
