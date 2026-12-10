struct NovaWeaponLabel {
    uint32_t message, icon;
    char japanese[128], english[128];
};

static_assert(sizeof(NovaWeaponLabel) == 264);
static constexpr Sint64 nova_icon_size = 64 * 64 * 4;
static SDL_IOStream *nova_hud_file;
static std::vector<NovaWeaponLabel> nova_weapon_labels;
static uint32_t nova_icon_count;

// Nova's field HUD art (hud_assets.py FIELD_SPRITES), in file order.
enum NovaSprite : uint32_t {
    NOVA_SPRITE_FRAME,
    NOVA_SPRITE_PLATE,
    NOVA_SPRITE_PAGE1,
    NOVA_SPRITE_DIGIT0 = NOVA_SPRITE_PAGE1 + 3,
    NOVA_SPRITE_MASK = NOVA_SPRITE_DIGIT0 + 10,
    NOVA_SPRITE_SELECT,
    NOVA_SPRITE_STRIP,
    NOVA_SPRITE_BAR,
    NOVA_SPRITE_PANEL,
    NOVA_SPRITE_COUNT,
};
struct NovaSpriteData {
    Sint64 offset;
    uint32_t width, height;
};
static NovaSpriteData nova_sprites[NOVA_SPRITE_COUNT];
static bool nova_sprites_ready;

static void nova_load_hud_assets()
{
    static bool attempted;
    if (attempted)
        return;
    attempted = true;
    const char *base = SDL_GetBasePath();
    if (!base)
        return;
    const std::string path = std::string(base) + "nova-hud.bin";
    SDL_IOStream *file = SDL_IOFromFile(path.c_str(), "rb");
    if (!file)
        return;
    uint32_t header[4];
    const Sint64 size = SDL_GetIOSize(file);
    if (SDL_ReadIO(file, header, sizeof header) != sizeof header ||
        header[0] != 0x3241564eu || header[1] > 65536 || header[2] > 65536 || header[3] != NOVA_SPRITE_COUNT) {
        SDL_CloseIO(file);
        return;
    }
    // The sprites follow the icons: width, height and RGBA rows each.
    Sint64 offset = (Sint64)sizeof header + (Sint64)header[1] * sizeof(NovaWeaponLabel) +
                    (Sint64)header[2] * (nova_icon_size + 4);
    for (uint32_t i = 0; i < NOVA_SPRITE_COUNT; ++i) {
        uint32_t extent[2];
        if (SDL_SeekIO(file, offset, SDL_IO_SEEK_SET) != offset ||
            SDL_ReadIO(file, extent, sizeof extent) != sizeof extent ||
            !extent[0] || !extent[1] || extent[0] > 512 || extent[1] > 512) {
            SDL_CloseIO(file);
            return;
        }
        nova_sprites[i] = {offset + (Sint64)sizeof extent, extent[0], extent[1]};
        offset += (Sint64)sizeof extent + (Sint64)extent[0] * extent[1] * 4;
    }
    if (offset != size || SDL_SeekIO(file, sizeof header, SDL_IO_SEEK_SET) != (Sint64)sizeof header) {
        SDL_CloseIO(file);
        return;
    }
    nova_weapon_labels.resize(header[1]);
    const size_t bytes = nova_weapon_labels.size() * sizeof(NovaWeaponLabel);
    if (SDL_ReadIO(file, nova_weapon_labels.data(), bytes) != bytes) {
        nova_weapon_labels.clear();
        SDL_CloseIO(file);
        return;
    }
    nova_hud_file = file;
    nova_icon_count = header[2];
    nova_sprites_ready = true;
}

static const NovaWeaponLabel *nova_weapon_label(uint32_t message)
{
    nova_load_hud_assets();
    const auto found = std::lower_bound(nova_weapon_labels.begin(), nova_weapon_labels.end(), message,
                                       [](const NovaWeaponLabel &entry, uint32_t id) { return entry.message < id; });
    return found != nova_weapon_labels.end() && found->message == message ? &*found : nullptr;
}

static bool nova_read_icon(uint32_t icon, unsigned char *pixels)
{
    nova_load_hud_assets();
    if (!nova_hud_file)
        return false;
    const Sint64 start = 16 + nova_weapon_labels.size() * sizeof(NovaWeaponLabel);
    uint32_t first = 0, end = nova_icon_count;
    while (first < end) {
        const uint32_t mid = first + (end - first) / 2;
        const Sint64 offset = start + mid * (nova_icon_size + 4);
        uint32_t key;
        if (SDL_SeekIO(nova_hud_file, offset, SDL_IO_SEEK_SET) != offset ||
            SDL_ReadIO(nova_hud_file, &key, sizeof key) != sizeof key)
            return false;
        if (key == icon)
            return SDL_ReadIO(nova_hud_file, pixels, nova_icon_size) == nova_icon_size;
        if (key < icon)
            first = mid + 1;
        else
            end = mid;
    }
    return false;
}

static void nova_draw_icon(ImDrawList *draw, uint32_t icon, ImVec2 center, float size, ImU32 color)
{
    if (icon == UINT32_MAX)
        return;
    ImFontAtlas *atlas = ImGui::GetIO().Fonts;
    static std::unordered_map<uint32_t, ImFontAtlasRectId> cache;
    ImFontAtlasRect rect;
    const auto found = cache.find(icon);
    if (found == cache.end()) {
        unsigned char pixels[nova_icon_size];
        ImFontAtlasRectId id = ImFontAtlasRectId_Invalid;
        if (nova_read_icon(icon, pixels)) {
            id = atlas->AddCustomRect(64, 64, &rect);
            if (id != ImFontAtlasRectId_Invalid) {
                ImTextureData *texture = atlas->TexData;
                ImFontAtlasTextureBlockConvert(pixels, ImTextureFormat_RGBA32, 64 * 4,
                                               (unsigned char *)texture->GetPixelsAt(rect.x, rect.y),
                                               texture->Format, texture->GetPitch(), 64, 64);
            }
        }
        cache.emplace(icon, id);
        if (id == ImFontAtlasRectId_Invalid)
            return;
    } else if (found->second == ImFontAtlasRectId_Invalid || !atlas->GetCustomRect(found->second, &rect)) {
        return;
    }
    draw->AddImage(atlas->TexRef, ImVec2(center.x - size * 0.5f, center.y - size * 0.5f),
                   ImVec2(center.x + size * 0.5f, center.y + size * 0.5f), rect.uv0, rect.uv1, color);
}

// One Nova sprite into the font atlas on first use, then drawn stretched over lo..hi.
static bool nova_sprite_rect(uint32_t id, ImFontAtlasRect *rect)
{
    nova_load_hud_assets();
    if (!nova_sprites_ready || id >= NOVA_SPRITE_COUNT)
        return false;
    ImFontAtlas *atlas = ImGui::GetIO().Fonts;
    static ImFontAtlasRectId ids[NOVA_SPRITE_COUNT];
    static bool tried[NOVA_SPRITE_COUNT];
    if (!tried[id]) {
        tried[id] = true;
        const NovaSpriteData &sprite = nova_sprites[id];
        std::vector<unsigned char> pixels((size_t)sprite.width * sprite.height * 4);
        if (SDL_SeekIO(nova_hud_file, sprite.offset, SDL_IO_SEEK_SET) == sprite.offset &&
            SDL_ReadIO(nova_hud_file, pixels.data(), pixels.size()) == pixels.size()) {
            ImFontAtlasRect added;
            ids[id] = atlas->AddCustomRect((int)sprite.width, (int)sprite.height, &added);
            if (ids[id] != ImFontAtlasRectId_Invalid) {
                ImTextureData *texture = atlas->TexData;
                ImFontAtlasTextureBlockConvert(pixels.data(), ImTextureFormat_RGBA32, (int)sprite.width * 4,
                                               (unsigned char *)texture->GetPixelsAt(added.x, added.y),
                                               texture->Format, texture->GetPitch(), (int)sprite.width, (int)sprite.height);
            }
        } else {
            ids[id] = ImFontAtlasRectId_Invalid;
        }
    }
    return ids[id] != ImFontAtlasRectId_Invalid && atlas->GetCustomRect(ids[id], rect);
}

static bool nova_draw_sprite(ImDrawList *draw, uint32_t id, ImVec2 lo, ImVec2 hi, ImU32 color = IM_COL32_WHITE)
{
    ImFontAtlasRect rect;
    if (!nova_sprite_rect(id, &rect))
        return false;
    draw->AddImage(ImGui::GetIO().Fonts->TexRef, lo, hi, rect.uv0, rect.uv1, color);
    return true;
}

// A wide Nova plate stretched only in its middle: both ends keep their shape at any width.
static bool nova_draw_sprite_bar(ImDrawList *draw, uint32_t id, ImVec2 lo, ImVec2 hi, ImU32 color = IM_COL32_WHITE)
{
    ImFontAtlasRect rect;
    if (!nova_sprite_rect(id, &rect) || !(hi.x > lo.x) || !(hi.y > lo.y))
        return false;
    const NovaSpriteData &sprite = nova_sprites[id];
    const float source_cap = fminf(sprite.height * 0.75f, sprite.width / 3.0f);
    const float cap = fminf(source_cap * (hi.y - lo.y) / (float)sprite.height, (hi.x - lo.x) * 0.5f);
    const float du = (rect.uv1.x - rect.uv0.x) * source_cap / (float)sprite.width;
    const ImTextureRef texture = ImGui::GetIO().Fonts->TexRef;
    draw->AddImage(texture, lo, ImVec2(lo.x + cap, hi.y), rect.uv0, ImVec2(rect.uv0.x + du, rect.uv1.y), color);
    draw->AddImage(texture, ImVec2(lo.x + cap, lo.y), ImVec2(hi.x - cap, hi.y), ImVec2(rect.uv0.x + du, rect.uv0.y),
                   ImVec2(rect.uv1.x - du, rect.uv1.y), color);
    draw->AddImage(texture, ImVec2(hi.x - cap, lo.y), hi, ImVec2(rect.uv1.x - du, rect.uv0.y), rect.uv1, color);
    return true;
}

// A Nova panel nine-sliced: corners of source px drawn corner px wide keep their notches at any size.
static bool nova_draw_sprite_panel(ImDrawList *draw, uint32_t id, ImVec2 lo, ImVec2 hi, float source, float corner,
                                   ImU32 color = IM_COL32_WHITE)
{
    ImFontAtlasRect rect;
    if (!nova_sprite_rect(id, &rect) || !(hi.x > lo.x) || !(hi.y > lo.y))
        return false;
    const NovaSpriteData &sprite = nova_sprites[id];
    corner = fminf(corner, fminf(hi.x - lo.x, hi.y - lo.y) * 0.5f);
    const float du = (rect.uv1.x - rect.uv0.x) * source / (float)sprite.width;
    const float dv = (rect.uv1.y - rect.uv0.y) * source / (float)sprite.height;
    const float xs[4] = {lo.x, lo.x + corner, hi.x - corner, hi.x}, ys[4] = {lo.y, lo.y + corner, hi.y - corner, hi.y};
    const float us[4] = {rect.uv0.x, rect.uv0.x + du, rect.uv1.x - du, rect.uv1.x};
    const float vs[4] = {rect.uv0.y, rect.uv0.y + dv, rect.uv1.y - dv, rect.uv1.y};
    const ImTextureRef texture = ImGui::GetIO().Fonts->TexRef;
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 3; ++x)
            if (xs[x + 1] > xs[x] && ys[y + 1] > ys[y])
                draw->AddImage(texture, ImVec2(xs[x], ys[y]), ImVec2(xs[x + 1], ys[y + 1]), ImVec2(us[x], vs[y]),
                               ImVec2(us[x + 1], vs[y + 1]), color);
    return true;
}

// A number in Nova's HUD digits, right-aligned at right / bottom, glyphs height tall.
static bool nova_draw_digits(ImDrawList *draw, int value, ImVec2 right_bottom, float height, ImU32 color)
{
    char text[12];
    const int length = std::snprintf(text, sizeof text, "%d", value < 0 ? 0 : value);
    ImFontAtlasRect rect;
    for (int i = 0; i < length; ++i)
        if (!nova_sprite_rect(NOVA_SPRITE_DIGIT0 + (uint32_t)(text[i] - '0'), &rect))
            return false;  // all or nothing: the caller falls back to text
    const float scale = height / (float)nova_sprites[NOVA_SPRITE_DIGIT0].height;
    float x = right_bottom.x;
    for (int i = length - 1; i >= 0; --i) {
        const uint32_t id = NOVA_SPRITE_DIGIT0 + (uint32_t)(text[i] - '0');
        const float width = nova_sprites[id].width * scale;
        x -= width;
        nova_draw_sprite(draw, id, ImVec2(x, right_bottom.y - height), ImVec2(x + width, right_bottom.y), color);
        x -= 0.5f * scale;
    }
    return length > 0;
}
