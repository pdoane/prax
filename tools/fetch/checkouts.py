"""The checkouts under third_party, each pinned, and fetching them.

Every corpus that a suite reads is pinned, because an ERRATA entry names a case by its index in the corpus. A corpus
that moved on its own would leave those entries pointing at other cases while the run still looked green. Moving to a
newer commit means editing the commit here and reading the suite numbers again, which is a deliberate act.

    git ls-remote <url> HEAD    the commit to move a pin to

The clones are sparse and hold no blobs that were not requested, because these are large repositories and the engine
reads one directory of each. A checkout fetches only what it lacks, and a file whose source moves, as a version or a
commit names it, is fetched again.
"""

import concurrent.futures
import contextlib
import hashlib
import json
import os
import re
import shutil
import stat
import tarfile
import tempfile
import urllib.request
import zipfile

from tools import dev
from tools.gen import unicode_version

THIRD_PARTY = os.path.join(dev.ROOT, "third_party")
# The locks of the checkouts, which every worktree shares through third_party (locked).
LOCKS = os.path.join(THIRD_PARTY, ".locks")


class Git:
    """A clone of `url` at `commit` in `directory`, of the `paths` named, or whole if there are none."""

    def __init__(self, directory, url, commit, *paths):
        self.directory = directory
        self.url = url
        self.commit = commit
        self.paths = paths

    def fetch(self):
        directory = os.path.join(THIRD_PARTY, self.directory)
        git = ["git", "-C", directory]
        if not os.path.isdir(os.path.join(directory, ".git")):
            dev.run(["git", "init", "-q", directory])
            dev.run(git + ["remote", "add", "origin", self.url])
            if self.paths:
                dev.run(git + ["config", "extensions.partialClone", "origin"])
                dev.run(git + ["sparse-checkout", "init", "--cone"])
        if self.paths:
            # Setting the patterns writes the checkout's files under a lock, which every worktree shares through
            # third_party, so a checkout that already has them is left alone.
            listed = dev.output(git + ["sparse-checkout", "list"], check=False) or ""
            if sorted(listed.split("\n")) != sorted(self.paths):
                dev.run(git + ["sparse-checkout", "set", *self.paths])
        elif dev.output(git + ["config", "core.sparseCheckout"], check=False) == "true":
            # A checkout that a sparse clone made becomes whole.
            dev.run(git + ["sparse-checkout", "disable"])
        if dev.output(git + ["rev-parse", "HEAD"], check=False) != self.commit:
            print("fetching %s at %s" % (self.directory, self.commit), flush=True)
            dev.run(git + ["fetch", "-q", "--depth", "1"] + (["--filter=blob:none"] if self.paths else [])
                    + ["origin", self.commit])
            dev.run(git + ["checkout", "-q", "-f", "--detach", "FETCH_HEAD"])


class Files:
    """Files fetched into `directory`, by name and URL. With a `stamp`, the files are what that version or commit
    names, and are fetched again when it changes. With `digests`, by name, a file is pinned to the SHA-256 that names
    it, which pins a source that has no versions. A fetch that brings anything else fails."""

    def __init__(self, directory, files, stamp=None, digests=None):
        self.directory = directory
        self.files = files
        self.stamp = stamp
        self.digests = digests or {}

    def fetch(self):
        directory = os.path.join(THIRD_PARTY, self.directory)
        os.makedirs(directory, exist_ok=True)
        stamp_file = os.path.join(directory, self.stamp[0]) if self.stamp else None
        if stamp_file:
            try:
                with open(stamp_file) as f:
                    current = f.read().strip()
            except FileNotFoundError:
                current = None
            if current != self.stamp[1]:
                for name, _ in self.files:
                    path = os.path.join(directory, name)
                    if os.path.exists(path):
                        os.remove(path)
        for name, url in self.files:
            path = os.path.join(directory, name)
            if not os.path.exists(path):
                print("fetching %s/%s" % (self.directory, name), flush=True)
                download(url, path, self.digests.get(name))
        if stamp_file:
            with open(stamp_file, "w") as f:
                f.write(self.stamp[1] + "\n")


class Encodes:
    """Videos that ffmpeg encodes into `directory`, each by its name from the arguments that make it: its input, a file
    under third_party (`{third_party}` in an argument) or a URL that ffmpeg reads the part of that it needs, and the
    encoder's. The videos encode in order, so one may read another. Their recipe is stamped, and a change to it encodes
    them all again; a newer ffmpeg alone does not. A machine without ffmpeg, or whose ffmpeg lacks an encoder that the
    recipe names, fails the fetch."""

    def __init__(self, directory, videos):
        self.directory = directory
        self.videos = videos

    def fetch(self):
        directory = os.path.join(THIRD_PARTY, self.directory)
        os.makedirs(directory, exist_ok=True)
        recipe = hashlib.sha256(repr(self.videos).encode()).hexdigest()
        stamp_file = os.path.join(directory, "recipe")
        try:
            with open(stamp_file) as f:
                current = f.read().strip()
        except FileNotFoundError:
            current = None
        if current != recipe:
            for name, _ in self.videos:
                path = os.path.join(directory, name)
                if os.path.exists(path):
                    os.remove(path)
        ffmpeg = shutil.which("ffmpeg")
        for name, args in self.videos:
            path = os.path.join(directory, name)
            if os.path.exists(path):
                continue
            if ffmpeg is None:
                dev.fail("encoding %s/%s needs ffmpeg on the PATH" % (self.directory, name))
            print("encoding %s/%s" % (self.directory, name), flush=True)
            # A failed encode leaves nothing.
            handle, temporary = tempfile.mkstemp(dir=directory, suffix=os.path.splitext(name)[1])
            os.close(handle)
            command = [ffmpeg, "-v", "error", "-y"] + [arg.format(third_party=THIRD_PARTY) for arg in args]
            # SVT-AV1 prints its configuration to the console unless its log level is that of errors.
            if dev.run(command + [temporary], env={"SVT_LOG": "1"}, check=False) != 0:
                os.remove(temporary)
                dev.fail("ffmpeg could not encode %s/%s: it needs libx265, libsvtav1 and libvpx" %
                         (self.directory, name))
            os.replace(temporary, path)
        with open(stamp_file, "w") as f:
            f.write(recipe + "\n")


class Captures:
    """The pages of a checkout, each a path under `checkout`, captured into `directory` by tools/pages/pages.py with
    what they load from other origins, so that they load the same on every run and without the network. A capture is
    made once, and again only when the `stamp` changes, since what a server answers can change while the pin does
    not."""

    def __init__(self, directory, checkout, pages, stamp):
        self.directory = directory
        self.checkout = checkout
        self.pages = pages
        self.stamp = stamp

    def fetch(self):
        directory = os.path.join(THIRD_PARTY, self.directory)
        stamp_file = os.path.join(directory, self.stamp[0])
        try:
            with open(stamp_file) as f:
                current = f.read().strip()
        except FileNotFoundError:
            current = None
        if current != self.stamp[1]:
            shutil.rmtree(directory, ignore_errors=True)
            os.makedirs(directory)
            with open(stamp_file, "w") as f:
                f.write(self.stamp[1] + "\n")
        missing = [page for page in self.pages
                   if not os.path.exists(os.path.join(directory, os.path.splitext(page)[0] + ".json"))]
        if missing:
            print("capturing %d pages of %s" % (len(missing), self.checkout), flush=True)
            dev.python("tools.pages.pages", "local", os.path.join(THIRD_PARTY, self.checkout), directory, *missing)


class Archive:
    """The `names` of a ZIP archive at `url`, whose digest is `digest` (downloaded), extracted into `directory`, or
    every file of the archive at its path if `names` is None, which a gzipped tar archive (.tar.gz) may be too. The
    archive is fetched only while a file is missing, and kept nowhere. A whole archive's extraction is stamped with its
    digest, which says that every file is there."""

    def __init__(self, directory, url, digest, names=None):
        self.directory = directory
        self.url = url
        self.digest = digest
        self.names = names

    def fetch(self):
        directory = os.path.join(THIRD_PARTY, self.directory)
        stamp = os.path.join(directory, "archive.digest")
        if self.names is None:
            if os.path.exists(stamp) and open(stamp).read().strip() == self.digest:
                return
        elif all(os.path.exists(os.path.join(directory, name)) for name in self.names):
            return
        print("fetching %s" % self.directory, flush=True)
        os.makedirs(directory, exist_ok=True)
        archive = os.path.join(directory, "archive")
        download(self.url, archive, self.digest)
        try:
            if self.names is None and self.url.endswith(".tar.gz"):
                with tarfile.open(archive, "r:gz") as files:
                    files.extractall(directory, filter="data")
                self.stamp(stamp)
                return
            with zipfile.ZipFile(archive) as files:
                if self.names is None:
                    extract(files, directory)
                    self.stamp(stamp)
                    return
                for name in self.names:
                    with files.open(name) as source, open(os.path.join(directory, name), "wb") as out:
                        shutil.copyfileobj(source, out)
        finally:
            os.remove(archive)

    def stamp(self, path):
        """Writes the stamp of a whole archive's extraction to `path`."""
        with open(path, "w") as out:
            out.write(self.digest + "\n")


class Links:
    """The files that a checkout names by URL instead of holding them: each `<name>.link` file in `links`, a directory
    under third_party, holds the URL of the file `<name>`, which is fetched into `directory`. Their servers have no
    versions, so each file is pinned by its SHA-256 in `pins`, a file beside this one whose lines are `<digest> <name>`,
    and only the files that it lists are fetched. `md5s()` returns the MD5 that the checkout records for each file, by
    name, which says what bytes its tests were written against. Pinning (`pin`) keeps each file that is fetched whole
    with that MD5, and leaves out each that its server no longer serves, or serves changed."""

    def __init__(self, directory, links, pins, md5s):
        self.directory = directory
        self.links = links
        self.pins = pins
        self.md5s = md5s

    def urls(self):
        """Returns the URL of each file that the checkout names, by name."""
        links = os.path.join(THIRD_PARTY, self.links)
        out = {}
        for entry in sorted(os.listdir(links)):
            if entry.endswith(".link"):
                with open(os.path.join(links, entry), encoding="utf-8") as f:
                    out[entry[:-len(".link")]] = archived_original(f.read().strip())
        return out

    def pinned(self):
        """Returns the SHA-256 of each pinned file, by name."""
        with open(os.path.join(os.path.dirname(__file__), self.pins), encoding="utf-8") as f:
            return dict(reversed(line.split(None, 1)) for line in f.read().splitlines() if line)

    def fetch(self):
        directory = os.path.join(THIRD_PARTY, self.directory)
        urls = self.urls()
        missing = [(name, digest) for name, digest in sorted(self.pinned().items())
                   if not os.path.exists(os.path.join(directory, name))]
        if not missing:
            return
        print("fetching %d files of %s" % (len(missing), self.directory), flush=True)

        def fetch(entry):
            name, digest = entry
            download(urls[name], os.path.join(directory, name), digest)

        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            for _ in pool.map(fetch, missing):
                pass

    def pin(self):
        directory = os.path.join(THIRD_PARTY, self.directory)
        md5s = self.md5s()
        urls = self.urls()
        print("pinning %d files of %s" % (len(urls), self.directory), flush=True)

        def pinned(name):
            path = os.path.join(directory, name)
            if not os.path.exists(path):
                try:
                    downloaded(urls[name], path, timeout=120)
                except Exception as error:
                    return name, None, "cannot fetch %s: %s" % (urls[name], error)
            with open(path, "rb") as f:
                data = f.read()
            if hashlib.md5(data).hexdigest() != md5s.get(name):
                os.remove(path)
                return name, None, "its MD5 is not the %s that the checkout records" % md5s.get(name)
            return name, hashlib.sha256(data).hexdigest(), None

        lines = []
        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            for name, digest, problem in pool.map(pinned, sorted(urls)):
                if digest:
                    lines.append("%s %s\n" % (digest, name))
                else:
                    print("left out %s: %s" % (name, problem), flush=True)
        with open(os.path.join(os.path.dirname(__file__), self.pins), "w", encoding="utf-8") as f:
            f.writelines(lines)
        print("pinned %d of %d files" % (len(lines), len(urls)), flush=True)


# A capture of the Wayback Machine, whose address serves the capture inside a page of the archive's own.
WAYBACK = re.compile(r"^(https?://web\.archive\.org/web/\d+)(/https?://.+)$")


def archived_original(url):
    """Returns the address of what `url` names as it was served: for a capture of the Wayback Machine, the address
    that serves the captured bytes alone, which `if_` after its timestamp asks for."""
    match = WAYBACK.match(url)
    return match.group(1) + "if_" + match.group(2) if match else url


class Pages:
    """The real pages that the benchmarks read, captured by tools/pages/pages.py."""

    def fetch(self, *args):
        os.makedirs(os.path.join(THIRD_PARTY, "pages"), exist_ok=True)
        dev.python("tools.pages.pages", "roll", *args)


# The User-Agent that a download sends: the engine's own (kPrFetchDefaultUserAgent in lib/fetch), as Prax's browser
# sends it, rather than the one urllib sends.
USER_AGENT = "Mozilla/5.0 (compatible; Prax)"


def extract(files, directory):
    """Extracts every file of a ZIP archive into `directory`, with the permissions and the symbolic links that the
    archive records, which ZipFile.extractall leaves out."""
    for entry in files.infolist():
        mode = entry.external_attr >> 16
        path = files.extract(entry, directory)
        if stat.S_ISLNK(mode) and not dev.WINDOWS:
            os.remove(path)
            os.symlink(files.read(entry).decode(), path)
        elif mode & 0o111 and not entry.is_dir():
            os.chmod(path, 0o755)


def downloaded(url, path, digest=None, timeout=None):
    """Writes what `url` holds to `path`, through a temporary file, so that a failed download leaves nothing, or raises
    why it cannot. With a `digest`, what it holds must have that SHA-256, or that SHA-1 where its publisher gives no
    other. A `timeout`, in seconds, bounds each wait on the server."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    handle, temporary = tempfile.mkstemp(dir=os.path.dirname(path))
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    try:
        with os.fdopen(handle, "wb") as out, urllib.request.urlopen(request, timeout=timeout) as response:
            shutil.copyfileobj(response, out)
        if digest is not None:
            with open(temporary, "rb") as f:
                got = hashlib.file_digest(f, "sha1" if len(digest) == 40 else "sha256").hexdigest()
            if got != digest:
                raise ValueError("its digest is %s, not the pinned %s" % (got, digest))
        os.replace(temporary, path)
    except BaseException:
        os.remove(temporary)
        raise


def download(url, path, digest=None):
    """Writes what `url` holds to `path`, as `downloaded` does, or fails saying why it cannot."""
    try:
        downloaded(url, path, digest)
    except Exception as error:
        dev.fail("cannot fetch %s: %s" % (url, error))


# ----------------------------------------------------------------------------------------------------------------------
# The pins

# The HarfBuzz release whose test fonts the font corpus takes.
HARFBUZZ_TAG = "14.5.0"
NOTO_EMOJI_TAG = "v2.047"
WEBREF_COMMIT = "5216c7c2066f47b7f80c9620e56827f20d4c8283"
WPT_COMMIT = "269bca0dd35c303639f3c9cf1d8bcb3d911bdb60"
CSSPARSER_COMMIT = "d128a90e1203fc4afb959420d6dc5e24f77a3191"
HTML5LIB_COMMIT = "224991ec10db04f056a89eed8b0bd8695fd2950e"
GO_COMMIT = "78b766c92fc97802f8e2d62adf213c8a0baa6092"
RE2_COMMIT = "2da0056814cf180480a19f5cf811e7e1c054bf6d"
RESVG_COMMIT = "5bdbae64eefadc4bf0caa56dcf91702037929086"
GOOGLE_FONTS_COMMIT = "23e54b51ddffbc7713c583748e3bd86f62b1fa4a"
COLOR_FONTS_COMMIT = "0046ea4c3b69e9fbbe464c2594816894e3aa5e4b"
# The CSS Working Group's drafts: the color profile that their CMYK examples are computed with, and the sources that
# generators read.
CSSWG_DRAFTS_COMMIT = "3110cd02e77fa9e3869e433e1d40f615b6e611e4"
# Each Lottie player's version, and the commit of its own tests, which are a suite's corpus: one revision for both.
# lottie-web's commit is its version's, and Skia's is the one that released CanvasKit's version.
LOTTIE_WEB_VERSION = "5.13.0"
LOTTIE_WEB_COMMIT = "bede03d25d232826e0c9dca1733d542d8a7754fb"
CANVASKIT_VERSION = "0.42.0"
SKIA_COMMIT = "66108990f8f6edbfe9650d7023b5cf1154d71910"
LOTTIE_IOS_COMMIT = "b20173c0b6cf47d6159ea00e9584de5e0133da77"
RLOTTIE_COMMIT = "683bbaa39dd0d366cf6b4bc300b4dfbee677ea6b"
DOTLOTTIE_WEB_VERSION = "0.80.0"
LOTTIE_SPEC_COMMIT = "4b55957472f8718e34e9c1298f0e8f021b6c597f"
# The Encoding Standard's repository, whose encodings and indexes the charset generator reads.
ENCODING_COMMIT = "be17ac5c49881336538acfc7b40dba3c8009144b"
# The Public Suffix List's repository, whose list the URL generator reads.
PUBLIC_SUFFIX_COMMIT = "3db7776283b0874634fea8b01168f785360d64f2"
# MathML Core's repository, whose tables the MathML generator reads.
MATHML_CORE_COMMIT = "66256baa0e7125171ff16b3831acfba3c43179c7"
# Unicode CLDR, release 49, whose data the locale and Intl generators read.
CLDR_COMMIT = "96e54b273d2da4ec6fbad350ba19ff23fa24a588"
# Microsoft's font tools, whose additions to the Unicode data the shaping generator reads.
FONT_TOOLS_COMMIT = "d06068439ff23fff99bfd058a5ab44a43183ecd9"
# The IANA Time Zone Database, release 2026f, whose zones the time zone generator reads.
TZDB_COMMIT = "a6cb1a1cebcc96269a02b25323c1a9424e3349a8"
# hyph-utf8 as CTAN released it on 2024-12-31 (tag CTAN-2024.12.31), whose patterns the hyphenation generator reads.
HYPH_UTF8_COMMIT = "29e003ea905f6740a0d66e114db9f60b26d07516"
# libhyphen (hunspell/hyphen), whose tests of its hyphenation dictionaries are the corpus of the hyphen suite.
LIBHYPHEN_COMMIT = "c281a3334362f78a1a6a85561807a63856afa1ae"
# HarfBuzz 14.5.0, the release that the build compiles (cmake/dependencies.cmake), whose shaping tests are the corpus of
# the harfbuzz suite.
HARFBUZZ_COMMIT = "863d3f7787c6df18d20e4535c5906bf3eb803bd5"
# tc39/test262, whose tests of ECMA-262 and ECMA-402 are the corpus of the test262 suite.
TEST262_COMMIT = "ebf6ae620a0f292b4845cd4099cb9096735e64ae"
# CommonMark 0.31.2, and cmark-gfm 0.29.0.gfm.13: the corpora of the Markdown suites, and the implementation that
# lib/markdown is compared with.
COMMONMARK_SPEC_COMMIT = "9103e341a973013013bb1a80e13567007c5cef6f"
CMARK_GFM_COMMIT = "587a12bb54d95ac37241377e6ddc93ea0e45439b"
PRINCE_SAMPLES_COMMIT = "ebf33b86eaacff2df6acd2e3babcba11dd875b82"
# The Khronos glTF sample assets at a commit, from which the incremental example takes two screenshots.
GLTF_SAMPLE_ASSETS = ("https://raw.githubusercontent.com/KhronosGroup/glTF-Sample-Assets/"
                      "8f492390ddc7a2ae221a1369ef560589cf8c70fb/")
# The licensed directories of prince-samples, each with the documents of it that Prince prints and the viewer lists.
PRINCE_SAMPLES = {
    "campaign": ("letter.html",),
    "catalogue": ("PrinceCatalogue.html", "Cover.html"),
    "digte": ("digte.html",),
    "flyer": ("flyer.html",),
    "invoice-colorful": ("invoicesample.html",),
    "invoice-plain": ("index.html",),
    "letter": ("letter.html",),
    "magic6": ("magic.xhtml",),
    "magic8": ("index.html",),
    "malthus": ("essay.html",),
    "textbook": ("somatosensory.html",),
    "twist": ("oliver-twist.html",),
    "usenix": ("example.html",),
    "webarch": ("webarch.html",),
    "winelist": ("winelist.html",),
}
# Thomas E. Dickey's esctest2, the maintained fork of George Nachman's esctest. Its tests send escape sequences to a
# terminal and read the screen back through the terminal's reports.
ESCTEST2_COMMIT = "2798f12149a19c3295e9b4853ab2da4b2eff1b2b"
# The AV1 Bitstream & Decoding Process Specification's source, whose sections lib/av1 implements and whose tables, as
# the default CDFs, its generator reads.
AV1_SPEC_COMMIT = "5e04f3f75e73a5898d7616c47c52f032144b8f80"
# Fred Wang's MathFonts, which holds math fonts as web fonts and Mozilla's MathML torture test, whose formulas stand
# beside images of TeX's setting of them. The commit is of the site's branch (gh-pages), which holds the built fonts.
# The OpenEXR project's test images: every layout, channel type and compression of the file format, and invalid and
# truncated files, which the exr suite decodes with lib/image and with OpenEXR.
OPENEXR_IMAGES_COMMIT = "e38ffb0790f62f05a6f083a6fa4cac150b3b7452"
# SerenityOS's JBIG2 test files (BSD-2-Clause, as the repository's LICENSE says): one image coded with each kind of
# segment, coding and option of T.88, which all decode to the BMP beside them, and the example data stream of T.88's
# Annex H. The jbig2 suite decodes them with lib/jbig2.
SERENITY_COMMIT = "cccdc526da7e8a5d2bd3430a8bf97b42d855e5f6"
# The OpenJPEG project's test data: the conformance codestreams and files of ITU-T T.803 | ISO/IEC 15444-4, and the
# images that they decode to, which the jpeg2000 suite compares with lib/jpeg2000's. The files are not under a free
# license: input/conformance/COPYRIGHT grants their use for JPEG 2000 conformance, and no other, and asks that the
# notice go with them. The suite fetches them for that use, and nothing of them is in this repository.
OPENJPEG_DATA_COMMIT = "39524bd3a601d90ed8e0177559400d23945f96a9"
# Jason Summers's BMP Suite: BMP files of each header version, depth, compression and color space, in the good, the
# questionable and the bad directories, and a PNG of each file's picture, which the bmpsuite suite decodes with
# lib/image. The release archive holds the files that the suite's generator writes, and its digest pins it.
BMPSUITE_DIGEST = "f1b1f18c4f310b76bf317378e64f25b84f875a3d0976fab33ff10befdb35d13f"
# Pillow's test images, of which the pillow suite reads the Targa and DDS files and the PNG beside each that holds its
# pixels.
PILLOW_COMMIT = "4728e8ab35421715499c829a46a0fea93ce33c5f"
# The QOI reference images: each image as QOI and as PNG, which the bmpsuite suite decodes with lib/image.
QOI_TEST_IMAGES_DIGEST = "bd557fb208222478d9eefcae59fb473d10e047fd7a8885fcff48861f86599165"
# The AVIF specification's test files (AOMediaCodec/av1-avif): images of each profile, bit depth, subsampling, alpha,
# grid and transform, from several encoders, which the av1 suite decodes with lib/av1 and with dav1d.
AV1_AVIF_COMMIT = "bf4c18d1f3971069b75e87d6ee469790589f4f09"
# libavif's test images, which the av1 suite decodes as it does the specification's.
LIBAVIF_COMMIT = "117993187dd24c6ba9cc59c95d1a0467ca0611ae"
# The libaom commit whose test/test_vectors.cc lists the AV1 test vectors that the av1 suite reads. Each vector is an
# IVF file, and the .md5 beside it holds the MD5 of each frame's decoded planes.
AOM_COMMIT = "b141d9c45db236335351c8a4b2a14b3ade27c937"
# The AV1 test vectors that code still pictures or exercise the tools of intra frames: every frame of the all-intra and
# the intra block copy vectors, and the first frame, a key frame, of the vectors of each quantizer, each frame size
# about the edges of a superblock, film grain and monochrome.
AOM_TEST_VECTORS = (
    ["av1-1-b8-02-allintra.ivf", "av1-1-b8-16-intra_only-intrabc-extreme-dv.ivf"]
    + ["av1-1-b%d-00-quantizer-%02d.ivf" % (depth, index) for depth in (8, 10) for index in range(64)]
    + ["av1-1-b8-01-size-%dx%d.ivf" % (width, height) for sizes in ((16, 18, 32, 34, 64, 66),
                                                                   (196, 198, 200, 202, 208, 210, 224, 226))
       for width in sizes for height in sizes]
    + ["av1-1-b%d-23-film_grain-50.ivf" % depth for depth in (8, 10)]
    + ["av1-1-b%d-24-monochrome.ivf" % depth for depth in (8, 10)])
# The files of the Silesia corpus.
SILESIA_FILES = ("dickens", "mozilla", "mr", "nci", "ooffice", "osdb", "reymont", "samba", "sao", "webster", "xml",
                 "x-ray")
# Fred Wang's MathFonts, which holds math fonts as web fonts and Mozilla's MathML torture test, whose formulas stand
# beside images of TeX's setting of them. The commit is of the site's branch (gh-pages), which holds the built fonts.
MATHFONTS_COMMIT = "9182b146cb64ac1a5e9cb92a09cd79612ca95d1c"
# The corpora of the pdf-objects suite, whose objects lib/pdf reads beside qpdf's reading of them: qpdf's own test
# files, damaged ones among them; pdf.js's test files, with the files that it names by URL; and the veraPDF corpus of
# PDF/A and PDF/UA files.
QPDF_COMMIT = "ef1d5e746fff340928cbc8ee4dffe82074abbbc7"
PDFJS_COMMIT = "93350465316c0a183223700a5ca484596fb61cd1"
VERAPDF_CORPUS_COMMIT = "bb75f4f0073d9350dfd058c0162a367e6fadf25e"
# veraPDF's greenfield release, the PDF Association's validator of PDF/A and PDF/UA, which the pdf-conformance suite
# runs over the PDFs that the writer makes (tools/suite/pdf_conformance.py). It is dual-licensed under GPLv3+ and
# MPLv2+, and is a tool that the suite runs, not code that Prax builds or ships. Its installer installs it on first use,
# which needs Java.
VERAPDF_VERSION = "1.30.4"
VERAPDF_DIGEST = "04415ef3f149526a3048b9889723e81320ddf013bd891bcc7f0f297f3eadcc23"
# PDFium's pixel tests, which the pdfium suite renders against PDFium's own renders of them.
PDFIUM_COMMIT = "f9921f2b7843b19d227a0eb829390f74773f9dfd"
# The Arlington PDF Model, whose TSV files the PDF generator reads.
ARLINGTON_COMMIT = "cdc485e4238c55bbd6204f6fda31997245d54b71"
# The Adobe Glyph List and the list of ITC Zapf Dingbats (BSD-3-Clause), whose names the font generator maps to code
# points.
AGL_COMMIT = "4036a9ca80a62f64f9de4f7321a9a045ad0ecfd6"
# The release of the Vulkan registry whose extensions the Vulkan generator reads.
VULKAN_VERSION = "1.4.366"
# Adobe's archive of the AFM files of the standard 14 fonts, with the notice under which Adobe licenses them for any use
# (MustRead.html), for the PDF fonts generator. The archive has no versions, so its digest pins it.
CORE14_AFM_URL = "https://download.macromedia.com/pub/developer/opentype/tech-notes/Core14_AFMs.zip"
CORE14_AFM_DIGEST = "8c892c3c49553cfd2d2a27c4495b4bb12e2875115be7fd127ed3876df19d8654"

# adobe-type-tools/cmap-resources (BSD-3-Clause): the predefined CMaps of the CJK character collections, from which the
# PDF CMaps generator takes those that ISO 32000-2 predefines (Table 116). The directories are of the newest
# supplement of each collection.
CMAP_RESOURCES_COMMIT = "f5cf3bca7fdfeaceb77aa82847e974f2306c20b4"
CMAP_RESOURCES = ("Adobe-CNS1-7/CMap", "Adobe-GB1-6/CMap", "Adobe-Japan1-7/CMap", "Adobe-Korea1-2/CMap")
# adobe-type-tools/mapping-resources-pdf (BSD-3-Clause): the CMaps from the CIDs of each CJK character collection to
# Unicode (Adobe-Japan1-UCS2 and the others), which give a character its text when its font has no ToUnicode (ISO
# 32000-2, 9.10.2), for the PDF CMaps generator.
MAPPING_RESOURCES_PDF_COMMIT = "2dd5e53fb74a01718b9dfd448a0d1cce6fff2aa5"

OFL = "https://raw.githubusercontent.com/google/fonts/%s/ofl/" % GOOGLE_FONTS_COMMIT
COLOR = "https://raw.githubusercontent.com/googlefonts/color-fonts/%s/fonts/" % COLOR_FONTS_COMMIT
WPT_RAW = "https://raw.githubusercontent.com/web-platform-tests/wpt/%s/" % WPT_COMMIT
NPM = "https://cdn.jsdelivr.net/npm/"


def web_features_version():
    """The web-features version that tools/suite/wpt/web_features.txt rules on and states."""
    with open(os.path.join(dev.ROOT, "tools", "suite", "wpt", "web_features.txt"), encoding="utf-8") as f:
        for line in f:
            if line.startswith("# web-features "):
                return line[len("# web-features "):].strip()
    dev.fail("tools/suite/wpt/web_features.txt states no web-features version")


MATH_TEST_FONTS = (
    "axisheight5000-verticalarrow14000",
    "fraction-axisheight7000-rulethickness1000",
    "fraction-denominatordisplaystylegapmin5000-rulethickness1000",
    "fraction-denominatordisplaystyleshiftdown6000-axisheight1000-rulethickness1000",
    "fraction-denominatorgapmin4000-rulethickness1000",
    "fraction-denominatorshiftdown3000-axisheight1000-rulethickness1000",
    "fraction-numeratordisplaystylegapmin8000-rulethickness1000",
    "fraction-numeratordisplaystyleshiftup2000-axisheight1000-rulethickness1000",
    "fraction-numeratorgapmin9000-rulethickness1000",
    "fraction-numeratorshiftup11000-axisheight1000-rulethickness1000",
    "fraction-rulethickness10000",
    "largeop-displayoperatorminheight2000-2AFF-italiccorrection3000",
    "largeop-displayoperatorminheight5000",
    "limits-lowerlimitbaselinedropmin3000",
    "limits-lowerlimitgapmin11000",
    "limits-upperlimitbaselinerisemin5000",
    "limits-upperlimitgapmin7000",
    "operators",
    "radical-degreebottomraisepercent25-rulethickness1000",
    "radical-displaystyleverticalgap7000-rulethickness1000",
    "radical-extraascender3000-rulethickness1000",
    "radical-kernafterdegreeminus5000-rulethickness1000",
    "radical-kernbeforedegree4000-rulethickness1000",
    "radical-rtlm",
    "radical-rulethickness8000",
    "radical-verticalgap6000-rulethickness1000",
    "scriptpercentscaledown0-scriptscriptpercentscaledown40",
    "scriptpercentscaledown80-scriptscriptpercentscaledown0",
    "scriptpercentscaledown80-scriptscriptpercentscaledown40",
    "scripts-spaceafterscript3000",
    "scripts-subscriptbaselinedropmin9000",
    "scripts-subscriptshiftdown6000",
    "scripts-subscripttopmax4000",
    "scripts-subsuperscriptgapmin11000",
    "scripts-subsuperscriptgapmin11000-superscriptbottommaxwithsubscript3000",
    "scripts-superscriptbaselinedropmax10000",
    "scripts-superscriptbottommin8000",
    "scripts-superscriptshiftup7000",
    "scripts-superscriptshiftupcramped5000",
    "stack-bottomdisplaystyleshiftdown5000-axisheight1000",
    "stack-bottomshiftdown6000-axisheight1000",
    "stack-displaystylegapmin4000",
    "stack-gapmin8000",
    "stack-topdisplaystyleshiftup3000-axisheight1000",
    "stack-topshiftup9000-axisheight1000",
    "stretchstack-bottomshiftdown3000",
    "stretchstack-gapabovemin7000",
    "stretchstack-gapbelowmin11000",
    "stretchstack-topshiftup5000",
    "stretchy",
    "stretchy-text-direction-asymetrical",
    "underover-accentbaseheight4000-overbarextraascender3000",
    "underover-accentbaseheight4000-overbarverticalgap11000",
    "underover-accentbaseheight4000-underbarextradescender5000",
    "underover-accentbaseheight4000-underbarverticalgap7000",
)


# The videos of the examples (examples/video, examples/incremental), whose sources and licenses tools/fetch/NOTICES.md
# names. The sources are a ginger cat on a side table (public domain), Blender's trailer of Sintel, and a shot of
# Blender's Cosmos Laundromat from its HDR master, which Netflix's open content keeps for AOM's tests: 163 frames of
# 4096 by 2160 in JPEG 2000, 12 bits of RGB in PQ and P3-D65. ffmpeg encodes the trailer in every format that the
# decoders take, at 8 and 10 bits, and the shot in each at 10 bits, as Y'CbCr of BT.2020's matrix, tagged as the PQ of
# P3-D65 that it is. Each format's file names its codec and depth: sintel-hevc10.mp4, cosmos-av1.mp4.
SINTEL_TRAILER = "https://download.blender.org/durian/trailer/sintel_trailer-1080p.mp4"
COSMOS_HDR = "https://s3.amazonaws.com/download.opencontent.netflix.com/aom_test_materials/HDR/cosmos/12916-13078.zip"
SDR_TAGS = "setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709"
PQ_YCBCR = ("scale=1920:-2:out_color_matrix=bt2020:out_range=tv,format=yuv420p10le,"
            "setparams=color_primaries=smpte432:color_trc=smpte2084:colorspace=bt2020nc")
# The encoders of each format, by the name that its files take, at 8 bits; the 10-bit encodes add their pixel format.
VIDEO_ENCODERS = {
    "hevc": ["-c:v", "libx265", "-preset", "fast", "-crf", "24", "-tag:v", "hvc1", "-x265-params", "log-level=error"],
    "av1": ["-c:v", "libsvtav1", "-preset", "8", "-crf", "32"],
    "vp9": ["-c:v", "libvpx-vp9", "-b:v", "0", "-crf", "33", "-deadline", "good", "-cpu-used", "4", "-row-mt", "1"],
}


def videos():
    sintel = ["-i", "{third_party}/videos/sintel.mp4", "-c:a", "copy"]
    cosmos = ["-framerate", "24", "-i", "{third_party}/videos/cosmos/HDR/cosmos/12916-13078/frame%08d.j2k",
              "-vf", PQ_YCBCR]
    encodes = []
    for codec, encoder in VIDEO_ENCODERS.items():
        deep = ["-pix_fmt", "yuv420p10le"] + (["-profile:v", "2"] if codec == "vp9" else [])
        encodes += [
            ("sintel-%s.mp4" % codec, sintel + ["-vf", SDR_TAGS] + encoder + ["-pix_fmt", "yuv420p"]),
            ("sintel-%s10.mp4" % codec, sintel + ["-vf", SDR_TAGS] + encoder + deep),
            ("cosmos-%s.mp4" % codec, cosmos + encoder + deep),
        ]
    return [
        Files("videos", [
            ("cat.mp4", "https://archive.org/download/the-table-and-the-kitten/The%20Table%20And%20The%20Kitten.mp4"),
            ("sintel.mp4", SINTEL_TRAILER),
        ], digests={"sintel.mp4": "34bbd52a4b89fdf63c8ace50b268da26653a59508288100cd3c23de276db7931"}),
        Archive("videos/cosmos", COSMOS_HDR, "b9446b90c7451732dc8cf56340de41430acec78e6f3f02b4b03f6feb9bd20b0e"),
        Encodes("videos/formats", [(name, args + ["-movflags", "+faststart"]) for name, args in encodes]),
    ]


def fonts():
    """The fonts that the suites, the benchmarks and the viewer draw with, each chosen for what it carries: scripts,
    color glyphs, variation axes, vertical metrics and baseline tables. The color-fonts project's test glyphs exercise
    every COLRv1 paint. The unit tests read theirs from the build (cmake/test_data.cmake)."""
    files = [
        ("NotoSans.ttf", OFL + "notosans/NotoSans%5Bwdth,wght%5D.ttf"),
        ("NotoSans-Italic.ttf", OFL + "notosans/NotoSans-Italic%5Bwdth,wght%5D.ttf"),
        ("NotoSansMono.ttf", OFL + "notosansmono/NotoSansMono%5Bwdth,wght%5D.ttf"),
        ("NotoSerif.ttf", OFL + "notoserif/NotoSerif%5Bwdth,wght%5D.ttf"),
        ("NotoSansArabic.ttf", OFL + "notosansarabic/NotoSansArabic%5Bwdth,wght%5D.ttf"),
        ("NotoSansDevanagari.ttf", OFL + "notosansdevanagari/NotoSansDevanagari%5Bwdth,wght%5D.ttf"),
        ("Nabla.ttf", OFL + "nabla/Nabla%5BEDPT,EHLT%5D.ttf"),
        ("KalniaGlaze.ttf", OFL + "kalniaglaze/KalniaGlaze%5Bwdth,wght%5D.ttf"),
        ("BungeeSpice.ttf", OFL + "bungeespice/BungeeSpice-Regular.ttf"),
        ("NotoSansJP.ttf", OFL + "notosansjp/NotoSansJP%5Bwght%5D.ttf"),
        # Scripts for suites/prax's writing modes and bidi: Hebrew, Korean, which sets Hangul upright in vertical text,
        # Mongolian, written only vertically, and Ogham, which turns -90° in vertical text.
        ("NotoSansHebrew.ttf", OFL + "notosanshebrew/NotoSansHebrew%5Bwdth,wght%5D.ttf"),
        ("NotoSansKR.ttf", OFL + "notosanskr/NotoSansKR%5Bwght%5D.ttf"),
        ("NotoSansMongolian.ttf", OFL + "notosansmongolian/NotoSansMongolian-Regular.ttf"),
        ("NotoSansOgham.ttf", OFL + "notosansogham/NotoSansOgham-Regular.ttf"),
        # Scripts for suites/prax's line breaking and spacing: Thai and Tai Tham, broken by dictionary or not at all;
        # Balinese, by orthographic syllable; Ethiopic and Phoenician, whose word separators are not spaces.
        ("NotoSansThai.ttf", OFL + "notosansthai/NotoSansThai%5Bwdth,wght%5D.ttf"),
        ("NotoSansTaiTham.ttf", OFL + "notosanstaitham/NotoSansTaiTham%5Bwght%5D.ttf"),
        ("NotoSansBalinese.ttf", OFL + "notosansbalinese/NotoSansBalinese%5Bwght%5D.ttf"),
        ("NotoSansEthiopic.ttf", OFL + "notosansethiopic/NotoSansEthiopic%5Bwdth,wght%5D.ttf"),
        ("NotoSansPhoenician.ttf", OFL + "notosansphoenician/NotoSansPhoenician-Regular.ttf"),
        # Mathematical alphanumerics, which text-transform: math-auto maps a lone letter to.
        ("NotoSansMath.ttf", OFL + "notosansmath/NotoSansMath-Regular.ttf"),
    ]
    # The scripts of the predefined counter styles, and the symbols of disclosure and list markers, for suites/prax's
    # lists and counter styles: each saved as <Family>.ttf.
    for path in ("notosansarmenian/NotoSansArmenian%5Bwdth,wght%5D.ttf",
                 "notosansgeorgian/NotoSansGeorgian%5Bwdth,wght%5D.ttf",
                 "notosansbengali/NotoSansBengali%5Bwdth,wght%5D.ttf", "notosanskhmer/NotoSansKhmer%5Bwdth,wght%5D.ttf",
                 "notosansgujarati/NotoSansGujarati%5Bwdth,wght%5D.ttf",
                 "notosansgurmukhi/NotoSansGurmukhi%5Bwdth,wght%5D.ttf",
                 "notosanskannada/NotoSansKannada%5Bwdth,wght%5D.ttf", "notosanslao/NotoSansLao%5Bwdth,wght%5D.ttf",
                 "notosansmalayalam/NotoSansMalayalam%5Bwdth,wght%5D.ttf",
                 "notosansmyanmar/NotoSansMyanmar%5Bwdth,wght%5D.ttf",
                 "notosansoriya/NotoSansOriya%5Bwdth,wght%5D.ttf", "notosanstamil/NotoSansTamil%5Bwdth,wght%5D.ttf",
                 "notosanstelugu/NotoSansTelugu%5Bwdth,wght%5D.ttf", "notoseriftibetan/NotoSerifTibetan%5Bwght%5D.ttf",
                 "notosanssc/NotoSansSC%5Bwght%5D.ttf", "notosanstc/NotoSansTC%5Bwght%5D.ttf",
                 "notosanssymbols2/NotoSansSymbols2-Regular.ttf"):
        family = path.split("/")[1].split("%")[0].split("-")[0]
        files.append((family + ".ttf", OFL + path))
    files += [
        ("Literata.ttf", OFL + "literata/Literata%5Bopsz,wght%5D.ttf"),
        ("RobotoFlex.ttf",
         OFL + "robotoflex/RobotoFlex%5BGRAD,XOPQ,XTRA,YOPQ,YTAS,YTDE,YTFI,YTLC,YTUC,opsz,slnt,wdth,wght%5D.ttf"),
        # Fonts with Arial's, Times New Roman's and Courier New's metrics, in which the SVG corpora's references draw
        # the generic families.
        ("Arimo.ttf", OFL + "arimo/Arimo%5Bwght%5D.ttf"),
        ("Arimo-Italic.ttf", OFL + "arimo/Arimo-Italic%5Bwght%5D.ttf"),
        ("Tinos.ttf", OFL + "tinos/Tinos-Regular.ttf"),
        ("Tinos-Bold.ttf", OFL + "tinos/Tinos-Bold.ttf"),
        ("Tinos-Italic.ttf", OFL + "tinos/Tinos-Italic.ttf"),
        ("Cousine.ttf", OFL + "cousine/Cousine-Regular.ttf"),
        ("Twemoji.ttf", COLOR + "twemoji-glyf_colr_1.ttf"),
        ("ColrTestGlyphs.ttf", COLOR + "test_glyphs-glyf_colr_1.ttf"),
        ("HandwritingCff2.otf", COLOR + "noto_handwriting-cff2_colr_1.otf"),
        # Color bitmap strikes: sbix from the color-fonts project, and CBDT from Noto Color Emoji and from a subset of
        # it in HarfBuzz's tests that has a second strike.
        ("TwemojiSmileySbix.ttf", COLOR + "twemoji_smiley-sbix.ttf"),
        ("NotoFlagsSbix.ttf", COLOR + "noto_flags-sbix.ttf"),
        ("NotoColorEmoji.ttf",
         "https://raw.githubusercontent.com/googlefonts/noto-emoji/%s/fonts/NotoColorEmoji.ttf" % NOTO_EMOJI_TAG),
        ("NotoColorEmojiCbdt.ttf", "https://raw.githubusercontent.com/harfbuzz/harfbuzz/%s/test/api/fonts/"
                                   "NotoColorEmoji.subset.multiple_size_tables.ttf" % HARFBUZZ_TAG),
        # A WOFF file whose tables are some compressed and some stored, and Ahem, whose glyphs are boxes of the em,
        # from WPT's fonts.
        ("AD.woff", WPT_RAW + "fonts/AD.woff"),
        ("Ahem.ttf", WPT_RAW + "fonts/Ahem.ttf"),
        # WPT's underline test fonts, Chromium's, Apache 2: "A", "G", "a" and "g" only, with an underline far from the
        # baseline and one thick, for text decorations from the font.
        ("UnderlineTest-Far.ttf", WPT_RAW + "css/css-text-decor/resources/UnderlineTest-Far.ttf"),
        ("UnderlineTest-Thick.ttf", WPT_RAW + "css/css-text-decor/resources/UnderlineTest-Thick.ttf"),
        # WPT's baseline diagnostic font: every baseline a BASE table can give, each at its own height and drawn by its
        # glyphs, and its variant whose alphabetic baseline is at zero.
        ("BaselineDiagnostic.ttf", WPT_RAW + "fonts/baseline-diagnostic/BaselineDiagnostic.ttf"),
        ("BaselineDiagnosticAlphabeticZero.ttf",
         WPT_RAW + "fonts/baseline-diagnostic/BaselineDiagnosticAlphabeticZero.ttf"),
        # Literata's Latin subset as Fontsource publishes it: as WOFF and as WOFF2, and its variable font as WOFF2.
        ("Literata-Latin.woff", NPM + "@fontsource/literata@5.2.8/files/literata-latin-400-normal.woff"),
        ("Literata-Latin.woff2", NPM + "@fontsource/literata@5.2.8/files/literata-latin-400-normal.woff2"),
        ("Literata-Latin-Variable.woff2",
         NPM + "@fontsource-variable/literata@5.2.8/files/literata-latin-opsz-normal.woff2"),
    ]
    # WOFF2 files of WPT's WOFF2 tests, valid and invalid, and the fonts the valid ones hold.
    files += [("woff2/" + name, WPT_RAW + "css/WOFF2/support/" + name)
              for name in ("SFNT-TTF-Reference.ttf", "SFNT-CFF-Reference.otf", "valid-001.woff2", "valid-005.woff2",
                           "tabledata-transform-hmtx-001.woff2", "available-002.woff2",
                           "tabledata-glyf-bbox-002.woff2", "tabledata-brotli-001.woff2", "header-length-001.woff2",
                           "directory-mismatched-tables-001.woff2")]
    # WPT's math fonts, for the tests of lib/font's MATH reader and of math layout. Each sets one or a few OpenType MATH
    # parameters or glyph constructions to whole numbers of ems and the rest to zero, so that a test gives the exact
    # position that the parameter decides. Their names and WPT's mathml/tools, which generated them, give their
    # parameters.
    files += [("math/%s.woff" % name, WPT_RAW + "fonts/math/%s.woff" % name) for name in MATH_TEST_FONTS]
    return [
        # The CMYK profile css-color's calibrated CMYK and device-cmyk() examples are computed with, for suites/prax.
        Files("icc", [("Coated_Fogra39L_VIGC_300.icc",
                       "https://raw.githubusercontent.com/w3c/csswg-drafts/%s/css-color-4/ICCprofiles/"
                       "Coated_Fogra39L_VIGC_300.icc" % CSSWG_DRAFTS_COMMIT)]),
        Files("fonts", files),
    ]


def rlottie():
    """rlottie, Samsung's Lottie player: the corpus of the rlottie suite is its examples. The lottie comparison compiles
    the player, which captures the suite's references, at the same commit (compare/cmake/dependencies.cmake)."""
    return [Git("lottie/rlottie", "https://github.com/Samsung/rlottie.git", RLOTTIE_COMMIT, "example")]


# eyeasme.com's MathML browser test: formulas in MathML, each beside images of TeX's setting of it and Firefox's. The
# site has no versions, so each file is pinned by its SHA-256.
EYEASME = "http://eyeasme.com/Joe/MathML/"
EYEASME_FILES = {
    "MathML_browser_test.html": "3df1e25152f45429e639fb115ecbb7cbc21ecc868d3018204acee07cbb7f85bf",
    "Images/MathML/axiom_of_power_set.png": "b97a5946114f8ed2480377092fc0efe43daa4558d162cf125a6412a2682b9821",
    "Images/MathML/binomial_coefficient.png": "d2173ed18995ed5370f8a2168ed2eea1e873c897abc23174bfa8cce9b63cf207",
    "Images/MathML/cichons_diagram.png": "5e07d54922cf425a2a7ff78245d0eb8b43f1aec5f718d6a70d39491d3bac0a1a",
    "Images/MathML/complex_number.png": "c7de52e2df790159248f9bbb11fd08f49aa3132615707bb9d5fd3a61e20d0aaf",
    "Images/MathML/deMorgans_law.png": "2254ac6e11c5493ed65d514d29bd5898c45dee142fc5a4b913a2d56c6b0998be",
    "Images/MathML/differentiable_manifold.png": "e078ea8fae656830ce39bd85b7d2ff8424b4b99adce6b2ceebe006612f84ca1b",
    "Images/MathML/divergence.png": "b3221ff0a180e87545cfc9bfac97ee19f6562274f043e3002c3f7a48717848a0",
    "Images/MathML/font_sizes.png": "dc19e45dbd8a74b9785d7fc7a281bba4c6aaf42efd41327dd413e560a499d07d",
    "Images/MathML/moore_determinant.png": "b2eeb45280a3c7b4c1287ac640d15f6aaaffa22ad0dddc075542530040c776d8",
    "Images/MathML/multiscripts_and_greek_alphabet.png": "93e90b907a92d03b44f8e7ae660085cf133c5a125b2ea4bd19f1095dc9ae786c",
    "Images/MathML/nested_matrices.png": "f29adb006714431fa5e15de9d96f65a734990a60d70cac02c4ba94d2044b48b0",
    "Images/MathML/nested_roots.png": "edaa3fbca8253c6886b741d9968b9e89acbe628d86daa89b50ce2e55e3d563b5",
    "Images/MathML/quadratic_formula.png": "2bd43dc661c6c3c10119c9c499b84f65b8e1d9a7c82c67d3966cf527c20bac58",
    "Images/MathML/schwinger_dyson.png": "46307d4c86dc70f5095d708ffc59346c05063af74c39e15a447b0b50c674d03e",
    "Images/MathML/sophomores_dream.png": "610566553215305d542968283ac01be70c36526e572091ff1f9f6bc24b0c306b",
    "Images/MathML/sphere_volume.png": "f31d5e7d9f1196468836ad08e5453ba7675817607d05635a6162427b46c110c5",
    "Images/TeX/axiom_of_power_set.png": "e22b8cc5190c2d1a3c6fdf6347304326fa7a490100a9bdeb376e01ad10f069da",
    "Images/TeX/binomial_coefficient.png": "05b31e48c49bf7d39de0db2725e4f5c3942ef22114e6e4ed3e01ef605a447374",
    "Images/TeX/cichons_diagram.png": "3c394fef78d35482ae5085c3467b8d03db6aa39874500fd23131508dab8cbbf7",
    "Images/TeX/complex_number.png": "107f4b9ceb39303d7352e6b3a0affe71b40f46f7205a1be02cb18bb864fe002a",
    "Images/TeX/deMorgans_law.png": "48815c963617130fb196b023610a293036a8a38733b836de1976e1b3e5690dae",
    "Images/TeX/differentiable_manifold.png": "72831fbd1e1f2f81301f1b640235fcd42ec96d90f21e74f1d5e09813862b0941",
    "Images/TeX/divergence.png": "f21582291790febb6e5ba459b11f7ce7569155fb869fe30d012fbbd47b14d995",
    "Images/TeX/font_sizes.png": "cdae710772d2ed9976b1c57a73718b27f8e15a7fb36b51c9cb30c37fcbafe8e6",
    "Images/TeX/moore_determinant.png": "86ca2ca15a5e68432a1f267cdb3880df92d83151ea4eab37eb8229aa19b548de",
    "Images/TeX/multiscripts_and_greek_alphabet.png": "afe149330fbf96c9c98ec11ac605e9fe855fb8cd225a14c5e52dcadd32f2b26d",
    "Images/TeX/nested_matrices.png": "1fa2a092aa732a0433b7b2115a733812d44c83878fb6d529bb010802f62bafef",
    "Images/TeX/nested_roots.png": "f3dcaa8d6803f81fc625e13d69b245e0c012b2dde2e1c3cf0251ef507477ba98",
    "Images/TeX/quadratic_formula.png": "dd7cf9e46df2fa5903495ca4afeb98dfaf4224e1b4e7581793f69dbb404f1f7b",
    "Images/TeX/schwinger_dyson.png": "6b002233682c66655b4b38ba2b03e76b9f036d47822c77761ac178c5732aff0f",
    "Images/TeX/sophomores_dream.png": "1b20721b33517b101f96f3c16ebf71bc7deeaf8637868446efec9ba4135cd525",
    "Images/TeX/sphere_volume.png": "032dc88627f74d1907fcf584f0844cfde33fad03d8f43a3d7804001050082f2d",
}


def eyeasme():
    """The MathML browser test's page and its images, as the site lays them out."""
    return [Files("eyeasme", [(name, EYEASME + name) for name in EYEASME_FILES], digests=EYEASME_FILES)]


def pdfjs_md5s():
    """The MD5 of each of pdf.js's test files, by name, as its test manifest records them."""
    with open(os.path.join(THIRD_PARTY, "pdf.js", "test", "test_manifest.json"), encoding="utf-8") as f:
        return {os.path.basename(entry["file"]): entry["md5"] for entry in json.load(f) if "md5" in entry}


# The checkouts, by name, each as what it fetches.
CHECKOUTS = {
    # metadata for code generation.
    "webref": lambda: [Git("webref", "https://github.com/w3c/webref.git", WEBREF_COMMIT, "ed/css", "ed/dfns",
                           "ed/elements", "ed/headings", "ed/ids", "ed/idl")],
    # web-platform-tests, the conformance corpus, whole: a suite's pages load from across it, and
    # tools/suite/wpt/wpt.py's AREAS chooses the directories that each area runs.
    "wpt": lambda: [Git("wpt", "https://github.com/web-platform-tests/wpt.git", WPT_COMMIT)],
    # servo/rust-cssparser, for css-parsing-tests.
    "cssparser": lambda: [Git("cssparser", "https://github.com/servo/rust-cssparser.git", CSSPARSER_COMMIT,
                              "src/css-parsing-tests")],
    # TeX's hyphenation patterns as hyph-utf8 publishes them, for the hyphenation generator: each language's patterns
    # and exceptions as plain text, and its TeX source, whose header holds the patterns' license and the fewest letters
    # that they are made to leave on each side of a hyphen.
    "hyphenation": lambda: [Git("hyph-utf8", "https://github.com/hyphenation/tex-hyphen.git", HYPH_UTF8_COMMIT,
                                "hyph-utf8/tex/generic/hyph-utf8/patterns/txt",
                                "hyph-utf8/tex/generic/hyph-utf8/patterns/tex")],
    # libhyphen's tests, each a dictionary, the words it hyphenates and their hyphenation, for the hyphen suite, and its
    # READMEs, which describe the dictionaries' format.
    "libhyphen": lambda: [Git("libhyphen", "https://github.com/hunspell/hyphen.git", LIBHYPHEN_COMMIT, "tests")],
    # HarfBuzz's shaping tests, each a font, a text, and the glyphs that shaping gives, for the harfbuzz suite.
    "harfbuzz": lambda: [Git("harfbuzz", "https://github.com/harfbuzz/harfbuzz.git", HARFBUZZ_COMMIT,
                             "test/shape/data")],
    # Go's regexp testdata, which RE2's tester generated: the expected matches of RE2's syntax, for the re2 suite.
    "go_regexp": lambda: [Git("go", "https://github.com/golang/go.git", GO_COMMIT, "src/regexp/testdata")],
    # RE2's syntax (doc/syntax.txt), the spec that lib/regex's RE2 grammar cites as re2/#....
    "re2": lambda: [Git("re2", "https://github.com/google/re2.git", RE2_COMMIT, "doc")],
    # html5lib/html5lib-tests
    "html5lib": lambda: [Git("html5lib", "https://github.com/html5lib/html5lib-tests.git", HTML5LIB_COMMIT,
                             "tokenizer", "encoding")],
    # The resvg test suite, which resvg keeps in its own repository: each test is an SVG beside the PNG it should
    # render as. Also the fonts and resources the tests read.
    "resvg_tests": lambda: [Git("resvg", "https://github.com/linebender/resvg.git", RESVG_COMMIT,
                                "crates/resvg/tests/tests", "crates/resvg/tests/fonts", "crates/resvg/tests/resources")],
    # lottie-web, the player that the web plays Lottie with. Its SVG renderer is the reference of the lottie-web suite
    # (tools/suite/lottie/player.html). This is its full build, including expressions.
    "lottie_web": lambda: [Files("lottie-web", [("lottie.min.js", NPM + "lottie-web@%s/build/player/lottie.min.js"
                                                 % LOTTIE_WEB_VERSION)], ("version", LOTTIE_WEB_VERSION))],
    # dotLottie's web player, which is ThorVG compiled to WebAssembly. The viewer compares lib/lottie with it
    # (tools/suite/lottie/dotlottie.html).
    "dotlottie_web": lambda: [Files("dotlottie-web", [
        (name, NPM + "@lottiefiles/dotlottie-web@%s/dist/%s" % (DOTLOTTIE_WEB_VERSION, name))
        for name in ("index.js", "dotlottie-player.wasm")], ("version", DOTLOTTIE_WEB_VERSION))],
    # CanvasKit, Skia's WebAssembly build, whose full build holds Skottie, Skia's Lottie player: the reference of the
    # skottie suite (tools/suite/lottie/skottie.html).
    "canvaskit": lambda: [Files("canvaskit", [(name, NPM + "canvaskit-wasm@%s/bin/full/%s" % (CANVASKIT_VERSION, name))
                                              for name in ("canvaskit.js", "canvaskit.wasm")],
                                ("version", CANVASKIT_VERSION))],
    "rlottie": rlottie,
    # The Lottie animations that the viewer and the suites play, from the players' own tests: lottie-ios's samples
    # (JSON and dotLottie) with the snapshots that its tests took of them, Skottie's feature tests, rlottie's examples,
    # lottie-web's, and the specification's, which test only reading.
    "lottie_corpora": lambda: [
        Git("lottie/lottie-ios", "https://github.com/airbnb/lottie-ios.git", LOTTIE_IOS_COMMIT, "Tests/Samples",
            "Tests/__Snapshots__/SnapshotTests"),
        Git("lottie/skia", "https://github.com/google/skia.git", SKIA_COMMIT, "resources/skottie"),
        *rlottie(),
        Git("lottie/lottie-web", "https://github.com/airbnb/lottie-web.git", LOTTIE_WEB_COMMIT, "test/animations",
            "demo"),
        Git("lottie/lottie-spec", "https://github.com/lottie/lottie-spec.git", LOTTIE_SPEC_COMMIT, "tests"),
    ],
    "fonts": fonts,
    # Visual suites of MathML for a person to compare with TeX and the browsers (./dev.sh probe, with --root
    # third_party for MathFonts' pages, which name their scripts and fonts from the root).
    "mathfonts": lambda: [Git("MathFonts", "https://github.com/fred-wang/MathFonts.git", MATHFONTS_COMMIT,
                              "mozilla_mathml_test", "NewComputerModern", "LatinModern", "STIX")],
    "eyeasme": eyeasme,
    # The stylesheets the benchmark parses, pinned so that each number is comparable with the last. Three are in the
    # form a stylesheet is written in, and six are in the form one is shipped in: minified, tree-shaken and without
    # comments.
    "css": lambda: [Files("css", [
        ("bootstrap.css", NPM + "bootstrap@5.3.3/dist/css/bootstrap.css"),
        ("bulma.css", NPM + "bulma@1.0.2/css/bulma.css"),
        ("normalize.css", NPM + "normalize.css@8.0.1/normalize.css"),
        ("bootstrap.min.css", NPM + "bootstrap@5.3.3/dist/css/bootstrap.min.css"),
        ("bulma.min.css", NPM + "bulma@1.0.2/css/bulma.min.css"),
        ("tailwind.min.css", NPM + "tailwindcss@2.2.19/dist/tailwind.min.css"),
        ("primer.css", NPM + "@primer/css@21.5.1/dist/primer.css"),
        ("fontawesome.min.css", NPM + "@fortawesome/fontawesome-free@6.5.2/css/all.min.css"),
        ("animate.min.css", NPM + "animate.css@4.1.1/animate.min.css"),
    ])],
    # The Public Suffix List (publicsuffix.org), which gives URL hosts their public suffixes and registrable domains.
    "publicsuffix": lambda: [Files("publicsuffix", [(
        "public_suffix_list.dat",
        "https://raw.githubusercontent.com/publicsuffix/list/%s/public_suffix_list.dat" % PUBLIC_SUFFIX_COMMIT,
    )], ("commit", PUBLIC_SUFFIX_COMMIT))],
    # The Silesia corpus, the usual set of files that compressors are compared on: twelve of text, executables,
    # databases and images, 212 MB in all, which the compression benchmark encodes and decodes (./dev.sh bench
    # compress-corpus). The archive has no versions, so its digest pins it.
    "silesia": lambda: [Archive("silesia", "https://sun.aei.polsl.pl/~sdeor/corpus/silesia.zip",
                            "0626e25f45c0ffb5dc801f13b7c82a3b75743ba07e3a71835a41e3d9f63c77af", SILESIA_FILES)],
    # The real pages the benchmarks read, which are whatever is in third_party/pages. Unlike a corpus that a suite
    # reads, this one is meant to move, but only when asked: `./dev.sh pages roll` (or `./dev.sh fetch pages`) takes
    # the day's pages from the sources that tools/pages/pages.py names and drops the oldest, so the set rolls forward
    # and nothing can be tuned to it. Every page taken is also kept in third_party/pages-corpus, which only grows. A
    # benchmark run takes pages only if there are none, so that it stays quick and needs no network. The pages are a
    # benchmark's inputs, so a comparison across a roll reports that its workload changed (tools/bench/perf.py).
    "pages": lambda: [Pages()],
    # Long documents the document benchmark loads, scrolls and navigates. The Vulkan specification moves with each
    # release; a benchmark records the hash of the copy it read, so runs compare only on the same one.
    "docs": lambda: [Files("docs", [("vulkan.html",
                                     "https://registry.khronos.org/vulkan/specs/latest/html/vkspec.html")])],
    # The examples' videos (videos), and their encodes in each format.
    "videos": videos,
    # The pictures that the incremental example streams (examples/incremental), each some tens of kilobytes with detail
    # to watch arrive: a baseline JPEG photograph of clouds from prince-samples' magic8 sample, a progressive JPEG
    # screenshot of the Khronos glTF sample DragonDispersion, and an animated GIF screenshot of the sample
    # MorphStressTest, whose licenses tools/fetch/NOTICES.md gives. The example encodes its PNGs from the first. Each is
    # pinned to its commit and its digest.
    "incremental": lambda: [Files("incremental", [
        ("baseline.jpg", "https://raw.githubusercontent.com/yeslogic/prince-samples/%s/magic8/blue-sky-m.jpg"
         % PRINCE_SAMPLES_COMMIT),
        ("progressive.jpg", GLTF_SAMPLE_ASSETS + "Models/DragonDispersion/screenshot/thin-vs-thick.jpg"),
        ("wave.gif", GLTF_SAMPLE_ASSETS + "Models/MorphStressTest/screenshot/Anim_TheWave.gif"),
    ], digests={
        "baseline.jpg": "b1dbe43f2e879d25ce845c73f0cbe7b1ab2060a545d3c3ee67f428119f70e319",
        "progressive.jpg": "4985ccc1a827822e57e716019b291adf8ec46fc797b2a59acd716a95fcb87d1c",
        "wave.gif": "7c3b073cd0cbc7f5cf1a479b8871b349eb8252dd9409c8b77cce415f7fa53b41",
    })],
    # The named character references, which html-parsing provides as one JSON file.
    "entities": lambda: [Files("html", [("entities.json", "https://html.spec.whatwg.org/entities.json")])],
    # The Encoding Standard's encodings, with their labels, and its indexes, for the charset generator.
    "encodings": lambda: [Files("encoding", [
        (name + ".json", "https://raw.githubusercontent.com/whatwg/encoding/%s/%s.json" % (ENCODING_COMMIT, name))
        for name in ("encodings", "indexes")], ("commit", ENCODING_COMMIT))],
    # The Unicode Character Database files that the generators read, at one version, UTS #51's emoji sequences for that
    # version, UTS #46's mapping table and conformance tests for that version, and the Unihan database's radical-stroke
    # counts (UAX #38, kRSUnicode), which the collations' radical-stroke order follows.
    "unicode": lambda: [Files(unicode_version.DIRECTORY, [
        (path.split("/")[-1], unicode_version.UCD_URL + path) for path in (
            "extracted/DerivedBidiClass.txt", "extracted/DerivedJoiningType.txt", "BidiBrackets.txt", "BidiMirroring.txt",
            "BidiTest.txt",
            "BidiCharacterTest.txt", "LineBreak.txt", "auxiliary/LineBreakTest.txt", "EastAsianWidth.txt",
            "extracted/DerivedGeneralCategory.txt", "auxiliary/GraphemeBreakProperty.txt",
            "auxiliary/GraphemeBreakTest.txt",
            "auxiliary/WordBreakProperty.txt", "auxiliary/WordBreakTest.txt",
            "auxiliary/SentenceBreakProperty.txt", "auxiliary/SentenceBreakTest.txt",
            "emoji/emoji-data.txt", "DerivedCoreProperties.txt", "PropList.txt",
            "UnicodeData.txt", "SpecialCasing.txt", "CaseFolding.txt", "Scripts.txt", "ScriptExtensions.txt",
            "VerticalOrientation.txt", "IndicSyllabicCategory.txt", "IndicPositionalCategory.txt",
            "PropertyValueAliases.txt", "CompositionExclusions.txt", "NormalizationTest.txt",
            "DerivedNormalizationProps.txt")] + [
        ("emoji-sequences.txt", unicode_version.EMOJI_URL + "emoji-sequences.txt"),
        ("emoji-zwj-sequences.txt", unicode_version.EMOJI_URL + "emoji-zwj-sequences.txt"),
        ("IdnaMappingTable.txt", unicode_version.IDNA_URL + "IdnaMappingTable.txt"),
        ("IdnaTestV2.txt", unicode_version.IDNA_URL + "IdnaTestV2.txt"),
    ]), Archive(unicode_version.DIRECTORY, unicode_version.UCD_URL + "Unihan.zip", "4c93ea9c1f636451729a840978f1667a53886af37ba854fdcce109721c63d43e",
            ("Unihan_IRGSources.txt",))],
    # Microsoft's additions to the Unicode data for its Universal Shaping Engine, for the shaping generator.
    "microsoft-use": lambda: [Files("microsoft-use", [
        (name, "https://raw.githubusercontent.com/microsoft/font-tools/%s/USE/%s" % (FONT_TOOLS_COMMIT, name))
        for name in ("IndicSyllabicCategory-Additional.txt", "IndicPositionalCategory-Additional.txt",
                     "IndicShapingInvalidCluster.txt")], ("commit", FONT_TOOLS_COMMIT))],
    # Unicode CLDR, for the language and internationalization generators: its supplemental data (likely subtags,
    # populations, plural rules, regions' conventions), each locale's data, the keys and types of the BCP 47 extensions
    # (common/bcp47), the collations of each language (common/collation), the scripts' metadata (common/properties),
    # and the copies of the IANA Language Subtag Registry and ISO 639-3's code table it keeps, which neither authority
    # publishes at a versioned URL.
    "cldr": lambda: [Git("cldr", "https://github.com/unicode-org/cldr.git", CLDR_COMMIT, "common/bcp47",
                         "common/collation", "common/properties", "common/supplemental", "common/main", "common/uca",
                         "tools/cldr-code/src/main/resources/org/unicode/cldr/util/data")],
    # The web-features data, at the version that tools/suite/wpt/web_features.txt rules on and states.
    "webfeatures": lambda: [Files("web-features", [
        (web_features_version() + ".json", NPM + "web-features@%s/data.json" % web_features_version())])],
    # The RFCs that generators read. A published RFC never changes, so its number pins it.
    "rfcs": lambda: [Files("rfc", [(name, "https://www.rfc-editor.org/rfc/" + name)
                                   for name in ("rfc7932.txt", "rfc6386.txt", "rfc9649.txt")])],
    # AOMediaCodec/av1-spec: the source of the AV1 specification.
    "av1_spec": lambda: [Git("av1-spec", "https://github.com/AOMediaCodec/av1-spec.git", AV1_SPEC_COMMIT)],
    # The IANA Time Zone Database: its zones, rules and links, in the source form that zic reads.
    "tzdb": lambda: [Git("tzdb", "https://github.com/eggert/tz.git", TZDB_COMMIT)],
    # tc39/test262: the tests of ECMA-262 and ECMA-402 and the harness files that they include, the corpus of the
    # test262 suite (tools/suite/test262/test262.py).
    "test262": lambda: [Git("test262-ecma262", "https://github.com/tc39/test262.git", TEST262_COMMIT, "harness",
                            "test/built-ins", "test/language", "test/annexB", "test/harness", "test/intl402")],
    # jsummers/bmpsuite: the corpus of the bmpsuite suite (tools/suite/bmpsuite.py).
    "bmpsuite": lambda: [Archive("bmpsuite", "https://entropymine.com/jason/bmpsuite/releases/bmpsuite-2.8.zip",
                             BMPSUITE_DIGEST)],
    # python-pillow/Pillow's test images: the corpus of the pillow suite (tools/suite/pillow.py).
    "pillow_images": lambda: [Git("pillow", "https://github.com/python-pillow/Pillow.git", PILLOW_COMMIT,
                                  "Tests/images")],
    # The QOI format's reference images: each image as QOI and as PNG, the corpus of the qoi suite
    # (tools/suite/qoi.py). The archive has no versions, so its digest pins it.
    "qoi_test_images": lambda: [Archive("qoi-test-images", "https://qoiformat.org/qoi_test_images.zip",
                                    QOI_TEST_IMAGES_DIGEST)],
    # AcademySoftwareFoundation/openexr-images: the corpus of the exr suite (tools/suite/exr.py).
    "openexr_images": lambda: [Git("openexr-images", "https://github.com/AcademySoftwareFoundation/openexr-images.git",
                                   OPENEXR_IMAGES_COMMIT)],
    # SerenityOS's JBIG2 test files and the image that they code: the corpus of the jbig2 suite (tools/suite/jbig2.py).
    "serenity_jbig2": lambda: [Git("serenity-jbig2", "https://github.com/SerenityOS/serenity.git", SERENITY_COMMIT,
                                   "Tests/LibGfx/test-inputs/jbig2", "Tests/LibGfx/test-inputs/bmp")],
    # The conformance data of T.803 and its reference images, from the OpenJPEG project's test data: the corpus of the
    # jpeg2000 suite (tools/suite/jpeg2000.py).
    "openjpeg_data": lambda: [Git("openjpeg-data", "https://github.com/uclouvain/openjpeg-data.git",
                                  OPENJPEG_DATA_COMMIT, "input/conformance", "baseline/conformance")],
    # The AVIF images of the av1 suite (tools/suite/av1.py): AOMediaCodec/av1-avif's test files, from each encoder
    # that contributed them, and libavif's test data.
    "av1_avif": lambda: [Git("av1-avif", "https://github.com/AOMediaCodec/av1-avif.git", AV1_AVIF_COMMIT,
                             "testFiles/Link-U", "testFiles/Microsoft", "testFiles/Xiph", "testFiles/Apple")],
    "libavif_test_data": lambda: [Git("libavif", "https://github.com/AOMediaCodec/libavif.git", LIBAVIF_COMMIT,
                                      "tests/data")],
    # libaom's AV1 test vectors, each with the MD5s of its frames, for the av1 suite. Their bucket has no versions, so
    # the libaom commit that lists them stamps them.
    "aom_test_vectors": lambda: [Files("aom-test-vectors", [
        (name + suffix, "https://storage.googleapis.com/aom-test-data/" + name + suffix)
        for name in AOM_TEST_VECTORS for suffix in ("", ".md5")], ("commit", AOM_COMMIT))],
    # MathML Core's operator dictionary, the operators that stretch along the inline axis, the combining characters
    # that stand for spacing accents, and the glyph assemblies built from Unicode characters, for the MathML generator,
    # with MathML 3's dictionary, the last that lists the accent property, at its dated Recommendation.
    "mathml": lambda: [Files("mathml", [
        (name, "https://raw.githubusercontent.com/w3c/mathml-core/%s/tables/%s" % (MATHML_CORE_COMMIT, name))
        for name in ("operator-dictionary-compact.html", "inline-axis-operators.txt", "combining-operators.html",
                     "unicode-assembly.html")] + [
        ("mathml3-operator-dictionary.html", "https://www.w3.org/TR/2014/REC-MathML3-20140410/appendixc.html")],
        ("commit", MATHML_CORE_COMMIT))],
    # The sources of the CSS Working Group's drafts that generators read: css-counter-styles-3's predefined counter
    # styles, for the CSS generator.
    "drafts": lambda: [Files("drafts", [
        ("css-counter-styles-3.bs", "https://raw.githubusercontent.com/w3c/csswg-drafts/%s/css-counter-styles-3/"
                                    "Overview.bs" % CSSWG_DRAFTS_COMMIT)])],
    # commonmark/commonmark-spec: the specification, whose examples are the suite.
    "commonmark": lambda: [Git("commonmark-spec", "https://github.com/commonmark/commonmark-spec.git",
                               COMMONMARK_SPEC_COMMIT, "test")],
    # github/cmark-gfm: GFM's specification and its tests of the extensions. The markdown comparison compiles
    # cmark-gfm itself at the same commit (compare/cmake/dependencies.cmake).
    "cmark_gfm": lambda: [Git("cmark-gfm", "https://github.com/github/cmark-gfm.git", CMARK_GFM_COMMIT, "test")],
    # ThomasDickey/esctest2: the corpus of the esctest suite, which lib/vterm runs (tools/suite/esctest.py).
    "esctest": lambda: [Git("esctest2", "https://github.com/ThomasDickey/esctest2.git", ESCTEST2_COMMIT, "esctest")],
    # The corpora of the pdf-objects suite (tools/suite/pdf_objects.py). pdf.js names most of its test files by URL,
    # and its manifest records the MD5 of each. pdf.js is whole: the pdfjs suite's references are drawn by its library,
    # built from this checkout (compare/pdfjs.py).
    "pdf_corpora": lambda: [
        Git("qpdf", "https://github.com/qpdf/qpdf.git", QPDF_COMMIT, "qpdf/qtest/qpdf"),
        Git("pdf.js", "https://github.com/mozilla/pdf.js.git", PDFJS_COMMIT),
        Links("pdf.js-links", "pdf.js/test/pdfs", "pdfjs_links.txt", pdfjs_md5s),
        Git("veraPDF-corpus", "https://github.com/veraPDF/veraPDF-corpus.git", VERAPDF_CORPUS_COMMIT),
    ],
    # veraPDF's installer, which the pdf-conformance suite installs from (tools/suite/pdf_conformance.py).
    "verapdf": lambda: [Archive("verapdf-installer", "https://software.verapdf.org/releases/%s/verapdf-greenfield-%s-"
                            "installer.zip" % (VERAPDF_VERSION.rsplit(".", 1)[0], VERAPDF_VERSION), VERAPDF_DIGEST)],
    # PDFium's pixel tests (tools/suite/reftest.py): templates of PDF files and plain files, each beside the PNG of each
    # page that PDFium renders.
    "pdfium": lambda: [Git("pdfium", "https://pdfium.googlesource.com/pdfium", PDFIUM_COMMIT, "testing/resources/pixel")],
    # pdf-association/arlington-pdf-model: every object of PDF, its keys and their types, as TSV files, for the PDF
    # generator. tsv/latest is the model merged across versions, and the other directories of tsv/ are each version's.
    "arlington": lambda: [Git("arlington-pdf-model", "https://github.com/pdf-association/arlington-pdf-model.git",
                              ARLINGTON_COMMIT, "tsv")],
    # adobe-type-tools/agl-aglfn: the Adobe Glyph List, and the names of ITC Zapf Dingbats, for the font generator.
    "agl": lambda: [Files("agl", [
        (name, "https://raw.githubusercontent.com/adobe-type-tools/agl-aglfn/%s/%s" % (AGL_COMMIT, name))
        for name in ("glyphlist.txt", "zapfdingbats.txt", "LICENSE.md")], ("commit", AGL_COMMIT))],
    # The registry of the Vulkan API, for the Vulkan generator.
    "vulkan_registry": lambda: [Files("vulkan-registry", [
        ("vk.xml", "https://raw.githubusercontent.com/KhronosGroup/Vulkan-Headers/v%s/registry/vk.xml"
         % VULKAN_VERSION)], ("version", VULKAN_VERSION))],
    # The AFM files of the standard 14 fonts, with Adobe's notice, for the PDF fonts generator.
    "core14_afm": lambda: [Archive("core14-afm", CORE14_AFM_URL, CORE14_AFM_DIGEST)],
    # The predefined CMaps and the CMaps of the character collections to Unicode, for the PDF CMaps generator.
    "cmaps": lambda: [
        Git("cmap-resources", "https://github.com/adobe-type-tools/cmap-resources.git", CMAP_RESOURCES_COMMIT,
            *CMAP_RESOURCES),
        Git("mapping-resources-pdf", "https://github.com/adobe-type-tools/mapping-resources-pdf.git",
            MAPPING_RESOURCES_PDF_COMMIT, "pdf2unicode"),
    ],
    # yeslogic/prince-samples: documents written for print, each with the PDF that Prince made of it, which the viewer
    # shows beside the engine's own PDF (tools/viewer/suite_prince.cpp). The repository provides a file without license
    # information only for evaluating Prince, so only the directories whose README licenses both the HTML and its PDF
    # are fetched: under CC BY 4.0, CC BY-SA 4.0 (textbook), or the Project Gutenberg License (malthus, twist). Each
    # README, which carries its sample's attribution, is fetched with its directory, and so is the root README. Most
    # documents load fonts, sheets and images from the web, so each is captured with what it loads from other origins
    # (third_party/prince-samples-capture), and the viewer and `./dev.sh document` print it the same on every run. What
    # a capture holds belongs to its owners under their own terms: it is a local copy for testing, never committed and
    # never redistributed.
    "prince_samples": lambda: [
        Git("prince-samples", "https://github.com/yeslogic/prince-samples.git", PRINCE_SAMPLES_COMMIT,
            *PRINCE_SAMPLES),
        Captures("prince-samples-capture", "prince-samples",
                 [directory + "/" + page for directory, pages in PRINCE_SAMPLES.items() for page in pages],
                 ("commit", PRINCE_SAMPLES_COMMIT)),
    ],
}


def pin(*names):
    """Pins anew what the checkouts named fetch without a version of their own, from the pins that name it."""
    for name in names:
        if name not in CHECKOUTS:
            dev.fail("no checkout named %s; one of: %s" % (name, " ".join(CHECKOUTS)))
        parts = CHECKOUTS[name]()
        if not any(hasattr(part, "pin") for part in parts):
            dev.fail("%s has nothing to pin but its commits and versions" % name)
        # The parts that come before one to pin are what it reads, such as the manifest of a checkout.
        for part in parts:
            if hasattr(part, "pin"):
                part.pin()
            else:
                part.fetch()


def fetch(*names, pages_args=()):
    """Fetches the checkouts named, and nothing if none is named. The real pages take `pages_args`, as --if-empty."""
    for name in names:
        if name not in CHECKOUTS:
            dev.fail("no checkout named %s; one of: %s" % (name, " ".join(CHECKOUTS)))
        for part in CHECKOUTS[name]():
            if isinstance(part, Pages):
                part.fetch(*pages_args)
            else:
                part.fetch()


@contextlib.contextmanager
def locked(*names):
    """Holds the lock of each checkout named, for the machine, while the caller fetches and reads them: the worktrees
    share third_party, and one pinned otherwise would change a checkout under another's reader. The locks are taken in
    one order, so that two holders never wait on each other."""
    os.makedirs(LOCKS, exist_ok=True)
    with contextlib.ExitStack() as stack:
        for name in sorted(set(names)):
            f = stack.enter_context(open(os.path.join(LOCKS, name), "a+b"))
            if dev.WINDOWS:
                import msvcrt

                while True:
                    try:
                        f.seek(0)
                        msvcrt.locking(f.fileno(), msvcrt.LK_LOCK, 1)
                        break
                    except OSError:
                        # LK_LOCK gives up after ten seconds.
                        continue

                def unlock(f=f):
                    f.seek(0)
                    msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 1)

                stack.callback(unlock)
            else:
                import fcntl

                fcntl.flock(f, fcntl.LOCK_EX)
        yield
