#!/usr/bin/env python3
"""Runs the pdf-objects suite: the objects that lib/pdf reads from each file of real corpora, against qpdf's reading of
the same file.

The specification does not define how a reader recovers a damaged file, so qpdf is the reference for parsing and for
recovery (docs/pdf.md). The corpora are qpdf's own test files, pdf.js's test files with those that it names by URL, and
the veraPDF corpus (tools/fetch/checkouts.py). A case is a file, and its key is the file's path under its corpus,
after the corpus's name, as `qpdf/minimal.pdf`.

qpdf's references are captured once per qpdf version into third_party/pdf-references/<version>, by the pdf comparison
(./dev.sh compare pdf), which runs `qpdf --json`. Each reference is qpdf's reading of the file in the canonical form
below. The pdf_objects harness writes lib/pdf's reading of the file (lib/pdf/tests/pdf_objects.cpp), which this maps to
the same form. A case passes if the two agree on every object and on the trailer, and a run that disagrees reports the
first difference.

The canonical form keeps what a reading of the file decides and nothing of how either reader spells it:

- Each object by its number and generation. An object whose value is null is left out, since a reference to an object
  that the file does not define is null (ISO 32000-2, 7.3.10), so the two are the same to every reader.
- Null, booleans and integers as JSON's. A real as a JSON number with a fraction: qpdf keeps integers and reals
  apart, and so does the comparison, so 1 differs from 1.0. A real is compared by its value as a double.
- A name as `/` and its bytes, each byte that a name cannot hold as itself written as #xx, so that two names agree if
  their bytes do.
- A string as qpdf writes it in JSON v2, the one form that both readings map to. qpdf writes a string with a byte
  order mark as the text it decodes, and any other as text only if PDFDocEncoding holds it unchanged and it is mostly
  printable, so `u:` and the text, or `b:` and its bytes in hexadecimal. The harness writes every string's bytes, which
  map to that form here (string_form).
- A reference as `number generation R`. Arrays as arrays, and a dictionary by its keys, without an entry whose value
  is null, which a dictionary treats as absent (ISO 32000-2, 7.3.7). A reference to an object that the reading does
  not hold is null.
- A stream as its dictionary and its decoded data: the SHA-1 of the data if every filter decoded it, "damaged" if a
  filter's data did not decode whole, or null if a filter that is not one of the standard filters that the file layer
  decodes stands in the way, as an image codec's does. qpdf passes over some damage, such as a Flate stream that ends
  early, and gives what decoded, so lib/pdf's damaged data agrees with qpdf's if what decoded is the same
  (reconciled). A reference whose data qpdf could not decode at all, as when it stops at a filter's parameters, holds
  no data, and the comparison leaves the data out.
- The trailer as the keys that describe the file, without those that describe one cross-reference section (SECTION).

An encrypted file is read decrypted by both readers, with the password that opens it: its manifest's for a file of
pdf.js's, and suites/pdf-objects/passwords.txt's for any other, or none. A file that qpdf cannot read, as one that needs
a password that neither is given, agrees if lib/pdf cannot read it either. The suite's data is in suites/pdf-objects.
"""

import base64
import concurrent.futures
import glob
import hashlib
import json
import os
import subprocess
import sys

from tools.gen import gen_charset
from tools.suite import corpus

THIRD_PARTY = os.path.join(corpus.ROOT, "third_party")

# The qpdf release whose readings are the references. Moving to another means capturing its references and reading the
# suite's numbers again, as moving a corpus's pin does.
QPDF_VERSION = "12.4.3"
REFERENCES = os.path.join(THIRD_PARTY, "pdf-references", QPDF_VERSION)

# Each corpus: its name, which starts its cases' keys, its directory under third_party, and whether its files are in
# that directory alone or in every directory under it.
CORPORA = (
    ("qpdf", "qpdf/qpdf/qtest/qpdf", False),
    ("pdf.js", "pdf.js/test/pdfs", False),
    ("pdf.js-links", "pdf.js-links", False),
    ("veraPDF", "veraPDF-corpus", True),
)

# The keys of a trailer that describe one cross-reference section rather than the file: those of a cross-reference
# stream's dictionary (ISO 32000-2, Table 17, and Table 5 for a stream), /Prev and /XRefStm, which chain the sections,
# and /Size, which each section gives for itself.
SECTION = ("/Size", "/Prev", "/XRefStm", "/W", "/Index", "/Length", "/Filter", "/DecodeParms", "/F", "/FFilter",
           "/FDecodeParms", "/DL")

# The filters that the file layer decodes, which qpdf decodes at its "specialized" level, by their names and the
# abbreviations of inline images (ISO 32000-2, Table 6 and Table 92).
DECODED = ("/ASCIIHexDecode", "/AHx", "/ASCII85Decode", "/A85", "/LZWDecode", "/LZW", "/FlateDecode", "/Fl",
           "/RunLengthDecode", "/RL")


# The manifest of pdf.js's tests, which gives the password of each of its encrypted files that needs one.
PDFJS_MANIFEST = os.path.join(THIRD_PARTY, "pdf.js", "test", "test_manifest.json")


class Case:
    """A file of a corpus, and the password that opens it, or None."""

    def __init__(self, key, path, password):
        self.key = key
        self.label = ""
        self.path = path
        self.password = password
        self.reference = os.path.join(REFERENCES, key + ".json")


def passwords():
    """Returns the password of each case's file that needs one, by key: pdf.js's manifest's for its files, those that it
    names by URL among them, and suites/pdf-objects/passwords.txt's, in the errata's form, for any other."""
    out = dict(corpus.read_errata(os.path.join(corpus.SUITES, "pdf-objects", "passwords.txt")))
    if os.path.exists(PDFJS_MANIFEST):
        with open(PDFJS_MANIFEST, encoding="utf-8") as f:
            for entry in json.load(f):
                if "password" in entry:
                    name = "pdf.js-links" if entry.get("link") else "pdf.js"
                    out["%s/%s" % (name, os.path.basename(entry["file"]))] = entry["password"]
    return out


def cases():
    """Returns the cases of each corpus that is checked out, as (corpus, cases)."""
    known = passwords()
    out = []
    for name, directory, recursive in CORPORA:
        root = os.path.join(THIRD_PARTY, directory)
        if not os.path.isdir(root):
            sys.exit("%s missing; run ./dev.sh fetch pdf_corpora" % os.path.relpath(root, corpus.ROOT))
        pattern = os.path.join(root, "**", "*.pdf") if recursive else os.path.join(root, "*.pdf")
        paths = sorted(path for path in glob.glob(pattern, recursive=recursive) if os.path.isfile(path))
        keys = [name + "/" + os.path.relpath(path, root).replace(os.sep, "/") for path in paths]
        out.append((name, [Case(key, path, known.get(key)) for key, path in zip(keys, paths)]))
    return out


# ----------------------------------------------------------------------------------------------------------------------
# The canonical form

def name_form(data):
    """Returns the canonical form of a name whose bytes are `data`."""
    out = ["/"]
    for byte in data:
        if byte < 0x21 or byte > 0x7E or chr(byte) in "#()<>[]{}/%":
            out.append("#%02x" % byte)
        else:
            out.append(chr(byte))
    return "".join(out)


def qpdf_name(text):
    """Returns the bytes of a name as qpdf writes it in JSON v2: `/` and its text if its bytes are UTF-8, and otherwise
    `n:/` and its bytes with #xx for those that a name cannot hold as themselves."""
    if text.startswith("n:/"):
        body = text[3:].encode("latin-1")
        out = bytearray()
        at = 0
        while at < len(body):
            if body[at:at + 1] == b"#" and at + 3 <= len(body):
                out.append(int(body[at + 1:at + 3], 16))
                at += 3
            else:
                out.append(body[at])
                at += 1
        return bytes(out)
    return text[1:].encode("utf-8", "surrogatepass")


# PDFDocEncoding as qpdf decodes it (QUtil::pdf_doc_to_utf8): Table D.3, except that the C0 controls that the table
# leaves undefined are themselves, and the undefined 0x9F is U+FFFD, which qpdf writes back as 0x9F.
QPDF_DOC = [chr(byte) if byte < 0x18 else "\ufffd" if byte == 0x9F else None if code is None else chr(code)
            for byte, code in enumerate(gen_charset.pdf_doc())]


def utf16_text(data):
    """Returns the text of UTF-16 bytes after their byte order mark as qpdf decodes them (QUtil::utf16_to_utf8): an odd
    last byte is ignored, a high surrogate that no low surrogate follows is dropped, and a low surrogate that no high
    surrogate precedes adds only its low bits."""
    little = data[:2] == b"\xff\xfe"
    out = []
    point = 0
    for at in range(2, len(data) - 1, 2):
        unit = data[at] | data[at + 1] << 8 if little else data[at] << 8 | data[at + 1]
        if unit & 0xFC00 == 0xD800:
            point = 0x10000 + ((unit & 0x3FF) << 10)
            continue
        if unit & 0xFC00 == 0xDC00:
            point += unit & 0x3FF
        else:
            point = unit
        out.append(chr(point))
        point = 0
    return "".join(out)


def mostly_binary(data):
    """Returns true if qpdf writes a string in hexadecimal (QPDF_String::useHexString): it holds a control character
    other than a tab, a line feed, a carriage return, a backspace or a form feed, or more than a fifth of its bytes are
    outside ASCII's printable characters, PDFDocEncoding's diacritics at 0x18 to 0x1F among them."""
    outside = 0
    for byte in data:
        if 32 <= byte <= 126:
            continue
        if byte > 126 or byte >= 24:
            outside += 1
        elif byte not in b"\n\r\t\b\f":
            return True
    return 5 * outside > len(data)


def string_form(data):
    """Returns the canonical form of a string whose bytes are `data`: what qpdf writes for it in JSON v2
    (QPDF_String::writeJSON)."""
    if data[:2] in (b"\xfe\xff", b"\xff\xfe"):
        return "u:" + utf16_text(data)
    if data[:3] == b"\xef\xbb\xbf":
        try:
            return "u:" + data[3:].decode("utf-8")
        except UnicodeDecodeError:
            pass
    if not mostly_binary(data) and all(QPDF_DOC[byte] is not None for byte in data):
        return "u:" + "".join(QPDF_DOC[byte] for byte in data)
    return "b:" + data.hex()


def dictionary_form(entries, value_form):
    return {key: form for key, form in ((key, value_form(value)) for key, value in entries) if form is not None}


def ours(value):
    """Returns the canonical form of a value as the harness writes it."""
    if isinstance(value, str):
        if value.startswith("<"):
            return string_form(bytes.fromhex(value[1:-1]))
        return value
    if isinstance(value, list):
        return [ours(item) for item in value]
    if isinstance(value, dict):
        if "stream" in value:
            return {"stream": ours(value["stream"]), "data": value["data"]}
        return dictionary_form(value.items(), ours)
    return value


def qpdf_value(value):
    """Returns the canonical form of a value as qpdf writes it in JSON v2."""
    if isinstance(value, str):
        if value.startswith("/") or value.startswith("n:/"):
            return name_form(qpdf_name(value))
        return value
    if isinstance(value, list):
        return [qpdf_value(item) for item in value]
    if isinstance(value, dict):
        return dictionary_form(((name_form(qpdf_name(key)), item) for key, item in value.items()), qpdf_value)
    return value


def trailer_form(trailer):
    """Returns the keys of a canonical trailer that describe the file (SECTION)."""
    if not isinstance(trailer, dict):
        return trailer
    return {key: value for key, value in trailer.items()
            if key not in SECTION and not (key == "/Type" and value == "/XRef")}


def our_reading(answer):
    """Returns the canonical form of the harness's answer for a file."""
    if answer["status"]:
        return {"status": answer["status"]}
    objects = {}
    for number, generation, value in answer["objects"]:
        form = ours(value)
        if form is not None:
            objects["%d %d" % (number, generation)] = form
    return {"status": "ok", "objects": objects, "trailer": trailer_form(ours(answer["trailer"]))}


# ----------------------------------------------------------------------------------------------------------------------
# Capturing qpdf's readings

def qpdf_version():
    """Returns the version of the qpdf that is installed, or None if there is none."""
    try:
        done = subprocess.run(["qpdf", "--version"], capture_output=True, text=True)
    except FileNotFoundError:
        return None
    first = done.stdout.split("\n")[0]
    return first.rsplit(" ", 1)[-1] if first.startswith("qpdf version ") else None


# How long qpdf reads one file before the reading is given up.
QPDF_SECONDS = 300


def qpdf_json(path, *options):
    """Returns qpdf's JSON v2 reading of the file at `path` with `options`, as (the JSON or None, the first line that
    qpdf printed on its error stream)."""
    try:
        done = subprocess.run(["qpdf", "--json=2", "--json-key=qpdf", *options, path], capture_output=True,
                              timeout=QPDF_SECONDS)
    except subprocess.TimeoutExpired:
        return None, "qpdf took more than %d s" % QPDF_SECONDS
    # qpdf names the file in its messages, which a reference keeps without the machine's own path.
    errors = done.stderr.decode("utf-8", "replace").replace(path, os.path.basename(path)).strip().split("\n")
    try:
        return json.loads(done.stdout), errors[-1]
    except ValueError:
        return None, errors[-1]


def stream_data(dictionary, decoded):
    """Returns the canonical form of a stream's data from qpdf's dictionary of the stream, and its reading with the data
    decoded at the "specialized" level. qpdf leaves out /Filter from the decoded reading's dictionary when it decoded
    the data whole, and writes the data undecoded when a filter that it does not decode at that level stands in the way
    or when the data does not decode."""
    if "data" not in decoded:
        return None
    if "/Filter" not in decoded["dict"]:
        return hashlib.sha1(base64.b64decode(decoded["data"])).hexdigest()
    filters = dictionary.get("/Filter")
    filters = filters if isinstance(filters, list) else [filters]
    return "damaged" if all(f in DECODED for f in filters) else None


def qpdf_reading(path, password):
    """Returns qpdf's reading of the file at `path`, decrypted with `password` if it is encrypted, in the canonical
    form. A file that the password does not open is unreadable, and so recorded."""
    given = ("--password=" + password,) if password is not None else ()
    read, error = qpdf_json(path, *given, "--json-stream-data=none")
    if read is None:
        return {"status": "password" if "invalid password" in error else "unreadable", "error": error}
    header, objects = read["qpdf"]
    # A reading whose data qpdf cannot decode, as when it stops at a filter's parameters, leaves out the data of every
    # stream, which the comparison then does not judge.
    decoded = None
    if any("stream" in value for value in objects.values()):
        data, error = qpdf_json(path, *given, "--json-stream-data=inline", "--decode-level=specialized")
        decoded = data["qpdf"][1] if data is not None else None
    out = {}
    for key, value in objects.items():
        if not key.startswith("obj:"):
            continue
        number, generation, _ = key[len("obj:"):].split()
        if "stream" in value:
            dictionary = value["stream"]["dict"]
            form = {"stream": qpdf_value(dictionary)}
            if decoded is not None and "stream" in decoded.get(key, {}):
                form["data"] = stream_data(dictionary, decoded[key]["stream"])
        else:
            form = qpdf_value(value["value"])
        if form is not None:
            out["%s %s" % (number, generation)] = form
    trailer = objects.get("trailer", {}).get("value")
    return {"status": "ok", "objects": out, "trailer": trailer_form(qpdf_value(trailer))}


def capture_missing(jobs):
    """Captures qpdf's reading of each case that has no reference yet, `jobs` at once, and returns the number of cases
    and of those still without a reference."""
    installed = qpdf_version()
    every = [case for _, each in cases() for case in each]
    missing = [case for case in every if not os.path.exists(case.reference)]
    if missing and installed != QPDF_VERSION:
        sys.exit("the references are qpdf %s's, and qpdf %s is installed" % (QPDF_VERSION, installed))
    if missing:
        print("capturing %d references with qpdf %s" % (len(missing), installed), flush=True)

    def capture(case):
        reading = qpdf_reading(case.path, case.password)
        os.makedirs(os.path.dirname(case.reference), exist_ok=True)
        temporary = case.reference + ".partial"
        with open(temporary, "w", encoding="utf-8", newline="\n") as f:
            json.dump(reading, f, sort_keys=True, ensure_ascii=False)
            f.write("\n")
        os.replace(temporary, case.reference)

    with concurrent.futures.ThreadPoolExecutor(max(1, jobs)) as pool:
        for _ in pool.map(capture, missing):
            pass
    return len(every), sum(1 for case in every if not os.path.exists(case.reference))


# ----------------------------------------------------------------------------------------------------------------------
# Comparing

def difference(ours_value, theirs, path):
    """Returns the first place where two canonical values differ, as (path, ours, qpdf's), or None if they agree. Types
    are compared strictly, so that true differs from 1 and 1 from 1.0."""
    if type(ours_value) is not type(theirs):
        return path, ours_value, theirs
    if isinstance(ours_value, dict):
        for key in sorted(set(ours_value) | set(theirs)):
            if key not in ours_value or key not in theirs:
                return "%s%s" % (path, key), ours_value.get(key, "(absent)"), theirs.get(key, "(absent)")
            found = difference(ours_value[key], theirs[key], "%s%s" % (path, key if key.startswith("/") else
                                                                         " " + key + " "))
            if found:
                return found
        return None
    if isinstance(ours_value, list):
        for index, (a, b) in enumerate(zip(ours_value, theirs)):
            found = difference(a, b, "%s[%d]" % (path, index))
            if found:
                return found
        if len(ours_value) != len(theirs):
            return "%s length" % path, len(ours_value), len(theirs)
        return None
    return None if ours_value == theirs else (path, ours_value, theirs)


def dangling(value, defined):
    """Returns true if a canonical value is a reference to an object that is not in `defined`, which is null (ISO
    32000-2, 7.3.10)."""
    return isinstance(value, str) and value.endswith(" R") and value[:-2] not in defined


def without_dangling(value, defined):
    """Returns a canonical value with each reference to an object that is not in `defined` replaced by null, which it
    is: an array holds null in its place, and a dictionary leaves out the entry (ISO 32000-2, 7.3.7)."""
    if isinstance(value, list):
        return [None if dangling(item, defined) else without_dangling(item, defined) for item in value]
    if isinstance(value, dict):
        if "stream" in value:
            return dict(value, stream=without_dangling(value["stream"], defined))
        return {key: without_dangling(item, defined) for key, item in value.items() if not dangling(item, defined)}
    return value


def settled(reading):
    """Returns a canonical reading in which no dictionary names an object that the reading does not hold."""
    defined = reading["objects"]
    return {"status": reading["status"],
            "objects": {key: without_dangling(value, defined) for key, value in defined.items()},
            "trailer": without_dangling(reading["trailer"], defined)}


def reconciled(mine, theirs):
    """Returns lib/pdf's canonical stream `mine` with its data as qpdf's reading of the stream `theirs` judges it. Data
    that lib/pdf decoded in part, as `damaged` and the digest of the part, agrees with qpdf's "damaged", where qpdf
    could not decode it either, and with qpdf's digest of the same part, where qpdf passed over the damage. A reference
    without data does not judge it."""
    if not (isinstance(mine, dict) and "data" in mine and isinstance(theirs, dict) and "stream" in theirs):
        return mine
    if "data" not in theirs:
        return {"stream": mine["stream"]}
    data = mine["data"]
    if isinstance(data, str) and data.startswith("damaged") and theirs["data"] in ("damaged", data[len("damaged "):]):
        return dict(mine, data=theirs["data"])
    return mine


def first_difference(reading, reference):
    """Returns the first difference between lib/pdf's reading of a file and qpdf's, as (where, ours, qpdf's), or None
    if they agree. Objects are compared in order of number, then the trailer."""
    if reading["status"] != "ok" or reference["status"] != "ok":
        if reading["status"] == "ok" or reference["status"] == "ok":
            return "status", reading["status"], reference.get("error", reference["status"])
        return None
    reading, reference = settled(reading), settled(reference)
    objects, theirs = reading["objects"], reference["objects"]
    for key in sorted(set(objects) | set(theirs), key=lambda k: tuple(int(n) for n in k.split())):
        if key not in objects or key not in theirs:
            return "object %s" % key, objects.get(key, "(absent)"), theirs.get(key, "(absent)")
        found = difference(reconciled(objects[key], theirs[key]), theirs[key], "object %s " % key)
        if found:
            return found
    return difference(reading["trailer"], reference["trailer"], "trailer ")


def answer(binary, batch, jobs):
    """Returns the harness's reading of each case of `batch`, compared with its reference, as (difference or None,
    the harness's diagnostics). The cases are split among `jobs` harnesses."""
    def run(some):
        framed = b"".join(corpus.frame(case.path.encode("utf-8") +
                                       (b"\n" + case.password.encode("utf-8") if case.password is not None else b""))
                          for case in some)
        return corpus.answers([binary], framed, len(some))

    size = max(1, min(16, (len(batch) + jobs - 1) // jobs))
    parts = [batch[at:at + size] for at in range(0, len(batch), size)]
    out = []
    with concurrent.futures.ThreadPoolExecutor(max(1, jobs)) as pool:
        for some, answers in zip(parts, pool.map(run, parts)):
            for case, got in zip(some, answers):
                with open(case.reference, encoding="utf-8") as f:
                    reference = json.load(f)
                out.append({"difference": first_difference(our_reading(got), reference),
                            "diagnostics": got.get("diagnostics", [])})
    return out


def show(case, got, cut):
    """Returns the lines that tell how a case differs: the first difference and what lib/pdf recovered from."""
    where, mine, theirs = got["difference"]
    lines = ["at    %s" % where,
             "ours  %s" % json.dumps(mine, ensure_ascii=False)[:cut],
             "qpdf  %s" % json.dumps(theirs, ensure_ascii=False)[:cut]]
    if got["diagnostics"]:
        lines.append("recovered from: %s" % ", ".join(sorted(set(got["diagnostics"]))))
    return lines


def main():
    ap = corpus.arguments(corpus.binary("pdf_objects"), None)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="how many harnesses run at once")
    args = ap.parse_args()
    files = cases()
    if args.list:
        return corpus.listing(files)
    corpus.require(args.binary, "pdf-objects")
    missing = [case.key for _, each in files for case in each
               if corpus.selected(case.key, args.match) and not os.path.exists(case.reference)]
    if missing:
        sys.exit("%d of qpdf %s's references are missing, as %s; ./dev.sh compare pdf captures them"
                 % (len(missing), QPDF_VERSION, missing[0]))
    width = max(len(case.key) for _, each in files for case in each)
    return corpus.compare(files, args, corpus.Data("pdf-objects"), min(width, 60),
                          answer=lambda name, batch: answer(args.binary, batch, args.jobs),
                          agrees=lambda case, got: got["difference"] is None,
                          show=show)


if __name__ == "__main__":
    sys.exit(main())
