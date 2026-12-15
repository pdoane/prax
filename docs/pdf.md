# PDF

`lib/pdf` reads and writes PDF files (ISO 32000-2). It shows a document's pages as draw lists, gives its tagged
structure to `lib/semantic`, and gives its text to selection in `lib/text`. A document displays on its own, and HTML
embeds it (html/#pdf-viewer-supported). What it reads is decided from the specification and its errata, as
[behavior.md](behavior.md) describes, and the readers that files are made for settle what the specification leaves
open.

## Specifications

- ISO 32000-2:2020, PDF 2.0, with the PDF Association's errata (pdf-issues.pdfa.org). The specification needs a
  registered download, so no build, test or tool reads it. Code cites its clauses and tables, and the Arlington model
  carries what the tools need of it. Every other source is fetched.
- The Arlington PDF Model (pdf-association/arlington-pdf-model): every object, key, value type and version of the
  specification as data. The generator turns it into the tables of the document model and of its validator. Where a
  row contradicts the specification, the generator corrects it, citing the clause, and fails once a new pin no longer
  matches the correction.
- PDF Accessibility API Mappings (w3c.github.io/pdf-aam): the roles that structure types map to.
- The predefined CMaps of Table 116, from Adobe's cmap-resources (adobe-type-tools/cmap-resources), for CID-keyed
  text, and the CMaps from the CIDs of the CJK character collections to Unicode (Adobe-Japan1-UCS2 and the others),
  from Adobe's mapping-resources-pdf (adobe-type-tools/mapping-resources-pdf), which 9.10.2 names.
- The Adobe Glyph List and its list for ZapfDingbats (adobe-type-tools/agl-aglfn), from which `lib/font` maps glyph
  names to text.
- The AFM files of the standard 14 fonts (Adobe's Core 14 AFMs, from Adobe's archive of them), for the metrics, flags
  and built-in encodings of those fonts when a file does not give them. The metrics are lib/pdf's own data, so a
  document lays out the same whatever fonts the host draws it in.

## Libraries

`lib/pdf` has two layers of responsibility:

- **The file**: objects, cross-reference data, streams and filters, and a serializer.
- **The document**: typed views of the objects (the catalog, page tree, resources, structure tree, outline,
  annotations and form fields), and the interpreter that turns a page's content into a draw list.

`lib/draw/backends/pdf` writes draw lists as PDF through the serializer of `lib/pdf`. It stays a draw backend, as
`lib/draw/backends/svg` does beside `lib/svg`. The image codecs that PDF names (CCITT fax, JBIG2, JPEG 2000) are
libraries of their own, as every image format is.

## The file

- **One value type serves reading and writing**: null, boolean, integer, real, name, string, array, dictionary, stream
  and reference. A string holds bytes. Text strings decode from PDFDocEncoding, UTF-16BE or UTF-8 through
  `lib/charset`.
- **Objects resolve lazily.** Opening a file reads its cross-reference data: tables and streams, hybrid files, and
  every incremental update, newest first. An indirect object is parsed when it is first resolved, from its offset or
  its object stream. A linearized file is read as any other.
- **A damaged file is recovered**, never refused for damage alone. If the cross-reference data is missing or wrong,
  the reader scans the file for objects and trailers. The specification does not define recovery, so the reference
  is qpdf, whose JSON dump of a file's objects is compared with ours. Opening a file checks that each entry's offset
  holds its object and scans then, so the cross-reference data never changes once an object has resolved, and what
  an object reads as does not depend on what was read before it.
- **Filters decode on demand**: Flate and LZW with their predictors, ASCIIHex, ASCII85 and RunLength. A stream in an
  image codec passes to that codec undecoded.
- **The writer owns the file's syntax and structure**: object numbers, the cross-reference table or stream, object
  streams, compression and the trailer's identifier. Its client builds values with a builder that copies what they
  hold, and the writer serializes them. Streams compress on a task pool and are written in order, so a pool never
  changes the bytes of a file.
- **Content streams share the serializer**: the operators of a content stream (ISO 32000-2, Table A.1) are one table,
  which the writer of a page's content and the interpreter both name them by, and their operands are values, written
  compactly.
- **An encrypted file is decrypted as it is read**, by the standard security handler: RC4 and AES-128 of revisions 2
  to 4, and AES-256 of revisions 5 and 6, with their crypt filters. Its values are its plaintext, so nothing above the
  file layer knows that a file was encrypted. The empty user password is tried first, and a caller may give a user's or
  an owner's password; a file that none opens is refused, with a diagnostic that says it needs a password. The
  permissions of `/P` are reported, not enforced. A public-key handler is not supported. The writer does not encrypt:
  pages written from an encrypted file are their plaintext.
- **What is not supported is reported**, with the reason, and never guessed at.
- **Diagnostics** record what the reader recovered from, with the object that each names.
- **The validator** walks the object graph from the trailer, gives each object its type in the Arlington tables, and
  checks it: required keys, value types, possible values, whether a value must be indirect, and the versions that
  introduced and deprecated each key. Its findings are a list of their own, apart from the reader's diagnostics, and
  each names its object, the path to the value within it, the type and the key. It never changes how the file is
  read. Tests validate every file that the writer writes.

## The document

- **The page tree resolves inheritance**: resources, boxes and rotation.
- **The interpreter** runs a page's content stream into a draw list in the page's space, which is the crop box in
  points, rotated. What PDF draws that draw cannot is added to draw, where it belongs.
- **A page is its page group** (ISO 32000-2, 11.4.7): an isolated group that composites over what lies beneath it,
  which for a viewer is white paper, so that blend modes on the page blend with what the page painted and not with
  the paper.
- **Transparency maps onto draw's groups**: a transparency group's isolation and knockout are a group's, a soft mask
  is a group's mask drawn from a list, and a fill and stroke in one operator are one knockout group (11.7.4.4). A
  non-isolated group of the normal blend mode starts with its backdrop, read through draw's backdrop, and an
  isolated group, the page's among them, is the root of the backdrops read within it (11.4.4, 11.4.5).
- **Transfer functions are component transfers**: an ExtGState's applies to the colors of fully opaque objects, and
  through a group's filter to their images and patterns (10.5, 11.7.5.2), and a soft mask's to its values.
- **Colors convert through `lib/color`**: CalGray, CalRGB and Lab through XYZ, ICCBased through its profile or else
  its alternate, and Indexed, Separation and DeviceN through their bases and tint transforms. A device space is
  characterized by the output intent's profile where its family matches (14.11.5), and is otherwise converted as
  10.4.2 defines.
- **Images decode through their codecs' libraries**: DCT through `lib/image`'s codec set, and CCITT fax, JBIG2 and
  JPEG 2000 through `lib/ccitt`, `lib/jbig2` and `lib/jpeg2000`, which give what PDF asks of them beyond pixels: a
  filter's decode parameters, JBIG2's global segments, and JPX data's own color space, its opacity for SMaskInData,
  and the resolution that fits the most pixels of an image.
- **Optional content** shows as the document's default configuration shows it (8.11.4.3), for the draw's intent:
  the configuration's usage applications (AS) set the groups that they manage, for the View or Print event, by the
  usage that each group recommends (8.11.4.4), the zoom's by the magnification that the draw gives. A group that no
  application manages keeps its state.
- **Each marked-content sequence with an MCID is a mark** of the list, keyed by `prPdfMarkKey`: the object number of
  its content stream and its MCID, the key that the structure tree names it by.
- **Damaged content is recovered and diagnosed**, never fatal: an operator that cannot run is skipped, unbalanced
  nesting is ignored or closed, and a resource draws as much of itself as can be read. Where the specification calls
  something an error and defines no recovery, the recovery is the one that the readers that files are made for agree
  on.
- **Fonts** are read by `lib/font`: TrueType, OpenType, CFF and Type 1 programs, CID-keyed Type 1 ones
  (CIDFontType 0, whose CIDMap, font dictionaries and subroutine maps it reads) among them, which it converts to the
  sfnt that it reads. `lib/pdf` reads the font dictionaries around them: simple, Type 3 and composite fonts, their encodings,
  widths, CMaps and ToUnicode maps.
- **A Type 3 glyph is its procedure**, run in the state of the text that shows it (9.6.4). A glyph that d1 declares a
  shape is painted in the text's colors: what its procedure does to set a color, a color-related parameter or
  transparency is ignored, and so is an image that is not a stencil mask (Table 111). A soft mask is kept: it is
  coverage, which shapes the glyph as a stencil mask does, and writers antialias such glyphs with it. A glyph that d0
  declares paints its own colors, opaque whatever the text's constant alpha, as pdf.js and PDFium draw it and as
  writers rely on who show color emoji as such glyphs in a state whose alpha is zero.
- **A font that is not embedded, or whose program does not load, is drawn in a substitute** from the font set that the
  host gives the document. Its name, less a subset's tag, gives a design: a standard font by its own name or by that
  of a font of its metrics (Arial for Helvetica, Nimbus Roman for Times), else a family, from its first words, and a
  weight, slope and width, from its style words. The descriptor gives what the name does not: FontWeight, the Italic
  flag or ItalicAngle, FontStretch, ForceBold, and a class by FontFamily or the FixedPitch, Serif and Script flags.
  StemV settles only a weight that the name calls Medium, since writers fill it with values of no meaning. The family
  is drawn if the host has it, else the standard family of its class. A CIDFont of a CJK character collection is
  drawn in the family that the set falls back to for that collection's script, each glyph that of its CID's text, in
  its vertical form for a CID that is one. A TrueType CIDFont of no collection, whose CIDs are the glyph indices of
  the font that it names, is drawn in that font if the host has it by its own name, not an alias's, and is otherwise
  read by the standard Macintosh order that such fonts begin with. The font's widths are
  kept: a substitute's glyph that is wider than the width is compressed to it, and one that is narrower is centered in
  it. The words and families that are recognized are informed by pdf.js's `standard_fonts.js` and PDFium's
  `cfx_fontmapper.cpp`, from which no code is taken.
- **Annotations draw over the page** (12.5), after its page group composites over the paper and in the order of
  Annots, so that a highlight's blend mode blends with what the page shows. Each draws its normal appearance, the
  stream of AP's N or of the state that AS names, as a form whose bounding box, by its matrix, maps onto the
  rectangle (12.5.5). The draw's intent, display or print, decides which show (12.5.3): Hidden hides one from both,
  NoView from display, and print shows only those that are Print; a popup shows nothing, and an annotation of a type
  that is not known nothing if it is Invisible; optional content (OC) hides one as it hides content. NoZoom keeps one's
  size at the draw's zoom, and NoRotate keeps one upright on a rotated page, each about the rectangle's corner that
  shows at the top left. What an annotation shows is not the page's text.
- **An annotation without an appearance has one made** (`lib/pdf/src/pdf_appearance.h`), as viewers make them: a
  square or circle, a line with its endings and leader lines, a polygon or polyline, ink, the text markups of
  QuadPoints (a highlight in the multiply blend mode), free text in its DA, and the widgets of text and choice fields,
  whose values are set as variable text (12.7.4.3) in a single line, several, a comb, or a list box's options from its
  top index. A form whose NeedAppearances is true has its text and choice fields' appearances made in place of their
  own. Where the specification leaves the look open, it is pdf.js's (`src/core/annotation.js`) and PDFium's
  (`core/fpdfdoc/cpdf_annotlist.cpp`, `core/fpdfdoc/cpvt_generateap.cpp`), from which no code is taken. Text is set
  in the characters that its font encodes; one of a script that the font does not encode is left out.
- **The annotations are a page's list** (`pr/pdf_annotation.h`): each one's type, rectangle, flags, contents, what
  activating it does (a destination, resolved, a URI or a named action), and a widget's field, its fully qualified
  name through Parent, type, flags and value, a choice's as the text that its option shows. A viewer draws one alone
  (`prPdfAnnotationDraw`) and asks whether it shows (`prPdfAnnotationShows`).
- **Each glyph knows its text**: from ActualText, else as 9.10.2 orders the methods: ToUnicode; for a simple font, the
  glyph name by the Adobe Glyph List; for a composite font, the CID by its character collection's CMap to Unicode, the
  collection that its CMap declares or else its CIDFont's. Selection and copying read it.

## Semantics

The structure tree is given to `lib/semantic` as the writer reads it, in reverse:

- Each structure element is a node. Its role comes from PDF-AAM, through the role map and the namespaces of PDF 2.0.
  The node keeps the standard structure type that the element maps to, and the element's own type name if it is
  custom.
- Each marked-content sequence that an element owns is a key: the object number of its content stream and its MCID.
  An annotation that an element owns is a key as well.
- An artifact is not in the tree.
- Items carry their page and their bounds within it. A viewer places pages, so the tree does not commit to a layout.
- A link leads to a URI, a key, or a page and a position on it, as PDF's explicit destinations do.
- The tree is built from the structure tree alone. The text and bounds of a key fill in as its page is interpreted,
  so that a long document is not interpreted whole before its tree exists.

The outline, annotations and form fields are part of the document whether or not it is tagged.

## Selection

Selection is source independent, in `lib/text`: a geometry interface that answers lines, stops, the text of nodes,
hit testing (a point to a position) and the rectangles of a range, with the motion rules over it. Layout gives one
geometry for HTML and text editing, and `lib/pdf` gives one for a page:

- A tagged page orders its text by the structure tree.
- An untagged page orders its text from its geometry. No specification defines that order, so the reference is a
  chosen reader, recorded in the suite's data.

## Display

A document shows on its own, as SVG and Lottie do, and in HTML. The engine supports a PDF viewer
(html/#pdf-viewer-supported), so `<embed>`, `<iframe>` and `<object>` show a PDF in a viewer document, and
`navigator.pdfViewerEnabled` is true. The viewer lays pages out down the viewport,
each the size of its crop box.

## Testing

Each corpus is a suite ([testing.md](testing.md)):

- The objects of the qpdf, pdf.js and veraPDF corpora, against qpdf's JSON dumps.
- The pixel tests of PDFium, as a reftest against its references. PDFium writes its tests as templates, and the
  runner fills in their offsets. Each page renders at a pixel to the point over white, against the references of
  PDFium's own rasterizer (AGG). A case that draws what lib/pdf does not draw yet fails until it does. The pdfium
  suite substitutes the standard 14 fonts from the Standard14 font bundle, whose designs differ from PDFium's.
- pdf.js's reftests, as a reftest against pdf.js's images of their pages, which pdf.js does not commit: the pdf.js
  comparison draws them with pdf.js's library in a browser, at a pixel to the point, as the pdf comparison records
  qpdf's readings. An entry that pdf.js draws for print is drawn for print by lib/pdf too.
- The writer's output, against the Arlington validator, and the pdf-conformance suite: veraPDF's validation of the
  archival, tagged PDFs that the writer makes of documents of every kind that Prax prints, as PDF/UA-2 and PDF/A-4.
  veraPDF runs live, on Java, since a recorded report would describe output that the next change replaces. A document
  that lacks what only its producer can give, as a title or a figure's alternate text, makes a PDF that does not claim
  PDF/UA-2, which passes if it fails only the rules that need those.
- On macOS, the platform's PDF renderer is a comparison (`compare/`).
