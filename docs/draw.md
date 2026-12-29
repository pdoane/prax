# Drawing

The drawing libraries are vector graphics libraries with no dependency on the web, layout or any producer. Their
vocabulary covers web painting, SVG, canvas 2D and Lottie in full. Features of XAML, Illustrator, After Effects and
Figma are added on their own merits. Headers state each value's fields and each call's contract, and this file covers
the design and what every consumer must agree on.

## Libraries

`lib/geom` (points, rects, transforms, shaped corners) → `lib/path` (paths and the algorithms over them, each in its own
public `pr/path_*` header) → `lib/draw` → `lib/draw/backends/*`. `lib/font` and `lib/text` sit beside these libraries
([text.md](text.md)).

- **`lib/draw`** holds the vocabulary (`pr/draw.h`, `pr/draw_filter.h`), lists (`pr/draw_list.h`,
  `pr/draw_items.h`), plays (`pr/draw_play.h`), the algorithms over the values (`pr/draw_lower.h`,
  `pr/draw_place.h`, `pr/draw_glyph.h`), the planner and its plans (`pr/draw_plan.h`), the renderer
  (`pr/draw_renderer.h`) and the interface of its executors (`pr/draw_renderer_backend.h`), and the walk that
  translators share (`pr/draw_translate.h`).
- **Its backends** are executors: `cpu` runs plans on the CPU, `gpu` runs them on a `lib/gpu` device, and `canvas`
  translates plays into a web page's Canvas 2D. The device decides the executor: the selector (`pr/draw_select.h`)
  creates the renderer of a device, `canvas` on a device of a page's canvases and `gpu` on any other, and no executor
  stands in for another. A program that rasterizes in memory, such as one that writes documents, reads a canvas's pixels
  back or renders on a memory device, creates the CPU executor itself (`prDrawCpuCreate`) with its own options, so a
  program that draws on a GPU device does not link it.
- **`lib/draw_writer`** writes plays as documents, PDF and SVG, through the translators' walk (`pr/draw_writer.h`). Its
  writers read the semantic tree of `lib/semantic`.
- **`lib/draw_display`** maps what a renderer drew to a display, and presents plays into a surface's swap chain
  (`pr/draw_display.h`). `lib/draw` knows no surface and no swap chain.

Layout and what draws through it (lib/html, lib/css, lib/ui), and the leaf producers (SVG, Lottie, canvas, the terminal,
the component kit's drawings) record lists. A canvas renders its lists into a texture of its own with
the host's renderer (`pr/canvas.h`), and the SVG image codec renders its pictures with a CPU renderer
(`pr/image_svg.h`).

**Executors stay simple, and complexity lives in the library.** One planner makes every decision about a frame that does
not depend on how pixels are computed, so the GPU and CPU executors run the same plan and differ only in how they
compute pixels. Translators share one walk, which decides item by item what a format draws natively, what the library
lowers for it, and what a renderer rasterizes. An executor or a format that is hard to write means that the library is
missing something.

## Lists

A list (`pr/draw_list.h`) is drawing recorded once and never changed, which any number of threads play.

- **One object records and holds the result**, as a command buffer does: a producer creates a list, records into it on
  one thread, and freezes it (`prDrawListFreeze`), after which it never changes and any holder on any thread retains,
  embeds, plays and reads it. A list released before it is frozen discards what it recorded.

- **Items keep what the producer meant**: a border, not its pieces, and a shadow, not a blur of a shape. Consumers draw
  items natively, recognize cheap cases, or lower them through the library's algorithms. A geometry has its own kind
  only if a consumer has a fast path for it, and every kind lowers to a path (`prDrawGeometryToPath`).
- **Leaves draw and scopes own their children.** Leaves are Shape, Glyphs, Border, Shadow, Decoration, Image, Pixels,
  Embed, Slot and Region. Scopes (transforms, clips, layers, marks and scroll scopes) apply to what is recorded until
  their pop; a list stores a scope with its children after it, so a reader skips a scope in constant time, and a
  list holds no pop records.
- **A list keeps no drawing state.** Every call passes what it draws and how it paints (`PrDrawPaint`), and the
  list copies what each call passes. A producer that sets state and leaves it, as canvas 2D does, keeps that state
  itself, with `save` and `restore`.
- **Resources are referenced**: paths, fonts, filters, lists and textures. They are immutable once shared,
  thread-safe, and have a process-unique id that consumers key caches on. A list holds a reference to each, and
  clones a path, so the clone shares the path's id and lists recorded every frame from the producer's paths hit the
  same cache entries.
- **A list's id names its contents** for the life of the process: a list recorded again is a new list with a
  new id, however equal its items, and nothing keyed on an id is ever invalidated, only evicted.
- **A list knows its facts** (`PrDrawListFacts`): what it may cover and what it reads (the backdrop, the
  destination, written pixels, marks, adds), and whether it holds keyed scopes, slots or regions, computed while it is
  recorded and kept for every scope, so no consumer walks a list to find them out, and a list without keys keeps
  every consumer's fast paths.
- **Target space is pixels.** The producer puts its unit ratio in the root transform, so the space of the transforms
  gives the target scale everywhere (glyph rasterization, caching, mip selection).
- **What cannot paint is not recorded**: a fill with no area, a color with no alpha, a scope that holds nothing, a layer
  with no effect.
- **Embedding** plays another list as if it were recorded in place (SVG `<use>`, symbols, precomps, cached subtrees).
  An embedded list that misses the clip in effect draws nothing, and a consumer skips it without walking it
  (`prDrawListMisses`), so a list that embeds more than it shows, such as a page of a printed document, costs what
  it shows.
- **What walks a list walks a bounded list**, whatever content made it. Scopes and embedded lists nest at
  most `kPrDrawMaxDepth` deep, through every list embedded and every play that fills a slot. A walk through every
  embedded list visits at most `kPrDrawMaxWalkRepeat` times the distinct items that the list reaches, each
  list's own items counted once however many ways reach it, or `kPrDrawMaxWalkItems` if that is more, so repeated
  embeds cost a bounded multiple of what was recorded and content that is not repeated draws whole. A list keeps a
  sample of the lists that it reaches, from which it estimates their distinct items, exactly while they are few
  (`prDrawListDistinctItems`). The list keeps the bounds: a scope opened deeper records nothing, and an embed
  that would nest deeper or walk further is not recorded (`prDrawListDepth`, `prDrawListWalkItems`). A play's fill
  that would nest deeper is not drawn.
- **Values change without recording.** A scroll scope (`prDrawPushScroll`) moves its content by the offset that a play
  gives its key, and a keyed layer (`PrDrawLayer::key`) takes its opacity, its projection and a transform around it
  from the play. A compositor gives them on its own thread, so a scroll or an animation records nothing. Every scope of
  a key, in the list and in every list that it embeds, takes the key's value. A scroll scope's facts hold its
  content at every offset of its range, and a play that gives a keyed layer a transform or a projection may draw it
  outside the facts of the scopes around it, which a consumer then does not cull by.
- **A play knows where it draws** (`prDrawPlayFacts`, and `prDrawPlayItemFacts` for one scope): its list's facts,
  with each keyed layer that its values move or project where they place it. A list finds once, the first time a
  reader asks, which of its scopes hold keyed layers and the facts of what no value moves (its keyed index), so the
  cost follows the keyed layers and the scopes on the way to them, not the size of the list. The index is a tree of
  those scopes: each lists its children on the way, not the keys below it, and an embed leads to the embedded list's
  own index. The planner reads the same index to cull and to size what a play moves, and reads the values below each
  scope once a plan, however many places embed its list.
- **Slots draw another producer's play.** A slot (`prDrawSlot`) draws, cut to its bounds, the play that the play fills
  it with, such as an iframe's document or a scroll container's scrollbars.
- **Regions are for readers that find what lies at a point** (`prDrawRegion`). A region draws nothing, widens no
  bounds, and renderers and writers skip it.
- **A play is read in place.** The planner reads its values by key. A reader that needs one list, such as a writer,
  flattens the play into a list of no keys (`prDrawPlayRecord`, `prDrawPlayList`), which the translators' walk
  reads.
- **Identity is the list's.** What a renderer keeps of a play keys on the identity of its lists: a list that
  holds still is not planned again, wherever and with whatever values it plays, and a producer that changes part of
  what it draws records again the lists on the way to the root and keeps the others.

## Paint

- **A paint is a color or a brush.** A brush carries its own opacity. An item stores the color that its brush
  multiplies, per component: the paint's color, or white at the brush's opacity. So a consumer paints a brush times the
  item's color, and opacity without a layer is that color's alpha.
- **Images are brushes.** An image is a shape filled with an image brush (`prDrawBrushImage`), or an Image leaf, which
  draws a source's rect on a destination, stretched or nine-sliced. A source (`PrDrawSource`) is a texture or an area of
  a list rendered once at the target scale. A renderer renders only the part of a list's tile that can show if one
  copy of the tile holds all of it (`drawImageFillWithin`), and only the part of a mask's list that its layer can
  show (`drawMaskWithin`).
- **Every source samples the same way.** Its kind decides only where its texture comes from. Each is then a texture with
  its own mip levels, sampled by one path. Every texel in lib/draw is encoded color. To make a mip level, a renderer or
  the cache therefore decodes the texels, averages them in linear light and encodes the result. Mipmap sampling is
  anisotropic: the level comes from the minor axis of the pixel's footprint, and up to 16 taps spread along its major
  axis, so a plane seen at a steep angle stays sharp across it, while a footprint whose axes differ by rounding alone
  takes one tap (`kPrDrawMaxAnisotropy`), which the GPU's hardware anisotropy approximates. A sampling with
  `PrDrawSamplingFlag_Oversample` lets a draw read the texels around a sub-rectangle as it filters; without the flag,
  every tap stays within the rectangle.
- **A plan's image paints fit fixed-function sampling.** The planner bounds a tile that extends by None by the clips,
  so its edge antialiases as coverage does and its paint extends by Pad; renders one period of tiles spaced apart, a tile
  and its transparent gap, into a source that repeats with no gap; draws a nine-slice (`DrawNineSliceMap`) as draws of
  its parts, each copy's taps within its texels at every mip level, and the edges of copies spaced apart antialiased as
  coverage is; and limits a list source by a step.
- **Gradients** are defined by `prDrawGradientParameter`, `prDrawGradientExtend` and the ramp's pieces
  (`prDrawGradientRamp`, `prDrawRampColor`), and every consumer agrees with them. A piece spans the parameter between
  two stops, and a consumer interpolates only within a piece, so a stop that changes color abruptly is exact at any
  resolution: a point on it takes the later color. A piece that mixes linearly in the target's space is just its two
  ends. Pad keeps which end a point lies past, so past the end is the last stop's color while 1 itself is the
  gradient's. Stops mix premultiplied, as CSS mixes them, or with color and alpha interpolated separately
  (`interpolationAlpha`), as SVG mixes them. In the second case, a stop next to transparent black mixes toward black.
  A plan lists each ramp's table once, its colors at even steps with the pieces to read where pieces meet, so every
  executor samples it alike (`prDrawStreamRampColor`), and a format takes its stops from the ramp
  (`prDrawGradientStops`). A ramp is a function of its stops, how they mix and the color it multiplies alone, so the
  planner builds each once: the streams that paint it copy its pieces and hold its table (`draw_ramps.h`).

## Images

A drawn image is a Texture source (`prDrawSourceTexture`): a texture (`PrTexture`, [texture.md](texture.md)) and the
rect of the list that it holds, in the texels of the list's source. The texture is either the answer of the host's
texture cache for a texture source (`PrTextureSource`), which the cache keeps current, or a texture that the host keeps
current itself, such as the color texture of a 3D view or a canvas's bitmap (`prTextureCreate`).

- **A producer asks the cache as it records.** A layout tree, an SVG drawing, a Lottie frame and a canvas each ask the
  cache to realize an image's source when they record an item that draws the image (`prDrawRealize`), and make the
  item's source from the texture that the cache returns. lib/draw never opens, decodes or schedules an image, and it
  implements no cache.
- **A renderer draws what the texture holds when it prepares.** A plan names a texture and the rect of its source that
  a paint shows, not what it holds, and each prepare reads what every texture of the plan holds: its view and its count
  of changes.
  The texture may hold a preview, a smaller version of the image, while the full image has not arrived or where the
  producer shows the image no larger. The source's rect is mapped to the texels of the version that
  the texture holds (`prTextureViewRect`), so the drawing is the same for every version, and a list that the host
  keeps draws a picture that changes, as a video's does, without being recorded again.
- **An image that has not arrived draws nothing.** Its texture holds nothing until the image arrives, and a paint of
  it draws nothing, whatever its composite. A list notes
  what it awaits (`prDrawAwait`), and a holder that keeps the list asks the cache again for what it awaits until it
  arrives (`prDrawListAwaited`), since a trim of the cache cancels a realization that no frame asks for. The cache
  calls the host's `arrived` function when the image arrives, and the host draws again. The libraries never wait for an
  image. A render that must be complete, such as a capture or a test, drives the cache until its images arrive
  (tools/harness/texture_await.h). The one consumer that waits is a canvas that draws its pixels in memory, which a
  script reads back in the same turn: it decodes the images that it draws on the CPU (`prTextureCacheWait`).
- **A list holds the textures of its images.** The cache keeps a realization while anything holds a texture that
  holds it, so a list that the host keeps can be drawn again.
- **What a texture holds is its owner's.** A list samples what the texture holds when it renders, and depends on
  nothing else of it. The owner that changes a texture asks for a frame: the cache counts an arrival, and a host draws
  again. Each view that the owner sets has a count of its own (`PrTextureView::changes`). What the planner keeps of
  commands (fragments, the frame's plan) samples whatever the texture holds, so a change to it walks nothing: the
  frame's plan reads it again and serves as a plan of its own. What the planner keeps of pixels (kept surfaces,
  retained layers) records the count, and is reused only while it holds. Every change counts, so the count alone
  decides. A texture whose list changes without an ask, as a list that plays or a texture that a host renders into
  does, animates (`PrTextureFlag_Animates`): a hint of what is worth keeping, which correctness never depends on.
- **Atlases belong to the cache.** A renderer packs no images. The cache decides which images share a page, and
  lib/draw samples the rect of a region where it lies, whether the rect spans the whole texture or is a slot of a page.
  A draw keeps its taps within the rect, as CSS requires, unless it may oversample (`PrDrawSamplingFlag_Oversample`), as
  Canvas 2D may: the plan holds the point of an upright paint at the rect's edge texels where a filter would read past
  them, drawn as parts of its own. What the rect alone cannot serve is copied: a turned or projected paint of part of
  a texture, one that repeats or reflects it, one that reads levels of a page, and a preview of fewer texels than its
  source.
- **lib/draw samples encoded values.** Colors in lib/draw are encoded extended sRGB. A producer asks the cache for
  `Encoded` values (`prTextureCacheAskEncoded`), and the cache returns a texture that a sampler reads as stored. A
  texture of a planar format is a picture of Y'CbCr, whose planes the executors sample and convert themselves.
- **lib/draw samples straight and premultiplied alpha.** A texture is opaque, straight or premultiplied
  (`PrTexture::alpha`). Straight texels are premultiplied before filtering, so the colors of their transparent texels
  never bleed into their edges: a sampler that reads one tap premultiplies it as it reads it, and a filter reads a
  premultiplied copy.
- **The producer applies orientation.** A texture carries no orientation. A producer that shows an image upright turns
  the brush (`prDrawBrushImageUpright`) by the orientation that the image's source states, and sizes the image by its
  displayed extent (`prTextureDescDisplayedExtent`).
- **The CPU renderer uses the same path.** Its cache is on a memory device, whose textures are pixels in memory.

## Coverage and compositing

A pixel's result is clip coverage × shape coverage × paint. Paint is evaluated only where both coverages are nonzero.

- Coverage is area, or is center-sampled without antialiasing (`PrDrawEdges`). Clips cover the same way.
- Each item composites on its own, so shared edges show the background, as they do in browsers, and glyph runs draw the
  same however they are split.
- Producers decide what snaps to the pixel grid, and how, and renderers round it where it is played. An edge marked
  `PrDrawEdges_Snapped` rounds to the nearest target pixel, half up, in the snap space: the composition of the
  transforms around it, without those pushed apart (`PrDrawSnapFlags`). So a list snaps wherever it is embedded, and
  its recording does not depend on where it lands. The planner and the translators' walk round items alike
  (`drawSpaceSnapRect`), and a plan holds snapped positions, so nothing in a plan snaps.
- Blending is `Cs' = (1 - αb) Cs + αb B(Cb, Cs)` (straight), compositing is `co = cs' Fa + cb Fb` (premultiplied), and
  the result is then mixed by coverage. Lighter and plus-lighter instead composite the source times its coverage, which
  is the same where nothing clamps.
- No operator clamps unless its definition does: the surface drawn into bounds what it stores. An 8-bit surface clips
  each channel at one, and a half-float surface keeps values past it.
- Into an 8-bit surface, a solid color is rounded to what the surface holds before coverage applies, so that colors that
  round to one color paint alike, antialiased edges included. Coverage and the blend are not rounded otherwise.
- A border whose sides differ paints each band of each run of adjoining sides that paint alike as one area, clipped
  to the run's wedge (`PrDrawPlanWedge`): the line from a corner of the outer edge to the corner of the inner one divides
  two runs. The run drawn first covers each pixel that its side of the line reaches any of, and the run drawn over it
  covers its side by the area of the pixel there, so that the line antialiases as an edge does and shows nothing that
  lies under the border. Sides that paint alike meet without a seam, and a uniform border is one area.
- Operators are bounded to the covered shape (`prDrawCompositeIsUnbounded`). Canvas-style unbounded compositing is a
  layer with that operator.

## Strokes and boxes

`pr/path_stroke.h` computes outlines. Under a similarity transform, the mapped geometry is stroked with a scaled width.
Otherwise the stroke is computed in shape space and then mapped. A stroke is measured in the space of its draw: a
producer resolves a stroke that does not scale, as SVG's `vector-effect` does, into a width in that space. A stroke
narrower than a target pixel draws a pixel wide, faded by its width, and a width of zero strokes nothing. An aligned
stroke is computed at double width and cut to the inside or outside of its closed contours (`drawStrokeLower`), so it
reaches every consumer as one outline. A stroke's brush is placed in brush space, as a fill's is. Producers resolve
markers, arrowheads and corner-aligned dashes. Borders, shadows and decorations follow CSS through the lowering
algorithms (`drawBorderLower`, `drawDecorationOutline`), each value defined once for the planner and the translators
(`drawBorderAnalyze`, `drawShadowPlace`). A dashed or dotted border side is stroked along its contour at one half and
cut to its side's wedge, as Chrome draws it. A drop shadow paints only outside its caster, and shadows of anything other
than a box are a layer with a shadow filter. A box's shadow may approximate its Gaussian blur for speed, as long as it
stays plausible, and executors need not agree on it. A wavy decoration's phase is the origin's offset into the wave.

## Text

`Glyphs` draws one run of one font. The item holds the run's bounds and whether a glyph of it may paint itself
(`PrDrawItemGlyphsDraw`), found once as it is recorded. The planner draws a run's glyphs in one strike
(`DrawGlyphStrike`): the font, its scale in target pixels, and whether its glyphs are phased; a glyph with a transform
of its own has a strike of its own. A phased glyph, upright, unskewed and unmirrored at an em of at most 160 target
pixels, lands at the nearest quarter of a target pixel along each axis (`drawGlyphLanded`), from its own outline placed
there, so a glyph covers the same pixels however layout splits its run and wherever within the quarter its run puts it.
A hinted glyph lands on whole pixels along the axes that its hinting fits: both for full hinting, and rows for light
hinting. Both executors draw phased glyphs from the atlas, filled or stroked, keyed by strike, glyph and phase, and
every other glyph from its outline at the same place. Per-glyph transforms serve text on a path and animators, and
per-glyph colors split runs. Color glyphs paint their own content × the paint's alpha (COLR takes the paint's color if
asked to). A phased glyph that paints itself is rendered once, at its scale and phase, into a page of the frame's color
atlas (`draw_color_atlas.h`), and a run of such glyphs is one `ColorAtlas` draw, whose entries paint their pages'
texels; a glyph too large for a page, or not phased, plays its list where it lands. SVG glyphs and bitmap glyphs
(sbix, CBDT) are recorded by the first of the renderer's glyph decoders that draws them
(`PrDrawRendererOptions::glyphDecoders`, a `PrDrawGlyphDecoderSet` that the program composes, in priority order, from
the backends `glyph_svg`, through lib/svg, and `glyph_bitmap`, with its image codecs); the renderer keeps the lists
of both, and those of color layers, by the glyph, its palette, and the text color where the glyph takes it. Glyphs of an
aliased font draw aliased. Hinting applies only under a plain scale, and shaping uses hinted advances at
`PrTextRun::pixelsPerEm`.

## Layers, clips and filters

- Clips only intersect. A target clip (`PrDrawClip::target`) is in target pixels regardless of the transforms. CSS
  `overflow` clips to the border inset (`prCornerRectInset`). Clipping to content is a layer with an alpha mask.
- Transforms are affine. 3D is a projected layer, and producers sort and split planes.
- **A layer is one effect chain in a fixed order** (`PrDrawLayer`): projection, filter, backdrop, clip, mask, opacity,
  then blend and composite, in sRGB or sRGB-linear. `isolated` and `knockout` change how the contents meet each other,
  and `backdropRoot` makes a layer a backdrop root without another effect. A layer with no effect is not a layer.
- A layer's bounds hold its contents, and the area of its result follows from them and its effects
  (`prDrawLayerResultArea`), which a renderer sizes the layer's surface to. A filter knows from its creation how far
  its result reaches from its contents (`prDrawFilterResultArea`): the contents widened the way it moves them and cut
  to its region, or its region if it makes color where the contents are clear. It knows whether it reads the backdrop
  (`prDrawFilterReadsBackdrop`).
- **A layer draws without a surface where it can.** The planner decides it in one place, from the layer and the surface
  that it draws onto. A layer that is only isolated, with nothing inside that reads beneath it, draws Direct; a
  translucent layer of one fill of a box or an ellipse draws Faded, the fill's color scaled by the opacity. On a
  knockout layer's surface a layer always takes a surface of its own, and under clips that cover some of its pixels in
  part, overlapping contents need the surface to meet the clips' coverage once.
- A projected layer (`PrDrawLayer::projection`) is recorded flat in its plane, within bounds that it must have. Its
  surface holds the visible part of the plane. A plane whose projection is affine is drawn at its exact scale. Any other
  plane is drawn at its largest scale over the visible part, but no finer than the enclosing transform's scale to target
  pixels, and its surface holds at most twice as many pixels as the target pixels that the plane covers, so a steep
  plane's near part is magnified from the surface. The surface composites where the plane's bounds land, projected and
  cut behind the eye, and each target pixel samples it at its point of the plane (`drawProjectionPlace`). A projected
  layer is not a backdrop root unless it has another effect: a backdrop on it, or inside it, reads what lies beneath the
  plane on the target, mapped back through the projection and filtered in the plane. A projected layer inside another
  flattens into the outer plane.
- A layer that composites in sRGB-linear (`PrDrawLayer::space`, SVG's color-interpolation) blends its result onto what
  lies beneath in linear light, so it reads what lies beneath wherever it draws.
- A backdrop filters what was drawn before the layer over what lies beneath the play. An isolated layer's result
  composites over the backdrop's result, as CSS's backdrop-filter does. The contents of a layer that is not isolated
  draw over the backdrop's result, and the layer's filter runs over both, so that their blend modes reach it, as a PDF
  group that is not isolated starts with its backdrop. A layer with an effect from its filter on, or knockout, is a
  backdrop root (`prDrawLayerIsBackdropRoot`).
- A filter (`pr/draw_filter.h`) is an immutable graph of SVG and CSS filter kinds, plus design tools' shadows, glows,
  feathering, progressive blur and tiling. There are no custom shaders. One Shadow node is every shadow and glow: the
  input's alpha, or what it leaves empty, grown or shrunk by a spread, blurred, moved and tinted, under the input,
  inside it, or alone, as canvas shadows and a Lottie shadow without its layer are.
- A graph is normalized as it is created: transfers of linear functions are color matrices, chains of them compose,
  and nodes that change nothing are left out. A filter that changes nothing has no nodes, and its layer only groups.
- Each node of a filter produces its result within its region, inside the graph's. The region of an input is the region
  of the node that made it, or the graph's for the layer's inputs. A node reads past that region by its edge mode: none,
  duplicate, wrap or mirror. Stitched turbulence tiles its node's region, whose copies join without a seam. A
  displacement map reads its map in its node's space and moves the pixels of its input without converting them. A
  convolution's default divisor counts a kernel sum within rounding of zero as zero.
- Blurs approximate Gaussians, and their cost never grows with sigma: wide blurs and far-reaching filters draw at a
  lower resolution. Dilation and erosion cost the same at any radius on every executor. One reach bounds what any blur
  draws (`prDrawBlurReach`), and every bound that renderers and producers compute for a blur, a shadow or a filter
  derives from it.

## Color

- **Extended sRGB, encoded.** Colors in lists, images and targets are extended sRGB: sRGB's primaries, white and
  transfer function, mirrored below zero and extended past one, unclamped. Producers convert other spaces when they
  record a color or create an image. SDR white is 1.0, and absolute spaces convert with HDR Reference White at 203
  cd/m².
- **Alpha is stated where a color is held.** A color carries no alpha convention, so every field that holds one says
  whether it is straight or premultiplied. Targets and surfaces are premultiplied.
- **The target's format decides its range.** An 8-bit target holds [0, 1] and clips. A half-float target holds extended
  values, and so does every surface of its render but those that composite into an 8-bit one.
- **Blending happens on encoded values**, as the web specifies it, whatever encoding the target's pixels hold.
- **The application maps to the display.** A list and a render know nothing of the display they are shown on. A
  render's target holds extended sRGB, encoded, in 8 bits or half floats (`PrDrawTarget`), and the renderer maps no
  colors. An application that shows a half-float render on a display tone maps the colors whose luminance is past the
  headroom, in linear light, with a knee that keeps their hue (`prColorToneMap`), maps colors into the display's gamut
  by reducing their chroma in OKLCH as CSS Color 4 specifies (`prColorGamutMap`), and encodes them as its swap chain
  holds colors, all in a last pass of its own over the composited render. The display shader does so on the device, in a
  pass that a presenter records, from a table of the most chroma at each lightness and hue (`prColorGamutMaxChroma`),
  which lies within a just noticeable difference of the CPU's search (`pr/draw_display.h`). A render that reads a
  backdrop composites source-over what the target held: a render owns what it draws, and what lies beneath belongs to
  whoever owns the render pass.
- **Headroom is linear light.** A headroom, a limit and a brightness are multiples of SDR white in linear light, and
  core's transfer functions (`PrColorTransfer`) convert between that and a space's encoding.
- **Producers resolve display-dependent colors.** A list holds no color that depends on the display. CSS's
  `color-hdr()` and `dynamic-range-limit` resolve where the page is projected, for the headroom that the host passes,
  and an image brush's `limit` caps its texels in the draw itself.
- **Swap chains report their encoding.** A `gpu` swap chain is created for SDR or HDR (`PrGpuSwapChainIntent`), and its
  device chooses the format and the color space that the platform presents: 8-bit sRGB for SDR, and for HDR, scRGB in
  half floats, linear scRGB, or HDR10's PQ on 10 bits (`PrGpuSwapChainInfo`). The swap chain converts no colors, so an
  SDR render draws into it directly, and an HDR render draws into a texture of its own that the application converts
  into the swap chain's. An application's frame reports the display (`PrAppDisplay`), as
  [rendering.md](rendering.md#the-display-and-the-users-preferences) describes.

## Rendering

A renderer (`pr/draw_renderer.h`) is lib/draw's planner and an executor. Preparing a frame plans the play into a plan
(`pr/draw_plan.h`), then the executor records the plan's offscreen passes; rendering the frame draws the plan's last
passes into the caller's pass. `prDrawRendererCreate` takes the executor that a backend's constructor made, and the
renderer owns it from then on.

### Plans

**A plan is data, not calls**: every decision about a frame that does not depend on how pixels are computed, as
read-only arrays that an executor turns into pixels. An executor never calls back into the planner and never sees a
list. It never culls, snaps, splits a pass, sizes a surface, picks a texture's detail or decides how a layer
composites; it decides only how pixels are computed: pipelines, instance records, rasterization, kernels, threads, and
how it packs and pools the textures of surfaces.

- **Surfaces** hold texels over a box of their own pixel space: the target, what lies beneath it, and transient or kept
  surfaces for layers, masks, list sources, snapshots and filter steps. Each records what made it, for the statistics
  (`PrDrawSurfaceCause`), and the passes that use it (`firstPass..lastPass`), outside which an executor may give its
  texture to another surface. Every surface's format comes from the planner: the target's for the target and what lies
  beneath it, the format of the surface that a surface composites into, and half floats for a filter's steps.
- **Views** read a surface over another surface or over a color, so a filter reads what lies beneath a layer without a
  pass that stacks them. A paint reads a view of a surface alone: a layer over what lies beneath it composites as the
  draws of what it stacks, where nothing scales the result, and is otherwise flattened into a surface first.
- **Passes** draw a pass of the frame's streams into a surface, compute filter steps, or copy a snapshot
  (`PrDrawPassKind`). Each lists the surfaces that it reads, and the plan's order is a valid order: a nested surface's
  pass closes before its parent's, and a pass closes early only where something reads its surface's partial contents.
  An executor may run independent passes in another order or at once.
- **A draw is coverage × paint × clip × blend over a box**, in the pixels of the surface that its pass draws into.
  Coverage is an analytic kind (`PrDrawCoverage`: Solid, Rect, CornerRect, Ring and Shadow), an atlas entry or a path's
  outline. Everything else (ellipses, strokes of boxes and lines, borders, decorations, glyphs, paths and strokes) the
  walk lowers into those. The box limits which pixels a draw changes, never their values.
- **Streams are what a pass draws** (`pr/draw_stream.h`), in the form that executors draw: instances, each a quad of
  whole pixels in the surface's pixels with its color, its paint and up to three covers, grouped into runs that one
  pipeline draws, and the records that they read, laid out as the shaders read them. A draw pass of the plan names its
  pass of the streams (`PrDrawPlanPass::stream`) and an id that names its contents, so an executor may key what it
  derives from it on the id. An executor reads a pass alone, in time proportional to what it holds: its runs, its
  instances and records as it uploads them, its paths' tiles and cells, and the images, ramps and slots that it reads,
  which its records name by their places in the pass until the executor names its textures and ramps' places. Runs join
  instances of one pipeline whatever views they read, so a pass draws once for each run. The stream lowers each draw
  into instances as the walk gives it, with no list of draws between the play and them: its coverage, clip shapes and
  masks are covers of a few kinds (`PrDrawStreamCover`), and a path is instances over the spans that it covers whole and
  over cells of its tiles' coverage. The executor's stream flags (`PrDrawExecutorFlag_StreamSlots` and the others)
  choose how a stream lowers and orders its instances for it.
- **Filter steps** are the planner's evaluation of a filter graph: conversions between encoded color and linear light as
  steps of their own, blur kernels in the plan's data, wide blurs reduced and expanded, a shadow's alpha blurred alone
  and tinted and composited in one step, edge modes and tiles as Pad steps that extend an input over what the step after
  them reads, but for a reduced blur's edge mode, by which its first halving reads its input so that no pass extends the
  input at its own resolution, and a last color matrix folded into the layer's composite. A pass is at most one head, a
  step that reads its inputs at other pixels (a blur, a resampling, a shadow, a pad, morphology and the other spatial
  steps), first, and then a chain of steps that read their inputs at the pixel, each reading at most the result of the
  step before it, up to `kPrDrawPassMaxSteps`; a step that reads two results takes one into its pass. The GPU executor
  runs a pass by one program specialized by its head's kind, with the chain's result in one register.
- **Records are upload-compatible** (`pr/draw_records.h`): each is a multiple of 16 bytes with every field at a
  multiple of its size, so the GPU executor copies a stream's records as they are and its shaders read them in place.

### The planner

One walk visits the play in paint order, with the space, the clips in force, the opacity of the faded layers around it
and the surface drawn into (`draw_planner.h`). It owns, in one place, each decision that every executor would otherwise
make:

- **Space and snapping**: transforms compose in doubles, snapped edges round, transforms that collapse the plane draw
  nothing, and glyphs land at their phases.
- **Culling**: a scope or leaf whose facts miss the visible box is skipped, and a draw keeps only the box of pixels that
  it can change. A scope that holds keyed layers is culled by its facts as the play places them, which the planner
  finds once for the values that the play gives them (`draw_keyed.h`), and so is a layer's surface bounded.
- **Clips**: an axis-aligned rect narrows the clip rect, a rounded or turned rect is a clip shape, as is a border's
  wedge, and anything else draws a coverage mask into a surface of its own, once a draw needs it: until then the clips
  pushed inside it that a mask would hold join it as one region, their intersection (up to 32 of them), so that nested
  clips draw one mask, not one each. Clips that let everything through produce no record.
- **Leaves to coverage**: analytic shapes and rings where a shape has them, the atlas for glyphs and small upright
  paths, and paths flattened at a fixed tolerance in surface pixels (`kDrawTolerance`) for everything else, with strokes
  and aligned strokes lowered (`drawStrokeLower`): a stroked glyph's outline, and an aligned stroke's of a recorded
  path, once for each linear transform, which the atlas keeps. A border draws as rings by band, under each run's wedge
  where its sides differ (`drawBorderRuns`), and as lowered pieces where a side is dashed or dotted or a shape or mask
  clips it. A ring of square contours on whole pixels is the rectangles between them. A shape or a ring of corners that
  the generic program does not compute, of other curves or whose boxes meet, is a path, and a clip of one is a mask. A
  large opaque instance leaves out the instances before it in its pass that it hides whole, so that a background
  beneath another is not shaded, and nothing moves past an instance that reads the destination.
- **Layers**: Direct, Faded or a surface of its own; the surface's box from the visible box and the layer's result area,
  outset by the filter's reach; a space of its own for a projected layer, and a local space at reduced resolution for a
  rotated or skewed filter or one that reaches too far (`drawLayerResolution`); backdrops read through views of what
  lies beneath, resampled into the layer's space where it has its own; masks drawn over only what can show, a mask
  of luminance or inverted computed by steps into a Coverage8 surface, so that every mask is an alpha that multiplies
  the paint; and the composite as one draw in the parent.
- **List sources**: an image brush, a mask or a filter's image over a list renders only the part that can show, at
  the layer's extent, with mip levels if it is sampled through them.
- **Destination reads**: with `PrDrawExecutorFlag_ReadsDestination`, a draw reads its own surface; without it, draws
  that read the destination are batched while their boxes are disjoint, each batch reads a snapshot that a copy pass
  takes, and a play that reads the destination draws into a surface of its own that the render composites.

The executor's capabilities (`PrDrawCapabilities`) parameterize the planner, never the executor's kind: whether a draw
reads its own surface, whether surfaces of one alpha channel exist, and the largest side of a surface. Everything else
is planned identically for every executor, so a CPU-against-GPU test compares identical decisions.

### What the planner keeps

The renderer keeps its planner's work from frame to frame, and every cache keys on identity: a list's id and the
offset of its items, and for pixels, a texture's count of changes.

- **Fragments** (`DrawStreamFragment`). A fragment is what walking one list added to a frame's stream: its runs'
  instances and the records that they read. A later frame that walks the same list under the same space, clips
  where any cuts it, opacity and flags adds the fragment again instead of walking the list, while the atlas pages
  that it reads hold its entries. Its images name their textures, which sample what they hold. A list whose drawing the play
  decides, by keys or slots, or that a clip shape cuts, is walked every frame.
- **A steady frame** (the same play, the same target, nothing changed but what textures hold) returns the frame's last
  plan. It keeps its id, so an executor may replay what it encoded, unless a texture changed: then the images that
  sample it are resolved again, and the passes that draw them take new ids, which an executor encodes again.
- **Kept surfaces** belong to the frame object that drew them, keyed on what they show and the textures that they show
  and their counts: list sources, rendered for the pixels that the clips let through, the pages of the color atlas,
  into which each plan draws only the glyphs that it adds, each into its own cleared box, and the retained contents of a
  layer drawn into a surface, from the first play that draws them, so a compositor's animation of its opacity or
  transform plans and draws only its composite. A layer's contents are retained unless they hold slots, or a backdrop or
  blend that reads past a layer that does not isolate them; contents that hold keyed scopes are retained under the
  values that the play gives those keys, and no others, from their second play under the same values, and drawn again
  when one changes, so that a scroll around a layer draws nothing of it. A layer in its parent's space keeps what shows
  of its result, and once a move by whole pixels shows what it did not keep, what shows and up to half as far again on
  each side, within half of what a frame keeps, which later plays read wherever such moves place it until what shows
  leaves that; what such a move draws again of a layer with a filter is the filter's result, which later plays read
  without running the filter. A layer's kept surface covers what its contents drew, as a transient one does. A frame
  object is prepared again only once the command buffer of its last
  prepare that recorded (one not Pending) was submitted or cancelled, and it learns of a cancel through the command
  buffer's done functions, so it reads only kept surfaces whose work ran or will run first. The frame objects of one
  renderer therefore never depend on the order in which their command buffers are submitted. A surface that the prepare
  after the one that drew it does not read is evicted then, so contents that play once hold their texture no longer than
  a transient surface; others are evicted after prepares without use, or least recently used first past the budget
  (`PrDrawRendererOptions::surfaceBudget`), which applies to each frame object.
- **The atlas** (`draw_atlas.h`) keeps the coverage of glyphs and small paths, filled or stroked, keyed on their
  resources' identity, their scale, their stroke and their phase, on pages of 8-bit coverage in memory that the CPU
  executor reads in place and the GPU executor uploads where they changed. Each entry is rasterized once, with the
  coverage that the uncached fill would have. An entry that a plan found keeps its texels until the plan after it ends,
  a page that a kept fragment reads is kept, and a full atlas empties a page that holds none of those entries. The
  frames of a renderer share its atlas, so an executor applies each plan's page changes in the order in which plans
  reach it. It also keeps the stroked outlines of the glyphs and paths that it does not hold, while plans draw them.
- **Ramps** (`draw_ramps.h`): each gradient ramp's pieces, colors and table, built once and kept while a stream holds
  its table or plans paint it.
- **The color atlas** (`draw_color_atlas.h`), one for each frame object: pages of premultiplied color, each a Kept
  surface, holding glyphs that paint themselves at a scale and a phase, keyed on the glyph's list. A full atlas
  empties a page that the plan found no glyph on, which takes a new key, so that fragments planned with the old page
  read it while the frame keeps it; a page that the frame dropped is emptied at the next plan.
- **Glyph lists**: the lists of glyphs that paint themselves: color layers, and what the glyph decoders record of
  SVG glyphs and bitmap glyphs, whose images are textures of every mip level, each dropped once plans stop asking for
  it.

### Executors

| backend | host provides | fidelity |
| --- | --- | --- |
| `gpu` | a `lib/gpu` device with shaders | complete |
| `cpu` | memory for pixels: a memory device | complete |
| `canvas` | a web page's canvases | the browser's Canvas 2D |

- **`gpu`** draws a pass's stream as it is: it uploads the instances and records, renders each path tile's coverage
  once into a cell of the pass's coverage textures by the Tiles program, and draws the runs, each step pass a pass of
  its own; a pass headed by a wide dilation or erosion first runs passes of three taps each, ever further apart, whose
  windows sum to the radius. It keeps what it derived from a segment in device memory, keyed on the segment's id, while
  a plan of its frame references it, so a steady frame uploads and derives nothing; the segments that one prepare
  derives share one buffer, and the few live segments of a buffer that holds mostly dead ones move into a new one on the
  GPU. Its draws are programs, each with pipelines of its own, and every program reads one layout
  of instance (`PrDrawStreamInstanceQuad`). The generic program computes any instance, each part of the kind that its data
  names: a paint that is a color, a texture's sample through the sampler that the stream chose from coordinates that
  the pixel's point maps to, a view's texel or a gradient's ramp (a diamond's as a linear gradient of the point's
  distances from its center); times each cover's coverage, a rounded rectangle's or a ring's of elliptic or square
  corners whose boxes do not meet (so that a pixel evaluates one corner), a shadow's or a clip's wedge's in closed form,
  in local space so that any affine map is the same code, at the pixel's area or at its center for an aliased shape, or
  one texel of a coverage texture: an atlas page, a cell of the pass's coverage textures, or a view of coverage whose red
  holds it for a surface of one channel and alpha for one of color. A large shape, ring or box shadow draws as
  instances of its slabs (`drawSlabsOf`): its coverage along its edges, Solid where it covers whole, nothing over a
  ring's middle or within a drop shadow's caster. Three programs compute what common instances need alone, and the
  stream gives them an instance only where it is all that the instance needs: Solid, a color; Glyph, a color times one
  texel of coverage (so that glyphs and the paths drawn with them, their solid spans by a white texel, are one draw);
  and Image, a texture's sample or a view's texel (of a surface of color or of one channel, a variant that the frame
  chooses by its plan). These programs, in draw_gpu_programs.slang, draw every instance. A plan asks at once for every
  pipeline that it draws with, and they compile together in the background where the device can (lib/gpu's deferred
  pipelines: on Metal and WebGPU by the API, elsewhere in jobs of the device's task pool). The generic and Read programs
  have variants, specialized by the kinds of paint, gradient and cover of the instances that they draw, which the driver
  compiles with the code of other kinds left out. A frame needs the pipelines of the generic program, Read's variant
  that names no kind, and the Tiles and step programs: until each can draw, a frame that waits blocks where the device
  can, and any other is Pending. It never waits for the pipelines of Solid, Glyph and Image, nor for the generic and
  Read programs' other variants: the generic program, and Read's variant that names no kind, draw their runs, with the
  same instances and the same pixels, until they are ready. An instance joins the newest open run of its class that no
  run opened after it overlaps, an instance that writes the destination keeps its place, and on a device of slots an
  instance joins a run only if one draw binds the textures of both, so that a pass draws in few draws. Small surfaces
  whose passes can move share one texture and one render pass. A pass of steps runs the step program specialized by
  its head's kind. Its shaders are Slang, compiled for each API at build time, once for devices with bindless and once
  for slots alone. Instance colors and ramps are half floats, so one record layout serves 8-bit and half-float targets.
  Images, list sources and projected layers are textures with real mip levels, which the hardware's samplers alone
  filter: a shader moves a tap into its copy, or clamps it within a part of a texture, and reads no texels of an image
  itself. An image is sampled where its texture holds it, and a record of its paint maps its points into its rect
  there. A copy is the slow path, which the stats count by its reason (`PrDrawImageStats`): a flat texture
  (`pr/texture_flat.h`), made once and keyed by the texture's count of changes, of part of a texture that the paints
  would read past, a limit applied to its texels, a picture of straight alpha that a filter reads, premultiplied, or a
  picture of Y'CbCr resolved into RGB. Blends that the API lacks read the destination, by a
  Read program of a color or a view's paint (the walk draws any other paint into a view first), through framebuffer
  fetch or a snapshot. A head reads its input through the sampler anywhere: every surface that a step reads at other
  pixels than its own has a transparent gutter of a texel around its box, and a head's taps clamp to the gutter; what
  has none (a host's texture, a surface whose texture is exactly its box, a view over another view or a color, or more
  of a surface than the step reads) is first drawn into a texture with one, over what the step reads of it. Preparing
  fails with Lost once the device is lost, Limit where the device has no memory for what a frame needs, and
  NotSupported where a pipeline cannot be made, and keeps nothing that failed.
- **`cpu`** draws a pass's stream as the GPU's generic program computes each instance, a row at a time in lanes of
  sixteen pixels (`lib/simd`): its paint times its color times each of its covers' coverage, composited by its run's
  mode, with each path tile's coverage computed once per pass as the Tiles program computes it. A shadow is the generic
  program's, which approximates the closed form of its shape's Gaussian (`prDrawPlanShadowCoverage`, which defines it),
  the more closely the wider its blur. One sampler reads every image (levels, anisotropic taps, tiles and Y'CbCr planes)
  and one compositor every operator and blend mode, in 255ths where 8 bits hold the result and in floats elsewhere.
  Rows of its own surfaces are padded to whole chunks of lanes, so a span's last chunk loads and stores in place. It
  draws a pass in bands of rows, each band every run in order, and computes a pass of steps in bands of rows, keeping a
  band of each step, on the threads of a task pool that the program gives it (`PrDrawCpuOptions::pool`).
- **`canvas`** runs no plan: it translates plays through the translators' walk into calls on a canvas's 2D context, so
  the browser rasterizes paths, strokes, gradients, patterns, images and shadows. The walk lowers what the context
  cannot express into fills and clips, and a layer with an effect draws into a canvas of its own. What the context
  cannot draw at all, such as a filter other than chains of blurs and drop shadows, a projected layer or a brush that
  the context has no paint for, the rasterizer that the host gives it renders on the same device, and the context draws
  its pixels. The selector gives it a CPU renderer, so a build that offers the `canvas` executor links the `cpu` one.
  The page keeps from frame to frame what does not change: glyph outlines and paths as Path2D objects, by glyph and by
  path id, and what the rasterizer rendered as canvases, by the walk's keys of its parts. One scheme on the executor's
  side ages them all and tells the page what to drop: a path or a raster when a frame draws without it, and a glyph
  when many have. What it keeps is bounded: rasters to 64 MiB of texels, past which a raster draws for its frame
  alone, and glyphs to 8192, past which those that the last frame did not draw are dropped.

### Reference paths

Every optimization has a reference path that renders the same pixels without it, within the executors' tolerance. The
planner's are `PrDrawPlanReferenceFlags` (`prDrawRendererSetReference`): every layer takes a surface, every shape is a
path, every draw keeps its whole box, every filter node is a step at full resolution, every frame plans anew, and every
frame draws its kept surfaces anew. Each executor has its own for its own optimizations (`PrDrawGpuReferenceFlags`). The
tests compare one play planned with and without a flag on one executor, and one plan on the CPU and GPU executors. A
host never takes a reference path.

### Statistics

A frame reports what preparing it did (`prDrawFrameStats`, `PrDrawStats`): the counts of its plan (`PrDrawPlanCounts`,
which the plan holds, so a steady prepare reports them too): passes, splits, surfaces and their pixels by cause, kept
surfaces read and drawn, draws, draws culled and occluded; what the prepare did: fragments taken and planned, atlas
entries rasterized, glyphs drawn into the color atlas and the time that planning took; and the
executor's device passes and draws, primitives by pipeline, uploads and the bytes of the textures that it keeps for
surfaces. `./dev.sh bench draw`, `pr_shell --draw-stats` and the browser's statistics panel show them, and
`prDrawPlanDump` prints a frame's plan.

A host that passes `PrDrawTarget::times` learns the GPU's time on what the prepare recorded, by the causes of the
surfaces that it drew (`PrDrawGpuTimes`), on a device with span timestamps. The prepare makes each run of work that one
render pass holds a span of the command buffer, and adds up the spans' shares (`PrGpuSpanTime`), so that work that
runs at once on the GPU is not counted twice. The browser's statistics panel shows them beside the frame's whole GPU
time, whose rest is the render into the window.

## GPU integration

- The host owns the device and the passes. Preparing a play (outside any pass, given only the size and the target
  format) records uploads and offscreen passes into the host's command buffer. Rendering draws into a rectangle of a
  pass that the host opened, over what the pass holds. Several frames may share a pass.
- For each frame that the host presents, it prepares each frame object once and renders it once, in the command buffer
  that the prepare recorded into, and then submits that command buffer. A host that renders nothing after a prepare,
  as when its swap chain has no frame for it, still submits: the prepare's passes draw kept surfaces that later
  prepares read. The command buffers of different frame objects may be submitted in any order. Cancelling one instead
  is safe and undoes only the prepare's passes and its render: what it uploaded or moved between buffers of the device
  runs either way, and the renderer draws again the kept surfaces that a cancelled prepare drew.
- Compiling pipelines is the slowest part of a cold frame, so a prepare asks for all that its plan needs at once, and
  the frame waits for the slowest rather than their sum. A frame that does not wait (`prDrawFrameSetWaits`), as a
  presenter's does, and any frame on a device that cannot wait, as a page's, returns Pending while one compiles that
  nothing stands in for, having recorded nothing into the host's command buffer: the host submits what else it
  recorded there, shows the frame before, nothing before its first, keeps its thread on its events, and prepares again
  at a later refresh. Its output asks for that frame and is settling (`PrAppOutput`).
- Every executor is created over a `lib/gpu` device. The target's `commands` and the render's pass are the device's
  (`PrGpuCommands`, `PrGpuPass`), which may wrap the host's native ones. A host's texture that a list samples is a
  `PrTexture` of the device. A texture that lies beneath a render is a `PrGpuTexture` of the device. An executor may
  destroy what it creates as soon as the work that uses it is recorded, and the device keeps it until that work is done.
- What lies beneath a render, for its backdrops, is given at prepare time as a color, a texture or a function that draws
  it again (`PrDrawBeneath`). Otherwise, what lies beneath is transparent.
- The CPU executor renders on a device whose textures are texels in memory (`PrGpuNativeTargetKind_Pixels`), such as the
  memory and Canvas 2D devices. A frame draws directly into the texels of the pass's attachment, over their existing
  contents, while the pass runs (`prGpuPassNativeDraw`). It reads the textures that it draws in place
  (`prGpuTextureNative`). To render into its own pixels, an application renders into a texture that adopts them
  (`prGpuTextureAdopt`), as `prDrawRendererRenderPixels` does.
- The Canvas 2D executor renders on a device whose textures are web page canvases (`PrGpuCanvas`). A frame draws through
  the 2D context of the pass's attachment while the pass runs (`prGpuPassNativeDraw`). The device keeps each texture's
  canvas and texels in sync, so the `canvas` and `cpu` executors can share one device, its textures and its swap chains.
- There is no global device state, and an executor never assumes that it is the device's only user.
- A renderer belongs to the native device that its driver was made on. When the device is lost (`pr/gpu.h`), preparing
  fails, and the host destroys the renderer with the device and makes one on the new device, whose first prepare makes
  again what it draws with.
- What a render draws belongs to the host.

## Documents

A list says what a page looks like. A document format also says what the page means, and wants text as text. Writers
(`pr/draw_writer.h`) turn plays into documents, one play for each page, and three pieces keep lists themselves free
of any one format: marks in the lists, a semantic tree beside them, and the writer that joins the two.

### Translators

The translators' walk (`pr/draw_translate.h`) draws a play through another API or format: a document's content, a Canvas
2D context, or another engine in compare/draw. It keeps what every translator would otherwise repeat: the space of the
transforms from the root and its snapping, the area that the clips let through, culling, embedded lists, scopes under
a transform that collapses the plane, and the marks with the area that their content covers. A format receives drawing
in paint order through its hooks (`PrDrawTranslateFormat`), each scope that it opens closed in nesting order.

A translator draws each item as natively as its format allows, decided item by item from the format's capabilities
(`PrDrawTranslateCaps`):

- **Native**: an item that the format has a form of draws in that form.
- **Lowered**: an item that the library breaks into what the format draws draws in pieces: a border into fills
  (`drawBorderLower`), a decoration into its area, a stroke that the format cannot express into its outline
  (`drawStrokeLower`), a gradient into stops that sample its ramp (`prDrawGradientStops`), a nine-slice into images of
  its pieces that show (one of too many rasterizes), and an image brush of one tile into a clipped image.
- **Rasterized**: anything else is drawn by a renderer on a device that keeps its texels in memory, such as the CPU
  renderer, into pixels that the format places as an image where they lie. This covers filters, backdrops, shadows that
  the format cannot cast, masks it lacks, projected layers, gradient forms, blend modes and operators that the format
  does not have, color glyphs, and brushes over lists.

The walk rasterizes a part of a list as the planner renders a layer's contents: sibling items that close every scope
that they open, under the space that the walk holds where they lie, so the translator copies no item and records no
list. What is rasterized reads only what the walk renders, so drawing that reads what lies beneath it, as a blend
mode, an operator or a backdrop that the format lacks does, is rasterized with everything beneath it back to the start
of the layer or the play that it is drawn into. A rasterized scope is one image, in the first mark that the scope holds,
so the structure still reaches it, and the image carries the text of the glyph runs that it holds
(`PrDrawTranslateImage::text`), so a format with text puts that text in its place.

An image of a texture holds only what can show: the texels that the clips let through where it is drawn, and the
filter's reach around them. Its density is capped at the rasterizer's: a texture minified past twice the raster scale
gives a mip level of its texels instead, so a document holds an image at about the resolution it rasterizes at. Equal
keys (`PrDrawTranslateImageKey`) name equal texels, so a format keeps one copy of an image however often it is drawn.

What one draw costs a format is bounded whatever the play asks for: an image that the walk renders or reads from a
texture holds at most 4096 by 4096 pixels' worth, at a lower density past that, and a scope nested deeper than 64
scopes and embedded lists is rasterized whole, so the format's nesting is bounded too.

A translator that draws frame after frame, as the Canvas 2D executor does, keeps what the walk rasterized
(`PrDrawTranslateFormat::held`): the walk gives a part that it renders a key, which it gives again while the part's
list, its placement and the textures that its render read hold still, and renders nothing for a key that the format
says it holds.

### Writers

A writer is an interface of its own, beside the renderer. A renderer fills pixels; a writer emits the bytes of a
document, which the host receives through a function as they are written. A document is a sequence of pages, each a play
on a sheet of an extent in px, written between `prDrawWriterBegin` and `prDrawWriterEnd`. Pages may arrive one at a
time, as a paginator makes them. Every writer draws its pages through the translators' walk.

| backend | output | text |
| --- | --- | --- |
| `svg` | SVG 2, a document of its own for each page, since SVG has no pages | glyph outlines, shared between uses on the page |
| `pdf` | PDF 2.0 (ISO 32000-2), tagged when a structure is given | embedded subsets of the fonts, with ToUnicode maps |

Both formats are written for interchange: what lib/draw expresses and the format has a form of stays in that form. A
PDF layer is a transparency group, and a masked layer is painted through a soft mask (ISO 32000-2, 11.6.5), so the text
that it holds stays text. An SVG layer is a group, with its mask as a `mask` and its filter as filter primitives, each
node of the graph its primitive or a short chain of them; a box shadow is a blurred path cut to its caster. What lies
beneath a layer, which SVG has no input for, rasterizes. An image samples as its draw says: PDF interpolates only a
smoothly sampled image, and SVG renders a nearest-sampled one pixelated.

- **Sheets and boxes.** A page is a sheet (`PrDrawWriterPage`): its play is drawn on the sheet's extent, and it gives
  the boxes that print production reads, the bleed box that its content is clipped to and the trim box of the finished
  page, as css-page-3's bleed area and page box. The producer decides the sheet, and the writer records what its format
  can. A PDF page's MediaBox is the sheet, with a BleedBox and a TrimBox where each differs from it (ISO 32000-2,
  14.11.2). An SVG page is the sheet, since SVG has no such boxes. A page whose sheet is its page box writes neither
  box.
- **Units.** A page's extent is in px. A PDF page is in points, 72 to the inch, and CSS defines 96 px to the inch
  (css-values-4/#absolute-lengths), so the page's transform scales by 3/4 and flips y. An SVG page keeps px.
- **Rasterizing.** A writer rasterizes with the renderer of its options (`PrDrawWriterOptions::rasterizer`), at its
  raster scale (`PrDrawWriterOptions::rasterScale`), in target pixels per px, and reads the texels of the textures that
  its pages draw from that renderer's device. Without a renderer, it omits both and writes everything else.
- **Text is a font.** A PDF glyph run shows the subset of its font's glyphs by glyph id, so the glyphs are the font's
  own, which a reader can select and search. An SVG document draws the outlines of its glyphs (`prFontGlyphOutline`),
  each defined once in thousandths of an em and placed by `use` at its position in a group of the run's em, because SVG
  has no way to show a glyph by its id: a `text` element shapes its characters again, and the shaping of another reader
  can differ. A run's text, when the run carries it, labels its group (`aria-label`), so the document still reads. A
  run painted by a brush cuts a rect that the brush paints, so the brush paints in the run's space. An image that the
  walk rasterized from text is labelled with that text in SVG, and is a span with that text as its replacement text in
  PDF.
- **SVG is grouped by transform.** Leaves that share a transform share a group that carries it, and each is written in
  the group's space. A texture's image is defined once and used by each draw, through a viewport that cuts it to its
  source.
- **Text is compact.** A PDF shows the glyphs of a line as one `TJ` array at the run's size, whose numbers move the text
  position only where layout placed a glyph away from where the font's width leaves it. A gap that most glyphs of the
  line share, as letter spacing leaves, is the character spacing (`Tc`), which a reader that extracts text counts as
  part of each glyph. Runs that follow one another share a text object and move between lines by `Td`. The writer leaves
  out an operator that would select the color, alphas or font that the graphics state already holds.
- **Fonts are subset where they are written.** `lib/font` writes a subset of a font's file (`prFontSubset`): TrueType
  outlines in an sfnt, or CFF charstrings in a bare CFF table, in both cases with the glyph ids of the font kept, so
  that a run's ids name the same glyphs in the subset. A font whose outlines its file does not hold, as a variable
  font's instance away from its default, a font with synthetic bold, or a CFF2 font, is subset as CFF charstrings of the
  outlines that it draws. A font with no subset, of bitmap strikes only, has no outlines to show: the walk rasterizes
  its glyphs, as it does color glyphs, and the image carries the run's text. Synthetic oblique is the text matrix's
  shear, and size-adjust scales the text's size.
- **Text maps back to characters.** A run that carries its text (`PrFontGlyphRun::text`) and the cluster of each glyph
  maps each glyph to the characters of its cluster in the font's ToUnicode map. Where a glyph's characters differ
  between its uses, or where a cluster's characters do not divide among its glyphs, as with a ligature or a reordered
  cluster, the run's text is its replacement text (ISO 32000-2, 14.9.4) instead. A run without its text maps each glyph
  through the font's character map, inverted once for the font (`prFontEachCodePoint`). A font's widths list each run
  of consecutive glyphs as one array.
- **Streams are compressed** with the writer's codec (`lib/compress`), and images are written as their pixels, with a
  soft mask for alpha, compressed the same way. A writer without a codec writes them as they are. With a codec, a
  PDF's objects that are not streams, such as its structure elements and annotations, are compressed in object
  streams, which a cross-reference stream finds (ISO 32000-2, 7.5.7 and 7.5.8). A writer given a task pool
  (`PrDrawWriterOptions::tasks`) compresses several streams at once on its threads, and writes them in order, so the
  file is the same with or without one; a host that owns a pool gives it to its writers. The file's syntax and
  structure are `lib/pdf`'s writer's ([pdf.md](pdf.md)).
- **A PDF has an identifier**, which PDF 2.0 requires: a hash of the bytes before its trailer, so the same pages make
  the same file. Its XMP metadata gives its title and language.
- **A tagged PDF is accessible** as PDF/UA-2 (ISO 14289-2) defines it, where the writer can make it so. Content that no
  node names is an artifact. A destination within the document leads to the structure element as well as to the page.
  Every glyph maps to Unicode, through its cluster's text or the font's character map when the run gives it none. A
  heading without a level is written as `H2`, and a note as `FENote`, since PDF/UA-2 allows neither `H` nor `Note`. A
  table's cells are placed on its grid, their spans cut where they would overlap, and short rows padded with empty
  cells, so that it is regular. A description list has `Description` numbering. A form field's element holds the
  content within it, since a `Form` element holds no element that content could be in, with `PrintField` attributes
  that give its kind, its checked state and its name. What only the document's producer knows the writer does not make
  up: it claims PDF/UA-2 in the metadata only if the document has a title and a language, every figure and formula has
  alternate or replacement text, and every table has at most one caption, at its start or its end. A document without
  them is tagged all the same, without the claim. An HTML document gets these from its `title`, its `lang` and its
  images' `alt` (HTML-AAM): the writer reads an image without `alt` as content that lacks its description, not as
  decoration.
- **An archival PDF is PDF/A-4** (ISO 19005-4), which a writer writes when it is asked to
  (`PrDrawWriterOptions::archival`), and claims in its metadata. Its device colors are sRGB, the space that every color
  of the writer is in, which the document's output intent gives as an ICC profile that `lib/color` writes
  (`prColorProfileWrite`). Its images do not ask the reader to smooth them, as PDF/A requires. Everything else that
  PDF/A requires every PDF of the writer already is: fonts embedded with their widths, every glyph mapped to Unicode,
  no encryption, nothing external, links as the only annotations, and an identifier. The level is plain PDF/A-4, not
  4f or 4e, since the writer embeds no files and no 3D content. A tagged archival document claims PDF/UA-2 as well when
  it meets it. Archiving is a choice and not the default, since a reader then scales images without smoothing: a
  user asks for it, as `--archival` of `pr_shell`, the browser's Print for Archiving, and the viewer's Prax → PDF/A
  do.

### Marks

A list carries the semantics of its content only as marks: mark scopes (`prDrawPushMark`), which nest with the
list's other scopes and label the items inside them with a producer's key, such as the DOM node behind a layout box.
A mark has no effect on pixels, and a renderer skips it.
A key may have many marks, such as the lines of a paragraph or the pages of a table, and a list is in paint order,
which is not reading order.

A producer marks content only: text and replaced elements. Box decoration, such as backgrounds, borders and rules, is
left unmarked, so it is decoration by default, an artifact in PDF's terms. Layout marks only when its client asks, so a
tree painting for a screen records no marks.

### The semantic tree

The semantic tree (`lib/semantic`, `pr/semantic.h`) is an object of its own, beside the lists, that says what the
content means: nodes in reading order, each with a role and children. A node's role is one of WAI-ARIA 1.2's, which
HTML maps its elements to and the platforms' accessibility interfaces map from. A node also has a structure type, one
of ISO 32000's standard types (14.8.4), which it takes from its role unless its producer names one that says more, as
for ruby. A child is a node or a key, which stands for every mark of that key, in paint order. A node also holds what a
reader needs beyond the content: a name, a description (a table's summary), the value, range, states and actions of a
control, replacement text, the expansion of an abbreviation, its language, a title, a cell's header cells, and for a
link its URI or its destination. A heading's type is `Hn` with its level, any level from 1, or `H` when its nesting
gives its level, and a producer's own name for a type that maps to a standard one stays beside it. The tree knows
nothing of the web. Its producer decides reading order, and the tree's order is reading order, whatever the paint order
was.

A paged tree's content lies on pages. A key child and a node's bounds name their page, and bounds are in that page's
space. A destination is the key whose marks it leads to, a page and a point on it, or both, and may keep the name that
the document gave it. The structure of a paged tree comes first and costs no page's content: each key's text and bounds
fill in when its page is read, which the tree asks its producer for as a reader needs it, and the tree's revision
counts the changes, so a reader that keeps what it learnt knows when to ask again. A tree that embeds a paged tree
places each of its pages where it shows, with an offset, a scale and a clip.

The tree serves more than PDF. Accessibility and automation read the same tree, joined to the marks of a window's frame
in place of a document's pages. A node that embeds another producer's tree, as a browser's chrome embeds its page, opens
a scope of keys: below it, the keys are the embedded producer's, whose marks lie within the marks of the node's own key.

### The join

The writer joins the marks to the tree. As it writes each page, it records each mark: its key, its page, the id of its
marked content, and its bounds on the page. At the end it resolves the tree.

- A key child becomes the marked content of each of its marks, as content references, on whatever pages they fell. One
  node may span pages.
- Content in no mark, or in a mark whose key no node names, is an artifact.
- Marked content belongs to the stream that it is in. Sequences with ids never nest, and each nests with the graphics
  state of its stream: a mark's content in a page and in the form of a layer inside it is a sequence in each, under the
  page's and the form's own keys of the parent tree, and the page paints the form outside its own sequences. A soft
  mask's group is no content, and is an artifact.
- A node's structure type is its own, or its role's. Its name is the alternate text of a figure, a formula or a link,
  whose content a reader replaces with it.
- A link's annotations are the bounds of its content's marks, one rectangle for each mark, and an annotation for each
  page that they fall on, each a child of the link's node.
- A link to a key goes to the first mark of that key: its page, and the top left of its bounds.
- A link to a page goes to its point on that page, which keeps the reader's place in a coordinate that it leaves
  out.
- A table's description is its summary, and a cell's header cells are its headers, by the IDs that the writer gives
  them.
- The outline (bookmarks) follows the headings, nested by level, each going to its first mark.
- A key without a mark, or a destination that has none, leaves out the reference. Nothing fails.

A writer given no structure writes no tags, and every mark is ignored.

## Producers

This table shows how producers' features map to items.

| source feature | becomes |
| --- | --- |
| **CSS** | |
| `background-color`, `background-image` layers, `background-blend-mode` | a Rect or CornerRect `Shape` per layer, image or gradient brush with tiles, the paint's blend mode |
| gradients, `repeating-*`, color hints, `in <colorspace>` | brushes: extend, stop hints, `interpolationSpace` and `hueMethod` |
| `border`, `border-radius`, `corner-shape` | `Border`, corners |
| `border-image`, `mask-border` | a nine-sliced `Image`, over a list for a gradient |
| `box-shadow`, `text-shadow` | a Drop or Inner `Shadow`; a layer with a shadow filter for text |
| `outline` | `Border` outside the box |
| `overflow`, `clip-path`, `mask-*` | a CornerRect clip of `prCornerRectInset`, a Path clip; a layer's mask over a list composing the layers |
| `filter`, `backdrop-filter` | the layer's filter, backdrop |
| `opacity`, `mix-blend-mode`, `isolation` | the layer's opacity, blend mode, isolation |
| `transform`, `perspective` | a transform scope; a projected layer |
| `text-decoration`, `-webkit-text-stroke`, `background-clip: text` | `Decoration`; stroked `Glyphs`; a layer masked by the glyphs' list |
| `image-rendering`, `object-fit` | sampling; source and destination rects |
| **SVG** | |
| shapes, `d` | Rect, Ellipse, Line, Polyline and Path geometries (arcs converted by the path builder) |
| `fill-opacity`, `stroke-opacity` | the color's alpha, or the brush's opacity |
| `opacity`, `mix-blend-mode`, `isolation` | the layer's opacity, blend mode, isolation |
| `transform` | a transform scope |
| `paint-order` | the order fill, stroke and markers are recorded in |
| `vector-effect: non-scaling-stroke` | a stroke whose width the producer divides by the scale it draws under |
| `marker` | an `Embed` of the marker at each vertex |
| gradients, `objectBoundingBox` | brushes, `ObjectBounds` space |
| `pattern` | image brush over a list |
| `clipPath` of shapes; of text or `use`; `mask` | a clip; a layer with an alpha mask; a layer's mask |
| `filter` | filter graph |
| `textPath`, `rotate` | `Glyphs` with per-glyph transforms |
| `shape-rendering`, `image-rendering` | edges; sampling |
| **Canvas 2D** | |
| `fillRect`, `strokeRect`, `fill`, `stroke`, `fillText`, `strokeText` | `Shape`, `Glyphs`, with or without a stroke |
| `clearRect` | a Rect `Shape` composited by Clear |
| `globalAlpha`, `globalCompositeOperation` | the paint's alpha; operator or blend mode, around the draw in a layer where the operator changes what lies beneath a transparent source (`prDrawCompositeIsUnbounded`) |
| `filter`, `shadow*` | the draw inside a layer with a filter |
| `save`, `restore` | the producer's list, closing scopes |
| `drawImage`, `createPattern` | a rectangle filled with an upright image brush. For a canvas, the brush draws a snapshot of its bitmap (`prCanvasSnapshot`) |
| `putImageData`, `getImageData` | `Pixels` of an image of the data; the canvas's pixels, replayed in memory by a CPU renderer, never read back from a GPU |
| `isPointInPath`, `isPointInStroke` | the path toolkit |
| `roundRect`, `ellipse`, `arc` | CornerRect, Ellipse and Path geometries |
| **Lottie** | |
| shapes, fills, strokes, gradients | `Shape`; brushes, opacity stops merged at the union of their offsets |
| trim paths, repeaters, rounded corners | the importer's geometry |
| merge paths, offset paths, mask expansion | `prPathPolylineCombine`, `prPathPolylineOffset` |
| masks and their modes, track mattes | a clip, or layer masks over lists composing the masks by operator |
| precomps, time remap | their items in place, clipped; the importer evaluates time |
| layer blend modes (hard mix included), effects | the layer's blend mode, filter graph |
| text and its animators | a `Glyphs` run a letter, under the letter's transform |
| **PDF** | |
| axial and radial shadings | Linear and Radial brushes, Pad, with a hard stop to transparent at an end that is not extended |
| function-based shadings | an image brush of the function sampled at the list's resolution |
| free-form, lattice, Coons and tensor-product mesh shadings | mesh brushes |
| tiling patterns | an image brush of a list's tile, repeated |
| stencil masks | an image brush in the fill's color, or a pattern's fill in a group that the mask masks |
| soft masks | a group mask from a list, Luminance or Alpha |
| transparency groups, the page group, a fill and stroke in one operator | groups: isolated, knockout |
| marked content | marks |
| **XAML** | |
| brushes (`MappingMode`, `SpreadMethod`, `ColorInterpolationMode`) | brushes: `ObjectBounds` or `User` space, extend, `srgb-linear` interpolation |
| `ImageBrush`, `VisualBrush`, `DrawingBrush`, `TileBrush` flips | image brushes over textures and lists, Reflect tiles |
| `Pen` | `PrDrawStroke`, with per-end and dash caps |
| `RenderTransform` | a transform scope |
| `CombinedGeometry`, `GeometryGroup` | `prPathPolylineCombine`, fill rule |
| `OpacityMask`, `Effect` | a layer's mask with a brush; the layer's filter |
| `EdgeMode`, `BitmapScalingMode` | edges, sampling |
| **Illustrator and After Effects** | |
| appearance stack (several fills and strokes) | several items over one path |
| stroke alignment, width profiles, gradient within a stroke | stroke alignment, profile, brush |
| arrowheads, dash alignment | producer lists and dash arrays |
| knockout and isolated groups, opacity masks, clipping groups | a layer's knockout, isolation, mask; clips |
| glows, feather | filter nodes |
| **Figma** | |
| several fills, image fill modes | several items; image brush transform and tiles |
| angular and diamond gradients | Conic and Diamond brushes |
| per-side stroke weights | `Border` |
| corner smoothing | a CornerRect with superellipse corners |
| drop and inner shadows | a Drop or Inner `Shadow` on rectangles; filters elsewhere |
| layer, background and progressive blur; noise | the layer's filter and backdrop |
| masks, boolean groups | a layer's mask; `prPathPolylineCombine` |

## Testing

- Unit tests check primitives exactly, and geometry tests measure area at 8× resolution. Lowering algorithms are tested
  as geometry.
- The planner is tested through its plans (`prDrawPlanDump`), and the executors through plans built by hand, so each
  side tests against the plan's contract alone.
- The GPU executor's renders are measured against the CPU executor's on the same plan, within a declared tolerance, and
  each optimization of the planner and of each executor against its reference path. On the web, the GPU executor's
  tests run again in a page, on its WebGPU, which reads the destination through snapshots, and the Canvas 2D executor's
  tests run there against the CPU executor on the page's canvases (`./dev.sh test web draw_page`).
- Every feature gets a captioned drawing when it lands, in `examples/draw_features`, a library of drawings and an
  application that shows them (`./dev.sh example draw_features`). The library also holds dense workloads that measure
  the renderers.
- `./dev.sh bench draw` renders every drawing on every renderer configuration, and reports CPU and device time and the
  frame's statistics (`PrDrawStats`). Its collections are the feature drawings, the workloads, the limits, and the
  vector artwork of `examples/draw_gallery` (`--collection Gallery`). `--images <directory>` writes what each row
  rendered as a PNG, so that the renderers' renders of a drawing can be compared by eye. `./dev.sh bench draw-pages`
  renders captured pages the same way, and `./dev.sh bench draw-plan` measures planning alone, anew and steady.
- `./dev.sh compare draw` renders the same drawings and pages with lib/draw's renderers beside other engines, which draw
  through the translators' walk, and checks that they agree.
