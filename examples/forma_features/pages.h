// The pages of the Forma features: one for each widget, and one for the tokens that the theme resolves to.

#pragma once

#include "pr/app_application.h"
#include "pr/clock.h"
#include "pr/forma.h"
#include "pr/string_view.h"
#include "pr/texture.h"
#include "pr/ui_element.h"

PR_ASSUME_NONNULL_BEGIN

namespace forma_features {

using namespace pr;

// The pages, in the sidebar's order.
enum {
    Page_Tokens,
    Page_Text,
    Page_Icon,
    Page_Card,
    Page_Separator,
    Page_Accordion,
    Page_Collapsible,
    Page_ScrollArea,
    Page_Resizable,
    Page_Carousel,
    Page_Button,
    Page_ButtonGroup,
    Page_Toggle,
    Page_ToggleGroup,
    Page_Field,
    Page_TextField,
    Page_TextArea,
    Page_InputGroup,
    Page_NumberField,
    Page_CodeField,
    Page_Checkbox,
    Page_Switch,
    Page_RadioGroup,
    Page_Segmented,
    Page_Select,
    Page_Combobox,
    Page_Calendar,
    Page_DatePicker,
    Page_Command,
    Page_Slider,
    Page_Tabs,
    Page_Breadcrumb,
    Page_NavigationMenu,
    Page_Pagination,
    Page_Sidebar,
    Page_Popover,
    Page_Dialog,
    Page_Sheet,
    Page_Menu,
    Page_Menubar,
    Page_ContextMenu,
    Page_Tooltip,
    Page_HoverCard,
    Page_Alert,
    Page_Toast,
    Page_Progress,
    Page_Spinner,
    Page_Skeleton,
    Page_Empty,
    Page_Badge,
    Page_Avatar,
    Page_Item,
    Page_Kbd,
    Page_Table,
    Page_Virtualization,
    Page_Tree,
    Page_Reorder,
    Page_Chart,
    Page_MessageScroller,
    Page_Message,
    Page_Bubble,
    Page_Attachment,
    Page_Marker,
    Page_Trace,
    Page_Questionnaire,
};
typedef uint32_t Page;

PR_NO_PADDING_BEGIN
// A message of the conversation that the message scroller's page shows: its key, its text, and whether the user sent
// it.
struct ChatLine {
    uint32_t key;
    char text[159];
    bool mine;
};
PR_NO_PADDING_END

// The folders of the flattened tree on the page of virtualization.
constexpr uint32_t kFolders = 10000;

// The options of the virtual select, combobox and command menu.
constexpr uint32_t kOptions = 100000;

// What the pages derive from the model and keep, so as not to derive it again in each build that reads it.
struct ModelCaches {
    // The numbers of the tickets and of the files whose digits hold the text that searches them, while it is not empty.
    uint32_t ticketMatches[kOptions] = {};
    uint32_t ticketCount = 0;
    uint32_t fileMatches[kOptions] = {};
    uint32_t fileCount = 0;

    // By folder of the flattened tree: whether the tree lists its files, as its list was last spliced, and the index of
    // its item among the items that show, and whether the starts are those of the folders' states.
    bool folderShown[kFolders] = {};
    uint32_t folderStarts[kFolders] = {};
    bool foldersListed = false;
};

PR_NO_PADDING_BEGIN
// What the pages show and edit, which the window keeps from frame to frame. It is plain bytes with no padding, so that
// the page's memo takes the whole of it as its inputs and builds the page again whenever any of it changes. Its fields
// go by their alignment.
struct Model {
    // --- Eight bytes ---

    double quantity = 1;                       // the number fields' numbers
    double price = 19.99;
    double discount = 0.15;
    double chatNext = 0;                       // when the other side's next word or message arrives, in ms on the
                                               // context's timeline (prUiTimelineOrigin)
    int64_t today = 0;                         // in the forma's time zone
    int64_t due = 20804;                       // 2026-12-17
    int64_t start = INT64_MIN;                 // kPrFormaDayNone
    uint64_t answers[4] = {};                  // the choices chosen for each question, a bit each
    uint64_t treeFile = 0;                     // the key of the flattened tree's selected item, or 0
    PrUiKey question = 0;                      // the key of the open question of the FAQ, or 0 for none
    const PrTextureSource* picture = nullptr;  // the image that an attachment shows (createPicture)
    const char* ran = nullptr;                 // the last command that a menu or a context menu ran, or null for none
    PrApp* PR_NULLABLE app = nullptr;          // whose clipboard the pages write
    ModelCaches* caches = nullptr;             // what the pages derive from the rest

    // --- Four bytes ---

    Page page = Page_Tokens;
    uint32_t scheme = 1;            // PrFormaScheme
    uint32_t density = 0;           // PrFormaDensity
    uint32_t direction = 0;         // 0 left to right, 1 right to left
    uint32_t clicks = 0;
    uint32_t plan = 1;
    uint32_t view = 0;
    uint32_t align = 0;
    uint32_t file = 4;              // the tree's selected file
    ChatLine chat[48] = {};         // the conversation, oldest first
    uint32_t chatCount = 0;
    uint32_t chatEarlier = 0;       // the older messages loaded
    uint32_t chatStream = 0;        // the key of the message that streams in, or 0
    uint32_t chatStreamed = 0;      // how much of it arrived, in bytes
    uint32_t chatSaid = 0;          // how many messages the other side sent
    uint32_t attachments = 0x1f;    // the attachments that are not removed, a bit each
    uint32_t surveyAt = 0;          // the survey's question that shows
    int32_t zoom = 100;             // the button group's zoom, in percent
    float volume = 40;
    float temperature = 21;
    float progress = 0.4f;
    uint32_t alignment = 0;
    uint32_t tab = 0;
    uint32_t fruit = 0;             // 0 none, else an index of the fruits plus one
    uint32_t timezone = 2;
    uint32_t slides[3] = {};        // the first slide that each carousel shows
    uint32_t branch = 0;            // the branch that the command menu of a button chose
    uint32_t place = 0;             // the place that the navigation menu went to last
    uint32_t profile = 1;
    float sideSizes[2] = {50, 50};
    float stackSizes[2] = {25, 75};
    float gripSizes[3] = {20, 55, 25};
    float width = 100;
    float height = 25;
    uint32_t deleted = 0;
    uint32_t sort = 0;
    uint32_t toasts[4] = {};        // the ids of the toasts that show, oldest first, 0 for none
    uint32_t nextToast = 1;
    uint32_t folder = 3;            // the depth of the breadcrumb's current folder
    uint32_t resultsPage = 0;
    uint32_t sidebarCollapse = 1;   // PrFormaSidebarCollapse
    uint32_t sidebarSide = 0;       // 0 at the start, 1 at the end
    uint32_t sidebarPlace = 0;      // the place of the sidebar that shows
    uint32_t fewPage = 0;
    uint32_t sortColumn = 0;        // the column that the invoices sort by

    // The data table's payments: those refunded and those selected, by bit, the column that the payments sort by, and
    // the page of payments that shows. Its order, the text that filters their emails, and which of the status, email
    // and amount columns show are among the bytes below.
    uint32_t refunded = 0;
    uint32_t selectedPayments = 0;
    uint32_t paymentSort = 0;
    uint32_t paymentPage = 0;
    uint32_t contact = 0xffffffffu; // the virtual list's selected contact, or none
    uint32_t transcript = 100000;   // the messages of the virtual transcript
    uint32_t port = 0;              // the index of the virtual select's chosen port
    uint32_t opened = 0;            // the file that the virtual command menu last opened, from 1, or 0 for none
    uint32_t ref = 0;               // the local branch of the tree of branches that is checked out
    uint32_t refSelected = 0;       // its selected item: a local branch, then the remote ones
    uint32_t refsDeleted = 0;       // the local branches that are deleted, a bit each

    // The tasks of the reordered rows, in their order.
    uint32_t tasks[5] = {0, 1, 2, 3, 4};

    // --- Bytes ---

    bool navigation = true;         // whether the sidebar of pages is open
    bool terms = false;
    bool newsletter = true;
    bool notifications = true;
    bool airplane = false;
    char name[64] = {};
    char email[64] = "not an address";
    char bio[256] = {};
    char username[64] = "ada";
    char repository[64] = {};                    // the button group's field
    char lookup[64] = {};                        // the input group's search
    char website[64] = "example";                // the input group's site, between its scheme and its domain
    char prompt[256] = {};                       // the input group's message
    bool files[10] = {true, false, false, true}; // which folders of the tree are open, by index
    char draft[160] = {};                        // the message that the user writes
    bool chatIncoming = false;                   // whether the other side sends messages
    bool steps[4] = {false, true, true, false};  // which lines of the trace are open
    bool skips[4] = {};                          // which questions the user skipped
    char remarks[160] = {};                      // the written answer of the last question
    bool submitted = false;
    bool bold = false;
    bool italic = true;
    bool muted = false;
    bool starred = true;
    bool locked = false;
    bool hidden = false;
    bool styles[3] = {true, false, false};
    bool accepted = false;
    char language[64] = {};
    char framework[64] = "Svelte";
    char command[64] = {};
    char paletteText[64] = {};
    bool palette = false;
    char branchText[64] = {};
    bool branches = false;          // whether that menu is open
    char commandsText[64] = {};
    bool commands = false;          // whether the palette of the window's commands is open
    bool bookmarks = true;
    bool fullUrls = false;
    char codes[5][20] = {{}, {}, {}, {}, "1234"};
    char sized[3][64] = {};         // the text of the comboboxes of each size
    bool popover = false;
    bool dialog = false;
    bool sheets[4] = {};            // whether the sheet against each edge is open, by PrFormaSide
    bool confirm = false;
    char fileName[64] = "Quarterly report.pdf";
    bool statusBar = true;
    bool lineNumbers = false;
    bool sections[3] = {true, false, false};
    bool advanced = false;
    bool sidebar = true;
    bool sidebarFloating = false;
    bool sidebarDesign = false;     // whether the sidebar's Design submenu is open
    uint8_t sortOrder = 1;          // PrFormaSort of the invoices
    uint8_t paymentOrder = 0;       // PrFormaSort of the payments
    char paymentFilter[64] = {};
    bool paymentColumns[3] = {true, true, true};
    uint8_t eventOrder = 1;         // PrFormaSort of the virtual table's events by time
    char ticket[16] = {};           // the virtual combobox's text
    char fileText[16] = {};         // the virtual command menu's text
    bool folderOpen[kFolders] = {}; // by folder of the flattened tree, whether it is open

    // Whether the headings of the tree of branches, Local and Remote, are open.
    bool refGroups[2] = {true, true};
};
PR_NO_PADDING_END

// Copies `text` into `buffer` of `size` bytes, cut short to fit, and keeps it terminated.
void copyText(PrStringView text, char* buffer, size_t size);

// Creates the picture of a sunset that the attachment page shows: a source that computes its texels as they are read,
// and keeps none. The caller holds the one reference.
const PrTextureSource* createPicture();

// Each builds its page under `page`, which provides the window's forma and its commands.
void pageIcon(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageTokens(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageText(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageCard(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageSeparator(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageAccordion(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageCollapsible(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageScrollArea(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageResizable(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageCarousel(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageButton(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageButtonGroup(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageToggle(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageToggleGroup(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageField(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageTextField(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageTextArea(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageInputGroup(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageNumberField(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageCodeField(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageCheckbox(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageSwitch(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageRadioGroup(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageSegmented(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageSelect(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageCombobox(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageCalendar(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageDatePicker(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageCommand(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageSlider(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageTabs(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageBreadcrumb(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageNavigationMenu(Model& m, UiBuilder& ui, PrLayoutNode page);
void pagePagination(Model& m, UiBuilder& ui, PrLayoutNode page);
void pagePopover(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageSidebar(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageSheet(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageDialog(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageMenu(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageMenubar(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageContextMenu(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageTooltip(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageHoverCard(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageAlert(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageToast(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageProgress(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageSpinner(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageSkeleton(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageEmpty(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageBadge(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageAvatar(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageItem(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageKbd(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageTable(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageVirtualization(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageTree(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageReorder(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageChart(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageMessageScroller(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageMessage(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageBubble(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageAttachment(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageMarker(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageTrace(Model& m, UiBuilder& ui, PrLayoutNode page);
void pageQuestionnaire(Model& m, UiBuilder& ui, PrLayoutNode page);

} // namespace forma_features

PR_ASSUME_NONNULL_END
