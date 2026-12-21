// Workloads: dense drawings that each stress one route through a renderer, for measuring it. The last one mixes them as
// a user interface does, interleaving work that batches separately.

#include "examples/draw_features/workloads.h"

#include "pr/array.h"
#include "pr/string.h"
#include "pr/texture.h"

#include "examples/draw_features/drawing.h"

namespace drawings {

using namespace pr;

namespace {

// Returns a color from a small palette, by index.
PrColor paletteColor(uint32_t i) {
    static const PrColor colors[] = {
        {.95f, .45f, .35f, 1},
        {.30f, .62f, .92f, 1},
        {.40f, .78f, .48f, 1},
        {.96f, .76f, .25f, 1},
        {.66f, .48f, .90f, 1},
        {.25f, .75f, .78f, 1},
        {.92f, .48f, .70f, 1},
        {.55f, .58f, .62f, 1},
    };
    return colors[i % 8];
}

TextStyle uiText(float size, PrColor tint = kInk) {
    TextStyle style;
    style.font = fontNamed("NotoSans.ttf");
    style.size = size;
    style.paint.color = tint;
    return style;
}

// Calls `each` for the cells of `size` with `gap` between them, over the area, with each cell's rectangle, index,
// column and row.
template <typename Each>
void cells(PrRect area, PrVec2 size, float gap, Each each) {
    uint32_t columns = uint32_t((prRectWidth(area) + gap) / (size.x + gap));
    uint32_t rows = uint32_t((prRectHeight(area) + gap) / (size.y + gap));
    for (uint32_t r = 0; r < rows; ++r) {
        for (uint32_t c = 0; c < columns; ++c) {
            float x = area.left + float(c) * (size.x + gap);
            float y = area.top + float(r) * (size.y + gap);
            each(prRectAt(PrVec2{x, y}, size), r * columns + c, c, r);
        }
    }
}

constexpr PrRect kArea{20, 20, 1080, 780};

// ---------------------------------------------------------------------------------------------------------------------
// Workloads

void solidRects(PrDrawRecorder* recorder, float, float, double) {
    cells(kArea, PrVec2{24, 16}, 2, [&](PrRect r, uint32_t i, uint32_t, uint32_t) {
        prDrawShape(recorder, prDrawGeometryRect(r), {.color = paletteColor(i)});
    });
}

void fractionalRects(PrDrawRecorder* recorder, float, float, double) {
    cells(kArea, PrVec2{24, 16}, 2.3f, [&](PrRect r, uint32_t i, uint32_t, uint32_t) {
        float dx = 0.37f;
        float dy = 0.63f;
        prDrawShape(recorder, prDrawGeometryRect(PrRect{r.left + dx, r.top + dy, r.right + dx, r.bottom + dy}),
            {.color = paletteColor(i)});
    });
}

void roundedRects(PrDrawRecorder* recorder, float, float, double) {
    const float radii[] = {2, 4, 6, 10, 14};
    cells(kArea, PrVec2{40, 26}, 4, [&](PrRect r, uint32_t i, uint32_t c, uint32_t) {
        PrCornerRect rr = prCornerRectRound(r, radii[c % 5]);
        if (i % 7 == 3) {
            // A tab: rounded on top only.
            rr.corners[2] = rr.corners[3] = PrCorner{};
        } else if (i % 7 == 5) {
            // Elliptical corners.
            for (PrCorner& corner : rr.corners)
                corner = prCornerRound(PrVec2{12, 5});
        }
        prDrawShape(recorder, prDrawGeometryCornerRect(rr), {.color = paletteColor(i)});
    });
}

void strokedRects(PrDrawRecorder* recorder, float, float, double) {
    const float widths[] = {1, 1.5f, 2, 3, 4};
    cells(kArea, PrVec2{40, 26}, 6, [&](PrRect r, uint32_t i, uint32_t c, uint32_t row) {
        PrDrawStroke stroke = strokeOf(widths[c % 5]);
        if (row % 2 == 0)
            prDrawShape(recorder, prDrawGeometryRect(r), {.color = paletteColor(i), .stroke = &stroke});
        else
            prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(r, 6)),
                {.color = paletteColor(i), .stroke = &stroke});
    });
}

void borders(PrDrawRecorder* recorder, float, float, double) {
    cells(kArea, PrVec2{64, 40}, 8, [&](PrRect r, uint32_t i, uint32_t c, uint32_t) {
        PrDrawBorder border{};
        float radius = c % 3 == 0 ? 0 : c % 3 == 1 ? 4 : 10;
        for (PrCorner& corner : border.shape.corners)
            corner = PrCorner{PrVec2{radius, radius}, 1};
        for (uint32_t side = 0; side < 4; ++side) {
            // Most borders are one width and color. Some differ by side, and a few are dashed.
            bool perSide = i % 5 == 4;
            PrDrawBorderStyle style = i % 11 == 10 ? PrDrawBorderStyle_Dashed : PrDrawBorderStyle_Solid;
            border.sides[side] = PrDrawBorderSide{
                perSide ? float(1 + side) : 1.5f,
                style,
                perSide ? paletteColor(i + side) : paletteColor(i), nullptr, 0,
            };
        }
        border.shape.rect = r;
        prDrawBorder(recorder, &border, {});
    });
}

void hairlineGrid(PrDrawRecorder* recorder, float, float, double) {
    PrDrawStroke hairline = strokeOf(1);
    const float spacing = 4;
    for (float x = kArea.left; x <= kArea.right; x += spacing)
        prDrawShape(recorder, prDrawGeometryLine(PrVec2{x + .5f, kArea.top}, PrVec2{x + .5f, kArea.bottom}),
            {.color = withAlpha(kInk, .35f), .stroke = &hairline});
    for (float y = kArea.top; y <= kArea.bottom; y += spacing)
        prDrawShape(recorder, prDrawGeometryLine(PrVec2{kArea.left, y + .5f}, PrVec2{kArea.right, y + .5f}),
            {.color = withAlpha(kInk, .35f), .stroke = &hairline});
}

void angledLines(PrDrawRecorder* recorder, float, float, double time) {
    PrDrawStroke stroke = strokeOf(2.5f, PrPathJoin_Round, PrPathCap_Round);
    cells(kArea, PrVec2{26, 24}, 0, [&](PrRect r, uint32_t, uint32_t c, uint32_t row) {
        float a = float(time) * .6f + float(c) * .18f + float(row) * .12f;
        PrVec2 center = prRectCenter(r);
        PrVec2 d{prF32Cos(a) * 10, prF32Sin(a) * 10};
        PrColor color{(180 + float(row * 4 % 70)) / 255, 120.f / 255, (220 - float(c * 6 % 100)) / 255, 1};
        prDrawShape(recorder, prDrawGeometryLine(center - d, center + d), {.color = color, .stroke = &stroke});
    });
}

void capsules(PrDrawRecorder* recorder, float, float, double time) {
    cells(kArea, PrVec2{26, 24}, 0, [&](PrRect r, uint32_t i, uint32_t c, uint32_t row) {
        float a = float(time) * .6f + float(c) * .18f + float(row) * .12f;
        PrVec2 center = prRectCenter(r);
        PrVec2 d{prF32Cos(a) * 8, prF32Sin(a) * 8};
        PrDrawStroke stroke = strokeOf(3 + float(i % 4) * 2, PrPathJoin_Round, PrPathCap_Round);
        prDrawShape(recorder, prDrawGeometryLine(center - d, center + d), {.color = paletteColor(i), .stroke = &stroke});
    });
}

void polylines(PrDrawRecorder* recorder, float, float, double time) {
    PrDrawStroke stroke = strokeOf(3, PrPathJoin_Round, PrPathCap_Round);
    Array<PrVec2> points;
    for (uint32_t k = 0; k < 24; ++k) {
        points.clear();
        float y = kArea.top + 16 + float(k) * 31;
        for (uint32_t i = 0; i <= 120; ++i) {
            float x = kArea.left + float(i) * 8.8f;
            points.push(PrVec2{x, y + 10 * prF32Sin(float(i) * .35f + float(k) + float(time))});
        }
        drawContour(recorder, points.data(), uint32_t(points.count()), false, {.color = paletteColor(k), .stroke = &stroke});
    }
}

// Draws code in a monospaced font, as an editor shows it.
void denseText(PrDrawRecorder* recorder, float, float, double) {
    static const char* const lines[] = {
        "void layoutBlock(LayoutBox* box, const Constraints& constraints) {",
        "    float y = box->padding.top + box->border.top;",
        "    for (LayoutBox* child = box->first; child != nullptr; child = child->next) {",
        "        child->position.y = y + child->margin.top;",
        "        layoutBlock(child, constraintsFor(box, child));",
        "        y += child->size.height + child->margin.top + child->margin.bottom;",
        "    }",
        "    box->size.height = y + box->padding.bottom + box->border.bottom;",
        "}",
        "",
    };
    TextStyle style = uiText(12);
    style.font = fontNamed("Cousine.ttf");
    const PrColor colors[] = {kInk, kBlue, kPurple, kGreen, kGray};
    float y = kArea.top + 12;
    for (uint32_t i = 0; y < kArea.bottom; ++i, y += 15) {
        String number = format("{:4}", i + 1);
        TextStyle gutter = style;
        gutter.paint.color = kGray;
        drawText(recorder, gutter, number, PrVec2{kArea.left, y});
        style.paint.color = colors[i % 5];
        drawText(recorder, style, lines[i % 10], PrVec2{kArea.left + 44, y});
        drawText(recorder, style, lines[(i + 3) % 10], PrVec2{kArea.left + 560, y});
    }
}

// Draws a screen of emoji in one color font at 20 units, in lines of 30 drawn from ten emoji, as a chat shows them.
void emojiScreen(PrDrawRecorder* recorder, const char* file) {
    static const char* const emoji[] = {
        "\U0001F600", "\U0001F602", "\U0001F970", "\U0001F916", "\U0001F47D",
        "\U0001F383", "\U0001F30D", "\U0001F349", "\U0001F680", "\U0001F48E",
    };
    TextStyle style = uiText(20);
    style.font = fontNamed(file);
    float y = kArea.top + 24;
    for (uint32_t i = 0; y < kArea.bottom; ++i, y += 28) {
        String line;
        for (uint32_t k = 0; k < 30; ++k)
            line.append(emoji[(i * 7 + k) % 10]);
        drawText(recorder, style, line, PrVec2{kArea.left, y});
    }
}

void emojiBitmaps(PrDrawRecorder* recorder, float, float, double) {
    emojiScreen(recorder, "NotoColorEmoji.ttf");
}

void emojiLayers(PrDrawRecorder* recorder, float, float, double) {
    emojiScreen(recorder, "Twemoji.ttf");
}

// A run of cells in a terminal's row, in one pair of colors. A run whose background is the screen's draws no
// background.
struct TerminalRun {
    String text;
    PrColor foreground;
    PrColor background;
};

// Returns the runs of one row of a process monitor's frame, on a terminal `columns` cells wide. The frame has meters, a
// header, a list of processes with one selected, and a bar of function keys.
Array<TerminalRun> processMonitorRow(uint32_t row, uint32_t rows, uint32_t columns, PrColor screen) {
    const PrColor text{.85f, .85f, .82f, 1};
    const PrColor black{0, 0, 0, 1};
    const PrColor cyan{.30f, .75f, .80f, 1};
    const PrColor green{.40f, .78f, .40f, 1};
    const PrColor yellow{.90f, .78f, .30f, 1};
    const PrColor red{.85f, .35f, .30f, 1};
    static const char* const commands[] = {
        "/usr/libexec/trustd --agent",
        "/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder",
        "node /usr/local/lib/node_modules/npm/bin/npm-cli.js run build",
        "/Applications/Xcode.app/Contents/MacOS/Xcode",
        "python3 -m http.server 8000",
        "/usr/sbin/cfprefsd agent",
        "zsh -l",
        "ninja -C build -j 16",
    };
    // Pads `s`, which starts at column `from`, with spaces to the end of the row.
    auto toEnd = [&](String s, uint32_t from) {
        while (from + s.count() < columns)
            s.append(" ");
        return s;
    };
    Array<TerminalRun> runs;
    if (row < 4) {
        uint32_t bars = 10 + row * 13 % 37;
        String meter;
        for (uint32_t i = 0; i < 40; ++i)
            meter.append(i < bars ? "|" : " ");
        runs.push({format("{:3}[", row), text, screen});
        runs.push({meter, green, screen});
        runs.push({"]   Tasks: 412, 1873 thr; 3 running   Load average: 2.31 1.94 1.70", text, screen});
    } else if (row == 5) {
        runs.push({toEnd("  PID USER      PRI  NI  VIRT   RES   SHR S CPU% MEM%   TIME+  Command", 0), black, green});
    } else if (row + 1 == rows) {
        const char* keys[] = {"Help", "Setup", "Search", "Filter", "Tree", "SortBy", "Nice -", "Nice +", "Kill", "Quit"};
        for (uint32_t i = 0; i < 10; ++i) {
            runs.push({format("F{}", i + 1), text, screen});
            runs.push({format("{:6}", keys[i]), black, cyan});
        }
    } else if (row > 5) {
        uint32_t process = row - 6;
        bool selected = process == 7;
        PrColor back = selected ? cyan : screen;
        runs.push({format("{:5} pdoane     17   0 ", 300 + process * 37), selected ? black : text, back});
        runs.push({format("{:4}G {:4}M ", 30 + process % 9, 120 + process * 11), selected ? black : yellow, back});
        runs.push({
            format("{:4}M S {:4.1f} {:4.1f}  {:2}:{:02}.{:02}  ", 40 + process * 3, float(process % 7) * 3.7f,
                float(process % 4) * 1.3f, process % 60, process * 7 % 60, process * 13 % 100),
            selected ? black : process % 5 == 0 ? red : text, back,
        });
        runs.push({commands[process % 8], selected ? black : process % 3 == 0 ? cyan : text, back});
        if (selected)
            runs.push({toEnd("", 0), black, back});
    }
    return runs;
}

// The background color of the terminal's screen. The window's pass clears to it.
constexpr PrColor kTerminalScreen{.11f, .11f, .13f, 1};

// Draws a process monitor's frame on a terminal of 120 by 40 cells, as a terminal emulator draws it. Each row embeds
// two lists at its position: first the backgrounds that differ from the screen's, then the glyphs, each in runs of one
// color. Nothing paints the screen's background, because the window's pass clears to it.
void terminal(PrDrawRecorder* recorder, float, float, double) {
    constexpr uint32_t kColumns = 120;
    constexpr uint32_t kRows = 40;
    constexpr float kLine = 17;
    constexpr float kBaseline = 13;
    const PrColor screen = kTerminalScreen;
    TextStyle style = uiText(13);
    style.font = fontNamed("Cousine.ttf");
    // A terminal's cells are whole pixels wide.
    float cell = prF32Ceil(textAdvance(style, "M"));
    PrRect area{kArea.left, kArea.top, kArea.left + cell * kColumns, kArea.top + kLine * kRows};
    auto sameColor = [](PrColor a, PrColor b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; };
    for (uint32_t row = 0; row < kRows; ++row) {
        PrDrawRecorder* backgrounds = pictureBegin();
        PrDrawRecorder* glyphs = pictureBegin();
        uint32_t column = 0;
        // The background run in progress, from `start`. The next cells extend it if their background matches.
        uint32_t start = 0;
        PrColor background = screen;
        for (const TerminalRun& run : processMonitorRow(row, kRows, kColumns, screen)) {
            uint32_t end = column + run.text.count();
            end = end < kColumns ? end : kColumns;
            if (!sameColor(run.background, background)) {
                if (!sameColor(background, screen))
                    prDrawShape(backgrounds, prDrawGeometryRect(PrRect{float(start) * cell, 0, float(column) * cell, kLine}),
                        {.color = background});
                start = column;
                background = run.background;
            }
            style.paint.color = run.foreground;
            PrStringView text = run.text.view();
            drawText(glyphs, style, PrStringView{text.data, end - column}, PrVec2{float(column) * cell, kBaseline});
            column = end;
        }
        if (!sameColor(background, screen))
            prDrawShape(backgrounds, prDrawGeometryRect(PrRect{float(start) * cell, 0, float(column) * cell, kLine}),
                {.color = background});
        PrDVec2 at{double(area.left), double(area.top) + double(row) * double(kLine)};
        const PrDrawPicture* backgroundPicture = pictureEnd(backgrounds);
        const PrDrawPicture* glyphPicture = pictureEnd(glyphs);
        prDrawEmbed(recorder, backgroundPicture, at);
        prDrawEmbed(recorder, glyphPicture, at);
        prDrawPictureRelease(backgroundPicture);
        prDrawPictureRelease(glyphPicture);
    }
}

// Draws rows of a list in a scroll view: each row clipped, with a label and a value.
void clippedCells(PrDrawRecorder* recorder, float, float, double time) {
    float scroll = prF32Fmod(float(time) * 20, 26.0f);
    for (uint32_t column = 0; column < 4; ++column) {
        PrRect view{kArea.left + float(column) * 266, kArea.top, kArea.left + float(column) * 266 + 256, kArea.bottom};
        prDrawShape(recorder, prDrawGeometryRect(view), {.color = kWhite});
        prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(view)});
        for (uint32_t row = 0; row < 31; ++row) {
            float y = view.top + float(row) * 26 - scroll;
            PrRect cell{view.left, y, view.right, y + 25};
            prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(cell)});
            prDrawShape(recorder, prDrawGeometryRect(cell), {.color = row % 2 ? PrColor{.97f, .97f, .98f, 1} : kWhite});
            drawText(recorder, uiText(13), "Setting with a long descriptive name", PrVec2{cell.left + 28, y + 17});
            PrRect box{cell.left + 8, y + 7, cell.left + 20, y + 19};
            prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(box, 3)), {.color = paletteColor(row + column)});
            prDrawPop(recorder);
        }
        prDrawPop(recorder);
    }
}

// Draws cards clipped to their rounded corners, with contents that reach past them.
void roundedClips(PrDrawRecorder* recorder, float, float, double) {
    cells(kArea, PrVec2{120, 80}, 12, [&](PrRect r, uint32_t i, uint32_t, uint32_t) {
        prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryCornerRect(prCornerRectRound(r, 12))});
        prDrawShape(recorder, prDrawGeometryRect(r), {.color = kWhite});
        prDrawShape(recorder, prDrawGeometryRect(PrRect{r.left, r.top, r.right, r.top + 36}),
            {.color = paletteColor(i)});
        drawText(recorder, uiText(12), "Card title", PrVec2{r.left + 10, r.top + 58});
        prDrawPop(recorder);
    });
}

void shadows(PrDrawRecorder* recorder, float, float, double) {
    cells(PrRect{40, 40, 1060, 760}, PrVec2{96, 64}, 28, [&](PrRect r, uint32_t i, uint32_t, uint32_t) {
        PrDrawShadow shadow{};
        shadow.shape.rect = r;
        for (PrCorner& corner : shadow.shape.corners)
            corner = PrCorner{PrVec2{8, 8}, 1};
        shadow.offset = PrVec2{0, 4};
        shadow.sigma = 3 + float(i % 4) * 2;
        prDrawShadow(recorder, &shadow, {.color = withAlpha(kInk, .3f)});
        prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(r, 8)), {.color = kWhite});
        if (i % 3 == 0) {
            shadow.offset = PrVec2{0, 1};
            shadow.sigma = 1.5f;
            shadow.kind = PrDrawShadowKind_Inner;
            prDrawShadow(recorder, &shadow, {.color = withAlpha(kInk, .2f)});
        }
    });
}

// Returns a small icon as a path in a 16 by 16 box.
PrPath* iconPath(uint32_t which) {
    PrPath* path = prPathCreate();
    switch (which % 3) {
        case 0: {
            // A gear-like star.
            PrPath* shape = star(PrVec2{8, 8}, 7, 8, 3);
            prPathAddPath(path, shape, prAffine2Identity());
            prPathDestroy(shape);
            break;
        }
        case 1:
            // A document with a folded corner.
            prPathMoveTo(path, PrVec2{3, 1});
            prPathLineTo(path, PrVec2{10, 1});
            prPathLineTo(path, PrVec2{13, 4});
            prPathLineTo(path, PrVec2{13, 15});
            prPathLineTo(path, PrVec2{3, 15});
            prPathClose(path);
            break;
        default:
            // A speech bubble.
            prPathMoveTo(path, PrVec2{2, 3});
            prPathQuadTo(path, PrVec2{2, 1}, PrVec2{4, 1});
            prPathLineTo(path, PrVec2{12, 1});
            prPathQuadTo(path, PrVec2{14, 1}, PrVec2{14, 3});
            prPathLineTo(path, PrVec2{14, 9});
            prPathQuadTo(path, PrVec2{14, 11}, PrVec2{12, 11});
            prPathLineTo(path, PrVec2{7, 11});
            prPathLineTo(path, PrVec2{4, 14});
            prPathLineTo(path, PrVec2{4, 11});
            prPathQuadTo(path, PrVec2{2, 11}, PrVec2{2, 9});
            prPathClose(path);
            break;
    }
    return path;
}

// Draws icons: small images and small paths, as a toolbar or a file list shows them.
void icons(PrDrawRecorder* recorder, float, float, double) {
    PrPath* paths[3] = {iconPath(0), iconPath(1), iconPath(2)};
    cells(kArea, PrVec2{20, 20}, 6, [&](PrRect r, uint32_t i, uint32_t, uint32_t) {
        if (i % 2 == 0) {
            drawImage(recorder, testCard(), PrRect{0, 0, 64, 64}, r, PrDrawSampling_Mipmap, 1);
            return;
        }
        prDrawPushTransform(recorder,
            PrDrawTransform{.affine = prDAffine2FromAffine2(PrAffine2{1.25f, 0, 0, 1.25f, r.left, r.top})});
        prDrawShape(recorder, prDrawGeometryPath(paths[i / 2 % 3], PrPathFillRule_NonZero), {.color = paletteColor(i)});
        prDrawPop(recorder);
    });
    for (PrPath* path : paths)
        prPathDestroy(path);
}

// The distinct images of the thumbnails workload, each made on first use and kept until releaseWorkloadImages.
constexpr uint32_t kThumbnails = 256;
const PrTextureSource* thumbnailImages[kThumbnails] = {};

// Returns the thumbnail at `index`. It is a gradient in a hue of its own, with a stripe that its index places.
const PrTextureSource* thumbnail(uint32_t index) {
    constexpr uint32_t kSide = 40;
    const PrTextureSource*& image = thumbnailImages[index % kThumbnails];
    if (image != nullptr)
        return image;
    PrColor tint = paletteColor(index);
    Array<uint8_t> rgba(kSide * kSide * 4);
    for (uint32_t y = 0; y < kSide; ++y) {
        for (uint32_t x = 0; x < kSide; ++x) {
            float shade = .4f + .6f * float(x + y) / float(2 * kSide);
            bool stripe = (x + index) % 16 < 3;
            uint8_t* t = &rgba[(y * kSide + x) * 4];
            t[0] = stripe ? 255 : uint8_t(tint.r * shade * 255);
            t[1] = stripe ? 255 : uint8_t(tint.g * shade * 255);
            t[2] = stripe ? 255 : uint8_t(tint.b * shade * 255);
            t[3] = 255;
        }
    }
    image = prTextureSourceCreateCopy(PrPixelView{rgba.data(), size_t(kSide) * 4, {kSide, kSide}}, PrPixelFormat_Rgba8,
        PrTextureAlpha_None);
    return image;
}

// Draws a grid of distinct small images, as a photo gallery or an image-heavy page shows them. The grid has more
// distinct images than a draw on the slots tier binds.
void thumbnails(PrDrawRecorder* recorder, float, float, double) {
    cells(kArea, PrVec2{40, 40}, 4, [&](PrRect r, uint32_t i, uint32_t, uint32_t) {
        drawImage(recorder, thumbnail(i), PrRect{0, 0, 40, 40}, r, PrDrawSampling_Linear, 1);
    });
}

// Draws elements faded by opacity groups, as a transition shows them.
void opacityGroups(PrDrawRecorder* recorder, float, float, double time) {
    cells(kArea, PrVec2{80, 40}, 8, [&](PrRect r, uint32_t i, uint32_t, uint32_t) {
        PrDrawLayer group = prDrawLayerDefault();
        group.bounds = r;
        group.opacity = .5f + .45f * prF32Sin(float(time) + float(i) * .3f);
        prDrawPushLayer(recorder, &group);
        prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(r, 6)), {.color = paletteColor(i)});
        drawText(recorder, uiText(12, kWhite), "Button", PrVec2{r.left + 20, r.top + 25});
        prDrawPop(recorder);
    });
}

void gradients(PrDrawRecorder* recorder, float, float, double) {
    cells(kArea, PrVec2{80, 32}, 8, [&](PrRect r, uint32_t i, uint32_t, uint32_t) {
        PrDrawColorStop stops[2] = {
            {.offset = 0, .color = paletteColor(i)},
            {.offset = 1, .color = paletteColor(i + 3)},
        };
        PrDrawBrush brush = prDrawBrushLinear(PrVec2{r.left, r.top}, PrVec2{r.left, r.bottom}, stops, 2);
        if (i % 4 == 3) {
            brush = prDrawBrushRadial(prRectCenter(r), 0, prRectCenter(r), 40, stops, 2);
        }
        prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(r, 8)), {.brush = &brush});
    });
}

// Returns a filter of one node, which reads the group's source.
const PrDrawFilter* filterOfNode(const PrDrawFilterNode& node) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prDrawFilterBuilderAdd(builder, &node);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    return filter;
}

// Draws a page behind wide decorative blurs: large blurred shapes behind the content, as a landing page's background
// glows, and a drop shadow filter on a card.
void blurredBackground(PrDrawRecorder* recorder, float, float, double) {
    prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, 1100, 800}), {.color = PrColor{.96f, .96f, .98f, 1}});
    PrDrawFilterNode blur = filterNode(PrDrawFilterKind_Blur);
    blur.blur.sigma = PrVec2{60, 60};
    PrDrawLayer group = prDrawLayerDefault();
    group.filter = filterOfNode(blur);
    prDrawPushLayer(recorder, &group);
    prDrawShape(recorder, prDrawGeometryEllipse(PrVec2{240, 200}, PrVec2{220, 160}), {.color = withAlpha(kPurple, .7f)});
    prDrawShape(recorder, prDrawGeometryEllipse(PrVec2{820, 300}, PrVec2{260, 200}), {.color = withAlpha(kTeal, .6f)});
    prDrawShape(recorder, prDrawGeometryEllipse(PrVec2{520, 640}, PrVec2{300, 140}), {.color = withAlpha(kGold, .6f)});
    prDrawPop(recorder);
    prDrawFilterRelease(group.filter);
    pageContent(recorder, PrRect{40, 40, 1060, 760});
    PrDrawFilterNode drop = filterNode(PrDrawFilterKind_Shadow);
    drop.shadow.offset = PrVec2{0, 18};
    drop.shadow.sigma = PrVec2{30, 30};
    drop.shadow.color = withAlpha(kInk, .35f);
    group = prDrawLayerDefault();
    group.filter = filterOfNode(drop);
    prDrawPushLayer(recorder, &group);
    PrRect card{330, 220, 770, 560};
    prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(card, 16)), {.color = kWhite});
    drawText(recorder, uiText(20), "A raised card", PrVec2{card.left + 24, card.top + 48});
    prDrawPop(recorder);
    prDrawFilterRelease(group.filter);
}

// Draws icons of `size` with `gap` between them over `area`, each a rounded tile with a white glyph on it, under a drop
// shadow filter in a group without bounds, as CSS's drop-shadow() over a toolbar's icons records them: the group's
// layer and the filter's steps need cover only the icon and its shadow.
void shadowedIconGrid(PrDrawRecorder* recorder, PrRect area, float size, float gap) {
    prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, 1100, 800}), {.color = PrColor{.95f, .95f, .96f, 1}});
    PrPath* paths[3] = {iconPath(0), iconPath(1), iconPath(2)};
    PrDrawFilterNode shadow = filterNode(PrDrawFilterKind_Shadow);
    shadow.shadow = PrDrawFilterShadow{.offset = {2, 3}, .sigma = {4, 4}, .color = PR_COLOR16(0, 0, 0, .5f)};
    const PrDrawFilter* filter = filterOfNode(shadow);
    // The glyphs are 16 units on a side, inset by a twelfth of the tile.
    float scale = size / 24;
    cells(area, PrVec2{size, size}, gap, [&](PrRect r, uint32_t i, uint32_t, uint32_t) {
        PrDrawLayer group = prDrawLayerDefault();
        group.filter = filter;
        prDrawPushLayer(recorder, &group);
        prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(r, size / 4.8f)), {.color = paletteColor(i)});
        prDrawPushTransform(recorder, PrDrawTransform{
            .affine = prDAffine2FromAffine2(PrAffine2{scale, 0, 0, scale, r.left + size / 12, r.top + size / 12}),
        });
        prDrawShape(recorder, prDrawGeometryPath(paths[i % 3], PrPathFillRule_NonZero), {.color = kWhite});
        prDrawPop(recorder);
        prDrawPop(recorder);
    });
    prDrawFilterRelease(filter);
    for (PrPath* path : paths)
        prPathDestroy(path);
}

// Draws a toolbar's rows of icons.
void shadowedIcons(PrDrawRecorder* recorder, float, float, double) {
    shadowedIconGrid(recorder, PrRect{40, 40, 1060, 200}, 48, 24);
}

// Draws an application's grid of about 200 small icons.
void manyShadowedIcons(PrDrawRecorder* recorder, float, float, double) {
    shadowedIconGrid(recorder, PrRect{40, 40, 1060, 640}, 40, 16);
}

// Draws translucent panels that blur what lies beneath them: a header, a sidebar and a dialog over a page, as frosted
// glass. A backdrop's blur reads past its edges by mirroring, as CSS's backdrop-filter does.
void frostedPanels(PrDrawRecorder* recorder, float, float, double) {
    prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, 1100, 800}), {.color = PrColor{.93f, .94f, .96f, 1}});
    pageContent(recorder, PrRect{20, 20, 1080, 780});
    struct Panel {
        PrRect area;
        float sigma;
        float radius;
    };
    const Panel panels[] = {
        {PrRect{0, 0, 1100, 64}, 20, 0},
        {PrRect{0, 64, 240, 800}, 24, 0},
        {PrRect{350, 220, 850, 560}, 40, 18},
    };
    for (const Panel& panel : panels) {
        PrDrawFilterNode blur = filterNode(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{panel.sigma, panel.sigma};
        blur.blur.edge = PrImageEdgeMode_Mirror;
        PrDrawLayer group = prDrawLayerDefault();
        group.bounds = panel.area;
        group.backdrop = filterOfNode(blur);
        prDrawPushClip(recorder,
            PrDrawClip{.geometry = prDrawGeometryCornerRect(prCornerRectRound(panel.area, panel.radius))});
        prDrawPushLayer(recorder, &group);
        prDrawShape(recorder, prDrawGeometryRect(panel.area), {.color = withAlpha(kWhite, .55f)});
        drawText(recorder, uiText(15), "Frosted panel", PrVec2{panel.area.left + 20, panel.area.top + 38});
        prDrawPop(recorder);
        prDrawPop(recorder);
        prDrawFilterRelease(group.backdrop);
    }
}

// Draws a page under a header whose backdrop blurs progressively, sharp at its bottom edge and most blurred at the top.
void progressiveHeader(PrDrawRecorder* recorder, float, float, double) {
    prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, 1100, 800}), {.color = PrColor{.93f, .94f, .96f, 1}});
    pageContent(recorder, PrRect{20, 20, 1080, 780});
    PrRect header{0, 0, 1100, 220};
    PrDrawFilterNode progressive = filterNode(PrDrawFilterKind_ProgressiveBlur);
    progressive.progressive.sigma = 24;
    const PrDrawColorStop ramp[] = {{.offset = 0, .color = kWhite}, {.offset = 1, .color = withAlpha(kWhite, 0)}};
    progressive.progressive.brush = prDrawBrushLinear(PrVec2{0, header.top}, PrVec2{0, header.bottom}, ramp, 2);
    PrDrawLayer group = prDrawLayerDefault();
    group.bounds = header;
    group.backdrop = filterOfNode(progressive);
    prDrawPushLayer(recorder, &group);
    drawText(recorder, uiText(20), "A header over the page", PrVec2{24, 44});
    prDrawPop(recorder);
    prDrawFilterRelease(group.backdrop);
}

// Draws a settings window: a sidebar, a toolbar, cards with shadows and borders, labels, toggles and icons, in the
// order that a tree of views paints them.
void interface(PrDrawRecorder* recorder, float, float, double time) {
    PrPath* glyphs[3] = {iconPath(0), iconPath(1), iconPath(2)};
    PrDrawStroke rule = strokeOf(1);
    prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, 1100, 800}), {.color = PrColor{.95f, .95f, .96f, 1}});
    // Sidebar.
    prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, 220, 800}), {.color = PrColor{.90f, .91f, .93f, 1}});
    prDrawShape(recorder, prDrawGeometryLine(PrVec2{220.5f, 0}, PrVec2{220.5f, 800}),
        {.color = withAlpha(kInk, .15f), .stroke = &rule});
    for (uint32_t i = 0; i < 22; ++i) {
        float y = 60 + float(i) * 30;
        if (i == 4) {
            PrRect highlight{8, y - 20, 212, y + 8};
            prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(highlight, 6)), {.color = withAlpha(kBlue, .2f)});
        }
        prDrawPushTransform(recorder, PrDrawTransform{.affine = prDAffine2FromAffine2(PrAffine2{1, 0, 0, 1, 18, y - 14})});
        prDrawShape(recorder, prDrawGeometryPath(glyphs[i % 3], PrPathFillRule_NonZero), {.color = paletteColor(i)});
        prDrawPop(recorder);
        drawText(recorder, uiText(13), i % 2 ? "Appearance" : "Notifications", PrVec2{44, y});
    }
    // Toolbar.
    prDrawShape(recorder, prDrawGeometryRect(PrRect{220, 0, 1100, 48}), {.color = kWhite});
    prDrawShape(recorder, prDrawGeometryLine(PrVec2{220, 48.5f}, PrVec2{1100, 48.5f}),
        {.color = withAlpha(kInk, .15f), .stroke = &rule});
    drawText(recorder, uiText(17), "Settings", PrVec2{244, 31});
    PrDrawBorder field{};
    for (PrCorner& corner : field.shape.corners)
        corner = PrCorner{PrVec2{6, 6}, 1};
    for (PrDrawBorderSide& side : field.sides)
        side = PrDrawBorderSide{1, PrDrawBorderStyle_Solid, withAlpha(kInk, .25f), nullptr, 0};
    prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(PrRect{820, 10, 1080, 38}, 6)), {.color = kWhite});
    field.shape.rect = PrRect{820, 10, 1080, 38};
    prDrawBorder(recorder, &field, {});
    drawText(recorder, uiText(13, kGray), "Search", PrVec2{836, 29});
    // Cards in a scrolling pane.
    float scroll = prF32Fmod(float(time) * 30, 120.0f);
    prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{220, 49, 1100, 800})});
    for (uint32_t card = 0; card < 8; ++card) {
        float x = card % 2 == 0 ? 244 : 668;
        float y = 72 + float(card / 2) * 190 - scroll;
        PrRect r{x, y, x + 408, y + 170};
        PrDrawShadow shadow{};
        shadow.shape.rect = r;
        for (PrCorner& corner : shadow.shape.corners)
            corner = PrCorner{PrVec2{10, 10}, 1};
        shadow.offset = PrVec2{0, 2};
        shadow.sigma = 4;
        prDrawShadow(recorder, &shadow, {.color = withAlpha(kInk, .18f)});
        prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(r, 10)), {.color = kWhite});
        drawText(recorder, uiText(15), "Section heading", PrVec2{r.left + 16, r.top + 28});
        for (uint32_t row = 0; row < 4; ++row) {
            float ry = r.top + 44 + float(row) * 30;
            prDrawShape(recorder, prDrawGeometryLine(PrVec2{r.left + 16, ry + .5f}, PrVec2{r.right - 16, ry + .5f}),
                {.color = withAlpha(kInk, .08f), .stroke = &rule});
            drawText(recorder, uiText(13), "Option label", PrVec2{r.left + 16, ry + 20});
            drawText(recorder, uiText(12, kGray), "Detail", PrVec2{r.left + 200, ry + 20});
            // A toggle.
            bool on = (card + row) % 3 != 0;
            PrRect track{r.right - 56, ry + 6, r.right - 16, ry + 26};
            prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(track, 10)),
                {.color = on ? kGreen : PrColor{.8f, .8f, .82f, 1}});
            float knob = on ? track.right - 10 : track.left + 10;
            prDrawShape(recorder, prDrawGeometryEllipse(PrVec2{knob, ry + 16}, PrVec2{8, 8}), {.color = kWhite});
        }
    }
    prDrawPop(recorder);
    for (PrPath* path : glyphs)
        prPathDestroy(path);
}

} // namespace

PrDrawFilterNode filterNode(PrDrawFilterKind kind) {
    PrDrawFilterNode node{};
    node.kind = kind;
    node.space = PrColorSpace_Srgb;
    node.inputs[0] = PrDrawFilterInput_Source;
    return node;
}

void pageContent(PrDrawRecorder* recorder, PrRect area) {
    cells(area, PrVec2{250, 150}, 20, [&](PrRect r, uint32_t i, uint32_t, uint32_t) {
        prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(r, 12)), {.color = kWhite});
        prDrawShape(recorder, prDrawGeometryRect(PrRect{r.left, r.top + 12, r.right, r.top + 70}),
            {.color = paletteColor(i)});
        drawText(recorder, uiText(15), "Section heading", PrVec2{r.left + 14, r.top + 96});
        drawText(recorder, uiText(12, kGray), "A line of detail text", PrVec2{r.left + 14, r.top + 120});
    });
}

const Array<Drawing>& workloadDrawings() {
    static const Array<Drawing> workloads({
        {"Solid rects", "Pixel-aligned rectangles, as panels and backgrounds.", solidRects},
        {"Fractional rects", "Rectangles off the pixel grid on every edge.", fractionalRects},
        {"Rounded rects", "Rounded rectangles of every radius, tabs and elliptical corners.", roundedRects},
        {"Stroked rects", "Rectangles and rounded rectangles stroked at several widths.", strokedRects},
        {"Borders", "Borders of one color, of a color per side, and dashed.", borders},
        {"Hairline grid", "One-pixel lines four pixels apart, as a table's rules.", hairlineGrid},
        {"Angled lines", "Short round-capped lines at every angle.", angledLines},
        {"Capsules", "Lines with round caps at every angle and a few widths.", capsules},
        {"Polylines", "Long polylines with round joins.", polylines},
        {"Dense text", "Code in a monospaced font, a screen of it.", denseText},
        {"Clipped cells", "Rows of scroll views, each row clipped.", clippedCells},
        {"Rounded clips", "Cards clipped to their rounded corners.", roundedClips},
        {"Shadows", "Cards with drop shadows, some with inner shadows.", shadows},
        {"Icons", "Small images and small paths, alternating.", icons},
        {"Thumbnails", "A grid of distinct small images, more than one draw can bind on the slots tier.", thumbnails},
        {"Opacity groups", "Buttons faded by opacity groups.", opacityGroups},
        {"Gradients", "Buttons filled with linear and radial gradients.", gradients},
        {"Blurred background", "Wide blurs of shapes behind a page, and a card's wide drop shadow.", blurredBackground},
        {"Shadowed icons", "Icons, each under a drop shadow filter in a group without bounds.", shadowedIcons},
        {
            "Many shadowed icons", "About 200 small icons, each under a drop shadow filter in a group without bounds.",
            manyShadowedIcons,
        },
        {"Frosted panels", "A header, a sidebar and a dialog that blur what lies beneath them.", frostedPanels},
        {"Progressive header", "A header whose backdrop blurs more toward its top.", progressiveHeader},
        {"Interface", "A settings window, drawn as a tree of views paints it.", interface},
        {
            "Terminal", "A process monitor's frame on a terminal of 120 by 40 cells, its rows embedded.", terminal,
            kTerminalScreen,
        },
        {"Emoji bitmaps", "A screen of emoji from a font's bitmap strikes (CBDT).", emojiBitmaps},
        {"Emoji layers", "A screen of emoji from a font's color layers (COLRv1).", emojiLayers},
    });
    return workloads;
}

void releaseWorkloadImages() {
    for (const PrTextureSource*& image : thumbnailImages) {
        prTextureSourceRelease(image);
        image = nullptr;
    }
}

} // namespace drawings
