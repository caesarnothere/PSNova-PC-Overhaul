static const char *nova_weapon_type(unsigned type, bool japanese)
{
    static const char *const labels[] = {
        "Unarmed", "Sword", nullptr, "Partisan", nullptr, "Double Saber", "Knuckles",
        nullptr, "Rifle", nullptr, "Twin Machineguns", "Rod", "Talis", "Wand", "Pile", "Halo"
    };
    static const char *const jp[] = {
        "素手", "ソード", nullptr, "パルチザン", nullptr, "ダブルセイバー", "ナックル",
        nullptr, "ライフル", nullptr, "ツインマシンガン", "ロッド", "タリス", "ウォンド", "パイル", "ヘイロー"
    };
    const char *const *names = japanese ? jp : labels;
    return type < sizeof labels / sizeof *labels && names[type] ? names[type] : japanese ? "武器" : "Weapon";
}

static void draw_nova_weapon_wheel()
{
    NovaWheel wheel;
    // The world test logs what one opening draws: the type, the name and whether the icon was found.
    static bool drawn_logged;
    if (!nova_world_wheel(&wheel)) {
        drawn_logged = false;
        return;
    }
    const bool log_drawn = !drawn_logged && getenv("NOVA_PC_WORLD_TEST");
    drawn_logged = true;

    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    const bool japanese = strcmp(host_lang(), "en") != 0;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const ImVec2 center(size.x * 0.5f, size.y * 0.5f);
    const float scale = fminf(size.x / 960.0f, size.y / 544.0f);
    const float outer = 138.0f * scale;
    const float inner = 32.0f * scale;
    const float sector_angle = 6.2831853f / 6.0f;
    draw->AddRectFilled(ImVec2(0, 0), size, IM_COL32(7, 13, 22, 110));
    draw->AddCircleFilled(center, inner, IM_COL32(12, 22, 33, 243), 40);

    for (int i = 0; i < 6; ++i) {
        const bool has_weapon = wheel.occupied & (1u << i);
        const bool selected = wheel.selected == i;
        const float angle = i * sector_angle - 1.5707963f;
        const float start = angle - sector_angle * 0.5f + 0.025f;
        const float end = angle + sector_angle * 0.5f - 0.025f;
        const ImU32 fill = selected ? IM_COL32(25, 117, 155, 247)
                          : has_weapon ? IM_COL32(20, 41, 57, 243)
                                       : IM_COL32(21, 28, 33, 223);
        draw->PathArcTo(center, outer, start, end, 12);
        draw->PathArcTo(center, inner, end, start, 12);
        draw->PathFillConcave(fill);

        if (wheel.equipped == i || selected) {
            draw->PathArcTo(center, outer + 1.0f, start, end, 12);
            draw->PathStroke(selected ? IM_COL32(153, 231, 255, 255) : IM_COL32(232, 183, 93, 255),
                             ImDrawFlags_None, 2.0f * scale);
        }

        const float radius = (inner + outer) * 0.5f;
        const ImVec2 label(center.x + cosf(angle) * radius, center.y + sinf(angle) * radius);
        const NovaWeaponLabel *weapon = nova_weapon_label(wheel.weapon_name[i]);
        const char *name = weapon ? japanese ? weapon->japanese : weapon->english : "";
        const char *type = nova_weapon_type(wheel.weapon_type[i], japanese);
        ImFont *font = ImGui::GetFont();
        const ImU32 ink = has_weapon || selected ? IM_COL32(239, 248, 255, 255) : IM_COL32(171, 184, 198, 255);
        if (weapon) {
            nova_draw_icon(draw, weapon->icon, ImVec2(label.x, label.y - 13.0f * scale),
                           25.0f * scale, IM_COL32_WHITE);
        }
        if (log_drawn) {
            unsigned char probe[nova_icon_size];
            fprintf(stderr, "nova-wheel draw set=%d occupied=%d equipped=%d type=\"%s\" name=\"%s\" icon=%d\n", i,
                    has_weapon ? 1 : 0, wheel.equipped == i ? 1 : 0, type, name,
                    weapon && nova_read_icon(weapon->icon, probe) ? 1 : 0);
        }
        const float width = 72.0f * scale, size = 12.0f * scale;
        const ImVec2 type_extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, type);
        const float type_size = size * fminf(1.0f, width / fmaxf(1.0f, type_extent.x));
        const float type_width = fminf(width, type_extent.x);
        draw->AddText(font, type_size, ImVec2(label.x - type_width * 0.5f, label.y + 3.0f * scale), ink, type);
        const ImVec2 name_extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, name);
        if (*name && strcmp(name, type)) {
            const ImVec2 pos(label.x - fminf(width, name_extent.x) * 0.5f, label.y + 17.0f * scale);
            const ImVec4 clip(pos.x, pos.y, pos.x + width, pos.y + size + 2.0f);
            draw->AddText(font, size, pos, ink, name, nullptr, 0.0f, &clip);
        }
        if (selected && *name) {
            const float center_size = 17.0f * scale;
            const ImVec2 text = font->CalcTextSizeA(center_size, FLT_MAX, 0, name);
            draw->AddText(font, center_size, ImVec2(center.x - text.x * 0.5f, center.y + outer + 10.0f * scale),
                          ink, name);
        }
    }

    draw->AddCircleFilled(ImVec2(center.x + wheel.x * scale, center.y + wheel.y * scale),
                          fmaxf(2.0f, 3.0f * scale), IM_COL32(241, 253, 255, 255), 14);
}
