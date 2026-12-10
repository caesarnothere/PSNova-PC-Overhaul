#include "nova_menu.h"
#include "nova_actions.h"
#include "nova_layout.h"

#include "nova_world.h"
#include "overlay.h"
#include "settings.h"
#include <SDL3/SDL.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint64_t display_frames(void);
extern int window_touch(int *x, int *y);

enum { TAB_COUNT = 5, SETTINGS_ROW_LIMIT = 512, LIST_SLOTS = 32, SLOT_VECTOR_LIMIT = 1024, MENU_START = 0x0008, MENU_UP = 0x0010, MENU_RIGHT = 0x0020,
       MENU_DOWN = 0x0040, MENU_LEFT = 0x0080, MENU_L = 0x0100, MENU_R = 0x0200, MENU_CROSS = 0x4000 };
static const struct {
    enum NovaAction action;
    unsigned tab, row, command;
} shortcuts[] = {
    {NOVA_INVENTORY, 0, 0, 1}, {NOVA_EQUIPMENT, 0, 1, 2},
    {NOVA_JOURNAL, 1, 0, 3}, {NOVA_STATUS, 2, 0, 5}
};

static pthread_mutex_t menu_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint_fast64_t menu_seen;
static atomic_uint_fast64_t tutorial_seen;
static atomic_uint_fast64_t advance_seen;
// The story or portrait box shows its page arrow (Cast_ScrollIcon1..4 under Cast_scrollicon, ui_field's
// message window) while its line waits for the player; a timed radio line in the field never shows it.
static atomic_uint_fast64_t advance_wait_seen;
// Nova's event scripts stop for the player with WaitKey (command 0x81f8a258): the script runner, r0 of
// 0x8180d696 once a frame, then holds +0x455 with +0x444 = 1 until its input bits +0x1c carry bit 0 or 1
// without bit 2 (0x8180d696 sets +0x459 and the command ends). SkipKey (0x81f8a3d0) arms the same wait with
// a label at +0x440 that a key jumps to (0x8180b852): a timed part the key cuts short. Radio lines are timed
// and never wait. A wait without a label is the game waiting for the player, whatever shows it: a story or
// portrait box over a closed world or in the field, a scene without a box. The left button and Enter answer
// it as the pad's confirm does, where no window adapter takes them first.
static atomic_uint_fast64_t runner_seen, key_wait_seen;
static struct {
    uint64_t request_frame;
    bool requested;
} key_wait;
static void request_key(void);
// Adapter lines (nova-prompt, nova-panel, nova-settings, ...): in tests and in every PC-profile run, so
// a player's log tells which screen each press reached.
static bool menu_log(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("NOVA_PC_MENU_TEST") || getenv("NOVA_PC_INPUT_LOG");
    return on;
}
// Test aid: NOVA_PC_TEST_TOUCH_ONLY leaves the lists without their adapter, so a click on a row takes the
// path of a screen no adapter covers (the game's touch) and a run can see the game answer it.
static bool touch_only_test(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("NOVA_PC_TEST_TOUCH_ONLY") != NULL;
    return on;
}
static atomic_uint_fast64_t settings_seen;
enum AdvanceScreen { STORY_BOX, PORTRAIT_BOX, QUEST_RESULT };
static struct {
    uint32_t object;
    uint32_t phase;
    unsigned tab, row;
    SDL_Scancode key_owned[sizeof shortcuts / sizeof shortcuts[0]];
    SDL_Scancode confirm_owned;
    bool click_owned;
    // The selected tab's row count as the game's own step (0x819388f8) counts it: 2 on most tabs, 3 on
    // System, 1 on Story before the Release_Promise story point. Learned by a probe step each frame.
    uint32_t count_object;
    unsigned count_tab, rows;
    bool probe;
    struct {
        uint32_t object;
        uint64_t frame;
        unsigned tab, row, initial_command;
        bool active, confirm, opening;
    } request;
} menu;
static struct {
    uint32_t object;
    uint64_t frame;
    unsigned selected;
    unsigned request;
    bool ready, can_continue, confirm;
} title;
static struct {
    uint32_t object;
    unsigned page, pages;
    unsigned request;
    unsigned focus;
} tutorial;
static struct {
    uint32_t object;
    enum AdvanceScreen screen;
    bool requested;
    uint64_t pending_cross;
} advance;
// Settings-style lists share one stock base class (list vtable +0x08 = 0x815f2711).
// Subclasses keep the base row vector, focus and input contract. Where each row sits comes
// from the live layout tree: the list's layout group is +0x94, its row slots +0x1ec..+0x1f0,
// one layout part per slot (key +0x8c) showing the row at +0xa4, whose index is +0x20
// (0x815f45b2 builds the slots, 0x815f2674 reads the focused row the same way).
enum ListAction { LIST_FOCUS, LIST_CONFIRM, LIST_DECREASE, LIST_INCREASE };
// A value row's part has the value box Cast_Base1 (Cast_BaseActive1 while focused) with the arrows
// Cast_Arrow1 left of it and Cast_Arrow2 right of it; the arrows show on the focused row only. Button
// Settings has a second box, Cast_Base2 between Cast_Arrow3 and Cast_Arrow4 (3rd Person): the game picks
// the box with L and R and lights it Cast_BaseActive1 or 2 (value_column), then the arrows step it.
static struct {
    uint32_t list;
    uint64_t request_frame, column_frame;
    int row, requested, count;
    int column, column_presses;  // the box a value click is for; L/R presses spent reaching it
    enum ListAction after_focus;  // a two-box row's value click waits for the focus: its box is lit only then
    bool paired;                  // the click is for a row with two boxes
    uint64_t paired_frame;        // when it was made: the lit box is waited for a few frames
    enum ListAction action;
    bool sent;
    bool values;  // the rows carry value arrows: a click on the row body only focuses it
} options = {.requested = -1};
// One scene can hold many lists (the quest gate registers nine at once); the oldest drops out.
static uint32_t live_lists[LIST_SLOTS];
// The message window: vtable 0x824088e8 (a shop's "You do not have any attachments." with one
// button) and its subclass 0x82408970 (the gate's Yes/No), the same input handler 0x816514b4 and
// focus methods. Focus +0x124, button count +0x118, buttons at +0x11c (0x60 each, enabled byte
// +0x5c). Command 0 confirms the focused button, 8..0x14 move the focus. The base constructor
// (0x81650434) and destructor (0x81650660), which every window of the family runs, report it; many
// screens keep one built in the background, so the prompt is the newest live one ready for input.
// Its layout part is group +0x94, key +0x98; button N is the cast Cast_ButtonFrame0N, or
// Cast_ButtonFrame_Active0N while it has the focus.
enum { PROMPT_TYPE = 0x82408970u, PROMPT_BASE = 0x824088e8u, PROMPT_BUTTONS = 4, PROMPT_LIVE = 16,
       TITLE_ENTRIES = 0x823ad738u };
static uint32_t live_prompts[PROMPT_LIVE];  // oldest first
static struct {
    uint32_t object;
    uint64_t request_frame;
    int requested;
    bool confirm, sent;
    int step;  // -1 or +1: the amount window's stepper, sent as left / right until the window takes it
    uint64_t step_frame;
} prompt = {.requested = -1};
static atomic_uint_fast64_t prompt_seen;
// The pop-up choice menu (Items: Deposit to Storage / Discard): vtable 0x82408760, input handler
// 0x81648154. Ready at +0x4 == 4, choice count +0x184, focus +0x198, choices +0x18c (0x20 each).
// Command 0 confirms, 1 cancels, 8/0x11 and 9/0x12 step the focus with its own animation.
// Its layout part is group +0x94, key +0x9c: the frame Cast_UseTabBase1, the focus bar
// Cast_ActiveBase and one text TextBox_FreewordN per choice. The PC moves the focus by setting it
// one short of the wanted choice and letting the stock down step run.
enum { CHOICE_TYPE = 0x82408760u, CHOICE_LIMIT = 8 };
static struct {
    uint32_t object;
    uint64_t request_frame;
    int requested;
    bool confirm, sent;
} choice = {.requested = -1};
static atomic_uint_fast64_t choice_seen;
// Button windows that are not message windows: the main menu's Save ("Your play data up to this point
// will be saved."), the field's "Finish the quest and return to base?" and others of the same look. They
// are drawn by the common window layout (group 0x23) but driven by their screen, not by a scene widget,
// so the adapter reads them from the layout alone: a shown part with Cast_ButtonFrame0N buttons, the
// focus being the button whose Cast_ButtonFrame_Active0N is shown. The mouse steps the focus with the
// menu's D-pad, one press at a time, and confirms with the menus' own button.
enum { PANEL_BUTTONS = 4, PANEL_PARTS = 256, PANEL_SETTLE = 12, PANEL_AFTER_PROMPT = 30 };
static struct {
    uint32_t part;
    int count, focus, step_focus;
    bool vertical;
    NovaRect buttons[PANEL_BUTTONS];
    int requested;
    bool confirm;
    uint64_t request_frame, step_frame, since;
} panel = {.requested = -1};
static atomic_uint_fast64_t panel_seen;
// The command help bar: the button hints at the top right of menu screens ("□ Lock", "SELECT Sort").
// 0x8194b36e updates it once a frame. Its layout group is +0x3c, its state +0xc (2 while shown), its
// hint set +0x28 (below 0x118) into the table *(+0x2c): 0xe0 bytes a set, 0x10 bytes a hint, the
// button code at +0, ending with code 0 (0x8194ac0a). Hint N's layout part key is +0x58 + N * 0xc
// (-1: none); the part holds Cast_Space, Cast_Button (the glyph, framed by the code) and
// TextBox_Detail. A click on a hint presses that button for one frame.
enum { HELP_BARS = 4, HELP_HINTS = 14 };
static struct {
    uint32_t object[HELP_BARS];
    uint64_t frame[HELP_BARS];
    uint32_t press;  // pad bits a click asked for
    uint32_t held;
    uint64_t held_until;
} help_bar;

// The pad button of a hint's button code; 0 for a code that stands for more than one button.
static uint32_t hint_button(uint32_t code)
{
    // Checked against the glyphs on screen (Items, Equip Weapons, Storage); other codes stay with the
    // pad. Code 2 is the menus' back button ("Return"): Cross, or Circle with Confirm button = Cross.
    switch (code) {
    case 2:
        return nova_menu_back_button();
    case 3:
        return 0x1000;  // triangle
    case 4:
        return 0x8000;  // square
    case 6:
        return 0x0001;  // SELECT
    default:
        return 0;
    }
}

// A list's screen may carry, in the list's own layout group, a strip of category icons that L/R
// step through (Items: Cast_IconBase1..N, the lit one marked by Cast_IconBaseActive) and a pager
// (Cast_Arrow1 and Cast_Arrow2 beside TextBox_Num1/TextBox_Num2). A click on an icon steps L/R
// until the marker sits on it; a pager arrow moves the focus a page back or on.
enum { STRIP_LIMIT = 12 };
static struct {
    int requested, pressed_lit;
    uint64_t request_frame, press_frame;
} strip = {.requested = -1};
// Skill Board (Class Counter): a 4 x 4 board of slots (ui_class parts with Cast_set and Cast_ComboEffect1)
// and one cursor part (Cast_CursorEffect1) that the D-pad moves a slot at a time; the game answers neither
// touch nor list commands there (empty slots took no clicks, W/A/S/D moved the cursor). A
// click on a slot walks the cursor there with the D-pad and confirms it, as a list row's click does.
enum { GRID_LIMIT = 32, GRID_SETTLE = 2, GRID_PRESSES = 16 };
static struct {
    NovaRect cells[GRID_LIMIT];
    unsigned count;
    NovaRect cursor;
    bool found;
    int requested;
    uint64_t request_frame, press_frame;
    float last_x, last_y;
    unsigned still, presses;
} grid = {.requested = -1};

// Stepping a screen's own focus with the pad: a press, then at least one frame up so the next press is an
// edge, and the next step as soon as the screen has moved its marker (the strip and the button windows move
// it on the frame of the press). A press the screen did not take is repeated after STEP_RETRY frames.
enum { STEP_GAP = 2, STEP_RETRY = 8 };

// Mouse targets of the screens on show, rebuilt once a frame from the live layout tree on the
// guest's input read (nova_menu_pad) and hit-tested by the window thread. Rectangles are on
// Nova's 960 x 544 canvas. A screen element the adapter cannot find in the tree has no target:
// the mouse leaves it alone and the keyboard still works.
enum TargetKind {
    TARGET_PROMPT = 1, TARGET_ROW, TARGET_DECREASE, TARGET_INCREASE, TARGET_TITLE,
    TARGET_HELP_CLOSE, TARGET_HELP_PREVIOUS, TARGET_HELP_NEXT, TARGET_HELP_PAGE,
    TARGET_ADVANCE, TARGET_TAB, TARGET_MENU_ROW, TARGET_CHOICE, TARGET_STRIP, TARGET_PAGE_PREVIOUS,
    TARGET_PAGE_NEXT, TARGET_HINT, TARGET_BUTTON, TARGET_STEP, TARGET_PANEL, TARGET_CELL,
    // Not an adapter's control: a click here goes to the game's own touch (scene_touch_targets, and help
    // bar hints whose button the adapter does not know). Index: the hint's button code, 0 for a scene part,
    // TOUCH_CONTROL for a control the game reads from the panel itself (control_touch_targets).
    TARGET_TOUCH,
};
enum { TOUCH_CONTROL = -1 };
enum { TARGET_LIMIT = 128 };
struct Target {
    NovaRect rect;
    enum TargetKind kind;
    int index;
    int column;  // a value row's box: 0 the first (Cast_Base1), 1 the second (Cast_Base2)
    bool paired;  // a value arrow of a row with two boxes
};
static struct Target targets[TARGET_LIMIT];
static unsigned target_count;
// A click on a live list whose rows were not in the target set that frame (the list is found again
// each frame, and a frame of the scene's rebuild may miss it): the click is tried again on the next
// frames' targets. Seen losing the same Camera Settings click on Beta 2 (60c) and Beta 3.
static struct {
    float x, y;
    uint64_t frame;
    bool pending;
} late_click;
// Screens without an adapter for all they show. The last resort is the Vita's front panel: a left press that no adapter takes, on a shown part of
// a screen open to input now, goes to the game as a touch (scene_touch_targets), and so does a press on a
// help bar hint with a button the adapter does not know. Screens that read the panel answer it themselves (the
// quest gate's map took touches); others ignore it (Items), and the
// press then does nothing, as before. In a load, a fade or a scene no screen is open to input, so a click there
// stays nobody's and the game cannot keep it for the next screen (why the PC profile stopped passing clicks).
static struct {
    uint64_t timestamp;
    bool pass;
} touch_pass;
static atomic_uint_fast64_t touch_seen;
// A press passed to a control the game reads from the panel (TOUCH_CONTROL): until its release the pointer
// drags that control, and hovering the rows under it does not move the list's focus.
static bool control_drag;
// A model view: the character editor and the Makeover Shop show the character under a camera legend
// ("SELECT Camera": Tab, Camera Reset) and turn it with the right stick, which keyboard and mouse do not
// have there. The left button held on the empty screen turns it: the drag's
// motion becomes the right stick for as long as the mouse moves.
static atomic_uint_fast64_t view_seen;
static struct {
    bool active;
    float last_x, last_y, dx, dy;
} view_drag;
// The last scene node a scene manager routed (nova_menu_route), for the coverage lines of test runs.
static char scene_name[48];

static void add_target(enum TargetKind kind, int index, const NovaRect *rect)
{
    if (target_count < TARGET_LIMIT)
        targets[target_count++] = (struct Target){*rect, kind, index, 0, false};
}

// The topmost target of these kinds under the pointer. Caller holds menu_lock.
static struct {
    int screen, kind, index;
} hovered = {-1, -1, -1};

// True when a motion brings the pointer onto a target it was not on before, on this screen.
static bool hover_entered(int screen, const struct Target *target)
{
    const int kind = target ? (int)target->kind : -1, index = target ? target->index : -1;
    const bool entered = target && (hovered.screen != screen || hovered.kind != kind || hovered.index != index);
    hovered.screen = screen;
    hovered.kind = kind;
    hovered.index = index;
    return entered;
}

static float target_area(const struct Target *target)
{
    return (target->rect.right - target->rect.left) * (target->rect.bottom - target->rect.top);
}

// The smallest target of these kinds under the pointer, the latest one on a tie: a control inside a larger
// zone (an icon over a row whose cast reaches up to it) wins over the zone. Caller holds menu_lock.
static const struct Target *hit_target(float x, float y, enum TargetKind first, enum TargetKind last)
{
    const struct Target *best = NULL;
    for (unsigned i = target_count; i-- > 0;)
        if (targets[i].kind >= first && targets[i].kind <= last && nova_layout_inside(&targets[i].rect, x, y) &&
            (!best || target_area(&targets[i]) < target_area(best)))
            best = &targets[i];
    return best;
}

// Controls the PC HUD draws itself, not the game: the quest result's "Enter Continue" button and the
// help window's key hint over its close label. The overlay reports where it drew each one in window
// points, after keeping it inside the visible picture, and a click there counts.
static struct {
    float left, top, right, bottom;
    uint64_t frame;
} hud_controls[NOVA_HUD_CONTROLS];

void nova_menu_hud_control(int control, float left, float top, float right, float bottom)
{
    if (control < 0 || control >= NOVA_HUD_CONTROLS)
        return;
    pthread_mutex_lock(&menu_lock);
    hud_controls[control].left = left;
    hud_controls[control].top = top;
    hud_controls[control].right = right;
    hud_controls[control].bottom = bottom;
    hud_controls[control].frame = display_frames();
    pthread_mutex_unlock(&menu_lock);
}

// Caller holds menu_lock.
static bool hud_control_hit(int control, float x, float y)
{
    const uint64_t frame = hud_controls[control].frame;
    return frame && display_frames() - frame <= 2 && x >= hud_controls[control].left && x < hud_controls[control].right &&
           y >= hud_controls[control].top && y < hud_controls[control].bottom;
}

enum { TUTORIAL_CLOSE = 1, TUTORIAL_PREVIOUS, TUTORIAL_NEXT };

static bool enabled(void)
{
    if (!nova_world_enabled())
        return false;
    char mode[8];
    return strcmp(settings_str("input_mode", "auto", mode, sizeof mode), "pad") != 0;
}

static bool seen_within(atomic_uint_fast64_t *source, uint64_t frames)
{
    const uint64_t seen = atomic_load_explicit(source, memory_order_acquire);
    return seen && display_frames() - seen <= frames;
}

static bool recently_seen(atomic_uint_fast64_t *source)
{
    return seen_within(source, 2);
}

// The window thread routes pointer and keys to the screen the guest last read input on. The guest
// may skip a few presented frames between reads (a busy or unpaced frame); the pad read checks every
// request again, so a wider window only keeps input from falling through between two reads.
enum { EVENT_WINDOW = 8, REQUEST_LIFE = EVENT_WINDOW + 6 };

int nova_menu_touch_pass(const SDL_Event *event)
{
    pthread_mutex_lock(&menu_lock);
    const bool pass = touch_pass.pass && touch_pass.timestamp == event->button.timestamp;
    touch_pass.pass = false;
    pthread_mutex_unlock(&menu_lock);
    return pass;
}

int nova_menu_owns_input(void)
{
    return recently_seen(&menu_seen) || recently_seen(&tutorial_seen) || recently_seen(&settings_seen) ||
           recently_seen(&prompt_seen) || recently_seen(&choice_seen) || recently_seen(&panel_seen);
}

// An event scene over a closed world: a conversation, or a cut scene with or without a box, which the game
// skips with SELECT. A script runner ticks and no window adapter has the screen. A box was required before,
// and a camera scene between two lines had none: only Tab skipped it.
int nova_menu_scene(void)
{
    return !nova_world_active() && !nova_menu_owns_input() &&
           (recently_seen(&advance_seen) || seen_within(&runner_seen, EVENT_WINDOW));
}

void nova_menu_cancel(void)
{
    pthread_mutex_lock(&menu_lock);
    menu.request.active = false;
    menu.click_owned = false;
    memset(menu.key_owned, 0, sizeof menu.key_owned);
    menu.confirm_owned = SDL_SCANCODE_UNKNOWN;
    title.request = 0;
    tutorial.request = 0;
    tutorial.focus = 0;
    advance.requested = false;
    advance.pending_cross = 0;
    key_wait.requested = false;
    options.requested = -1;
    pthread_mutex_unlock(&menu_lock);
}

int nova_tutorial_focus(void)
{
    pthread_mutex_lock(&menu_lock);
    const int focus = recently_seen(&tutorial_seen) ? (int)tutorial.focus : -1;
    pthread_mutex_unlock(&menu_lock);
    return focus;
}

int nova_result_ready(void)
{
    pthread_mutex_lock(&menu_lock);
    const bool ready = advance.screen == QUEST_RESULT && recently_seen(&advance_seen);
    pthread_mutex_unlock(&menu_lock);
    return ready;
}

static bool tutorial_action_enabled(unsigned action)
{
    return action == TUTORIAL_CLOSE ||
           (action == TUTORIAL_PREVIOUS && tutorial.page > 0) ||
           (action == TUTORIAL_NEXT && tutorial.page + 1 < tutorial.pages);
}

static void request(unsigned tab, unsigned row, bool confirm, unsigned initial_command)
{
    menu.request.frame = display_frames();
    menu.request.tab = tab;
    menu.request.row = row;
    menu.request.confirm = confirm;
    menu.request.opening = initial_command != 0;
    menu.request.initial_command = initial_command;
    menu.request.object = initial_command ? 0 : menu.object;
    menu.request.active = true;
}

// The row count of a main menu tab, when the game's step has counted it for the menu on screen; 0 before.
// Caller holds menu_lock.
static unsigned menu_rows(unsigned tab)
{
    return menu.count_object == menu.object && menu.count_tab == tab ? menu.rows : 0u;
}

// Settings lists keep every row in the vector at +0x1dc/+0x1e0, hidden rows
// included. The stock focus call 0x815f3870 counts only rows whose +0x95 is
// clear, so the adapter addresses the same visible rows.
static uint32_t settings_item(uint32_t list, int row, int *visible)
{
    const uint32_t begin = RD32(list + 0x1dcu), end = RD32(list + 0x1e0u);
    int count = 0;
    uint32_t found = 0;
    if (begin && end > begin && end - begin <= SETTINGS_ROW_LIMIT * 4u && !((end - begin) & 3u)) {
        for (uint32_t at = begin; at < end; at += 4u) {
            const uint32_t item = RD32(at);
            if (!item || RD8(item + 0x95u))
                continue;
            if (count == row)
                found = item;
            ++count;
        }
    }
    if (visible)
        *visible = count;
    return found;
}

static bool guest_vtable(uint32_t object)
{
    const uint32_t type = object ? RD32(object) : 0;
    return type >= 0x82000000u && type < 0x8246c000u && !(type & 3u);
}

static bool list_family(uint32_t list)
{
    return guest_vtable(list) && RD32(RD32(list) + 0x08u) == 0x815f2711u &&
           RD32(RD32(list) + 0x10u) == 0x815f2fedu;
}

// 0x815e761e is the scene dispatcher's own test: +0x31 set and bit 0 of +0x90 clear.
static bool list_accepts_input(uint32_t list)
{
    return list_family(list) && RD32(list + 4u) == 5u && RD8(list + 0x31u) && !(RD32(list + 0x90u) & 1u);
}

// Rows are positions among the shown items, as the focus call 0x815f3870 counts them: page
// +0x1c0 times page size +0x1b8 plus the slot. An item's own +0x20 (what 0x815f2674 returns)
// equals its position in Settings, but not in sorted lists such as Items.
static int list_position(uint32_t list, uint32_t slot)
{
    const uint32_t page_size = RD32(list + 0x1b8u), page = RD32(list + 0x1c0u);
    if (!page_size)
        return (int)slot;
    if (page_size > LIST_SLOTS || page > 0x10000u)
        return -1;
    return (int)(page * page_size + slot);
}

// The row slots on screen: the vector +0x1ec..+0x1f0, of which the focus call 0x815f3870 addresses
// one page, +0x1b8 slots. The vector can hold more entries than that: the Shield Shop's item list
// keeps 85 of them for a ten-row page, so the page bounds the walk, not the vector.
static unsigned list_slots(uint32_t list, uint32_t *slots)
{
    const uint32_t begin = RD32(list + 0x1ecu), end = RD32(list + 0x1f0u), page_size = RD32(list + 0x1b8u);
    *slots = begin;
    if (!begin || end <= begin || ((end - begin) & 3u) || end - begin > SLOT_VECTOR_LIMIT * 4u)
        return 0;
    const unsigned count = (end - begin) / 4u;
    return page_size && page_size < count ? page_size : count;
}

// The focused row: the position of the focused slot +0x1bc.
static int list_focus(uint32_t list)
{
    uint32_t slots;
    const unsigned count = list_slots(list, &slots);
    const uint32_t slot = RD32(list + 0x1bcu);
    if (!count || count > LIST_SLOTS || slot >= count)
        return -1;
    return RD32(RD32(slots + slot * 4u) + 0xa4u) ? list_position(list, slot) : -1;
}

static void forget_list(uint32_t list)
{
    unsigned kept = 0;
    for (unsigned i = 0; i < LIST_SLOTS; ++i)
        if (live_lists[i] && live_lists[i] != list)
            live_lists[kept++] = live_lists[i];
    while (kept < LIST_SLOTS)
        live_lists[kept++] = 0;
}

// The newest list is the one the player opened last. Caller holds menu_lock.
static void remember_list(uint32_t list)
{
    if (!list_family(list) || live_lists[LIST_SLOTS - 1] == list)
        return;
    forget_list(list);
    unsigned used = 0;
    while (used < LIST_SLOTS && live_lists[used])
        ++used;
    if (used == LIST_SLOTS) {
        memmove(live_lists, live_lists + 1, (LIST_SLOTS - 1) * sizeof live_lists[0]);
        used = LIST_SLOTS - 1;
    }
    live_lists[used] = list;
    if (menu_log())
        fprintf(stderr, "nova-list remember frame=%" PRIu64 " list=%08" PRIx32 " type=%08" PRIx32 "\n",
                display_frames(), list, RD32(list));
}

// Scene managers (8165ca98 r0) switch between named scene nodes (class 0x82407990) kept in
// +0x88..+0x8c; the node on screen is +0x98, the one being switched to +0x9c. A node's widgets
// are +0x24..+0x28, the vector the scene dispatcher 815e6d24 walks. Some screens (Items) build
// their list after the switch and show it without 815f3628, so the nodes are looked at each frame.
enum { SCENE_NODE = 0x82407990u, MANAGER_LIMIT = 8 };
static uint32_t managers[MANAGER_LIMIT];

static void remember_manager(uint32_t manager)
{
    for (unsigned i = 0; i < MANAGER_LIMIT; ++i)
        if (managers[i] == manager)
            return;
    memmove(managers + 1, managers, (MANAGER_LIMIT - 1) * sizeof managers[0]);
    managers[0] = manager;
}

static bool choice_ready(uint32_t object)
{
    const uint32_t count = object ? RD32(object + 0x184u) : 0;
    return object && RD32(object) == CHOICE_TYPE && RD32(object + 4u) == 4u && count >= 1u &&
           count <= CHOICE_LIMIT && RD32(object + 0x198u) < count;
}

// Caller holds menu_lock. A list not yet known joins as the newest; known ones keep their order.
// The ready choice menu of the scenes on show, if any, becomes choice.object.
static void scan_scene_lists(void)
{
    uint32_t ready_choice = 0;
    for (unsigned m = 0; m < MANAGER_LIMIT && managers[m]; ++m)
        for (uint32_t at = 0x98u; at <= 0x9cu; at += 4u) {
            const uint32_t node = RD32(managers[m] + at);
            if (!node || (node & 3u) || RD32(node) != SCENE_NODE)
                continue;
            const uint32_t widgets = RD32(node + 0x24u), end = RD32(node + 0x28u);
            if (!widgets || (widgets & 3u) || end < widgets || end - widgets > 64u * 4u)
                continue;
            for (uint32_t w = widgets; w < end; w += 4u) {
                const uint32_t list = RD32(w);
                if (choice_ready(list))
                    ready_choice = list;
                if (!list_family(list))
                    continue;
                bool known = false;
                for (unsigned i = 0; i < LIST_SLOTS && !known; ++i)
                    known = live_lists[i] == list;
                if (!known)
                    remember_list(list);
            }
        }
    if (ready_choice != choice.object) {
        if (menu_log())
            fprintf(stderr, "nova-choice frame=%" PRIu64 " object=%08" PRIx32 " count=%u\n", display_frames(),
                    ready_choice, ready_choice ? RD32(ready_choice + 0x184u) : 0u);
        choice.object = ready_choice;
        choice.requested = -1;
    }
}

// Caller holds menu_lock. Hover only moves the focus; a click or Enter also confirms.
static void request_choice(int index, bool confirm)
{
    if (!choice_ready(choice.object) || index < 0 || index >= (int)RD32(choice.object + 0x184u))
        return;
    if (!confirm && (index == (int)RD32(choice.object + 0x198u) || (choice.requested >= 0 && choice.confirm)))
        return;
    choice.requested = index;
    choice.confirm = confirm;
    choice.sent = false;
    choice.request_frame = display_frames();
    if (menu_log())
        fprintf(stderr, "nova-choice request frame=%" PRIu64 " index=%d confirm=%d\n", choice.request_frame, index,
                (int)confirm);
}

static bool prompt_object_ready(uint32_t object)
{
    const uint32_t count = object ? RD32(object + 0x118u) : 0;
    return object && guest_vtable(object) && RD32(object + 4u) == 5u &&
           count >= 1u && count <= PROMPT_BUTTONS && RD32(object + 0x124u) < count && RD32(object + 0x11cu);
}

// The prompt the player sees: the newest one, ready for input.
static bool prompt_ready(void)
{
    return prompt_object_ready(prompt.object);
}

// Caller holds menu_lock. Once a frame: the newest live window that takes input becomes the prompt.
static void pick_prompt(void)
{
    uint32_t newest = 0;
    for (int i = PROMPT_LIVE - 1; i >= 0 && !newest; --i)
        if (prompt_object_ready(live_prompts[i]))
            newest = live_prompts[i];
    if (newest != prompt.object) {
        if (menu_log())
            fprintf(stderr, "nova-prompt frame=%" PRIu64 " object=%08" PRIx32 " type=%08" PRIx32 " buttons=%u\n",
                    display_frames(), newest, newest ? RD32(newest) : 0u, newest ? RD32(newest + 0x118u) : 0u);
        prompt.object = newest;
        prompt.requested = -1;
    }
}

// Caller holds menu_lock. Hover only moves the focus; a click or Enter also confirms.
static void request_prompt(int button, bool confirm)
{
    if (!prompt_ready() || button < 0 || button >= (int)RD32(prompt.object + 0x118u))
        return;
    if (!confirm && (button == (int)RD32(prompt.object + 0x124u) || (prompt.requested >= 0 && prompt.confirm)))
        return;
    prompt.requested = button;
    prompt.confirm = confirm;
    prompt.sent = false;
    prompt.request_frame = display_frames();
    if (menu_log())
        fprintf(stderr, "nova-prompt request frame=%" PRIu64 " button=%d confirm=%d\n",
                prompt.request_frame, button, (int)confirm);
}

void nova_prompt_created(uint32_t object)
{
    pthread_mutex_lock(&menu_lock);
    unsigned at = 0;
    while (at < PROMPT_LIVE && live_prompts[at] && live_prompts[at] != object)
        ++at;
    if (at == PROMPT_LIVE) {  // full: the oldest drops out
        memmove(live_prompts, live_prompts + 1, sizeof live_prompts - sizeof live_prompts[0]);
        at = PROMPT_LIVE - 1;
    }
    live_prompts[at] = object;
    pthread_mutex_unlock(&menu_lock);
}

void nova_prompt_destroyed(uint32_t object)
{
    pthread_mutex_lock(&menu_lock);
    for (unsigned i = 0; i < PROMPT_LIVE; ++i)
        if (live_prompts[i] == object) {
            memmove(live_prompts + i, live_prompts + i + 1, (PROMPT_LIVE - 1 - i) * sizeof live_prompts[0]);
            live_prompts[PROMPT_LIVE - 1] = 0;
            break;
        }
    if (prompt.object == object) {
        prompt.object = 0;
        prompt.requested = -1;
    }
    pthread_mutex_unlock(&menu_lock);
}

static void request_option(int row, enum ListAction action);

static void request_list_click(const struct Target *target)
{
    enum ListAction action = options.values ? LIST_FOCUS : LIST_CONFIRM;
    if (target->kind == TARGET_DECREASE)
        action = LIST_DECREASE;
    else if (target->kind == TARGET_INCREASE)
        action = LIST_INCREASE;
    const bool focus_first = target->paired && action != LIST_FOCUS && target->index != options.row;
    request_option(target->index, focus_first ? LIST_FOCUS : action);
    options.after_focus = focus_first ? action : LIST_FOCUS;
    options.column = target->column;
    options.paired = target->paired;
    options.paired_frame = display_frames();
    options.column_presses = 0;
    options.column_frame = 0;
}

static void request_option(int row, enum ListAction action)
{
    if (action == LIST_FOCUS && (row == options.row || (options.requested >= 0 && options.action != LIST_FOCUS)))
        return;
    options.after_focus = LIST_FOCUS;
    options.paired = false;
    options.requested = row;
    options.action = action;
    options.sent = false;
    options.request_frame = display_frames();
    if (menu_log())
        fprintf(stderr, "nova-settings request frame=%" PRIu64 " row=%d action=%d current=%d\n",
                options.request_frame, row, (int)action, options.row);
}

// Caller holds menu_lock. The newest shown button window, if any, becomes the panel.
static bool find_panel(void)
{
    static uint32_t parts[PANEL_PARTS];
    const unsigned shown = nova_layout_shown_parts(parts, PANEL_PARTS);
    const uint32_t was = panel.part;
    panel.part = 0;
    for (unsigned p = 0; p < shown; ++p) {
        NovaRect buttons[PANEL_BUTTONS];
        int count = 0, focus = -1;
        for (int i = 0; i < PANEL_BUTTONS; ++i) {
            char name[32];
            NovaRect lit;
            snprintf(name, sizeof name, "Cast_ButtonFrame%02d", i + 1);
            if (!nova_layout_cast_placed(parts[p], name, &buttons[i]))
                break;
            snprintf(name, sizeof name, "Cast_ButtonFrame_Active%02d", i + 1);
            if (nova_layout_cast(parts[p], name, &lit))
                focus = i;
            count = i + 1;
        }
        if (!count || focus < 0)
            continue;
        panel.part = parts[p];
        panel.count = count;
        panel.focus = focus;
        panel.vertical = count < 2 || buttons[1].top > buttons[0].top + 1.0f;
        memcpy(panel.buttons, buttons, sizeof buttons);
    }
    if (panel.part != was) {
        panel.since = display_frames();
        if (menu_log())
            fprintf(stderr, "nova-panel frame=%" PRIu64 " part=%08" PRIx32 " buttons=%d focus=%d\n", display_frames(),
                    panel.part, panel.part ? panel.count : 0, panel.part ? panel.focus : -1);
        panel.requested = -1;
    }
    return panel.part != 0;
}

// Caller holds menu_lock. Hover only moves the focus; a click or Enter also confirms.
static void request_panel(int button, bool confirm)
{
    if (!panel.part || button < 0 || button >= panel.count)
        return;
    if (!confirm && (button == panel.focus || (panel.requested >= 0 && panel.confirm)))
        return;
    panel.requested = button;
    panel.confirm = confirm;
    panel.request_frame = display_frames();
    panel.step_focus = -2;  // nothing pressed for this request yet: the first step goes at once
    if (menu_log())
        fprintf(stderr, "nova-panel request frame=%" PRIu64 " button=%d confirm=%d focus=%d\n", panel.request_frame,
                button, (int)confirm, panel.focus);
}

// Display-test probes on Nova's 960 x 544 canvas: its corners and centre, and points inside hit
// areas the live layout gave on the test routes (gate list row, prompt Yes, help close, menu tab)
// and the PC HUD's quest result button.
static const int probes[][2] = {{0, 0}, {959, 543}, {480, 272}, {125, 112}, {480, 284}, {886, 133},
                                {900, 522}, {873, 524}};

int nova_display_probe(int index, int *x, int *y)
{
    if (index < 0 || index >= (int)(sizeof probes / sizeof probes[0]))
        return 0;
    *x = probes[index][0];
    *y = probes[index][1];
    return 1;
}

// A probe click arrives here through mouse_to_touch: it must land on the canvas point it was aimed at,
// or nowhere when the picture mode crops that point out of the window.
static int display_probe(const SDL_Event *event, int x, int y)
{
    int px, py, w = 0, h = 0;
    if (!nova_display_probe(event->button.clicks, &px, &py))
        return 1;
    SDL_GetWindowSize(SDL_GetWindowFromID(event->button.windowID), &w, &h);
    const bool in_window = event->button.x >= 0.0f && event->button.y >= 0.0f && event->button.x < (float)w &&
                           event->button.y < (float)h;
    const bool landed = x >= 0 && y >= 0 && x / 2 == px && y / 2 == py;
    const char *verdict = landed && in_window ? "ok" : !in_window && x < 0 ? "cropped" : "FAIL";
    fprintf(stderr, "nova-display-click window=%dx%d probe=%d,%d at=%.1f,%.1f got=%d,%d %s\n", w, h, px, py,
            event->button.x, event->button.y, x < 0 ? x : x / 2, y < 0 ? y : y / 2, verdict);
    return 1;
}

int nova_menu_event(const SDL_Event *event, int x, int y)
{
    if ((event->type == SDL_EVENT_MOUSE_BUTTON_DOWN || event->type == SDL_EVENT_MOUSE_BUTTON_UP) &&
        event->button.which == NOVA_TEST_PROBE_MOUSE)
        return display_probe(event, x, y);
    if (!enabled() || overlay_game_paused() || overlay_dialog_active())
        return 0;
    const bool key_down = event->type == SDL_EVENT_KEY_DOWN;
    const bool key_up = event->type == SDL_EVENT_KEY_UP;
    const bool button_event = event->type == SDL_EVENT_MOUSE_BUTTON_DOWN || event->type == SDL_EVENT_MOUSE_BUTTON_UP;
    const bool secondary = button_event && event->button.button == SDL_BUTTON_RIGHT;
    const bool click = event->type == SDL_EVENT_MOUSE_BUTTON_DOWN && !secondary;
    const bool release = event->type == SDL_EVENT_MOUSE_BUTTON_UP && !secondary;
    const bool motion = event->type == SDL_EVENT_MOUSE_MOTION;
    const bool scroll = event->type == SDL_EVENT_MOUSE_WHEEL;
    if (!(key_down || key_up) && !motion && !scroll &&
        (!button_event || (event->button.button != SDL_BUTTON_LEFT && !secondary) ||
         event->button.which == SDL_TOUCH_MOUSEID))
        return 0;
    const bool live_tutorial = seen_within(&tutorial_seen, EVENT_WINDOW);
    // A window that asks (a prompt, the Incapacitated panel, a choice) answers before the line under it: a
    // radio line that came up over the Scape Doll panel took its clicks.
    const bool live_prompt = !live_tutorial && seen_within(&prompt_seen, EVENT_WINDOW);
    const bool live_panel = !live_tutorial && !live_prompt && seen_within(&panel_seen, EVENT_WINDOW);
    const bool live_choice = !live_tutorial && !live_prompt && !live_panel && seen_within(&choice_seen, EVENT_WINDOW);
    const bool live_advance = !live_tutorial && !live_prompt && !live_panel && !live_choice &&
                              seen_within(&advance_seen, EVENT_WINDOW);
    const bool advance_waits = live_advance && seen_within(&advance_wait_seen, EVENT_WINDOW);
    const bool live_settings = !live_tutorial && !live_advance && !live_prompt && !live_panel && !live_choice &&
                               seen_within(&settings_seen, EVENT_WINDOW);
    const bool live_menu = !live_tutorial && !live_advance && !live_prompt && !live_panel && !live_choice &&
                           !live_settings && seen_within(&menu_seen, EVENT_WINDOW);
    const bool live_wait = seen_within(&key_wait_seen, EVENT_WINDOW);
    const bool from_world = !live_menu && key_down && nova_world_active();
    // The window maps the pointer onto the 1920 x 1088 touch panel; Nova lays out on half of it.
    const float fx = (float)x * 0.5f, fy = (float)y * 0.5f;
    if ((motion || button_event) && getenv("NOVA_PC_MENU_TEST"))
        fprintf(stderr, "nova-pointer frame=%" PRIu64 " event=%s at=%.0f,%.0f tutorial=%d advance=%d prompt=%d choice=%d settings=%d menu=%d\n",
                display_frames(), motion ? "move" : click ? "down" : release ? "up" : "right", fx, fy, live_tutorial, live_advance, live_prompt, live_choice, live_settings, live_menu);
    pthread_mutex_lock(&menu_lock);
    bool consumed = false;
    if (release) {
        control_drag = false;
        view_drag.active = false;
    }
    const bool live_title = title.ready && display_frames() - title.frame <= EVENT_WINDOW;
    const bool menu_input = live_menu && menu.phase == 3 && menu.tab < TAB_COUNT;
    // The game's touch, where no adapter's control is under the pointer and no window of an adapter holds
    // the screen. A scene part counts while the screen takes input (touch_seen); a hint by itself.
    const bool live_touch = seen_within(&touch_seen, EVENT_WINDOW);
    const struct Target *touch = click && x >= 0 ? hit_target(fx, fy, TARGET_TOUCH, TARGET_TOUCH) : NULL;
    if (touch && (live_tutorial || live_advance || live_prompt || live_panel || live_choice || live_title ||
                  (touch->index != TOUCH_CONTROL && hit_target(fx, fy, TARGET_PROMPT, TARGET_CELL)) ||
                  (!touch->index && !live_touch)))
        touch = NULL;
    if (motion && view_drag.active) {
        // Not taken: the pointer still moves; no list row takes the hover meanwhile.
        view_drag.dx += fx - view_drag.last_x;
        view_drag.dy += fy - view_drag.last_y;
        view_drag.last_x = fx;
        view_drag.last_y = fy;
    } else if (key_down || key_up) {
        const SDL_Scancode key = event->key.scancode;
        const bool fresh = key_down && !event->key.repeat &&
                           !(event->key.mod & (SDL_KMOD_ALT | SDL_KMOD_CTRL | SDL_KMOD_GUI));
        // Enter confirms what the screen's own focus is on. Focus moves with the game's D-pad, which the
        // menu scheme puts on W/A/S/D (nova_actions.c); Tab is the game's SELECT on every screen.
        if (key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_KP_ENTER) {
            SDL_Scancode *owned = &menu.confirm_owned;
            if (fresh && !*owned && (live_title || live_tutorial || live_prompt || live_choice || live_settings ||
                                     menu_input || live_advance || live_wait)) {
                *owned = key;
                if (live_prompt) {
                    request_prompt((int)RD32(prompt.object + 0x124u), true);
                } else if (live_choice) {
                    request_choice((int)RD32(choice.object + 0x198u), true);
                } else if (live_tutorial) {
                    tutorial.request = tutorial_action_enabled(tutorial.focus) ? tutorial.focus : TUTORIAL_CLOSE;
                } else if (live_advance && live_wait && nova_world_active()) {
                    request_key();  // in the field the story path would press the pad's cross: a jump
                } else if (live_advance) {
                    advance.requested = true;
                } else if (live_settings) {
                    request_option(options.row, LIST_CONFIRM);
                } else if (live_title) {
                    title.request = title.selected;
                    title.confirm = true;
                } else if (menu_input) {
                    request(menu.tab, menu.row, true, 0);
                } else {
                    request_key();
                }
            }
            consumed = *owned == key;
            if (key_up && consumed)
                *owned = SDL_SCANCODE_UNKNOWN;
        }
        for (unsigned i = 0; !consumed && i < sizeof shortcuts / sizeof shortcuts[0]; ++i) {
            if (!nova_action_matches(shortcuts[i].action, key))
                continue;
            if (fresh && !menu.key_owned[i] && (from_world || menu_input)) {
                request(shortcuts[i].tab, shortcuts[i].row, true, from_world ? shortcuts[i].command : 0);
                menu.key_owned[i] = key;
            }
            consumed = menu.key_owned[i] == key;
            if (key_up && consumed)
                menu.key_owned[i] = SDL_SCANCODE_UNKNOWN;
            break;
        }
        if (key_down && !event->key.repeat && nova_action_matches(NOVA_MENU, key)) {
            menu.request.active = false;
            options.requested = -1;
        }
    } else if (secondary) {
        // Outside the world the right button is Esc: back, No, skip a scene. Its release lets the same Esc
        // go even if the world came back in between. In the world it stays the weapon's button.
        static bool escape_held;
        const bool down = event->type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        if (down ? !nova_world_active() && !escape_held : escape_held) {
            escape_held = down;
            SDL_Event escape = {0};
            escape.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            escape.key.timestamp = SDL_GetTicksNS();
            escape.key.windowID = event->button.windowID;
            escape.key.scancode = SDL_SCANCODE_ESCAPE;
            escape.key.key = SDLK_ESCAPE;
            escape.key.down = down;
            SDL_PushEvent(&escape);
            if (menu_log())
                fprintf(stderr, "nova-menu right-button escape frame=%" PRIu64 " down=%d\n", display_frames(), (int)down);
            consumed = true;
        } else {
            consumed = !nova_world_active();
        }
    } else if (release && menu.click_owned) {
        menu.click_owned = false;
        consumed = true;
    } else if (click && (live_settings || live_choice || live_prompt || live_menu || live_touch) &&
               hit_target(fx, fy, TARGET_HINT, TARGET_BUTTON)) {
        const struct Target *hint = hit_target(fx, fy, TARGET_HINT, TARGET_BUTTON);
        menu.click_owned = true;
        consumed = true;
        help_bar.press = hint->kind == TARGET_BUTTON ? (uint32_t)hint->index : hint_button((uint32_t)hint->index);
        if (menu_log())
            fprintf(stderr, "nova-hint click frame=%" PRIu64 " code=%d buttons=%04" PRIx32 "\n", display_frames(),
                    hint->index, help_bar.press);
    } else if (click && hit_target(fx, fy, TARGET_CELL, TARGET_CELL)) {
        menu.click_owned = true;
        consumed = true;
        grid.requested = hit_target(fx, fy, TARGET_CELL, TARGET_CELL)->index;
        grid.request_frame = display_frames();
        grid.press_frame = 0;
        grid.presses = 0;
        if (menu_log())
            fprintf(stderr, "nova-grid request frame=%" PRIu64 " cell=%d\n", grid.request_frame, grid.requested);
    } else if (click && x >= 0 && seen_within(&view_seen, EVENT_WINDOW) && !live_tutorial && !live_advance &&
               !live_prompt && !live_panel && !live_choice && !hit_target(fx, fy, TARGET_PROMPT, TARGET_TOUCH)) {
        menu.click_owned = true;
        consumed = true;
        view_drag = (typeof(view_drag)){true, fx, fy, 0.0f, 0.0f};
        late_click.pending = false;
        if (menu_log())
            fprintf(stderr, "nova-view drag frame=%" PRIu64 " at=%.0f,%.0f\n", display_frames(), fx, fy);
    } else if (touch) {
        // Not taken: build.py's block lets this press (and only it) through to the front panel; its release
        // lets go of the touch as every release does.
        touch_pass.pass = true;
        touch_pass.timestamp = event->button.timestamp;
        control_drag = touch->index == TOUCH_CONTROL;
        if (menu_log())
            fprintf(stderr, "nova-touch pass frame=%" PRIu64 " code=%d at=%.0f,%.0f scene=%s\n", display_frames(),
                    touch->index, fx, fy, scene_name);
    } else if (live_tutorial) {
        const struct Target *target = hit_target(fx, fy, TARGET_HELP_CLOSE, TARGET_HELP_PAGE);
        if (click) {
            menu.click_owned = true;
            consumed = true;
            const unsigned action = hud_control_hit(NOVA_HUD_HELP_CLOSE, event->button.x, event->button.y) ||
                                            (target && target->kind == TARGET_HELP_CLOSE) ? TUTORIAL_CLOSE :
                                    !target ? 0u :
                                    target->kind == TARGET_HELP_PREVIOUS ? TUTORIAL_PREVIOUS :
                                    target->kind == TARGET_HELP_NEXT ? TUTORIAL_NEXT : 0u;
            if (action && tutorial_action_enabled(action))
                tutorial.request = action;
            if (tutorial.request)
                tutorial.focus = tutorial.request;
        } else if (scroll && target && event->wheel.y) {
            consumed = true;
            const bool next = (event->wheel.y < 0.0f) != (event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED);
            if (next ? tutorial.page + 1u < tutorial.pages : tutorial.page > 0)
                tutorial.request = next ? TUTORIAL_NEXT : TUTORIAL_PREVIOUS;
        }
    } else if (live_advance && !nova_world_active()) {
        if (click) {
            menu.click_owned = true;
            consumed = true;
            advance.requested = true;
        }
    } else if (live_advance) {
        // In the field the left button is the weapon's, unless the line waits for the player: then a click
        // anywhere answers, as on a closed world (the
        // script waits, or the box shows its page arrow: the calls on the base). A timed radio
        // line never waits and keeps the button for the weapon: the captured mouse sits inside its box, and
        // answering it pressed the cross, a jump.
        if (click && (live_wait || advance_waits)) {
            menu.click_owned = true;
            consumed = true;
            if (live_wait)
                request_key();
            else
                advance.requested = true;
        }
    } else if (live_prompt) {
        const struct Target *target = hit_target(fx, fy, TARGET_PROMPT, TARGET_PROMPT);
        const struct Target *step = hit_target(fx, fy, TARGET_STEP, TARGET_STEP);
        bool stepper = false;
        for (unsigned i = 0; i < target_count && !stepper; ++i)
            stepper = targets[i].kind == TARGET_STEP;
        if (click) {
            menu.click_owned = true;
            consumed = true;
        }
        // A click on - or +, or the wheel anywhere while the window has a stepper (up adds one).
        if ((click && step) || (stepper && scroll && event->wheel.y)) {
            const bool up = (event->wheel.y > 0.0f) != (event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED);
            prompt.step = click ? step->index : up ? 1 : -1;
            prompt.step_frame = display_frames();
            consumed = true;
            target = NULL;
        }
        if (motion && !hover_entered(1, target))
            target = NULL;
        if (target && (click || motion))
            request_prompt(target->index, click);
    } else if (live_panel) {
        const struct Target *target = hit_target(fx, fy, TARGET_PANEL, TARGET_PANEL);
        if (click) {
            menu.click_owned = true;
            consumed = true;
        }
        if (motion && !hover_entered(6, target))
            target = NULL;
        if (target && (click || motion))
            request_panel(target->index, click);
    } else if (live_choice) {
        const struct Target *target = hit_target(fx, fy, TARGET_CHOICE, TARGET_CHOICE);
        if (click) {
            menu.click_owned = true;
            consumed = true;
        }
        if (motion && !hover_entered(2, target))
            target = NULL;
        if (target && (click || motion))
            request_choice(target->index, click);
    } else if (live_settings) {
        // A strip icon or a page arrow over a row's zone wins: on Class Counter > Learn Gran Arts a row's
        // area reached the class icons, and a click on an icon confirmed that row.
        const struct Target *target = hit_target(fx, fy, TARGET_ROW, TARGET_INCREASE);
        const struct Target *extra = hit_target(fx, fy, TARGET_STRIP, TARGET_PAGE_NEXT);
        if (target && extra && target_area(extra) <= target_area(target))
            target = NULL;
        else if (target)
            extra = NULL;
        if (click) {
            menu.click_owned = true;
            consumed = true;
        }
        if (extra && click && extra->kind == TARGET_STRIP) {
            strip.requested = extra->index;
            strip.request_frame = display_frames();
            strip.pressed_lit = -2;
            if (menu_log())
                fprintf(stderr, "nova-strip request frame=%" PRIu64 " icon=%d\n", strip.request_frame, extra->index);
        } else if (extra && click && options.count > 0) {
            const int page_size = (int)RD32(options.list + 0x1b8u);
            const int step = extra->kind == TARGET_PAGE_NEXT ? page_size : -page_size;
            int next = options.row + step;
            if (next >= options.count)
                next = options.count - 1;
            if (next < 0)
                next = 0;
            if (page_size > 0 && next / page_size != options.row / page_size)
                request_option(next, LIST_FOCUS);
        }
        if (target && click) {
            late_click.pending = false;
            request_list_click(target);
        } else if (click && !extra) {
            late_click = (typeof(late_click)){fx, fy, display_frames(), true};
        } else if (motion && !control_drag && hover_entered(3, target)) {
            request_option(target->index, LIST_FOCUS);
        }
        if (target && scroll && event->wheel.y) {
            const int direction = (event->wheel.y < 0.0f) != (event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) ? 1 : -1;
            const int next = options.row + direction;
            if (next >= 0 && next < options.count)
                request_option(next, LIST_FOCUS);
            consumed = true;
        }
    } else if (live_title) {
        const struct Target *target = hit_target(fx, fy, TARGET_TITLE, TARGET_TITLE);
        const unsigned row = target ? (unsigned)target->index : 0;
        if (click) {
            menu.click_owned = true;
            consumed = true;
        }
        const bool entered = motion && hover_entered(4, target);
        if (row && (row != 2 || title.can_continue) && (click || (entered && !title.confirm && row != title.selected))) {
            title.request = row;
            title.confirm = click;
        }
    } else if (live_menu && (menu.phase == 3 || menu.phase == 4)) {
        // The selected tab rises above its rows; the other tabs stay at the bottom.
        const struct Target *target = hit_target(fx, fy, TARGET_TAB, TARGET_MENU_ROW);
        const unsigned tab = menu.tab;
        if (click) {
            menu.click_owned = true;
            consumed = true;
        }
        if (motion && !(target && target->kind == TARGET_MENU_ROW))
            hover_entered(5, NULL);
        if (target && target->kind == TARGET_MENU_ROW && tab < TAB_COUNT) {
            const unsigned row = (unsigned)target->index;
            if (scroll && menu_input && event->wheel.y) {
                const bool forward = (event->wheel.y < 0.0f) != (event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED);
                const unsigned next = forward ? menu.row + 1u : menu.row ? menu.row - 1u : menu.row;
                if (next < menu_rows(tab) && next != menu.row)
                    request(tab, next, false, 0);
                consumed = true;
            } else if (row < menu_rows(tab) && (click || (motion && hover_entered(5, target) && row != menu.row &&
                                            (!menu.request.active || !menu.request.confirm)))) {
                request(tab, row, click, 0);
            }
        } else if (target && click && (unsigned)target->index != tab) {
            request((unsigned)target->index, 0, false, 0);
        }
    } else if (live_wait && click) {
        // The script waits for the player and no window adapter has the screen: a scene without a box,
        // a line whose box the story adapter did not see.
        menu.click_owned = true;
        consumed = true;
        request_key();
    }
    pthread_mutex_unlock(&menu_lock);
    static int input_log = -1;
    if (input_log < 0)
        input_log = getenv("NOVA_PC_INPUT_LOG") != NULL;
    if (input_log && ((key_down && !event->key.repeat) || button_event))
        fprintf(stderr, "nova-input frame=%" PRIu64 " %s=%d at=%.0f,%.0f world=%d tutorial=%d advance=%d prompt=%d"
                " panel=%d choice=%d settings=%d menu=%d title=%d taken=%d touch=%d pass=%d\n",
                display_frames(), key_down ? "key" : event->type == SDL_EVENT_MOUSE_BUTTON_DOWN ? "down" : "up",
                key_down ? (int)event->key.scancode : (int)event->button.button, fx, fy, nova_world_active(),
                live_tutorial, live_advance, live_prompt, live_panel, live_choice, live_settings, live_menu, live_title,
                consumed,
                window_touch(&(int){0}, &(int){0}), touch != NULL);
    return consumed;
}

void nova_tutorial_ready(Cpu *cpu)
{
    const uint32_t object = cpu->r[5];
    if (!nova_world_enabled() || !object || RD32(object) != 0x823ffe0cu)
        return;
    const uint32_t start = RD32(object + 0x50u), end = RD32(object + 0x54u);
    pthread_mutex_lock(&menu_lock);
    if (tutorial.object != object || !recently_seen(&tutorial_seen)) {
        tutorial.request = 0;
        tutorial.focus = 0;
        if (menu_log()) {
            fprintf(stderr, "nova-help parts object=%08" PRIx32, object);
            for (uint32_t at = RD32(object + 0x40u); at && at < RD32(object + 0x44u) && at < RD32(object + 0x40u) + 64u; at += 4u)
                fprintf(stderr, " %08" PRIx32 ":%08" PRIx32, RD32(at), RD32(RD32(at) + 0x3ccu));
            fprintf(stderr, "\n");
        }
    }
    tutorial.object = object;
    tutorial.pages = end >= start ? (end - start) / 8u : 0;
    tutorial.page = RD32(object + 0x78u);
    if (tutorial.focus && !tutorial_action_enabled(tutorial.focus))
        tutorial.focus = TUTORIAL_CLOSE;
    atomic_store_explicit(&tutorial_seen, display_frames(), memory_order_release);
    pthread_mutex_unlock(&menu_lock);
}

void nova_tutorial_action(Cpu *cpu, unsigned action)
{
    if (!nova_world_enabled())
        return;
    pthread_mutex_lock(&menu_lock);
    if (tutorial.object == cpu->r[5] && tutorial.request == action && recently_seen(&tutorial_seen)) {
        cpu->r[0] = 1;
        tutorial.request = 0;
        if (menu_log())
            fprintf(stderr, "nova-help frame=%" PRIu64 " page=%u action=%u\n", display_frames(), tutorial.page + 1u, action);
    }
    pthread_mutex_unlock(&menu_lock);
}

static void log_advance(uint32_t object, enum AdvanceScreen screen, const char *path)
{
    static uint32_t logged;
    if (object != logged && menu_log())
        fprintf(stderr, "nova-advance frame=%" PRIu64 " object=%08" PRIx32 " screen=%u path=%s state=%u\n", display_frames(),
                object, (unsigned)screen, path, RD32(object + 8u));
    logged = object;
}

static void confirm_advance(Cpu *cpu, uint32_t object, enum AdvanceScreen screen)
{
    pthread_mutex_lock(&menu_lock);
    log_advance(object, screen, "button");
    const bool same = advance.object == object && advance.screen == screen && recently_seen(&advance_seen);
    if (same && advance.requested && !overlay_is_open() && !overlay_dialog_active()) {
        cpu->r[0] = 1;
        if (menu_log())
            fprintf(stderr, "nova-menu advance frame=%" PRIu64 " screen=%u\n", display_frames(), (unsigned)screen);
    }
    advance.object = object;
    advance.screen = screen;
    advance.requested = false;
    advance.pending_cross = 0;
    atomic_store_explicit(&advance_seen, display_frames(), memory_order_release);
    pthread_mutex_unlock(&menu_lock);
}

static bool dialogue_type(uint32_t object, enum AdvanceScreen *screen)
{
    if (!nova_world_enabled() || !object)
        return false;
    const uint32_t type = RD32(object);
    if (type != 0x8241acecu && type != 0x8241ad44u)
        return false;
    *screen = type == 0x8241ad44u ? PORTRAIT_BOX : STORY_BOX;
    return true;
}

void nova_dialogue_tick(Cpu *cpu)
{
    const uint32_t object = cpu->r[0];
    enum AdvanceScreen screen;
    if (!dialogue_type(object, &screen) || RD32(object + 8u) != 4u || RD8(object + 0x170u))
        return;
    // During scripted conversations the event layer consumes the original
    // confirm/cancel input while the visible box's own button layer is inactive.
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&menu_lock);
    log_advance(object, screen, "event");
    if (advance.object != object || !recently_seen(&advance_seen)) {
        advance.requested = false;
        advance.pending_cross = 0;
    }
    if (advance.requested && !overlay_is_open() && !overlay_dialog_active()) {
        advance.pending_cross = frame;
        if (menu_log())
            fprintf(stderr, "nova-menu story confirm frame=%" PRIu64 "\n", frame);
    }
    advance.object = object;
    advance.screen = screen;
    advance.requested = false;
    atomic_store_explicit(&advance_seen, frame, memory_order_release);
    pthread_mutex_unlock(&menu_lock);
}

void nova_event_key(Cpu *cpu)
{
    const uint32_t runner = cpu->r[0];
    if (!runner || !nova_world_enabled())
        return;
    const uint64_t frame = display_frames();
    if (menu_log() && !seen_within(&runner_seen, EVENT_WINDOW))
        fprintf(stderr, "nova-event runner frame=%" PRIu64 " runner=%08" PRIx32 " world=%d\n", frame, runner,
                nova_world_active());
    atomic_store_explicit(&runner_seen, frame, memory_order_release);
    const bool waits = RD8(runner + 0x455u) && RD32(runner + 0x444u) == 1u;
    const bool skip = RD32(runner + 0x440u) != 0;
    static uint32_t logged_runner;
    static int logged_state = -1;
    const int state = waits ? (skip ? 2 : 1) : 0;
    if (menu_log() && (state != logged_state || (state && runner != logged_runner))) {
        fprintf(stderr, "nova-event wait frame=%" PRIu64 " runner=%08" PRIx32 " state=%s world=%d\n", frame, runner,
                state == 1 ? "key" : state == 2 ? "skip" : "none", nova_world_active());
        logged_state = state;
        logged_runner = runner;
    }
    if (state != 1)
        return;
    pthread_mutex_lock(&menu_lock);
    if (key_wait.requested && frame - key_wait.request_frame <= REQUEST_LIFE && !overlay_is_open() &&
        !overlay_dialog_active()) {
        WR16(runner + 0x1cu, (uint16_t)(RD16(runner + 0x1cu) | 1u));
        if (menu_log())
            fprintf(stderr, "nova-event key frame=%" PRIu64 " runner=%08" PRIx32 " after=%" PRIu64 "\n", frame, runner,
                    frame - key_wait.request_frame);
    }
    key_wait.requested = false;
    atomic_store_explicit(&key_wait_seen, frame, memory_order_release);
    pthread_mutex_unlock(&menu_lock);
}

static void request_key(void)
{
    key_wait.requested = true;
    key_wait.request_frame = display_frames();
    if (menu_log())
        fprintf(stderr, "nova-event request frame=%" PRIu64 "\n", key_wait.request_frame);
}

void nova_dialogue_advance(Cpu *cpu)
{
    const uint32_t object = cpu->r[4];
    enum AdvanceScreen screen;
    if (dialogue_type(object, &screen))
        confirm_advance(cpu, object, screen);
}

void nova_result_advance(Cpu *cpu)
{
    const uint32_t object = cpu->r[10];
    if (nova_world_enabled() && object && RD32(object) == 0x823ffa5cu && RD32(object + 0x88u) == 2u)
        confirm_advance(cpu, object, QUEST_RESULT);
}

void nova_title_tick(Cpu *cpu)
{
    if (!nova_world_enabled())
        return;
    const uint32_t object = cpu->r[0];
    if (!object || RD32(object) != 0x8240aa9cu)
        return;
    const unsigned selected = RD32(object + 0xb8u);
    const bool ready = selected >= 1 && selected <= 3 && !RD32(object + 0xc0u) && !RD8(object + 0xd0u);
    pthread_mutex_lock(&menu_lock);
    if (object != title.object || !ready || display_frames() - title.frame > 2) {
        title.request = 0;
        title.confirm = false;
    }
    const unsigned selection = title.request;
    const bool confirm = title.confirm;
    title.request = 0;
    title.confirm = false;
    title.object = object;
    title.frame = display_frames();
    title.selected = selected;
    title.can_continue = RD8(object + 0xb4u) != 0;
    if (menu_log() && title.ready != ready)
        fprintf(stderr, "nova-title frame=%" PRIu64 " ready=%d selected=%u state=%u continue=%d\n",
                title.frame, ready, selected, RD32(object + 8u), title.can_continue);
    title.ready = ready;
    pthread_mutex_unlock(&menu_lock);

    if (!ready || !selection || overlay_game_paused() || overlay_dialog_active())
        return;
    const GuestFn highlight = recomp_lookup(0x81683b52u);
    const GuestFn activate = recomp_lookup(0x81683dc6u);
    if (!highlight || !activate || (selection == 2 && !RD8(object + 0xb4u)))
        return;
    Cpu call = *cpu;
    if (selection != selected) {
        WR32(object + 0xb8u, selection);
        highlight(&call);
    }
    if (confirm && !call.stop) {
        call.r[0] = object;
        call.r[1] = 0;
        activate(&call);
        if (menu_log())
            fprintf(stderr, "nova-title confirm frame=%" PRIu64 " selection=%u\n", display_frames(), selection);
    }
    if (call.stop)
        cpu->stop = call.stop;
}

static void prompt_targets(void)
{
    const uint32_t object = prompt.object;
    const uint32_t part = nova_layout_part(RD32(object + 0x94u), RD32(object + 0x98u));
    const int count = (int)RD32(object + 0x118u);
    for (int i = 0; i < count; ++i) {
        char name[32];
        NovaRect rect;
        snprintf(name, sizeof name, "Cast_ButtonFrame%02d", i + 1);
        bool found = nova_layout_cast(part, name, &rect);
        if (!found) {
            snprintf(name, sizeof name, "Cast_ButtonFrame_Active%02d", i + 1);
            found = nova_layout_cast(part, name, &rect);
        }
        if (found)
            add_target(TARGET_PROMPT, i, &rect);
    }
    // The amount window (0x824089f8, input 0x816525b8): Cast_Minus and Cast_Plus beside the number take
    // commands 10 and 11. The arrows are 12 x 16, so each reaches 6 points around itself.
    static const char *const steps[2] = {"Cast_Minus", "Cast_Plus"};
    for (int i = 0; i < 2; ++i) {
        NovaRect rect;
        if (!nova_layout_cast(part, steps[i], &rect))
            continue;
        rect.left -= 6.0f;
        rect.top -= 6.0f;
        rect.right += 6.0f;
        rect.bottom += 6.0f;
        add_target(TARGET_STEP, i ? 1 : -1, &rect);
    }
}

static void choice_targets(void)
{
    const uint32_t object = choice.object;
    const uint32_t part = nova_layout_part(RD32(object + 0x94u), RD32(object + 0x9cu));
    const int count = (int)RD32(object + 0x184u);
    NovaRect first, second, bar;
    if (!nova_layout_cast(part, "TextBox_Freeword1", &first))
        return;
    const bool has_bar = nova_layout_cast(part, "Cast_ActiveBase", &bar);
    const float pitch = nova_layout_cast(part, "TextBox_Freeword2", &second) && second.top > first.top ?
                            second.top - first.top : has_bar ? bar.bottom - bar.top : first.bottom - first.top;
    for (int i = 0; i < count; ++i) {
        char name[32];
        NovaRect text;
        snprintf(name, sizeof name, "TextBox_Freeword%d", i + 1);
        if (!nova_layout_cast(part, name, &text))
            continue;
        const float top = text.top - (pitch - (text.bottom - text.top)) * 0.5f;
        const NovaRect zone = {has_bar ? bar.left : text.left, top, has_bar ? bar.right : text.right, top + pitch};
        add_target(TARGET_CHOICE, i, &zone);
    }
}

// The zone of a small arrow beside a box: from the box's edge across the arrow, and at least a
// square of the box's height centred on the arrow, which is only a few pixels wide.
static NovaRect arrow_zone(const NovaRect *arrow, const NovaRect *box, bool before)
{
    const float reach = (box->bottom - box->top) * 0.5f;
    const float x = (arrow->left + arrow->right) * 0.5f, y = (arrow->top + arrow->bottom) * 0.5f;
    NovaRect zone = {fminf(x - reach, arrow->left), fminf(y - reach, box->top), fmaxf(x + reach, arrow->right),
                     fmaxf(y + reach, box->bottom)};
    if (before)
        zone.right = box->left;
    else
        zone.left = box->right;
    return zone;
}

static NovaRect arrow_square(const NovaRect *arrow, float reach)
{
    const float x = (arrow->left + arrow->right) * 0.5f, y = (arrow->top + arrow->bottom) * 0.5f;
    return (NovaRect){fminf(x - reach, arrow->left), fminf(y - reach, arrow->top), fmaxf(x + reach, arrow->right),
                      fmaxf(y + reach, arrow->bottom)};
}

void nova_command_help(Cpu *cpu)
{
    const uint32_t object = cpu->r[0];
    if (!object || (object & 3u) || !nova_world_enabled())
        return;
    pthread_mutex_lock(&menu_lock);
    unsigned slot = 0;
    for (unsigned i = 0; i < HELP_BARS; ++i) {
        if (help_bar.object[i] == object) {
            slot = i;
            break;
        }
        if (help_bar.frame[i] < help_bar.frame[slot])
            slot = i;
    }
    help_bar.object[slot] = object;
    help_bar.frame[slot] = display_frames();
    pthread_mutex_unlock(&menu_lock);
}

static void hint_targets(uint64_t frame)
{
    for (unsigned b = 0; b < HELP_BARS; ++b) {
        const uint32_t bar = help_bar.object[b];
        if (!bar || frame - help_bar.frame[b] > 2 || RD32(bar + 0xcu) != 2u)
            continue;
        const uint32_t set = RD32(bar + 0x28u), table = RD32(bar + 0x2cu), group = RD32(bar + 0x3cu);
        if (!set || set >= 0x118u || !table)
            continue;
        NovaRect zones[HELP_HINTS];
        uint32_t codes[HELP_HINTS];
        unsigned count = 0;
        for (unsigned i = 0; i < HELP_HINTS; ++i) {
            const uint32_t key = RD32(bar + 0x58u + i * 0xcu);
            const uint32_t code = RD32(table + set * 0xe0u + i * 0x10u);
            if (key == 0xffffffffu || !code)
                continue;
            const uint32_t part = nova_layout_part(group, key);
            NovaRect glyph, text;
            if (!nova_layout_cast(part, "Cast_Button", &glyph) || !nova_layout_cast(part, "TextBox_Detail", &text))
                continue;
            zones[count] = (NovaRect){fminf(glyph.left, text.left), fminf(glyph.top, text.top), fminf(text.right, 960.0f),
                                      fmaxf(glyph.bottom, text.bottom)};
            codes[count++] = code;
        }
        if (count && menu_log()) {
            // Test aid: every hint set once, to match codes against the glyphs on screen.
            static uint32_t logged[16];
            const uint32_t signature = bar ^ (set << 20);
            bool seen = false;
            for (unsigned i = 0; i < 16 && !seen; ++i)
                seen = logged[i] == signature;
            if (!seen) {
                memmove(logged + 1, logged, sizeof logged - sizeof logged[0]);
                logged[0] = signature;
                fprintf(stderr, "nova-hint set frame=%" PRIu64 " bar=%08" PRIx32 " set=%u codes=", frame, bar, set);
                for (unsigned i = 0; i < count; ++i)
                    fprintf(stderr, "%s%u@%.0f", i ? "," : "", codes[i], zones[i].left);
                fprintf(stderr, "\n");
            }
        }
        // The text box is wider than its words: a hint ends where the next one to its right begins.
        for (unsigned i = 0; i < count; ++i) {
            for (unsigned j = 0; j < count; ++j)
                if (zones[j].left > zones[i].left && zones[j].left < zones[i].right)
                    zones[i].right = zones[j].left;
            // A hint whose button is not checked against the glyphs (circle, START, the D-pad) is the
            // game's touch: the screen answers a press on its hint as on the Vita.
            add_target(hint_button(codes[i]) ? TARGET_HINT : TARGET_TOUCH, (int)codes[i], &zones[i]);
        }
    }
}

// Pictures of a pad button that a click presses (layout_inventory.py lists every such name the game ships):
// - L and R glyphs in one part, the shoulder buttons a screen steps with: Cast_L / Cast_R at the ends of the
//   Items category strip, Cast_Button_L / Cast_Button_R in "L R To Palettes" (Equip Weapons) and in the
//   salon's "L R Camera";
// - an operation legend of ui_common ("ButtonOperation", "CameraOperation"): one button picture beside
//   Cast_Camera or a Cancel/Decide label ("SELECT Camera" in the salon). Legends of a stick, the D-pad or a
//   combination ("+") name no single button and get none;
// - the world map's edge arrows Cast_ArrowTop1/Bottom1/Left1/Right1 (ui_worldmap): more map lies that way,
//   and a click presses that direction.
// Circle and Cross stand for the menus' decide and back, which Recomp's Confirm button may swap.
enum { LEGEND_CONFIRM = 1, LEGEND_BACK = 2 };
static const struct {
    const char *cast;
    uint32_t button;
} legend_buttons[] = {
    {"Cast_Button_Select", 0x0001u}, {"Cast_Button_Start", MENU_START}, {"Cast_Button_Sq", 0x8000u},
    {"Cast_Triangle", 0x1000u},       {"Cast_Button_Crosse", LEGEND_BACK}, {"Cast_Button_Circle", LEGEND_CONFIRM},
    {"Cast_Button_L", MENU_L},        {"Cast_Button_R", MENU_R},
}, map_arrows[] = {
    {"Cast_ArrowTop1", MENU_UP}, {"Cast_ArrowBottom1", MENU_DOWN}, {"Cast_ArrowLeft1", MENU_LEFT}, {"Cast_ArrowRight1", MENU_RIGHT},
};

static void button_targets(void)
{
    uint32_t parts[256];
    const unsigned count = nova_layout_shown_parts(parts, 256);
    for (unsigned p = 0; p < count; ++p) {
        NovaRect left, right, glyph, label;
        if ((nova_layout_cast(parts[p], "Cast_L", &left) && nova_layout_cast(parts[p], "Cast_R", &right)) ||
            (nova_layout_cast(parts[p], "Cast_Button_L", &left) && nova_layout_cast(parts[p], "Cast_Button_R", &right))) {
            const NovaRect pad_left = arrow_square(&left, 6.0f), pad_right = arrow_square(&right, 6.0f);
            add_target(TARGET_BUTTON, MENU_L, &pad_left);
            add_target(TARGET_BUTTON, MENU_R, &pad_right);
            continue;
        }
        if (nova_layout_cast(parts[p], "Cast_Camera", &label) || nova_layout_cast(parts[p], "TextBox_Cancel", &label) ||
            nova_layout_cast(parts[p], "TextBox_Decide", &label)) {
            uint32_t button = 0;
            unsigned found = 0;
            for (unsigned i = 0; i < sizeof legend_buttons / sizeof legend_buttons[0]; ++i)
                if (nova_layout_cast(parts[p], legend_buttons[i].cast, &glyph)) {
                    button = legend_buttons[i].button;
                    ++found;
                }
            NovaRect zone;
            if (button == LEGEND_CONFIRM || button == LEGEND_BACK)
                button = button == LEGEND_CONFIRM ? nova_menu_confirm_button() : nova_menu_back_button();
            if (found == 1 && !nova_layout_cast(parts[p], "Cast_Plus", &glyph) &&
                !nova_layout_cast(parts[p], "Cast_Button_Plus", &glyph) && nova_layout_area(parts[p], &zone))
                add_target(TARGET_BUTTON, (int)button, &zone);
            continue;
        }
        for (unsigned i = 0; i < sizeof map_arrows / sizeof map_arrows[0]; ++i)
            if (nova_layout_cast(parts[p], map_arrows[i].cast, &glyph)) {
                const NovaRect zone = arrow_square(&glyph, 14.0f);
                add_target(TARGET_BUTTON, (int)map_arrows[i].button, &zone);
            }
    }
}

static void grid_targets(void)
{
    uint32_t parts[512];
    const unsigned count = nova_layout_shown_parts(parts, 512);
    const unsigned had = grid.found ? grid.count : 0;
    grid.count = 0;
    grid.found = false;
    for (unsigned p = 0; p < count; ++p) {
        NovaRect rect, effect;
        if (grid.count < GRID_LIMIT && nova_layout_cast_placed(parts[p], "Cast_ComboEffect1", &effect) &&
            nova_layout_cast_placed(parts[p], "Cast_set", &rect))
            grid.cells[grid.count++] = rect;
        else if (!grid.found && nova_layout_has_cast(parts[p], "Cast_CursorEffect1") &&
                 nova_layout_area(parts[p], &grid.cursor))
            grid.found = true;  // the effect node is an anchor without a place: the cursor is the part's shown area
    }
    if (menu_log() && (grid.found ? grid.count : 0) != had)
        fprintf(stderr, "nova-grid board cells=%u cursor=%d at=%.0f,%.0f\n", grid.count, (int)grid.found,
                (grid.cursor.left + grid.cursor.right) * 0.5f, (grid.cursor.top + grid.cursor.bottom) * 0.5f);
    if (!grid.found || grid.count < 2)
        return;
    // Neighbours share the gap between them, so a click between two slots still lands on one.
    for (unsigned i = 0; i < grid.count; ++i) {
        NovaRect zone = grid.cells[i];
        const float gap_x = (zone.right - zone.left) * 0.4f, gap_y = (zone.bottom - zone.top) * 0.4f;
        zone.left -= gap_x;
        zone.right += gap_x;
        zone.top -= gap_y;
        zone.bottom += gap_y;
        add_target(TARGET_CELL, (int)i, &zone);
    }
}

// Controls the game reads from the touch panel itself, also inside a list's group (where scene_touch_targets
// stays off): a press there goes to the game even over a list row, and the drag that follows moves them.
// - a slider row (ui_common "ColorPicker"): Cast_touchKnob; 0x81657e3e takes a press anywhere on the row's
//   frame and sets the knob to the pointer while the press is held;
// - a scrolled text's bar (ui_common "Memo"): Cast_Knob_Active with its touch zone Cast_touch, which
//   0x8190554c reads ("knobScroll").
static void control_touch_targets(void)
{
    uint32_t parts[256];
    const unsigned count = nova_layout_shown_parts(parts, 256);
    for (unsigned p = 0; p < count; ++p) {
        NovaRect zone, knob;
        if (nova_layout_cast_placed(parts[p], "Cast_touchKnob", &knob) && nova_layout_area(parts[p], &zone))
            add_target(TARGET_TOUCH, TOUCH_CONTROL, &zone);
        else if (nova_layout_cast_placed(parts[p], "Cast_Knob_Active", &knob) &&
                 nova_layout_cast_placed(parts[p], "Cast_touch", &zone))
            add_target(TARGET_TOUCH, TOUCH_CONTROL, &zone);
    }
}

// One part's category strip: Cast_IconBase1..N on the canvas and the lit one, the icon nearest the
// Cast_IconBaseActive marker. The marker blinks on the attack lists of Equip Gran Arts (Skill,
// Technique): its place counts while it is dark, or the strip and its clicks vanished every few
// frames. It slides between icons, so it need not sit on one exactly.
// The game's layouts name a strip three ways (ui_menu_item.crbpj, all twelve strips and the tab row): icons
// Cast_IconBase1..N with the marker Cast_IconBaseActive, or Cast_IconBaseActive1 on the three-icon strips
// (Crew Assignment), and text tabs Cast_TabBase1..N with
// Cast_TabBase_Active1. All of them step with L and R.
static const struct {
    const char *icon, *marker;
} strip_families[] = {
    {"Cast_IconBase%u", "Cast_IconBaseActive"},
    {"Cast_IconBase%u", "Cast_IconBaseActive1"},
    {"Cast_TabBase%u", "Cast_TabBase_Active1"},
};

static unsigned part_strip(uint32_t part, NovaRect *icons, int *lit)
{
    NovaRect marker;
    unsigned family = 0;
    while (family < sizeof strip_families / sizeof strip_families[0] &&
           !nova_layout_cast_placed(part, strip_families[family].marker, &marker))
        ++family;
    if (family == sizeof strip_families / sizeof strip_families[0])
        return 0;
    const float mx = (marker.left + marker.right) * 0.5f, my = (marker.top + marker.bottom) * 0.5f;
    unsigned found = 0;
    float best = 1e9f;
    *lit = -1;
    for (unsigned i = 0; i < STRIP_LIMIT; ++i) {
        char name[32];
        snprintf(name, sizeof name, strip_families[family].icon, i + 1u);
        if (!nova_layout_cast(part, name, &icons[i]))
            break;
        const NovaRect *icon = &icons[i];
        if (icon->right <= 0.0f || icon->left >= 960.0f || icon->bottom <= 0.0f || icon->top >= 544.0f)
            return 0;  // a strip slid off the canvas belongs to a screen that has gone
        const float dx = (icon->left + icon->right) * 0.5f - mx, dy = (icon->top + icon->bottom) * 0.5f - my;
        const float distance = dx * dx + dy * dy, reach = icon->right - icon->left;
        if (distance < best && distance < reach * reach) {
            best = distance;
            *lit = (int)i;
        }
        found = i + 1u;
    }
    return found >= 2u && *lit >= 0 ? found : 0;
}

// The category strip of the list on show: first in the list's own group, then in any shown part
// (Equip Gran Arts keeps several lists, and the strip of the attack list it shows need not be in the
// group of the list that has the focus).
// Returns the icon count.
static unsigned strip_state(uint32_t list, NovaRect *icons, int *lit)
{
    // The tree is read while the game rebuilds it, and a read can miss the strip for a moment: the
    // last strip of the same list stands in for 4 frames, so a click or a step then is not lost.
    // Caller holds menu_lock.
    static struct {
        uint32_t list;
        uint64_t frame;
        unsigned count;
        int lit;
        NovaRect icons[STRIP_LIMIT];
    } seen;
    const uint64_t frame = display_frames();
    uint32_t parts[PANEL_PARTS];
    unsigned count = nova_layout_parts(RD32(list + 0x94u), parts, 64);
    for (int pass = 0; pass < 2; ++pass) {
        for (unsigned p = 0; p < count; ++p) {
            const unsigned found = part_strip(parts[p], icons, lit);
            if (found) {
                seen.list = list;
                seen.frame = frame;
                seen.count = found;
                seen.lit = *lit;
                memcpy(seen.icons, icons, found * sizeof *icons);
                return found;
            }
        }
        count = nova_layout_shown_parts(parts, PANEL_PARTS);
    }
    if (list && seen.list == list && frame - seen.frame <= 4u) {
        memcpy(icons, seen.icons, seen.count * sizeof *icons);
        *lit = seen.lit;
        return seen.count;
    }
    *lit = -1;
    return 0;
}

static void pager_targets(uint32_t list)
{
    uint32_t parts[64];
    const unsigned count = nova_layout_parts(RD32(list + 0x94u), parts, 64);
    for (unsigned p = 0; p < count; ++p) {
        NovaRect number, previous, next;
        if (!nova_layout_cast(parts[p], "TextBox_Num1", &number) || !nova_layout_cast(parts[p], "TextBox_Num2", &number) ||
            !nova_layout_cast(parts[p], "Cast_Arrow1", &previous) || !nova_layout_cast(parts[p], "Cast_Arrow2", &next))
            continue;
        // Pager arrows are small: each gets at least a square as tall as the page numbers' row.
        const float reach = fmaxf((number.bottom - number.top) * 0.75f, 10.0f);
        const NovaRect before = arrow_square(&previous, reach), after = arrow_square(&next, reach);
        add_target(TARGET_PAGE_PREVIOUS, 0, &before);
        add_target(TARGET_PAGE_NEXT, 0, &after);
        return;
    }
}

// A grid that mirrors a one-page list: Subpalette slots light Cast_SubPalletglowN on cell N while row
// N-1 has the focus, in a part of the list's own group. A cell acts as its row. The grid stays on
// screen under the next list (the item categories), so it counts only while it has one cell per
// row and its lit cell is the focused row.
static void mirror_targets(uint32_t list)
{
    if (RD32(list + 0x1c4u) > 1u || options.count < 2 || options.count > LIST_SLOTS)
        return;
    uint32_t parts[64];
    const unsigned count = nova_layout_parts(RD32(list + 0x94u), parts, 64);
    for (unsigned p = 0; p < count; ++p) {
        NovaRect cells[LIST_SLOTS + 1];
        int found = 0, lit = -1;
        for (; found <= options.count; ++found) {
            char name[32];
            snprintf(name, sizeof name, "Cast_SubPalletglow%d", found + 1);
            if (!nova_layout_cast_placed(parts[p], name, &cells[found]))
                break;
            NovaRect shown;
            if (nova_layout_cast(parts[p], name, &shown))
                lit = found;
        }
        if (!found)
            continue;
        if (found == options.count && lit == options.row)
            for (int row = 0; row < found; ++row)
                add_target(TARGET_ROW, row, &cells[row]);
        return;
    }
}

// The lit value box of the focused row: 0 or 1 (Cast_BaseActive1 or 2 shown), -1 when neither is.
static int value_column(uint32_t list)
{
    uint32_t slots;
    const unsigned count = list_slots(list, &slots);
    const int focus = list_focus(list);
    for (unsigned i = 0; focus >= 0 && i < count && i < LIST_SLOTS; ++i) {
        const uint32_t slot = RD32(slots + i * 4u);
        if (!slot || !RD32(slot + 0xa4u) || list_position(list, i) != focus)
            continue;
        const uint32_t part = nova_layout_part(RD32(list + 0x94u), RD32(slot + 0x8cu));
        NovaRect lit;
        if (nova_layout_cast(part, "Cast_BaseActive2", &lit))
            return 1;
        return nova_layout_cast(part, "Cast_BaseActive1", &lit) ? 0 : -1;
    }
    return -1;
}

static void list_targets(uint32_t list)
{
    const uint32_t group = RD32(list + 0x94u);
    uint32_t slots;
    const unsigned count = list_slots(list, &slots);
    const uint32_t end = slots + count * 4u;
    options.values = false;
    if (!count || count > LIST_SLOTS)
        return;
    struct Target *previous = NULL;
    for (uint32_t at = slots; at < end; at += 4u) {
        const uint32_t slot = RD32(at);
        const uint32_t item = slot ? RD32(slot + 0xa4u) : 0;
        if (!item || RD8(item + 0x95u))
            continue;
        const int row = list_position(list, (at - slots) / 4u);
        const uint32_t part = nova_layout_part(group, RD32(slot + 0x8cu));
        NovaRect rect;
        if (row < 0 || row >= options.count || !nova_layout_area(part, &rect))
            continue;
        // A focus glow can reach into the next row: neighbours split their overlap.
        if (previous && previous->rect.bottom > rect.top && previous->rect.top < rect.top &&
            previous->rect.left < rect.right && rect.left < previous->rect.right) {
            const float middle = (previous->rect.bottom + rect.top) * 0.5f;
            previous->rect.bottom = middle;
            rect.top = middle;
        }
        add_target(TARGET_ROW, row, &rect);
        previous = target_count && targets[target_count - 1].kind == TARGET_ROW ? &targets[target_count - 1] : NULL;
        NovaRect box, left, right;
        if (nova_layout_cast_placed(part, "Cast_Base1", &box) && nova_layout_cast_placed(part, "Cast_Arrow1", &left) &&
            nova_layout_cast_placed(part, "Cast_Arrow2", &right)) {
            // The value box itself steps the value up, as the right arrow does.
            const NovaRect decrease = arrow_zone(&left, &box, true);
            NovaRect increase = arrow_zone(&right, &box, false);
            bool any = true;
            nova_layout_include(&increase, &box, &any);
            const unsigned first_box = target_count;
            add_target(TARGET_DECREASE, row, &decrease);
            add_target(TARGET_INCREASE, row, &increase);
            options.values = true;
            if (nova_layout_cast_placed(part, "Cast_Base2", &box) && nova_layout_cast_placed(part, "Cast_Arrow3", &left) &&
                nova_layout_cast_placed(part, "Cast_Arrow4", &right)) {
                NovaRect second_decrease = arrow_zone(&left, &box, true), second_increase = arrow_zone(&right, &box, false);
                nova_layout_include(&second_increase, &box, &any);
                add_target(TARGET_DECREASE, row, &second_decrease);
                add_target(TARGET_INCREASE, row, &second_increase);
                for (unsigned t = first_box; t < target_count && target_count == first_box + 4; ++t) {
                    targets[t].paired = true;
                    targets[t].column = t >= first_box + 2;
                }
            }
        }
    }
    NovaRect icons[STRIP_LIMIT];
    int lit;
    const unsigned icon_count = strip_state(list, icons, &lit);
    // The strip has no dead gaps: neighbours share the space between them: a click between
    // two class icons lands on the nearer one.
    for (unsigned i = 0; i < icon_count; ++i) {
        NovaRect zone = icons[i];
        if (i > 0 && icons[i - 1].right < zone.left)
            zone.left = (icons[i - 1].right + zone.left) * 0.5f;
        if (i + 1 < icon_count && icons[i + 1].left > zone.right)
            zone.right = (zone.right + icons[i + 1].left) * 0.5f;
        add_target(TARGET_STRIP, (int)i, &zone);
    }
    if (RD32(list + 0x1c4u) > 1u)
        pager_targets(list);
    if (!options.values)
        mirror_targets(list);
}

// The title's three entries: scene widgets named in the game's table 0x823ad738 (name, selection)
// under the title's node (*(*(title + 0x3c) + 0x98), children +0x24..+0x28), as 0x81683b52 finds them.
// A button widget's layout part is group +0x94, key +0x128.
static void title_targets(void)
{
    const uint32_t holder = RD32(title.object + 0x3cu);
    const uint32_t node = holder ? RD32(holder + 0x98u) : 0;
    const uint32_t begin = node ? RD32(node + 0x24u) : 0, end = node ? RD32(node + 0x28u) : 0;
    static uint32_t described;
    if (menu_log() && described != title.object) {
        described = title.object;
        fprintf(stderr, "nova-title node=%08" PRIx32 " children=%u", node, begin && end > begin ? (end - begin) / 4u : 0u);
        for (uint32_t at = begin; at && at < end && at < begin + 64u * 4u; at += 4u) {
            const uint32_t widget = RD32(at);
            const uint32_t length = RD32(widget + 0x88u), capacity = RD32(widget + 0x8cu);
            const uint32_t text = capacity < 16u ? widget + 0x78u : RD32(widget + 0x78u);
            fprintf(stderr, " %08" PRIx32 ":%08" PRIx32 ":%.*s:%08" PRIx32 ":%08" PRIx32, widget, RD32(widget),
                    length < 40u && text ? (int)length : 0, text ? (const char *)G(text) : "", RD32(widget + 0x94u),
                    RD32(widget + 0x128u));
        }
        fprintf(stderr, "%c", 10);
    }
    if (!begin || end <= begin || end - begin > 64u * 4u)
        return;
    for (uint32_t entry = TITLE_ENTRIES; entry < TITLE_ENTRIES + 3u * 8u; entry += 8u) {
        const uint32_t text = RD32(entry);
        if (!text)
            continue;
        for (uint32_t at = begin; at < end; at += 4u) {
            const uint32_t widget = RD32(at);
            if (!guest_vtable(widget) || !nova_widget_named(widget, (const char *)G(text)))
                continue;
            NovaRect rect;
            if (nova_layout_area(nova_layout_part(RD32(widget + 0x94u), RD32(widget + 0x128u)), &rect))
                add_target(TARGET_TITLE, (int)RD32(entry + 4u), &rect);
            break;
        }
    }
}

// A help window (0x823ffe0c) keeps its layout parts at +0x40..+0x44. Its frame Cast_DetailFrame1
// scrolls the pages; the header band Cast_DetailFrame2 carries the close button Cast_Button1 with its
// label TextBox_Name1; the page counter (Cast_Frame1, TextBox_Num1/2) sits between Cast_Arrow1 and
// Cast_Arrow2. The PC HUD draws its key hint over the close label and its focus box over the arrows,
// so it reads the same zones (nova_tutorial_rect).
static struct {
    NovaRect zone[4];  // by TUTORIAL_CLOSE, TUTORIAL_PREVIOUS, TUTORIAL_NEXT
    bool known[4];
} help;

static void tutorial_targets(void)
{
    memset(&help, 0, sizeof help);
    const uint32_t begin = RD32(tutorial.object + 0x40u), end = RD32(tutorial.object + 0x44u);
    if (!begin || end <= begin || end - begin > 16u * 4u)
        return;
    NovaRect page;
    bool any_page = false;
    float close_band = -1.0f, counter_bottom = -1.0f;
    for (uint32_t at = begin; at < end; at += 4u) {
        const uint32_t part = RD32(at);
        NovaRect frame, button, label, counter, numbers, left, right;
        if (nova_layout_cast(part, "Cast_DetailFrame1", &frame))
            nova_layout_include(&page, &frame, &any_page);
        if (nova_layout_cast(part, "Cast_Button1", &button) && nova_layout_cast(part, "TextBox_Name1", &label)) {
            bool any = true;
            nova_layout_include(&button, &label, &any);
            NovaRect band;
            float width = 0.0f;
            if (nova_layout_cast(part, "Cast_DetailFrame2", &band) && band.top <= button.top && band.bottom >= button.bottom) {
                button.top = band.top;
                button.bottom = band.bottom;
                width = band.right - band.left;
            }
            // A shop's help pages animate a picture of the shop built from the same casts (the
            // Esc plate jumped between the header and the picture). The window's own header band
            // spans the whole window, so the widest band keeps the close button.
            if (width > close_band) {
                close_band = width;
                help.zone[TUTORIAL_CLOSE] = button;
                help.known[TUTORIAL_CLOSE] = true;
            }
        }
        if (nova_layout_cast(part, "Cast_Frame1", &counter) && nova_layout_casts(part, "TextBox_Num", &numbers) &&
            nova_layout_cast_placed(part, "Cast_Arrow1", &left) && nova_layout_cast_placed(part, "Cast_Arrow2", &right) &&
            counter.bottom > counter_bottom) {
            // The picture has page counters of its own; the window's sits below everything else.
            counter_bottom = counter.bottom;
            bool any = true;
            nova_layout_include(&counter, &numbers, &any);
            help.zone[TUTORIAL_PREVIOUS] = arrow_zone(&left, &counter, true);
            help.zone[TUTORIAL_NEXT] = arrow_zone(&right, &counter, false);
            help.known[TUTORIAL_PREVIOUS] = help.known[TUTORIAL_NEXT] = true;
            nova_layout_include(&page, &help.zone[TUTORIAL_PREVIOUS], &any_page);
            nova_layout_include(&page, &help.zone[TUTORIAL_NEXT], &any_page);
        }
    }
    if (any_page)
        add_target(TARGET_HELP_PAGE, 0, &page);
    static const enum TargetKind kinds[4] = {0, TARGET_HELP_CLOSE, TARGET_HELP_PREVIOUS, TARGET_HELP_NEXT};
    for (unsigned action = TUTORIAL_CLOSE; action <= TUTORIAL_NEXT; ++action)
        if (help.known[action])
            add_target(kinds[action], 0, &help.zone[action]);
}

int nova_tutorial_rect(int action, float rect[4])
{
    pthread_mutex_lock(&menu_lock);
    const bool known = action >= TUTORIAL_CLOSE && action <= TUTORIAL_NEXT && recently_seen(&tutorial_seen) &&
                       help.known[action];
    if (known) {
        rect[0] = help.zone[action].left;
        rect[1] = help.zone[action].top;
        rect[2] = help.zone[action].right;
        rect[3] = help.zone[action].bottom;
    }
    pthread_mutex_unlock(&menu_lock);
    return known;
}

// A story box (0x8241acec) or a portrait box (0x8241ad44) keeps its window parts at +0xb8..+0xbc
// (0x8191552e shows and hides them); a click inside the window advances it.
static void advance_targets(void)
{
    if (advance.screen == QUEST_RESULT)
        return;  // the PC HUD's own Continue button, see hud_controls
    const uint32_t begin = RD32(advance.object + 0xb8u), end = RD32(advance.object + 0xbcu);
    if (!begin || end <= begin || end - begin > 8u * 4u)
        return;
    NovaRect window;
    bool any = false;
    for (uint32_t at = begin; at < end; at += 4u) {
        NovaRect rect;
        if (nova_layout_area(RD32(at), &rect))
            nova_layout_include(&window, &rect, &any);
    }
    if (any)
        add_target(TARGET_ADVANCE, 0, &window);
    bool waits = false;
    static const char *const arrows[] = {"Cast_ScrollIcon1", "Cast_ScrollIcon2", "Cast_ScrollIcon3", "Cast_ScrollIcon4"};
    for (uint32_t at = begin; at < end && !waits; at += 4u)
        for (unsigned i = 0; i < 4 && !waits; ++i) {
            NovaRect arrow;
            waits = nova_layout_cast(RD32(at), arrows[i], &arrow);
        }
    const uint64_t frame = display_frames();
    static bool logged;
    if (menu_log() && waits != logged)
        fprintf(stderr, "nova-advance wait frame=%" PRIu64 " object=%08" PRIx32 " waits=%d\n", frame, advance.object, (int)waits);
    logged = waits;
    atomic_store_explicit(&advance_wait_seen, waits ? frame : 0, memory_order_release);
}

// The root menu (0x8241be44) lays its five tabs out as parts of its layout group +0x74, in tab order.
// A tab's header is its TextBox_MenuTitle1 with the Cast_TitleIcon beside it; the selected tab shows
// its commands as TextBox_ItemCategory1..3, one row pitch apart.
static void menu_targets(void)
{
    if (menu.phase != 3 && menu.phase != 4)
        return;
    uint32_t parts[16];
    const unsigned count = nova_layout_parts(RD32(menu.object + 0x74u), parts, 16);
    const unsigned first = target_count;
    unsigned tab = 0;
    for (unsigned i = 0; i < count; ++i) {
        NovaRect header, icon;
        if (!nova_layout_cast(parts[i], "TextBox_MenuTitle1", &header))
            continue;
        bool any = true;
        if (nova_layout_casts(parts[i], "Cast_TitleIcon", &icon))
            nova_layout_include(&header, &icon, &any);
        if (tab < TAB_COUNT)
            add_target(TARGET_TAB, (int)tab, &header);
        NovaRect top, next;
        if (tab == menu.tab && nova_layout_cast(parts[i], "TextBox_ItemCategory1", &top) &&
            nova_layout_cast(parts[i], "TextBox_ItemCategory2", &next) && next.top > top.top) {
            const float pitch = next.top - top.top;
            for (unsigned row = 0; row < menu_rows(tab); ++row) {
                char name[32];
                NovaRect text;
                snprintf(name, sizeof name, "TextBox_ItemCategory%u", row + 1u);
                if (!nova_layout_cast(parts[i], name, &text))
                    continue;
                const float y = text.top - (pitch - (text.bottom - text.top)) * 0.5f;
                const NovaRect zone = {header.left, y, header.right, y + pitch};
                add_target(TARGET_MENU_ROW, (int)row, &zone);
            }
        }
        ++tab;
    }
    if (tab != TAB_COUNT)
        target_count = first;  // not the layout the adapter knows: the keyboard still works
}

// ---- The game's touch, for what no adapter covers --------------------------------------------------------
// The scene dispatcher's own test (0x815e761e): the widget takes input now.
static bool widget_accepts(uint32_t widget)
{
    return guest_vtable(widget) && RD8(widget + 0x31u) && !(RD32(widget + 0x90u) & 1u);
}

// A scene node takes input while its manager is ready (+8 == 4, as 8165ca98 routes it), is not switching to
// another node (+0x9c) and the node has not been closed to input: the dispatcher 815e6d24 hands commands to
// its widgets only while its +0xaa is clear, and the closing events 7 and 8 set it. A screen fading out after
// its last input, or one under a load, fails one of these (title > load: its widgets still take input for a
// second).
static bool node_open(uint32_t manager, uint32_t node)
{
    const uint32_t next = RD32(manager + 0x9cu);
    return RD32(manager + 8u) == 4u && (!next || next == node) && !RD8(node + 0xaau);
}

// The widgets of the scene nodes on show (scene manager +0x98), as the dispatcher walks them; with fresh,
// only nodes open to input now (node_open). Caller holds menu_lock.
static unsigned scene_widgets(uint32_t *out, unsigned limit, bool fresh)
{
    unsigned count = 0;
    for (unsigned m = 0; m < MANAGER_LIMIT && managers[m]; ++m) {
        const uint32_t node = RD32(managers[m] + 0x98u);
        if (!node || (node & 3u) || RD32(node) != SCENE_NODE || (fresh && !node_open(managers[m], node)))
            continue;
        const uint32_t widgets = RD32(node + 0x24u), end = RD32(node + 0x28u);
        if (!widgets || (widgets & 3u) || end < widgets || end - widgets > 64u * 4u)
            continue;
        for (uint32_t w = widgets; w < end && count < limit; w += 4u)
            if (guest_vtable(RD32(w)))
                out[count++] = RD32(w);
    }
    return count;
}

static bool rects_meet(const NovaRect *a, const NovaRect *b)
{
    return a->left < b->right && b->left < a->right && a->top < b->bottom && b->top < a->bottom;
}

// Every widget keeps its layout group at +0x94 (lists, message windows, the pop-up menu, the title's
// buttons and the button class 0x824083c0 all read it there). The shown parts of the groups of the widgets
// that take input now are the game's touch, once a part has stood TOUCH_SETTLE frames (not a part that is
// fading in). Lists keep their adapter, so their groups are left out; with a list on show (lists) a part that
// meets any adapter control is left out too, and a click between two rows stays the list's. A part as big as
// the canvas is a backdrop. Caller holds menu_lock.
enum { TOUCH_SETTLE = 20, TOUCH_PARTS = 128, TOUCH_GROUPS = 16 };
static struct {
    uint32_t part;
    uint64_t since;
} touch_parts[TOUCH_PARTS], touch_next[TOUCH_PARTS];
static unsigned touch_part_count;

static void scene_touch_targets(uint64_t frame, bool lists)
{
    unsigned next_count = 0, group_count = 0;
    uint32_t widgets[64], groups[TOUCH_GROUPS], skip[TOUCH_GROUPS];
    unsigned skip_count = 0;
    const unsigned adapter_targets = target_count;
    const unsigned count = scene_widgets(widgets, 64, true);
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t group = RD32(widgets[i] + 0x94u);
        const bool adapted = list_family(widgets[i]) && !touch_only_test();
        if (adapted && skip_count < TOUCH_GROUPS)
            skip[skip_count++] = group;
        if (!widget_accepts(widgets[i]) || adapted || group == 0xffffffffu)
            continue;
        bool known = false;
        for (unsigned g = 0; g < group_count && !known; ++g)
            known = groups[g] == group;
        if (!known && group_count < TOUCH_GROUPS)
            groups[group_count++] = group;
    }
    for (unsigned g = 0; g < group_count; ++g) {
        bool list_group = false;
        for (unsigned s = 0; s < skip_count && !list_group; ++s)
            list_group = skip[s] == groups[g];
        if (list_group)
            continue;
        uint32_t parts[64];
        const unsigned found = nova_layout_parts(groups[g], parts, 64);
        for (unsigned p = 0; p < found; ++p) {
            if (!nova_layout_part_shown(parts[p]) || next_count >= TOUCH_PARTS)
                continue;
            uint64_t since = frame;
            for (unsigned i = 0; i < touch_part_count; ++i)
                if (touch_parts[i].part == parts[p])
                    since = touch_parts[i].since;
            touch_next[next_count].part = parts[p];
            touch_next[next_count++].since = since;
            NovaRect rect;
            if (frame - since < TOUCH_SETTLE || !nova_layout_area(parts[p], &rect) ||
                (rect.right - rect.left) * (rect.bottom - rect.top) > 960.0f * 544.0f * 0.8f)
                continue;
            bool meets = false;
            for (unsigned t = 0; lists && t < adapter_targets && !meets; ++t)
                meets = rects_meet(&rect, &targets[t].rect);
            if (!meets)
                add_target(TARGET_TOUCH, 0, &rect);
        }
    }
    memcpy(touch_parts, touch_next, next_count * sizeof touch_next[0]);
    touch_part_count = next_count;
}

static void scene_touch_reset(void)
{
    touch_part_count = 0;  // the parts seen start over: each one settles again
}

// Test aid for the coverage check (check_cover.py): the screen's widgets, which adapter each one has, and
// whether a widget that takes input and shows something has a mouse target over what it shows.
static const char *widget_adapter(uint32_t widget)
{
    if (list_family(widget))
        return "list";
    for (unsigned i = 0; i < PROMPT_LIVE; ++i)
        if (live_prompts[i] == widget)
            return "prompt";
    if (RD32(widget) == CHOICE_TYPE)
        return "choice";
    return RD32(RD32(widget) + 0x28u) == 0x81b22475u ? "passive" : "game";
}

static void log_cover(uint64_t frame)
{
    uint32_t widgets[64];
    const unsigned count = scene_widgets(widgets, 64, false), fresh = scene_widgets(widgets, 64, true);
    scene_widgets(widgets, 64, false);
    unsigned kinds[TARGET_TOUCH + 1] = {0}, uncovered = 0;
    for (unsigned t = 0; t < target_count; ++t)
        if ((unsigned)targets[t].kind <= TARGET_TOUCH)
            ++kinds[targets[t].kind];
    fprintf(stderr, "nova-cover frame=%" PRIu64 " scene=%s world=%d targets=%u touch=%u fresh=%u widgets=", frame,
            scene_name[0] ? scene_name : "-", nova_world_active(), target_count, kinds[TARGET_TOUCH], fresh);
    // A widget with an adapter is covered by that adapter's own controls: a list's rows are casts of other
    // nodes than its group (a shop list's group is the right panel and its title). So is every widget that
    // shares the group of such a widget.
    uint32_t adapted[64];
    unsigned adapted_count = 0;
    for (unsigned i = 0; i < count; ++i) {
        const char *adapter = widget_adapter(widgets[i]);
        if ((!strcmp(adapter, "list") && (kinds[TARGET_ROW] || kinds[TARGET_MENU_ROW])) ||
            (!strcmp(adapter, "prompt") && kinds[TARGET_PROMPT]) || (!strcmp(adapter, "choice") && kinds[TARGET_CHOICE]))
            adapted[adapted_count++] = RD32(widgets[i] + 0x94u);
    }
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t widget = widgets[i];
        const char *adapter = widget_adapter(widget);
        bool shows = false, covered = false;
        for (unsigned a = 0; a < adapted_count && !covered; ++a)
            covered = adapted[a] == RD32(widget + 0x94u);
        NovaRect shown = {0};
        uint32_t parts[64];
        const unsigned found = nova_layout_parts(RD32(widget + 0x94u), parts, 64);
        for (unsigned p = 0; p < found; ++p) {
            NovaRect rect;
            if (!nova_layout_part_shown(parts[p]) || !nova_layout_area(parts[p], &rect))
                continue;
            if (!shows)
                shown = rect;
            shows = true;
            for (unsigned t = 0; t < target_count && !covered; ++t)
                covered = rects_meet(&rect, &targets[t].rect);
        }
        const bool open = widget_accepts(widget) && strcmp(adapter, "passive") && shows && !covered;
        uncovered += open;
        fprintf(stderr, "%s%08" PRIx32 ":%s:%s", i ? "," : "", RD32(widget), adapter,
                widget_accepts(widget) ? "input" : "idle");
        if (open)  // where the first part it shows is
            fprintf(stderr, ":UNCOVERED@%.0f/%.0f/%.0f/%.0f", shown.left, shown.top, shown.right, shown.bottom);
    }
    // A widget counts as covered once any of its parts has a target, so a dead row of icons beside live rows
    // passed (Crew Assignment). A shown part with numbered strip icons and no strip read from it
    // is reported on its own.
    uint32_t parts[PANEL_PARTS];
    const unsigned shown_count = nova_layout_shown_parts(parts, PANEL_PARTS);
    for (unsigned p = 0; p < shown_count; ++p) {
        NovaRect first, icons[STRIP_LIMIT];
        int lit;
        if ((nova_layout_cast_placed(parts[p], "Cast_IconBase1", &first) ||
             nova_layout_cast_placed(parts[p], "Cast_TabBase1", &first)) &&
            first.right > 0.0f && first.left < 960.0f && first.bottom > 0.0f && first.top < 544.0f &&
            !part_strip(parts[p], icons, &lit)) {
            fprintf(stderr, "%sstrip:none:input:UNCOVERED@%.0f/%.0f/%.0f/%.0f", count ? "," : "", first.left, first.top,
                    first.right, first.bottom);
            ++uncovered;
            break;
        }
    }
    // A screen open to input with something the mouse cannot reach: its whole layout once per scene name, so a
    // player's log shows what such a screen draws (NOVA_PC_INPUT_LOG logs this too).
    static char dumped[16][48];
    bool known = !uncovered || !fresh;
    for (unsigned i = 0; i < 16 && !known; ++i)
        known = !strcmp(dumped[i], scene_name);
    if (!known) {
        memmove(dumped[1], dumped[0], sizeof dumped - sizeof dumped[0]);
        memcpy(dumped[0], scene_name, sizeof dumped[0]);
    }
    fprintf(stderr, " uncovered=%u nodes=", uncovered);
    for (unsigned m = 0; m < MANAGER_LIMIT && managers[m]; ++m) {
        const uint32_t node = RD32(managers[m] + 0x98u);
        if (node && !(node & 3u) && RD32(node) == SCENE_NODE)
            fprintf(stderr, "%s%08" PRIx32 ":%u:%d:%u", m ? "," : "", node, RD32(managers[m] + 8u),
                    RD32(managers[m] + 0x9cu) != 0, RD8(node + 0xaau));
    }
    fprintf(stderr, "\n");
    if (!known)
        nova_layout_dump();
}

// Test aid: the targets once they have held still for a few frames after a change.
static void log_targets(uint64_t frame)
{
    static uint32_t printed = 1, pending = 1;
    static uint64_t since;
    uint32_t signature = target_count * 2654435761u;
    for (unsigned i = 0; i < target_count; ++i) {
        const struct Target *t = &targets[i];
        signature = signature * 31u + (uint32_t)t->kind * 97u + (uint32_t)t->index * 13u +
                    (uint32_t)(int)t->rect.left * 7u + (uint32_t)(int)t->rect.top * 5u +
                    (uint32_t)(int)t->rect.right * 3u + (uint32_t)(int)t->rect.bottom;
    }
    if (signature != pending) {
        pending = signature;
        since = frame;
        return;
    }
    if (signature == printed || frame - since < 10u)
        return;
    printed = signature;
    fprintf(stderr, "nova-target frame=%" PRIu64 " count=%u\n", frame, target_count);
    for (unsigned i = 0; i < target_count; ++i)
        fprintf(stderr, "nova-target kind=%d index=%d rect=%.1f,%.1f,%.1f,%.1f\n", (int)targets[i].kind,
                targets[i].index, targets[i].rect.left, targets[i].rect.top, targets[i].rect.right, targets[i].rect.bottom);
    log_cover(frame);
}

// ---- Attack palette keys ----------------------------------------------------------------------------------
// Equip Gran Arts draws the Vita's buttons for the four weapon actions: a palette row shows square and
// triangle for the first set and again on red for the set held with R; the slot lists show triangle,
// square, an R pill between up and down arrows, then triangle and square on red. The menu atlas reads
// F and R there (the menu keys of square and triangle) and E for the R pill, none of them the world's
// keys, so the screen did not say which mouse button or key fires each row. The PC HUD draws
// the world's keys over them, LMB, RMB, Q and E, and covers the legend: Q and E fire the red set
// directly. Places come from the live tree once a frame; caller holds menu_lock.
enum { PALETTE_KEY_LIMIT = 48, PALETTE_ROW_LIMIT = 16, PALETTE_LEGEND = -1, PALETTE_SLOT_KEY = 1000 };
struct PaletteKey {
    NovaRect rect;
    int action;
};
static struct PaletteKey palette_keys[PALETTE_KEY_LIMIT];
static int palette_key_count;
// The set of the slot last focused in a slot list (rows triangle, square, red triangle, red square): the
// attack list that follows shows that slot's button alone, square or triangle, and not its set.
static bool palette_red;

static void add_palette_key(const NovaRect *rect, int action)
{
    // A part slid off the canvas keeps its casts (the palette rows behind an attack list, at x -239): its keys
    // would sit in the frame's side bars.
    if (rect->left < 0.0f || rect->top < 0.0f || rect->right > 960.0f || rect->bottom > 544.0f)
        return;
    if (palette_key_count < PALETTE_KEY_LIMIT)
        palette_keys[palette_key_count++] = (struct PaletteKey){*rect, action};
}

static bool numbered_cast(uint32_t part, const char *stem, int number, bool placed, NovaRect *rect)
{
    char name[40];
    snprintf(name, sizeof name, "%s%d", stem, number);
    return placed ? nova_layout_cast_placed(part, name, rect) : nova_layout_cast(part, name, rect);
}

static int by_top(const void *a, const void *b)
{
    const float ta = ((const NovaRect *)a)->top, tb = ((const NovaRect *)b)->top;
    return (ta > tb) - (ta < tb);
}

// A key shows once its place has held for PALETTE_SETTLE frames. While a panel slides in, the parts of its
// rows pass through other places for a frame or two, and keys drawn there flashed over the weapon rows and
// thumbnails on Equip Gran Arts.
enum { PALETTE_SETTLE = 8 };
static struct PaletteKey palette_seen[PALETTE_KEY_LIMIT];
static uint8_t palette_seen_age[PALETTE_KEY_LIMIT];
static int palette_seen_count;

static void palette_settle(void)
{
    struct PaletteKey fresh[PALETTE_KEY_LIMIT];
    uint8_t age[PALETTE_KEY_LIMIT];
    const int count = palette_key_count;
    memcpy(fresh, palette_keys, (size_t)count * sizeof fresh[0]);
    palette_key_count = 0;
    for (int i = 0; i < count; ++i) {
        age[i] = 1;
        for (int j = 0; j < palette_seen_count; ++j) {
            const struct PaletteKey *old = &palette_seen[j];
            if (old->action == fresh[i].action && fabsf(old->rect.left - fresh[i].rect.left) < 1.0f &&
                fabsf(old->rect.top - fresh[i].rect.top) < 1.0f && fabsf(old->rect.right - fresh[i].rect.right) < 1.0f &&
                fabsf(old->rect.bottom - fresh[i].rect.bottom) < 1.0f) {
                age[i] = palette_seen_age[j] < 255 ? (uint8_t)(palette_seen_age[j] + 1) : 255;
                break;
            }
        }
        if (age[i] >= PALETTE_SETTLE)
            palette_keys[palette_key_count++] = fresh[i];
    }
    memcpy(palette_seen, fresh, (size_t)count * sizeof fresh[0]);
    memcpy(palette_seen_age, age, (size_t)count);
    palette_seen_count = count;
    // Test aid: the keys drawn, each time the set changes, and how many places were still moving.
    static uint32_t logged = 1;
    uint32_t signature = (uint32_t)palette_key_count * 2654435761u;
    for (int i = 0; i < palette_key_count; ++i)
        signature = (signature ^ (uint32_t)(palette_keys[i].action * 131 + (int)palette_keys[i].rect.left * 7 +
                                            (int)palette_keys[i].rect.top)) * 16777619u;
    if (signature != logged && menu_log()) {
        logged = signature;
        fprintf(stderr, "nova-palette-keys frame=%" PRIu64 " shown=%d moving=%d", display_frames(), palette_key_count,
                count - palette_key_count);
        for (int i = 0; i < palette_key_count; ++i)
            fprintf(stderr, " %d@%.0f,%.0f", palette_keys[i].action, palette_keys[i].rect.left, palette_keys[i].rect.top);
        fprintf(stderr, "\n");
    }
}

static void subpalette_key_targets(const uint32_t *parts, unsigned count);

static void palette_key_targets(void)
{
    // The pad is read several times a frame, and reads within one frame can catch the tree mid-rebuild: the
    // keys are read once a frame, so a place has to hold over PALETTE_SETTLE frames, not calls.
    static uint64_t read_frame = UINT64_MAX;
    const uint64_t frame = display_frames();
    if (frame == read_frame)
        return;
    read_frame = frame;
    palette_key_count = 0;
    uint32_t parts[PANEL_PARTS];
    const unsigned count = nova_layout_shown_parts(parts, PANEL_PARTS);
    NovaRect rows[PALETTE_ROW_LIMIT], legends[4], header = {0};
    int row_count = 0, legend_count = 0, header_pattern = -1;
    bool palette_screen = false;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t part = parts[i];
        NovaRect icon[4], name[4], pallet, first, second, pill;
        bool row = true, placed = true, names = true;
        for (int k = 0; k < 4; ++k) {
            placed = placed && numbered_cast(part, "Cast_ButtonIcon", k + 1, true, &icon[k]);
            names = names && numbered_cast(part, "TextBox_PotonArtsName", k + 1, true, &name[k]);
        }
        // A palette row: square, triangle, then the red square and triangle, left to right on one line
        // (the slot detail has the same casts one under another).
        for (int k = 1; k < 4 && placed; ++k)
            placed = fabsf(icon[k].top - icon[0].top) < 3.0f && icon[k].left > icon[k - 1].left;
        for (int k = 0; k < 4 && placed; ++k)
            row = row && numbered_cast(part, "Cast_ButtonIcon", k + 1, false, &icon[k]);
        if (placed && nova_layout_cast_placed(part, "Cast_Pallet_Icon_1", &pallet)) {
            palette_screen = true;  // shown, if slid off the canvas on the attack list
            if (row)
                for (int k = 0; k < 4; ++k)
                    add_palette_key(&icon[k], NOVA_WEAPON_1 + k);
            continue;
        }
        // The attack list's header: the chosen slot's button on its own base.
        if (nova_layout_cast(part, "Cast_ButtonBase1", &pallet) && nova_layout_cast(part, "Cast_ButtonIcon1", &header) &&
            !numbered_cast(part, "Cast_ButtonIcon", 2, true, &icon[1])) {
            header_pattern = nova_layout_cast_pattern(part, "Cast_ButtonIcon1");
            continue;
        }
        // The slot detail: one button per name; the first one's own place is not where it is drawn, so
        // each sits where the second sits beside its name.
        if (names && nova_layout_cast(part, "Cast_ButtonIcon2", &icon[1])) {
            const float dy = icon[1].top - name[1].top, h = icon[1].bottom - icon[1].top;
            for (int k = 0; k < 4 && row_count < PALETTE_ROW_LIMIT; ++k)
                rows[row_count++] = (NovaRect){icon[1].left, name[k].top + dy, icon[1].right, name[k].top + dy + h};
        } else if (numbered_cast(part, "Cast_ButtonIcon", 1, false, &icon[0]) &&
                   !numbered_cast(part, "Cast_ButtonIcon", 2, true, &icon[1]) && row_count < PALETTE_ROW_LIMIT) {
            rows[row_count++] = icon[0];  // a slot list row
        }
        // The legend: an R pill between the up and down arrows.
        if (legend_count < 4 && nova_layout_cast(part, "Cast_Cursor1", &first) &&
            nova_layout_cast(part, "Cast_Cursor2", &second) &&
            (nova_layout_cast(part, "Cast_Button1", &pill) || nova_layout_cast(part, "Cast_ButtonIcon5", &pill)) &&
            pill.left >= fminf(first.left, second.left) && pill.right <= fmaxf(first.right, second.right)) {
            bool any = false;
            NovaRect total = {0};
            nova_layout_include(&total, &first, &any);
            nova_layout_include(&total, &second, &any);
            nova_layout_include(&total, &pill, &any);
            legends[legend_count++] = total;
        }
    }
    // A legend owns the two rows just above it and the two just below, to its left: triangle then square.
    for (int l = 0; l < legend_count; ++l) {
        const NovaRect *legend = &legends[l];
        const float middle = (legend->top + legend->bottom) * 0.5f;
        NovaRect above[PALETTE_ROW_LIMIT], below[PALETTE_ROW_LIMIT];
        int up = 0, down = 0;
        for (int r = 0; r < row_count; ++r) {
            const float x = (rows[r].left + rows[r].right) * 0.5f, y = (rows[r].top + rows[r].bottom) * 0.5f;
            if (x < legend->left - 200.0f || x > legend->left || fabsf(y - middle) > 90.0f)
                continue;
            if (y < middle)
                above[up++] = rows[r];
            else
                below[down++] = rows[r];
        }
        if (up != 2 || down != 2)
            continue;
        if (options.list && options.count == 4) {
            const int focus = list_focus(options.list);
            if (focus >= 0 && focus < 4)
                palette_red = focus >= 2;
        }
        qsort(above, 2, sizeof above[0], by_top);
        qsort(below, 2, sizeof below[0], by_top);
        add_palette_key(&above[0], NOVA_WEAPON_2);
        add_palette_key(&above[1], NOVA_WEAPON_1);
        add_palette_key(&below[0], NOVA_WEAPON_4);
        add_palette_key(&below[1], NOVA_WEAPON_3);
        add_palette_key(legend, PALETTE_LEGEND);
    }
    if (palette_screen && (header_pattern == 1 || header_pattern == 2))
        add_palette_key(&header, (header_pattern == 2 ? NOVA_WEAPON_1 : NOVA_WEAPON_2) + (palette_red ? 2 : 0));
    subpalette_key_targets(parts, count);
    palette_settle();
}

// Subpalette Menu (Equip) shows each subpalette as the Vita's: cells Cast_Pallet_Icon_1..5 down the right
// side, 6..10 along the bottom from right to left. On the PC cells 1-5 are keys 1-5 and
// 6-10 are F1-F5 (nova_subpage.c), so each cell shows the key it lands on. The
// panel in front is labelled: of the ten-cell groups wholly on the canvas (the back panels number from 11,
// 21, 31), the one highest up.
static void subpalette_key_targets(const uint32_t *parts, unsigned count)
{
    NovaRect best[10];
    bool found = false;
    for (unsigned i = 0; i < count; ++i) {
        for (int base = 0; base <= 30; base += 10) {
            NovaRect cells[10];
            bool whole = true;
            for (int k = 0; k < 10 && whole; ++k) {
                whole = numbered_cast(parts[i], "Cast_Pallet_Icon_", base + k + 1, true, &cells[k]) &&
                        cells[k].left >= 0.0f && cells[k].right <= 960.0f && cells[k].top >= 0.0f && cells[k].bottom <= 544.0f;
            }
            // The Vita's shape: a column of five, then a row of five under it running right to left.
            for (int k = 1; k < 5 && whole; ++k)
                whole = cells[k].top > cells[k - 1].top && fabsf(cells[k].left - cells[0].left) < 3.0f;
            for (int k = 6; k < 10 && whole; ++k)
                whole = cells[k].left < cells[k - 1].left && fabsf(cells[k].top - cells[5].top) < 3.0f;
            whole = whole && cells[5].top > cells[4].top;
            if (whole && (!found || cells[0].top < best[0].top)) {
                memcpy(best, cells, sizeof best);
                found = true;
            }
        }
    }
    for (int k = 0; found && k < 10; ++k)
        add_palette_key(&best[k], PALETTE_SLOT_KEY + k + 1);
}

int nova_menu_palette_keys(float (*keys)[5], int limit)
{
    pthread_mutex_lock(&menu_lock);
    int count = 0;
    for (; count < palette_key_count && count < limit; ++count) {
        const struct PaletteKey *key = &palette_keys[count];
        keys[count][0] = key->rect.left;
        keys[count][1] = key->rect.top;
        keys[count][2] = key->rect.right;
        keys[count][3] = key->rect.bottom;
        keys[count][4] = (float)key->action;
    }
    pthread_mutex_unlock(&menu_lock);
    return count;
}

void nova_menu_axes(uint8_t axes[4])
{
    // Once a frame the drag since the last frame becomes a push, past the stick's dead zone at once and
    // full at 5 points a frame; the game may read the pad more than once a frame, so every read gets it.
    // A mouse reports every few frames when it moves slowly: the push holds VIEW_HOLD frames.
    enum { VIEW_HOLD = 4 };
    static uint64_t last_frame, hold_until;
    static float push[2];
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&menu_lock);
    const bool active = view_drag.active && seen_within(&view_seen, EVENT_WINDOW);
    if (!active)
        view_drag.active = false;
    if (frame != last_frame) {
        last_frame = frame;
        // The view follows the hand: drawn down, the camera goes up and the character down the screen.
        const float d[2] = {view_drag.dx, -view_drag.dy};
        view_drag.dx = view_drag.dy = 0.0f;
        if (fabsf(d[0]) >= 0.5f || fabsf(d[1]) >= 0.5f) {
            for (int i = 0; i < 2; ++i)
                push[i] = fabsf(d[i]) < 0.5f ? 0.0f : copysignf(fminf(127.0f, 48.0f + fabsf(d[i]) * 16.0f), d[i]);
            hold_until = frame + VIEW_HOLD;
            if (menu_log())
                fprintf(stderr, "nova-view turn frame=%" PRIu64 " by=%.0f,%.0f\n", frame, d[0], d[1]);
        } else if (frame > hold_until) {
            push[0] = push[1] = 0.0f;
        }
    }
    pthread_mutex_unlock(&menu_lock);
    for (int i = 0; active && i < 2; ++i)
        if (push[i] != 0.0f)
            axes[2 + i] = (uint8_t)(push[i] > 0.0f ? 127.0f + push[i] : 128.0f + push[i]);
}

void nova_menu_pad(uint32_t *buttons)
{
    pthread_mutex_lock(&menu_lock);
    const uint64_t frame = display_frames();
    if (menu.request.active && menu.request.opening && !menu.request.object &&
        frame - menu.request.frame <= 3)
        *buttons |= MENU_START;
    if (advance.pending_cross && recently_seen(&advance_seen) && frame - advance.pending_cross <= 1)
        *buttons |= MENU_CROSS;
    pick_prompt();
    const bool live_prompt = enabled() && prompt_ready();
    atomic_store_explicit(&prompt_seen, live_prompt ? frame : 0, memory_order_release);
    if (prompt.requested >= 0 && (!live_prompt || frame - prompt.request_frame > REQUEST_LIFE))
        prompt.requested = -1;
    if (live_prompt && prompt.requested >= 0 && !overlay_game_paused() && !overlay_dialog_active()) {
        *buttons |= prompt.confirm ? nova_menu_confirm_button() : MENU_DOWN;
        prompt.sent = true;
    }
    if (prompt.step && (!live_prompt || frame - prompt.step_frame > REQUEST_LIFE))
        prompt.step = 0;
    if (live_prompt && prompt.step && prompt.requested < 0 && !overlay_game_paused() && !overlay_dialog_active())
        *buttons |= prompt.step < 0 ? MENU_LEFT : MENU_RIGHT;
    // A message window's layout is shown a few frames before its widget registers and a few after it
    // closes; those frames belong to the message adapter. A panel counts once it has stood PANEL_SETTLE
    // frames with no message window around (under a closing Yes/No the hover
    // stepped and confirmed in Lutina's list).
    const bool live_panel = enabled() && !live_prompt && find_panel() && frame - panel.since >= PANEL_SETTLE &&
                            !seen_within(&prompt_seen, PANEL_AFTER_PROMPT);
    atomic_store_explicit(&panel_seen, live_panel ? frame : 0, memory_order_release);
    if (panel.requested >= 0 && (!live_panel || frame - panel.request_frame > REQUEST_LIFE))
        panel.requested = -1;
    // A press, a frame up, and the next step once the window's focus cast has turned (STEP_GAP, STEP_RETRY).
    if (live_panel && panel.requested >= 0 && frame - panel.step_frame >= STEP_GAP &&
        (panel.focus != panel.step_focus || frame - panel.step_frame >= STEP_RETRY) && !overlay_game_paused() &&
        !overlay_dialog_active()) {
        if (panel.focus != panel.requested) {
            const bool forward = panel.requested > panel.focus;
            *buttons |= panel.vertical ? (forward ? MENU_DOWN : MENU_UP) : (forward ? MENU_RIGHT : MENU_LEFT);
        } else {
            if (panel.confirm)
                *buttons |= nova_menu_confirm_button();
            if (menu_log())
                fprintf(stderr, "nova-panel input frame=%" PRIu64 " button=%d confirm=%d\n", frame, panel.focus,
                        (int)panel.confirm);
            panel.requested = -1;
        }
        panel.step_frame = frame;
        panel.step_focus = panel.focus;
    }
    if (nova_world_enabled())
        scan_scene_lists();
    const bool live_choice = enabled() && !live_prompt && !live_panel && choice_ready(choice.object);
    atomic_store_explicit(&choice_seen, live_choice ? frame : 0, memory_order_release);
    if (choice.requested >= 0 && (!live_choice || frame - choice.request_frame > REQUEST_LIFE))
        choice.requested = -1;
    if (live_choice && choice.requested >= 0 && !overlay_game_paused() && !overlay_dialog_active()) {
        // Step first; the confirm follows once the focus is on the wanted choice.
        const bool there = (int)RD32(choice.object + 0x198u) == choice.requested;
        if (!there)
            *buttons |= MENU_DOWN;
        else if (choice.confirm)
            *buttons |= nova_menu_confirm_button();
        else
            choice.requested = -1;
        choice.sent = true;
    }
    uint32_t active = 0;
    for (int i = LIST_SLOTS - 1; i >= 0 && !active; --i)
        if (live_lists[i] && list_accepts_input(live_lists[i]))
            active = live_lists[i];
    if (active != options.list) {
        if (menu_log())
            fprintf(stderr, "nova-settings active frame=%" PRIu64 " list=%08" PRIx32 " type=%08" PRIx32
                    " slots=%" PRIu32 " page=%" PRIu32 "\n", frame, active, active ? RD32(active) : 0u,
                    active ? (RD32(active + 0x1f0u) - RD32(active + 0x1ecu)) / 4u : 0u,
                    active ? RD32(active + 0x1b8u) : 0u);
        options.list = active;
        options.requested = -1;
        options.row = 0;
    }
    const bool ready = active != 0 && !touch_only_test();
    atomic_store_explicit(&settings_seen, ready ? frame : 0, memory_order_release);
    if (ready) {
        settings_item(options.list, -1, &options.count);
        const int row = list_focus(options.list);
        if (row >= 0 && row < options.count)
            options.row = row;
    }
    target_count = 0;
    if (live_prompt)
        prompt_targets();
    if (live_choice)
        choice_targets();
    if (live_panel)
        for (int i = 0; i < panel.count; ++i)
            add_target(TARGET_PANEL, i, &panel.buttons[i]);
    hint_targets(frame);
    if (ready || live_choice || live_prompt)
        button_targets();
    if (enabled() && !nova_world_active() && !live_prompt && !live_choice && !live_panel)
        grid_targets();
    else
        grid.found = false;
    bool view = false;
    if (enabled() && !nova_world_active()) {
        uint32_t parts[512];
        const unsigned count = nova_layout_shown_parts(parts, 512);
        for (unsigned p = 0; p < count && !view; ++p)
            view = nova_layout_has_cast(parts[p], "Cast_Camera") && nova_layout_has_cast(parts[p], "Cast_Button_Select");
    }
    atomic_store_explicit(&view_seen, view ? frame : 0, memory_order_release);
    // A click holds its button for a few frames: the screens step on their own tick, which may
    // not read every input frame.
    if (help_bar.press) {
        help_bar.held = help_bar.press;
        help_bar.held_until = frame + 4;
        help_bar.press = 0;
    }
    if (help_bar.held && frame <= help_bar.held_until && !overlay_game_paused() && !overlay_dialog_active())
        *buttons |= help_bar.held;
    else
        help_bar.held = 0;
    if (ready)
        list_targets(options.list);
    if (menu_log()) {
        // Test aid: where the keyboard's focus went (list row, lit category icon).
        static uint32_t logged_list;
        static int logged_row = -2, logged_icon = -2;
        NovaRect icons[STRIP_LIMIT];
        int lit = -1;
        const int row = ready ? list_focus(options.list) : -1;
        const int icon = ready && strip_state(options.list, icons, &lit) ? lit : -1;
        if (options.list != logged_list || row != logged_row || icon != logged_icon)
            fprintf(stderr, "nova-list focus frame=%" PRIu64 " list=%08" PRIx32 " row=%d count=%d icon=%d\n", frame,
                    options.list, row, options.count, icon);
        logged_list = options.list;
        logged_row = row;
        logged_icon = icon;
    }
    if (late_click.pending && frame - late_click.frame > EVENT_WINDOW) {
        late_click.pending = false;
    } else if (late_click.pending && ready) {
        const struct Target *target = hit_target(late_click.x, late_click.y, TARGET_ROW, TARGET_INCREASE);
        if (target) {
            if (menu_log())
                fprintf(stderr, "nova-settings late click frame=%" PRIu64 " after=%" PRIu64 "\n", frame,
                        frame - late_click.frame);
            request_list_click(target);
            late_click.pending = false;
        }
    }
    if (title.ready && frame - title.frame <= 2)
        title_targets();
    if (recently_seen(&tutorial_seen))
        tutorial_targets();
    else
        memset(&help, 0, sizeof help);
    if (recently_seen(&advance_seen))
        advance_targets();
    if (recently_seen(&menu_seen))
        menu_targets();
    // The game's touch: closed world, no window of an adapter, no scene script, no other screen adapter but
    // the lists, whose controls the touch parts keep clear of. The root menu stays live under the screens it
    // opens (Items, Journal): only its own tabs (phases 3 and 4) keep the touch off.
    const bool live_title = title.ready && frame - title.frame <= 2;
    const bool root_menu = recently_seen(&menu_seen) && (menu.phase == 3 || menu.phase == 4);
    const bool scene_touch = enabled() && !nova_world_active() && !live_prompt && !live_panel && !live_choice &&
                             !root_menu && !recently_seen(&tutorial_seen) && !live_title &&
                             !recently_seen(&advance_seen) && !seen_within(&runner_seen, EVENT_WINDOW) &&
                             !overlay_game_paused() && !overlay_dialog_active();
    if (scene_touch) {
        control_touch_targets();
        scene_touch_targets(frame, ready);
    }
    else
        scene_touch_reset();
    bool any_touch = false;
    for (unsigned t = 0; t < target_count && !any_touch; ++t)
        any_touch = targets[t].kind == TARGET_TOUCH && !targets[t].index;
    atomic_store_explicit(&touch_seen, any_touch ? frame : 0, memory_order_release);
    if (menu_log())
        log_targets(frame);
    if (enabled() && !nova_world_active())
        palette_key_targets();
    else
        palette_key_count = palette_seen_count = 0;
    if (options.requested >= 0 && frame - options.request_frame > REQUEST_LIFE)
        options.requested = -1;
    if (strip.requested >= 0 && (!ready || live_prompt || live_choice || frame - strip.request_frame > 180))
        strip.requested = -1;
    // The Skill Board cursor: one D-pad press at a time, the next once the cursor has stood still GRID_SETTLE
    // frames in its new place (it slides), sideways first; on the slot, the confirm.
    if (grid.requested >= 0 && (!grid.found || grid.requested >= (int)grid.count || live_prompt || live_choice ||
                                frame - grid.request_frame > 300 || grid.presses > GRID_PRESSES))
        grid.requested = -1;
    if (grid.requested >= 0 && !overlay_game_paused() && !overlay_dialog_active()) {
        const float x = (grid.cursor.left + grid.cursor.right) * 0.5f, y = (grid.cursor.top + grid.cursor.bottom) * 0.5f;
        grid.still = fabsf(x - grid.last_x) < 0.5f && fabsf(y - grid.last_y) < 0.5f ? grid.still + 1 : 0;
        grid.last_x = x;
        grid.last_y = y;
        const NovaRect *cell = &grid.cells[grid.requested];
        if (grid.still >= GRID_SETTLE && frame - grid.press_frame >= STEP_RETRY / 2) {
            uint32_t press;
            if (nova_layout_inside(cell, x, y))
                press = nova_menu_confirm_button();
            else if (x < cell->left || x > cell->right)
                press = x < cell->left ? MENU_RIGHT : MENU_LEFT;
            else
                press = y < cell->top ? MENU_DOWN : MENU_UP;
            help_bar.held = press;
            help_bar.held_until = frame + 2;
            *buttons |= press;
            grid.press_frame = frame;
            ++grid.presses;
            grid.still = 0;
            if (menu_log())
                fprintf(stderr, "nova-grid press frame=%" PRIu64 " cursor=%.0f,%.0f cell=%d buttons=%04" PRIx32 "\n", frame, x,
                        y, grid.requested, press);
            if (press == nova_menu_confirm_button())
                grid.requested = -1;
        }
    }
    if (strip.requested >= 0 && !overlay_game_paused() && !overlay_dialog_active()) {
        NovaRect icons[STRIP_LIMIT];
        int lit = -1;
        const unsigned icon_count = strip_state(options.list, icons, &lit);
        if (!icon_count || lit == strip.requested || strip.requested >= (int)icon_count) {
            strip.requested = -1;
        } else if (frame - strip.press_frame >= STEP_GAP &&
                   (lit != strip.pressed_lit || frame - strip.press_frame >= STEP_RETRY)) {
            *buttons |= strip.requested < lit ? MENU_L : MENU_R;
            strip.press_frame = frame;
            strip.pressed_lit = lit;
        }
    }
    // A value click for the other box: L or R first, once a press, until the game lights that box; then the
    // arrow. Only a row whose box is known lit is switched (value_column), and four presses at most.
    int column = -1;
    if (ready && !live_prompt && options.requested >= 0 && !options.sent &&
        (options.action == LIST_DECREASE || options.action == LIST_INCREASE))
        column = value_column(options.list);
    if (column < 0 && options.paired && options.requested >= 0 && !options.sent && frame - options.paired_frame < 20 &&
        (options.action == LIST_DECREASE || options.action == LIST_INCREASE)) {
        options.request_frame = frame;  // the row took the focus just now: its box lights a frame or two later
    } else if (column >= 0 && column != options.column && options.column_presses < 4 && !overlay_game_paused() &&
               !overlay_dialog_active()) {
        if (frame - options.column_frame >= STEP_RETRY) {
            // Held a few frames as a hint click is: the list does not read every input frame.
            help_bar.held = options.column ? MENU_R : MENU_L;
            help_bar.held_until = frame + 3;
            *buttons |= help_bar.held;
            options.column_frame = frame;
            ++options.column_presses;
            if (menu_log())
                fprintf(stderr, "nova-settings column frame=%" PRIu64 " lit=%d want=%d\n", frame, column, options.column);
        }
        options.request_frame = frame;  // the value press is still to come
    } else if (ready && !live_prompt && options.requested >= 0 && !overlay_game_paused() && !overlay_dialog_active()) {
        // The confirm is the menus' own button: Circle, or Cross with Recomp's Confirm button set to Cross.
        const uint32_t buttons_for[] = {MENU_DOWN, nova_menu_confirm_button(), MENU_LEFT, MENU_RIGHT};
        *buttons |= buttons_for[options.action];
        options.sent = true;
    }
    pthread_mutex_unlock(&menu_lock);
}

void nova_menu_tick(Cpu *cpu)
{
    if (!nova_world_enabled())
        return;
    const uint32_t object = cpu->r[0];
    if (!object || RD32(object) != 0x8241be44u)
        return;
    const uint32_t state = RD32(object + 8u);
    const uint32_t phase = RD32(object + 0xcu);
    const uint64_t frame = display_frames();
    pthread_mutex_lock(&menu_lock);
    if (menu.request.active) {
        if (frame - menu.request.frame > 240 || (menu.request.object && menu.request.object != object))
            menu.request.active = false;
        else if (menu.request.opening)
            menu.request.object = object;
    }
    if (menu_log() && (object != menu.object || phase != menu.phase))
        fprintf(stderr, "nova-menu frame=%" PRIu64 " object=%08" PRIx32 " state=%u phase=%u tab=%u row=%u group=%08" PRIx32 "\n",
                frame, object, state, phase, RD32(object + 0x7cu), RD32(object + 0x80u), RD32(object + 0x74u));
    if (menu_log() && object == menu.object && phase == menu.phase &&
        (RD32(object + 0x7cu) != menu.tab || RD32(object + 0x80u) != menu.row))
        fprintf(stderr, "nova-menu focus frame=%" PRIu64 " tab=%u row=%u\n", frame, RD32(object + 0x7cu), RD32(object + 0x80u));
    menu.object = object;
    menu.phase = phase;
    menu.tab = RD32(object + 0x7cu);
    menu.row = RD32(object + 0x80u);
    atomic_store_explicit(&menu_seen, state < 4 ? frame : 0, memory_order_release);
    pthread_mutex_unlock(&menu_lock);
}

static bool requested(uint32_t object)
{
    return menu.request.active && menu.request.object == object && menu.object == object;
}

void nova_menu_initial_selection(Cpu *cpu)
{
    const uint32_t object = cpu->r[10];
    pthread_mutex_lock(&menu_lock);
    if (requested(object) && menu.request.opening) {
        WR32(object + 0x78u, menu.request.initial_command);
        menu.request.opening = false;
    }
    pthread_mutex_unlock(&menu_lock);
}

// 0x81938916, the main menu's row step (0x819388f8, r7 the menu, r5 = r8 its row). The PC either asks for
// a row (a click, the wheel) or, while the selected tab's count is unknown, probes: the step then runs with
// the row it has, counts the tab's rows (0x81938980..0x8193898e: r1) and keeps the focus as it is.
int nova_menu_seek_row(Cpu *cpu)
{
    pthread_mutex_lock(&menu_lock);
    const uint32_t object = cpu->r[7];
    const bool seek = requested(object) && menu.request.tab == menu.tab && menu.request.row != menu.row;
    const bool probe = !seek && nova_world_enabled() && object == menu.object && RD32(object) == 0x8241be44u &&
                       (menu.count_object != object || menu.count_tab != RD32(object + 0x7cu));
    menu.probe = probe;
    pthread_mutex_unlock(&menu_lock);
    if (seek || probe)
        cpu->r[4] = 1;
    return seek || probe;
}

void nova_menu_row(Cpu *cpu)
{
    pthread_mutex_lock(&menu_lock);
    // r1: the rows of the selected tab, as the game counts them for its own step.
    const uint32_t object = cpu->r[7], tab = RD32(object + 0x7cu);
    if (object == menu.object && cpu->r[1] >= 1u && cpu->r[1] <= 8u) {
        if (menu_log() && (menu.count_object != object || menu.count_tab != tab || menu.rows != cpu->r[1]))
            fprintf(stderr, "nova-menu rows frame=%" PRIu64 " tab=%u rows=%u\n", display_frames(), tab, cpu->r[1]);
        menu.count_object = object;
        menu.count_tab = tab;
        menu.rows = cpu->r[1];
    }
    if (menu.probe) {
        cpu->r[5] = cpu->r[8];  // the row it has: the step changes nothing
        menu.probe = false;
    } else if (requested(cpu->r[7]) && menu.request.tab == menu.tab) {
        if (menu.request.row < cpu->r[1]) {
            cpu->r[5] = menu.request.row;
            menu.request.active = menu.request.confirm;
        } else {
            cpu->r[5] = cpu->r[8];
            menu.request.active = false;
        }
    }
    pthread_mutex_unlock(&menu_lock);
}

int nova_menu_tab(Cpu *cpu)
{
    pthread_mutex_lock(&menu_lock);
    const bool change = requested(cpu->r[9]) && menu.request.tab != menu.tab;
    if (change) {
        cpu->r[7] = menu.request.tab;
        cpu->r[8] = 1;
        if (!menu.request.row && !menu.request.confirm)
            menu.request.active = false;
    }
    pthread_mutex_unlock(&menu_lock);
    return change;
}

void nova_menu_confirm(Cpu *cpu)
{
    pthread_mutex_lock(&menu_lock);
    if (requested(cpu->r[10]) && menu.request.tab == menu.tab && menu.request.row == menu.row) {
        if (menu.request.confirm) {
            cpu->r[0] = 1;
            if (menu_log())
                fprintf(stderr, "nova-menu confirm frame=%" PRIu64 " tab=%u row=%u\n",
                        display_frames(), menu.tab, menu.row);
        }
        menu.request.active = false;
        menu.request.confirm = false;
    }
    pthread_mutex_unlock(&menu_lock);
}

void nova_menu_route(Cpu *cpu)
{
    // 8165ca98 routes a named layout node of a live scene (r0 scene, r1 name). Any node
    // 0x82407990 of that scene that holds a list of the stock base class registers it,
    // so categories, value rows and later lists share one adapter.
    const uint32_t scene = cpu->r[0], text = cpu->r[1];
    if (!scene || !text || RD32(scene + 8u) != 4u || !nova_world_enabled())
        return;
    const uint32_t begin = RD32(scene + 0x88u), end = RD32(scene + 0x8cu);
    if (!begin || end < begin || end - begin > 160u)
        return;
    const uint32_t length = RD32(text + 0x14u);
    const uint32_t characters = RD32(text + 0x18u) < 16u ? text + 4u : RD32(text + 4u);
    char name[48] = {0};
    if (characters && length < sizeof name)
        memcpy(name, G(characters), length);
    if (menu_log())
        fprintf(stderr, "nova-settings route frame=%" PRIu64 " scene=%08" PRIx32 " name=%s caller=%08" PRIx32 "\n",
                display_frames(), scene, name, cpu->r[14]);
    pthread_mutex_lock(&menu_lock);
    memcpy(scene_name, name, sizeof scene_name);
    remember_manager(scene);
    for (uint32_t item = begin; item < end; item += 4u) {
        const uint32_t node = RD32(item);
        if (!node || RD32(node) != SCENE_NODE)
            continue;
        const uint32_t rows = RD32(node + 0x24u), limit = RD32(node + 0x28u);
        if (!rows || limit <= rows || limit - rows > 32u)
            continue;
        for (uint32_t at = rows; at < limit; at += 4u)
            if (list_family(RD32(at)))
                remember_list(RD32(at));
    }
    pthread_mutex_unlock(&menu_lock);
}

void nova_list_shown(Cpu *cpu)
{
    // 815f3628 (list vtable +0x40) stores the input flags at +0x31/+0x32 and shows the rows.
    if (!nova_world_enabled() || !cpu->r[1])
        return;
    pthread_mutex_lock(&menu_lock);
    remember_list(cpu->r[0]);
    pthread_mutex_unlock(&menu_lock);
}

// 815f2710 (list vtable +0x08) runs every frame for each live list of the base class. A list that takes
// input joins the adapter the first frame it does, not after the first key reaches it: some screens (the
// bridge's Promise Orders / Talk, the Shield Shop's lists) neither route a node through 8165ca98 nor show
// the list through 815f3628. Known lists keep their order.
void nova_list_tick(Cpu *cpu)
{
    const uint32_t list = cpu->r[0];
    if (!nova_world_enabled() || !list_accepts_input(list))
        return;
    pthread_mutex_lock(&menu_lock);
    bool known = false;
    for (unsigned i = 0; i < LIST_SLOTS && !known; ++i)
        known = live_lists[i] == list;
    if (!known)
        remember_list(list);
    pthread_mutex_unlock(&menu_lock);
}

void nova_menu_settings_close(Cpu *cpu)
{
    pthread_mutex_lock(&menu_lock);
    forget_list(cpu->r[0]);
    if (options.list == cpu->r[0]) {
        options.list = 0;
        options.requested = -1;
        options.count = 0;
        atomic_store_explicit(&settings_seen, 0, memory_order_release);
    }
    pthread_mutex_unlock(&menu_lock);
}

static void describe_widget(uint32_t widget, uint32_t scene, uint32_t first, uint32_t end)
{
    static uint32_t described[32];
    bool known = false;
    for (unsigned i = 0; i < 32 && described[i] && !known; ++i)
        known = described[i] == widget;
    fprintf(stderr, "nova-widget frame=%" PRIu64 " scene=%08" PRIx32 " widget=%08" PRIx32 " type=%08" PRIx32
            " handler=%08" PRIx32 " commands=%u first=%u\n",
            display_frames(), scene, widget, RD32(widget), RD32(RD32(widget) + 0x28u), (end - first) / 4u, RD32(first));
    if (known)
        return;
    for (unsigned i = 0; i < 32; ++i)
        if (!described[i]) {
            described[i] = widget;
            break;
        }
    fprintf(stderr, "nova-widget-words widget=%08" PRIx32, widget);
    for (uint32_t off = 0; off < 0x200u; off += 4u)
        fprintf(stderr, " %03x:%08" PRIx32, off, RD32(widget + off));
    fprintf(stderr, "\n");
}

// Called with menu_lock held; releases it. Moves the prompt's focus the way its own
// handler does, then lets a confirm through to that handler.
static int prompt_input(Cpu *cpu, uint32_t widget, unsigned command)
{
    if (prompt.step && command == (prompt.step < 0 ? 10u : 11u)) {
        if (menu_log())
            fprintf(stderr, "nova-prompt step frame=%" PRIu64 " prompt=%08" PRIx32 " step=%d\n", display_frames(),
                    widget, prompt.step);
        prompt.step = 0;
        pthread_mutex_unlock(&menu_lock);
        return 0;
    }
    const bool ours = prompt.sent && prompt.requested >= 0 && display_frames() - prompt.request_frame <= REQUEST_LIFE;
    const bool confirm = prompt.confirm;
    const bool expected = confirm ? command == 0u : command >= 8u && command <= 0x14u;
    const int button = prompt.requested;
    if (!ours || !expected || !prompt_ready()) {
        pthread_mutex_unlock(&menu_lock);
        return 0;
    }
    prompt.requested = -1;
    pthread_mutex_unlock(&menu_lock);
    const int current = (int)RD32(widget + 0x124u);
    if (button != current) {
        const uint32_t table = RD32(widget);
        const GuestFn leave = recomp_lookup(RD32(table + 0x78u) & ~1u);
        const GuestFn refresh = recomp_lookup(RD32(table + 0x54u) & ~1u);
        if (!leave || !refresh) {
            cpu->r[0] = 0;
            return 1;
        }
        Cpu call = *cpu;
        call.r[0] = widget;
        call.r[1] = (uint32_t)button;
        leave(&call);
        if (!call.stop) {
            WR32(widget + 0x124u, (uint32_t)button);
            call.r[0] = widget;
            call.r[1] = 0;
            refresh(&call);
        }
        if (call.stop) {
            cpu->stop = call.stop;
            return 1;
        }
    }
    if (menu_log())
        fprintf(stderr, "nova-prompt input frame=%" PRIu64 " prompt=%08" PRIx32 " button=%d was=%d command=%u\n",
                display_frames(), widget, button, current, command);
    if (confirm)
        return 0;
    cpu->r[0] = 0;
    return 1;
}

int nova_menu_widget_input(Cpu *cpu)
{
    // 815e6d9c: the scene dispatcher (sb) is about to call vtable+0x28(widget r6, input r7).
    // Returning 1 skips that call with r0 = 0, as if the widget did not take the input.
    const uint32_t widget = cpu->r[6], input = cpu->r[7];
    if (!widget || !input || !nova_world_enabled())
        return 0;
    const uint32_t first = RD32(input + 4u), end = RD32(input + 8u);
    if (!first || end <= first || end - first > 64u)
        return 0;
    if (menu_log())
        describe_widget(widget, cpu->r[9], first, end);
    pthread_mutex_lock(&menu_lock);
    if (widget == prompt.object)
        return prompt_input(cpu, widget, RD32(first));
    if (widget == choice.object && choice.sent && choice.requested >= 0 && choice_ready(widget)) {
        const unsigned command = RD32(first);
        const uint32_t count = RD32(widget + 0x184u);
        if (command == 9u && (int)RD32(widget + 0x198u) != choice.requested) {
            WR32(widget + 0x198u, ((uint32_t)choice.requested + count - 1u) % count);
            if (menu_log())
                fprintf(stderr, "nova-choice input frame=%" PRIu64 " index=%d command=9\n", display_frames(),
                        choice.requested);
            if (!choice.confirm)
                choice.requested = -1;
        } else if (command == 0u && choice.confirm) {
            if (menu_log())
                fprintf(stderr, "nova-choice input frame=%" PRIu64 " index=%d command=0\n", display_frames(),
                        choice.requested);
            choice.requested = -1;
        }
        pthread_mutex_unlock(&menu_lock);
        return 0;
    }
    remember_list(widget);
    const bool ours = widget == options.list && options.sent && options.requested >= 0 &&
                      recently_seen(&settings_seen) && display_frames() - options.request_frame <= REQUEST_LIFE;
    const unsigned command = RD32(first);
    const enum ListAction action = options.action;
    const bool expected = action == LIST_CONFIRM ? command == 0u : command >= 8u && command <= 0x14u;
    if (!ours || !expected) {
        pthread_mutex_unlock(&menu_lock);
        return 0;
    }
    const unsigned row = (unsigned)options.requested;
    options.requested = -1;
    pthread_mutex_unlock(&menu_lock);
    const uint32_t item = settings_item(widget, (int)row, NULL);
    const GuestFn focus = recomp_lookup(0x815f3870u);
    if (!focus || !item) {
        if (menu_log())
            fprintf(stderr, "nova-settings reject frame=%" PRIu64 " row=%u item=%08" PRIx32 "\n",
                    display_frames(), row, item);
        cpu->r[0] = 0;
        return 1;
    }
    Cpu call = *cpu;
    call.r[0] = widget;
    call.r[1] = row;
    focus(&call);
    if (call.stop) {
        cpu->stop = call.stop;
        return 1;
    }
    if (menu_log())
        fprintf(stderr, "nova-settings input frame=%" PRIu64 " list=%08" PRIx32 " row=%u command=%u action=%d\n",
                display_frames(), widget, row, command, (int)action);
    if (action != LIST_FOCUS)
        return 0;
    pthread_mutex_lock(&menu_lock);
    if (options.after_focus != LIST_FOCUS && options.requested < 0) {
        // The row has the focus now: its value press follows, after the box it is for is lit.
        options.requested = (int)row;
        options.action = options.after_focus;
        options.after_focus = LIST_FOCUS;
        options.sent = false;
        options.request_frame = display_frames();
    }
    pthread_mutex_unlock(&menu_lock);
    cpu->r[0] = 0;
    return 1;
}

extern void nova_hud_panel_anchor(int tx, int ty, float *x, float *y);

void nova_test_pointer(uint32_t window, int x, int y, char kind)
{
    if (kind == 'l') {
        nova_layout_dump();
        return;
    }
    if (x < 0 || x >= 960 || y < 0 || y >= 544 || !kind || !strchr("mdufgrcbvpnashjxy", kind))
        return;
    float px, py;
    nova_hud_panel_anchor(x * 2, y * 2, &px, &py);
    SDL_Event e = {0};
    if (kind == 'f' || kind == 'g') {
        e.type = kind == 'f' ? SDL_EVENT_WINDOW_FOCUS_LOST : SDL_EVENT_WINDOW_FOCUS_GAINED;
        e.window.windowID = window;
    } else if (kind == 'm') {
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.windowID = window;
        e.motion.x = px;
        e.motion.y = py;
    } else if (kind == 'p' || kind == 'n') {
        e.type = SDL_EVENT_MOUSE_WHEEL;
        e.wheel.windowID = window;
        e.wheel.mouse_x = px;
        e.wheel.mouse_y = py;
        e.wheel.y = kind == 'p' ? 1.0f : -1.0f;
    } else {
        const bool captured = strchr("ashjxy", kind) != NULL;
        const bool down = strchr("drbahx", kind) != NULL;
        e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.windowID = window;
        e.button.x = px;
        e.button.y = py;
        e.button.which = captured ? NOVA_TEST_CAPTURE_MOUSE : 0;
        e.button.button = strchr("rchj", kind) ? SDL_BUTTON_RIGHT :
                          strchr("bvxy", kind) ? SDL_BUTTON_MIDDLE : SDL_BUTTON_LEFT;
        e.button.down = down;
    }
    SDL_PushEvent(&e);
}

void nova_menu_test_window(SDL_WindowID window)
{
    static unsigned used;
    const char *script = getenv("NOVA_PC_MENU_TEST");
    if (!script)
        return;
    const uint64_t frame = display_frames();
    for (unsigned i = 0; script && *script; ++i) {
        unsigned at;
        int x, y;
        char event_kind;
        if (sscanf(script, "%u:%d:%d:%c", &at, &x, &y, &event_kind) != 4 || at > frame)
            break;
        if (i >= used) {
            if (event_kind == 'l')
                nova_layout_dump();
            else
                nova_test_pointer(window, x, y, event_kind);
            used = i + 1;
        }
        const char *next = strchr(script, ',');
        script = next ? next + 1 : NULL;
    }
}
