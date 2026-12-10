static void draw_nova_subpage_hint()
{
    if (g_has_window && !window_kbm_active())
        return;
    int binding;
    const int page = nova_subpage_snapshot(&binding);
    if (!page)
        return;

    const ImGuiIO &io = ImGui::GetIO();
    float x = io.DisplaySize.x * (952.0f / 960.0f);
    float y = io.DisplaySize.y * (150.0f / 544.0f);
    float scale = io.DisplaySize.y / 544.0f;
    if (g_has_window) {
        float base_x, base_y;
        nova_hud_panel_anchor(1904, 300, &x, &y);
        nova_hud_panel_anchor(1904, 0, &base_x, &base_y);
        scale = (y - base_y) / 150.0f;
    }
    if (!(scale > 0))
        return;

    const char *key = nova_keycap(binding);
    if (!key || !*key)
        return;
    char indicator[8];
    snprintf(indicator, sizeof indicator, "%d/3", page);
    const float font_size = fmaxf(13.0f, 15.0f * scale);
    const float pad = 5.0f * scale;
    const float gap = 4.0f * scale;
    ImFont *font = ImGui::GetFont();
    const ImVec2 count = font->CalcTextSizeA(font_size, FLT_MAX, 0, indicator);
    const ImVec2 label = font->CalcTextSizeA(font_size, FLT_MAX, 0, key);
    const float height = font_size + 2 * pad;
    const float count_left = x - count.x - 2 * pad;
    const float key_right = count_left - gap;
    const float key_left = key_right - label.x - 2 * pad;
    const float top = y - height;
    if (key_left < 0 || x > io.DisplaySize.x || top < 0 || y > io.DisplaySize.y)
        return;

    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    const ImU32 text = IM_COL32(245, 250, 255, 255);
    draw->AddRectFilled(ImVec2(key_left, top), ImVec2(key_right, y), IM_COL32(19, 38, 53, 230), 3 * scale);
    draw->AddRect(ImVec2(key_left, top), ImVec2(key_right, y), IM_COL32(133, 207, 239, 225), 3 * scale);
    draw->AddRectFilled(ImVec2(count_left, top), ImVec2(x, y), IM_COL32(17, 28, 39, 230), 3 * scale);
    draw->AddText(font, font_size, ImVec2(key_left + pad, top + pad), text, key);
    draw->AddText(font, font_size, ImVec2(count_left + pad, top + pad), text, indicator);
}
