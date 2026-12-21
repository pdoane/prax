#!/usr/bin/env python3
"""Integration tests for browsing-context resource loading in pr_shell."""

import math
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import zlib

from tools.harness import shards
from tools.suite.wpt import wpt


SHELL = wpt.SHELL

# The tests wait on pages that run in real time, so they run as programs of their own beside each other.
SHARDS = 3
load_tests = shards.load_tests

# How long past its own deadline (--timeout) a run of the shell may take before a test calls it hung, in seconds. The
# shell ends a run at its deadline itself, so the bound only catches a shell that does not, and comes well after the
# deadline, which a loaded machine reaches late.
HUNG = 60


def run_shell(arguments):
    """Runs the shell with `arguments`, and returns the finished process."""
    timeout = 0
    if "--timeout" in arguments:
        timeout = int(arguments[arguments.index("--timeout") + 1]) / 1000
    return subprocess.run([SHELL, *arguments], capture_output=True, encoding="utf-8", timeout=timeout + HUNG)


def box(kind, payload):
    return struct.pack(">I", 8 + len(payload)) + kind + payload


def mp4(seconds, width, height):
    """Returns a movie of `seconds` whose only track is a video of `width` by `height`, as its boxes declare."""
    header = bytes(4) + bytes(8) + struct.pack(">II", 1000, int(seconds * 1000)) + bytes(80)
    track = bytes(4) + bytes(8) + struct.pack(">I", 1) + bytes(60) + struct.pack(">II", width << 16, height << 16)
    media = bytes(4) + bytes(8) + struct.pack(">II", 1000, 0) + bytes(4)
    handler = bytes(8) + b"vide" + bytes(12)
    entries = bytes(4) + struct.pack(">I", 1) + box(b"mp4v", bytes(78))
    stbl = box(b"minf", box(b"stbl", box(b"stsd", entries)))
    mdia = box(b"mdia", box(b"mdhd", media) + box(b"hdlr", handler) + stbl)
    trak = box(b"trak", box(b"tkhd", track) + mdia)
    return box(b"ftyp", b"isom" + bytes(4)) + box(b"moov", box(b"mvhd", header) + trak)


def wave(tones, rate=48000):
    """Returns a WAVE file of 16-bit mono samples that plays each (frequency, seconds) of `tones` in turn."""
    samples = bytearray()
    for frequency, seconds in tones:
        for i in range(int(seconds * rate)):
            samples += struct.pack("<h", int(16000 * math.sin(2 * math.pi * frequency * i / rate)))
    fmt = struct.pack("<HHIIHH", 1, 1, rate, rate * 2, 2, 16)
    return b"RIFF" + struct.pack("<I", 36 + len(samples)) + b"WAVE" + \
        b"fmt " + struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", len(samples)) + bytes(samples)


def played(path):
    """Returns the first channel of the audio that a run wrote, and its sample rate."""
    data = Path(path).read_bytes()
    rate, = struct.unpack_from("<I", data, 24)
    channels, = struct.unpack_from("<H", data, 22)
    samples = struct.unpack_from("<%df" % ((len(data) - 44) // 4), data, 44)
    return samples[::channels], rate


def loudness(samples):
    """Returns the root mean square of the samples."""
    return math.sqrt(sum(s * s for s in samples) / len(samples)) if samples else 0


def frequency(samples, rate):
    """Returns the frequency of the samples, by their crossings of zero."""
    crossings = sum(1 for a, b in zip(samples, samples[1:]) if (a < 0) != (b < 0))
    return crossings / 2 / (len(samples) / rate) if samples else 0


def sounding(samples, rate):
    """Returns the samples from the first sound on, which begins when the page's audio does."""
    window = rate // 100
    for at in range(0, len(samples), window):
        if loudness(samples[at:at + window]) > 0.01:
            return samples[at:]
    return []


def png(width, height):
    """Returns a PNG of `width` by `height` opaque gray pixels."""
    def chunk(kind, payload):
        return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))
    rows = b"".join(b"\x00" + b"\x80\x80\x80" * width for _ in range(height))
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) +
        chunk(b"IEND", b""))


def pdf_text(written):
    """Returns the bytes of a PDF with the objects that its object streams hold, decompressed, after them, so that a
    test finds an object's entries wherever the writer put it."""
    out = [written]
    for m in re.finditer(rb"<< /Type /ObjStm [^\n]*?/Length (\d+) /Filter /FlateDecode >>\nstream\n", written):
        out.append(zlib.decompress(written[m.end():m.end() + int(m.group(1))]))
    return b"\n".join(out)


def url(path):
    """Returns the file: URL that the shell loads the page at `path` at, its path made absolute as the shell does."""
    return Path(os.path.abspath(path)).as_uri()


class HtmlHostTests(unittest.TestCase):
    def run_page(self, root, source, *options):
        page = root / "pages" / "test.html"
        page.parent.mkdir(exist_ok=True)
        page.write_text(source)
        return run_shell([*options, "--html", str(page)])

    def run_audio(self, root, tones, script, attributes=""):
        """Runs a page with an audio element of `tones`, which `script` drives, and returns what the page played. The
        page runs on the virtual clock, which the memory output renders in step with, so what it plays depends on
        nothing but the page."""
        (root / "pages").mkdir(exist_ok=True)
        (root / "pages" / "tone.wav").write_bytes(wave(tones))
        written = root / "written.wav"
        result = self.run_page(root,
            "<audio id=a src=tone.wav %s></audio><script>%s</script>" % (attributes, script),
            "--media", "apple", "--audio", "memory", "--audio-write", str(written), "--virtual-time",
            "--timeout", "15000")
        self.assertEqual(result.returncode, 0, result.stderr)
        samples, rate = played(written)
        return result.stdout, samples, rate

    @unittest.skipUnless(sys.platform == "darwin", "reads audio with the AVFoundation codec")
    def test_an_audio_element_plays_its_resource_and_its_timeline_follows_the_sound(self):
        with tempfile.TemporaryDirectory() as directory:
            out, samples, rate = self.run_audio(Path(directory), [(1000, 1)],
                "a.addEventListener('ended', () => print('ended', a.currentTime.toFixed(1)));a.play();")
            self.assertEqual(out.strip(), "ended 1.0")
            sound = sounding(samples, rate)
            self.assertAlmostEqual(len(sound) / rate, 1, delta=0.3)
            middle = sound[rate // 4:rate // 2]
            self.assertAlmostEqual(loudness(middle), 16000 / 32768 / math.sqrt(2), delta=0.03)
            self.assertAlmostEqual(frequency(middle, rate), 1000, delta=20)

    @unittest.skipUnless(sys.platform == "darwin", "reads audio with the AVFoundation codec")
    def test_a_muted_audio_element_is_silent_and_its_volume_scales_its_sound(self):
        with tempfile.TemporaryDirectory() as directory:
            _, samples, rate = self.run_audio(Path(directory), [(1000, 0.5)], "a.play();", "muted")
            self.assertLess(loudness(samples), 0.001)
        with tempfile.TemporaryDirectory() as directory:
            _, samples, rate = self.run_audio(Path(directory), [(1000, 1)], "a.volume = 0.5;a.play();")
            middle = sounding(samples, rate)[rate // 4:rate // 2]
            self.assertAlmostEqual(loudness(middle), 16000 / 32768 / math.sqrt(2) / 2, delta=0.02)

    @unittest.skipUnless(sys.platform == "darwin", "reads audio with the AVFoundation codec")
    def test_a_seek_moves_the_sound_and_a_pause_silences_it(self):
        with tempfile.TemporaryDirectory() as directory:
            out, samples, rate = self.run_audio(Path(directory), [(500, 1), (2000, 1)],
                "a.addEventListener('canplay', () => { a.currentTime = 1; a.play(); }, {once: true});"
                "a.addEventListener('ended', () => print('ended'));")
            self.assertEqual(out.strip(), "ended")
            sound = sounding(samples, rate)
            self.assertAlmostEqual(frequency(sound[rate // 4:rate // 2], rate), 2000, delta=40)
        with tempfile.TemporaryDirectory() as directory:
            out, samples, rate = self.run_audio(Path(directory), [(1000, 1)],
                "a.addEventListener('canplay', async () => {"
                "  await a.play();"
                "  await new Promise(r => setTimeout(r, 300)); a.pause(); const at = a.currentTime;"
                "  await new Promise(r => setTimeout(r, 400)); print(a.currentTime === at); a.play();"
                "}, {once: true});"
                "a.addEventListener('ended', () => print('ended'));")
            self.assertEqual(out.split(), ["true", "ended"])
            sound = sounding(samples, rate)
            # The pause is a stretch of silence inside the sound.
            windows = [loudness(sound[at:at + rate // 100]) for at in range(0, len(sound), rate // 100)]
            quiet = [i for i, level in enumerate(windows) if level < 0.001]
            first = quiet[0] if quiet else len(windows)
            self.assertGreater(sum(1 for i in quiet if first <= i < first + 30), 25)
            self.assertTrue(any(level > 0.1 for level in windows[first + 30:]))

    @unittest.skipUnless(sys.platform == "darwin", "reads audio with the AVFoundation codec")
    def test_removing_an_iframe_stops_the_sound_of_its_page(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages").mkdir()
            # The two pages play tones of different frequencies, whose loudness together does not depend on their
            # phases.
            (root / "pages" / "tone.wav").write_bytes(wave([(1000, 5)]))
            (root / "pages" / "other.wav").write_bytes(wave([(1500, 5)]))
            (root / "pages" / "child.html").write_text(
                "<iframe src=grandchild.html></iframe><audio id=a src=tone.wav></audio><script>"
                "a.addEventListener('canplay', async () => { await a.play(); parent.postMessage('on', '*'); });"
                "</script>")
            (root / "pages" / "grandchild.html").write_text("<audio id=a src=other.wav autoplay></audio>")
            written = root / "written.wav"
            result = self.run_page(root,
                "<div id=d><iframe src=child.html></iframe></div><script>"
                "addEventListener('message', async () => {"
                "  await new Promise(r => setTimeout(r, 500)); d.innerHTML = '';"
                "  await new Promise(r => setTimeout(r, 700)); print('removed');"
                "});</script>",
                "--media", "apple", "--audio", "memory", "--audio-write", str(written), "--virtual-time",
                "--timeout", "15000")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.strip(), "removed")
            samples, rate = played(written)
            # Both pages sound, which is louder than one tone.
            self.assertGreater(loudness(samples[rate // 4:rate // 2]), 0.4)
            # The sound ends at the removal, half a second after it began, though the page runs on for 0.7 seconds.
            self.assertAlmostEqual(len(sounding(samples, rate)) / rate, 0.5, delta=0.02)

    @unittest.skipUnless(sys.platform == "darwin", "reads audio with the AVFoundation codec")
    def test_a_playback_rate_keeps_the_pitch_unless_told_otherwise(self):
        with tempfile.TemporaryDirectory() as directory:
            out, samples, rate = self.run_audio(Path(directory), [(1000, 2)],
                "a.playbackRate = 2;a.addEventListener('ended', () => print('ended'));a.play();")
            self.assertEqual(out.strip(), "ended")
            sound = sounding(samples, rate)
            self.assertAlmostEqual(len(sound) / rate, 1, delta=0.3)
            self.assertAlmostEqual(frequency(sound[rate // 8:rate // 2], rate), 1000, delta=30)
        with tempfile.TemporaryDirectory() as directory:
            _, samples, rate = self.run_audio(Path(directory), [(1000, 2)],
                "a.preservesPitch = false;a.playbackRate = 2;a.play();")
            sound = sounding(samples, rate)
            self.assertAlmostEqual(frequency(sound[rate // 8:rate // 2], rate), 2000, delta=40)

    def test_a_local_page_loads_at_its_file_url_and_resolves_encoded_resources(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fixtures = root / "fixtures"
            fixtures.mkdir()
            (fixtures / "a #%.js").write_text("print('external', document.URL, document.baseURI);")
            result = self.run_page(root,
                "<base href='../fixtures/'><base href='../ignored/'><script "
                "src='./a%20%23%25.js?cache=1#fragment'></script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout.splitlines(), [
                "external %s %s/" % (url(root / "pages" / "test.html"), url(fixtures))])

    def test_a_resource_that_does_not_load_is_a_network_error_and_the_run_goes_on(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory), "<script src='missing.js?cache=1#fragment'></script>"
                                                    "<script src='https://elsewhere.test/script.js'></script>"
                                                    "<script>print('parsing goes on');</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "parsing goes on\n")

    def test_inline_syntax_error_keeps_html_line_and_parsing_continues(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html>\n<script>\nlet = ;\n</script>\n"
                                                   "<script>print('continued');</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "continued\n")
            self.assertIn("SyntaxError", result.stderr)
            self.assertIn(url(Path(directory) / "pages" / "test.html") + ":3", result.stderr)

    def test_an_error_listener_that_throws_is_reported_and_not_dispatched_again(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>let calls = 0;\n"
                                   "addEventListener('error', () => { ++calls; throw new Error('listener'); });\n"
                                   "setTimeout(() => print('calls', calls));\n"
                                   "throw new Error('script');</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "calls 1\n")
            self.assertIn("Error: listener", result.stderr)
            self.assertIn("Error: script", result.stderr)

    def test_insert_before_reads_an_undefined_child_as_null(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><body><p></p><script>const added = document.createElement('i');\n"
                                   "document.body.insertBefore(added, undefined);\n"
                                   "print(document.body.lastChild === added);</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "true\n")

    def test_a_run_that_times_out_still_writes_its_screenshot(self):
        with tempfile.TemporaryDirectory() as directory:
            screenshot = Path(directory) / "page.png"
            # A server that never answers holds the page's load open.
            with socket.create_server(("127.0.0.1", 0)) as server:
                port = server.getsockname()[1]
                result = self.run_page(Path(directory),
                                       f"<!doctype html><script src='http://127.0.0.1:{port}/'></script>",
                                       "--network", "--timeout", "200", "--screenshot", str(screenshot))
            self.assertEqual(result.returncode, 124, result.stderr)
            self.assertTrue(screenshot.exists())

    def test_frames_scrolled_past_what_showed_first_render_what_fresh_plans_render(self):
        # Rows whose bars fade in animations of their own, which the compositor plays at each frame, down a page that
        # scrolls by half the viewport a frame, past the rows that showed in the first frame.
        rows = "".join("<div class=row>row %d<i></i></div>" % i for i in range(60))
        source = ("<!doctype html><style>body { margin: 0 } .row { height: 40px; border-bottom: 1px solid gray }"
                  "i { display: inline-block; width: 200px; height: 12px; background: teal;"
                  " animation: fade 2s infinite } @keyframes fade { to { opacity: 0.5 } }</style>" + rows)
        with tempfile.TemporaryDirectory() as directory:
            screenshot = Path(directory) / "page.png"
            result = self.run_page(Path(directory), source, "--virtual-time", "--viewport", "400x300",
                                   "--scroll-frames", "6", "--screenshot", str(screenshot))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertNotIn("differs", result.stderr)
            # A run whose step reaches past the end of the page stops there, and its frames still match.
            result = self.run_page(Path(directory), source, "--virtual-time", "--viewport", "400x300",
                                   "--scroll-frames", "3", "--scroll-by", "0,2000", "--screenshot", str(screenshot))
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_a_snapshot_is_written_as_a_tagged_pdf_and_as_svg(self):
        with tempfile.TemporaryDirectory() as directory:
            pdf = Path(directory) / "page.pdf"
            svg = Path(directory) / "page.svg"
            result = self.run_page(Path(directory),
                                   "<!doctype html><html lang=en><title>T</title><h1>Heading</h1>"
                                   "<p>Some <a href='https://example.com/'>linked</a> text</p>",
                                   "--viewport", "400x300", "--snapshot", "--pdf", str(pdf), "--svg", str(svg))
            self.assertEqual(result.returncode, 0, result.stderr)
            written = pdf_text(pdf.read_bytes())
            self.assertTrue(written.startswith(b"%PDF-2.0\n"))
            self.assertTrue(pdf.read_bytes().endswith(b"%%EOF\n"))
            self.assertIn(b"/MediaBox [0 0 300 225]", written)
            self.assertIn(b"/StructTreeRoot", written)
            self.assertIn(b"/S /H1", written)
            self.assertIn(b"/URI (https://example.com/)", written)
            self.assertIn(b"/Lang (en)", written)
            drawing = svg.read_text()
            self.assertIn('width="400" height="300"', drawing)
            self.assertIn("<title>T</title>", drawing)
            self.assertIn('aria-label="Heading"', drawing)

    def test_markdown_is_titled_by_its_heading_and_takes_the_content_language_it_is_served_with(self):
        with tempfile.TemporaryDirectory() as directory:
            page = Path(directory) / "notes.md"
            page.write_text("# Field *notes*\n\nText.\n")
            pdf = Path(directory) / "notes.pdf"
            result = subprocess.run([SHELL, "--content-language", "en-GB", "--pdf", str(pdf), "--html", str(page)],
                                    capture_output=True, encoding="utf-8", timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            written = pdf_text(pdf.read_bytes())
            self.assertIn(b"/Lang (en-GB)", written)
            self.assertIn(b"/Title (Field notes)", written)
            # Without one, the document declares no language.
            result = subprocess.run([SHELL, "--pdf", str(pdf), "--html", str(page)], capture_output=True,
                                    encoding="utf-8", timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertNotIn(b"/Lang", pdf_text(pdf.read_bytes()))
            # A page at a URL takes its Content-Language from its response.
            result = subprocess.run([SHELL, "--content-language", "en", "--html", "https://example.com/"],
                                    capture_output=True, encoding="utf-8", timeout=10)
            self.assertNotEqual(result.returncode, 0)

    def test_a_printed_page_is_written_as_the_pages_of_its_page_boxes(self):
        with tempfile.TemporaryDirectory() as directory:
            pdf = Path(directory) / "page.pdf"
            svg = Path(directory) / "page.svg"
            result = self.run_page(Path(directory),
                                   "<!doctype html><html lang=en><style>@page { size: 400px 300px; margin: 20px }"
                                   "</style><h1>First</h1><p style='break-after: page'>One</p><h1>Second</h1>"
                                   "<p>Two</p>",
                                   "--pdf", str(pdf), "--svg", str(svg))
            self.assertEqual(result.returncode, 0, result.stderr)
            written = pdf_text(pdf.read_bytes())
            self.assertEqual(len(re.findall(rb"/Type /Page\b(?!s)", written)), 2)
            self.assertEqual(written.count(b"/MediaBox [0 0 300 225]"), 2)
            self.assertEqual(written.count(b"/S /H1"), 2)
            # SVG has no pages, so each page is an SVG document of its own, numbered from 1.
            self.assertFalse(svg.exists())
            first = (Path(directory) / "page-1.svg").read_text()
            second = (Path(directory) / "page-2.svg").read_text()
            self.assertFalse((Path(directory) / "page-3.svg").exists())
            self.assertIn('width="400" height="300"', first)
            self.assertIn('aria-label="First"', first)
            self.assertIn('width="400" height="300"', second)
            self.assertIn('aria-label="Second"', second)

    def test_inner_text_reads_the_rendered_text_of_an_element_that_is_rendered(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><div id=a>x   y<p>z</p><span style='display:none'>hidden</span>"
                                   "<span style='text-transform:uppercase'>u</span></div>"
                                   "<div id=b style='display:none'>x   y</div>"
                                   "<script>print(JSON.stringify(a.innerText), JSON.stringify(b.innerText));</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, '"x y\\n\\nz\\n\\nU" "x   y"\n')

    def test_html_elements_have_their_interfaces_and_factories(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><link id=l><div id=d></div><x-y id=c></x-y><blink id=u></blink>"
                                   "<script>print(d.constructor.name, c.constructor.name, u.constructor.name);\n"
                                   "print(new Audio('a.mp3').preload, new Option('t', 'v').value);\n"
                                   "print(l.relList.supports('STYLESHEET'), l.relList.supports('nope'));\n"
                                   "print(document instanceof HTMLDocument);\n"
                                   "let clicks = 0; d.onclick = () => { ++clicks; d.click(); }; d.click();\n"
                                   "print(clicks);</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), [
                "HTMLDivElement HTMLElement HTMLUnknownElement",
                "auto v",
                "true false",
                "true",
                "1",
            ])

    def test_a_select_and_its_options_collection_act_on_one_list(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><select id=s><option value=a>A</option>"
                                   "<optgroup><option>B  C</option></optgroup></select>"
                                   "<script>print(s.length, s.value, s.selectedIndex, s.options[1].text);\n"
                                   "s.value = 'B C'; print(s.selectedIndex);\n"
                                   "s.options.add(new Option('D', 'd'), 0); print(s[0].value, s.options[2].index);\n"
                                   "s.options.length = 1; print(s.length, s.selectedOptions.length);\n"
                                   "s[2] = new Option('E'); print(s.length, s[1].text === '');</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["2 a 0 B C", "1", "d 2", "1 1", "3 true"])

    def test_a_table_builds_from_script_and_orders_its_rows_by_section(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><table id=t></table>"
                                   "<script>t.createTFoot().insertRow().id = 'f';\n"
                                   "t.createTHead().insertRow().id = 'h';\n"
                                   "t.createTBody().insertRow().id = 'b';\n"
                                   "print([...t.rows].map((row) => row.id).join());\n"
                                   "const cell = t.rows[1].insertCell(); print(cell.cellIndex, cell.parentNode.rowIndex);\n"
                                   "t.createCaption(); print(t.firstChild.tagName); t.deleteRow(0);\n"
                                   "print(t.rows.length, t.tHead.rows.length);\n"
                                   "try { t.insertRow(9); } catch (e) { print(e.name); }</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["h,b,f", "0 1", "CAPTION", "2 0", "IndexSizeError"])

    def test_a_style_property_setter_runs_the_reactions_it_queues_before_it_returns(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><x-a id=x style='color: red'></x-a><script>const seen = [];\n"
                                   "customElements.define('x-a', class extends HTMLElement {\n"
                                   "  static get observedAttributes() { return ['style']; }\n"
                                   "  attributeChangedCallback(n, old, value) {\n"
                                   "    if (seen.length > 8) return;\n"
                                   "    seen.push(value);\n"
                                   "    if (old === null) this.style.opacity = '0.5';\n"
                                   "    if (old !== value) this.style = value;\n"
                                   "  }\n"
                                   "});\n"
                                   "print(seen.length);</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "5\n")

    def test_a_javascript_url_runs_in_the_page_and_a_string_result_replaces_the_document(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><a id=a href=\"javascript:print('ran%20it'),void%200\"></a>"
                                   "<a id=b href=\"javascript:'<script>print(1+1)</script>'\"></a>"
                                   "<script>a.click(); print('first');\n"
                                   "setTimeout(() => b.click());</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["first", "ran it", "2"])

    def test_an_iframe_source_runs_a_javascript_url_in_its_about_blank(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><iframe src=\"javascript:parent.print(location.href)\"></iframe>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "about:blank\n")

    def test_a_location_assignment_while_the_parent_parses_navigates_the_iframe(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><iframe id=i src=\"about:blank\"></iframe><script>\n"
                                   "i.contentWindow.location = \"javascript:parent.print('arrived')\";</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "arrived\n")

    def test_an_inserted_iframe_fires_load_at_once_for_about_blank_and_after_its_javascript_url(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><body><script>\n"
                                   "const blank = document.createElement('iframe');\n"
                                   "blank.onload = () => print('blank load');\n"
                                   "document.body.append(blank);\n"
                                   "print('blank inserted');\n"
                                   "const script = document.createElement('iframe');\n"
                                   "script.src = \"javascript:parent.print('script ran')\";\n"
                                   "script.onload = () => print('script load');\n"
                                   "document.body.append(script);\n"
                                   "print('script inserted');</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(),
                             ["blank load", "blank inserted", "script inserted", "script ran", "script load"])

    def test_messages_to_frames_are_handled_in_the_order_they_were_posted(self):
        with tempfile.TemporaryDirectory() as directory:
            echo = "<script>onmessage = e => parent.postMessage(e.data, '*');</script>"
            result = self.run_page(Path(directory),
                                   "<!doctype html><iframe srcdoc=\"%s\"></iframe><iframe srcdoc=\"%s\"></iframe>"
                                   "<script>\n"
                                   "onmessage = e => print(e.data);\n"
                                   "onload = () => { window[1].postMessage('second', '*');"
                                   " window[0].postMessage('first', '*'); };</script>" % (echo, echo))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["second", "first"])

    def test_pages_that_fetch_without_end_while_the_clock_stands_end_as_a_deadline_ends_them(self):
        # Each fetch follows the last at once, so the virtual clock never moves, and the run ends at a count of fetches
        # rather than at the deadline on the system's clock.
        with tempfile.TemporaryDirectory() as directory:
            (Path(directory) / "pages").mkdir()
            (Path(directory) / "pages" / "empty.txt").write_text("")
            start = time.monotonic()
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>function poll() { fetch('empty.txt').then(poll); }\n"
                                   "poll();</script>", "--virtual-time", "--timeout", "60000")
            self.assertEqual(result.returncode, 124, result.stderr)
            self.assertIn("fetches while the virtual clock stood", result.stderr)
            self.assertLess(time.monotonic() - start, 10)

    def test_each_document_that_replaces_a_frames_document_takes_a_frame_on_the_virtual_clock(self):
        # The frame's load handler navigates it again, 60 times, to a document that needs no fetch, so only the commits
        # move the clock, and each that replaces a document moves it a frame's interval.
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><iframe></iframe><script>\n"
                                   "const frame = document.querySelector('iframe'); let loads = 0;\n"
                                   "frame.onload = () => { if (++loads < 61) frame.src = 'about:blank';\n"
                                   "  else print(performance.now()); };\n"
                                   "frame.src = 'about:blank';</script>", "--virtual-time")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertGreaterEqual(float(result.stdout), 60 * 1000 / 60)
            self.assertLess(float(result.stdout), 60 * (1000 / 60 + 2))

    def test_a_chain_of_timers_at_no_delay_moves_the_virtual_clock_to_the_timers_that_wait(self):
        # Each timer sets the next from a promise's reaction, which no nesting clamps, so only the tasks move the clock.
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>let spins = 0;\n"
                                   "const spin = () => new Promise(resolve => setTimeout(resolve, 0)).then(() => {\n"
                                   "  if (++spins < 5000) spin(); });\n"
                                   "spin(); setTimeout(() => print(spins), 2000);</script>", "--virtual-time")
            self.assertEqual(result.returncode, 0, result.stderr)
            # The first thousand tasks take no time, and each after them a millisecond, less what the page's own start
            # takes.
            self.assertGreater(int(result.stdout), 2950)
            self.assertLessEqual(int(result.stdout), 3000)

    def test_pages_whose_own_work_moves_the_virtual_clock_past_its_deadline_end_at_it(self):
        # No wait comes before the deadline, since each message posts the next, and a chain of tasks moves the clock.
        # The deadline on the system's clock is far past the time that the tasks up to the virtual one take, which are
        # cheap: a chain of loads that moves the clock as far takes a debug build most of that deadline.
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>\n"
                                   "const channel = new MessageChannel();\n"
                                   "channel.port1.onmessage = () => channel.port2.postMessage(0);\n"
                                   "channel.port2.postMessage(0);</script>", "--virtual-time", "--timeout", "10000")
            self.assertEqual(result.returncode, 124, result.stderr)
            self.assertNotIn("timing:", result.stderr)

    def test_a_javascript_url_decodes_invalid_utf8_as_replacement_characters(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><a id=a href=\"javascript:print('%FF'.codePointAt(0))\"></a>"
                                   "<script>a.click();</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "65533\n")

    def test_a_top_level_navigation_to_another_origin_clears_the_window_name(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>name = 'kept'; print(name);\n"
                                   "location = \"data:text/html,<script>print('[' + name + ']')</scr\" + \"ipt>\";"
                                   "</script>", "--network")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["kept", "[]"])

    def test_a_hyperlink_target_chooses_a_named_browsing_context(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><base target=f><iframe id=first name=f></iframe><iframe id=g></iframe>"
                                   "<a id=a href=\"javascript:parent.print(name)\"></a><script>\n"
                                   "print(first.contentWindow.name, name === '');\n"
                                   "g.contentWindow.name = 'second'; a.click();\n"
                                   "a.target = 'second'; a.click();</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["f true", "f", "second"])

    def test_the_performance_timeline_keeps_entries_and_reports_the_navigation(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>const a = performance.mark('a', {startTime: 1, detail: {n: 5}});\n"
                                   "const found = performance.getEntriesByName('a')[0];\n"
                                   "print(found === a, found.detail.n, found.detail === a.detail);\n"
                                   "const m = performance.measure('m', 'a', 'a'); print(m.name, m.duration, m.detail);\n"
                                   "const nav = performance.getEntriesByType('navigation')[0];\n"
                                   "print(nav.entryType, nav.type, nav.initiatorType, nav.loadEventEnd);\n"
                                   "print(performance.timing.navigationStart > 0, performance.timing.loadEventEnd);\n"
                                   "print(PerformanceObserver.supportedEntryTypes === PerformanceObserver.supportedEntryTypes);\n"
                                   "for (const call of [() => performance.mark('navigationStart'),\n"
                                   "    () => performance.measure('x', 'nope'),\n"
                                   "    () => performance.measure('x', 'navigationStart', 'loadEventEnd')]) {\n"
                                   "  try { call(); } catch (e) { print(e.name); }\n"
                                   "}\n"
                                   "new PerformanceObserver((list, o, options) => {\n"
                                   "  print('seen', list.getEntries().map((e) => e.name).join(), options.droppedEntriesCount);\n"
                                   "  o.disconnect();\n"
                                   "}).observe({type: 'mark', buffered: true});</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), [
                "true 5 true",
                "m 0 null",
                "navigation navigate navigation 0",
                "true 0",
                "true",
                "SyntaxError",
                "SyntaxError",
                "InvalidAccessError",
                "seen a 0",
            ])

    def test_a_page_exits_with_reads_and_messages_still_queued(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>const reader = new FileReader();\n"
                                   "const blob = new Blob(['a']);\n"
                                   "reader.onloadend = () => reader.readAsText(blob);\n"
                                   "reader.readAsText(blob);\n"
                                   "const {port1, port2} = new MessageChannel();\n"
                                   "port1.onmessage = () => port2.postMessage(1);\n"
                                   "port2.postMessage(1);\n"
                                   "print('running');</script>", "--timeout", "300")
            self.assertEqual(result.stdout.splitlines(), ["running"])

    def test_a_page_that_times_out_with_element_promises_waiting_is_torn_down(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><video></video><img><script>\n"
                                   "document.querySelector('video').play().then(() => print('played'));\n"
                                   "document.querySelector('img').decode().catch(() => {});\n"
                                   "print('running');\n"
                                   "for (;;) {}</script>", "--timeout", "300")
            self.assertEqual(result.returncode, 124, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["running"])

    def test_the_timeout_interrupts_a_script_that_never_returns(self):
        with tempfile.TemporaryDirectory() as directory:
            started = time.monotonic()
            result = self.run_page(Path(directory), "<!doctype html><script>print('running'); for (;;) {}</script>",
                                   "--timeout", "300")
            self.assertEqual(result.returncode, 124, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["running"])
            self.assertLess(time.monotonic() - started, 5)

    def test_the_timeout_ends_a_virtual_clock_that_would_pass_it(self):
        # A page that polls for what never comes, as a test that waits on a condition does, stops once its wait would
        # take the virtual clock past a multiple of its deadline of ten seconds, without spending ten seconds of the
        # system's.
        with tempfile.TemporaryDirectory() as directory:
            started = time.monotonic()
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>let ticks = 0;\n"
                                   "function poll() {\n"
                                   "  if (++ticks % 10 == 0) print(performance.now());\n"
                                   "  setTimeout(poll, 100);\n"
                                   "}\n"
                                   "poll();</script>", "--virtual-time", "--timeout", "10000")
            self.assertEqual(result.returncode, 124, result.stderr)
            times = [float(line) for line in result.stdout.splitlines()]
            self.assertTrue(times and 10000 < max(times) <= 100000, times)
            self.assertLess(time.monotonic() - started, 5)

    def test_a_virtual_clock_moves_for_a_task_that_waits_for_it(self):
        # A script that loops until time has passed ends, and the timer that falls due meanwhile runs after it, while a
        # task that reads the clock a few times sees it stand.
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>\n"
                                   "setTimeout(() => print('timer', performance.now() >= 50), 20);\n"
                                   "const start = performance.now();\n"
                                   "print('stands', performance.now() == start);\n"
                                   "while (performance.now() - start < 50) {}\n"
                                   "print('waited');</script>", "--virtual-time", "--timeout", "10000")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["stands true", "waited", "timer true"])

    def test_a_frame_navigated_to_about_blank_loads_in_a_task_of_its_own(self):
        # A load handler that navigates its iframe to about:blank again is not run again inside itself.
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>let loads = 0, depth = 0;\n"
                                   "const iframe = document.createElement('iframe');\n"
                                   "iframe.onload = () => {\n"
                                   "  print('load', ++loads, 'depth', ++depth);\n"
                                   "  if (loads < 3) iframe.src = 'about:blank';\n"
                                   "  --depth;\n"
                                   "};\n"
                                   "document.documentElement.appendChild(iframe);\n"
                                   "print('appended');</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(),
                             ["load 1 depth 1", "appended", "load 2 depth 1", "load 3 depth 1"])

    def test_what_script_holds_of_a_discarded_frame_stays_usable_after_the_frame_is_destroyed(self):
        # Each navigation and the removal discard a frame's browsing context, which a later task destroys, while the
        # window, document, nodes and functions that script holds of it live on, closed.
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>const held = [];\n"
                                   "const iframe = document.createElement('iframe');\n"
                                   "iframe.onload = () => {\n"
                                   "  const w = iframe.contentWindow;\n"
                                   "  const d = iframe.contentDocument;\n"
                                   "  w.f = () => d.body ? d.body.childNodes.length : -1;\n"
                                   "  held.push({w, d, f: w.f, div: d.createElement('div')});\n"
                                   "  if (held.length < 20) setTimeout(() => iframe.src = 'about:blank', 0);\n"
                                   "  else setTimeout(() => { iframe.remove(); setTimeout(check, 0); }, 0);\n"
                                   "};\n"
                                   "function check() {\n"
                                   "  let used = 0;\n"
                                   "  for (const h of held) {\n"
                                   "    h.div.textContent = 'x';\n"
                                   "    h.d.documentElement && h.d.documentElement.appendChild(h.div);\n"
                                   "    used += typeof h.f() == 'number' && h.w.closed !== undefined ? 1 : 0;\n"
                                   "  }\n"
                                   "  print('used', used);\n"
                                   "}\n"
                                   "document.documentElement.appendChild(iframe);</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["used 20"])

    def test_messages_and_frames_outlive_the_windows_that_navigations_replace(self):
        # Each load navigates the page while its frames navigate themselves and post to it, so that messages wait on
        # windows that navigations replace and frames outlive their parents' windows, until a collection frees them.
        with tempfile.TemporaryDirectory() as directory:
            frame = ("<script>onmessage = () => { for (let i = 0; i < 20; ++i) location.href = location.href; "
                     "parent.postMessage('x', '*'); }</script>")
            result = self.run_page(Path(directory),
                                   "<!doctype html><iframe src=\"data:text/html,%s\"></iframe><iframe srcdoc=\"%s\">"
                                   "</iframe><script>\n"
                                   "const load = Number(location.search.slice(1));\n"
                                   "for (let i = 0; i < 20 && load < 8; ++i) location.href = '?' + (load + 1);\n"
                                   "onload = () => {\n"
                                   "  frames[0].postMessage('go', '*');\n  frames[1].postMessage('go', '*');\n"
                                   "  if (load == 8) print('loaded', load);\n"
                                   "};</script>" % (frame, frame))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["loaded 8"])

    def test_a_resize_observer_measures_an_svg_element_by_its_bounding_box(self):
        # An SVG element without a CSS box is observed at its bounding box, and a change to its geometry is delivered
        # by the next rendering update.
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><svg width=100 height=100><circle cx=10 cy=10 r=5 /></svg><script>\n"
                                   "const circle = document.querySelector('circle');\n"
                                   "let step = 0;\n"
                                   "new ResizeObserver(entries => {\n"
                                   "  const e = entries[0];\n"
                                   "  print(performance.now(), e.contentRect.width, e.borderBoxSize[0].inlineSize);\n"
                                   "  if (step++ == 0) requestAnimationFrame(() => circle.setAttribute('r', 10));\n"
                                   "}).observe(circle);\n"
                                   "</script>", "--virtual-time", "--timeout", "10000")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["16.6 10 10", "33.3 20 20"])

    def test_a_page_exits_with_a_performance_observer_still_registered(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>new PerformanceObserver(() => {}).observe({type: 'mark'});\n"
                                   "print('registered');</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["registered"])

    def test_a_message_channel_transfers_a_port_and_buffers_between_realms(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><iframe srcdoc=\"<script>onmessage = e => {"
                                   "e.ports[0].postMessage(new Uint8Array(e.data.buffer).length);"
                                   "};</script>\"></iframe><script>\n"
                                   "onload = () => {\n"
                                   "const channel = new MessageChannel();\n"
                                   "channel.port1.onmessage = e => print('reply', e.data);\n"
                                   "const buffer = new ArrayBuffer(4);\n"
                                   "window[0].postMessage({buffer}, '*', [channel.port2, buffer]);\n"
                                   "print(window.length, buffer.byteLength);\n"
                                   "};</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["1 0", "reply 4"])

    def test_test_utils_gc_collects_the_heap_before_its_promise_resolves(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>\n"
                                   "print(Object.prototype.toString.call(TestUtils), Object.keys(window).includes("
                                   "'TestUtils'), TestUtils.gc.length);\n"
                                   "const weakRef = () => new WeakRef({});\n"
                                   "const alive = ref => ref.deref() !== undefined;\n"
                                   "setTimeout(async () => {\n"
                                   "const ref = weakRef();\n"
                                   "print(alive(ref));\n"
                                   "await TestUtils.gc();\n"
                                   "print(!alive(ref));\n"
                                   "});</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["[object TestUtils] false 0", "true", "true"])

    def test_structured_clone_keeps_graphs_and_rejects_what_it_cannot_serialize(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>\n"
                                   "const o = {get a() { return 7; }, m: new Map([[1, 2]]), e: new RangeError('x')};\n"
                                   "o.self = o;\n"
                                   "const c = structuredClone(o);\n"
                                   "print(c.a, c.m.get(1), c.e instanceof RangeError, c.e.message, c.self === c);\n"
                                   "try { structuredClone(() => 1); } catch (e) { print(e.name); }\n"
                                   "</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["7 2 true x true", "DataCloneError"])

    def test_an_idle_callback_runs_after_other_work_and_a_cancelled_one_does_not(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>\n"
                                   "requestIdleCallback(d => print('idle', d.didTimeout, d.timeRemaining() > 0));\n"
                                   "cancelIdleCallback(requestIdleCallback(() => print('cancelled')));\n"
                                   "setTimeout(() => print('timer'));\n"
                                   "</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["timer", "idle false true"])

    def test_atomics_wait_async_settles_by_a_notify_or_by_its_timeout_as_a_timer(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><script>\n"
                                   "const shared = new Int32Array(new SharedArrayBuffer(8));\n"
                                   "const notified = Atomics.waitAsync(shared, 0, 0);\n"
                                   "const timed = Atomics.waitAsync(shared, 1, 0, 20);\n"
                                   "notified.value.then(v => print('notified', v));\n"
                                   "timed.value.then(v => print('timed', v, performance.now() >= 20));\n"
                                   "print('woken', Atomics.notify(shared, 0));\n"
                                   "</script>", "--virtual-time")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["woken 1", "notified ok", "timed timed-out true"])

    def test_the_virtual_clock_gives_every_run_the_same_times_and_order(self):
        # The frames and the timer read times that are whole multiples of the frame interval and the delay. A clock
        # that started at the system's time would round them by the system's uptime instead.
        page = ("<!doctype html><script>\n"
                "const seen = [];\n"
                "let frames = 0;\n"
                "function frame(t) {\n"
                "  seen.push('frame ' + t);\n"
                "  if (frames == 2)\n"
                "    setTimeout(() => seen.push('timer ' + performance.now()), 50);\n"
                "  if (++frames < 7)\n"
                "    requestAnimationFrame(frame);\n"
                "  else\n"
                "    print(seen.join(' '));\n"
                "}\n"
                "requestAnimationFrame(frame);\n"
                "</script>")
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory), page, "--virtual-time")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.strip(), "frame 16.6 frame 33.3 frame 50 frame 66.6 frame 83.3 timer 100 "
                                                    "frame 100 frame 116.6")

    def test_template_contents_are_inert_and_their_observers_still_run(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                                   "<!doctype html><template id=t><x-e a=1></x-e></template><script>\n"
                                   "customElements.define('x-e', class extends HTMLElement {\n"
                                   "constructor() { super(); print('constructed'); }});\n"
                                   "const c = t.content;\n"
                                   "print(c.ownerDocument !== document, c.ownerDocument.defaultView);\n"
                                   "c.cloneNode(true);\n"
                                   "new MutationObserver(r => print('records', r.length)).observe(c, {subtree: true, attributes: true});\n"
                                   "c.firstChild.setAttribute('a', '2');\n"
                                   "document.importNode(c, true);\n"
                                   "</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["true null", "constructed", "records 1"])

    def test_modules_defer_resolve_imports_and_share_external_instances(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            modules = root / "modules"
            modules.mkdir()
            (modules / "dep #.js").write_text("export const value = 42; print('dependency');")
            (modules / "entry.js").write_text(
                "import {value} from './dep%20%23.js?version=1';print('entry', value, "
                "import.meta.url); export {value};")
            result = self.run_page(root,
                "<base href='../modules/'><script type='module'>import {value} from "
                "'./entry.js';print('inline', value, document.getElementById('later').id, "
                "import.meta.url);</script><script nomodule>throw new Error('nomodule "
                "executed');</script><script>print('classic');</script><div "
                "id='later'></div><script type='module' src='entry.js'></script><script "
                "type='module'>print('second inline');</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout.splitlines(), ["classic", "dependency",
                "entry 42 " + url(modules / "entry.js"),
                "inline 42 later " + url(modules) + "/", "second inline"])

    def test_module_cycles_and_dynamic_import(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "a.js").write_text("import {b} from './b.js'; export function a() { return 20; "
                                       "}export const value = b(); print('a');")
            (root / "b.js").write_text("import {a} from './a.js'; export function b() { return a() "
                                       "+ 22; }")
            result = self.run_page(root, "<script type='module'>"
                "const first = await import('../a.js'); const second = await "
                "import('../a.js');print(first.value, first === second);</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout.splitlines(), ["a", "42 true"])

    def test_top_level_await_allows_later_modules_and_timers_before_load(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<script>let resolve; const ready = new Promise(r => resolve = "
                "r);window.addEventListener('load', () => print('load'));</script><script "
                "type='module'>await ready; print('resumed');await new Promise(r => setTimeout(r, "
                "0)); print('timer');</script><script type='module'>print('resolver'); "
                "resolve();</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout.splitlines(), ["resolver", "resumed", "timer", "load"])

    def test_module_errors_report_and_do_not_skip_later_modules(self):
        # Neither a resource that does not load nor an author error fails the run.
        cases = [("import 'bare-name';", "'bare-name'", 0),
                 ("export const broken = ;", "SyntaxError", 0),
                 ("await Promise.reject(new Error('rejected module'));", "rejected module", 0)]
        for script, diagnostic, returncode in cases:
            with self.subTest(script=script), tempfile.TemporaryDirectory() as directory:
                result = self.run_page(Path(directory),
                    "<script>window.addEventListener('error', e => print('error', "
                    "e.type));</script><script type='module'>" + script + "</script>"
                    "<script type='module'>print('continued');</script>")
                self.assertEqual(result.returncode, returncode, result.stderr)
                self.assertIn(diagnostic, result.stderr)
                self.assertIn("continued", result.stdout.splitlines())
                self.assertIn("error error", result.stdout.splitlines())

    def test_module_that_does_not_load_fires_error_at_its_script(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "a.js").write_text("import './missing.js'; print('a');")
            result = self.run_page(root,
                "<script type='module' onerror=\"print('missing')\">import '../missing.js';</script>"
                "<script type='module' src='../a.js' onerror=\"print('a missing')\"></script>"
                "<script type='module'>print('continued');</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["missing", "a missing", "continued"])

    def test_unsettled_module_cannot_report_a_successful_load(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<script>window.addEventListener('load', () => print('load'));</script><script "
                "type='module'>await new Promise(() => {});</script>")
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, "")
            self.assertIn("module evaluation is pending", result.stderr)

    def test_module_maps_are_per_document(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            arguments = []
            for name in ("first", "second"):
                folder = root / name
                folder.mkdir()
                (folder / "entry.js").write_text("print('" + name + "');")
                page = folder / "page.html"
                page.write_text("<script type='module' src='entry.js'></script>")
                arguments += ["--html", str(page)]
            result = run_shell(arguments)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout.splitlines(), ["first", "second"])

    def test_async_module_can_execute_before_parsing_finishes(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<script type='module' async>print(document.getElementById('later') === "
                "null);</script><div id='later'></div><script "
                "type='module'>print(document.getElementById('later').id);</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout.splitlines(), ["true", "later"])

    def test_deferred_classic_and_module_scripts_keep_document_order(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "deferred.js").write_text("print('deferred', "
                                              "document.getElementById('later').id);")
            result = self.run_page(root,
                "<script defer src='../deferred.js'></script><script "
                "type='module'>print('module');</script><script defer>print('inline "
                "classic');</script><div id='later'></div>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout.splitlines(),
                             ["inline classic", "deferred later", "module"])

    def test_inline_module_identity_cannot_shadow_a_resource_url(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<script type='module'>try { await import(document.URL + '#inline-module-1'); "
                "print('unexpected'); }catch (error) { print(error.name); }</script>")
            # The import fetches the document, which is not JavaScript.
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout, "TypeError\n")


    def test_rejections_no_handler_took_are_notified_after_the_checkpoint(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<script>addEventListener('unhandledrejection', e => {  print('unhandled', "
                "e.reason.message); if (e.reason.message === 'kept') e.preventDefault(); "
                "});Promise.reject(new Error('kept'));Promise.reject(new "
                "Error('handled')).catch(() => print('caught'));Promise.reject(new "
                "Error('reported'));</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(),
                             ["caught", "unhandled kept", "unhandled reported"])
            self.assertIn("reported", result.stderr)
            self.assertNotIn("kept", result.stderr)

    def test_event_handler_content_attributes_compile_in_their_element_scope(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<body onload=\"print('load', this === window)\"><div id=d onclick=\"print(id, "
                "event.type); return false\"></div><script>const d = "
                "document.getElementById('d');print(d.dispatchEvent(new Event('click', "
                "{cancelable: true})), typeof d.onclick);d.removeAttribute('onclick'); "
                "print(d.onclick);</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(),
                             ["d click", "false function", "null", "load true"])

    def test_iframes_run_scripts_in_their_own_windows_and_load_before_the_page(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages").mkdir()
            (root / "pages" / "child.html").write_text(
                "<p id=p>child</p><script>print('child', location.href, parent !== window, top === "
                "parent)</script>")
            result = self.run_page(root,
                "<iframe id=f src='child.html'></iframe><iframe id=g srcdoc='<b>x</b>'></iframe>"
                "<script>const f = document.getElementById('f');"
                "f.onload = () => print('frame load', f.contentDocument.getElementById('p').textContent, "
                "f.contentWindow.parent === window);"
                "onload = () => { const g = document.getElementById('g'); g.onload = () => "
                "print('removed load');"
                "  g.remove(); print('page load', g.contentWindow); };</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), [
                "child %s true true" % url(root / "pages" / "child.html"), "frame load child true",
                "page load null"])

    def test_images_load_in_tasks_before_the_page_and_a_new_source_supersedes_the_old(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages").mkdir()
            # A valid PNG of 3 by 2 pixels, which the engine decodes. The image without a source fails in a task before
            # the fetched images arrive.
            (root / "pages" / "a.png").write_bytes(png(3, 2))
            result = self.run_page(root,
                "<img src=a.png onload=\"print('load', naturalWidth, naturalHeight, "
                "complete)\"><img src=missing.png onerror=\"print('error', "
                "currentSrc)\"><script>const i = new Image(); i.src = 'a.png'; i.onload = () => "
                "print('superseded');i.src = ''; i.onerror = () => print('empty');onload = () => "
                "print('page load');</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), [
                "empty", "load 3 2 true", "error " + url(root / "pages") + "/missing.png",
                "page load"])

    def test_an_input_that_becomes_an_image_button_keeps_a_box_that_is_not_replaced(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            # Once a text field's box is rendered, it stays an element's box when the input changes to the image state.
            result = self.run_page(root,
                "<body><script>const b = document.createElement('input'); document.body.appendChild(b);"
                "requestAnimationFrame(() => requestAnimationFrame(() => { b.type = 'image';"
                "requestAnimationFrame(() => requestAnimationFrame(() => print('rendered'))); }));</script>",
                "--verify", "--virtual-time")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["rendered"])
            self.assertNotIn("render verify", result.stderr)

    def test_focus_moves_with_events_retargeted_out_of_shadow_trees(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<input id=a><div id=host></div><input id=b onblur=\"c.focus()\"><input "
                "id=c><script>for (const type of ['focus', 'blur']) addEventListener(type, e => {  "
                "if (e.target !== window) print(type, e.target.id, e.relatedTarget && "
                "e.relatedTarget.id); }, true);const shadow = host.attachShadow({mode: 'open', "
                "delegatesFocus: true});shadow.innerHTML = '<input id=inner>';a.focus(); "
                "host.focus();print(document.activeElement.id, shadow.activeElement.id, "
                "host.matches(':focus'));b.focus(); a.focus(); "
                "print(document.activeElement.id);</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), [
                "focus a null", "blur a host", "focus host a", "host inner true",
                "blur host b", "focus b host", "blur b a", "focus c null", "c"])

    def test_xml_pages_parse_as_xml_with_html_and_svg_scripts(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            page = root / "pages" / "test.svg"
            page.parent.mkdir()
            page.write_text(
                "<svg xmlns='http://www.w3.org/2000/svg' "
                "xmlns:h='http://www.w3.org/1999/xhtml'><h:script>print(document.contentType, "
                "document.documentElement instanceof "
                "SVGElement)</h:script><script><![CDATA[print(1 < 2 && "
                "document.createElement('DIV').localName)]]></script></svg>")
            result = run_shell(["--html", str(page)])
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["image/svg+xml true", "DIV"])

            page.write_text("<svg><a></svg>")
            result = run_shell(["--html", str(page)])
            self.assertEqual(result.returncode, 1)
            self.assertIn("an end tag does not match the element it closes", result.stderr)

    def test_post_message_crosses_windows_with_the_incumbent_window_as_its_source(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<iframe id=f srcdoc=\"<script>onmessage = e => { print('child', e.data.x, "
                "e.source === parent);  e.source.postMessage([e.data.x + 1], '*'); "
                "};</script>\"></iframe><script>onmessage = e => print('parent', e.data[0], "
                "e.source === f.contentWindow);onload = () => { f.contentWindow.postMessage({x: "
                "1}, '*');  f.contentWindow.postMessage({x: 9}, 'http://elsewhere.test');  try { "
                "postMessage(() => 0, '*'); } catch (e) { print(e.name); } };</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(),
                             ["DataCloneError", "child 1 true", "parent 2 true"])

    def test_document_write_parses_where_the_parser_is_or_into_a_document_it_opens(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<script>document.write('<p id=a>inline</p>')</script><iframe id=f></iframe>"
                "<script>const d = f.contentWindow.document; "
                "print(document.getElementById('a').textContent, d.open() === d);"
                "d.write('<di'); d.write('v "
                "id=x>text</div><script>print(document.getElementById(\\'x\\').textContent)<\\/script>');"
                "d.close(); print(d.body.innerHTML.startsWith('<div id=\"x\">text</div>'));"
                "try { document.implementation.createDocument(null, 'x').write('y'); } catch (e) { "
                "print(e.name); }"
                "onload = () => { document.write('<p>late</p>'); document.close(); "
                "print(document.body.innerHTML); };</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(),
                             ["inline true", "text", "true", "InvalidStateError", "<p>late</p>"])

    def test_document_timelines_follow_rendering_updates_from_the_window_time_origin(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<script>const start = document.timeline.currentTime;print(performance instanceof "
                "EventTarget, start >= 0, document.timeline === "
                "document.timeline);requestAnimationFrame(() => requestAnimationFrame(time => {  "
                "print(document.timeline.currentTime > start, document.timeline.currentTime === "
                "time,        time <= performance.now(), new DocumentTimeline({originTime: "
                "5}).currentTime === time - 5,        new DOMParser().parseFromString('', "
                "'text/html').timeline.currentTime); }));</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(),
                             ["true true true", "true true true true null"])

    def test_slots_assign_by_name_or_by_hand_and_signal_their_changes(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<div id=host><span slot=a id=sa>A</span><b id=d>B</b></div><script>"
                "const s = host.attachShadow({mode: 'open'}); s.innerHTML = '<slot "
                "name=a></slot><slot></slot>';" "const [a, rest] = s.querySelectorAll('slot');"
                "s.addEventListener('slotchange', e => print('slotchange', e.target.name || "
                "'default'));" "print(a.assignedNodes()[0] === sa, d.assignedSlot === rest, "
                "a.matches(':has-slotted'));"
                "d.addEventListener('click', e => print(e.composedPath().includes(rest)));"
                "d.dispatchEvent(new Event('click', {composed: true}));"
                "sa.slot = 'b'; print(a.assignedNodes().length, a.matches(':has-slotted'));"
                "const m = document.createElement('div'); m.innerHTML = '<p>1</p>';"
                "const ms = m.attachShadow({mode: 'open', slotAssignment: 'manual'}); ms.innerHTML "
                "= '<slot></slot>';"
                "print(ms.firstChild.assignedNodes().length); ms.firstChild.assign(m.firstChild);"
                "print(ms.firstChild.assignedNodes().length);</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), [
                "true true true", "true", "0 false", "0", "1", "slotchange a",
                "slotchange default"])

    def test_custom_elements_upgrade_construct_and_react_to_their_changes(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.run_page(Path(directory),
                "<my-el id=a foo=1></my-el><script>const log = "
                "[];print(a.matches(':defined'));class MyEl extends HTMLElement {  static "
                "observedAttributes = ['foo'];  constructor() { super(); log.push('ctor'); }  "
                "connectedCallback() { log.push('connected'); this.internals = "
                "this.attachInternals(); }  disconnectedCallback() { log.push('disconnected'); }  "
                "attributeChangedCallback(n, o, v) { log.push(n + ' ' + o + ' ' + v); } "
                "}customElements.whenDefined('my-el').then(c => print('defined', c === "
                "MyEl));customElements.define('my-el', MyEl);print(log.join(), a instanceof MyEl, "
                "a.matches(':defined'));a.setAttribute('foo', '2'); "
                "a.internals.states.add('on');print(log.at(-1), a.matches(':state(on)'));const b = "
                "document.createElement('my-el'); document.body.append(b); b.remove();print(b "
                "instanceof MyEl, log.slice(-3).join());try { new HTMLElement(); } catch (e) { "
                "print(e.name); }const d = document.createElement('div'); d.innerHTML = "
                "'<my-el></my-el>';print(d.firstChild instanceof MyEl, "
                "customElements.getName(MyEl));</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), [
                "false", "ctor,foo null 1,connected true true", "foo 1 2 true",
                "true ctor,connected,disconnected", "TypeError", "true my-el", "defined true"])

    def test_media_elements_load_their_metadata_and_play_their_timeline(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages").mkdir()
            (root / "pages" / "clip.mp4").write_bytes(mp4(2, 320, 240))
            result = self.run_page(root,
                "<video id=v muted></video><script>const log = [];for (const e of "
                "['loadedmetadata', 'canplay', 'play', 'playing', 'seeking', 'seeked', 'pause', "
                "'error'])  v.addEventListener(e, () => log.push(e));print(v.paused, v.muted, "
                "v.matches(':paused'), v.matches(':muted'), "
                "v.canPlayType('video/mp4'));v.addEventListener('canplay', async () => {  "
                "print(v.duration, v.videoWidth, v.videoHeight, v.readyState, v.seekable.end(0));  "
                "await v.play(); print(v.matches(':playing'), v.paused);  "
                "v.addEventListener('seeking', () => print(v.matches(':seeking')), {once: true});  "
                "v.addEventListener('seeked', () => { v.pause(); print(v.currentTime.toFixed(2), "
                "log.join()); }, {once: true});  v.currentTime = 1.5; }, {once: true});v.src = "
                "'clip.mp4';const bad = document.createElement('audio'); "
                "document.body.append(bad); bad.src = 'missing.mp4';bad.play().catch(e => "
                "print(e.name, bad.error.code));</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), [
                "true true true true maybe", "2 320 240 4 2", "NotSupportedError 4", "true false",
                "true", "1.50 loadedmetadata,canplay,play,playing,seeking,seeked"])

    def test_a_page_opens_a_popup_that_messages_its_opener_and_closes_it(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages").mkdir()
            (root / "pages" / "popup.html").write_text(
                "<p>popup</p><script>opener.postMessage(name, '*');"
                "addEventListener('message', e => { if (e.data == 'close') close(); });</script>")
            result = self.run_page(root,
                "<script>const popup = open('popup.html', 'child');"
                "print(popup.closed, popup.opener === window, popup.name);"
                "addEventListener('message', e => {"
                "  print(e.data, e.source === popup, popup.document.querySelector('p').textContent,"
                "        open('', 'child') === popup);"
                "  popup.postMessage('close', '*');"
                "  setTimeout(() => { print(popup.closed); stopRun(); }, 50); });</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            # The popup's WindowProxy follows its navigation from about:blank to popup.html, open('', 'child') finds the
            # same popup by its name, and the popup's own close() closes it.
            self.assertEqual(result.stdout.splitlines(),
                             ["false true child", "child true popup true", "true"])

    def test_the_view_of_an_iframe_that_sent_input_is_destroyed_with_the_iframes_page(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages").mkdir()
            (root / "pages" / "frame.html").write_text(
                "<script>sendInput([{type: 'pointerMove', x: 1, y: 1}]).then(() => parent.print('resolved'));</script>")
            result = self.run_page(root,
                "<iframe src=frame.html></iframe>"
                "<script>setTimeout(() => { print(frames.length); stopRun(); }, 50);</script>")
            # The input creates a view of the iframe's page. Destroying the parent's page destroys the iframe's page,
            # and the view with it.
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["resolved", "1"])

    def test_a_frame_window_follows_its_navigation_and_the_location_it_held_navigates_nowhere(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages").mkdir()
            (root / "pages" / "a.html").write_text("<p>a</p><script>setTimeout(() => location.href = 'b.html');</script>")
            (root / "pages" / "b.html").write_text("<p>b</p>")
            result = self.run_page(root,
                "<iframe id=f src=a.html></iframe><script>f.addEventListener('load', () => { const w = f.contentWindow;"
                "const held = w.location; f.addEventListener('load', () => { held.hash = 'x';"
                "print(held.href.split('/').pop(), w.document.querySelector('p').textContent,"
                "f.contentDocument.body.textContent, f.contentWindow.location.href.split('/').pop());"
                "held.reload(); setTimeout(() => print(f.contentDocument.body.textContent), 20); },"
                "{once: true}); }, {once: true});</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            # The window that the page holds is the frame's WindowProxy, which presents the frame's new document. The
            # Location that it held is the old window's, which keeps that document's URL.
            self.assertEqual(result.stdout.splitlines(), ["a.html b b b.html", "b"])

    def test_a_video_is_replaced_at_its_resource_size_once_its_metadata_loads(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages").mkdir()
            (root / "pages" / "clip.mp4").write_bytes(mp4(2, 320, 240))
            result = self.run_page(root,
                "<video id=v muted></video><script>const size = () => { const r = v.getBoundingClientRect(); "
                "return r.width + 'x' + r.height; };print(size(), document.visibilityState, document.hidden);"
                "v.addEventListener('loadedmetadata', () => print(size(), v.videoWidth, v.videoHeight));"
                "v.src = 'clip.mp4';</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["300x150 visible false", "320x240 320 240"])

    def test_a_video_without_data_takes_its_poster_frame_size_and_its_metadata_size_over_it(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages").mkdir()
            (root / "pages" / "poster.png").write_bytes(png(40, 30))
            (root / "pages" / "clip.mp4").write_bytes(mp4(2, 320, 240))
            result = self.run_page(root,
                "<video id=v poster=poster.png></video><script>const size = () => { const r = "
                "v.getBoundingClientRect(); return r.width + 'x' + r.height; };"
                "const wait = () => size() === '300x150' ? requestAnimationFrame(wait) : shown();"
                "const shown = () => { print(size()); v.addEventListener('loadedmetadata', () => print(size()));"
                "v.src = 'clip.mp4'; };requestAnimationFrame(wait);</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.splitlines(), ["40x30", "320x240"])

    def test_a_page_settles_while_media_plays_in_a_loop_and_waits_for_media_that_ends(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages").mkdir()
            (root / "pages" / "clip.mp4").write_bytes(mp4(0.5, 320, 240))
            result = self.run_page(root,
                "<video id=looping autoplay loop muted src=clip.mp4></video>"
                "<video id=once autoplay muted src=clip.mp4></video><script>"
                "looping.addEventListener('playing', () => print('looping plays'), {once: true});"
                "once.addEventListener('ended', () => print('once ended', looping.paused));</script>", "--virtual-time")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(sorted(result.stdout.splitlines()), ["looping plays", "once ended false"])

    def test_fetch_reads_a_resource_against_the_base_url_and_reads_its_body_once(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "data").mkdir()
            (root / "data" / "mod.json").write_text('﻿{"name": "base", "items": [1, 2, 3]}', encoding="utf-8")
            (root / "data" / "bytes.bin").write_bytes(bytes([0, 1, 254, 255]))
            result = self.run_page(root,
                "<base href='../data/'><script>(async () => {"
                "const response = await fetch('mod.json#part');"
                "print(response.ok, response.status, response.type, response.url === document.baseURI + 'mod.json',"
                "      response.headers.get('Content-Type'), response.bodyUsed);"
                "const value = await response.json();"
                "print(value.name, value.items.length, response.bodyUsed);"
                "await response.text().catch(e => print('read twice', e.name));"
                "const bytes = new Uint8Array(await (await fetch('bytes.bin')).arrayBuffer());"
                "print(bytes.join());"
                "print(await (await fetch('data:text/plain;charset=utf-8,%E2%9C%93')).text());"
                "await fetch('missing.json').catch(e => print('missing', e.name));"
                "await fetch('http://[bad').catch(e => print('invalid URL', e.name));"
                "await fetch('https://user:pass@example.test/').catch(e => print('credentials', e.name));"
                "await fetch('mod.json', {body: 'x'}).catch(e => print('GET with a body', e.name));"
                "await fetch('mod.json', {method: 'TRACE'}).catch(e => print('forbidden method', e.name));"
                "await fetch('mod.json', {mode: 'navigate'}).catch(e => print('navigate', e.name));"
                "await fetch('mod.json', {mode: 'no-cors', method: 'PUT'}).catch(e => print('no-cors PUT', e.name));"
                "await fetch().catch(e => print('no arguments', e.name));"
                "})();</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout.splitlines(), [
                "true 200 basic true application/json false", "base 3 true", "read twice TypeError",
                "0,1,254,255", "✓", "missing TypeError", "invalid URL TypeError", "credentials TypeError",
                "GET with a body TypeError", "forbidden method TypeError", "navigate TypeError",
                "no-cors PUT TypeError", "no arguments TypeError"])

    def test_headers_and_responses_follow_their_guards_and_bodies(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "pages" / "a.txt").parent.mkdir()
            (root / "pages" / "a.txt").write_text("text")
            result = self.run_page(root, "<script>(async () => {"
                "const headers = new Headers([['B', ' 2 '], ['a', '1']]);"
                "headers.append('b', '3'); headers.append('Set-Cookie', 'x=1'); headers.append('set-cookie', 'y=2');"
                "print([...headers].map(pair => pair.join('=')).join(' '), headers.get('B'));"
                "print(headers.getSetCookie().join(), headers.has('A'), [...headers.keys()].length);"
                "headers.set('b', '4'); headers.delete('A');"
                "print([...headers.entries()].join(' '));"
                "try { headers.append('bad name', 'x'); } catch (e) { print('name', e.name); }"
                "try { headers.get('a\\u0100'); } catch (e) { print('ByteString', e.name); }"
                "const response = await fetch('a.txt');"
                "try { response.headers.set('x', 'y'); } catch (e) { print('immutable', e.name); }"
                "const made = new Response(new Uint8Array([104, 105]), {status: 299, statusText: 'Fine',"
                "                                                      headers: {'Set-Cookie': 'z', 'X-A': 'b'}});"
                "print(made.type, made.status, made.ok, made.statusText, made.url === '', made.headers.has('set-cookie'),"
                "      made.headers.get('content-type'));"
                "const copy = made.clone();"
                "print(await made.text(), await copy.text(), made.bodyUsed);"
                "try { made.clone(); } catch (e) { print('clone a used body', e.name); }"
                "print(await new Response(new URLSearchParams('a=1&b=2')).text(),"
                "      new Response(new URLSearchParams()).headers.get('content-type'));"
                "print(await new Response().text() === '', new Response(null, {status: 204}).bodyUsed);"
                "for (const init of [{status: 199}, {status: 600}, {status: 200, statusText: 'a\\nb'}])"
                "    try { new Response('', init); } catch (e) { print(e.name); }"
                "try { new Response('x', {status: 304}); } catch (e) { print('null body status', e.name); }"
                "const error = Response.error();"
                "print(error.type, error.status, (await Response.json({a: [1]}, {status: 201})).status);"
                "await new Response('{').json().catch(e => print('bad JSON', e.name));"
                "print('body' in made);"
                "})();</script>")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stderr, "")
            self.assertEqual(result.stdout.splitlines(), [
                "a=1 b=2, 3 set-cookie=x=1 set-cookie=y=2 2, 3", "x=1,y=2 true 4", "b,4 set-cookie,x=1 set-cookie,y=2",
                "name TypeError", "ByteString TypeError", "immutable TypeError",
                "default 299 true Fine true false null", "hi hi true", "clone a used body TypeError",
                "a=1&b=2 application/x-www-form-urlencoded;charset=UTF-8", "true false", "RangeError", "RangeError",
                "TypeError", "null body status TypeError", "error 0 201", "bad JSON SyntaxError", "false"])


if __name__ == "__main__":
    unittest.main()
