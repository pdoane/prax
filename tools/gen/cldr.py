"""Unicode CLDR's locale data, resolved as UTS #35 resolves it ("Locale Inheritance and Matching").

A locale's data is the values of its file in common/main, keyed by path, and what it inherits: a path that the file
lacks takes the value of the locale's parent, then the parent's parent, up to root. Root's aliases redirect a path to
another, which resolves from the requesting locale again. A value whose draft status is below `contributed` is left out:
CLDR does not consider such a value ready for use.

A path is a tuple of steps, each an element's name and its distinguishing attributes, written as XPath writes them:
`('numbers', "symbols[@numberSystem='latn']", 'decimal')`.

    tr35 - https://www.unicode.org/reports/tr35/tr35.html#Locale_Inheritance
"""

import bisect
import functools
import os
import re
import xml.etree.ElementTree as ElementTree

from tools.gen import gen_common

CLDR = os.path.join(gen_common.ROOT, "third_party", "cldr")
MAIN = os.path.join(CLDR, "common", "main")
SUPPLEMENTAL = os.path.join(CLDR, "common", "supplemental")

# The attributes that say nothing of which value an element is (tr35, "Valid Attribute Values").
VALUE_ATTRIBUTES = {"draft", "references", "validSubLocales"}

# The draft statuses that a resolved value may have.
ACCEPTED = {None, "approved", "contributed"}

# The value that inherits the parent's (tr35, "Inheritance Marker").
INHERITED = "↑↑↑"


class Alias:
    """A redirection of the element that holds it, and everything under it, to the path `target`."""

    def __init__(self, target):
        self.target = target


def step(element):
    """Returns the step of a path that names `element`."""
    attrib = element.attrib
    if not attrib:
        return element.tag
    attributes = sorted((k, v) for k, v in attrib.items() if k not in VALUE_ATTRIBUTES)
    return element.tag + "".join("[@%s='%s']" % (k, v) for k, v in attributes)


def parse_step(text):
    """Returns a step as an alias's path writes it, with its attributes in order."""
    name = text.split("[", 1)[0]
    attributes = sorted(re.findall(r"\[@([\w:-]+)=['\"]([^'\"]*)['\"]\]", text))
    return name + "".join("[@%s='%s']" % (k, v) for k, v in attributes)


@functools.lru_cache(maxsize=None)
def values(locale):
    """Returns the values of a locale's own file, keyed by path, each a string or an Alias. A locale without a file has
    none."""
    path = os.path.join(MAIN, locale + ".xml")
    if not os.path.exists(path):
        return {}
    out = {}

    def visit(element, prefix):
        here = prefix + (step(element),)
        children = list(element)
        if element.tag == "alias":
            target = list(prefix)
            for part in element.get("path").split("/"):
                if part == "..":
                    target.pop()
                elif part:
                    target.append(parse_step(part))
            out[prefix] = Alias(tuple(target))
            return
        if not children:
            # CLDR's inheritance marker is a value that a file writes to inherit explicitly, as if it wrote none.
            if element.get("draft") in ACCEPTED and element.text != INHERITED:
                out[here] = (element.text or "")
            return
        for child in children:
            visit(child, here)

    root = ElementTree.parse(path).getroot()
    for child in root:
        if child.tag != "identity":
            visit(child, ())
    return out


@functools.lru_cache(maxsize=None)
def alias_lengths(locale):
    """Returns the lengths of the paths of a locale's own aliases, longest first: the only lengths that a path's
    prefixes need to be looked up at to find the alias nearest it."""
    return tuple(sorted({len(path) for path, value in values(locale).items() if isinstance(value, Alias)},
                        reverse=True))


@functools.lru_cache(maxsize=None)
def sorted_paths(locale):
    """Returns the paths of a locale's own values, sorted, each with its place among them in its file, so that the
    paths under a prefix, which sort together after it, are found by a binary search."""
    return sorted((path, at) for at, path in enumerate(values(locale)))


def values_under(locale, prefix):
    """Returns the (path, value) of a locale's own values whose paths begin with `prefix`, `prefix` among them, in the
    order of its file."""
    paths = sorted_paths(locale)
    own = values(locale)
    found = []
    for i in range(bisect.bisect_left(paths, (prefix,)), len(paths)):
        path, at = paths[i]
        if path[:len(prefix)] != prefix:
            break
        found.append((at, path))
    found.sort()
    return [(path, own[path]) for _, path in found]


@functools.lru_cache(maxsize=None)
def parents():
    """Returns the parents that CLDR names for locales, as {child: parent}, by their CLDR ids."""
    tree = ElementTree.parse(os.path.join(SUPPLEMENTAL, "supplementalData.xml"))
    out = {}
    for group in tree.getroot().iter("parentLocales"):
        if group.get("component") is not None:
            continue
        for entry in group.iter("parentLocale"):
            for child in entry.get("locales").split():
                out[child] = entry.get("parent")
    return out


def parent(locale):
    """Returns the parent of a locale (tr35, "Parent Locales"): the one CLDR names, else the locale without its last
    subtag, else root. Root has none."""
    if locale == "root":
        return None
    named = parents().get(locale)
    if named is not None:
        return named
    return locale.rsplit("_", 1)[0] if "_" in locale else "root"


@functools.lru_cache(maxsize=None)
def chain(locale):
    """Returns the locale and its ancestors, nearest first, through root."""
    out = []
    while locale is not None:
        out.append(locale)
        locale = parent(locale)
    return tuple(out)


@functools.lru_cache(maxsize=None)
def holder(locale, top):
    """Returns the nearest of `locale` and its ancestors that holds a value under the top-level element `top`. Every
    path under `top` resolves for `locale` as it does for the holder, so long as no alias under `top` leads out of it,
    which this checks of every alias that resolving from `locale` may follow."""
    found = None
    for ancestor in chain(locale):
        held, leaving = tops(ancestor)
        if top in leaving:
            raise SystemExit("CLDR alias at %s leads out of %s" % ("/".join(leaving[top]), top))
        if top in held and found is None:
            found = ancestor
    return found or "root"


@functools.lru_cache(maxsize=None)
def tops(locale):
    """Returns the top-level elements that a locale's own file holds values under, and of those, the ones holding an
    alias that leads out of them, as {top: the alias's path}."""
    held = set()
    leaving = {}
    for path, value in values(locale).items():
        held.add(path[0])
        if isinstance(value, Alias) and value.target[:1] != path[:1]:
            leaving.setdefault(path[0], path)
    return held, leaving


def resolve(locale, path):
    """Returns the resolved value of `path` for `locale`, or None if neither it nor an ancestor has one."""
    return resolved(holder(locale, path[0]), path)


@functools.lru_cache(maxsize=1 << 16)
def resolved(locale, path, depth=0):
    """Returns resolve's value for `locale`, a holder of the paths under `path`'s first step."""
    if depth > 16:
        raise SystemExit("CLDR aliases loop at %s" % "/".join(path))
    for ancestor in chain(locale):
        own = values(ancestor)
        value = own.get(path)
        if isinstance(value, str):
            return value
        for length in alias_lengths(ancestor):
            if length > len(path):
                continue
            alias = own.get(path[:length])
            if isinstance(alias, Alias):
                return resolved(locale, alias.target + path[length:], depth + 1)
    return None


def children(locale, prefix):
    """Returns the resolved paths under `prefix` for `locale` that any ancestor has, as {path: value}, the paths written
    under `prefix` whatever alias they came through, which the caller does not change. An ancestor's alias, at
    `prefix` or above it or under it, gives what its target resolves to from `locale`, below the values that the
    ancestor and nearer ones write themselves."""
    return children_of(holder(locale, prefix[0]), prefix)


@functools.lru_cache(maxsize=64)
def children_of(locale, prefix, depth=0):
    """Returns children's paths for `locale`, a holder of the paths under `prefix`'s first step."""
    if depth > 16:
        raise SystemExit("CLDR aliases loop at %s" % "/".join(prefix))
    out = {}
    for ancestor in reversed(chain(locale)):
        own = values(ancestor)
        for length in alias_lengths(ancestor):
            if length > len(prefix):
                continue
            alias = own.get(prefix[:length])
            if isinstance(alias, Alias):
                target = alias.target + prefix[length:]
                for path, value in children_of(locale, target, depth + 1).items():
                    out[prefix + path[len(target):]] = value
                break
        under = values_under(ancestor, prefix)
        for path, value in under:
            if isinstance(value, Alias) and len(path) > len(prefix):
                for target_path, target_value in children_of(locale, value.target, depth + 1).items():
                    out[path + target_path[len(value.target):]] = target_value
        for path, value in under:
            if isinstance(value, str):
                out[path] = value
    return out


def locales():
    """Returns the CLDR ids of the locales that common/main holds, root among them."""
    return sorted(name[:-4] for name in os.listdir(MAIN) if name.endswith(".xml"))
