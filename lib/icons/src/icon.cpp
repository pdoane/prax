// Icons (pr/icon.h).

#include "pr/icon.h"

namespace pr_impl {

namespace {

// One icon of the set: its name, its path data, and whether it is filled rather than stroked.
struct IconData {
    const char* name;
    const char* path;
    bool filled;
};

// The set's icons, by PrIconKind: most derived from Lucide's glyphs, on a grid of 24 units, with circles, rectangles,
// lines and polygons written as path commands.
inline constexpr IconData kIconData[PrIconKind_Count] = {
    {"none", "", false},
    {"chevron-up", "M18 15l-6-6-6 6", false},
    {"chevron-down", "M6 9l6 6 6-6", false},
    {"chevron-left", "M15 18l-6-6 6-6", false},
    {"chevron-right", "M9 18l6-6-6-6", false},
    {"caret-right", "M2 1l4 3-4 3z", true},
    {"arrow-left", "M19 12H5M12 19l-7-7 7-7", false},
    {"arrow-right", "M5 12h14M12 5l7 7-7 7", false},
    {"swap", "M8 3 4 7l4 4M4 7h16M16 21l4-4-4-4M20 17H4", false},
    {"undo", "M9 14 4 9l5-5M4 9h10.5a5.5 5.5 0 0 1 0 11H10", false},
    {"redo", "M15 14l5-5-5-5M20 9H9.5a5.5 5.5 0 0 0 0 11H14", false},
    {
        "cursor",
        "M4.037 4.688a.5.5 0 0 1 .651-.651l16 6.5a.5.5 0 0 1-.063.947l-6.124 1.58a2 2 0 0 0-1.438 1.435"
            "l-1.579 6.126a.5.5 0 0 1-.947.063z",
        false,
    },
    {"move", "M12 2v20M2 12h20M5 9l-3 3 3 3M9 5l3-3 3 3M15 19l-3 3-3-3M19 9l3 3-3 3", false},
    {"rotate", "M21 12a9 9 0 1 1-9-9c2.52 0 4.93 1 6.74 2.74L21 8M21 3v5h-5", false},
    {"scale", "M21 3 9 15M12 3H3v18h18v-9M16 3h5v5M14 15H9v-5", false},
    {
        "magnet",
        "M6 15l-4-4 6.75-6.77a7.79 7.79 0 0 1 11 11L13 22l-4-4 6.39-6.36a2.14 2.14 0 0 0-3-3L6 15M5 8l4 4M12 15l4 4",
        false,
    },
    {"play", "M6 3 L20 12 L6 21 Z", true},
    {"pause", "M6 4h4v16h-4zM14 4h4v16h-4z", true},
    {"stop", "M5 5h14v14h-14z", true},
    {"step", "M6 4 L16 12 L6 20 Z M18 4h2v16h-2z", true},
    {"step-over", "M5 14a7 7 0 0 1 14 0M19 10v4h-4M10 18.5a2 2 0 1 0 4 0 2 2 0 0 0-4 0z", false},
    {"step-into", "M12 4v10M8 10l4 4 4-4M10 18.5a2 2 0 1 0 4 0 2 2 0 0 0-4 0z", false},
    {"step-out", "M10 18.5a2 2 0 1 0 4 0 2 2 0 0 0-4 0zM12 15V5M8 9l4-4 4 4", false},
    {"restart", "M3 12a9 9 0 1 0 9-9 9.75 9.75 0 0 0-6.74 2.74L3 8M3 3v5h5", false},
    {
        "detach",
        "M19 5l3-3M2 22l3-3M6.3 20.3a2.4 2.4 0 0 0 3.4 0L12 18l-6-6-2.3 2.3a2.4 2.4 0 0 0 0 3.4ZM7.5 13.5"
            "L10 11M10.5 16.5L13 14M12 6l6 6 2.3-2.3a2.4 2.4 0 0 0 0-3.4l-2.6-2.6a2.4 2.4 0 0 0-3.4 0Z",
        false,
    },
    {"close", "M18 6L6 18M6 6l12 12", false},
    {"plus", "M5 12h14M12 5v14", false},
    {"minus", "M5 12h14", false},
    {"search", "M11 3a8 8 0 1 1 0 16 8 8 0 0 1 0-16zM21 21l-4.3-4.3", false},
    {"filter", "M22 3 L2 3 L10 12.46 L10 19 L14 21 L14 12.46 Z", false},
    {
        "settings",
        "M12.22 2h-.44a2 2 0 0 0-2 2v.18a2 2 0 0 1-1 1.73l-.43.25a2 2 0 0 1-2 0l-.15-.08a2 2 0 0 0-2.73.73"
            "l-.22.38a2 2 0 0 0 .73 2.73l.15.1a2 2 0 0 1 1 1.72v.51a2 2 0 0 1-1 1.74l-.15.09a2 2 0 0 0-.73 2.73"
            "l.22.38a2 2 0 0 0 2.73.73l.15-.08a2 2 0 0 1 2 0l.43.25a2 2 0 0 1 1 1.73V20a2 2 0 0 0 2 2h.44"
            "a2 2 0 0 0 2-2v-.18a2 2 0 0 1 1-1.73l.43-.25a2 2 0 0 1 2 0l.15.08a2 2 0 0 0 2.73-.73l.22-.39"
            "a2 2 0 0 0-.73-2.73l-.15-.08a2 2 0 0 1-1-1.74v-.5a2 2 0 0 1 1-1.74l.15-.09a2 2 0 0 0 .73-2.73"
            "l-.22-.38a2 2 0 0 0-2.73-.73l-.15.08a2 2 0 0 1-2 0l-.43-.25a2 2 0 0 1-1-1.73V4a2 2 0 0 0-2-2zM12 9"
            "a3 3 0 1 0 0 6 3 3 0 0 0 0-6z",
        false,
    },
    {
        "trash",
        "M3 6h18M8 6V4a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2v2M19 6v14a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V6M10 11v6M14 11v6",
        false,
    },
    {
        "more",
        "M12 11a1 1 0 1 1 0 2 1 1 0 0 1 0-2zM19 11a1 1 0 1 1 0 2 1 1 0 0 1 0-2zM5 11a1 1 0 1 1 0 2 1 1 0 0 1 0-2z",
        false,
    },
    {
        "dots-v",
        "M12 11a1 1 0 1 1 0 2 1 1 0 0 1 0-2zM12 4a1 1 0 1 1 0 2 1 1 0 0 1 0-2zM12 18a1 1 0 1 1 0 2 1 1 0 0 1 0-2z",
        false,
    },
    {"grid", "M3 3h7v7h-7zM14 3h7v7h-7zM14 14h7v7h-7zM3 14h7v7h-7z", false},
    {"eye", "M2 12s3-7 10-7 10 7 10 7-3 7-10 7-10-7-10-7zM12 9a3 3 0 1 1 0 6 3 3 0 0 1 0-6z", false},
    {
        "eye-off",
        "M9.88 9.88a3 3 0 1 0 4.24 4.24M10.73 5.08A10.43 10.43 0 0 1 12 5c7 0 10 7 10 7"
            "a13.16 13.16 0 0 1-1.67 2.68M6.61 6.61A13.526 13.526 0 0 0 2 12s3 7 10 7a9.74 9.74 0 0 0 5.39-1.61M2 2l20 20",
        false,
    },
    {"lock", "M3 13a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2zM7 11V7a5 5 0 0 1 10 0v4", false},
    {"unlock", "M3 13a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2zM7 11V7a5 5 0 0 1 9.9-1", false},
    {
        "star",
        "M11.525 2.295a.53.53 0 0 1 .95 0l2.31 4.679a2.123 2.123 0 0 0 1.595 1.16l5.166.756"
            "a.53.53 0 0 1 .294.904l-3.736 3.638a2.123 2.123 0 0 0-.611 1.878l.882 5.14a.53.53 0 0 1-.771.56"
            "l-4.618-2.428a2.122 2.122 0 0 0-1.973 0L6.396 21.01a.53.53 0 0 1-.77-.56l.881-5.139"
            "a2.122 2.122 0 0 0-.611-1.879L2.16 9.795a.53.53 0 0 1 .294-.906l5.165-.755a2.122 2.122 0 0 0 1.597-1.16z",
        false,
    },
    {
        "quote",
        "M5 3a2 2 0 0 0-2 2v6a2 2 0 0 0 2 2 1 1 0 0 1 1 1v1a2 2 0 0 1-2 2 1 1 0 0 0-1 1v2"
            "a1 1 0 0 0 1 1 6 6 0 0 0 6-6V5a2 2 0 0 0-2-2zM16 3a2 2 0 0 0-2 2v6a2 2 0 0 0 2 2 1 1 0 0 1 1 1v1"
            "a2 2 0 0 1-2 2 1 1 0 0 0-1 1v2a1 1 0 0 0 1 1 6 6 0 0 0 6-6V5a2 2 0 0 0-2-2z",
        false,
    },
    {"hash", "M4 9h16M4 15h16M10 3 8 21M16 3l-2 18", false},
    {
        "ratio",
        "M8 2h8a2 2 0 0 1 2 2v16a2 2 0 0 1-2 2H8a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2zM4 6h16a2 2 0 0 1 2 2v8"
            "a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2z",
        false,
    },
    {"asterisk", "M12 6v12M17.196 9 6.804 15M6.804 9l10.392 6", false},
    {
        "folder",
        "M20 20a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.93a2 2 0 0 1-1.66-.9l-.82-1.2A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z",
        false,
    },
    {
        "folder-open",
        "M6 14 L7.5 11.1A2 2 0 0 1 9.24 10H20a2 2 0 0 1 1.94 2.5l-1.55 6a2 2 0 0 1-1.94 1.5H4a2 2 0 0 1-2-2V5"
            "a2 2 0 0 1 2-2h3.9a2 2 0 0 1 1.69.9l.81 1.2a2 2 0 0 0 1.67.9H18a2 2 0 0 1 2 2v2",
        false,
    },
    {
        "repository",
        "M10 2v8l3-3 3 3V2M4 19.5v-15A2.5 2.5 0 0 1 6.5 2H19a1 1 0 0 1 1 1v18a1 1 0 0 1-1 1H6.5a1 1 0 0 1 0-5H20",
        false,
    },
    {
        "worktree",
        "M9 18a3 3 0 1 1 6 0 3 3 0 0 1-6 0zM3 6a3 3 0 1 1 6 0 3 3 0 0 1-6 0zM15 6a3 3 0 1 1 6 0 3 3 0 0 1-6 0"
            "zM18 9v2a1 1 0 0 1-1 1H7a1 1 0 0 1-1-1V9M12 12v3",
        false,
    },
    {"branch", "M6 3v12M15 6a3 3 0 1 1 6 0 3 3 0 0 1-6 0zM3 18a3 3 0 1 1 6 0 3 3 0 0 1-6 0zM18 9a9 9 0 0 1-9 9", false},
    {
        "cube",
        "M21 16V8a2 2 0 0 0-1-1.73l-7-4a2 2 0 0 0-2 0l-7 4A2 2 0 0 0 3 8v8a2 2 0 0 0 1 1.73l7 4a2 2 0 0 0 2 0"
            "l7-4A2 2 0 0 0 21 16zM3.3 7l8.7 5 8.7-5M12 22V12",
        false,
    },
    {
        "sphere",
        "M12 2a10 10 0 1 1 0 20 10 10 0 0 1 0-20zM12 2a14.5 14.5 0 0 0 0 20 14.5 14.5 0 0 0 0-20M2 12h20",
        false,
    },
    {
        "light",
        "M15 14c.2-1 .7-1.7 1.5-2.5 1-.9 1.5-2.2 1.5-3.5A6 6 0 0 0 6 8c0 1 .2 2.2 1.5 3.5.7.7 1.3 1.5 1.5 2.5M9 18h6M10 22h4",
        false,
    },
    {"camera", "M22 8l-6 4 6 4V8zM2 8a2 2 0 0 1 2-2h10a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2z", false},
    {
        "script",
        "M10 12.5 8 15l2 2.5M14 12.5l2 2.5-2 2.5M14 2v4a2 2 0 0 0 2 2h4M4 22V4a2 2 0 0 1 2-2h9l5 5v13a2 2 0 0 1-2 2Z",
        false,
    },
    {"audio", "M11 5 6 9 2 9 2 15 6 15 11 19 Z M15.54 8.46a5 5 0 0 1 0 7.07M19.07 4.93a10 10 0 0 1 0 14.14", false},
    {
        "image",
        "M3 5a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2zM9 7"
            "a2 2 0 1 1 0 4 2 2 0 0 1 0-4zM21 15l-3.086-3.086a2 2 0 0 0-2.828 0L6 21",
        false,
    },
    {"terrain", "M8 3 L12 11 L17 6 L22 21 L2 21 Z", false},
    {
        "link",
        "M10 13a5 5 0 0 0 7.54.54l3-3a5 5 0 0 0-7.07-7.07l-1.72 1.71M14 11a5 5 0 0 0-7.54-.54l-3 3a5 5 0 0 0 7.07 7.07l1.71-1.71",
        false,
    },
    {
        "target",
        "M2 12a10 10 0 1 1 20 0 10 10 0 0 1-20 0zM6 12a6 6 0 1 1 12 0 6 6 0 0 1-12 0zM10 12a2 2 0 1 1 4 0 2 2 0 0 1-4 0z",
        false,
    },
    {"check", "M20 6 9 17l-5-5", false},
    {"alert", "M21.73 18a2 2 0 0 1-1.73 3H4a2 2 0 0 1-1.73-3L10.27 3a2 2 0 0 1 3.46 0zM12 9v4M12 17h.01", false},
    {"info", "M2 12a10 10 0 1 1 20 0 10 10 0 0 1-20 0zM12 16v-4M12 8h.01", false},
    {"spinner", "M12 4a8 8 0 0 1 7.4 5", false},
    {"atlas", "M12 2 21 7v10L12 22 3 17V7zM3 7l9 5 9-5M7.5 4.5l9 15M16.5 4.5l-9 15", false},
    {"calendar", "M8 2v4M16 2v4M5 4h14a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V6a2 2 0 0 1 2-2zM3 10h18", false},
    {"chart-column", "M3 3v16a2 2 0 0 0 2 2h16M18 17V9M13 17V5M8 17v-3", false},
    {
        "palette",
        "M12 22a10 10 0 1 1 10-10c0 2.2-1.8 3-3.5 3H16a2 2 0 0 0-1.5 3.3A2 2 0 0 1 13 22zM13.5 6.5h.01M17.5 10.5h.01"
            "M8.5 7.5h.01M6.5 12.5h.01",
        false,
    },
    {
        "flame",
        "M8.5 14.5A2.5 2.5 0 0 0 11 12c0-1.4-.5-2-1-3-1.1-2.1-.2-4 2-6 .5 2.5 2 4.9 4 6.5 2 1.6 3 3.5 3 5.5a7 7 0 1 1"
            "-14 0c0-1.2.4-2.3 1-3a2.5 2.5 0 0 0 2.5 2.5z",
        false,
    },
    {
        "sparkles",
        "M12 3l1.9 5.1L19 10l-5.1 1.9L12 17l-1.9-5.1L5 10l5.1-1.9zM19 15l.8 2.2L22 18l-2.2.8L19 21l-.8-2.2L16 18l2.2-.8z",
        false,
    },
    {"timer", "M10 2h4M12 14l3-3M12 22a8 8 0 1 0 0-16 8 8 0 0 0 0 16z", false},
    {
        "copy",
        "M10 8h10a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H10a2 2 0 0 1-2-2V10a2 2 0 0 1 2-2zM4 16a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h10"
            "a2 2 0 0 1 2 2",
        false,
    },
    {"lightbulb", "M9 18h6M10 22h4M12 2a7 7 0 0 0-4 12.7c.6.5 1 1.3 1 2.3h6c0-1 .4-1.8 1-2.3A7 7 0 0 0 12 2z", false},
    {"download", "M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4M7 10l5 5 5-5M12 15V3", false},
    {
        "hard-drive",
        "M22 12H2M5.45 5.11 2 12v6a2 2 0 0 0 2 2h16a2 2 0 0 0 2-2v-6l-3.45-6.89A2 2 0 0 0 16.76 4H7.24a2 2 0 0 0-1.79 "
            "1.11zM6 16h.01M10 16h.01",
        false,
    },
    {"dot", "M12 7a5 5 0 1 0 0 10a5 5 0 1 0 0-10z", true},
    {
        "mail", "M4 4h16a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V6a2 2 0 0 1 2-2zM22 7l-8.97 5.7a1.94 1.94 0 0 1-2.06 0L2 7",
        false,
    },
    {"window-minimize", "M3 12h18", false},
    {"window-maximize", "M3 3h18v18H3z", false},
    {"window-restore", "M3 7h14v14H3zM7 7V3h14v14h-4", false},
    {"panel-left", "M5 3h14a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2zM9 3v18", false},
    {
        "house",
        "M15 21v-8a1 1 0 0 0-1-1h-4a1 1 0 0 0-1 1v8M3 10a2 2 0 0 1 .709-1.528l7-6a2 2 0 0 1 2.582 0l7 6A2 2 0 0 1 21 10"
            "v9a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z",
        false,
    },
    {
        "inbox",
        "M22 12h-6l-2 3h-4l-2-3H2M5.45 5.11 2 12v6a2 2 0 0 0 2 2h16a2 2 0 0 0 2-2v-6l-3.45-6.89A2 2 0 0 0 16.76 4"
            "H7.24a2 2 0 0 0-1.79 1.11z",
        false,
    },
    {"file", "M15 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V7zM14 2v4a2 2 0 0 0 2 2h4", false},
    {
        "paperclip",
        "M16 6l-8.414 8.586a2 2 0 0 0 2.829 2.829l8.414-8.586a4 4 0 1 0-5.657-5.657l-8.379 8.551a6 6 0 1 0 8.485 8.485"
            "l8.379-8.551",
        false,
    },
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStringView prIconName(PrIconKind icon) {
    return icon < PrIconKind_Count ? PrStringView(kIconData[icon].name) : PrStringView{};
}

PrStringView prIconPathData(PrIconKind icon) {
    return icon < PrIconKind_Count ? PrStringView(kIconData[icon].path) : PrStringView{};
}

bool prIconIsFilled(PrIconKind icon) {
    return icon < PrIconKind_Count && kIconData[icon].filled;
}
