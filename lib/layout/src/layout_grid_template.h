// Grid templates: the track lists, template areas and names that a tree interns for its grid groups.
//
// css-grid-1 - https://drafts.csswg.org/css-grid-1/
//
// A track list and a template's areas are interned as one entry each, as background layers are (layout_background.h),
// so a grid group that names them compares as bits, equal lists are one entry, and a layout frees an entry that no
// group names. Names are interned for the tree's life, together with the `-start` and `-end` forms that a named area
// gives its lines (css-grid-1/#implicit-named-lines) and that a placement by a name alone reads.

#pragma once

#include "pr/assert.h"
#include "pr/atom_table.h"
#include "pr/hash_index.h"
#include "pr/layout_style.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"

#include "layout/src/layout_value.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// One interned track list (PrLayoutGridTrackList), whose arrays the entry owns.
struct LayoutGridTracksEntry {
    PrLayoutGridTrack* PR_NULLABLE tracks;      // null for a list with no tracks
    PrLayoutGridLineName* PR_NULLABLE names;
    PrLayoutGridLineName* PR_NULLABLE repeatNames;
    uint32_t trackCount;
    uint32_t nameCount;
    uint32_t repeatNameCount;
    uint32_t repeatStart;
    uint32_t repeatCount;
    uint32_t lineCount;                         // for a subgrid's list, the lines outside its repetition
    PrLayoutGridRepeat repeat;
    bool subgrid;                               // true for a subgrid's <line-name-list>, which has no tracks
    RawArray<uint8_t> key;                      // the bytes that equal lists share
    uint32_t hash;
    uint32_t references;                        // number of grid groups that name it
    bool live;                                  // true unless the entry is free, or is the empty list at index 0
};

// One interned template of areas (PrLayoutGridAreas), whose array the entry owns.
struct LayoutGridAreasEntry {
    PrLayoutGridArea* PR_NULLABLE areas;        // null while the entry is free, and for no areas at index 0
    uint32_t areaCount;
    uint32_t rowCount;
    uint32_t columnCount;
    RawArray<uint8_t> key;
    uint32_t hash;
    uint32_t references;
    bool live;                                  // true unless the entry is free
};

// The names that a name gives the lines at the edges of the area that it names (css-grid-1/#implicit-named-lines).
struct LayoutGridNameForms {
    PrLayoutName start;         // the name with `-start` after it
    PrLayoutName end;           // the name with `-end` after it
};

// A table of interned entries. Index 0 is the empty entry, which is never freed. An index names its entry until the
// entry is freed.
template <typename Entry>
struct LayoutGridTable {
    RawArray<Entry> entries;
    RawArray<uint32_t> free;           // freed indices, which interning reuses
    HashIndex index;
    RawArray<uint32_t> candidates;     // same as LayoutTable::candidates
};

// The track lists, template areas and names of a tree's styles.
struct LayoutGridTemplates {
    LayoutGridTable<LayoutGridTracksEntry> tracks;
    LayoutGridTable<LayoutGridAreasEntry> areas;

    // A name is its atom plus one, so that zero is no name. The forms of a name that was interned as itself are kept by
    // atom, and a name that is only another name's form has none.
    AtomTable names;
    RawArray<LayoutGridNameForms> forms;
};

// Prepares the tables with the empty entries at index 0.
void layoutGridTemplatesInit(LayoutGridTemplates* templates);

// Interns a track list as prLayoutGridTracksIntern defines. An entry that it adds holds references to the compounds
// that its breadths and limits name.
PrLayoutGridTracksIndex layoutGridTemplatesInternTracks(LayoutGridTemplates* templates, LayoutCompounds* compounds,
    const PrLayoutGridTrackList& list);

// Interns a template's areas as prLayoutGridAreasIntern defines.
PrLayoutGridAreasIndex layoutGridTemplatesInternAreas(LayoutGridTemplates* templates, const PrLayoutGridAreas& areas);

// Interns a name as prLayoutNameIntern defines, together with its forms.
PrLayoutName layoutGridTemplatesInternName(LayoutGridTemplates* templates, PrStringView name);

// Returns the track list at `index`.
inline const LayoutGridTracksEntry& layoutGridTracksAt(const LayoutGridTemplates* templates, PrLayoutGridTracksIndex index) {
    PR_ASSERT(index < templates->tracks.entries.count);
    return templates->tracks.entries.data[index];
}

// Returns the template areas at `index`.
inline const LayoutGridAreasEntry& layoutGridAreasAt(const LayoutGridTemplates* templates, PrLayoutGridAreasIndex index) {
    PR_ASSERT(index < templates->areas.entries.count);
    return templates->areas.entries.data[index];
}

// Returns the forms of `name`, which are none if `name` is none or was only interned as another name's form.
inline LayoutGridNameForms layoutGridNameForms(const LayoutGridTemplates* templates, PrLayoutName name) {
    if (name == kPrLayoutNameNone || name > templates->forms.count)
        return LayoutGridNameForms{};
    return templates->forms.data[name - 1];
}

// Adds `delta` to the references of the track lists and areas that a grid group names, and checks in debug builds that
// its values are in their ranges.
void layoutGridTemplatesCount(LayoutGridTemplates* templates, const PrLayoutGridStyle& grid, uint32_t delta);

// Frees the entries that no group names, of those listed as candidates, and releases what they hold.
void layoutGridTemplatesCollect(LayoutGridTemplates* templates, LayoutCompounds* compounds);

// Returns true if every live entry that no group names is listed as a candidate.
bool layoutGridTemplatesVerify(const LayoutGridTemplates* templates);

// Frees every entry and name, and the tables' memory.
void layoutGridTemplatesReset(LayoutGridTemplates* templates);

// Calls `add(line, name)` for each name that the subgrid list `list` gives the lines of a subgrid spanning `tracks`
// tracks, in order of line (css-grid-2/#subgrid-listing). The auto-fill repetition repeats as many times as fits in
// those lines, and names past the last line are ignored.
template <typename Add>
void layoutGridTracksEachSubgridName(const LayoutGridTracksEntry& list, uint32_t tracks, Add add) {
    uint32_t lines = tracks + 1;
    uint32_t repetitions = 0;
    if (list.repeat == PrLayoutGridRepeat_AutoFill && lines > list.lineCount)
        repetitions = (lines - list.lineCount) / list.repeatCount;
    uint32_t shift = repetitions * list.repeatCount;
    for (uint32_t i = 0; i < list.nameCount; ++i) {
        if (list.names[i].line < list.repeatStart || list.repeat == PrLayoutGridRepeat_None) {
            if (list.names[i].line < lines)
                add(list.names[i].line, list.names[i].name);
        }
    }
    for (uint32_t r = 0; r < repetitions; ++r) {
        for (uint32_t i = 0; i < list.repeatNameCount; ++i) {
            uint32_t line = list.repeatStart + r * list.repeatCount + list.repeatNames[i].line;
            if (line < lines)
                add(line, list.repeatNames[i].name);
        }
    }
    for (uint32_t i = 0; i < list.nameCount && list.repeat != PrLayoutGridRepeat_None; ++i) {
        if (list.names[i].line >= list.repeatStart && list.names[i].line + shift < lines)
            add(list.names[i].line + shift, list.names[i].name);
    }
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
