#include "examples/forma_features/pages.h"

#include "pr/app_data.h"
#include "pr/app_keymap.h"
#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/forma_accordion.h"
#include "pr/forma_alert.h"
#include "pr/forma_attachment.h"
#include "pr/forma_avatar.h"
#include "pr/forma_badge.h"
#include "pr/forma_breadcrumb.h"
#include "pr/forma_bubble.h"
#include "pr/forma_button.h"
#include "pr/forma_button_group.h"
#include "pr/forma_calendar.h"
#include "pr/forma_card.h"
#include "pr/forma_carousel.h"
#include "pr/forma_chart.h"
#include "pr/forma_checkbox.h"
#include "pr/forma_code_field.h"
#include "pr/forma_collapsible.h"
#include "pr/forma_combobox.h"
#include "pr/forma_command.h"
#include "pr/forma_context_menu.h"
#include "pr/forma_date_picker.h"
#include "pr/forma_dialog.h"
#include "pr/forma_empty.h"
#include "pr/forma_field.h"
#include "pr/forma_hover_card.h"
#include "pr/forma_icon.h"
#include "pr/forma_input_group.h"
#include "pr/forma_item.h"
#include "pr/forma_kbd.h"
#include "pr/forma_list.h"
#include "pr/forma_marker.h"
#include "pr/forma_menu.h"
#include "pr/forma_menubar.h"
#include "pr/forma_message.h"
#include "pr/forma_message_scroller.h"
#include "pr/forma_navigation_menu.h"
#include "pr/forma_number_field.h"
#include "pr/forma_pagination.h"
#include "pr/forma_popover.h"
#include "pr/forma_progress.h"
#include "pr/forma_questionnaire.h"
#include "pr/forma_radio_group.h"
#include "pr/forma_registry.h"
#include "pr/forma_reorder.h"
#include "pr/forma_resizable.h"
#include "pr/forma_scroll_area.h"
#include "pr/forma_segmented.h"
#include "pr/forma_select.h"
#include "pr/forma_separator.h"
#include "pr/forma_sheet.h"
#include "pr/forma_sidebar.h"
#include "pr/forma_skeleton.h"
#include "pr/forma_slider.h"
#include "pr/forma_spinner.h"
#include "pr/forma_switch.h"
#include "pr/forma_table.h"
#include "pr/forma_tabs.h"
#include "pr/forma_text.h"
#include "pr/forma_text_area.h"
#include "pr/forma_text_field.h"
#include "pr/forma_toast.h"
#include "pr/forma_toggle.h"
#include "pr/forma_toggle_group.h"
#include "pr/forma_tooltip.h"
#include "pr/forma_trace.h"
#include "pr/forma_tree.h"
#include "pr/string.h"
#include "pr/string_ops.h"

namespace forma_features {

using namespace pr;

namespace {

// Builds the page's heading: its title and what it shows.
void heading(UiBuilder& ui, PrLayoutNode page, PrStringView title, PrStringView about) {
    UiElement head = ui.div(page).flexCol().gap(4);
    prFormaText(ui.handle(), head, {.text = title, .role = PrFormaTextRole_Title});
    prFormaText(ui.handle(), head, {.text = about, .muted = true});
}

// Builds a card that shows one aspect of the page's widget, headed by `title`, and returns the node that its samples
// are created under.
PrLayoutNode section(UiBuilder& ui, PrLayoutNode page, PrStringView title) {
    PrLayoutNode card = prFormaCard(ui.handle(), page, {});
    prFormaText(ui.handle(), card, {.text = title, .role = PrFormaTextRole_Heading});
    return card;
}

// Returns a row of samples that wraps.
PrLayoutNode row(UiBuilder& ui, PrLayoutNode parent) {
    return ui.div(parent).flexRow().flexWrap().itemsCenter().gap(12).node();
}

// Builds a segmented control of `names` in `parent`, labeled `name`, and writes the chosen one's index to `chosen`.
void segmented(UiBuilder& ui, PrLayoutNode parent, PrStringView name, const PrStringView* names, uint32_t count,
        uint32_t* chosen) {
    UiElement group = ui.div(parent).flexRow().itemsCenter().gap(8);
    prFormaText(ui.handle(), group, {.text = name, .role = PrFormaTextRole_Caption});
    PrLayoutNode control = prFormaSegmented(ui.handle(), group, {.name = name, .size = PrFormaSize_Small});
    for (uint32_t i = 0; i < count; ++i) {
        PrLayoutNode segment = prFormaSegment(ui.handle(), control, {.label = names[i], .selected = *chosen == i});
        if (prFormaActivated(ui.handle(), segment))
            *chosen = i;
    }
}

// Writes to `matches` the numbers from 1 to kOptions whose digits hold `text`, and returns how many there are.
uint32_t matchNumbers(PrStringView text, uint32_t* matches) {
    uint32_t count = 0;
    char digits[16];
    for (uint32_t number = 1; number <= kOptions; ++number) {
        uint32_t size = 0;
        for (uint32_t rest = number; rest > 0; rest /= 10)
            digits[size++] = char('0' + rest % 10);
        for (uint32_t i = 0; i < size / 2; ++i) {
            char swapped = digits[i];
            digits[i] = digits[size - 1 - i];
            digits[size - 1 - i] = swapped;
        }
        if (prAsciiContainsFold(PrStringView(digits, size), text))
            matches[count++] = number;
    }
    return count;
}

// Creates a combobox in `parent` that suggests the `options` that hold its text, in `text`, a buffer of `size` bytes,
// and takes the label of the option chosen. An option that is all of the text is the chosen one.
void suggest(UiBuilder& ui, PrLayoutNode parent, PrFormaCombobox combobox, char* text, size_t size,
        const char* const* options, uint32_t count) {
    combobox.text = text;
    PrFormaTextChange change{};
    PrLayoutNode list = prFormaCombobox(ui.handle(), parent, combobox, &change);
    if (change.changed)
        copyText(change.text, text, size);
    if (list == kPrLayoutNodeNone)
        return;
    PrStringView typed = text;
    uint32_t shown = 0;
    for (uint32_t i = 0; i < count; ++i) {
        PrStringView label = options[i];
        if (!prAsciiContainsFold(label, typed))
            continue;
        PrLayoutNode option =
            prFormaComboboxOption(ui.handle(), list, {.key = i + 1, .label = label, .selected = label == typed});
        if (prFormaActivated(ui.handle(), option))
            copyText(label, text, size);
        ++shown;
    }
    if (shown == 0)
        prFormaComboboxEmpty(ui.handle(), list, "No matches.");
}

// Fills `pane`, a pane of resizable panes, with its name in the middle.
void paneLabel(UiBuilder& ui, PrLayoutNode pane, PrStringView name) {
    ui.div(pane).flex1().flex().itemsCenter().justifyCenter().p(16).semibold().text(name);
}

// A command of the command menus.
struct Command {
    const char* group;
    const char* label;
    const char* shortcut;
    PrIconKind icon;
};

constexpr Command kPalette[] = {
    {"Suggestions", "Calendar", "", PrIconKind_Calendar},
    {"Suggestions", "Search emoji", "", PrIconKind_Sparkles},
    {"Suggestions", "Calculator", "", PrIconKind_Hash},
    {"Settings", "Profile", "\u2318P", PrIconKind_Star},
    {"Settings", "Mail", "\u2318M", PrIconKind_Mail},
    {"Settings", "Settings", "\u2318S", PrIconKind_Settings},
};

// Fills `list`, a command menu's list, with the commands that hold `text`, in their groups, and keeps the label of the
// one that the user runs in `ran`.
void commands(UiBuilder& ui, PrLayoutNode list, PrStringView text, const char*& ran) {
    PrLayoutNode group = kPrLayoutNodeNone;
    const char* heading = nullptr;
    uint32_t shown = 0;
    for (uint32_t i = 0; i < countOf(kPalette); ++i) {
        const Command& command = kPalette[i];
        if (!prAsciiContainsFold(command.label, text))
            continue;
        if (heading != command.group) {
            if (heading != nullptr)
                prFormaCommandSeparator(ui.handle(), list);
            heading = command.group;
            group = prFormaCommandGroup(ui.handle(), list, heading);
        }
        PrFormaCommandItem item{
            .key = i + 1,
            .label = command.label,
            .shortcut = command.shortcut,
            .icon = command.icon,
        };
        if (prFormaActivated(ui.handle(), prFormaCommandItem(ui.handle(), group, item)))
            ran = command.label;
        ++shown;
    }
    if (shown == 0)
        prFormaCommandEmpty(ui.handle(), list, "No results found.");
}

// A swatch of a color: a box of it, its name beneath.
void swatch(UiBuilder& ui, PrLayoutNode parent, PrColor color, PrStringView name, const PrFormaTokens& t) {
    UiElement cell = ui.div(parent).flexCol().gap(4).w(96);
    ui.div(cell).h(40).rounded(t.sizes.radius).bg(color).border(1).borderColor(t.colors.border);
    prFormaText(ui.handle(), cell, {.text = name, .role = PrFormaTextRole_Caption});
}

// The tones, by name, in the order of PrFormaTone.
struct NamedTone {
    const char* name;
    PrFormaTone tone;
};
constexpr NamedTone kTones[] = {
    {"Neutral", PrFormaTone_Neutral},
    {"Accent", PrFormaTone_Accent},
    {"Success", PrFormaTone_Success},
    {"Warning", PrFormaTone_Warning},
    {"Danger", PrFormaTone_Danger},
};

// Creates a Share item in `menu`, keyed `key`, whose submenu holds an Export item with a submenu of its own.
void shareMenu(Model& m, UiBuilder& ui, PrLayoutNode menu, PrUiKey key) {
    static const char* const kShares[] = {"Email", "Messages", "Copy link"};
    static const char* const kFormats[] = {"PDF", "Markdown", "HTML"};
    PrLayoutNode share = prFormaMenuSub(ui.handle(), menu, {.key = key, .label = "Share", .icon = PrIconKind_Link});
    if (share == kPrLayoutNodeNone)
        return;
    static const PrIconKind kShareIcons[] = {PrIconKind_Mail, PrIconKind_Quote, PrIconKind_Link};
    for (uint32_t i = 0; i < countOf(kShares); ++i) {
        PrFormaMenuItem item{.key = i + 1, .label = kShares[i], .icon = kShareIcons[i]};
        if (prFormaActivated(ui.handle(), prFormaMenuItem(ui.handle(), share, item)))
            m.ran = kShares[i];
    }
    prFormaMenuSeparator(ui.handle(), share, {.key = 10});
    PrLayoutNode export_ =
        prFormaMenuSub(ui.handle(), share, {.key = 11, .label = "Export as", .icon = PrIconKind_Download});
    if (export_ == kPrLayoutNodeNone)
        return;
    for (uint32_t i = 0; i < countOf(kFormats); ++i) {
        if (prFormaActivated(ui.handle(), prFormaMenuItem(ui.handle(), export_, {.key = i + 1, .label = kFormats[i]})))
            m.ran = kFormats[i];
    }
}

// A file or a folder of the tree's project: its name, its icon, and its children, as a run of the files.
struct ProjectFile {
    const char* name;
    PrIconKind icon;
    uint32_t first;
    uint32_t count;
};

constexpr ProjectFile kProjectFiles[] = {
    {"src", PrIconKind_Folder, 3, 3},
    {"docs", PrIconKind_Folder, 6, 2},
    {"README.md", PrIconKind_Script, 0, 0},
    {"components", PrIconKind_Folder, 8, 2},
    {"main.cpp", PrIconKind_Script, 0, 0},
    {"app.h", PrIconKind_Script, 0, 0},
    {"guide.md", PrIconKind_Script, 0, 0},
    {"logo.png", PrIconKind_Image, 0, 0},
    {"button.cpp", PrIconKind_Script, 0, 0},
    {"tree.cpp", PrIconKind_Script, 0, 0},
};

// Creates the items of the project's files from `first`, `count` of them, in `parent`, and those of each open folder in
// it. Choosing a file selects it, and choosing a folder opens or closes it as well.
void projectFiles(Model& m, UiBuilder& ui, PrLayoutNode parent, uint32_t first, uint32_t count) {
    for (uint32_t i = first; i < first + count; ++i) {
        const ProjectFile& file = kProjectFiles[i];
        bool folder = file.count > 0;
        PrIconKind icon = folder && m.files[i] ? PrIconKind_FolderOpen : file.icon;
        PrLayoutNode item = prFormaTreeItem(ui.handle(), parent, {
            .key = i + 1,
            .label = file.name,
            .icon = icon,
            .open = folder ? &m.files[i] : nullptr,
            .selected = m.file == i,
        });
        if (prFormaActivated(ui.handle(), item)) {
            m.file = i;
            if (folder)
                m.files[i] = !m.files[i];
        }
        if (folder && m.files[i])
            projectFiles(m, ui, item, file.first, file.count);
    }
}

// The keys of the rows of the message scroller's page that are no messages, past those of its messages.
constexpr uint32_t kChatLoadKey = 1u << 30;
constexpr uint32_t kChatDateKey = kChatLoadKey + 1;

// The conversation that the message scroller's page opens with, and the older messages that it loads, newest first.
constexpr ChatLine kChatOpening[] = {
    {1, "Hi! Could you look over the release notes before Friday?", false},
    {2, "Sure. Send them over and I will read them tonight.", true},
    {3, "Done, they are in the shared folder.", false},
    {4, "Found them. The section on the new widgets reads well.", true},
    {5, "Great. Anything missing?", false},
    {6, "Only the keyboard notes for the tree. I will add them.", true},
};
constexpr ChatLine kChatEarlier[] = {
    {101, "Is the build green again?", true},
    {102, "Yes, the flaky test passed twice in a row.", false},
    {103, "Morning! How did the review go?", true},
    {104, "It went well, a few small fixes.", false},
    {105, "Welcome to the project chat.", false},
};

// What the other side of the message scroller's page says while its messages are on, in turn.
constexpr const char* kChatIncoming[] = {
    "Did you see the build this morning?",
    "The new scroller follows the conversation while you read at its end, and holds still while you read above it.",
    "Scroll up and wait for my next message: what you read should stay where it is.",
    "Then press the button at the bottom to come back, and the conversation follows again.",
};

// The milliseconds between the words of a message that streams in, and between the other side's messages.
constexpr double kChatWord = 90;
constexpr double kChatPause = 1500;

// The size of the attachment page's picture, in texels.
constexpr PrUVec2 kPictureSize{320, 200};

// Returns the value between `from` and `to` at `at`, from 0 to 1.
uint8_t blend(uint8_t from, uint8_t to, float at) {
    return uint8_t(float(from) + (float(to) - float(from)) * at + 0.5f);
}

// Writes the texels of the sunset to a read's storage: a sky from violet to amber, a sun low in it, and two hills.
void readPicture(void* PR_NULLABLE, PrTextureRead* read) {
    constexpr uint8_t kHigh[3] = {58, 42, 110};
    constexpr uint8_t kLow[3] = {250, 172, 92};
    constexpr uint8_t kSun[3] = {255, 236, 170};
    constexpr uint8_t kFar[3] = {120, 62, 96};
    constexpr uint8_t kNear[3] = {44, 26, 52};
    constexpr float kSunX = 200;
    constexpr float kSunY = 118;
    constexpr float kSunR = 34;
    uint8_t* texel = prTextureReadStorage(read);
    for (uint32_t y = 0; y < kPictureSize.y; ++y) {
        for (uint32_t x = 0; x < kPictureSize.x; ++x, texel += 4) {
            float fx = float(x) + 0.5f;
            float fy = float(y) + 0.5f;
            float far = 128 + (fx - 230) * (fx - 230) / 900;
            float near = 150 + (fx - 70) * (fx - 70) / 700;
            float dx = fx - kSunX;
            float dy = fy - kSunY;
            float sun = (dx * dx + dy * dy) / (kSunR * kSunR);
            for (uint32_t channel = 0; channel < 3; ++channel) {
                // The sky, and the sun's glow, which fades into the sky from half the sun's color at its edge.
                uint8_t sky = blend(kHigh[channel], kLow[channel], fy / float(kPictureSize.y));
                uint8_t value = sky;
                if (sun < 1)
                    value = kSun[channel];
                else if (sun < 3)
                    value = blend(blend(sky, kSun[channel], 0.5f), sky, (sun - 1) / 2);
                if (fy > far)
                    value = kFar[channel];
                if (fy > near)
                    value = kNear[channel];
                texel[channel] = value;
            }
            texel[3] = 255;
        }
    }
    prTextureReadComplete(read, PrStatus_Ok);
}

// Adds a message to the end of the page's conversation, dropping the oldest where it is full.
void addChat(Model& m, PrStringView text, bool mine) {
    uint32_t last = m.chatCount > 0 ? m.chat[m.chatCount - 1].key : 0;
    if (m.chatCount == countOf(m.chat)) {
        for (uint32_t i = 1; i < m.chatCount; ++i)
            m.chat[i - 1] = m.chat[i];
        --m.chatCount;
    }
    ChatLine& line = m.chat[m.chatCount];
    line.key = last + 1;
    line.mine = mine;
    copyText(text, line.text, sizeof(line.text));
    ++m.chatCount;
}

// Brings the next word of the other side's message that streams in, or all of the rest if `whole`, or starts its next
// message, and notes when what follows arrives, after `now`, in ms on the context's timeline.
void streamChat(Model& m, bool whole, double now) {
    if (m.chatStream == 0) {
        addChat(m, "", false);
        m.chatStream = m.chat[m.chatCount - 1].key;
        m.chatStreamed = 0;
    }
    ChatLine* line = nullptr;
    for (uint32_t i = 0; i < m.chatCount; ++i) {
        if (m.chat[i].key == m.chatStream)
            line = &m.chat[i];
    }
    PrStringView said = kChatIncoming[m.chatSaid % countOf(kChatIncoming)];
    size_t end = m.chatStreamed;
    while (end < said.size && said.data[end] == ' ')
        ++end;
    while (end < said.size && (whole || said.data[end] != ' '))
        ++end;
    m.chatStreamed = uint32_t(end);
    if (line != nullptr)
        copyText(PrStringView(said.data, end), line->text, sizeof(line->text));
    if (line == nullptr || end == said.size) {
        m.chatStream = 0;
        ++m.chatSaid;
        m.chatNext = now + kChatPause;
    } else {
        m.chatNext = now + kChatWord;
    }
}

// Creates the message of `line` in `parent`.
void chatMessage(UiBuilder& ui, PrLayoutNode parent, const ChatLine& line) {
    PrLayoutNode content = prFormaMessage(ui.handle(), parent, {
        .key = line.key,
        .end = line.mine,
        .avatar = line.mine ? PrStringView() : PrStringView("Grace Hopper"),
    });
    PrFormaBubbleVariant variant = line.mine ? PrFormaBubbleVariant_Primary : PrFormaBubbleVariant_Secondary;
    prFormaBubble(ui.handle(), content, {.variant = variant, .end = line.mine, .text = line.text});
}

// Creates a table of payments in `parent`, which a filter narrows, whose rows select, sort, page and act, and whose
// columns hide.
void payments(Model& m, UiBuilder& ui, PrLayoutNode parent) {
    struct Payment {
        const char* id;
        const char* status;
        const char* email;
        uint32_t cents;
    };
    static const Payment kPayments[] = {
        {"m5gr84i9", "Success", "ken99@example.com", 31600},
        {"3u1reuv4", "Success", "abe45@example.com", 24200},
        {"derv1ws0", "Processing", "monserrat44@example.com", 83700},
        {"5kma53ae", "Success", "silas22@example.com", 87400},
        {"bhqecj4p", "Failed", "carmella@example.com", 72100},
        {"p8wq2nzt", "Pending", "olivia.m@example.com", 12900},
        {"z4kc9r1d", "Success", "jackson.l@example.com", 45000},
        {"q7ne3xhv", "Processing", "isabella.n@example.com", 9800},
        {"t2yb6wma", "Success", "william.k@example.com", 121000},
        {"k9fd0sju", "Failed", "sofia.d@example.com", 6400},
        {"w1rx7gqe", "Pending", "liam.p@example.com", 38500},
        {"c6vh4tlo", "Success", "emma.r@example.com", 55700},
    };
    static_assert(countOf(kPayments) <= 32, "the payments' flags are bits of a uint32_t");
    static const PrStringView kColumns[] = {"Status", "Email", "Amount"};
    constexpr uint32_t kPageSize = 5;
    auto refunded = [&](uint32_t i) { return (m.refunded & (1u << i)) != 0; };
    auto selected = [&](uint32_t i) { return (m.selectedPayments & (1u << i)) != 0; };
    auto select = [&](uint32_t i, bool on) {
        m.selectedPayments = on ? m.selectedPayments | (1u << i) : m.selectedPayments & ~(1u << i);
    };

    // The toolbar: the filter, and the menu of the columns that show.
    UiElement bar = ui.div(parent).flexRow().itemsCenter().gap(12);
    UiElement filter = ui.div(bar).flex1().maxW(320);
    PrFormaTextChange change{};
    prFormaTextField(ui.handle(), filter,
        {.text = m.paymentFilter, .placeholder = "Filter emails\u2026", .name = "Filter emails"}, &change);
    if (change.changed) {
        copyText(change.text, m.paymentFilter, sizeof(m.paymentFilter));
        m.paymentPage = 0;
    }
    ui.div(bar).flex1();
    PrLayoutNode columns = prFormaButton(ui.handle(), bar, {.label = "Columns"}, {});
    prFormaIcon(ui.handle(), columns, {.icon = PrIconKind_ChevronDown, .size = 16});
    if (PrLayoutNode menu = prFormaMenu(ui.handle(), columns, {.name = "Columns", .align = PrFormaAlign_End});
            menu != kPrLayoutNodeNone) {
        for (uint32_t c = 0; c < countOf(kColumns); ++c)
            prFormaMenuCheck(ui.handle(), menu, {.key = c + 1, .label = kColumns[c], .value = &m.paymentColumns[c]});
    }

    // The payments that the filter keeps, in the order of the column that they sort by, and those of the page.
    uint32_t kept[countOf(kPayments)];
    uint32_t count = 0;
    for (uint32_t i = 0; i < countOf(kPayments); ++i) {
        if (prAsciiContainsFold(kPayments[i].email, m.paymentFilter))
            kept[count++] = i;
    }
    auto before = [&](uint32_t a, uint32_t b) {
        const Payment& x = kPayments[a];
        const Payment& y = kPayments[b];
        int compared = 0;
        if (m.paymentSort == 1)
            compared = prStringCompare(x.email, y.email);
        else
            compared = x.cents < y.cents ? -1 : x.cents > y.cents ? 1 : 0;
        return m.paymentOrder == PrFormaSort_Descending ? compared > 0 : compared < 0;
    };
    for (uint32_t i = 1; m.paymentOrder != PrFormaSort_None && i < count; ++i) {
        for (uint32_t j = i; j > 0 && before(kept[j], kept[j - 1]); --j) {
            uint32_t swapped = kept[j];
            kept[j] = kept[j - 1];
            kept[j - 1] = swapped;
        }
    }
    uint32_t pages = count == 0 ? 1 : (count + kPageSize - 1) / kPageSize;
    m.paymentPage = m.paymentPage < pages ? m.paymentPage : pages - 1;
    uint32_t first = m.paymentPage * kPageSize;
    uint32_t last = first + kPageSize < count ? first + kPageSize : count;

    PrLayoutNode table = prFormaTable(ui.handle(), parent, {.name = "Payments"});
    PrLayoutNode head = prFormaTableRow(ui.handle(), prFormaTableHeader(ui.handle(), table), {});
    // The checkbox of the page's rows, which is mixed while only some of them are selected.
    bool all = first < last;
    bool some = false;
    for (uint32_t k = first; k < last; ++k) {
        all = all && selected(kept[k]);
        some = some || selected(kept[k]);
    }
    bool wasAll = all;
    prFormaCheckbox(ui.handle(), prFormaTableHead(ui.handle(), head, {.key = 1}),
        {.value = &all, .name = "Select all", .mixed = some && !all, .disabled = first == last});
    for (uint32_t k = first; all != wasAll && k < last; ++k)
        select(kept[k], all);
    uint32_t shownColumns = 2;
    for (uint32_t c = 0; c < countOf(kColumns); ++c) {
        if (!m.paymentColumns[c])
            continue;
        ++shownColumns;
        bool sortable = c != 0;
        PrLayoutNode header = prFormaTableHead(ui.handle(), head, {
            .key = c + 2,
            .label = kColumns[c],
            .align = PrFormaAlign(c == 2 ? PrFormaAlign_End : PrFormaAlign_Start),
            .sortable = sortable,
            .sort = m.paymentSort == c ? PrFormaSort(m.paymentOrder) : PrFormaSort(PrFormaSort_None),
        });
        if (sortable && prFormaActivated(ui.handle(), header)) {
            bool rising = m.paymentSort != c || m.paymentOrder != PrFormaSort_Ascending;
            m.paymentSort = c;
            m.paymentOrder = rising ? PrFormaSort_Ascending : PrFormaSort_Descending;
        }
    }
    prFormaTableHead(ui.handle(), head, {.key = 5});

    PrLayoutNode body = prFormaTableBody(ui.handle(), table);
    if (count == 0) {
        PrLayoutNode row = prFormaTableRow(ui.handle(), body, {});
        prFormaTableCell(ui.handle(), row, {.text = "No results.", .align = PrFormaAlign_Center, .span = shownColumns});
    }
    for (uint32_t k = first; k < last; ++k) {
        uint32_t i = kept[k];
        const Payment& payment = kPayments[i];
        bool on = selected(i);
        PrLayoutNode row = prFormaTableRow(ui.handle(), body, {.key = i + 1, .selectable = true, .selected = on});
        prFormaCheckbox(ui.handle(), prFormaTableCell(ui.handle(), row, {.key = 1}),
            {.value = &on, .name = format("Select {}", payment.email)});
        select(i, on);
        if (m.paymentColumns[0])
            prFormaTableCell(ui.handle(), row, {.key = 2, .text = refunded(i) ? "Refunded" : payment.status});
        if (m.paymentColumns[1])
            prFormaTableCell(ui.handle(), row, {.key = 3, .text = payment.email});
        if (m.paymentColumns[2]) {
            prFormaTableCell(ui.handle(), row, {
                .key = 4,
                .text = format("${}.{:02}", payment.cents / 100, payment.cents % 100),
                .align = PrFormaAlign_End,
                .numeric = true,
            });
        }
        PrLayoutNode actions = prFormaTableCell(ui.handle(), row, {.key = 5, .align = PrFormaAlign_End});
        PrLayoutNode trigger = prFormaButton(ui.handle(), actions,
            {.label = "Actions", .icon = PrIconKind_More, .iconOnly = true},
            {.variant = PrFormaButtonVariant_Ghost, .size = PrFormaSize_Small});
        PrLayoutNode menu = prFormaMenu(ui.handle(), trigger, {.name = "Actions", .align = PrFormaAlign_End});
        if (menu == kPrLayoutNodeNone)
            continue;
        prFormaMenuLabel(ui.handle(), menu, {.text = "Actions"});
        if (prFormaActivated(ui.handle(), prFormaMenuItem(ui.handle(), menu, {.key = 1, .label = "Copy payment ID"})))
            prAppDataWriteText(m.app, kPrAppDataSourceClipboard, payment.id);
        prFormaMenuSeparator(ui.handle(), menu, {});
        // Only a payment that went through can be refunded, once.
        bool paid = PrStringView(payment.status) == "Success" && !refunded(i);
        if (prFormaActivated(ui.handle(), prFormaMenuItem(ui.handle(), menu, {.key = 2, .label = "Refund", .disabled = !paid})))
            m.refunded |= 1u << i;
    }

    // The count of the selected payments that the filter keeps, and the buttons that turn the pages.
    UiElement foot = ui.div(parent).flexRow().itemsCenter().gap(8);
    uint32_t chosen = 0;
    for (uint32_t k = 0; k < count; ++k)
        chosen += selected(kept[k]) ? 1 : 0;
    prFormaText(ui.handle(), ui.div(foot).flex1(), {.text = format("{} of {} rows selected.", chosen, count), .muted = true});
    PrFormaButtonStyle small{.size = PrFormaSize_Small};
    if (prFormaActivated(ui.handle(),
            prFormaButton(ui.handle(), foot, {.key = 1, .label = "Previous", .disabled = m.paymentPage == 0}, small)))
        --m.paymentPage;
    if (prFormaActivated(ui.handle(),
            prFormaButton(ui.handle(), foot, {.key = 2, .label = "Next", .disabled = m.paymentPage + 1 >= pages}, small)))
        ++m.paymentPage;
}

} // namespace

// Copies `text` into `buffer` of `size` bytes, cut short to fit, and keeps it terminated.
void copyText(PrStringView text, char* buffer, size_t size) {
    size_t count = text.size < size - 1 ? text.size : size - 1;
    for (size_t i = 0; i < count; ++i)
        buffer[i] = text.data[i];
    buffer[count] = 0;
}

const PrTextureSource* createPicture() {
    PrTextureSourceDesc desc{
        .texture = prTextureDesc2d(PrGpuFormat_Rgba8, kPictureSize, PrTextureAlpha_None),
        .read = readPicture,
    };
    return prTextureSourceCreate(&desc);
}

void pageIcon(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Icon",
        "A glyph of the icon set, in the color of the text around it, which a label names or which decorates text.");
    UiElement grid = ui.div(section(ui, page, "The set")).flexRow().flexWrap().gap(8);
    for (uint32_t i = PrIconKind_None + 1; i < PrIconKind_Count; ++i) {
        UiElement cell = ui.div(grid, i).flexCol().itemsCenter().gap(6).w(96).py(10).rounded(6);
        prFormaIcon(ui.handle(), cell, {.icon = PrIconKind(i), .size = 20, .label = prIconName(PrIconKind(i))});
        prFormaText(ui.handle(), cell, {.text = prIconName(PrIconKind(i)), .role = PrFormaTextRole_Caption});
    }
    PrLayoutNode sizes = row(ui, section(ui, page, "Sizes and colors"));
    static const float kSizes[] = {12, 16, 20, 24, 32};
    for (uint32_t i = 0; i < countOf(kSizes); ++i)
        prFormaIcon(ui.handle(), sizes, {.key = i + 1, .icon = PrIconKind_Sparkles, .size = kSizes[i]});
    const PrFormaColors& c = prFormaTokensAt(ui.handle(), page)->colors;
    static const PrIconKind kToneIcons[] = {PrIconKind_Info, PrIconKind_Check, PrIconKind_Alert};
    const PrColor tones[] = {c.accent, c.success, c.danger};
    for (uint32_t i = 0; i < countOf(kToneIcons); ++i) {
        UiElement tinted = ui.div(sizes, i + 10).flex().textColor(tones[i]);
        prFormaIcon(ui.handle(), tinted.node(), {.icon = kToneIcons[i], .size = 24});
    }
}

void pageTokens(Model&, UiBuilder& ui, PrLayoutNode page) {
    const PrFormaTokens& t = *prFormaTokensAt(ui.handle(), page);
    heading(ui, page, "Tokens",
        "The colors and sizes that the theme resolves to, in the scheme and at the density chosen above, and the tonal "
            "ramps that the colors come from.");

    PrLayoutNode roles = section(ui, page, "Colors");
    struct NamedColor {
        const char* name;
        PrColor color;
    };
    const NamedColor kRoles[] = {
        {"canvas", t.colors.canvas},       {"surface", t.colors.surface},
        {"sunken", t.colors.sunken},       {"border", t.colors.border},
        {"borderStrong", t.colors.borderStrong}, {"text", t.colors.text},
        {"textMuted", t.colors.textMuted}, {"textDisabled", t.colors.textDisabled},
        {"accent", t.colors.accent},       {"accentHover", t.colors.accentHover},
        {"accentSoft", t.colors.accentSoft}, {"accentSoftText", t.colors.accentSoftText},
        {"danger", t.colors.danger},       {"success", t.colors.success},
        {"warning", t.colors.warning},     {"focusRing", t.colors.focusRing},
    };
    PrLayoutNode colors = row(ui, roles);
    for (const NamedColor& role : kRoles)
        swatch(ui, colors, role.color, role.name, t);

    PrLayoutNode ramps = section(ui, page, "Tonal ramps");
    struct NamedRamp {
        const char* name;
        const PrColor* steps;
    };
    const NamedRamp kRamps[] = {
        {"neutral", t.ramps.neutral}, {"accent", t.ramps.accent}, {"danger", t.ramps.danger},
        {"success", t.ramps.success}, {"warning", t.ramps.warning},
    };
    for (const NamedRamp& ramp : kRamps) {
        UiElement line = ui.div(ramps).flexRow().itemsCenter().gap(12);
        prFormaText(ui.handle(), ui.div(line).w(80).shrink0().node(),
            {.text = ramp.name, .role = PrFormaTextRole_Label});
        UiElement steps = ui.div(line).flex1().flexRow().h(32).rounded(t.sizes.radius).overflowHidden();
        for (uint32_t i = 0; i < kPrColorTonalDefaultCount; ++i)
            ui.div(steps).flex1().bg(ramp.steps[i]);
    }

    PrLayoutNode sizes = section(ui, page, "Sizes");
    struct NamedSize {
        const char* name;
        float value;
    };
    const NamedSize kSizes[] = {
        {"control", t.sizes.control}, {"controlSmall", t.sizes.controlSmall}, {"controlLarge", t.sizes.controlLarge},
        {"padding", t.sizes.padding}, {"gap", t.sizes.gap},                   {"textSize", t.sizes.textSize},
        {"textSmall", t.sizes.textSmall}, {"radius", t.sizes.radius},         {"radiusLarge", t.sizes.radiusLarge},
        {"check", t.sizes.check},
    };
    UiElement grid = ui.div(sizes).grid().gridCols(5).gap(8);
    for (const NamedSize& size : kSizes)
        prFormaText(ui.handle(), grid,
            {.text = format("{} {}", size.name, size.value), .role = PrFormaTextRole_Caption});
}

void pageText(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Text", "The roles that a view's text takes, each in its own size, weight and color.");
    PrLayoutNode roles = section(ui, page, "Roles");
    prFormaText(ui.handle(), roles, {.text = "Title of a view", .role = PrFormaTextRole_Title});
    prFormaText(ui.handle(), roles, {.text = "Heading of a section", .role = PrFormaTextRole_Heading});
    prFormaText(ui.handle(), roles, {.text = "Label of a control", .role = PrFormaTextRole_Label});
    prFormaText(ui.handle(), roles, {
        .text = "Body text reads at the density's size, and wraps at the width that its parent gives it. A paragraph "
            "of it sets the rhythm that the rest of a view follows.",
    });
    prFormaText(ui.handle(), roles, {.text = "A caption, for a hint or a footnote.", .role = PrFormaTextRole_Caption});
    prFormaText(ui.handle(), roles, {.text = "Body text, muted.", .muted = true});
}

void pageCard(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Card", "A group of content on the surface, flat or raised from the canvas.");
    UiElement cards = ui.div(page).flexRow().flexWrap().gap(16).itemsStart();
    struct NamedCard {
        const char* name;
        PrFormaCardElevation elevation;
    };
    const NamedCard kCards[] = {{"Flat", PrFormaCardElevation_Flat}, {"Raised", PrFormaCardElevation_Raised}};
    for (const NamedCard& c : kCards) {
        PrLayoutNode card = prFormaCard(ui.handle(), ui.div(cards).w(300).node(), {.elevation = c.elevation});
        prFormaText(ui.handle(), card, {.text = c.name, .role = PrFormaTextRole_Heading});
        prFormaText(ui.handle(), card, {.text = "A card holds a column of content with padding and gaps at the density."});
        UiElement actions = ui.div(card).flexRow().gap(8).justifyEnd();
        prFormaButton(ui.handle(), actions, {.label = "Cancel"}, {.variant = PrFormaButtonVariant_Ghost});
        prFormaButton(ui.handle(), actions, {.label = "Save"}, {.variant = PrFormaButtonVariant_Primary});
    }
}

void pageSeparator(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Separator", "A line between content, across a column or down a row.");
    PrLayoutNode card = section(ui, page, "Orientation");
    prFormaText(ui.handle(), card, {.text = "Above the line"});
    prFormaSeparator(ui.handle(), card, PrFormaOrientation_Horizontal);
    prFormaText(ui.handle(), card, {.text = "Below the line"});
    UiElement line = ui.div(card).flexRow().itemsCenter().gap(12).h(24);
    prFormaText(ui.handle(), line, {.text = "Blog"});
    prFormaSeparator(ui.handle(), line, PrFormaOrientation_Vertical);
    prFormaText(ui.handle(), line, {.text = "Docs"});
    prFormaSeparator(ui.handle(), line, PrFormaOrientation_Vertical);
    prFormaText(ui.handle(), line, {.text = "Source"});
}

void pageAccordion(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Accordion", "Sections whose headers show and hide their panels, one at a time or several.");
    struct Question {
        const char* title;
        const char* answer;
    };
    static const Question kQuestions[] = {
        {"Is it accessible?", "Each header is a button in a heading, which declares whether its section is open."},
        {"Is it styled?", "It takes the theme's tokens, so it matches the other widgets in each scheme and density."},
        {"Is it animated?", "Its panel fades in as it opens, as the floating widgets do."},
    };
    PrLayoutNode one = section(ui, page, "One at a time");
    PrLayoutNode faq = prFormaAccordion(ui.handle(), ui.div(one).maxW(560).w(uiFull()).node(),
        {.name = "Questions", .open = &m.question});
    for (uint32_t i = 0; i < countOf(kQuestions); ++i) {
        PrLayoutNode panel = prFormaAccordionItem(ui.handle(), faq, {.key = i + 1, .title = kQuestions[i].title});
        if (panel != kPrLayoutNodeNone)
            prFormaText(ui.handle(), panel, {.text = kQuestions[i].answer, .muted = true});
    }

    static const char* const kSections[] = {"Profile", "Security", "Billing"};
    PrLayoutNode several = section(ui, page, "Several");
    PrLayoutNode settings = prFormaAccordion(ui.handle(), ui.div(several).maxW(560).w(uiFull()).node(), {});
    for (uint32_t i = 0; i < countOf(kSections); ++i) {
        PrLayoutNode panel = prFormaAccordionItem(ui.handle(), settings,
            {.key = i + 1, .title = kSections[i], .open = &m.sections[i], .disabled = i == 2});
        if (panel != kPrLayoutNodeNone)
            prFormaText(ui.handle(), panel, {.text = format("The {} settings.", kSections[i]), .muted = true});
    }
}

void pageCollapsible(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Collapsible", "A section whose content its trigger shows and hides.");
    PrLayoutNode card = section(ui, page, "Export");
    UiElement column = ui.div(card).flexCol().gap(12).maxW(380);
    prFormaCheckbox(ui.handle(), column, {.value = &m.terms, .label = "Include attachments"});
    PrLayoutNode more = prFormaCollapsible(ui.handle(), column, {.open = &m.advanced, .label = "Advanced options"});
    if (more != kPrLayoutNodeNone) {
        prFormaSwitch(ui.handle(), more, {.key = 1, .value = &m.newsletter, .label = "Compress files"});
        prFormaSwitch(ui.handle(), more, {.key = 2, .value = &m.airplane, .label = "Encrypt archive"});
    }
    prFormaCollapsible(ui.handle(), column, {.key = 2, .label = "Unavailable", .disabled = true});
}

void pageScrollArea(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Scroll area",
        "Content that scrolls within a region of fixed size, which Tab reaches while its content overflows it.");
    PrLayoutNode samples = row(ui, section(ui, page, "Scroll areas"));
    UiElement tags =
        ui.div(samples).border(1).borderColor(prFormaTokensAt(ui.handle(), page)->colors.border).rounded(8);
    PrLayoutNode list = prFormaScrollArea(ui.handle(), tags, {.name = "Tags", .width = 200, .height = 280});
    UiElement column = ui.div(list).flexCol().p(16);
    prFormaText(ui.handle(), column, {.text = "Tags", .role = PrFormaTextRole_Label});
    for (uint32_t i = 0; i < 40; ++i) {
        prFormaSeparator(ui.handle(), ui.div(column).py(8).node(), PrFormaOrientation_Horizontal);
        prFormaText(ui.handle(), column, {.text = format("v1.2.0-beta.{}", 40 - i)});
    }

    static const char* const kArtists[] = {"Ornella Binni", "Tom Byrom", "Vladimir Malyavko", "Kate Lee", "Leo Park"};
    UiElement gallery =
        ui.div(samples).border(1).borderColor(prFormaTokensAt(ui.handle(), page)->colors.border).rounded(8);
    PrLayoutNode strip = prFormaScrollArea(ui.handle(), gallery,
        {.name = "Artworks", .axes = PrFormaScrollAxes_Horizontal, .width = 380, .height = 280});
    UiElement cards = ui.div(strip).flex().gap(16).p(16).wMax();
    for (uint32_t i = 0; i < countOf(kArtists); ++i) {
        UiElement figure = ui.div(cards).flexCol().gap(8).shrink0();
        float hue = float(i) / float(countOf(kArtists));
        ui.div(figure).w(150).h(200).rounded(6).bg(PrColor{0.35f + 0.4f * hue, 0.5f, 0.85f - 0.4f * hue, 1});
        prFormaText(ui.handle(), figure, {.text = format("Photo by {}", kArtists[i]), .role = PrFormaTextRole_Caption});
    }
}

void pageResizable(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Resizable",
        "Panes that divide a box, with a handle between each pair that the pointer drags, or the keys move.");
    PrColor border = prFormaTokensAt(ui.handle(), page)->colors.border;
    PrLayoutNode sides = ui.div(section(ui, page, "Side by side")).h(260).border(1).borderColor(border).rounded(10)
        .overflowHidden().node();
    // The second pane holds the stack, which names its own panes.
    static const PrStringView kSides[] = {"One", {}};
    PrLayoutNode row = prFormaResizable(ui.handle(), sides, {.count = 2, .sizes = m.sideSizes, .names = kSides});
    paneLabel(ui, prFormaResizablePane(ui.handle(), row, 0), "One");
    static const PrStringView kStack[] = {"Two", "Three"};
    PrLayoutNode stack = prFormaResizable(ui.handle(), prFormaResizablePane(ui.handle(), row, 1),
        {.count = 2, .sizes = m.stackSizes, .names = kStack, .vertical = true});
    paneLabel(ui, prFormaResizablePane(ui.handle(), stack, 0), "Two");
    paneLabel(ui, prFormaResizablePane(ui.handle(), stack, 1), "Three");

    PrLayoutNode grips = ui.div(section(ui, page, "With grips")).h(200).border(1).borderColor(border).rounded(10)
        .overflowHidden().node();
    static const PrStringView kNames[] = {"Sidebar", "Content", "Inspector"};
    PrLayoutNode three = prFormaResizable(ui.handle(), grips,
        {.key = 2, .count = 3, .sizes = m.gripSizes, .names = kNames, .grip = true});
    for (uint32_t i = 0; i < 3; ++i)
        paneLabel(ui, prFormaResizablePane(ui.handle(), three, i), kNames[i]);
}

void pageCarousel(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Carousel", "Slides shown one at a time, or a few, that the buttons, the arrows and a drag move along.");
    const PrFormaTokens& t = *prFormaTokensAt(ui.handle(), page);
    struct Sample {
        const char* title;
        PrFormaCarousel carousel;
        float width;
        float height;
    };
    PrFormaCarousel numbers{.key = 1, .count = 5, .index = &m.slides[0], .name = "Numbers", .dots = true};
    PrFormaCarousel tiles{.key = 2, .count = 8, .index = &m.slides[1], .perView = 3, .name = "Tiles", .loop = true};
    PrFormaCarousel stack{.key = 3, .count = 4, .index = &m.slides[2], .name = "Stack", .vertical = true};
    const Sample samples[] = {
        {"One at a time", numbers, 360, 200},
        {"Three at once, looping", tiles, 560, 140},
        {"Top to bottom", stack, 300, 160},
    };
    for (const Sample& sample : samples) {
        UiElement box = ui.div(section(ui, page, sample.title)).w(sample.width).maxW(uiFull());
        if (sample.carousel.vertical)
            box.h(sample.height * 1.6f);
        PrLayoutNode carousel = prFormaCarousel(ui.handle(), box.node(), sample.carousel);
        for (uint32_t i = 0; i < sample.carousel.count; ++i) {
            PrLayoutNode slide = prFormaCarouselSlide(ui.handle(), carousel, i);
            ui.div(slide).h(sample.height).m(4).flex().itemsCenter().justifyCenter().rounded(10).border(1)
                .borderColor(t.colors.border).bg(t.colors.surface).textSize(32).semibold().text(format("{}", i + 1));
        }
    }
}

void pageButton(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Button", "An action, in the look that says how much it matters, at each size.");
    static const char* const kVariantNames[] = {"Secondary", "Primary", "Ghost", "Danger"};
    PrLayoutNode variants = row(ui, section(ui, page, "Variants"));
    for (uint32_t v = 0; v < countOf(kVariantNames); ++v) {
        PrLayoutNode b = prFormaButton(ui.handle(), variants, {.label = kVariantNames[v]},
            {.variant = PrFormaButtonVariant(v)});
        if (prFormaActivated(ui.handle(), b))
            ++m.clicks;
    }
    prFormaText(ui.handle(), variants, {.text = format("Clicked {} times", m.clicks), .muted = true});

    PrLayoutNode sizes = row(ui, section(ui, page, "Sizes"));
    static const char* const kSizeNames[] = {"Regular", "Small", "Large"};
    for (uint32_t s = 0; s < countOf(kSizeNames); ++s) {
        prFormaButton(ui.handle(), sizes, {.label = kSizeNames[s]},
            {.variant = PrFormaButtonVariant_Primary, .size = PrFormaSize(s)});
    }

    PrLayoutNode icons = row(ui, section(ui, page, "With icons"));
    PrFormaButtonStyle primary{.variant = PrFormaButtonVariant_Primary};
    prFormaButton(ui.handle(), icons, {.label = "New file", .icon = PrIconKind_Plus}, primary);
    prFormaButton(ui.handle(), icons, {.label = "Download", .icon = PrIconKind_Download}, {});
    PrFormaButtonStyle danger{.variant = PrFormaButtonVariant_Danger};
    prFormaButton(ui.handle(), icons, {.label = "Delete", .icon = PrIconKind_Trash}, danger);
    static const PrIconKind kTools[] = {PrIconKind_Search, PrIconKind_Settings, PrIconKind_More};
    static const char* const kToolNames[] = {"Search", "Settings", "More"};
    for (uint32_t i = 0; i < countOf(kTools); ++i) {
        prFormaButton(ui.handle(), icons, {.key = i + 10, .label = kToolNames[i], .icon = kTools[i], .iconOnly = true},
            {.variant = PrFormaButtonVariant(i == 0 ? PrFormaButtonVariant_Secondary : PrFormaButtonVariant_Ghost)});
    }

    PrLayoutNode disabled = row(ui, section(ui, page, "Disabled"));
    for (uint32_t v = 0; v < countOf(kVariantNames); ++v) {
        prFormaButton(ui.handle(), disabled, {.label = kVariantNames[v], .disabled = true},
            {.variant = PrFormaButtonVariant(v)});
    }
}

void pageButtonGroup(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Button group",
        "Controls joined in a row or a column, which round only the group's ends and share the borders between them.");
    static const char* const kActions[] = {"Archive", "Report", "Snooze"};
    PrLayoutNode toolbar = row(ui, section(ui, page, "Toolbar"));
    PrLayoutNode back = prFormaButtonGroup(ui.handle(), toolbar, {.name = "Navigation"});
    prFormaButton(ui.handle(), back, {.label = "Back", .icon = PrIconKind_ArrowLeft, .iconOnly = true}, {});
    PrLayoutNode actions = prFormaButtonGroup(ui.handle(), toolbar, {.key = 1, .name = "Message"});
    for (uint32_t i = 0; i < countOf(kActions); ++i) {
        PrLayoutNode action = prFormaButton(ui.handle(), actions, {.key = i + 1, .label = kActions[i]}, {});
        if (prFormaActivated(ui.handle(), action))
            m.ran = kActions[i];
    }

    static const char* const kMerges[] = {"Create a merge commit", "Squash and merge", "Rebase and merge"};
    PrLayoutNode split = row(ui, section(ui, page, "Split button"));
    PrLayoutNode merge = prFormaButtonGroup(ui.handle(), split, {.name = "Merge"});
    if (prFormaActivated(ui.handle(), prFormaButton(ui.handle(), merge, {.label = "Merge"}, {})))
        m.ran = kMerges[0];
    PrLayoutNode more = prFormaButton(ui.handle(), merge,
        {.key = 1, .label = "Merge options", .icon = PrIconKind_ChevronDown, .iconOnly = true}, {});
    if (PrLayoutNode menu = prFormaMenu(ui.handle(), more, {.name = "Merge options", .align = PrFormaAlign_End});
            menu != kPrLayoutNodeNone) {
        for (uint32_t i = 0; i < countOf(kMerges); ++i) {
            PrLayoutNode item = prFormaMenuItem(ui.handle(), menu, {.key = i + 1, .label = kMerges[i]});
            if (prFormaActivated(ui.handle(), item))
                m.ran = kMerges[i];
        }
    }
    prFormaText(ui.handle(), split, {.text = format("Ran: {}", m.ran != nullptr ? m.ran : "nothing"), .muted = true});

    PrLayoutNode field = row(ui, section(ui, page, "With a field"));
    PrLayoutNode clone = prFormaButtonGroup(ui.handle(), field, {.name = "Clone"});
    PrFormaTextChange change{};
    prFormaTextField(ui.handle(), clone, {.text = m.repository, .placeholder = "owner/repository", .name = "Repository"},
        &change);
    if (change.changed)
        copyText(change.text, m.repository, sizeof(m.repository));
    if (prFormaActivated(ui.handle(), prFormaButton(ui.handle(), clone, {.key = 1, .label = "Clone"}, {})))
        m.ran = "Clone";

    PrLayoutNode column = row(ui, section(ui, page, "Vertical"));
    PrLayoutNode zoom = prFormaButtonGroup(ui.handle(), column,
        {.name = "Zoom", .orientation = PrFormaOrientation_Vertical});
    PrLayoutNode in = prFormaButton(ui.handle(), zoom, {.label = "Zoom in", .icon = PrIconKind_Plus, .iconOnly = true}, {});
    PrLayoutNode out = prFormaButton(ui.handle(), zoom,
        {.key = 1, .label = "Zoom out", .icon = PrIconKind_Minus, .iconOnly = true}, {});
    if (prFormaActivated(ui.handle(), in))
        m.zoom += 10;
    if (prFormaActivated(ui.handle(), out) && m.zoom > 10)
        m.zoom -= 10;
    prFormaText(ui.handle(), column, {.text = format("{}%", m.zoom), .muted = true});
}

void pageToggle(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Toggle", "A button that stays pressed, plain or outlined.");
    PrLayoutNode samples = row(ui, section(ui, page, "Formatting"));
    prFormaToggle(ui.handle(), samples, {.pressed = &m.bold, .label = "Bold"}, {});
    prFormaToggle(ui.handle(), samples, {.pressed = &m.italic, .label = "Italic"}, {.outline = true});
    prFormaToggle(ui.handle(), samples, {.pressed = &m.muted, .label = "Mute"}, {.size = PrFormaSize_Small});
    PrLayoutNode icons = row(ui, section(ui, page, "With icons"));
    prFormaToggle(ui.handle(), icons, {.pressed = &m.starred, .label = "Star", .icon = PrIconKind_Star}, {.outline = true});
    prFormaToggle(ui.handle(), icons,
        {.pressed = &m.locked, .label = "Lock", .icon = PrIconKind_Lock, .iconOnly = true}, {.outline = true});
    prFormaToggle(ui.handle(), icons,
        {.pressed = &m.hidden, .label = "Hide", .icon = PrIconKind_EyeOff, .iconOnly = true}, {});
}

void pageToggleGroup(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Toggle group",
        "A row of toggles, one stop of Tab, whose arrows move focus and whose items the caller presses: several or one.");
    static const char* const kStyles[] = {"Bold", "Italic", "Underline"};
    PrLayoutNode several = row(ui, section(ui, page, "Several"));
    PrLayoutNode styles = prFormaToggleGroup(ui.handle(), several, {.name = "Style"});
    for (uint32_t i = 0; i < countOf(kStyles); ++i) {
        PrLayoutNode item = prFormaToggleItem(ui.handle(), styles, {.label = kStyles[i], .pressed = m.styles[i]});
        if (prFormaActivated(ui.handle(), item))
            m.styles[i] = !m.styles[i];
    }
    static const char* const kAligns[] = {"Left", "Center", "Right", "Justify"};
    PrLayoutNode one = row(ui, section(ui, page, "One"));
    PrLayoutNode aligns = prFormaToggleGroup(ui.handle(), one, {.name = "Alignment"});
    for (uint32_t i = 0; i < countOf(kAligns); ++i) {
        PrLayoutNode item = prFormaToggleItem(ui.handle(), aligns, {.label = kAligns[i], .pressed = m.alignment == i});
        if (prFormaActivated(ui.handle(), item))
            m.alignment = i;
    }
}

void pageField(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Field",
        "A control with its label, which names it and focuses it when clicked, a description, and what is wrong.");
    PrLayoutNode form = section(ui, page, "Account");
    UiElement column = ui.div(form).flexCol().gap(16).maxW(380);
    PrLayoutNode user = prFormaField(ui.handle(), column,
        {.label = "Username", .description = "Letters and numbers, 3 or more.", .required = true});
    PrFormaTextChange change{};
    prFormaTextField(ui.handle(), user, {.text = m.username}, &change);
    if (change.changed)
        copyText(change.text, m.username, sizeof(m.username));
    PrStringView email = m.email;
    bool invalid = email.size > 0 && !prStringContains(email, "@");
    PrLayoutNode mail = prFormaField(ui.handle(), column,
        {.label = "Email", .error = invalid ? PrStringView("An email address has an @.") : PrStringView()});
    prFormaTextField(ui.handle(), mail, {.text = email}, &change);
    if (change.changed)
        copyText(change.text, m.email, sizeof(m.email));
    PrLayoutNode volume = prFormaField(ui.handle(), column, {.label = "Volume"});
    prFormaSlider(ui.handle(), volume, {.value = &m.volume, .min = 0, .max = 100, .step = 1});
    PrLayoutNode terms = prFormaField(ui.handle(), column, {.description = "You can read them at any time."});
    prFormaCheckbox(ui.handle(), terms, {.value = &m.accepted, .label = "I accept the terms"});
}

void pageTextField(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Text field", "A line of text that the user edits, with a placeholder while it is empty.");
    PrLayoutNode form = section(ui, page, "Fields");
    UiElement column = ui.div(form).flexCol().gap(12).maxW(360);
    PrLayoutNode name = prFormaField(ui.handle(), column, {.label = "Name"});
    PrFormaTextChange change{};
    prFormaTextField(ui.handle(), name, {.text = m.name, .placeholder = "Ada Lovelace"}, &change);
    if (change.changed)
        copyText(change.text, m.name, sizeof(m.name));
    PrStringView email = m.email;
    bool invalid = email.size > 0 && !prStringContains(email, "@");
    PrLayoutNode emailField = prFormaField(ui.handle(), column,
        {.label = "Email", .error = invalid ? "An email address has an @." : PrStringView{}});
    prFormaTextField(ui.handle(), emailField,
        {.text = email, .placeholder = "you@example.com", .kind = PrAppTextInputKind_Email}, &change);
    if (change.changed)
        copyText(change.text, m.email, sizeof(m.email));

    PrLayoutNode sizes = section(ui, page, "Sizes");
    column = ui.div(sizes).flexCol().gap(12).maxW(360);
    prFormaTextField(ui.handle(), column, {.placeholder = "Small", .size = PrFormaSize_Small}, nullptr);
    prFormaTextField(ui.handle(), column, {.placeholder = "Regular"}, nullptr);
    prFormaTextField(ui.handle(), column, {.placeholder = "Large", .size = PrFormaSize_Large}, nullptr);
    prFormaTextField(ui.handle(), column, {.text = "Disabled", .name = "Disabled", .disabled = true}, nullptr);
}

void pageTextArea(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Text area", "Lines of text that the user edits, which grow with the text.");
    PrLayoutNode form = section(ui, page, "Profile");
    UiElement column = ui.div(form).flexCol().gap(12).maxW(480);
    PrLayoutNode bio = prFormaField(ui.handle(), column, {.label = "Bio", .description = "A few lines about you."});
    PrFormaTextChange change{};
    prFormaTextArea(ui.handle(), bio, {.text = m.bio, .placeholder = "I build..."}, &change);
    if (change.changed)
        copyText(change.text, m.bio, sizeof(m.bio));
    prFormaTextArea(ui.handle(), column, {.text = "Disabled", .name = "Disabled", .rows = 2, .disabled = true}, nullptr);
}

void pageInputGroup(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Input group",
        "A text field or a text area with icons, text and buttons in its frame, which a press on any of them focuses.");
    UiElement column = ui.div(section(ui, page, "Addons")).flexCol().gap(16).maxW(420);
    PrFormaTextChange change{};

    PrLayoutNode search = prFormaInputGroup(ui.handle(), column, {});
    prFormaIcon(ui.handle(), prFormaInputAddon(ui.handle(), search, {.side = PrFormaSide_Start}),
        {.icon = PrIconKind_Search});
    prFormaTextField(ui.handle(), search, {.key = 1, .text = m.lookup, .placeholder = "Search..."}, &change);
    if (change.changed)
        copyText(change.text, m.lookup, sizeof(m.lookup));
    PrLayoutNode results = prFormaInputAddon(ui.handle(), search, {.key = 2, .side = PrFormaSide_End});
    prUiBuilderText(ui.handle(), results, format("{} results", m.lookup[0] != 0 ? 3 : 12));

    PrLayoutNode site = prFormaField(ui.handle(), column, {.label = "Website"});
    PrLayoutNode url = prFormaInputGroup(ui.handle(), site, {});
    prUiBuilderText(ui.handle(), prFormaInputAddon(ui.handle(), url, {.side = PrFormaSide_Start}), "https://");
    prFormaTextField(ui.handle(), url, {.key = 1, .text = m.website}, &change);
    if (change.changed)
        copyText(change.text, m.website, sizeof(m.website));
    prUiBuilderText(ui.handle(), prFormaInputAddon(ui.handle(), url, {.key = 2, .side = PrFormaSide_End}), ".com");

    PrLayoutNode link = prFormaInputGroup(ui.handle(), column, {});
    prFormaTextField(ui.handle(), link, {.text = "https://example.com/invite/3u1reuv4", .name = "Invite link"}, nullptr);
    PrLayoutNode copy = prFormaInputAddon(ui.handle(), link, {.key = 1, .side = PrFormaSide_End});
    PrFormaButtonStyle ghost{.variant = PrFormaButtonVariant_Ghost, .size = PrFormaSize_Small};
    if (prFormaActivated(ui.handle(),
            prFormaButton(ui.handle(), copy, {.label = "Copy", .icon = PrIconKind_Copy, .iconOnly = true}, ghost)))
        m.ran = "Copy";

    PrLayoutNode message = prFormaInputGroup(ui.handle(), column, {});
    prFormaTextArea(ui.handle(), message, {.text = m.prompt, .placeholder = "Ask, search or chat...", .rows = 2}, &change);
    if (change.changed)
        copyText(change.text, m.prompt, sizeof(m.prompt));
    PrLayoutNode tools = prFormaInputAddon(ui.handle(), message, {.key = 1, .side = PrFormaSide_Bottom});
    prFormaButton(ui.handle(), tools, {.label = "Attach", .icon = PrIconKind_Plus, .iconOnly = true}, ghost);
    PrFormaButtonStyle send{.variant = PrFormaButtonVariant_Primary, .size = PrFormaSize_Small};
    PrLayoutNode sent = prFormaButton(ui.handle(), ui.div(tools).msAuto(),
        {.label = "Send", .icon = PrIconKind_ArrowRight, .iconOnly = true}, send);
    if (prFormaActivated(ui.handle(), sent))
        m.ran = "Send";

    UiElement states = ui.div(section(ui, page, "States")).flexCol().gap(16).maxW(420);
    PrLayoutNode wrong = prFormaInputGroup(ui.handle(), states, {.invalid = true});
    prFormaIcon(ui.handle(), prFormaInputAddon(ui.handle(), wrong, {.side = PrFormaSide_Start}),
        {.icon = PrIconKind_Mail});
    prFormaTextField(ui.handle(), wrong, {.key = 1, .text = "not an address", .name = "Email"}, nullptr);
    PrLayoutNode off = prFormaInputGroup(ui.handle(), states, {.disabled = true});
    prFormaIcon(ui.handle(), prFormaInputAddon(ui.handle(), off, {.side = PrFormaSide_Start}),
        {.icon = PrIconKind_Search});
    prFormaTextField(ui.handle(), off, {.key = 1, .placeholder = "Disabled"}, nullptr);
}

void pageNumberField(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Number field", "A number that the user types, or steps by its buttons and the arrow keys.");
    UiElement column = ui.div(section(ui, page, "Numbers")).flexCol().gap(16).maxW(240);
    PrLayoutNode quantity = prFormaField(ui.handle(), column, {.label = "Quantity", .description = "From 0 to 99."});
    prFormaNumberField(ui.handle(), quantity, {.value = &m.quantity, .min = 0, .max = 99});
    PrLayoutNode price = prFormaField(ui.handle(), column, {.label = "Price", .description = "Steps by 0.25."});
    prFormaNumberField(ui.handle(), price, {
        .key = 1,
        .value = &m.price,
        .min = 0,
        .max = 10000,
        .step = 0.25,
        .fractionDigits = 2,
    });
    PrLayoutNode discount = prFormaField(ui.handle(), column, {.label = "Discount", .description = "A percent."});
    prFormaNumberField(ui.handle(), discount, {
        .key = 2,
        .value = &m.discount,
        .min = 0,
        .max = 1,
        .step = 0.05,
        .percent = true,
    });
    PrLayoutNode locked = prFormaField(ui.handle(), column, {.label = "Seats"});
    prFormaNumberField(ui.handle(), locked, {.key = 3, .value = &m.quantity, .disabled = true});
    prFormaText(ui.handle(), column, {
        .text = format("Quantity {}, price {}, discount {}", m.quantity, m.price, m.discount),
        .muted = true,
    });
}

void pageCodeField(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Code field", "A box for each character of a short code, as one sent to the user to sign in.");
    PrLayoutNode fields = ui.div(section(ui, page, "Codes")).flexCol().gap(20).node();
    struct Sample {
        const char* label;
        const char* description;
        PrFormaCodeField code;
    };
    const Sample samples[] = {
        {"Verification code", "Enter the 6 digits sent to your phone.", {.name = "Verification code"}},
        {"Grouped", "Two groups of three.", {.key = 2, .group = 3}},
        {"Letters", "A code of letters and digits.", {.key = 3, .length = 8, .group = 4, .letters = true}},
        {"Invalid", "The code is wrong.", {.key = 4, .length = 4, .invalid = true}},
        {"Disabled", "", {.key = 5, .length = 4, .disabled = true}},
    };
    for (uint32_t i = 0; i < countOf(samples); ++i) {
        PrFormaField field{.key = i + 1, .label = samples[i].label, .description = samples[i].description};
        PrLayoutNode place = prFormaField(ui.handle(), fields, field);
        PrFormaCodeField code = samples[i].code;
        code.text = m.codes[i];
        PrFormaTextChange change{};
        prFormaCodeField(ui.handle(), place, code, &change);
        if (change.changed)
            copyText(change.text, m.codes[i], sizeof(m.codes[i]));
    }
}

void pageCheckbox(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Checkbox", "A flag that a row of a box and its label shows and flips.");
    PrLayoutNode flags = section(ui, page, "Flags");
    prFormaCheckbox(ui.handle(), flags, {.value = &m.terms, .label = "I accept the terms"});
    prFormaCheckbox(ui.handle(), flags, {.value = &m.newsletter, .label = "Send me the newsletter"});
    bool locked = true;
    prFormaCheckbox(ui.handle(), flags, {.value = &locked, .label = "Disabled while checked", .disabled = true});
}

void pageSwitch(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Switch", "A setting that turns on or off at once, its knob sliding along its track.");
    PrLayoutNode settings = section(ui, page, "Settings");
    prFormaSwitch(ui.handle(), settings, {.value = &m.notifications, .label = "Notifications"});
    prFormaSwitch(ui.handle(), settings, {.value = &m.airplane, .label = "Airplane mode"});
    bool locked = false;
    prFormaSwitch(ui.handle(), settings, {.value = &locked, .label = "Disabled", .disabled = true});
}

void pageRadioGroup(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Radio group", "One choice of several, each shown with its label.");
    static const char* const kPlans[] = {"Free", "Team", "Enterprise"};
    PrLayoutNode plans = section(ui, page, "Plan");
    PrLayoutNode group = prFormaRadioGroup(ui.handle(), plans, {.name = "Plan"});
    for (uint32_t i = 0; i < countOf(kPlans); ++i) {
        PrLayoutNode radio = prFormaRadio(ui.handle(), group, {.label = kPlans[i], .selected = m.plan == i});
        if (prFormaActivated(ui.handle(), radio))
            m.plan = i;
    }
    PrLayoutNode disabled = section(ui, page, "Disabled");
    group = prFormaRadioGroup(ui.handle(), disabled, {.name = "Plan", .disabled = true});
    for (uint32_t i = 0; i < countOf(kPlans); ++i)
        prFormaRadio(ui.handle(), group, {.label = kPlans[i], .selected = i == 0});
}

void pageSegmented(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Segmented control", "One choice of a few, as segments in a well, at each size.");
    static const char* const kViews[] = {"Day", "Week", "Month", "Year"};
    static const char* const kAligns[] = {"Left", "Center", "Right"};
    struct NamedFormaSize {
        const char* name;
        PrFormaSize size;
    };
    const NamedFormaSize kSizes[] =
        {{"Regular", PrFormaSize_Regular}, {"Small", PrFormaSize_Small}, {"Large", PrFormaSize_Large}};
    for (const NamedFormaSize& size : kSizes) {
        PrLayoutNode samples = row(ui, section(ui, page, size.name));
        PrLayoutNode views = prFormaSegmented(ui.handle(), samples, {.name = "View", .size = size.size});
        for (uint32_t i = 0; i < countOf(kViews); ++i) {
            if (prFormaActivated(ui.handle(), prFormaSegment(ui.handle(), views, {.label = kViews[i], .selected = m.view == i})))
                m.view = i;
        }
        PrLayoutNode aligns = prFormaSegmented(ui.handle(), samples, {.name = "Alignment", .size = size.size});
        for (uint32_t i = 0; i < countOf(kAligns); ++i) {
            if (prFormaActivated(ui.handle(),
                    prFormaSegment(ui.handle(), aligns, {.label = kAligns[i], .selected = m.align == i})))
                m.align = i;
        }
    }
}

void pageSelect(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Select",
        "The chosen one of a list of options, whose list opens below it at the chosen option, by a click or the arrows.");
    static const char* const kFruits[] = {"Apple", "Banana", "Blueberry", "Cherry", "Grapes", "Pineapple"};
    static const char* const kZones[] = {
        "Pacific Time", "Mountain Time", "Central Time", "Eastern Time", "Greenwich Mean Time",
        "Central European Time", "Eastern European Time", "India Standard Time", "China Standard Time",
        "Japan Standard Time", "Australian Eastern Time", "New Zealand Time",
    };
    PrLayoutNode form = section(ui, page, "Fields");
    UiElement column = ui.div(form).flexCol().gap(16).maxW(320);
    PrLayoutNode fruitField = prFormaField(ui.handle(), column, {.label = "Fruit", .description = "Picked fresh daily."});
    PrLayoutNode fruits = prFormaSelect(ui.handle(), fruitField,
        {.value = m.fruit > 0 ? PrStringView(kFruits[m.fruit - 1]) : PrStringView{}, .placeholder = "Choose a fruit"});
    if (fruits != kPrLayoutNodeNone) {
        for (uint32_t i = 0; i < countOf(kFruits); ++i) {
            PrLayoutNode option = prFormaSelectOption(ui.handle(), fruits,
                {.key = i + 1, .label = kFruits[i], .selected = m.fruit == i + 1, .disabled = i == 2});
            if (prFormaActivated(ui.handle(), option))
                m.fruit = i + 1;
        }
    }
    PrLayoutNode zoneField = prFormaField(ui.handle(), column, {.label = "Time zone"});
    PrLayoutNode zones = prFormaSelect(ui.handle(), zoneField, {.value = kZones[m.timezone]});
    if (zones != kPrLayoutNodeNone) {
        for (uint32_t i = 0; i < countOf(kZones); ++i) {
            PrLayoutNode option =
                prFormaSelectOption(ui.handle(), zones, {.key = i + 1, .label = kZones[i], .selected = m.timezone == i});
            if (prFormaActivated(ui.handle(), option))
                m.timezone = i;
        }
    }

    PrLayoutNode sizes = section(ui, page, "Sizes");
    column = ui.div(sizes).flexCol().gap(12).maxW(320);
    prFormaSelect(ui.handle(), column, {.placeholder = "Small", .name = "Small", .size = PrFormaSize_Small});
    prFormaSelect(ui.handle(), column, {.placeholder = "Regular", .name = "Regular"});
    prFormaSelect(ui.handle(), column, {.placeholder = "Large", .name = "Large", .size = PrFormaSize_Large});
    prFormaSelect(ui.handle(), column, {.value = "Disabled", .name = "Disabled", .disabled = true});
}

void pageCombobox(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Combobox",
        "A text field that suggests options for what is typed, in a list below it, while focus stays in the field.");
    static const char* const kLanguages[] = {
        "C", "C++", "C#", "Clojure", "Dart", "Elixir", "Erlang", "F#", "Go", "Haskell", "Java", "JavaScript", "Julia",
        "Kotlin", "Lua", "OCaml", "Perl", "PHP", "Python", "R", "Ruby", "Rust", "Scala", "Swift", "TypeScript", "Zig",
    };
    static const char* const kFrameworks[] = {
        "Angular", "Astro", "Next.js", "Nuxt", "React", "Remix", "SolidStart", "Svelte", "SvelteKit", "Vue",
    };
    PrLayoutNode form = section(ui, page, "Fields");
    UiElement column = ui.div(form).flexCol().gap(16).maxW(320);
    PrLayoutNode languageField =
        prFormaField(ui.handle(), column, {.label = "Language", .description = "Type to narrow the list."});
    suggest(ui, languageField, {.placeholder = "Search languages"}, m.language, sizeof(m.language), kLanguages,
        countOf(kLanguages));
    PrLayoutNode frameworkField = prFormaField(ui.handle(), column, {.label = "Framework"});
    suggest(ui, frameworkField, {}, m.framework, sizeof(m.framework), kFrameworks, countOf(kFrameworks));

    PrLayoutNode sizes = section(ui, page, "Sizes");
    column = ui.div(sizes).flexCol().gap(12).maxW(320);
    static const PrFormaSize kSizes[] = {PrFormaSize_Small, PrFormaSize_Regular, PrFormaSize_Large};
    static const char* const kSizeNames[] = {"Small", "Regular", "Large"};
    for (uint32_t i = 0; i < countOf(kSizes); ++i) {
        PrFormaCombobox sized{.key = i + 1, .placeholder = kSizeNames[i], .name = kSizeNames[i], .size = kSizes[i]};
        suggest(ui, column, sized, m.sized[i], sizeof(m.sized[i]), kFrameworks, countOf(kFrameworks));
    }
    prFormaCombobox(ui.handle(), column, {.text = "Disabled", .name = "Disabled", .disabled = true}, nullptr);
}

void pageCalendar(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Calendar",
        "A month of days to choose one from, whose weeks and names follow the locale, and which the keys move through.");
    PrLayoutNode samples = row(ui, section(ui, page, "Calendars"));
    PrColor border = prFormaTokensAt(ui.handle(), page)->colors.border;
    PrLayoutNode card = ui.div(samples).p(12).rounded(10).border(1).borderColor(border).node();
    prFormaCalendar(ui.handle(), card, {.day = &m.due, .today = m.today, .name = "Due"});
    PrLayoutNode off = ui.div(samples).p(12).rounded(10).border(1).borderColor(border).node();
    int64_t fixed = m.due;
    prFormaCalendar(ui.handle(), off, {
        .key = 2,
        .day = &fixed,
        .today = m.today,
        .name = "Disabled",
        .disabled = true,
    });
}

void pageDatePicker(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Date picker", "A control that shows a day, written in the locale, and opens a calendar to choose it.");
    PrLayoutNode fields = ui.div(section(ui, page, "Fields")).flexCol().gap(16).w(320).node();
    PrLayoutNode due = prFormaField(ui.handle(), fields, {.label = "Due"});
    prFormaDatePicker(ui.handle(), due, {.day = &m.due, .today = m.today});
    PrLayoutNode start = prFormaField(ui.handle(), fields, {.label = "Start", .description = "When the work begins."});
    prFormaDatePicker(ui.handle(), start, {.day = &m.start, .today = m.today, .placeholder = "Pick a date"});
    PrLayoutNode off = prFormaField(ui.handle(), fields, {.label = "Disabled"});
    int64_t fixed = m.due;
    prFormaDatePicker(ui.handle(), off, {.day = &fixed, .today = m.today, .disabled = true});
}

void pageCommand(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Command", "A search over commands, which the keys move through and run while focus stays in it.");
    PrLayoutNode inline_ = section(ui, page, "Menu");
    PrLayoutNode menu = ui.div(inline_).w(448).maxW(uiFull()).node();
    PrFormaTextChange change{};
    PrFormaCommand command{.text = m.command, .placeholder = "Type a command or search…", .name = "Commands"};
    PrLayoutNode list = prFormaCommand(ui.handle(), menu, command, &change);
    if (change.changed)
        copyText(change.text, m.command, sizeof(m.command));
    commands(ui, list, m.command, m.ran);

    static const char* const kBranches[] = {"main", "topic/search", "release/1.x"};
    PrLayoutNode places = row(ui, section(ui, page, "From a button"));
    PrLayoutNode place = prFormaButton(ui.handle(), places, {.label = kBranches[m.branch], .icon = PrIconKind_Branch}, {});
    PrLayoutNode choices = prFormaCommandPopover(ui.handle(), place,
        {.open = &m.branches, .command = {.text = m.branchText, .placeholder = "Find a branch", .name = "Branches"}}, &change);
    if (change.changed)
        copyText(change.text, m.branchText, sizeof(m.branchText));
    for (uint32_t i = 0; i < countOf(kBranches) && choices != kPrLayoutNodeNone; ++i) {
        if (!prAsciiContainsFold(kBranches[i], m.branchText))
            continue;
        // A branch says how far it is ahead of what it tracks, and a dot marks the one with uncommitted changes.
        static const char* const kAhead[] = {"", "2", ""};
        static const char* const kSays[] = {"", "2 commits ahead", "Uncommitted changes"};
        PrLayoutNode item = prFormaCommandItem(ui.handle(), choices, {
            .key = i + 1,
            .label = kBranches[i],
            .detail = i == m.branch ? "Current" : "",
            .dot = i == 2,
            .badge = kAhead[i],
            .description = kSays[i],
            .icon = PrIconKind_Branch,
        });
        if (prFormaActivated(ui.handle(), item))
            m.branch = i;
    }
    if (!m.branches)
        m.branchText[0] = 0;

    PrLayoutNode palette = row(ui, section(ui, page, "Palette"));
    PrLayoutNode opener = prFormaButton(ui.handle(), palette, {.label = "Open palette", .icon = PrIconKind_Search}, {});
    bool opens = prUiKeyPressed(ui.ui(), page, 'K', kPrAppPrimaryModifier);
    if (prFormaActivated(ui.handle(), opener) || opens) {
        m.palette = true;
        m.paletteText[0] = 0;
    }
    prFormaText(ui.handle(), palette, {.text = "or press \u2318K", .muted = true});
    if (m.ran != nullptr)
        prFormaText(ui.handle(), page, {.text = format("Ran {}", m.ran), .muted = true});
    command = {.text = m.paletteText, .placeholder = "Type a command or search…", .name = "Command palette"};
    list = prFormaCommandDialog(ui.handle(), page, {.open = &m.palette, .command = command}, &change);
    if (list == kPrLayoutNodeNone)
        return;
    if (change.changed)
        copyText(change.text, m.paletteText, sizeof(m.paletteText));
    commands(ui, list, m.paletteText, m.ran);
}

void pageSlider(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Slider", "A number in a range, which the pointer drags and the arrow keys step.");
    PrLayoutNode card = section(ui, page, "Settings");
    UiElement column = ui.div(card).flexCol().gap(16).maxW(380);
    UiElement volume = ui.div(column).flexCol().gap(6);
    prFormaText(ui.handle(), volume, {.text = format("Volume {}", uint32_t(m.volume)), .role = PrFormaTextRole_Label});
    prFormaSlider(ui.handle(), volume, {.value = &m.volume, .min = 0, .max = 100, .label = "Volume"});
    UiElement heat = ui.div(column).flexCol().gap(6);
    prFormaText(ui.handle(), heat, {.text = format("Temperature {} °C", m.temperature), .role = PrFormaTextRole_Label});
    prFormaSlider(ui.handle(), heat, {.value = &m.temperature, .min = 16, .max = 28, .step = 0.5f, .label = "Temperature"});
    float locked = 30;
    prFormaSlider(ui.handle(), column, {.value = &locked, .min = 0, .max = 100, .label = "Disabled", .disabled = true});
}

void pageTabs(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Tabs", "A row of tabs, each of which shows its panel, which the arrows along the row select.");
    static const char* const kTabs[] = {"Account", "Password", "Notifications", "Billing"};
    PrLayoutNode card = prFormaCard(ui.handle(), page, {});
    PrLayoutNode list = prFormaTabList(ui.handle(), card, {.name = "Settings"});
    for (uint32_t i = 0; i < countOf(kTabs); ++i) {
        PrLayoutNode tab = prFormaTab(ui.handle(), list, {.label = kTabs[i], .selected = m.tab == i, .disabled = i == 3});
        if (prFormaActivated(ui.handle(), tab))
            m.tab = i;
    }
    PrLayoutNode panel = prFormaTabPanel(ui.handle(), card, {.name = kTabs[m.tab]});
    prFormaText(ui.handle(), panel, {.text = kTabs[m.tab], .role = PrFormaTextRole_Heading});
    prFormaText(ui.handle(), panel, {
        .text = format("The settings of {}, which this panel holds.", kTabs[m.tab]),
        .muted = true,
    });
}

void pageBreadcrumb(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Breadcrumb", "The path to the current page, each step of which leads back to its page.");
    static const char* const kPath[] = {"Home", "Documents", "Projects", "Forma", "Widgets"};
    PrLayoutNode card = section(ui, page, "Path");
    PrLayoutNode crumb = prFormaBreadcrumb(ui.handle(), card, {});
    for (uint32_t i = 0; i <= m.folder; ++i) {
        if (i > 0)
            prFormaBreadcrumbSeparator(ui.handle(), crumb, {.key = 100 + i});
        PrLayoutNode step =
            prFormaBreadcrumbItem(ui.handle(), crumb, {.key = i + 1, .label = kPath[i], .current = i == m.folder});
        if (prFormaActivated(ui.handle(), step))
            m.folder = i;
    }
    PrLayoutNode deeper = row(ui, card);
    if (m.folder + 1 < countOf(kPath)) {
        PrLayoutNode open = prFormaButton(ui.handle(), deeper, {.label = format("Open {}", kPath[m.folder + 1])},
            {.size = PrFormaSize_Small});
        if (prFormaActivated(ui.handle(), open))
            ++m.folder;
    }
}

void pageNavigationMenu(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Navigation menu",
        "A site's main places, as links, and as triggers whose panels of more places open as the pointer rests on them.");
    PrLayoutNode samples = section(ui, page, "Navigation");
    PrLayoutNode nav = prFormaNavigationMenu(ui.handle(), samples, {.name = "Main"});
    PrFormaNavigationLink home{.key = 1, .label = "Home", .current = m.place == 0};
    if (prFormaActivated(ui.handle(), prFormaNavigationLink(ui.handle(), nav, home)))
        m.place = 0;
    struct Place {
        const char* title;
        const char* description;
    };
    static const Place kStart[] = {
        {"Introduction", "Components built on lib/ui, styled by a forma."},
        {"Installation", "How to add forma to a program."},
        {"Theming", "Hues, density and color schemes."},
    };
    static const Place kParts[] = {
        {"Alert dialog", "A modal dialog that asks for a decision."},
        {"Hover card", "More about what the pointer rests on."},
        {"Progress", "How far a task has come."},
        {"Tabs", "Panels of content, one shown at a time."},
    };
    struct Group {
        const char* label;
        const Place* places;
        uint32_t count;
        float width;
    };
    const Group groups[] = {
        {"Getting started", kStart, countOf(kStart), 320},
        {"Components", kParts, countOf(kParts), 400},
    };
    uint32_t place = 1;
    for (uint32_t g = 0; g < countOf(groups); ++g) {
        PrFormaNavigationTrigger trigger{.key = g + 2, .label = groups[g].label, .width = groups[g].width};
        PrLayoutNode panel = prFormaNavigationTrigger(ui.handle(), nav, trigger);
        for (uint32_t i = 0; i < groups[g].count; ++i, ++place) {
            if (panel == kPrLayoutNodeNone)
                continue;
            const Place& p = groups[g].places[i];
            PrFormaNavigationItem item{.key = i + 1, .title = p.title, .description = p.description, .current = m.place == place};
            if (prFormaActivated(ui.handle(), prFormaNavigationItem(ui.handle(), panel, item)))
                m.place = place;
        }
    }
    PrFormaNavigationLink docs{.key = 9, .label = "Docs", .current = m.place == 99};
    if (prFormaActivated(ui.handle(), prFormaNavigationLink(ui.handle(), nav, docs)))
        m.place = 99;
    prFormaText(ui.handle(), samples, {.text = format("Place {}", m.place), .muted = true});
}

void pagePagination(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Pagination", "The pages of a long list, with the first, the last and those around the current one.");
    PrLayoutNode many = section(ui, page, "Many pages");
    prFormaPagination(ui.handle(), many, {.page = &m.resultsPage, .count = 20});
    prFormaText(ui.handle(), many, {
        .text = format("Showing results {} to {} of 200", m.resultsPage * 10 + 1, m.resultsPage * 10 + 10),
        .muted = true,
    });
    PrLayoutNode few = section(ui, page, "Few pages");
    prFormaPagination(ui.handle(), few, {.key = 2, .page = &m.fewPage, .count = 4});
}

void pagePopover(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Popover",
        "A panel of content that a button opens beside itself, which focus enters, and Escape or a click outside closes.");
    PrLayoutNode samples = row(ui, section(ui, page, "Dimensions"));
    PrLayoutNode trigger = prFormaButton(ui.handle(), samples, {.label = "Open popover"}, {});
    PrLayoutNode content = prFormaPopover(ui.handle(), trigger,
        {.open = &m.popover, .name = "Dimensions", .side = PrFormaSide_Bottom, .align = PrFormaAlign_Start, .width = 300});
    if (content != kPrLayoutNodeNone) {
        UiElement head = ui.div(content).flexCol().gap(4);
        prFormaText(ui.handle(), head, {.text = "Dimensions", .role = PrFormaTextRole_Heading});
        prFormaText(ui.handle(), head, {.text = "Set the dimensions for the layer.", .muted = true});
        UiElement width = ui.div(content).flexCol().gap(6);
        prFormaText(ui.handle(), width,
            {.text = format("Width {}%", uint32_t(m.width)), .role = PrFormaTextRole_Label});
        prFormaSlider(ui.handle(), width, {.value = &m.width, .min = 0, .max = 100, .label = "Width"});
        UiElement height = ui.div(content).flexCol().gap(6);
        prFormaText(ui.handle(), height,
            {.text = format("Height {}%", uint32_t(m.height)), .role = PrFormaTextRole_Label});
        prFormaSlider(ui.handle(), height, {.value = &m.height, .min = 0, .max = 100, .label = "Height"});
    }
    prFormaText(ui.handle(), samples, {.text = format("{} × {}", uint32_t(m.width), uint32_t(m.height)), .muted = true});

    static const char* const kSides[] = {"Top", "Bottom", "Start", "End"};
    static const PrFormaSide kSideValues[] = {PrFormaSide_Top, PrFormaSide_Bottom, PrFormaSide_Start, PrFormaSide_End};
    PrLayoutNode sides = row(ui, section(ui, page, "Sides"));
    for (uint32_t i = 0; i < countOf(kSides); ++i) {
        PrLayoutNode button = prFormaButton(ui.handle(), sides, {.key = i + 1, .label = kSides[i]}, {});
        PrLayoutNode note = prFormaPopover(ui.handle(), button, {.name = kSides[i], .side = kSideValues[i]});
        if (note != kPrLayoutNodeNone)
            prFormaText(ui.handle(), note, {.text = format("Opens at the {}.", kSides[i])});
    }
}

void pageSidebar(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Sidebar",
        "An application's places down one side of its window, in groups, which collapses off the window or to its icons.");
    PrLayoutNode samples = section(ui, page, "Application");
    UiElement options = ui.div(samples).flexRow().flexWrap().itemsCenter().gap(20);
    static const PrStringView kCollapses[] = {"Off the window", "To icons", "Never"};
    static const PrStringView kSides[] = {"Start", "End"};
    segmented(ui, options, "Collapses", kCollapses, countOf(kCollapses), &m.sidebarCollapse);
    segmented(ui, options, "Side", kSides, countOf(kSides), &m.sidebarSide);
    prFormaSwitch(ui.handle(), options, {.value = &m.sidebarFloating, .label = "Floating"});

    const PrFormaTokens& t = *prFormaTokensAt(ui.handle(), samples);
    UiElement frame = ui.div(samples).flexRow().h(600).rounded(t.sizes.radiusLarge).border(1)
        .borderColor(t.colors.border).overflowHidden().bg(t.colors.canvas);
    bool end = m.sidebarSide == 1;

    // The window's content: a bar with the trigger, over the place that shows.
    struct Place {
        const char* label;
        PrIconKind icon;
        const char* badge;
        const char* description;
    };
    static const Place kPlaces[] = {
        {"Home", PrIconKind_House, nullptr, nullptr},
        {"Inbox", PrIconKind_Inbox, "12", "12 unread"},
        {"Calendar", PrIconKind_Calendar, nullptr, nullptr},
        {"Search", PrIconKind_Search, nullptr, nullptr},
        {"Settings", PrIconKind_Settings, nullptr, nullptr},
    };
    static const char* const kDesign[] = {"Tokens", "Components", "Icons"};
    constexpr uint32_t kAnalytics = countOf(kPlaces) + countOf(kDesign);
    // The documents, in a group whose items scroll by themselves in the room that the other groups leave: a dot marks
    // one with unsaved changes, and a status one that did not sync.
    struct Document {
        const char* label;
        bool unsaved;
        bool failed;
    };
    static const Document kDocuments[] = {
        {"Roadmap", false, false},
        {"Budget 2027", true, false},
        {"Hiring plan", false, true},
        {"Launch checklist", true, false},
        {"Meeting notes", false, false},
        {"Brand guide", false, false},
        {"Quarterly review", false, false},
        {"Onboarding", false, false},
    };
    constexpr uint32_t kDocumentsFrom = kAnalytics + 1;
    PrLayoutNode sidebar = kPrLayoutNodeNone;
    auto buildSidebar = [&] {
        sidebar = prFormaSidebar(ui.handle(), frame, {
            .key = 1,
            .name = "Acme",
            .open = &m.sidebar,
            .collapse = PrFormaSidebarCollapse(m.sidebarCollapse),
            .end = end,
            .floating = m.sidebarFloating,
        });
        if (sidebar == kPrLayoutNodeNone)
            return;
        // The application, at the top, whose mark stays in the rail.
        UiElement brand = ui.div(sidebar).flex().itemsCenter().gap(8).shrink0().whitespaceNowrap();
        ui.div(brand).flex().itemsCenter().justifyCenter().shrink0().size(t.sizes.controlSmall)
            .rounded(t.sizes.radius).bg(t.colors.accent).textColor(t.colors.onAccent).semibold().text("A");
        prFormaText(ui.handle(), brand, {.text = "Acme Inc", .role = PrFormaTextRole_Label});

        PrLayoutNode content = prFormaSidebarContent(ui.handle(), sidebar);
        PrLayoutNode places = prFormaSidebarGroup(ui.handle(), content, {.key = 1, .label = "Application"});
        for (uint32_t i = 0; i < countOf(kPlaces); ++i) {
            PrFormaSidebarItem item{
                .key = i + 1,
                .label = kPlaces[i].label,
                .icon = kPlaces[i].icon,
                .current = m.sidebarPlace == i,
                .badge = kPlaces[i].badge != nullptr ? PrStringView(kPlaces[i].badge) : PrStringView{},
                .description =
                    kPlaces[i].description != nullptr ? PrStringView(kPlaces[i].description) : PrStringView{},
            };
            if (prFormaActivated(ui.handle(), prFormaSidebarItem(ui.handle(), places, item)))
                m.sidebarPlace = i;
        }
        PrLayoutNode projects = prFormaSidebarGroup(ui.handle(), content, {.key = 2, .label = "Projects"});
        PrLayoutNode design = prFormaSidebarSubmenu(ui.handle(), projects,
            {.key = 1, .label = "Design", .icon = PrIconKind_Palette, .open = &m.sidebarDesign});
        for (uint32_t i = 0; i < countOf(kDesign) && design != kPrLayoutNodeNone; ++i) {
            uint32_t place = countOf(kPlaces) + i;
            PrFormaSidebarItem item{.key = i + 1, .label = kDesign[i], .current = m.sidebarPlace == place};
            if (prFormaActivated(ui.handle(), prFormaSidebarItem(ui.handle(), design, item)))
                m.sidebarPlace = place;
        }
        PrFormaSidebarItem analytics{
            .key = 2,
            .label = "Analytics",
            .icon = PrIconKind_Chart,
            .current = m.sidebarPlace == kAnalytics,
        };
        if (prFormaActivated(ui.handle(), prFormaSidebarItem(ui.handle(), projects, analytics)))
            m.sidebarPlace = kAnalytics;
        prFormaSidebarItem(ui.handle(), projects, {.key = 3, .label = "Archive", .icon = PrIconKind_Folder, .disabled = true});
        PrLayoutNode documents = prFormaSidebarGroup(ui.handle(), content, {.key = 3, .label = "Documents", .scrolls = true});
        for (uint32_t i = 0; i < countOf(kDocuments); ++i) {
            const Document& document = kDocuments[i];
            PrStringView description = document.unsaved ? "Unsaved changes" : "";
            if (document.failed)
                description = "Not synced";
            PrFormaSidebarItem item{
                .key = i + 1,
                .label = document.label,
                .icon = PrIconKind_File,
                .current = m.sidebarPlace == kDocumentsFrom + i,
                .dot = document.unsaved,
                .status = PrIconKind(document.failed ? PrIconKind_Alert : PrIconKind_None),
                .statusTone = PrFormaTone_Danger,
                .description = description,
            };
            if (prFormaActivated(ui.handle(), prFormaSidebarItem(ui.handle(), documents, item)))
                m.sidebarPlace = kDocumentsFrom + i;
        }

        // The user, at the bottom, whose avatar stays in the rail.
        UiElement user = ui.div(sidebar).flex().itemsCenter().gap(8).shrink0().whitespaceNowrap();
        prFormaAvatar(ui.handle(), user,
            {.name = "Ada Lovelace", .size = PrFormaSize_Small, .tone = PrFormaTone_Accent});
        prFormaText(ui.handle(), user, {.text = "Ada Lovelace", .role = PrFormaTextRole_Label});
    };
    if (!end)
        buildSidebar();
    UiElement main = ui.div(frame).flex1().minW(0).flexCol();
    UiElement bar = ui.div(main).flex().itemsCenter().gap(8).px(12).py(8).borderB(1).borderColor(t.colors.border);
    // The trigger comes after the sidebar, which it controls, unless the sidebar is at the end.
    PrLayoutNode trigger = prFormaSidebarTrigger(ui.handle(), bar, {.open = &m.sidebar, .sidebar = sidebar});
    const char* shown = "Analytics";
    if (m.sidebarPlace < countOf(kPlaces))
        shown = kPlaces[m.sidebarPlace].label;
    else if (m.sidebarPlace < kAnalytics)
        shown = kDesign[m.sidebarPlace - countOf(kPlaces)];
    else if (m.sidebarPlace >= kDocumentsFrom)
        shown = kDocuments[m.sidebarPlace - kDocumentsFrom].label;
    prFormaText(ui.handle(), bar, {.text = shown, .role = PrFormaTextRole_Label});
    UiElement body = ui.div(main).flex1().p(24).flexCol().gap(12);
    prFormaText(ui.handle(), body, {.text = shown, .role = PrFormaTextRole_Title});
    prFormaText(ui.handle(), body, {.text = "The place that the sidebar chose shows here.", .muted = true});
    if (end) {
        buildSidebar();
        prUiControls(ui.ui(), trigger, sidebar);
    }
}

void pageSheet(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Sheet",
        "A dialog against an edge of the window, as settings slide in from the side, or a drawer rises from below.");
    static const char* const kSides[] = {"Bottom", "Top", "Start", "End"};
    PrLayoutNode sides = row(ui, section(ui, page, "Edges"));
    // Each button opens the sheet against its edge, which it is the trigger of.
    for (uint32_t i = 0; i < countOf(kSides); ++i) {
        PrLayoutNode button = prFormaButton(ui.handle(), sides, {.key = i + 1, .label = kSides[i]}, {});
        if (prFormaActivated(ui.handle(), button))
            m.sheets[i] = true;
        PrLayoutNode body = prFormaSheet(ui.handle(), page, {
            .key = i + 1,
            .open = &m.sheets[i],
            .trigger = button,
            .title = "Edit profile",
            .description = "Make changes to your profile here. Save when you are done.",
            .side = PrFormaSide(i),
        });
        if (body == kPrLayoutNodeNone)
            continue;
        PrLayoutNode nameField = prFormaField(ui.handle(), body, {.label = "Name"});
        PrFormaTextChange change{};
        prFormaTextField(ui.handle(), nameField, {.text = m.name}, &change);
        if (change.changed)
            copyText(change.text, m.name, sizeof(m.name));
        PrLayoutNode userField = prFormaField(ui.handle(), body, {.label = "Username"});
        prFormaTextField(ui.handle(), userField, {.text = m.username}, &change);
        if (change.changed)
            copyText(change.text, m.username, sizeof(m.username));
        PrLayoutNode footer = prFormaDialogFooter(ui.handle(), body);
        if (prFormaActivated(ui.handle(), prFormaButton(ui.handle(), footer, {.label = "Cancel"}, {})))
            m.sheets[i] = false;
        PrFormaButtonStyle primary{.variant = PrFormaButtonVariant_Primary};
        if (prFormaActivated(ui.handle(), prFormaButton(ui.handle(), footer, {.label = "Save changes"}, primary)))
            m.sheets[i] = false;
    }
}

void pageDialog(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Dialog",
        "A panel over the window that takes its input until the user is done, and keeps Tab within itself.");
    PrLayoutNode samples = row(ui, section(ui, page, "Dialogs"));
    PrLayoutNode rename = prFormaButton(ui.handle(), samples, {.label = "Rename file"}, {});
    if (prFormaActivated(ui.handle(), rename))
        m.dialog = true;
    PrLayoutNode remove = prFormaButton(ui.handle(), samples, {.label = "Delete file"},
        {.variant = PrFormaButtonVariant_Danger});
    if (prFormaActivated(ui.handle(), remove))
        m.confirm = true;
    prFormaText(ui.handle(), samples, {.text = format("Deleted {} times", m.deleted), .muted = true});

    PrLayoutNode body = prFormaDialog(ui.handle(), page, {
        .key = 1,
        .open = &m.dialog,
        .trigger = rename,
        .title = "Rename file",
        .description = "Give the file a new name. Its contents stay as they are.",
    });
    if (body != kPrLayoutNodeNone) {
        PrLayoutNode field = prFormaField(ui.handle(), body, {.label = "Name"});
        PrFormaTextChange change{};
        prFormaTextField(ui.handle(), field, {.text = m.fileName}, &change);
        if (change.changed)
            copyText(change.text, m.fileName, sizeof(m.fileName));
        PrLayoutNode footer = prFormaDialogFooter(ui.handle(), body);
        // Deleting asks again, in a dialog over this one, which takes the input until it is answered.
        PrLayoutNode deletes =
            prFormaButton(ui.handle(), footer, {.label = "Delete…"}, {.variant = PrFormaButtonVariant_Ghost});
        if (prFormaActivated(ui.handle(), deletes))
            m.confirm = true;
        if (prFormaActivated(ui.handle(), prFormaButton(ui.handle(), footer, {.label = "Cancel"}, {})))
            m.dialog = false;
        PrLayoutNode save =
            prFormaButton(ui.handle(), footer, {.label = "Save"}, {.variant = PrFormaButtonVariant_Primary});
        if (prFormaActivated(ui.handle(), save))
            m.dialog = false;
    }

    body = prFormaDialog(ui.handle(), page, {
        .key = 2,
        .open = &m.confirm,
        .trigger = remove,
        .title = "Delete the file?",
        .description = "The file goes, and it cannot come back.",
        .width = 400,
        .alert = true,
    });
    if (body != kPrLayoutNodeNone) {
        PrLayoutNode footer = prFormaDialogFooter(ui.handle(), body);
        PrLayoutNode cancel = prFormaButton(ui.handle(), footer, {.label = "Cancel"}, {});
        // The safe answer has focus, so that Enter does not destroy anything.
        prUiAddFlags(ui.ui(), cancel, PrUiFlag_FocusDefault);
        if (prFormaActivated(ui.handle(), cancel))
            m.confirm = false;
        PrLayoutNode confirm =
            prFormaButton(ui.handle(), footer, {.label = "Delete"}, {.variant = PrFormaButtonVariant_Danger});
        if (prFormaActivated(ui.handle(), confirm)) {
            m.confirm = false;
            m.dialog = false;
            ++m.deleted;
        }
    }
}

void pageMenu(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Menu", "Commands and choices that a button opens, which the arrows move among and a choice closes.");
    static const char* const kCommands[] = {"New tab", "New window", "Duplicate", "Delete"};
    static const char* const kSorts[] = {"Name", "Date modified", "Size"};
    PrLayoutNode samples = row(ui, section(ui, page, "Menus"));
    PrLayoutNode file = prFormaButton(ui.handle(), samples, {.label = "File"}, {});
    if (PrLayoutNode menu = prFormaMenu(ui.handle(), file, {.name = "File"}); menu != kPrLayoutNodeNone) {
        static const char* const kShortcuts[] = {"⌘T", "⌘N", "⌘D", "⌘⌫"};
        static const PrIconKind kIcons[] = {
            PrIconKind_Plus, PrIconKind_WindowMaximize, PrIconKind_Copy, PrIconKind_Trash,
        };
        for (uint32_t i = 0; i < countOf(kCommands); ++i) {
            if (i == 3) {
                shareMenu(m, ui, menu, 20);
                prFormaMenuSeparator(ui.handle(), menu, {.key = 10});
            }
            PrFormaMenuItem command{
                .key = i + 1,
                .label = kCommands[i],
                .shortcut = kShortcuts[i],
                .icon = kIcons[i],
                .danger = i == 3,
                .disabled = i == 2,
            };
            PrLayoutNode item = prFormaMenuItem(ui.handle(), menu, command);
            if (prFormaActivated(ui.handle(), item))
                m.ran = kCommands[i];
        }
    }
    PrLayoutNode view = prFormaButton(ui.handle(), samples, {.label = "View"}, {});
    if (PrLayoutNode menu =
            prFormaMenu(ui.handle(), view, {.name = "View", .minWidth = 200}); menu != kPrLayoutNodeNone) {
        prFormaMenuLabel(ui.handle(), menu, {.key = 1, .text = "Show"});
        prFormaMenuCheck(ui.handle(), menu, {.key = 2, .label = "Status bar", .shortcut = "⌘/", .value = &m.statusBar});
        prFormaMenuCheck(ui.handle(), menu, {.key = 3, .label = "Line numbers", .value = &m.lineNumbers});
        prFormaMenuSeparator(ui.handle(), menu, {.key = 4});
        prFormaMenuLabel(ui.handle(), menu, {.key = 5, .text = "Sort by"});
        for (uint32_t i = 0; i < countOf(kSorts); ++i) {
            PrLayoutNode item =
                prFormaMenuRadio(ui.handle(), menu, {.key = 10 + i, .label = kSorts[i], .selected = m.sort == i});
            if (prFormaActivated(ui.handle(), item))
                m.sort = i;
        }
    }
    // The window's commands, from its registry, with the chords that its keymap binds to them.
    PrLayoutNode window = prFormaButton(ui.handle(), samples, {.label = "Window"}, {});
    if (PrLayoutNode menu =
            prFormaMenu(ui.handle(), window, {.name = "Window", .minWidth = 220}); menu != kPrLayoutNodeNone) {
        prFormaRegistryMenuItem(ui.handle(), menu, {.key = 1, .command = "view.commands", .icon = PrIconKind_Search});
        prFormaRegistryMenuItem(ui.handle(), menu, {.key = 2, .command = "view.sidebar"});
        prFormaMenuSeparator(ui.handle(), menu, {.key = 3});
        prFormaRegistryMenuItem(ui.handle(), menu, {.key = 4, .command = "go.previous"});
        prFormaRegistryMenuItem(ui.handle(), menu, {.key = 5, .command = "go.next"});
    }
    // A button of a command says what the command would do now, in place of its title.
    prFormaRegistryButton(ui.handle(), samples, {
        .key = 1,
        .command = "view.sidebar",
        .label = m.navigation ? "Hide Pages" : "Show Pages",
        .icon = PrIconKind_Sidebar,
    }, {.variant = PrFormaButtonVariant_Secondary});
    String ran = m.ran != nullptr ? format("Ran {}", m.ran) : String("Ran nothing yet");
    prFormaText(ui.handle(), samples, {
        .text = format("{} · status bar {} · line numbers {} · sorted by {}", ran, m.statusBar ? "on" : "off",
            m.lineNumbers ? "on" : "off", kSorts[m.sort]),
        .muted = true,
    });
}

void pageMenubar(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Menubar",
        "A row of menu titles, as along the top of a window, which the arrows and the pointer move between.");
    PrLayoutNode samples = section(ui, page, "Menubar");
    PrLayoutNode bar = prFormaMenubar(ui.handle(), samples, {.name = "Application"});
    PrLayoutNode file = prFormaMenubarMenu(ui.handle(), bar, {.key = 1, .label = "File", .minWidth = 200});
    if (file != kPrLayoutNodeNone) {
        struct Item {
            const char* label;
            const char* shortcut;
        };
        static const Item kItems[] = {{"New tab", "\u2318T"}, {"New window", "\u2318N"}, {"Print\u2026", "\u2318P"}};
        for (uint32_t i = 0; i < countOf(kItems); ++i) {
            PrFormaMenuItem item{.key = i + 1, .label = kItems[i].label, .shortcut = kItems[i].shortcut};
            if (prFormaActivated(ui.handle(), prFormaMenuItem(ui.handle(), file, item)))
                m.ran = kItems[i].label;
        }
        PrLayoutNode share = prFormaMenuSub(ui.handle(), file, {.key = 10, .label = "Share"});
        if (share != kPrLayoutNodeNone) {
            prFormaMenuItem(ui.handle(), share, {.key = 1, .label = "Email link"});
            prFormaMenuItem(ui.handle(), share, {.key = 2, .label = "Messages"});
        }
    }
    PrLayoutNode edit = prFormaMenubarMenu(ui.handle(), bar, {.key = 2, .label = "Edit", .minWidth = 200});
    if (edit != kPrLayoutNodeNone) {
        prFormaMenuItem(ui.handle(), edit, {.key = 1, .label = "Undo", .shortcut = "\u2318Z"});
        prFormaMenuItem(ui.handle(), edit, {.key = 2, .label = "Redo", .shortcut = "\u21e7\u2318Z"});
        prFormaMenuSeparator(ui.handle(), edit, {.key = 3});
        prFormaMenuItem(ui.handle(), edit, {.key = 4, .label = "Cut"});
        prFormaMenuItem(ui.handle(), edit, {.key = 5, .label = "Copy"});
        prFormaMenuItem(ui.handle(), edit, {.key = 6, .label = "Paste"});
    }
    PrLayoutNode view = prFormaMenubarMenu(ui.handle(), bar, {.key = 3, .label = "View", .minWidth = 200});
    if (view != kPrLayoutNodeNone) {
        prFormaMenuCheck(ui.handle(), view, {.key = 1, .label = "Bookmarks bar", .value = &m.bookmarks});
        prFormaMenuCheck(ui.handle(), view, {.key = 2, .label = "Full URLs", .value = &m.fullUrls});
    }
    PrLayoutNode profiles = prFormaMenubarMenu(ui.handle(), bar, {.key = 4, .label = "Profiles"});
    if (profiles != kPrLayoutNodeNone) {
        static const char* const kProfiles[] = {"Andy", "Benoit", "Luis"};
        for (uint32_t i = 0; i < countOf(kProfiles); ++i) {
            PrFormaMenuRadio radio{.key = i + 1, .label = kProfiles[i], .selected = m.profile == i};
            if (prFormaActivated(ui.handle(), prFormaMenuRadio(ui.handle(), profiles, radio)))
                m.profile = i;
        }
    }
    prFormaMenubarMenu(ui.handle(), bar, {.key = 5, .label = "Help", .disabled = true});
    if (m.ran != nullptr)
        prFormaText(ui.handle(), samples, {.text = format("Ran {}", m.ran), .muted = true});
}

void pageContextMenu(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Context menu",
        "The commands for what the pointer or the focus is on, which a secondary click or the Menu key opens.");
    static const char* const kFiles[] = {"Quarterly report.pdf", "Roadmap.md", "Team photo.png"};
    PrLayoutNode card = section(ui, page, "Files");
    prFormaText(ui.handle(), card, {
        .text = "Right-click a file or the space around the files, or focus a file and press the Menu key or Shift+F10.",
        .muted = true,
    });
    // The space around the files has a menu of its own, and each file's menu is the nearer to a click on it.
    UiElement area = ui.div(card).flexCol().itemsStart().gap(2).p(8).minH(180).rounded(8).border(1).borderDashed()
        .borderColor(prFormaTokensAt(ui.handle(), page)->colors.borderStrong);
    if (PrLayoutNode menu = prFormaContextMenu(ui.handle(), area.node(), {.name = "Folder"}); menu != kPrLayoutNodeNone) {
        static const char* const kFolder[] = {"New file", "New folder", "Paste"};
        for (uint32_t i = 0; i < countOf(kFolder); ++i) {
            PrLayoutNode item = prFormaMenuItem(ui.handle(), menu, {.key = i + 1, .label = kFolder[i], .disabled = i == 2});
            if (prFormaActivated(ui.handle(), item))
                m.ran = kFolder[i];
        }
    }
    for (uint32_t f = 0; f < countOf(kFiles); ++f) {
        PrLayoutNode file = prFormaButton(ui.handle(), area, {.key = f + 1, .label = kFiles[f]},
            {.variant = PrFormaButtonVariant_Ghost});
        PrLayoutNode menu = prFormaContextMenu(ui.handle(), file, {.name = kFiles[f]});
        if (menu == kPrLayoutNodeNone)
            continue;
        static const char* const kCommands[] = {"Open", "Rename", "Duplicate"};
        for (uint32_t i = 0; i < countOf(kCommands); ++i) {
            PrLayoutNode item = prFormaMenuItem(ui.handle(), menu, {.key = i + 1, .label = kCommands[i]});
            if (prFormaActivated(ui.handle(), item))
                m.ran = kCommands[i];
        }
        shareMenu(m, ui, menu, 10);
        prFormaMenuSeparator(ui.handle(), menu, {.key = 11});
        PrLayoutNode remove =
            prFormaMenuItem(ui.handle(), menu, {.key = 12, .label = "Delete", .icon = PrIconKind_Trash, .danger = true});
        if (prFormaActivated(ui.handle(), remove))
            m.ran = "Delete";
    }
    String ran = m.ran != nullptr ? format("Ran {}", m.ran) : String("Ran nothing yet");
    prFormaText(ui.handle(), card, {.text = ran, .muted = true});
}

void pageTooltip(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Tooltip",
        "A short label that explains an element, which shows as the pointer rests on it or the keyboard focuses it.");
    static const char* const kSides[] = {"Top", "Bottom", "Start", "End"};
    static const PrFormaSide kSideValues[] = {PrFormaSide_Top, PrFormaSide_Bottom, PrFormaSide_Start, PrFormaSide_End};
    PrLayoutNode sides = row(ui, section(ui, page, "Sides"));
    for (uint32_t i = 0; i < countOf(kSides); ++i) {
        PrLayoutNode button = prFormaButton(ui.handle(), sides, {.key = i + 1, .label = kSides[i]}, {});
        prFormaTooltip(ui.handle(), button, {.text = format("Shows at the {}", kSides[i]), .side = kSideValues[i]});
    }
    PrLayoutNode actions = row(ui, section(ui, page, "Explaining actions"));
    PrLayoutNode save =
        prFormaButton(ui.handle(), actions, {.label = "Save"}, {.variant = PrFormaButtonVariant_Primary});
    prFormaTooltip(ui.handle(), save, {.text = "Writes the document to disk (⌘S)"});
    PrLayoutNode publish = prFormaButton(ui.handle(), actions, {.label = "Publish", .disabled = true}, {});
    prFormaTooltip(ui.handle(), publish, {.text = "Publishing needs an account"});
}

void pageHoverCard(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Hover card",
        "More about what the pointer rests on, as a person behind a mention, which the pointer can move into.");
    struct Person {
        const char* name;
        const char* handle;
        const char* about;
        PrFormaTone tone;
    };
    static const Person kPeople[] = {
        {"Ada Lovelace", "@ada", "Wrote the first published program, for an engine not yet built.", PrFormaTone_Accent},
        {"Grace Hopper", "@grace", "Built the first compiler, and found a bug in a relay.", PrFormaTone_Success},
        {"Alan Turing", "@alan", "Asked what a machine can compute, and whether it can think.", PrFormaTone_Warning},
    };
    PrLayoutNode mentions = row(ui, section(ui, page, "Mentions"));
    for (uint32_t i = 0; i < countOf(kPeople); ++i) {
        const Person& person = kPeople[i];
        PrLayoutNode link = prFormaButton(ui.handle(), mentions, {.key = i + 1, .label = person.handle},
            {.variant = PrFormaButtonVariant_Ghost});
        PrLayoutNode card = prFormaHoverCard(ui.handle(), link, {.width = 280});
        if (card == kPrLayoutNodeNone)
            continue;
        UiElement top = ui.div(card).flex().itemsCenter().gap(12);
        prFormaAvatar(ui.handle(), top, {.name = person.name, .size = PrFormaSize_Large, .tone = person.tone});
        UiElement names = ui.div(top).flexCol();
        prFormaText(ui.handle(), names, {.text = person.name, .role = PrFormaTextRole_Label});
        prFormaText(ui.handle(), names, {.text = person.handle, .muted = true});
        prFormaText(ui.handle(), card, {.text = person.about});
    }
}

void pageAlert(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Alert", "A callout that tells the user something about the view, in the tone of what it says.");
    UiElement column = ui.div(page).flexCol().gap(12).maxW(640);
    prFormaAlert(ui.handle(), column, {
        .title = "Heads up",
        .description = "Changes apply to every member of the workspace.",
        .icon = PrIconKind_Info,
    });
    prFormaAlert(ui.handle(), column, {
        .title = "A new version is ready",
        .description = "Restart to finish updating.",
        .tone = PrFormaTone_Accent,
        .icon = PrIconKind_Download,
    });
    prFormaAlert(ui.handle(), column, {
        .title = "Saved",
        .description = "Your profile is up to date.",
        .tone = PrFormaTone_Success,
        .icon = PrIconKind_Check,
    });
    PrLayoutNode warning = prFormaAlert(ui.handle(), column, {
        .title = "Your trial ends in 3 days",
        .description = "Choose a plan to keep your projects.",
        .tone = PrFormaTone_Warning,
        .icon = PrIconKind_Timer,
    });
    UiElement actions = ui.div(warning).flexRow().gap(8).pt(4);
    prFormaButton(ui.handle(), actions, {.label = "Choose a plan"}, {.size = PrFormaSize_Small});
    prFormaAlert(ui.handle(), column, {
        .title = "The upload failed",
        .description = "The file is larger than 25 MB.",
        .tone = PrFormaTone_Danger,
        .icon = PrIconKind_Alert,
    });
}

void pageToast(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Toast",
        "A brief notice at the corner of the window, which leaves by itself, unless the pointer or the focus holds it.");
    struct Notice {
        const char* title;
        const char* description;
        PrFormaTone tone;
        const char* action;
    };
    static const Notice kNotices[] = {
        {"Event created", "Sunday, December 3 at 9:00 AM", PrFormaTone_Neutral, "Undo"},
        {"Changes saved", "Your profile is up to date.", PrFormaTone_Success, ""},
        {"Storage almost full", "You have used 95% of your space.", PrFormaTone_Warning, "Manage"},
        {"Upload failed", "The connection dropped. Try again.", PrFormaTone_Danger, "Retry"},
    };
    PrLayoutNode samples = row(ui, section(ui, page, "Notices"));
    static const char* const kLabels[] = {"Show event", "Show success", "Show warning", "Show error"};
    for (uint32_t i = 0; i < countOf(kNotices); ++i) {
        if (!prFormaActivated(ui.handle(), prFormaButton(ui.handle(), samples, {.key = i + 1, .label = kLabels[i]}, {})))
            continue;
        // The newest notice takes the place of the oldest when every place holds one.
        uint32_t at = 0;
        while (at < countOf(m.toasts) && m.toasts[at] != 0)
            ++at;
        if (at == countOf(m.toasts)) {
            for (uint32_t j = 1; j < countOf(m.toasts); ++j)
                m.toasts[j - 1] = m.toasts[j];
            at = uint32_t(countOf(m.toasts) - 1);
        }
        m.toasts[at] = m.nextToast++ * 4 + i;
    }

    PrLayoutNode toaster = prFormaToaster(ui.handle(), page, {});
    for (uint32_t& id : m.toasts) {
        if (id == 0)
            continue;
        const Notice& notice = kNotices[id % 4];
        PrLayoutNode toast = prFormaToast(ui.handle(), toaster, {
            .key = id,
            .title = notice.title,
            .description = notice.description,
            .tone = notice.tone,
            .action = notice.action,
        });
        if (prFormaToastClosed(ui.handle(), toast))
            id = 0;
    }
    // Closed notices leave their places, so that the rest stay in order.
    uint32_t kept = 0;
    for (uint32_t id : m.toasts) {
        if (id != 0)
            m.toasts[kept++] = id;
    }
    for (; kept < countOf(m.toasts); ++kept)
        m.toasts[kept] = 0;
}

void pageProgress(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Progress", "How much of a task is done, or that it runs while how much is unknown.");
    PrLayoutNode known = section(ui, page, "Determinate");
    UiElement column = ui.div(known).flexCol().gap(12).maxW(420);
    prFormaProgress(ui.handle(), column, {.value = m.progress, .label = "Upload"});
    UiElement buttons = ui.div(column).flexRow().gap(8);
    if (prFormaActivated(ui.handle(),
            prFormaButton(ui.handle(), buttons, {.label = "Less"}, {.size = PrFormaSize_Small})))
        m.progress = m.progress > 0.1f ? m.progress - 0.1f : 0;
    if (prFormaActivated(ui.handle(),
            prFormaButton(ui.handle(), buttons, {.label = "More"}, {.size = PrFormaSize_Small})))
        m.progress = m.progress < 0.9f ? m.progress + 0.1f : 1;
    PrLayoutNode unknown = section(ui, page, "Indeterminate");
    prFormaProgress(ui.handle(), ui.div(unknown).maxW(420).node(), {.indeterminate = true, .label = "Sync"});
}

void pageSpinner(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Spinner", "A ring that turns while something loads, beside text or on its own.");
    PrLayoutNode samples = row(ui, section(ui, page, "Sizes"));
    prFormaSpinner(ui.handle(), samples, {});
    prFormaSpinner(ui.handle(), samples, {.size = 24});
    prFormaSpinner(ui.handle(), samples, {.size = 36});
    PrLayoutNode inline_ = row(ui, section(ui, page, "Beside text"));
    // The spinner says what loads, so the text beside it only shows it.
    prFormaSpinner(ui.handle(), inline_, {.label = "Loading messages"});
    PrLayoutNode text = prFormaText(ui.handle(), inline_, {.text = "Loading messages", .muted = true});
    prUiHideSemantics(ui.ui(), text);
}

void pageSkeleton(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Skeleton", "The shape of content that is still loading, pulsing until it comes.");
    PrLayoutNode card = section(ui, page, "A profile");
    UiElement line = ui.div(card).flexRow().itemsCenter().gap(12);
    prFormaSkeleton(ui.handle(), line, {.width = 48, .height = 48, .round = true});
    UiElement lines = ui.div(line).flexCol().gap(8).w(260);
    prFormaSkeleton(ui.handle(), lines, {.width = 200, .height = 14});
    prFormaSkeleton(ui.handle(), lines, {.height = 14});
}

void pageEmpty(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Empty", "What a view shows while it has nothing to show, and what to do about it.");
    PrLayoutNode projects = prFormaEmpty(ui.handle(), section(ui, page, "Outlined"), {
        .icon = PrIconKind_Folder,
        .title = "No projects yet",
        .description = "You haven't created any projects yet. Get started by creating your first project.",
        .outlined = true,
    });
    PrLayoutNode actions = ui.div(projects).flex().gap(8).node();
    PrFormaButtonStyle primary{.variant = PrFormaButtonVariant_Primary};
    if (prFormaActivated(ui.handle(), prFormaButton(ui.handle(), actions, {.label = "Create project"}, primary)))
        m.ran = "Create project";
    if (prFormaActivated(ui.handle(), prFormaButton(ui.handle(), actions, {.key = 1, .label = "Import project"}, {})))
        m.ran = "Import project";

    PrLayoutNode results = prFormaEmpty(ui.handle(), section(ui, page, "Search"), {
        .icon = PrIconKind_Search,
        .title = "No results found",
        .description = "Nothing matches your search. Try other words, or clear the filters.",
    });
    if (prFormaActivated(ui.handle(), prFormaButton(ui.handle(), results, {.label = "Clear filters"}, {})))
        m.ran = "Clear filters";
    const char* ran = m.ran != nullptr ? m.ran : "nothing";
    prFormaText(ui.handle(), results, {.text = format("Ran: {}", ran), .muted = true});
}

void pageBadge(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Badge", "A short label that marks something, in a tone, filled softly, solid, or outlined.");
    struct NamedAppearance {
        const char* name;
        PrFormaBadgeAppearance appearance;
    };
    const NamedAppearance kAppearances[] = {
        {"Soft", PrFormaBadgeAppearance_Soft},
        {"Solid", PrFormaBadgeAppearance_Solid},
        {"Outline", PrFormaBadgeAppearance_Outline},
    };
    for (const NamedAppearance& look : kAppearances) {
        PrLayoutNode samples = row(ui, section(ui, page, look.name));
        for (const NamedTone& tone : kTones)
            prFormaBadge(ui.handle(), samples, {.label = tone.name},
                {.tone = tone.tone, .appearance = look.appearance});
    }
}

void pageAvatar(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Avatar", "A person or a thing, shown by the initials of its name, at each size and in each tone.");
    const char* const kNames[] = {"Ada Lovelace", "Grace Hopper", "Alan Turing", "Édouard Lucas", "Katherine Johnson"};
    PrLayoutNode sizes = row(ui, section(ui, page, "Sizes"));
    const PrFormaSize kSizes[] = {PrFormaSize_Small, PrFormaSize_Regular, PrFormaSize_Large};
    for (PrFormaSize size : kSizes)
        prFormaAvatar(ui.handle(), sizes, {.name = kNames[0], .size = size});
    PrLayoutNode tones = row(ui, section(ui, page, "Tones"));
    for (uint32_t i = 0; i < countOf(kTones); ++i)
        prFormaAvatar(ui.handle(), tones, {.name = kNames[i], .tone = kTones[i].tone});
}

void pageItem(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Item", "A row that shows one thing, with a picture of it, its title and what to do with it.");
    UiElement looks = ui.div(section(ui, page, "Variants")).flexCol().gap(12).maxW(520);
    static const char* const kVariants[] = {"Plain", "Outlined", "Muted"};
    for (uint32_t v = 0; v < countOf(kVariants); ++v) {
        PrLayoutNode item = prFormaItem(ui.handle(), looks, {.key = v + 1, .variant = PrFormaItemVariant(v)});
        prFormaItemText(ui.handle(), item,
            {.title = format("{} item", kVariants[v]), .description = "A simple item with a title and a description."});
        PrLayoutNode actions = prFormaItemActions(ui.handle(), item, 0);
        if (prFormaActivated(ui.handle(), prFormaButton(ui.handle(), actions, {.label = "Action"}, {})))
            m.ran = kVariants[v];
    }
    PrLayoutNode verified = prFormaItem(ui.handle(), looks,
        {.key = 10, .variant = PrFormaItemVariant_Outlined, .size = PrFormaSize_Small, .link = true});
    prFormaItemMedia(ui.handle(), verified, {.icon = PrIconKind_Check});
    prFormaItemText(ui.handle(), verified, {.key = 1, .title = "Your profile has been verified."});
    // The chevron points where the item leads, toward the end of the line.
    bool rtl = ui.nodeDirection(verified) == PrTextDirection_Rtl;
    PrIconKind forward = rtl ? PrIconKind_ChevronLeft : PrIconKind_ChevronRight;
    prFormaIcon(ui.handle(), prFormaItemActions(ui.handle(), verified, 2), {.icon = forward});
    if (prFormaActivated(ui.handle(), verified))
        m.ran = "Profile";
    const char* ran = m.ran != nullptr ? m.ran : "nothing";
    prFormaText(ui.handle(), looks, {.text = format("Ran: {}", ran), .muted = true});

    static const char* const kPeople[] = {"Ada Lovelace", "Grace Hopper", "Alan Turing"};
    static const char* const kEmails[] = {"ada@example.com", "grace@example.com", "alan@example.com"};
    PrLayoutNode people = prFormaItemGroup(ui.handle(), ui.div(section(ui, page, "Group")).maxW(520).node(),
        {.name = "People"});
    for (uint32_t i = 0; i < countOf(kPeople); ++i) {
        if (i > 0)
            prFormaSeparator(ui.handle(), people, PrFormaOrientation_Horizontal);
        PrLayoutNode person = prFormaItem(ui.handle(), people, {.key = i + 1});
        prFormaAvatar(ui.handle(), prFormaItemMedia(ui.handle(), person, {}), {.name = kPeople[i]});
        prFormaItemText(ui.handle(), person, {.key = 1, .title = kPeople[i], .description = kEmails[i]});
        PrLayoutNode actions = prFormaItemActions(ui.handle(), person, 2);
        PrFormaButtonStyle ghost{.variant = PrFormaButtonVariant_Ghost, .size = PrFormaSize_Small};
        PrLayoutNode invite = prFormaButton(ui.handle(), actions,
            {.label = format("Invite {}", kPeople[i]), .icon = PrIconKind_Plus, .iconOnly = true}, ghost);
        if (prFormaActivated(ui.handle(), invite))
            m.ran = kPeople[i];
    }
}

void pageKbd(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Key", "A key or a chord of keys, as a shortcut shows it, in a line of text.");
    PrLayoutNode card = section(ui, page, "Shortcuts");
    struct Shortcut {
        const char* what;
        const char* keys[3];
    };
    const Shortcut kShortcuts[] = {
        {"Search", {"⌘", "K", nullptr}},
        {"Save", {"⌘", "S", nullptr}},
        {"Move a choice", {"←", "→", nullptr}},
        {"Undo the last change", {"⌘", "Shift", "Z"}},
    };
    for (const Shortcut& shortcut : kShortcuts) {
        UiElement line = ui.div(card).flexRow().itemsCenter().gap(6);
        prFormaText(ui.handle(), ui.div(line).w(200).node(), {.text = shortcut.what});
        for (const char* key : shortcut.keys) {
            if (key != nullptr)
                prFormaKbd(ui.handle(), line, {.keys = key});
        }
    }
}

void pageTable(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Table", "Rows of values in columns, under headers that name them.");
    struct Invoice {
        const char* id;
        const char* status;
        PrFormaTone tone;
        const char* method;
        uint32_t cents;
    };
    static const Invoice kInvoices[] = {
        {"INV001", "Paid", PrFormaTone_Success, "Credit card", 25000},
        {"INV002", "Pending", PrFormaTone_Warning, "PayPal", 15000},
        {"INV003", "Unpaid", PrFormaTone_Danger, "Bank transfer", 35000},
        {"INV004", "Paid", PrFormaTone_Success, "Credit card", 45000},
        {"INV005", "Paid", PrFormaTone_Success, "PayPal", 55000},
        {"INV006", "Pending", PrFormaTone_Warning, "Bank transfer", 20000},
        {"INV007", "Unpaid", PrFormaTone_Danger, "Credit card", 30000},
    };
    // The rows in the order of the column that they sort by.
    uint32_t order[countOf(kInvoices)];
    for (uint32_t i = 0; i < countOf(kInvoices); ++i)
        order[i] = i;
    auto before = [&](uint32_t a, uint32_t b) {
        const Invoice& x = kInvoices[a];
        const Invoice& y = kInvoices[b];
        int compared = 0;
        if (m.sortColumn == 0)
            compared = prStringCompare(x.id, y.id);
        else if (m.sortColumn == 1)
            compared = prStringCompare(x.status, y.status);
        else if (m.sortColumn == 2)
            compared = prStringCompare(x.method, y.method);
        else
            compared = x.cents < y.cents ? -1 : x.cents > y.cents ? 1 : 0;
        return m.sortOrder == PrFormaSort_Descending ? compared > 0 : compared < 0;
    };
    for (uint32_t i = 1; i < countOf(order); ++i) {
        for (uint32_t j = i; j > 0 && before(order[j], order[j - 1]); --j) {
            uint32_t swapped = order[j];
            order[j] = order[j - 1];
            order[j - 1] = swapped;
        }
    }

    // Invoices, whose headers sort them, with a footer that sums them.
    PrLayoutNode table = prFormaTable(ui.handle(), section(ui, page, "Invoices"), {.name = "Recent invoices"});
    PrLayoutNode head = prFormaTableRow(ui.handle(), prFormaTableHeader(ui.handle(), table), {});
    static const char* const kColumns[] = {"Invoice", "Status", "Method", "Amount"};
    for (uint32_t c = 0; c < countOf(kColumns); ++c) {
        PrLayoutNode header = prFormaTableHead(ui.handle(), head, {
            .key = c + 1,
            .label = kColumns[c],
            .align = PrFormaAlign(c == 3 ? PrFormaAlign_End : PrFormaAlign_Start),
            .sortable = true,
            .sort = m.sortColumn == c ? PrFormaSort(m.sortOrder) : PrFormaSort(PrFormaSort_None),
        });
        if (prFormaActivated(ui.handle(), header)) {
            bool rising = m.sortColumn != c || m.sortOrder == PrFormaSort_Descending;
            m.sortColumn = c;
            m.sortOrder = rising ? PrFormaSort_Ascending : PrFormaSort_Descending;
        }
    }
    PrLayoutNode body = prFormaTableBody(ui.handle(), table);
    uint32_t total = 0;
    for (uint32_t i : order) {
        const Invoice& invoice = kInvoices[i];
        total += invoice.cents;
        PrLayoutNode row = prFormaTableRow(ui.handle(), body, {.key = i + 1});
        PrLayoutNode id = prFormaTableCell(ui.handle(), row, {.key = 1});
        ui.div(id).medium().text(invoice.id);
        PrLayoutNode status = prFormaTableCell(ui.handle(), row, {.key = 2});
        prFormaBadge(ui.handle(), status, {.label = invoice.status},
            {.tone = invoice.tone, .appearance = PrFormaBadgeAppearance_Soft});
        prFormaTableCell(ui.handle(), row, {.key = 3, .text = invoice.method});
        prFormaTableCell(ui.handle(), row, {
            .key = 4,
            .text = format("${}.{:02}", invoice.cents / 100, invoice.cents % 100),
            .align = PrFormaAlign_End,
            .numeric = true,
        });
    }
    PrLayoutNode foot = prFormaTableRow(ui.handle(), prFormaTableFooter(ui.handle(), table), {});
    prFormaTableCell(ui.handle(), foot, {.key = 1, .text = "Total", .span = 3});
    prFormaTableCell(ui.handle(), foot, {
        .key = 2,
        .text = format("${}.{:02}", total / 100, total % 100),
        .align = PrFormaAlign_End,
        .numeric = true,
    });

    // Payments, which a filter narrows, whose rows select, sort, page and act, and whose columns hide.
    payments(m, ui, section(ui, page, "Payments"));
}

void pageVirtualization(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Virtualization",
        "A list, a table, a transcript, a select, a combobox and a command menu of a hundred thousand rows, and a "
            "flattened tree of ten thousand folders, which create only the rows near what they show.");
    UiElement pair = ui.div(page).flexRow().gap(16).w(uiFull());

    // A list of contacts, made from their index.
    static const PrStringView kFirst[] = {"Ada", "Grace", "Alan", "Edsger", "Barbara", "Donald", "Frances", "Ken"};
    static const PrStringView kLast[] = {"Lovelace", "Hopper", "Turing", "Dijkstra", "Liskov", "Knuth", "Allen"};
    constexpr uint32_t kContacts = 100000;
    PrLayoutNode contacts = section(ui, ui.div(pair).flex1().minW(0), "List");
    PrLayoutNode list = prFormaList(ui.handle(), ui.div(contacts).h(360), {.name = "Contacts", .virtualized = true});
    PrUiVirtualListWindow window = prUiVirtualListWindow(ui.ui(), prFormaVirtualList(ui.handle(), list), kContacts);
    for (uint32_t i = window.first; i < window.end; ++i) {
        PrLayoutNode row = prFormaListRow(ui.handle(), list, {.key = i + 1, .index = i, .selected = i == m.contact});
        PrStringView first = kFirst[i % countOf(kFirst)];
        PrStringView last = kLast[i / countOf(kFirst) % countOf(kLast)];
        prFormaText(ui.handle(), ui.div(row).flex1().minW(0), {.text = format("{} {} {}", first, last, i + 1)});
        prFormaText(ui.handle(), row, {.text = format("#{}", i + 1), .muted = true});
        if (prFormaActivated(ui.handle(), row))
            m.contact = i;
    }

    // A flattened tree of ten thousand folders of ten files each, whose items the page finds by the index of each
    // folder's item, which it lists again only as folders open and close.
    constexpr uint32_t kFiles = 10;
    PrLayoutNode files = section(ui, ui.div(pair).flex1().minW(0), "Flattened tree");
    UiElement actions = ui.div(files).flexRow().gap(8);
    PrFormaButtonStyle small{.size = PrFormaSize_Small};
    PrLayoutNode openAll = prFormaButton(ui.handle(), actions, {.key = 1, .label = "Open all"}, small);
    PrLayoutNode closeAll = prFormaButton(ui.handle(), actions, {.key = 2, .label = "Close all"}, small);
    bool expand = prFormaActivated(ui.handle(), openAll);
    bool collapse = prFormaActivated(ui.handle(), closeAll);
    PrLayoutNode tree = prFormaFlatTree(ui.handle(), ui.div(files).h(312), {.name = "Files", .virtualized = true});
    PrUiVirtualList* items = prFormaVirtualList(ui.handle(), tree);
    auto relist = [&] {
        uint32_t at = 0;
        for (uint32_t d = 0; d < kFolders; ++d) {
            m.caches->folderStarts[d] = at;
            at += 1 + (m.caches->folderShown[d] ? kFiles : 0);
        }
        m.caches->foldersListed = true;
        return at;
    };
    if (expand || collapse) {
        for (uint32_t d = 0; d < kFolders; ++d)
            m.folderOpen[d] = m.caches->folderShown[d] = expand;
        prUiVirtualListReset(items, relist());
    }
    if (!m.caches->foldersListed)
        relist();
    uint32_t count = m.caches->folderStarts[kFolders - 1] + 1 + (m.caches->folderShown[kFolders - 1] ? kFiles : 0);
    window = prUiVirtualListWindow(ui.ui(), items, count);
    uint32_t toggled = kFolders;
    for (uint32_t i = window.first; i < window.end; ++i) {
        // The folder whose item is the last at or before `i`.
        uint32_t low = 0;
        uint32_t high = kFolders;
        while (high - low > 1) {
            uint32_t middle = low + (high - low) / 2;
            if (m.caches->folderStarts[middle] <= i)
                low = middle;
            else
                high = middle;
        }
        uint32_t d = low;
        bool folder = i == m.caches->folderStarts[d];
        uint32_t file = i - m.caches->folderStarts[d] - 1;
        uint64_t key = folder ? d + 1 : (uint64_t(d + 1) << 32 | (file + 1));
        bool was = m.folderOpen[d];
        PrLayoutNode item = prFormaFlatTreeItem(ui.handle(), tree, {
            .key = key,
            .index = i,
            .parent = folder ? kPrUiVirtualListNone : m.caches->folderStarts[d],
            .depth = folder ? 0u : 1u,
            .label = folder ? format("Folder {}", d + 1) : format("File {}.{}", d + 1, file + 1),
            .icon = PrIconKind(folder ? PrIconKind_Folder : PrIconKind_File),
            .open = folder ? &m.folderOpen[d] : nullptr,
            .selected = key == m.treeFile,
        });
        if (prFormaActivated(ui.handle(), item))
            m.treeFile = key;
        if (folder && m.folderOpen[d] != was)
            toggled = d;
    }
    // A folder that opened or closed lists its files or takes them out from the next round, whose list it splices.
    if (toggled != kFolders) {
        bool opened = m.folderOpen[toggled];
        m.caches->folderShown[toggled] = opened;
        prUiVirtualListSplice(items, m.caches->folderStarts[toggled] + 1, opened ? 0 : kFiles, opened ? kFiles : 0);
        relist();
    }

    // A table of events, made from their index, in the order of their time or its reverse.
    constexpr uint32_t kEvents = 100000;
    static const PrStringView kLevels[] = {"Info", "Info", "Info", "Warning", "Error"};
    static const PrStringView kSources[] = {"auth", "billing", "search", "storage", "mail", "render"};
    static const PrStringView kMessages[] = {
        "Request served",
        "Cache missed; fetched from the origin",
        "Retrying after a timeout",
        "Session renewed",
        "Quota at 80 percent of its limit",
        "Index rebuilt in the background, with every shard checked against its manifest",
    };
    PrLayoutNode events = section(ui, page, "Table");
    PrLayoutNode go = prFormaButton(ui.handle(), row(ui, events), {.label = "Go to the newest"}, small);
    bool newest = prFormaActivated(ui.handle(), go);
    PrLayoutNode table = prFormaTable(ui.handle(), ui.div(events).h(360), {.name = "Events", .virtualized = true});
    PrLayoutNode head = prFormaTableRow(ui.handle(), prFormaTableHeader(ui.handle(), table), {});
    PrLayoutNode time = prFormaTableHead(ui.handle(), head,
        {.key = 1, .label = "Time", .sortable = true, .sort = PrFormaSort(m.eventOrder)});
    bool sorted = prFormaActivated(ui.handle(), time);
    if (sorted)
        m.eventOrder = m.eventOrder == PrFormaSort_Ascending ? PrFormaSort_Descending : PrFormaSort_Ascending;
    prFormaTableHead(ui.handle(), head, {.key = 2, .label = "Level"});
    prFormaTableHead(ui.handle(), head, {.key = 3, .label = "Source"});
    prFormaTableHead(ui.handle(), head, {.key = 4, .label = "Message"});
    PrLayoutNode body = prFormaTableBody(ui.handle(), table);
    bool descending = m.eventOrder == PrFormaSort_Descending;
    PrUiVirtualList* rows = prFormaVirtualList(ui.handle(), body);
    // Each row holds another event once the order turns.
    if (sorted)
        prUiVirtualListReset(rows, kEvents);
    if (newest)
        prUiVirtualListReveal(ui.ui(), rows, descending ? 0 : kEvents - 1);
    window = prUiVirtualListWindow(ui.ui(), rows, kEvents);
    for (uint32_t k = window.first; k < window.end; ++k) {
        uint32_t i = descending ? kEvents - 1 - k : k;
        uint64_t mixed = prHashMixKeys(i, 0x6576656e74);
        PrLayoutNode row = prFormaTableRow(ui.handle(), body, {.key = i + 1, .index = k});
        uint32_t seconds = i * 7;
        prFormaTableCell(ui.handle(), row, {
            .key = 1,
            .text = format("{:02}:{:02}:{:02}", seconds / 3600 % 24, seconds / 60 % 60, seconds % 60),
            .numeric = true,
        });
        prFormaTableCell(ui.handle(), row, {.key = 2, .text = kLevels[mixed % countOf(kLevels)]});
        prFormaTableCell(ui.handle(), row, {.key = 3, .text = kSources[(mixed >> 8) % countOf(kSources)]});
        prFormaTableCell(ui.handle(), row, {.key = 4, .text = kMessages[(mixed >> 16) % countOf(kMessages)]});
    }

    // A select, a combobox and a command menu of a hundred thousand options, made from their index, of which the
    // combobox and the menu show those whose numbers hold their text, which the page lists again as the text changes.
    PrLayoutNode options = section(ui, page, "Options");
    UiElement controls = ui.div(options).flexRow().gap(16).w(uiFull());
    PrLayoutNode portField = prFormaField(ui.handle(), ui.div(controls).w(240).node(), {.label = "Port"});
    String chosenPort = format("Port {}", m.port + 1);
    PrFormaSelect select{.value = chosenPort, .virtualized = true, .chosen = m.port};
    PrLayoutNode ports = prFormaSelect(ui.handle(), portField, select);
    if (ports != kPrLayoutNodeNone) {
        window = prUiVirtualListWindow(ui.ui(), prFormaVirtualList(ui.handle(), ports), kOptions);
        auto port = [&](uint32_t i) {
            String label = format("Port {}", i + 1);
            PrFormaSelectOption option{.key = i + 1, .index = i, .label = label, .selected = i == m.port};
            if (prFormaActivated(ui.handle(), prFormaSelectOption(ui.handle(), ports, option)))
                m.port = i;
        };
        if (window.held < window.first)
            port(window.held);
        for (uint32_t i = window.first; i < window.end; ++i)
            port(i);
        if (window.held != kPrUiVirtualListNone && window.held >= window.end)
            port(window.held);
    }
    PrLayoutNode ticketField = prFormaField(ui.handle(), ui.div(controls).w(240).node(), {.label = "Ticket"});
    PrFormaTextChange change{};
    PrFormaCombobox combobox{.text = m.ticket, .placeholder = "Search by number", .virtualized = true};
    PrLayoutNode tickets = prFormaCombobox(ui.handle(), ticketField, combobox, &change);
    if (change.changed) {
        copyText(change.text, m.ticket, sizeof(m.ticket));
        m.caches->ticketCount = matchNumbers(m.ticket, m.caches->ticketMatches);
    }
    if (tickets != kPrLayoutNodeNone) {
        bool all = m.ticket[0] == 0;
        uint32_t suggested = all ? kOptions : m.caches->ticketCount;
        window = prUiVirtualListWindow(ui.ui(), prFormaVirtualList(ui.handle(), tickets), suggested);
        for (uint32_t i = window.first; i < window.end; ++i) {
            uint32_t number = all ? i + 1 : m.caches->ticketMatches[i];
            String label = format("{}", number);
            PrFormaComboboxOption option{.key = number, .index = i, .label = label, .selected = label == m.ticket};
            if (prFormaActivated(ui.handle(), prFormaComboboxOption(ui.handle(), tickets, option))) {
                copyText(label, m.ticket, sizeof(m.ticket));
                m.caches->ticketCount = matchNumbers(m.ticket, m.caches->ticketMatches);
            }
        }
        if (suggested == 0)
            prFormaComboboxEmpty(ui.handle(), tickets, "No ticket");
    }
    PrLayoutNode menu = ui.div(options).w(448).maxW(uiFull()).node();
    PrFormaCommand command{
        .text = m.fileText,
        .placeholder = "Open a file by number…",
        .name = "Files",
        .height = 240,
        .virtualized = true,
    };
    PrLayoutNode opens = prFormaCommand(ui.handle(), menu, command, &change);
    if (change.changed) {
        copyText(change.text, m.fileText, sizeof(m.fileText));
        m.caches->fileCount = matchNumbers(m.fileText, m.caches->fileMatches);
    }
    bool every = m.fileText[0] == 0;
    uint32_t matched = every ? kOptions : m.caches->fileCount;
    window = prUiVirtualListWindow(ui.ui(), prFormaVirtualList(ui.handle(), opens), matched);
    for (uint32_t i = window.first; i < window.end; ++i) {
        uint32_t number = every ? i + 1 : m.caches->fileMatches[i];
        PrLayoutNode item = prFormaCommandItem(ui.handle(), opens, {
            .key = number,
            .index = i,
            .label = format("file-{}.txt", number),
            .icon = PrIconKind_File,
        });
        if (prFormaActivated(ui.handle(), item))
            m.opened = number;
    }
    if (matched == 0)
        prFormaCommandEmpty(ui.handle(), opens, "No file");
    if (m.opened != 0)
        prFormaText(ui.handle(), options, {.text = format("Opened file-{}.txt", m.opened), .muted = true});

    // A transcript of messages, made from their index, which follows its end as the user sends more.
    static const PrStringView kLines[] = {
        "Did the build pass?",
        "It did, after the cache warmed up.",
        "Can you look at the flaky test on the layout branch when you have a minute? It fails about once in fifty "
            "runs, always on the first frame.",
        "Sure.",
        "Shipping it.",
    };
    PrLayoutNode chat = section(ui, page, "Transcript");
    PrLayoutNode send = prFormaButton(ui.handle(), row(ui, chat), {.label = "Send a message"}, small);
    bool sends = prFormaActivated(ui.handle(), send);
    if (sends)
        ++m.transcript;
    PrLayoutNode log = prFormaMessageScroller(ui.handle(), ui.div(chat).h(360).flexCol().node(),
        {.name = "Messages", .virtualized = true});
    if (sends)
        prFormaMessageScrollerScrollToEnd(ui.handle(), log, PrUiScrollBehavior_Smooth);
    window = prUiVirtualListWindow(ui.ui(), prFormaVirtualList(ui.handle(), log), m.transcript);
    for (uint32_t i = window.first; i < window.end; ++i) {
        bool mine = i % 3 == 1;
        uint64_t mixed = prHashMixKeys(i, 0x63686174);
        PrLayoutNode at = prFormaMessageScrollerRow(ui.handle(), log, {.key = i + 1, .index = i});
        PrLayoutNode content = prFormaMessage(ui.handle(), at, {
            .end = mine,
            .avatar = mine ? PrStringView() : PrStringView("Grace Hopper"),
        });
        PrFormaBubbleVariant variant = mine ? PrFormaBubbleVariant_Primary : PrFormaBubbleVariant_Secondary;
        PrStringView line = kLines[mixed % countOf(kLines)];
        prFormaBubble(ui.handle(), content, {.variant = variant, .end = mine, .text = format("{} ({})", line, i + 1)});
    }
}

void pageTree(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Tree", "Items in a hierarchy whose branches open and close, as the files of a project.");
    UiElement column = ui.div(section(ui, page, "Project")).flexCol().gap(12).maxW(280);
    PrLayoutNode tree = prFormaTree(ui.handle(), column, {.name = "Project"});
    projectFiles(m, ui, tree, 0, 3);
    prFormaText(ui.handle(), column, {.text = format("Selected: {}", kProjectFiles[m.file].name), .muted = true});

    // A repository's branches, under a heading for each place that they are. The branch that is checked out is the
    // current item. A branch's detail is the one that it tracks, its badge how far it has moved from that one, and its
    // mark says that another worktree has it checked out.
    struct Ref {
        const char* name;
        const char* upstream;
        const char* badge;
        PrFormaTone tone;
        bool elsewhere;
    };
    static const Ref kLocal[] = {
        {"main", "origin/main", "", PrFormaTone_Neutral, false},
        {"topic/search", "origin/topic/search", "2 ahead", PrFormaTone_Accent, false},
        {"release/1.x", "origin/release/1.x", "1 behind", PrFormaTone_Warning, true},
        {"spike/layout", "", "", PrFormaTone_Neutral, false},
    };
    static const char* const kRemote[] = {"origin/main", "origin/topic/search", "origin/release/1.x"};
    // The actions of a branch that is not checked out, which show while the pointer or the focus is on it. Delete does
    // what the second does from the keyboard.
    static const PrFormaTreeAction kActions[] = {
        {.icon = PrIconKind_Branch, .name = "Check out"},
        {.icon = PrIconKind_Trash, .name = "Delete"},
    };
    column = ui.div(section(ui, page, "Headings, the current item, and actions")).flexCol().gap(12).maxW(440);
    PrLayoutNode refs = prFormaTree(ui.handle(), column, {.key = 2, .name = "Branches"});
    PrLayoutNode local =
        prFormaTreeItem(ui.handle(), refs, {.key = 1, .label = "Local", .open = &m.refGroups[0], .heading = true});
    for (uint32_t i = 0; i < countOf(kLocal) && m.refGroups[0]; ++i) {
        if ((m.refsDeleted & (1u << i)) != 0)
            continue;
        const Ref& ref = kLocal[i];
        bool out = m.ref == i;
        PrLayoutNode item = prFormaTreeItem(ui.handle(), local, {
            .key = i + 1,
            .label = ref.name,
            .icon = PrIconKind_Branch,
            .detail = ref.upstream,
            .mark = PrIconKind(ref.elsewhere ? PrIconKind_Worktree : PrIconKind_None),
            .badge = ref.badge,
            .badgeTone = ref.tone,
            .selected = m.refSelected == i,
            .current = out,
            .actions = kActions,
            .actionCount = out ? 0 : uint32_t(countOf(kActions)),
        });
        if (prFormaActivated(ui.handle(), item))
            m.refSelected = i;
        uint32_t acted = prFormaTreeItemActed(ui.handle(), item);
        if (acted == 0)
            m.ref = i;
        else if (!out && (acted == 1 || UiElement(&ui, item).keyPressed(PrAppKey_Delete)))
            m.refsDeleted |= 1u << i;
    }
    PrLayoutNode remote =
        prFormaTreeItem(ui.handle(), refs, {.key = 2, .label = "Remote", .open = &m.refGroups[1], .heading = true});
    for (uint32_t i = 0; i < countOf(kRemote) && m.refGroups[1]; ++i) {
        uint32_t at = countOf(kLocal) + i;
        PrLayoutNode item = prFormaTreeItem(ui.handle(), remote,
            {.key = i + 1, .label = kRemote[i], .icon = PrIconKind_Branch, .selected = m.refSelected == at});
        if (prFormaActivated(ui.handle(), item))
            m.refSelected = at;
    }
    UiElement status = ui.div(column).flexRow().itemsCenter().gap(12);
    prFormaText(ui.handle(), status, {.text = format("Checked out: {}", kLocal[m.ref].name), .muted = true});
    if (m.refsDeleted != 0 &&
            prFormaActivated(ui.handle(), prFormaButton(ui.handle(), status, {.label = "Restore branches"},
                {.variant = PrFormaButtonVariant_Secondary, .size = PrFormaSize_Small})))
        m.refsDeleted = 0;
}

void pageReorder(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Reorder", "Rows that the user drags into another order, or moves with Alt and the arrow keys.");
    static const char* const kTasks[] = {
        "Write the release notes", "Review the open pull requests", "Update the dependencies", "Tag the release",
        "Announce it",
    };
    static_assert(countOf(kTasks) == countOf(Model{}.tasks));
    const PrFormaTokens& t = *prFormaTokensAt(ui.handle(), page);
    UiElement list = ui.div(section(ui, page, "Tasks")).flexCol().maxW(420).rounded(t.sizes.radius).border(1)
        .borderColor(t.colors.border).overflowHidden();
    // A row that moves, by a drop or a key, goes from `from` to `to`, and those between close up behind it.
    uint32_t from = countOf(kTasks);
    uint32_t to = 0;
    for (uint32_t i = 0; i < countOf(kTasks); ++i) {
        uint32_t task = m.tasks[i];
        // Keyed by its task, so that focus goes with a row that moves.
        UiElement row = ui.div(list, task + 1).flexRow().itemsCenter().gap(8).h(36).px(8).focusable().cursorGrab()
            .semantics(PrSemanticNodeDesc{.role = PrSemanticRole_ListItem, .name = kTasks[task]});
        if (i + 1 < countOf(kTasks))
            row.borderB(1).borderColor(t.colors.border);
        if (row.hovered())
            row.bg(t.colors.hover);
        // The ring of the focused row lies within it, as the list clips what is outside its rows.
        if (row.focusVisible())
            row.z(1).outline(2, t.colors.focusRing, -2);
        prFormaIcon(ui.handle(), ui.div(row).shrink0().textColor(t.colors.textMuted).hideSemantics(),
            {.icon = PrIconKind_DotsV, .size = 14});
        ui.div(row).flex1().minW(0).truncate().text(kTasks[task]);
        uint32_t dropped = prFormaReorder(ui.handle(), row, {.list = 1, .index = i});
        if (dropped != kPrFormaReorderNone) {
            from = dropped;
            to = i;
        } else if (i > 0 && row.keyPressed(PrAppKey_Up, PrAppModifierFlag_Alt, true)) {
            from = i;
            to = i - 1;
        } else if (i + 1 < countOf(kTasks) && row.keyPressed(PrAppKey_Down, PrAppModifierFlag_Alt, true)) {
            from = i;
            to = i + 1;
        }
    }
    if (from < countOf(kTasks)) {
        uint32_t task = m.tasks[from];
        for (; from < to; ++from)
            m.tasks[from] = m.tasks[from + 1];
        for (; from > to; --from)
            m.tasks[from] = m.tasks[from - 1];
        m.tasks[to] = task;
    }
}

void pageChart(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Chart", "Values of a few series across categories, as bars, lines or areas, on one axis.");
    static const PrStringView kMonths[] = {"January", "February", "March", "April", "May", "June"};
    static const double kDesktop[] = {186, 305, 237, 73, 209, 214};
    static const double kMobile[] = {80, 200, 120, 190, 130, 140};
    static const double kTablet[] = {42, 61, 55, 38, 70, 66};
    static const double kRevenue[] = {12400, 18100, 15350, 21900, 19800, 26400};
    const PrFormaChartSeries visitors[] = {
        {.label = "Desktop", .values = kDesktop, .color = 0},
        {.label = "Mobile", .values = kMobile, .color = 1},
        {.label = "Tablet", .values = kTablet, .color = 2},
    };
    const PrFormaChartSeries revenue[] = {{.label = "Revenue", .values = kRevenue, .color = 0}};
    struct Sample {
        const char* title;
        PrFormaChart chart;
    };
    PrFormaChart base{
        .name = "Visitors",
        .categories = kMonths,
        .categoryCount = countOf(kMonths),
        .series = visitors,
        .seriesCount = 2,
    };
    PrFormaChart bars = base;
    bars.key = 1;
    PrFormaChart stack = base;
    stack.key = 2;
    stack.seriesCount = 3;
    stack.stacked = true;
    PrFormaChart line = base;
    line.key = 3;
    line.kind = PrFormaChartKind_Line;
    PrFormaChart area = base;
    area.key = 4;
    area.kind = PrFormaChartKind_Area;
    area.seriesCount = 3;
    area.stacked = true;
    PrFormaChart single{
        .key = 5,
        .kind = PrFormaChartKind_Area,
        .name = "Revenue",
        .categories = kMonths,
        .categoryCount = countOf(kMonths),
        .series = revenue,
        .seriesCount = 1,
        .height = 180,
    };
    const Sample samples[] = {
        {"Bars", bars},
        {"Stacked bars", stack},
        {"Lines", line},
        {"Stacked areas", area},
        {"One series, in thousands", single},
    };
    for (const Sample& sample : samples)
        prFormaChart(ui.handle(), section(ui, page, sample.title), sample.chart);
}

void pageMessageScroller(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Message scroller",
        "A conversation that scrolls, and follows its end as messages arrive while the user reads there.");
    if (m.chatCount == 0 && m.chatEarlier == 0) {
        for (const ChatLine& line : kChatOpening)
            m.chat[m.chatCount++] = line;
    }
    // The other side's messages, each streaming in a word at a time.
    PrLayoutNode conversation = section(ui, page, "Conversation");
    // The page builds again when the next word or message arrives, as the time is not among the model's bytes.
    PrClockTime origin = prUiTimelineOrigin(ui.ui());
    double now = ui.time() - origin;
    bool incoming = m.chatIncoming;
    prFormaSwitch(ui.handle(), ui.div(conversation).mb(12).node(),
        {.value = &m.chatIncoming, .label = "Messages from the other side"});
    if (m.chatIncoming && !incoming)
        m.chatNext = now;
    if (!m.chatIncoming && m.chatStream != 0)
        streamChat(m, true, now);
    if (m.chatIncoming) {
        if (now >= m.chatNext)
            streamChat(m, false, now);
        prUiRequestMotionAt(ui.ui(), page, prClockTimeAfter(origin, m.chatNext));
    }
    PrColor border = prFormaTokensAt(ui.handle(), page)->colors.border;
    UiElement frame = ui.div(conversation).flexCol().h(440).maxW(560).border(1)
        .borderColor(border).rounded(12).overflowHidden();
    PrLayoutNode log = prFormaMessageScroller(ui.handle(), ui.div(frame).flex1().minH(0).node(),
        {.name = "Messages", .busy = m.chatStream != 0});
    if (m.chatEarlier < countOf(kChatEarlier)) {
        PrLayoutNode more = prFormaMessageScrollerHistory(ui.handle(), log, kChatLoadKey);
        PrLayoutNode load = prFormaButton(ui.handle(), more, {.label = "Load earlier messages"},
            {.variant = PrFormaButtonVariant_Ghost, .size = PrFormaSize_Small});
        // The older messages go before the others, which keep their place on the screen.
        if (prFormaActivated(ui.handle(), load)) {
            uint32_t left = uint32_t(countOf(kChatEarlier)) - m.chatEarlier;
            uint32_t room = uint32_t(countOf(m.chat)) - m.chatCount;
            uint32_t loads = left < 2 ? left : 2;
            loads = loads < room ? loads : room;
            for (uint32_t i = m.chatCount; i > 0; --i)
                m.chat[i - 1 + loads] = m.chat[i - 1];
            for (uint32_t i = 0; i < loads; ++i)
                m.chat[loads - 1 - i] = kChatEarlier[m.chatEarlier + i];
            m.chatCount += loads;
            m.chatEarlier += loads;
        }
    }
    // Today's messages follow the date, after the older ones that load.
    uint32_t index = 0;
    for (uint32_t i = 0; i < m.chatCount; ++i) {
        if (m.chat[i].key == kChatOpening[0].key) {
            PrLayoutNode date = prFormaMessageScrollerRow(ui.handle(), log, {.key = kChatDateKey, .index = index++});
            prFormaMarker(ui.handle(), date, {.text = "Today", .variant = PrFormaMarkerVariant_Separator});
        }
        PrLayoutNode at = prFormaMessageScrollerRow(ui.handle(), log, {.key = m.chat[i].key, .index = index++});
        chatMessage(ui, at, m.chat[i]);
    }

    // The composer: a message and the button that sends it, as Enter does.
    PrLayoutNode composer = prFormaInputGroup(ui.handle(), ui.div(frame).p(12).node(), {});
    PrFormaTextChange change{};
    PrLayoutNode field = prFormaTextField(ui.handle(), composer, {.text = m.draft, .placeholder = "Write a message"}, &change);
    if (change.changed)
        copyText(change.text, m.draft, sizeof(m.draft));
    PrLayoutNode actions = prFormaInputAddon(ui.handle(), composer, {.side = PrFormaSide_End});
    PrFormaButtonStyle primary{.variant = PrFormaButtonVariant_Primary, .size = PrFormaSize_Small};
    PrLayoutNode send = prFormaButton(ui.handle(), actions,
        {.label = "Send", .icon = PrIconKind_ArrowRight, .iconOnly = true}, primary);
    bool sends = prFormaActivated(ui.handle(), send) || prUiKeyPressed(ui.ui(), field, PrAppKey_Enter, 0);
    // What the user sends shows at once, where the conversation follows again.
    if (sends && m.draft[0] != 0) {
        addChat(m, m.draft, true);
        m.draft[0] = 0;
        prFormaMessageScrollerScrollToEnd(ui.handle(), log, PrUiScrollBehavior_Smooth);
    }
}

void pageMessage(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Message", "A row of a conversation, with its sender's avatar, a header, and a footer.");
    UiElement column = ui.div(section(ui, page, "Messages")).flexCol().gap(20).maxW(520);
    PrLayoutNode first = prFormaMessage(ui.handle(), column,
        {.key = 1, .header = "Ada Lovelace", .avatar = "Ada Lovelace"});
    prFormaBubble(ui.handle(), first,
        {.variant = PrFormaBubbleVariant_Secondary, .text = "The engine might compose elaborate pieces of music."});
    PrLayoutNode mine = prFormaMessage(ui.handle(), column, {.key = 2, .end = true});
    prFormaBubble(ui.handle(), mine, {
        .end = true,
        .text = "Of any degree of complexity?",
        .reactions = "2",
        .reactionsIcon = PrIconKind_Star,
        .reactionsName = "Reactions: 2 stars",
    });
    prFormaText(ui.handle(), prFormaMessageFooter(ui.handle(), mine), {.text = "Delivered", .muted = true});

    // A group: the earlier messages leave the room of the avatar that the last shows.
    PrLayoutNode group = prFormaMessageGroup(ui.handle(), column, 3);
    static const char* const kLines[] = {"First, the tables.", "Then the operations.", "And then, the notes."};
    for (uint32_t i = 0; i < countOf(kLines); ++i) {
        bool last = i + 1 == countOf(kLines);
        PrLayoutNode content = prFormaMessage(ui.handle(), group, {
            .key = i + 1,
            .header = i == 0 ? PrStringView("Grace Hopper") : PrStringView(),
            .avatar = last ? PrStringView("Grace Hopper") : PrStringView(),
            .avatarRoom = !last,
        });
        prFormaBubble(ui.handle(), content, {.variant = PrFormaBubbleVariant_Secondary, .text = kLines[i]});
    }
    PrLayoutNode failed = prFormaMessage(ui.handle(), column, {.key = 4, .end = true});
    prFormaBubble(ui.handle(), failed,
        {.variant = PrFormaBubbleVariant_Danger, .end = true, .text = "This message could not be sent."});
    PrFormaButtonStyle ghost{.variant = PrFormaButtonVariant_Ghost, .size = PrFormaSize_Small};
    prFormaButton(ui.handle(), prFormaMessageFooter(ui.handle(), failed), {.label = "Try again"}, ghost);
}

void pageBubble(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Bubble", "The surface of a message, in each look.");
    UiElement column = ui.div(section(ui, page, "Variants")).flexCol().gap(10).maxW(520);
    struct Sample {
        const char* text;
        PrFormaBubbleVariant variant;
        bool end;
    };
    const Sample samples[] = {
        {"Primary, as the user's own messages.", PrFormaBubbleVariant_Primary, true},
        {"Secondary, a neutral fill.", PrFormaBubbleVariant_Secondary, false},
        {"Muted, lower emphasis.", PrFormaBubbleVariant_Muted, false},
        {"Tinted, a soft accent.", PrFormaBubbleVariant_Tinted, true},
        {"Outline, framed by a border.", PrFormaBubbleVariant_Outline, false},
        {"Danger, as a message that failed.", PrFormaBubbleVariant_Danger, true},
        {
            "Ghost, with no frame, as an assistant's answer, which takes the whole width of the conversation.",
            PrFormaBubbleVariant_Ghost, false,
        },
    };
    for (uint32_t i = 0; i < countOf(samples); ++i) {
        const Sample& sample = samples[i];
        prFormaBubble(ui.handle(), column,
            {.key = i + 1, .variant = sample.variant, .end = sample.end, .text = sample.text});
    }
    PrLayoutNode open = prFormaBubble(ui.handle(), column, {
        .key = 20,
        .variant = PrFormaBubbleVariant_Outline,
        .text = "A bubble that opens the photo it shows",
        .pressable = true,
    });
    if (prFormaActivated(ui.handle(), open))
        m.ran = "Opened the photo";
    const char* ran = m.ran != nullptr ? m.ran : "nothing";
    prFormaText(ui.handle(), column, {.text = format("Ran: {}", ran), .muted = true});
}

void pageAttachment(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Attachment", "A file that a message carries, with how its upload goes and the actions on it.");
    struct Sample {
        const char* title;
        const char* description;
        PrFormaAttachmentState state;
        PrIconKind icon;
        const PrTextureSource* image;
        const char* opened;                 // what opening it ran, for one that opens
    };
    const Sample samples[] = {
        {"report.pdf", "PDF, 2.4 MB", PrFormaAttachmentState_Done, PrIconKind_File, nullptr, "Previewed report.pdf"},
        {
            "sunset.png", "PNG, 320 × 200", PrFormaAttachmentState_Done, PrIconKind_Image, m.picture,
            "Previewed sunset.png",
        },
        {"notes.txt", "Uploading, 64%", PrFormaAttachmentState_Uploading, PrIconKind_File, nullptr, nullptr},
        {"survey.csv", "Processing", PrFormaAttachmentState_Processing, PrIconKind_Chart, nullptr, nullptr},
        {
            "holiday.png", "Upload failed: the file is too large", PrFormaAttachmentState_Error, PrIconKind_Image, nullptr,
            nullptr,
        },
    };
    PrFormaButtonStyle ghost{.variant = PrFormaButtonVariant_Ghost, .size = PrFormaSize_Small};
    PrLayoutNode files = section(ui, page, "Files");
    UiElement column = ui.div(files).flexCol().gap(8).maxW(420);
    for (uint32_t i = 0; i < countOf(samples); ++i) {
        const Sample& sample = samples[i];
        if ((m.attachments & (1u << i)) == 0)
            continue;
        String preview = format("Preview {}", sample.title);
        PrLayoutNode item = prFormaAttachment(ui.handle(), column, {
            .key = i + 1,
            .title = sample.title,
            .description = sample.description,
            .icon = sample.icon,
            .image = sample.image,
            .state = sample.state,
            .open = sample.opened != nullptr ? PrStringView(preview) : PrStringView(),
        });
        if (prFormaAttachmentOpened(ui.handle(), item))
            m.ran = sample.opened;
        PrLayoutNode actions = prFormaAttachmentActions(ui.handle(), item);
        PrLayoutNode remove = prFormaButton(ui.handle(), actions,
            {.label = format("Remove {}", sample.title), .icon = PrIconKind_Close, .iconOnly = true}, ghost);
        if (prFormaActivated(ui.handle(), remove))
            m.attachments &= ~(1u << i);
    }
    UiElement status = ui.div(files).flex().itemsCenter().gap(12).mt(12);
    const char* ran = m.ran != nullptr ? m.ran : "nothing";
    prFormaText(ui.handle(), status, {.text = format("Ran: {}", ran), .muted = true});
    constexpr uint32_t kAll = (1u << countOf(samples)) - 1;
    if (m.attachments != kAll) {
        PrLayoutNode restore = prFormaButton(ui.handle(), status, {.label = "Restore"}, ghost);
        if (prFormaActivated(ui.handle(), restore))
            m.attachments = kAll;
    }

    // A row of them across, their media above their names, which scrolls where it is too narrow for them.
    PrLayoutNode row = prFormaAttachmentGroup(ui.handle(), ui.div(section(ui, page, "Group")).maxW(420).node(),
        {.name = "Attached files"});
    for (uint32_t i = 0; i < countOf(samples); ++i) {
        const Sample& sample = samples[i];
        prFormaAttachment(ui.handle(), row, {
            .key = i + 1,
            .title = sample.title,
            .description = sample.description,
            .icon = sample.icon,
            .image = sample.image,
            .state = sample.state,
            .size = PrFormaSize_Small,
            .vertical = true,
        });
    }
}

void pageMarker(Model&, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Marker", "A line of status or a note among content, or a date that separates a conversation.");
    UiElement column = ui.div(section(ui, page, "Variants")).flexCol().gap(16).maxW(520);
    prFormaMarker(ui.handle(), column, {.key = 1, .text = "Syncing completed", .icon = PrIconKind_Check});
    prFormaMarker(ui.handle(), column, {.key = 2, .text = "Running tests", .status = true, .busy = true});
    prFormaMarker(ui.handle(), column,
        {.key = 3, .text = "Conversation compacted", .icon = PrIconKind_Info, .variant = PrFormaMarkerVariant_Border});
    prFormaMarker(ui.handle(), column, {.key = 4, .text = "Yesterday", .variant = PrFormaMarkerVariant_Separator});
}

void pageTrace(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Trace", "The steps that an agent takes, which open into what they did.");
    UiElement column = ui.div(section(ui, page, "Steps")).flexCol().maxW(520);
    PrLayoutNode trace = prFormaTrace(ui.handle(), column, {.name = "Steps"});
    prFormaTraceLine(ui.handle(), trace, {
        .key = 1,
        .title = "Searched the code for the scroller",
        .description = "12 files",
        .icon = PrIconKind_Search,
    });

    PrLayoutNode edit = prFormaTraceLine(ui.handle(), trace, {
        .key = 2,
        .title = "Edited forma_trace.cpp",
        .description = "+120 -4",
        .icon = PrIconKind_Script,
        .open = &m.steps[0],
    });
    if (m.steps[0]) {
        PrLayoutNode detail = prFormaTraceDetail(ui.handle(), edit);
        ui.div(detail).text("Added the lines of a trace, which open into their detail.");
    }

    // A step under way opens into the steps within it.
    PrLayoutNode test = prFormaTraceLine(ui.handle(), trace, {
        .key = 3,
        .title = "Running the tests",
        .status = PrFormaTraceStatus_Running,
        .open = &m.steps[1],
    });
    if (m.steps[1]) {
        PrLayoutNode steps = prFormaTrace(ui.handle(), prFormaTraceDetail(ui.handle(), test), {.name = "Tests"});
        prFormaTraceLine(ui.handle(), steps,
            {.key = 1, .title = "Built 153 programs", .description = "48s", .icon = PrIconKind_Check});
        prFormaTraceLine(ui.handle(), steps,
            {.key = 2, .title = "Running 7020 test cases", .status = PrFormaTraceStatus_Running});
    }

    PrLayoutNode lint = prFormaTraceLine(ui.handle(), trace, {
        .key = 4,
        .title = "Failed to lint the change",
        .description = "2 problems",
        .status = PrFormaTraceStatus_Error,
        .open = &m.steps[2],
    });
    if (m.steps[2]) {
        PrLayoutNode detail = prFormaTraceDetail(ui.handle(), lint);
        ui.div(detail).text("pages.cpp:2258: line is 127 columns, past 120");
        ui.div(detail).text("pages.h:116: comment beside code starts at column 37, not 50");
    }
    prFormaTraceLine(ui.handle(), trace,
        {.key = 5, .title = "Commit the change", .icon = PrIconKind_Branch, .status = PrFormaTraceStatus_Pending});
    PrLayoutNode docs = prFormaTraceLine(ui.handle(), trace, {
        .key = 6,
        .title = "Read the guide to traces",
        .icon = PrIconKind_Link,
        .pressable = true,
    });
    if (prFormaActivated(ui.handle(), docs))
        m.ran = "Opened the guide";
    const char* ran = m.ran != nullptr ? m.ran : "nothing";
    prFormaText(ui.handle(), ui.div(column).mt(12).node(), {.text = format("Ran: {}", ran), .muted = true});
}

void pageQuestionnaire(Model& m, UiBuilder& ui, PrLayoutNode page) {
    heading(ui, page, "Questionnaire", "Questions asked one at a time, which the user steps through and submits.");
    UiElement column = ui.div(section(ui, page, "Survey")).flexCol().gap(12).maxW(480);
    PrFormaButtonStyle outline{.variant = PrFormaButtonVariant_Secondary};
    if (m.submitted) {
        prFormaText(ui.handle(), column, {.text = "Thank you. Your answers were submitted."});
        if (prFormaActivated(ui.handle(), prFormaButton(ui.handle(), column, {.label = "Start over"}, outline))) {
            m.submitted = false;
            m.surveyAt = 0;
            for (uint32_t i = 0; i < countOf(m.answers); ++i) {
                m.answers[i] = 0;
                m.skips[i] = false;
            }
            m.remarks[0] = 0;
        }
        return;
    }
    PrLayoutNode survey = prFormaQuestionnaire(ui.handle(), column, {
        .name = "Survey",
        .item = &m.surveyAt,
        .count = uint32_t(countOf(m.answers)),
        .shortcuts = PrFormaQuestionnaireShortcuts_Letters,
    });
    switch (m.surveyAt) {
        case 0: {
            PrLayoutNode q = prFormaQuestion(ui.handle(), survey, {
                .key = 1,
                .title = "Which language do you write most?",
                .description = "Required.",
                .chosen = &m.answers[0],
                .required = true,
            });
            static const char* const kLanguages[] = {"C", "C++", "Rust", "Swift"};
            for (const char* language : kLanguages)
                prFormaQuestionChoice(ui.handle(), q, {.label = language});
            break;
        }
        case 1: {
            PrLayoutNode q = prFormaQuestion(ui.handle(), survey, {
                .key = 2,
                .title = "Which platforms do you ship to?",
                .description = "Required. Choose all that apply.",
                .error = "Choose at least one platform.",
                .chosen = &m.answers[1],
                .multiple = true,
                .required = true,
            });
            prFormaQuestionChoice(ui.handle(), q, {.label = "macOS"});
            prFormaQuestionChoice(ui.handle(), q, {.label = "Windows"});
            prFormaQuestionChoice(ui.handle(), q, {.label = "Linux"});
            prFormaQuestionChoice(ui.handle(), q, {.label = "Consoles", .disabled = true});
            prFormaQuestionChoice(ui.handle(), q, {.label = "The web"});
            break;
        }
        case 2: {
            PrLayoutNode q = prFormaQuestion(ui.handle(), survey, {
                .key = 3,
                .title = "How did you hear about us?",
                .description = "Optional.",
                .chosen = &m.answers[2],
                .skipped = &m.skips[2],
            });
            static const char* const kSources[] = {"A friend", "A search", "A conference"};
            for (const char* source : kSources)
                prFormaQuestionChoice(ui.handle(), q, {.label = source});
            break;
        }
        default: {
            PrLayoutNode q = prFormaQuestion(ui.handle(), survey, {
                .key = 4,
                .title = "Anything else we should know?",
                .description = "Optional.",
                .chosen = &m.answers[3],
                .skipped = &m.skips[3],
            });
            PrFormaTextChange change{};
            prFormaQuestionInput(ui.handle(), q, {.text = m.remarks, .placeholder = "Your remarks"}, &change);
            if (change.changed)
                copyText(change.text, m.remarks, sizeof(m.remarks));
            break;
        }
    }
    if (prFormaQuestionnaireActions(ui.handle(), survey))
        m.submitted = true;
}

} // namespace forma_features
