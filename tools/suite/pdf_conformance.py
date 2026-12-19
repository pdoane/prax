#!/usr/bin/env python3
"""Runs the pdf-conformance suite: the PDFs that the writer makes of documents, against veraPDF's validation of them
as PDF/UA-2 (ISO 14289-2, with the rules of ISO/TS 32005 that its profile holds) and as PDF/A-4 (ISO 19005-4).

The corpus is documents of every kind that Prax prints, each a file whose key is its path under its source:

- prax: the pages of suites/prax whose parts exercise structure: lists, pages, tables, forms, HTML's elements, MathML,
  and the workloads, which are whole documents.
- docs: the repository's own docs/*.md, as lib/markdown renders them. Each is titled by its first heading, and is
  served in English (--content-language), as a site's configuration gives the language of the pages that it serves:
  the docs declare no language of their own, since front matter that declared one would show on GitHub as a table at
  the top of each.
- prince: Prince's samples (the prince_samples checkout), each as captured with what it loads.
- wpt: the print tests of web-platform-tests' css/printing and css/css-page, the `-print.html` files.

pr_shell prints each document for archiving (--archival), as a user prints it, into the build's pdf-conformance
directory, and veraPDF validates every PDF once against each profile. A document is two cases, `<key>:ua2` and
`<key>:a4`, in the parts of its source and profile. A PDF/A-4 case passes if veraPDF finds the PDF compliant: every
archival PDF claims PDF/A-4. A PDF/UA-2 case passes if a PDF that claims PDF/UA-2 is compliant. The writer claims it
only for a document that gives what only its producer can (docs/draw.md): a PDF that does not claim it passes if every
rule that it fails is one of those (INPUT_RULES), since the writer did its part, and the scoreboard counts it apart. A
document that pr_shell cannot print fails both of its cases.

The scoreboard follows its table with each rule that a document fails, and the documents that fail it.

veraPDF runs live, as the suite's oracle, and not from recorded reports, as qpdf's readings are for pdf-objects: the
writer's output changes with every change to the engine, so a recorded report would describe PDFs that no longer
exist. It runs on Java, which the suite finds as `JAVA_HOME`, `java` on the PATH, macOS's java_home, or Homebrew's
OpenJDK give it. Without Java the suite says so and passes without running. Its installer, which `./dev.sh suite`
fetches (the verapdf checkout), installs veraPDF into third_party/verapdf/<version> on the first run.
"""

import concurrent.futures
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile

from tools.fetch import checkouts
from tools.suite import corpus

THIRD_PARTY = os.path.join(corpus.ROOT, "third_party")
HOME = os.path.join(THIRD_PARTY, "verapdf", checkouts.VERAPDF_VERSION)
OUT = os.path.join(corpus.BUILD, "pdf-conformance")

# The parts of suites/prax that the corpus takes.
PRAX_PARTS = ("css-lists", "css-page", "css-tables", "forms", "html-04-the-elements-of-html", "mathml-core",
              "workloads")

# The profiles, by the suffix of a case's key: veraPDF's flavour, and the name of the part.
PROFILES = (("ua2", "ua2", "PDF/UA-2"), ("a4", "4", "PDF/A-4"))

# The rules of PDF/UA-2 that only a document's producer can meet, which the writer meets when the document gives what
# they need, and claims PDF/UA-2 only then: the claim itself (5), the title (8.11.1 and 8.11.2), the language (8.4.4),
# the alternate text of figures (8.2.5.28.2), and a table's one caption at its start or its end (8.2.5.27, and ISO/TS
# 32005's Table 5).
INPUT_RULES = {"5-1", "8.4.4-1", "8.11.1-1", "8.11.2-1", "8.2.5.28.2-1", "8.2.5.27-1", "Table 5. Table-Caption-1"}

# The most processes of veraPDF that validate at once, each a Java with a heap of its own, and the seconds that one
# PDF may take of a process's deadline.
JAVAS = 6
VALIDATION_SECONDS = 20

# The claim of PDF/UA-2 in a PDF's metadata, which the writer does not compress.
CLAIM = b"<pdfuaid:part>2</pdfuaid:part>"


class Document:
    """A document of the corpus: its key, the file that pr_shell prints, the PDF that it prints it to, and the
    Content-Language that it is served with, if any."""

    def __init__(self, source, name, path, language=None):
        self.source = source
        self.key = source + "/" + name
        self.path = path
        self.pdf = os.path.join(OUT, self.key.replace("/", "__") + ".pdf")
        self.language = language


def documents():
    """Returns the documents of the corpus whose sources are here, by source, in order."""
    found = []
    prax = os.path.join(corpus.ROOT, "suites", "prax")
    for part in PRAX_PARTS:
        for path in sorted(glob.glob(os.path.join(prax, part, "*.html"))):
            found.append(Document("prax", os.path.relpath(path, prax), path))
    for path in sorted(glob.glob(os.path.join(corpus.ROOT, "docs", "*.md"))):
        found.append(Document("docs", os.path.basename(path), path, language="en"))
    captures = os.path.join(THIRD_PARTY, "prince-samples-capture")
    for directory, pages in sorted(checkouts.PRINCE_SAMPLES.items()):
        for page in pages:
            path = os.path.join(captures, directory, os.path.splitext(page)[0] + ".json")
            if os.path.exists(path):
                found.append(Document("prince", directory + "/" + page, path))
    wpt = os.path.join(THIRD_PARTY, "wpt")
    for part in ("css/printing", "css/css-page"):
        for path in sorted(glob.glob(os.path.join(wpt, part, "*-print.html"))):
            found.append(Document("wpt", os.path.relpath(path, wpt), path))
    return found


def java():
    """Returns the path of a Java that runs, or None: JAVA_HOME's, the PATH's, macOS's java_home's, or Homebrew's
    OpenJDK, which is keg-only and so on no PATH."""
    candidates = []
    if os.environ.get("JAVA_HOME"):
        candidates.append(os.path.join(os.environ["JAVA_HOME"], "bin", "java" + corpus.EXECUTABLE))
    candidates.append(shutil.which("java"))
    if sys.platform == "darwin":
        try:
            home = subprocess.run(["/usr/libexec/java_home"], capture_output=True, text=True)
            if home.returncode == 0:
                candidates.append(os.path.join(home.stdout.strip(), "bin", "java"))
        except OSError:
            pass
        candidates += ["/opt/homebrew/opt/openjdk/bin/java", "/usr/local/opt/openjdk/bin/java"]
    for candidate in candidates:
        # macOS's /usr/bin/java is a stub that fails when no Java is installed.
        if candidate and os.path.exists(candidate):
            try:
                if subprocess.run([candidate, "-version"], capture_output=True).returncode == 0:
                    return candidate
            except OSError:
                continue
    return None


def install(java_path):
    """Installs veraPDF from its installer into HOME, unless it is there, as one install for every worktree."""
    cli = os.path.join(HOME, "bin", "cli-%s.jar" % checkouts.VERAPDF_VERSION)
    if os.path.exists(cli):
        return
    with checkouts.locked("verapdf"):
        if os.path.exists(cli):
            return
        version = checkouts.VERAPDF_VERSION
        installer = os.path.join(THIRD_PARTY, "verapdf-installer", "verapdf-greenfield-" + version,
                                 "verapdf-izpack-installer-%s.jar" % version)
        print("installing veraPDF %s" % version, flush=True)
        with tempfile.TemporaryDirectory() as scratch:
            options = os.path.join(scratch, "install.properties")
            with open(options, "w") as f:
                f.write("INSTALL_PATH=%s\n" % HOME.replace("\\", "/"))
            subprocess.run([java_path, "-Djava.awt.headless=true", "-jar", installer, "-options", options], check=True,
                           stdout=subprocess.DEVNULL)


def render(binary, document):
    """Prints the document for archiving to its PDF, and returns the status of its cases: OK, or why it printed none."""
    if os.path.exists(document.pdf):
        os.remove(document.pdf)
    served = ["--content-language", document.language] if document.language else []
    try:
        done = subprocess.run([binary, "--timeout", "%d" % (30000 * corpus.SLOWDOWN), "--archival", *served, "--pdf",
                               document.pdf, "--html", document.path], capture_output=True,
                              timeout=120 * corpus.SLOWDOWN)
    except subprocess.TimeoutExpired:
        return "TIMEOUT"
    if done.returncode < 0 or done.returncode > 128:
        return "CRASH"
    return corpus.OK if done.returncode == 0 and os.path.exists(document.pdf) else "ERROR"


def validate_batch(java_path, flavour, pdfs):
    """Returns one veraPDF process's validation of each PDF of `pdfs` against the profile `flavour`, by path, as
    validate does. veraPDF runs as one process: its own --processes mode, which starts processes of its own, can stall
    with no output, and a process that takes longer than its deadline stops the run."""
    found = {}
    with tempfile.TemporaryDirectory() as scratch:
        listed = os.path.join(scratch, "files")
        os.makedirs(listed)
        # The PDFs are linked into one directory, which veraPDF reads whole, as a command line could not list them all.
        for i, pdf in enumerate(pdfs):
            os.symlink(pdf, os.path.join(listed, "%05d.pdf" % i))
        command = [java_path, "-classpath", os.path.join(HOME, "bin", "*"), "-Dfile.encoding=UTF8",
                   "-Dapp.home=" + HOME, "-Dbasedir=" + HOME, "--add-exports=java.base/sun.security.pkcs=ALL-UNNAMED",
                   "org.verapdf.apps.GreenfieldCliWrapper", "-f", flavour, "--format", "json",
                   "--maxfailuresdisplayed", "1", listed]
        deadline = (60 + VALIDATION_SECONDS * len(pdfs)) * corpus.SLOWDOWN
        try:
            done = subprocess.run(command, capture_output=True, stdin=subprocess.DEVNULL, timeout=deadline)
        except subprocess.TimeoutExpired:
            sys.exit("veraPDF took longer than %d s to validate %d PDFs as %s, from %s; the run stops"
                     % (deadline, len(pdfs), flavour, os.path.basename(pdfs[0])))
        try:
            report = json.loads(done.stdout.decode("utf-8", "replace"))
        except json.JSONDecodeError:
            sys.exit("veraPDF answered no report (exit %d): %s" % (done.returncode, done.stderr.decode()[-2000:]))
    reports = report["reports"] if "reports" in report else [report]
    for job in (job for each in reports for job in each["report"]["jobs"]):
        index = int(os.path.splitext(os.path.basename(job["itemDetails"]["name"]))[0])
        results = job.get("validationResult") or []
        if not results:
            found[pdfs[index]] = (False, [("veraPDF", 1, job.get("taskException", {}).get("exceptionMessage", ""))])
            continue
        rules = [("%s-%s" % (rule["clause"], rule["testNumber"]), rule["failedChecks"], rule["description"])
                 for result in results for rule in result["details"]["ruleSummaries"] if rule["failedChecks"]]
        found[pdfs[index]] = (all(result["compliant"] for result in results), sorted(rules))
    return found


def validate(java_path, flavour, pdfs, jobs):
    """Returns veraPDF's validation of each PDF of `pdfs` against the profile `flavour`, by path: whether it complies,
    and each rule that it fails, as (rule, failed checks, description). The PDFs are split among `jobs` processes of
    veraPDF, each of which starts a Java of its own, so that `jobs` is capped by JAVAS."""
    found = {}
    count = max(1, min(jobs, JAVAS, len(pdfs)))
    batches = [pdfs[i::count] for i in range(count)]
    with concurrent.futures.ThreadPoolExecutor(count) as pool:
        for each in pool.map(lambda batch: validate_batch(java_path, flavour, batch), batches):
            found.update(each)
    return found


def main():
    ap = corpus.arguments(corpus.binary("pr_shell"), None)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="how many documents print at once")
    args = ap.parse_args()
    found = documents()
    files = [(source, [corpus.Check(document.key + ":" + suffix, ()) for document in found
                       if document.source == source for suffix, _, _ in PROFILES])
             for source in dict.fromkeys(document.source for document in found)]
    if args.list:
        return corpus.listing(files)
    data = corpus.Data("pdf-conformance")
    java_path = java()
    if java_path is None:
        print("pdf-conformance: skipped, as veraPDF runs on Java and no Java is installed (JAVA_HOME, PATH, "
              "java_home, Homebrew's openjdk)")
        return 0
    corpus.require(args.binary, "pdf-conformance")
    install(java_path)
    chosen = [document for document in found
              if any(data.runs(document.key + ":" + suffix, args.match) for suffix, _, _ in PROFILES)]
    if not chosen:
        sys.exit("no cases matched %s" % corpus.described(args.match))
    os.makedirs(OUT, exist_ok=True)
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        statuses = dict(zip((d.key for d in chosen), pool.map(lambda d: render(args.binary, d), chosen)))
    printed = [document.pdf for document in chosen if statuses[document.key] == corpus.OK]
    validations = {suffix: validate(java_path, flavour, printed, args.jobs) for suffix, flavour, _ in PROFILES}
    keys = {case.key for _, cases in files for case in cases}
    results = corpus.Results(args, data, keys=keys, width=min(max(len(key) for key in keys), 70))
    results.left = sum(1 for key in keys if corpus.selected(key, args.match) and not data.runs(key, args.match))
    failures = {}               # by (profile, rule): the documents that fail it
    unclaimed = 0
    for suffix, _, profile in PROFILES:
        for document in chosen:
            key = document.key + ":" + suffix
            if not data.runs(key, args.match):
                continue
            part = "%s %s" % (document.source, profile)
            status = statuses[document.key]
            if status != corpus.OK:
                results.case(key, 0, status=status, part=part)
                continue
            compliant, rules = validations[suffix].get(document.pdf, (False, [("veraPDF", 1, "no report")]))
            for rule, _, _ in rules:
                failures.setdefault((profile, rule), []).append(document.key)
            if suffix == "ua2":
                with open(document.pdf, "rb") as f:
                    claimed = CLAIM in f.read()
                if not claimed:
                    unclaimed += 1
                    compliant = all(rule in INPUT_RULES for rule, _, _ in rules)
            results.case(key, int(compliant), part=part,
                         lines=["%s (%d): %s" % (rule, count, description[:200]) for rule, count, description in rules
                                if not compliant],
                         detail=", ".join(rule for rule, _, _ in rules) if not compliant else "")
    notes = ["Of the %d documents validated as PDF/UA-2, %d claim it, and %d do not, as they lack what only their"
             % (sum(1 for d in chosen if statuses[d.key] == corpus.OK), sum(1 for d in chosen if statuses[d.key] ==
                corpus.OK) - unclaimed, unclaimed),
             "producer gives: a title, a language, alternate text for figures, or one caption for a table."]
    if failures:
        notes += ["", "The rules that the documents fail, with how many fail each, and the first of them:", ""]
        notes += ["- %s %s (%d): %s%s" % (profile, rule, len(keys_), ", ".join(sorted(keys_)[:3]),
                                          ", ..." if len(keys_) > 3 else "")
                  for (profile, rule), keys_ in sorted(failures.items())]
    return results.finish(notes=notes)


if __name__ == "__main__":
    sys.exit(main())
