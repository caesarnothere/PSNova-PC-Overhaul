// Key pictures in the game's own button pictures. Recomp Beta 3 (packs/PCSG00351/buttons.c) rewrites the
// PlayStation pictures in the menus' atlas (tex_nova_ui_common) for an Xbox controller. While the keyboard
// and mouse lead in the PC profile, build.py's patch there asks this file for a third set: each menu
// picture becomes a keycap with the key that presses that button in the menus. The menu confirm is Enter
// and back is Esc (Circle and Cross by confirm_button); Triangle, Square, L, R and SELECT are the keys of the
// menu scheme (nova_menu_key: R, F, Q, E, Tab). Labels are the physical Latin names nova_keycap
// gives, drawn in the system UI face, as the PC HUD writes its key names. The battle HUD's atlas (ui_field,
// not a menu picture) shows the world's keys of the approved layout: Circle the Interact key (F), Cross Jump
// (Space, drawn as its bar), Square and Triangle the weapon slots on the mouse (a mouse with its left or right
// button lit), L the target lock key (T). Pictures without a key (the field's R, L2/R2, the stick clicks,
// the D-pad) keep the game's own. The menus' small L/R tabs (the Items category strip's ends, another pair
// beside page numbers) are pictures build.py adds to Recomp's table, for the keyboard set only.
#include "nova_actions.h"
#include "nova_world.h"
#include "settings.h"

#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "third_party/imgui/imstb_truetype.h"

// buttons.c's picture kinds, in its order.
// SELECT_PILL: the SELECT picture build.py adds to the menus' atlas (KIND_N there).
// SMALL_*: the menus' small L/R tabs build.py adds (KIND_N + 1..4 there), _LIT the cyan ones.
enum { CIRCLE, CROSS, SQUARE, TRIANGLE, PILL_L, PILL_R, PILL_L1, PILL_R1, PILL_L2, PILL_R2, STICK_L3, STICK_R3, SELECT_PILL,
       SMALL_L, SMALL_R, SMALL_L_LIT, SMALL_R_LIT, KIND_LAST = SMALL_R_LIT };
enum { PAD_SELECT = 0x0001, PAD_L = 0x0100, PAD_R = 0x0200, PAD_TRIANGLE = 0x1000, PAD_CIRCLE = 0x2000, PAD_CROSS = 0x4000,
       PAD_SQUARE = 0x8000, ICON_LIMIT = 64 };

static struct {
    int tried, ready;
    unsigned char *data;
    stbtt_fontinfo font;
} face;

// The system's bold UI face (the PC HUD's key names use the system face); none: the game's pictures stay.
static int load_face(void)
{
    if (face.tried)
        return face.ready;
    face.tried = 1;
    static const char *const paths[] = {
        "C:\\Windows\\Fonts\\segoeuib.ttf", "C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\arialbd.ttf",
        "/System/Library/Fonts/SFNS.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf", NULL,
    };
    for (int i = 0; paths[i] && !face.ready; ++i) {
        FILE *file = fopen(paths[i], "rb");
        if (!file)
            continue;
        fseek(file, 0, SEEK_END);
        const long size = ftell(file);
        fseek(file, 0, SEEK_SET);
        unsigned char *data = size > 0 && size < (64l << 20) ? malloc((size_t)size) : NULL;
        if (data && fread(data, 1, (size_t)size, file) == (size_t)size &&
            stbtt_InitFont(&face.font, data, stbtt_GetFontOffsetForIndex(data, 0))) {
            face.data = data;
            face.ready = 1;
        } else {
            free(data);
        }
        fclose(file);
    }
    return face.ready;
}

static const char *label_for(int kind, int menu);

// 0: the game's pictures; else 1 + a digest of the labels, so a rebound key draws the atlas again.
int nova_key_icons_wanted(void)
{
    char mode[8];
    if (!nova_world_enabled() || !strcmp(settings_str("input_mode", "auto", mode, sizeof mode), "pad") || !load_face())
        return 0;
    uint32_t digest = 2166136261u;
    for (int menu = 0; menu < 2; ++menu)
        for (int kind = CIRCLE; kind <= KIND_LAST; ++kind) {
            const char *label = label_for(kind, menu);
            for (const char *p = label ? label : ""; *p; ++p)
                digest = (digest ^ (unsigned char)*p) * 16777619u;
            digest = (digest ^ 0xffu) * 16777619u;
        }
    return 1 + (int)(digest & 0x3fffu);
}

static const char *menu_key(uint32_t button)
{
    const int scancode = nova_menu_key(button);
    return scancode == SDL_SCANCODE_UNKNOWN ? NULL : nova_keycap(scancode);
}

// The world's key for an action, NULL when it has none.
static const char *world_key(int action)
{
    const int scancode = nova_action_binding(action);
    return scancode > 0 ? nova_keycap(scancode) : NULL;
}

// The key that presses this picture's pad button (menu: in the menus; else in the world). "LMB"/"RMB" draw
// a mouse. NULL keeps the game's picture.
static const char *label_for(int kind, int menu)
{
    if (!menu) {
        switch (kind) {
        case CIRCLE:
            return world_key(NOVA_ACCESS);
        case CROSS:
            return world_key(NOVA_JUMP);
        case SQUARE:
            return "LMB";
        case TRIANGLE:
            return "RMB";
        case PILL_L:
            return world_key(NOVA_LOCK) ? world_key(NOVA_LOCK) : "MMB";
        default:
            return NULL;
        }
    }
    switch (kind) {
    case CIRCLE:
    case CROSS:
        if ((kind == CIRCLE ? PAD_CIRCLE : PAD_CROSS) == (int)nova_menu_confirm_button())
            return nova_keycap(SDL_SCANCODE_RETURN);
        return nova_action_binding(NOVA_MENU) > 0 ? nova_keycap(nova_action_binding(NOVA_MENU)) : NULL;
    case SQUARE:
        return menu_key(PAD_SQUARE);
    case TRIANGLE:
        return menu_key(PAD_TRIANGLE);
    case PILL_L:
    case PILL_L1:
    case SMALL_L:
    case SMALL_L_LIT:
        return menu_key(PAD_L);
    case PILL_R:
    case PILL_R1:
    case SMALL_R:
    case SMALL_R_LIT:
        return menu_key(PAD_R);
    case SELECT_PILL:
        return menu_key(PAD_SELECT);
    default:
        return NULL;
    }
}

// UTF-8 to code points (the labels are Latin; the Enter arrow is U+21B5).
static int code_points(const char *text, int *out, int limit)
{
    int count = 0;
    const unsigned char *p = (const unsigned char *)text;
    while (*p && count < limit) {
        int cp = *p++;
        if (cp >= 0xe0 && p[0] && p[1]) {
            cp = (cp & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63);
            p += 2;
        } else if (cp >= 0xc0 && p[0]) {
            cp = (cp & 31) << 6 | (p[0] & 63);
            p += 1;
        }
        out[count++] = cp;
    }
    return count;
}

static float text_width(const int *cps, int count, float scale)
{
    float width = 0.0f;
    for (int i = 0; i < count; ++i) {
        int advance, bearing;
        stbtt_GetCodepointHMetrics(&face.font, cps[i], &advance, &bearing);
        width += advance * scale;
        if (i + 1 < count)
            width += stbtt_GetCodepointKernAdvance(&face.font, cps[i], cps[i + 1]) * scale;
    }
    return width;
}

static void over(float dst[4], const float c[3], float a)
{
    if (a <= 0.0f)
        return;
    if (a > 1.0f)
        a = 1.0f;
    const float oa = a + dst[3] * (1.0f - a);
    for (int k = 0; k < 3; ++k)
        dst[k] = oa > 0.0f ? (c[k] * a + dst[k] * dst[3] * (1.0f - a)) / oa : 0.0f;
    dst[3] = oa;
}

static float coverage(float d)
{
    return d < -0.5f ? 1.0f : d > 0.5f ? 0.0f : 0.5f - d;
}

// Line strokes in units of the picture's smaller inner side, centred: anti-aliased, half width `half`.
static void draw_strokes(float (*px)[4], int w, int h, const float (*strokes)[4], int count, float size, float half,
                         const float ink[3])
{
    const float cx = w * 0.5f, cy = h * 0.5f;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const float qx = x + 0.5f - cx, qy = y + 0.5f - cy;
            float d = 1e9f;
            for (int s = 0; s < count; ++s) {
                const float ax = strokes[s][0] * size, ay = strokes[s][1] * size;
                const float bx = strokes[s][2] * size - ax, by = strokes[s][3] * size - ay;
                float t = ((qx - ax) * bx + (qy - ay) * by) / (bx * bx + by * by);
                t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
                d = fminf(d, hypotf(qx - ax - bx * t, qy - ay - by * t));
            }
            over(px[y * w + x], ink, coverage(d - half));
        }
}

// A mouse: a dark rounded body with a light rim, the two buttons split above its middle, the pressed one lit.
static void draw_mouse(float (*px)[4], int w, int h, int button)
{
    static const float fill[3] = {38, 38, 40}, rim[3] = {235, 235, 238}, lit[3] = {120, 220, 255};
    const float cx = w * 0.5f, cy = h * 0.5f;
    const float hh = h * 0.5f - 0.7f, hw = fminf(w * 0.5f - 0.7f, hh * 0.72f), radius = hw * 0.95f;
    const float split = cy - hh * 0.12f;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float *o = px[y * w + x];
            o[0] = o[1] = o[2] = o[3] = 0.0f;
            const float sx = x + 0.5f - cx, sy = y + 0.5f;
            const float qx = fabsf(sx) - (hw - radius), qy = fabsf(sy - cy) - (hh - radius);
            const float d = (qx > 0 && qy > 0 ? hypotf(qx, qy) : fmaxf(qx, qy)) - radius;
            over(o, fill, coverage(d));
            if (sy < split && (button == 2 ? fabsf(sx) < hw * 0.24f && sy > cy - hh * 0.8f : button ? sx > 0.0f : sx < 0.0f))
                over(o, lit, coverage(d + 0.9f));
            if (d < 0.0f) {
                if (sy < split)
                    over(o, rim, coverage(fabsf(sx) - 0.45f));
                over(o, rim, coverage(fabsf(sy - split) - 0.45f) * coverage(d + 0.5f));
            }
            over(o, rim, coverage(fabsf(d + 0.7f) - 0.6f));
        }
}

// One picture (w x h, RGB 0-255 and alpha 0-1, straight) as a keycap: a dark rounded key with a light rim
// and the key's name in white, as large as the cap allows. Returns 0 to keep the game's picture.
int nova_key_icon(float (*px)[4], int w, int h, int kind, int menu)
{
    if (w < 8 || h < 8 || w > ICON_LIMIT || h > ICON_LIMIT || !load_face())
        return 0;
    const char *label = label_for(kind, menu);
    if (!label || !*label)
        return 0;
    if (!strcmp(label, "LMB") || !strcmp(label, "RMB") || !strcmp(label, "MMB")) {
        draw_mouse(px, w, h, label[0] == 'R' ? 1 : label[0] == 'M' ? 2 : 0);
        return 1;
    }
    int cps[16];
    int count = code_points(label, cps, 16);
    // Room for the name: inside the rim, a little air at the sides.
    const float inner_w = w - 4.0f, inner_h = h - 5.0f;
    int x0, y0, x1, y1;
    stbtt_GetCodepointBox(&face.font, 'H', &x0, &y0, &x1, &y1);
    const float cap_units = (float)(y1 - y0 > 0 ? y1 - y0 : 1);
    const float full = inner_h * 0.72f / cap_units;
    float scale = full;
    float width = text_width(cps, count, scale);
    if (width > inner_w)
        scale *= inner_w / width;
    // Squeezed well below the cap's height: Enter becomes its arrow (drawn, the UI faces lack U+21B5).
    const int arrow = scale < full * 0.8f && !strcmp(label, nova_keycap(SDL_SCANCODE_RETURN));
    // Squeezed the same way, Space becomes its bar.
    const int bar = scale < full * 0.8f && !strcmp(label, nova_keycap(SDL_SCANCODE_SPACE));
    if (arrow || bar)
        count = 0;
    width = text_width(cps, count, scale);

    static const float dark_fill[3] = {38, 38, 40}, dark_rim[3] = {200, 200, 204}, ink[3] = {245, 245, 245};
    static const float lit_fill[3] = {18, 70, 96}, lit_rim[3] = {120, 220, 255};
    const int lit = kind == SMALL_L_LIT || kind == SMALL_R_LIT;
    const float *key_fill = lit ? lit_fill : dark_fill, *key_rim = lit ? lit_rim : dark_rim;
    const float cx = w * 0.5f, cy = h * 0.5f, radius = fminf(w, h) * 0.24f;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float *o = px[y * w + x];
            o[0] = o[1] = o[2] = o[3] = 0.0f;
            const float qx = fabsf(x + 0.5f - cx) - (w * 0.5f - 0.5f - radius);
            const float qy = fabsf(y + 0.5f - cy) - (h * 0.5f - 0.5f - radius);
            const float d = (qx > 0 && qy > 0 ? hypotf(qx, qy) : fmaxf(qx, qy)) - radius;
            over(o, key_fill, coverage(d));
            over(o, key_rim, coverage(fabsf(d + 0.7f) - 0.6f));
        }
    const float size = fminf(inner_w, inner_h), half = fmaxf(0.6f, size * 0.07f);
    if (arrow) {
        // ↵: a stem down the right, a bar to the left, the head at its end.
        static const float strokes[4][4] = {
            {0.32f, -0.34f, 0.32f, 0.12f}, {0.32f, 0.12f, -0.30f, 0.12f},
            {-0.30f, 0.12f, -0.08f, -0.10f}, {-0.30f, 0.12f, -0.08f, 0.34f},
        };
        draw_strokes(px, w, h, strokes, 4, size, half, ink);
    }
    if (bar) {
        // ⎵: a bar along the bottom with its ends turned up.
        static const float strokes[3][4] = {
            {-0.36f, -0.06f, -0.36f, 0.18f}, {-0.36f, 0.18f, 0.36f, 0.18f}, {0.36f, 0.18f, 0.36f, -0.06f},
        };
        draw_strokes(px, w, h, strokes, 3, size, half, ink);
    }

    // The name, centred on the cap height, rasterised glyph by glyph at its sub-pixel place.
    float pen = cx - width * 0.5f;
    const float baseline = cy + scale * cap_units * 0.5f;
    unsigned char glyph[ICON_LIMIT * ICON_LIMIT];
    for (int i = 0; i < count; ++i) {
        int advance, bearing, gx0, gy0, gx1, gy1;
        stbtt_GetCodepointHMetrics(&face.font, cps[i], &advance, &bearing);
        const float base_x = floorf(pen), shift = pen - base_x;
        stbtt_GetCodepointBitmapBoxSubpixel(&face.font, cps[i], scale, scale, shift, 0.0f, &gx0, &gy0, &gx1, &gy1);
        const int gw = gx1 - gx0, gh = gy1 - gy0;
        if (gw > 0 && gh > 0 && gw <= ICON_LIMIT && gh <= ICON_LIMIT) {
            stbtt_MakeCodepointBitmapSubpixel(&face.font, glyph, gw, gh, gw, scale, scale, shift, 0.0f, cps[i]);
            const int left = (int)base_x + gx0, top = (int)floorf(baseline) + gy0;
            for (int y = 0; y < gh; ++y)
                for (int x = 0; x < gw; ++x) {
                    const int tx = left + x, ty = top + y;
                    if (tx >= 0 && ty >= 0 && tx < w && ty < h && glyph[y * gw + x])
                        over(px[ty * w + tx], ink, glyph[y * gw + x] / 255.0f);
                }
        }
        pen += advance * scale;
        if (i + 1 < count)
            pen += stbtt_GetCodepointKernAdvance(&face.font, cps[i], cps[i + 1]) * scale;
    }
    return 1;
}
