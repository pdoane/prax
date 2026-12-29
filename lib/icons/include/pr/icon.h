// Icons: a collection of glyphs, most derived from Lucide's, as SVG path data on a grid of 24 units, which any library
// draws, such as a component library's icons and the paths of lib/ui's elements. The data is the set's, and drawing it
// is the library's: a path that a cache parses once (prPathCacheFind), stroked at the set's stroke width with round
// joins and caps, or filled.

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The icons of the set.
enum {
    PrIconKind_None,
    PrIconKind_ChevronUp,
    PrIconKind_ChevronDown,
    PrIconKind_ChevronLeft,
    PrIconKind_ChevronRight,
    PrIconKind_CaretRight,
    PrIconKind_ArrowLeft,
    PrIconKind_ArrowRight,
    PrIconKind_Swap,
    PrIconKind_Undo,
    PrIconKind_Redo,
    PrIconKind_Cursor,
    PrIconKind_Move,
    PrIconKind_Rotate,
    PrIconKind_Scale,
    PrIconKind_Magnet,
    PrIconKind_Play,
    PrIconKind_Pause,
    PrIconKind_Stop,
    PrIconKind_Step,
    PrIconKind_StepOver,
    PrIconKind_StepInto,
    PrIconKind_StepOut,
    PrIconKind_Restart,
    PrIconKind_Detach,
    PrIconKind_Close,
    PrIconKind_Plus,
    PrIconKind_Minus,
    PrIconKind_Search,
    PrIconKind_Filter,
    PrIconKind_Settings,
    PrIconKind_Trash,
    PrIconKind_More,
    PrIconKind_DotsV,
    PrIconKind_Grid,
    PrIconKind_Eye,
    PrIconKind_EyeOff,
    PrIconKind_Lock,
    PrIconKind_Unlock,
    PrIconKind_Star,
    PrIconKind_Quote,
    PrIconKind_Hash,
    PrIconKind_Ratio,
    PrIconKind_Asterisk,
    PrIconKind_Folder,
    PrIconKind_FolderOpen,
    PrIconKind_Repository,
    PrIconKind_Worktree,
    PrIconKind_Branch,
    PrIconKind_Cube,
    PrIconKind_Sphere,
    PrIconKind_Light,
    PrIconKind_Camera,
    PrIconKind_Script,
    PrIconKind_Audio,
    PrIconKind_Image,
    PrIconKind_Terrain,
    PrIconKind_Link,
    PrIconKind_Target,
    PrIconKind_Check,
    PrIconKind_Alert,
    PrIconKind_Info,
    PrIconKind_Spinner,
    PrIconKind_Atlas,
    PrIconKind_Calendar,
    PrIconKind_Chart,
    PrIconKind_Palette,
    PrIconKind_Flame,
    PrIconKind_Sparkles,
    PrIconKind_Timer,
    PrIconKind_Copy,
    PrIconKind_Lightbulb,
    PrIconKind_Download,
    PrIconKind_HardDrive,
    PrIconKind_Dot,                  // a filled dot, as a status indicator
    PrIconKind_Mail,                 // an envelope
    PrIconKind_WindowMinimize,       // a window's buttons, as a custom title bar draws them
    PrIconKind_WindowMaximize,
    PrIconKind_WindowRestore,
    PrIconKind_Sidebar,              // a panel along a window's start, which shows or hides
    PrIconKind_House,
    PrIconKind_Inbox,
    PrIconKind_File,                 // a page with a folded corner, as a document
    PrIconKind_Paperclip,            // what attaches a file
    PrIconKind_Count,
};
typedef uint16_t PrIconKind;

// The grid that the set's glyphs are drawn on, in units, and the width of their strokes on that grid.
PR_CONSTANT float kPrIconGrid = 24.0f;
PR_CONSTANT float kPrIconStrokeWidth = 2.0f;

// The icon's name, as Lucide names it, and its path data on the set's grid. An icon out of the set has no name and no
// data.
PrStringView prIconName(PrIconKind icon);
PrStringView prIconPathData(PrIconKind icon);

// Returns true if the icon is filled rather than stroked.
bool prIconIsFilled(PrIconKind icon);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
