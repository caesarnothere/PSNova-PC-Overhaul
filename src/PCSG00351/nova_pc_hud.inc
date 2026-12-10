extern "C" int nova_tutorial_focus(void);
extern "C" int nova_result_ready(void);
extern "C" int nova_tutorial_rect(int action, float rect[4]);
extern "C" void nova_menu_hud_control(int control, float left, float top, float right, float bottom);
extern "C" int nova_menu_palette_keys(float (*keys)[5], int limit);
enum { NOVA_HUD_RESULT, NOVA_HUD_HELP_CLOSE };

static void nova_hud_point(int tx, int ty, float *x, float *y)
{
    if (g_has_window) {
        nova_hud_panel_anchor(tx, ty, x, y);
    } else {
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        *x = tx * size.x / 1920.0f;
        *y = ty * size.y / 1088.0f;
    }
}

// The window area where the picture is seen. Fit leaves bars, fill crops the picture,
// so a host element placed on the game's frame alone could fall off screen.
static ImVec4 nova_hud_visible()
{
    if (g_has_window) {
        ImVec4 r;
        nova_hud_visible_rect(&r.x, &r.y, &r.z, &r.w);
        if (r.z > r.x && r.w > r.y)
            return r;
    }
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    return ImVec4(0.0f, 0.0f, size.x, size.y);
}

// The offset that moves box lo..hi fully inside the visible area with a margin.
// A box larger than the area keeps its top-left corner visible.
static ImVec2 nova_hud_keep_visible(ImVec2 lo, ImVec2 hi, float margin)
{
    const ImVec4 r = nova_hud_visible();
    ImVec2 shift(0.0f, 0.0f);
    if (hi.x + margin > r.z)
        shift.x = r.z - margin - hi.x;
    if (lo.x + shift.x - margin < r.x)
        shift.x = r.x + margin - lo.x;
    if (hi.y + margin > r.w)
        shift.y = r.w - margin - hi.y;
    if (lo.y + shift.y - margin < r.y)
        shift.y = r.y + margin - lo.y;
    return shift;
}

// ---- Shared drawing: Nova's pale-cyan text and the PC key caps ------------------------------------------

static const ImU32 NOVA_INK = IM_COL32(226, 246, 255, 255);
static const ImU32 NOVA_INK_DIM = IM_COL32(150, 168, 184, 255);

// Text with a thin dark outline, legible over any scene and over Nova's plates.
static void nova_text(ImDrawList *draw, float size, ImVec2 pos, ImU32 color, const char *text)
{
    ImFont *font = ImGui::GetFont();
    const float o = fmaxf(1.0f, size * 0.07f);
    const ImU32 edge = IM_COL32(0, 10, 20, (int)(200 * ((color >> IM_COL32_A_SHIFT) & 0xff) / 255));
    static const float dirs[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, 1}, {-1, 1}, {1, -1}};
    for (const auto &d : dirs)
        draw->AddText(font, size, ImVec2(pos.x + d[0] * o, pos.y + d[1] * o), edge, text);
    draw->AddText(font, size, pos, color, text);
}

static ImVec2 nova_text_size(float size, const char *text)
{
    return ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
}

// The mouse buttons are drawn as a mouse, as PC games show them: -1 for a key name.
static int nova_mouse_button(const char *key)
{
    static const char *const names[] = {"LMB", "RMB", "MMB", "Wheel"};
    for (int i = 0; i < 4; ++i)
        if (key && !strcmp(key, names[i]))
            return i;
    return -1;
}

// A small mouse height tall: dark body, light rim, the button (0 left, 1 right, 2 middle, 3 wheel) lit;
// the wheel adds up and down marks at its right. Returns its width; with draw off it only measures.
static float nova_draw_mouse(ImDrawList *draw, ImVec2 lo, float height, int button, bool lit = true)
{
    const float w = height * 0.72f, arrows = button == 3 ? height * 0.42f : 0.0f;
    if (!draw)
        return w + arrows;
    const ImVec2 hi(lo.x + w, lo.y + height);
    const float r = w * 0.48f, t = fmaxf(1.0f, height * 0.07f), cx = lo.x + w * 0.5f, split = lo.y + height * 0.45f;
    const ImU32 rim = lit ? IM_COL32(200, 232, 246, 240) : IM_COL32(110, 130, 146, 220);
    const ImU32 glow = lit ? IM_COL32(110, 214, 255, 255) : IM_COL32(70, 110, 130, 220);
    draw->AddRectFilled(lo, hi, IM_COL32(8, 22, 34, 235), r);
    if (button == 0)
        draw->AddRectFilled(ImVec2(lo.x + t, lo.y + t), ImVec2(cx, split), glow, r - t, ImDrawFlags_RoundCornersTopLeft);
    else if (button == 1)
        draw->AddRectFilled(ImVec2(cx, lo.y + t), ImVec2(hi.x - t, split), glow, r - t, ImDrawFlags_RoundCornersTopRight);
    if (button >= 2) {
        draw->AddLine(ImVec2(cx, lo.y + t), ImVec2(cx, split), rim, t);
        draw->AddRectFilled(ImVec2(cx - w * 0.15f, lo.y + height * 0.1f), ImVec2(cx + w * 0.15f, split - height * 0.03f),
                            glow, w * 0.15f);
    } else {
        draw->AddLine(ImVec2(cx, lo.y + t), ImVec2(cx, split), rim, t);
    }
    draw->AddLine(ImVec2(lo.x + t, split), ImVec2(hi.x - t, split), rim, t);
    draw->AddRect(lo, hi, rim, r, 0, t);
    if (button == 3) {
        const float ax = hi.x + arrows * 0.55f, aw = arrows * 0.32f;
        draw->AddTriangleFilled(ImVec2(ax, lo.y + height * 0.08f), ImVec2(ax - aw, lo.y + height * 0.36f),
                                ImVec2(ax + aw, lo.y + height * 0.36f), rim);
        draw->AddTriangleFilled(ImVec2(ax, lo.y + height * 0.92f), ImVec2(ax - aw, lo.y + height * 0.64f),
                                ImVec2(ax + aw, lo.y + height * 0.64f), rim);
    }
    return w + arrows;
}

// A key cap: the key's Latin name on a small dark plate with Nova's cyan rim, or a mouse for the mouse
// buttons. Returns its width; with draw off it only measures. size is the text height, the cap is 1.3
// times as tall.
static float nova_draw_keycap(ImDrawList *draw, ImVec2 pos, float size, const char *key, bool lit = true)
{
    const int mouse = nova_mouse_button(key);
    if (mouse >= 0)
        return nova_draw_mouse(draw, pos, size * 1.3f, mouse, lit);
    const ImVec2 text = nova_text_size(size, key);
    const float pad = size * 0.34f, height = size * 1.3f;
    const float width = fmaxf(text.x + 2.0f * pad, height);
    if (draw) {
        const ImVec2 hi(pos.x + width, pos.y + height);
        const float round = size * 0.24f;
        draw->AddRectFilled(pos, hi, IM_COL32(6, 22, 34, 232), round);
        draw->AddRectFilledMultiColor(ImVec2(pos.x + 1.0f, pos.y + 1.0f), ImVec2(hi.x - 1.0f, pos.y + height * 0.5f),
                                      IM_COL32(60, 130, 170, 70), IM_COL32(60, 130, 170, 70),
                                      IM_COL32(60, 130, 170, 0), IM_COL32(60, 130, 170, 0));
        draw->AddRect(pos, hi, lit ? IM_COL32(128, 208, 240, 235) : IM_COL32(96, 120, 140, 200), round, 0,
                      fmaxf(1.0f, size * 0.08f));
        draw->AddText(ImGui::GetFont(), size, ImVec2(pos.x + (width - text.x) * 0.5f, pos.y + (height - text.y) * 0.5f),
                      lit ? IM_COL32_WHITE : NOVA_INK_DIM, key);
    }
    return width;
}

// The PC's own button in Nova's style: the name bar plate, a key cap and the command.
static void nova_command_button(ImDrawList *draw, ImVec2 lo, ImVec2 hi, const char *key, const char *label)
{
    const float h = hi.y - lo.y;
    if (!nova_draw_sprite_bar(draw, NOVA_SPRITE_BAR, lo, hi)) {
        draw->AddRectFilled(lo, hi, IM_COL32(14, 42, 60, 240), h * 0.2f);
        draw->AddRect(lo, hi, IM_COL32(128, 208, 240, 220), h * 0.2f);
    }
    const float size = h * 0.46f;
    const float cap = nova_draw_keycap(nullptr, lo, size, key);
    const float gap = size * 0.45f;
    const float width = cap + gap + nova_text_size(size, label).x;
    float x = lo.x + fmaxf(h * 0.3f, (hi.x - lo.x - width) * 0.5f);
    const float y = lo.y + (h - size * 1.3f) * 0.5f;
    x += nova_draw_keycap(draw, ImVec2(x, y), size, key) + gap;
    nova_text(draw, size, ImVec2(x, lo.y + (h - nova_text_size(size, label).y) * 0.5f), NOVA_INK, label);
}

static void draw_nova_tutorial_keys()
{
    if (!nova_world_enabled() || (g_has_window && !window_kbm_active()))
        return;
    const int focus = nova_tutorial_focus();
    float close[4];
    // The hint covers the help window's own close label, wherever that window lays it out.
    if (focus < 0 || !nova_tutorial_rect(1, close))
        return;
    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    ImVec2 lo, hi;
    nova_hud_point((int)(close[0] * 2.0f), (int)(close[1] * 2.0f), &lo.x, &lo.y);
    nova_hud_point((int)(close[2] * 2.0f), (int)(close[3] * 2.0f), &hi.x, &hi.y);
    const float scale = fminf((hi.y - lo.y) / 18.0f, (hi.x - lo.x) / 62.0f);
    if (!(scale > 0.0f))
        return;
    const ImVec2 hint_shift = nova_hud_keep_visible(lo, hi, 2.0f * scale);
    lo.x += hint_shift.x;
    lo.y += hint_shift.y;
    hi.x += hint_shift.x;
    hi.y += hint_shift.y;
    nova_menu_hud_control(NOVA_HUD_HELP_CLOSE, lo.x, lo.y, hi.x, hi.y);
    nova_command_button(draw, lo, hi, nova_action_key(NOVA_MENU), strcmp(host_lang(), "en") ? "閉じる" : "Close");
    float arrow[4];
    if (focus >= 2) {
        if (!nova_tutorial_rect(focus, arrow))
            return;
        nova_hud_point((int)(arrow[0] * 2.0f), (int)(arrow[1] * 2.0f), &lo.x, &lo.y);
        nova_hud_point((int)(arrow[2] * 2.0f), (int)(arrow[3] * 2.0f), &hi.x, &hi.y);
    }
    if (focus)
        draw->AddRect(lo, hi, IM_COL32(141, 227, 255, 255), 2.0f * scale, 0, 1.5f * scale);
}

static void draw_nova_result_command()
{
    if (!nova_result_ready() || (g_has_window && !window_kbm_active()))
        return;
    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    ImVec2 lo, hi;
    // The PC's own button in the bottom-right corner of the result screen, which has none for it.
    nova_hud_point(1616, 1016, &lo.x, &lo.y);
    nova_hud_point(1878, 1080, &hi.x, &hi.y);
    const float scale = fminf((hi.y - lo.y) / 32.0f, (hi.x - lo.x) / 131.0f);
    if (!(scale > 0.0f))
        return;
    const ImVec2 shift = nova_hud_keep_visible(lo, hi, 2.0f * scale);
    lo.x += shift.x;
    lo.y += shift.y;
    hi.x += shift.x;
    hi.y += shift.y;
    nova_menu_hud_control(NOVA_HUD_RESULT, lo.x, lo.y, hi.x, hi.y);
    nova_command_button(draw, lo, hi, "Enter", strcmp(host_lang(), "en") ? "次へ" : "Continue");
}

// Equip Gran Arts: the world's weapon keys over the Vita's buttons of the attack palette screens (LMB, RMB,
// Q, E on the palette rows and the slot lists), and the R legend between the two sets covered: on the PC
// Q and E fire the red set themselves. Places come from the game's live layout (nova_menu_palette_keys).
static void draw_nova_palette_keys()
{
    if (g_has_window && !window_kbm_active())
        return;
    float keys[48][5];
    const int count = nova_menu_palette_keys(keys, 48);
    if (count <= 0)
        return;
    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    for (int i = 0; i < count; ++i) {
        ImVec2 lo, hi;
        nova_hud_point((int)lroundf(keys[i][0] * 2.0f), (int)lroundf(keys[i][1] * 2.0f), &lo.x, &lo.y);
        nova_hud_point((int)lroundf(keys[i][2] * 2.0f), (int)lroundf(keys[i][3] * 2.0f), &hi.x, &hi.y);
        const float h = hi.y - lo.y, w = hi.x - lo.x;
        if (!(h > 4.0f && w > 4.0f))
            continue;
        const int action = (int)keys[i][4];
        if (action > 1000 && action <= 1010) {
            // Subpalette Menu: the cell's world key in its top left corner, clear of the item and its count.
            const int cell = action - 1001;
            const char *key = nova_keycap((SDL_Scancode)((cell < 5 ? SDL_SCANCODE_1 : SDL_SCANCODE_F1) + cell % 5));
            const float size = h * 0.3f;
            nova_draw_keycap(draw, ImVec2(lo.x + h * 0.04f, lo.y + h * 0.04f), size, key);
            continue;
        }
        if (action < 0) {
            // The legend: one quiet divider line across where the arrows and the R pill were.
            draw->AddRectFilled(ImVec2(lo.x - 1.0f, lo.y - 1.0f), ImVec2(hi.x + 1.0f, hi.y + 1.0f),
                                IM_COL32(10, 30, 44, 255), h * 0.3f);
            draw->AddLine(ImVec2(lo.x + h * 0.3f, (lo.y + hi.y) * 0.5f), ImVec2(hi.x - h * 0.3f, (lo.y + hi.y) * 0.5f),
                          IM_COL32(128, 208, 240, 150), fmaxf(1.0f, h * 0.08f));
            continue;
        }
        const char *key = nova_action_key(action);
        const int mouse = nova_mouse_button(key);
        // A plate the glyph's size covers the menu picture; the key sits on it, centred.
        const float round = h * 0.24f;
        draw->AddRectFilled(lo, hi, IM_COL32(6, 22, 34, 255), round);
        if (mouse >= 0) {
            // The mouse as tall as the glyph, its lit button the only bright part of the plate.
            const float mh = h, mw = nova_draw_mouse(nullptr, ImVec2(), mh, mouse);
            nova_draw_mouse(draw, ImVec2(lo.x + (w - mw) * 0.5f, lo.y + (h - mh) * 0.5f), mh, mouse);
        } else {
            const float size = h / 1.3f, cw = nova_draw_keycap(nullptr, ImVec2(), size, key);
            nova_draw_keycap(draw, ImVec2(lo.x + (w - cw) * 0.5f, lo.y), size, key);
        }
    }
}

// ---- The pointer: Recomp's blue touch ring as the system cursor -------------------------------------------
//
// The PC profile's arrow is the ring Recomp draws for a touch (radius 14, crosshair 4 past it, Nova blue),
// made a real cursor: the system moves it, so it never trails the mouse the way a drawn mark would. Filled
// while the left button is down, as the touch mark is.
static SDL_Cursor *nova_make_ring_cursor(bool pressed)
{
    float scale = 1.0f;
    if (SDL_Window *window = SDL_GetMouseFocus())
        scale = SDL_GetWindowDisplayScale(window);
    if (!(scale >= 1.0f))
        scale = 1.0f;
    const float r = 14.0f * scale, reach = r + 4.0f * scale, line = 0.75f * scale, rim = 1.25f * scale;
    const int size = (int)ceilf(2.0f * reach + 4.0f * scale) | 1, c = size / 2;
    SDL_Surface *surface = SDL_CreateSurface(size, size, SDL_PIXELFORMAT_RGBA32);
    if (!surface)
        return nullptr;
    auto cover = [](float d) { return fminf(1.0f, fmaxf(0.0f, 0.5f - d)); };
    for (int y = 0; y < size; ++y) {
        unsigned char *row = (unsigned char *)surface->pixels + y * surface->pitch;
        for (int x = 0; x < size; ++x) {
            const float dx = x - c, dy = y - c, d = sqrtf(dx * dx + dy * dy);
            // Layers over transparency: the fill, a dark halo that keeps the ring visible on light ground,
            // the ring and the crosshair in Nova blue.
            float a = d < r ? cover(d - r) * (pressed ? 0.47f : 0.18f) : 0.0f, red = 80, green = 200, blue = 255;
            const float halo = cover(fabsf(d - r) - rim - 1.2f * scale) * 0.55f;
            const float ring = cover(fabsf(d - r) - rim);
            const float cross = fmaxf(cover(fabsf(dy) - line) * cover(fabsf(dx) - reach),
                                      cover(fabsf(dx) - line) * cover(fabsf(dy) - reach));
            auto over = [&](float cr, float cg, float cb, float ca) {
                const float out = ca + a * (1.0f - ca);
                if (out <= 0.0f)
                    return;
                red = (cr * ca + red * a * (1.0f - ca)) / out;
                green = (cg * ca + green * a * (1.0f - ca)) / out;
                blue = (cb * ca + blue * a * (1.0f - ca)) / out;
                a = out;
            };
            if (a > 0.0f) {
                red = 20;
                green = 70;
                blue = 110;
            }
            over(0, 12, 24, halo);
            over(80, 200, 255, ring * 0.92f);
            over(80, 200, 255, cross * 0.92f);
            row[x * 4 + 0] = (unsigned char)red;
            row[x * 4 + 1] = (unsigned char)green;
            row[x * 4 + 2] = (unsigned char)blue;
            row[x * 4 + 3] = (unsigned char)(a * 255.0f + 0.5f);
        }
    }
    SDL_Cursor *cursor = SDL_CreateColorCursor(surface, c, c);
    SDL_DestroySurface(surface);
    return cursor;
}

// After the ImGui backend picks the OS cursor: where it shows the arrow, the ring stands in.
static void nova_ring_cursor_apply()
{
    if (!nova_world_enabled() || ImGui::GetIO().MouseDrawCursor || ImGui::GetMouseCursor() != ImGuiMouseCursor_Arrow)
        return;
    static SDL_Cursor *ring[2];
    static float made_scale;
    // A monitor of another scale: the ring keeps its size on screen. (No mouse focus, no new scale.)
    SDL_Window *window = SDL_GetMouseFocus();
    const float scale = window ? SDL_GetWindowDisplayScale(window) : made_scale;
    static SDL_Cursor *retired;   // the old ring still on screen: freed once the new one replaces it
    if (scale != made_scale) {
        for (SDL_Cursor *&cursor : ring) {
            if (cursor && cursor == SDL_GetCursor())
                retired = cursor;
            else if (cursor)
                SDL_DestroyCursor(cursor);
            cursor = nullptr;
        }
        made_scale = scale;
    }
    const bool pressed = (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK) != 0;
    if (!ring[pressed])
        ring[pressed] = nova_make_ring_cursor(pressed);
    if (ring[pressed] && SDL_GetCursor() != ring[pressed])
        SDL_SetCursor(ring[pressed]);
    if (retired && SDL_GetCursor() != retired) {
        SDL_DestroyCursor(retired);
        retired = nullptr;
    }
}

// ---- The combat HUD ----------------------------------------------------------------------------------------
//
// Two Nova panels of one height in the picture's bottom-right corner, where the hidden Vita palettes were,
// clear of the character in the middle (PSO2's palette corner; GW2 and Lost Ark's one-frame grids; Path of
// Exile 2's mouse buttons drawn as a mouse):
//
//      ┌ ◆1 /3            [R] ┐ ┌ ⬡       [Tab] ┐
//      │ [F1][F2][F3][F4][F5] │ │ [ Q ][ E ]     │
//      │ [ 1][ 2][ 3][ 4][ 5] │ │ [LMB][RMB]     │
//      └──────────────────────┘ └────────────────┘
//
// Every cell is the same Nova frame with its key as a small cap on its top-left corner. Sizes are in units
// of Nova's 960 x 544 frame, so the block keeps its proportions in every window shape, picture mode and DPI.

struct NovaHud {
    float u;             // one unit of Nova's frame in window pixels, times the HUD size setting
    float cell, gap;     // cell side and the gap between cells
    float pad, head;     // panel inner margin and header height
    ImVec4 sub;          // the sub palette panel
    ImVec4 weapon;       // the weapon panel
    ImVec4 box;          // both panels
};

static ImVec2 nova_sub_cell(const NovaHud &hud, int row, int col)
{
    return ImVec2(hud.sub.x + hud.pad + col * (hud.cell + hud.gap),
                  hud.sub.y + hud.pad + hud.head + row * (hud.cell + hud.gap));
}

// Weapon actions 0..3 (LMB, RMB, Q, E): Q and E above, the mouse buttons below, as the hands lie.
static ImVec2 nova_weapon_cell(const NovaHud &hud, int index)
{
    const int col = index & 1, row = index < 2 ? 1 : 0;
    return ImVec2(hud.weapon.x + hud.pad + col * (hud.cell + hud.gap),
                  hud.weapon.y + hud.pad + hud.head + row * (hud.cell + hud.gap));
}

static ImVec4 nova_panel_header(const NovaHud &hud, const ImVec4 &panel)
{
    return ImVec4(panel.x + hud.pad, panel.y + hud.pad * 0.6f, panel.z - hud.pad, panel.y + hud.pad * 0.6f + hud.head);
}

static NovaHud nova_layout_hud()
{
    float x0, y0, x1, y1;
    nova_hud_point(0, 0, &x0, &y0);
    nova_hud_point(1920, 1088, &x1, &y1);
    const int hud_percent = settings_int("nova_hud_scale", 100);
    // Units follow the picture's smaller axis: stretch scales the axes apart, and a block sized by the
    // taller one would spread past its corner on a narrow window.
    const float base = fminf((y1 - y0) / 544.0f, (x1 - x0) / 960.0f);
    NovaHud hud = {};
    const float u = hud.u = base * (fminf(150.0f, fmaxf(75.0f, (float)hud_percent)) / 100.0f);
    hud.cell = 30.0f * u;
    hud.gap = 3.0f * u;
    hud.pad = 5.0f * u;
    hud.head = 15.0f * u;
    const float height = 2.0f * hud.pad + hud.head + 2.0f * hud.cell + hud.gap;
    const float sub_w = 2.0f * hud.pad + 5.0f * hud.cell + 4.0f * hud.gap;
    const float weapon_w = 2.0f * hud.pad + 2.0f * hud.cell + hud.gap;
    const float right = x1 - 10.0f * base, bottom = y1 - 7.0f * base;
    hud.weapon = ImVec4(right - weapon_w, bottom - height, right, bottom);
    hud.sub = ImVec4(hud.weapon.x - 5.0f * u - sub_w, bottom - height, hud.weapon.x - 5.0f * u, bottom);
    hud.box = ImVec4(hud.sub.x, hud.sub.y, right, bottom);
    const ImVec2 shift = nova_hud_keep_visible(ImVec2(hud.box.x, hud.box.y), ImVec2(hud.box.z, hud.box.w), 4.0f * base);
    for (ImVec4 *r : {&hud.sub, &hud.weapon, &hud.box}) {
        r->x += shift.x;
        r->z += shift.x;
        r->y += shift.y;
        r->w += shift.y;
    }
    return hud;
}

// What the stock sub palette HUD shows over a cell besides its icon and count.
struct NovaCellState {
    int timer = -1;     // stock cooldown number, shown over a shaded icon
    int gauge = -1;     // stock skill gauge 0..100, a bar along the bottom edge
    bool held = false;  // the PC key or click is holding this cell
};

// Filled part of a cell-wide rectangle in Nova's white mask, or flat when the art is missing.
static void nova_fill_mask(ImDrawList *draw, ImVec2 lo, ImVec2 hi, ImU32 color)
{
    if (!nova_draw_sprite(draw, NOVA_SPRITE_MASK, lo, hi, color))
        draw->AddRectFilled(lo, hi, color, (hi.x - lo.x) * 0.12f);
}

// A cell's contents over its frame: centre and side of the cell's inside. The key sits in the top-left
// corner as small outlined text (as MMO bars do), the count in Nova's digits at the bottom right.
static void draw_nova_cell(ImDrawList *draw, ImVec2 center, float side, const char *label, bool available,
                           int count, uint32_t icon, const NovaCellState &state)
{
    const ImVec2 lo(center.x - side * 0.5f, center.y - side * 0.5f), hi(center.x + side * 0.5f, center.y + side * 0.5f);
    // A held cell lights up in Nova's glowing outline.
    if (state.held) {
        const float grow = side * 0.12f;
        nova_fill_mask(draw, lo, hi, IM_COL32(96, 210, 255, 60));
        if (!nova_draw_sprite(draw, NOVA_SPRITE_SELECT, ImVec2(lo.x - grow, lo.y - grow), ImVec2(hi.x + grow, hi.y + grow),
                              IM_COL32(150, 232, 255, 255)))
            draw->AddRect(lo, hi, IM_COL32(150, 232, 255, 255), side * 0.1f, 0, fmaxf(2.0f, side * 0.06f));
    }
    const bool cooling = state.timer > 0;
    if (icon != UINT32_MAX)
        nova_draw_icon(draw, icon, center, side * 0.92f,
                       available && !cooling ? IM_COL32_WHITE : IM_COL32(205, 214, 222, 110));
    // Cooldown: the stock number centred over a shaded icon.
    if (cooling) {
        nova_fill_mask(draw, lo, hi, IM_COL32(0, 10, 20, 150));
        char text[12];
        const int length = std::snprintf(text, sizeof text, "%d", state.timer);
        const float height = side * 0.4f;
        float width = 0.0f;
        if (nova_sprites_ready) {
            const float scale = height / (float)nova_sprites[NOVA_SPRITE_DIGIT0].height;
            for (int i = 0; i < length; ++i)
                width += (nova_sprites[NOVA_SPRITE_DIGIT0 + (uint32_t)(text[i] - '0')].width + 0.5f) * scale;
        }
        const ImVec2 corner(center.x + width * 0.5f, center.y + height * 0.5f);
        if (!nova_draw_digits(draw, state.timer, corner, height, IM_COL32(255, 236, 160, 255))) {
            const ImVec2 extent = nova_text_size(height, text);
            nova_text(draw, height, ImVec2(center.x - extent.x * 0.5f, center.y - extent.y * 0.5f),
                      IM_COL32(255, 236, 160, 255), text);
        }
    }
    // Skill gauge: an empty track and Nova's cyan fill along the bottom edge.
    if (state.gauge >= 0) {
        const float inset = side * 0.08f, thick = fmaxf(2.0f, side * 0.08f);
        const ImVec2 bar_lo(lo.x + inset, hi.y - inset - thick), bar_hi(hi.x - inset, hi.y - inset);
        draw->AddRectFilled(bar_lo, bar_hi, IM_COL32(0, 12, 24, 200), thick * 0.5f);
        const float fraction = fminf((float)state.gauge, 100.0f) / 100.0f;
        if (fraction > 0.0f)
            draw->AddRectFilled(bar_lo, ImVec2(bar_lo.x + (bar_hi.x - bar_lo.x) * fraction, bar_hi.y),
                                state.gauge >= 100 ? IM_COL32(255, 226, 120, 255) : IM_COL32(88, 214, 255, 255),
                                thick * 0.5f);
    }
    if (count >= 0) {
        const float height = side * 0.32f;
        const ImVec2 corner(hi.x - side * 0.04f, hi.y - side * 0.03f);
        const ImU32 ink = available ? IM_COL32_WHITE : IM_COL32(150, 160, 172, 255);
        if (!nova_draw_digits(draw, count, corner, height, ink)) {
            char amount[12];
            std::snprintf(amount, sizeof amount, "%d", count);
            const ImVec2 number = nova_text_size(height * 1.1f, amount);
            nova_text(draw, height * 1.1f, ImVec2(corner.x - number.x, corner.y - number.y), ink, amount);
        }
    } else if (!available && icon != UINT32_MAX) {
        // Unavailable is marked by more than colour.
        draw->AddLine(ImVec2(lo.x + side * 0.2f, hi.y - side * 0.12f), ImVec2(hi.x - side * 0.2f, hi.y - side * 0.12f),
                      IM_COL32(160, 176, 192, 235), fmaxf(1.0f, side * 0.05f));
    }
    if (label && *label) {
        float size = fmaxf(side * 0.36f, 9.0f);
        ImVec2 extent = nova_text_size(size, label);
        if (extent.x > side * 0.9f) {
            size *= side * 0.9f / extent.x;
            extent = nova_text_size(size, label);
        }
        nova_text(draw, size, ImVec2(lo.x + side * 0.02f, lo.y - side * 0.06f),
                  available || icon == UINT32_MAX ? NOVA_INK : NOVA_INK_DIM, label);
    }
}

// A panel: Nova's window plate, its header separated by a thin line.
static void draw_nova_panel(ImDrawList *draw, const NovaHud &hud, const ImVec4 &panel)
{
    const ImVec2 lo(panel.x, panel.y), hi(panel.z, panel.w);
    if (!nova_draw_sprite_panel(draw, NOVA_SPRITE_PANEL, lo, hi, 12.0f, 6.0f * hud.u, IM_COL32(255, 255, 255, 205))) {
        draw->AddRectFilled(lo, hi, IM_COL32(16, 44, 62, 205), 4.0f * hud.u);
        draw->AddRect(lo, hi, IM_COL32(128, 208, 240, 220), 4.0f * hud.u);
    }
    const ImVec4 header = nova_panel_header(hud, panel);
    draw->AddLine(ImVec2(header.x, header.w + hud.pad * 0.2f), ImVec2(header.z, header.w + hud.pad * 0.2f),
                  IM_COL32(150, 220, 250, 110), fmaxf(1.0f, 0.6f * hud.u));
}

// One cell: Nova's frame, its contents, and the key as a small cap over the frame's top-left corner.
static void draw_nova_slot(ImDrawList *draw, const NovaHud &hud, ImVec2 lo, const char *key, bool available, int count,
                           uint32_t icon, const NovaCellState &state)
{
    const float side = hud.cell;
    const ImVec2 hi(lo.x + side, lo.y + side);
    if (!nova_draw_sprite(draw, NOVA_SPRITE_FRAME, lo, hi, IM_COL32_WHITE)) {
        draw->AddRectFilled(lo, hi, IM_COL32(21, 53, 75, 236), side * 0.12f);
        draw->AddRect(lo, hi, IM_COL32(115, 186, 222, 218), side * 0.12f);
    }
    draw_nova_cell(draw, ImVec2(lo.x + side * 0.5f, lo.y + side * 0.5f), side * 0.8f, nullptr, available, count, icon, state);
    if (key && *key) {
        const float size = fmaxf(side * 0.3f, 9.0f);
        const ImVec2 at(lo.x - side * 0.08f, lo.y - side * 0.1f);
        const int mouse = nova_mouse_button(key);
        // A mouse reads at a larger size than a letter.
        if (mouse >= 0)
            nova_draw_mouse(draw, at, size * 1.75f, mouse);
        else
            nova_draw_keycap(draw, at, size, key, available || icon == UINT32_MAX);
    }
}

// The sub palette header: Nova's page diamond and "/3" at the left, the page key at the right.
static void draw_nova_page(ImDrawList *draw, const NovaHud &hud, int page, const char *key)
{
    const ImVec4 header = nova_panel_header(hud, hud.sub);
    const float h = header.w - header.y, diamond = h * 1.3f;
    const ImVec2 dlo(header.x, header.y + (h - diamond) * 0.5f);
    const bool art = page >= 1 && page <= 3 &&
                     nova_draw_sprite(draw, NOVA_SPRITE_PAGE1 + (uint32_t)(page - 1), dlo,
                                      ImVec2(dlo.x + diamond, dlo.y + diamond));
    char text[8];
    std::snprintf(text, sizeof text, art ? "/3" : "%d/3", page);
    const float size = fmaxf(h * 0.72f, 9.0f);
    nova_text(draw, size, ImVec2(dlo.x + (art ? diamond + h * 0.1f : 0.0f), header.y + (h - nova_text_size(size, text).y) * 0.5f),
              NOVA_INK, text);
    const float cap_size = fmaxf(h * 0.62f, 9.0f);
    const float cap = nova_draw_keycap(nullptr, ImVec2(), cap_size, key);
    nova_draw_keycap(draw, ImVec2(header.z - cap, header.y + (h - cap_size * 1.3f) * 0.5f), cap_size, key);
}

// The weapon header: six marks in a ring for the six weapon sets, the wheel's key at the right.
static void draw_nova_wheel_header(ImDrawList *draw, const NovaHud &hud, const char *key)
{
    const ImVec4 header = nova_panel_header(hud, hud.weapon);
    const float h = header.w - header.y, ring = h * 0.36f, dot = fmaxf(1.2f, h * 0.1f);
    const ImVec2 center(header.x + ring + dot, (header.y + header.w) * 0.5f);
    draw->AddCircle(center, ring, IM_COL32(120, 196, 230, 110), 0, fmaxf(1.0f, h * 0.05f));
    for (int i = 0; i < 6; ++i) {
        const float angle = -1.5707964f + i * 1.0471976f;
        draw->AddCircleFilled(ImVec2(center.x + cosf(angle) * ring, center.y + sinf(angle) * ring), dot,
                              i ? IM_COL32(120, 196, 230, 230) : IM_COL32(230, 250, 255, 255));
    }
    const float cap_size = fmaxf(h * 0.62f, 9.0f);
    const float cap = nova_draw_keycap(nullptr, ImVec2(), cap_size, key);
    nova_draw_keycap(draw, ImVec2(header.z - cap, header.y + (h - cap_size * 1.3f) * 0.5f), cap_size, key);
}

// ---- Key hints: two thin lines along the bottom edge ----------------------------------------------------
//
//      WASD Move   Space Jump   Shift Dodge   G Autorun   Ctrl View   V Center   MMB Lock   Wheel Target
//              Esc Menu   I Items   P Equip   J Story   K Status   M Map   Alt Cursor
//
// Between the stock HP/PP panel and the palette block, on the picture's bottom edge, at the size of Nova's
// own small captions: no frame, only a soft dark band that fades out at both ends (the
// framed three-column table read as a block bigger than the game's own HUD). The first line is play in
// the field, the second the menus and their sections. Target is dim until a target is locked.

struct NovaHint {
    const char *keys[2];
    const char *label;
    bool dim;
};

enum { NOVA_KEY_LINES = 2, NOVA_KEY_ITEMS = 9 };

struct NovaKeysLayout {
    NovaHint lines[NOVA_KEY_LINES][NOVA_KEY_ITEMS];
    int count[NOVA_KEY_LINES];
    float line_w[NOVA_KEY_LINES];
    float x, y, size, row_h, spacing, width, height;
};

static float nova_hint_keys(const NovaHint &hint, float size, ImDrawList *draw = nullptr, ImVec2 pos = ImVec2())
{
    float x = 0.0f;
    for (const char *key : hint.keys) {
        if (!key)
            break;
        if (x > 0.0f)
            x += size * 0.2f;
        x += nova_draw_keycap(draw, ImVec2(pos.x + x, pos.y), size, key, !hint.dim);
    }
    return x;
}

static float nova_hint_width(const NovaHint &hint, float size)
{
    return nova_hint_keys(hint, size) + size * 0.35f + nova_text_size(size, hint.label).x;
}

static void nova_layout_keys(const NovaHud &hud, NovaKeysLayout &keys)
{
    static char move[24];
    const char *w = nova_action_key(NOVA_MOVE_FORWARD), *a = nova_action_key(NOVA_MOVE_LEFT),
               *s = nova_action_key(NOVA_MOVE_BACK), *d = nova_action_key(NOVA_MOVE_RIGHT);
    const bool letters = strlen(w) == 1 && strlen(a) == 1 && strlen(s) == 1 && strlen(d) == 1;
    std::snprintf(move, sizeof move, letters ? "%s%s%s%s" : "%s/%s/%s/%s", w, a, s, d);
    const bool locked = nova_camera_target_locked();
    const NovaHint play[] = {
        {{move}, "Move"}, {{nova_action_key(NOVA_JUMP)}, "Jump"}, {{nova_action_key(NOVA_DODGE)}, "Dodge"},
        // The game's one context button: talk, open, climb onto a Ring Field (named so
        // players find the climb).
        {{nova_action_key(NOVA_ACCESS)}, "Interact"},
        {{nova_action_key(NOVA_AUTORUN)}, "Autorun"}, {{nova_action_key(NOVA_VIEW)}, "View"},
        {{nova_action_key(NOVA_CENTER)}, "Center"},
        {{"MMB", nova_action_binding(NOVA_LOCK) > 0 ? nova_action_key(NOVA_LOCK) : nullptr}, "Lock"},
        {{"Wheel"}, "Target", !locked},
    };
    // The menu sections' own keys, easy to forget, and the free cursor.
    const NovaHint menus[] = {
        {{nova_action_key(NOVA_MENU)}, "Menu"}, {{nova_action_key(NOVA_INVENTORY)}, "Items"},
        {{nova_action_key(NOVA_EQUIPMENT)}, "Equip"}, {{nova_action_key(NOVA_JOURNAL)}, "Story"},
        {{nova_action_key(NOVA_STATUS)}, "Status"}, {{nova_action_key(NOVA_MAP)}, "Map"}, {{"Alt"}, "Cursor"},
    };
    keys.count[0] = (int)(sizeof play / sizeof play[0]);
    keys.count[1] = (int)(sizeof menus / sizeof menus[0]);
    for (int i = 0; i < keys.count[0]; ++i)
        keys.lines[0][i] = play[i];
    for (int i = 0; i < keys.count[1]; ++i)
        keys.lines[1][i] = menus[i];
    // The gap between the stock HP/PP panel (it ends near panel x 525) and the palette block; above the
    // HP panel the party's plates grow upward with each member.
    float left, bottom;
    nova_hud_point(540, 1074, &left, &bottom);
    const float right = hud.box.x - hud.gap;
    // The size of Nova's menu captions, 7.5 units of its frame; 9 px keeps a small window readable, unless
    // the lines would not fit the gap: then they shrink to it, down to 7 px.
    keys.size = fmaxf(7.5f * hud.u, 9.0f);
    for (int pass = 0; pass < 2; ++pass) {
        keys.spacing = keys.size * 1.3f;
        keys.width = 0.0f;
        for (int line = 0; line < NOVA_KEY_LINES; ++line) {
            keys.line_w[line] = 0.0f;
            for (int i = 0; i < keys.count[line]; ++i)
                keys.line_w[line] += (i ? keys.spacing : 0.0f) + nova_hint_width(keys.lines[line][i], keys.size);
            keys.width = fmaxf(keys.width, keys.line_w[line]);
        }
        if (pass || keys.width <= right - left || !(keys.width > 0.0f))
            break;
        keys.size = fmaxf(7.0f, keys.size * (right - left) / keys.width * 0.98f);
    }
    keys.row_h = keys.size * 1.3f + 1.5f * hud.u;
    keys.height = NOVA_KEY_LINES * keys.row_h - 1.5f * hud.u;
    keys.x = left + fmaxf(0.0f, (right - left - keys.width) * 0.5f);
    keys.y = bottom - keys.height;
    const ImVec2 shift = nova_hud_keep_visible(ImVec2(keys.x, keys.y), ImVec2(keys.x + keys.width, keys.y + keys.height),
                                               hud.gap);
    keys.x += shift.x;
    keys.y += shift.y;
    // A cropped narrow picture can push the lines into the palette block: keep them above the block.
    if (keys.x + keys.width > hud.box.x - hud.gap && keys.y + keys.height > hud.box.y)
        keys.y = fmaxf(nova_hud_visible().y + hud.gap, hud.box.y - keys.height - hud.gap);
}

static void draw_nova_world_keys(const NovaHud &hud)
{
    NovaKeysLayout keys;
    nova_layout_keys(hud, keys);
    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    // A soft band under the words for the bright ground, fading out to both sides.
    const float pad = keys.size * 0.5f, fade = keys.size * 3.0f, mid = keys.x + keys.width * 0.5f;
    const ImVec2 lo(keys.x - fade, keys.y - pad), hi(keys.x + keys.width + fade, keys.y + keys.height + pad);
    const ImU32 clear = IM_COL32(4, 14, 22, 0), shade = IM_COL32(4, 14, 22, 150);
    draw->AddRectFilledMultiColor(lo, ImVec2(mid, hi.y), clear, shade, shade, clear);
    draw->AddRectFilledMultiColor(ImVec2(mid, lo.y), hi, shade, clear, clear, shade);
    for (int line = 0; line < NOVA_KEY_LINES; ++line) {
        float x = keys.x + (keys.width - keys.line_w[line]) * 0.5f;
        const float y = keys.y + line * keys.row_h;
        for (int i = 0; i < keys.count[line]; ++i) {
            const NovaHint &hint = keys.lines[line][i];
            x += nova_hint_keys(hint, keys.size, draw, ImVec2(x, y)) + keys.size * 0.35f;
            const ImVec2 extent = nova_text_size(keys.size, hint.label);
            nova_text(draw, keys.size, ImVec2(x, y + (keys.size * 1.3f - extent.y) * 0.5f),
                      hint.dim ? NOVA_INK_DIM : NOVA_INK, hint.label);
            x += extent.x + keys.spacing;
        }
    }
}

// NOVA_PC_DISPLAY_TEST: one line per window shape and picture mode with the visible area,
// the palette block and the key hints, and whether both stay inside without overlapping.
static void nova_hud_geometry_log()
{
    if (!getenv("NOVA_PC_DISPLAY_TEST"))
        return;
    const ImVec4 r = nova_hud_visible();
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    static float last[7];
    const float now[7] = {r.x, r.y, r.z, r.w, size.x, size.y, (float)window_get_aspect()};
    if (!memcmp(last, now, sizeof now))
        return;
    memcpy(last, now, sizeof now);
    const NovaHud hud = nova_layout_hud();
    NovaKeysLayout keys;
    nova_layout_keys(hud, keys);
    const ImVec4 grid = hud.box;
    const ImVec4 hints(keys.x, keys.y, keys.x + keys.width, keys.y + keys.height);
    auto inside = [&](const ImVec4 &b) { return b.x >= r.x - 0.5f && b.y >= r.y - 0.5f && b.z <= r.z + 0.5f && b.w <= r.w + 0.5f; };
    const bool overlap = hints.x < grid.z && grid.x < hints.z && hints.y < grid.w && grid.y < hints.w;
    const bool ok = inside(grid) && inside(hints) && !overlap && hud.cell >= 10.0f && keys.size >= 6.0f;
    fprintf(stderr, "nova-display window=%.0fx%.0f aspect=%d visible=%.0f,%.0f-%.0f,%.0f grid=%.0f,%.0f-%.0f,%.0f"
            " hints=%.0f,%.0f-%.0f,%.0f cell=%.1f text=%.1f %s\n",
            size.x, size.y, window_get_aspect(), r.x, r.y, r.z, r.w, grid.x, grid.y, grid.z, grid.w,
            hints.x, hints.y, hints.z, hints.w, hud.cell, keys.size, ok ? "ok" : "FAIL");
}

static void draw_nova_pc_hud()
{
    if (!nova_world_enabled() || !nova_world_active() || (g_has_window && !window_kbm_active()))
        return;
    const NovaHud hud = nova_layout_hud();
    if (!(hud.cell > 10.0f))
        return;
    NovaSubpalette palette;
    const int page = nova_subpalette_status(&palette);
    if (!page)
        return;
    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    draw_nova_panel(draw, hud, hud.sub);
    draw_nova_panel(draw, hud, hud.weapon);

    uint32_t icons[4];
    const unsigned weapons = nova_world_weapon_icons(icons);
    for (int i = 0; i < 4; ++i)
        draw_nova_slot(draw, hud, nova_weapon_cell(hud, i), nova_action_key(NOVA_WEAPON_1 + i), (weapons & (1u << i)) != 0,
                       -1, icons[i], NovaCellState());
    draw_nova_wheel_header(draw, hud, nova_action_key(NOVA_WHEEL));

    // NOVA_PC_HUD_CELLS ("h3,t7=12,g8=60": held cell, timer, gauge by cell number 1..10) forces
    // states the training route cannot reach, for a control frame of their drawing.
    static const char *const forced_cells = getenv("NOVA_PC_HUD_CELLS");
    if (const char *forced = forced_cells) {
        for (const char *p = forced; *p;) {
            char kind = 0;
            int cell = 0, value = 0, used = 0;
            if (std::sscanf(p, "%c%d%n", &kind, &cell, &used) == 2 && cell >= 1 && cell <= 10) {
                if (kind == 'h')
                    palette.held = cell;
                else if ((kind == 't' || kind == 'g') && std::sscanf(p + used, "=%d", &value) == 1)
                    (kind == 't' ? palette.timer : palette.gauge)[cell - 1] = value;
            }
            p = std::strchr(p, ',');
            if (!p)
                break;
            ++p;
        }
    }
    // Cells 0..4 are keys 1-5 on the bottom row, cells 5..9 are F1-F5 on the top one.
    for (int cell = 0; cell < 10; ++cell) {
        const int col = cell % 5, row = cell < 5 ? 1 : 0;
        const SDL_Scancode key = (SDL_Scancode)((cell < 5 ? SDL_SCANCODE_1 : SDL_SCANCODE_F1) + col);
        NovaCellState state;
        state.timer = palette.timer[cell];
        state.gauge = palette.gauge[cell];
        state.held = palette.held == cell + 1;
        const unsigned bit = 1u << cell;
        draw_nova_slot(draw, hud, nova_sub_cell(hud, row, col), nova_keycap(key),
                       (palette.occupied & bit) && palette.count[cell] != 0, palette.count[cell], palette.icon[cell], state);
    }
    draw_nova_page(draw, hud, page, nova_keycap(palette.scancode));
    draw_nova_world_keys(hud);
}

extern "C" int overlay_nova_hud_mouse(float x, float y, int down)
{
    if (!down)
        return nova_action_hud_weapon(0, 0) || nova_subslot_click(0, 0);
    if (!g_has_window || !nova_world_enabled() || !nova_world_active() || !window_kbm_active())
        return 0;
    const NovaHud hud = nova_layout_hud();
    if (!(hud.cell > 10.0f) || x < hud.box.x || y < hud.box.y || x >= hud.box.z || y >= hud.box.w)
        return 0;
    auto in = [&](ImVec2 lo, float w, float h) { return x >= lo.x && y >= lo.y && x < lo.x + w && y < lo.y + h; };
    for (int i = 0; i < 4; ++i)
        if (in(nova_weapon_cell(hud, i), hud.cell, hud.cell))
            return nova_action_hud_weapon(NOVA_WEAPON_1 + i, 1);
    const ImVec4 header = nova_panel_header(hud, hud.sub);
    if (in(ImVec2(header.x, header.y), header.z - header.x, header.w - header.y))
        return nova_subpage_click();
    // Cells take the gaps around them, so a click between two cells still lands on one.
    for (int row = 0; row < 2; ++row)
        for (int col = 0; col < 5; ++col) {
            const ImVec2 lo = nova_sub_cell(hud, row, col);
            if (in(ImVec2(lo.x - hud.gap * 0.5f, lo.y - hud.gap * 0.5f), hud.cell + hud.gap, hud.cell + hud.gap))
                return nova_subslot_click(col + (row == 0 ? 6 : 1), 1);
        }
    return 0;
}
