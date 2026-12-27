/* port/qol "loot" (Loot booster): its settings under the QoL tab's checkbox, and the short on-screen note for the items
 * a battle gave past the result screen's three lines.  The settings and the formula: loot.c; the game hooks:
 * port/qol/game/loot.c. */
#include <aurora/imgui.h>
#include <SDL3/SDL.h>

#include <cstdio>
#include <string>

#include "qol.h"

namespace {

std::string s_note;
Uint64 s_note_until;

bool edit_pct(const char* label, float* v, float step, const char* fmt) {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    return ImGui::InputFloat(label, v, step, step * 10, fmt);
}

} // namespace

extern "C" void soa_loot_tab(void) {
    SoaLootCfg c;
    soa_loot_get(&c);
    bool ch = false;
    ImGui::Indent();
    ImGui::BeginDisabled(soa_loot_pinned() != 0);
    ch |= edit_pct("Flat bonus (%)", &c.flat, 1.0f, "+%.1f");
    ImGui::SameLine();
    ch |= edit_pct("Multiplier", &c.mult, 0.5f, "x%.2f");
    ch |= edit_pct("Flat per miss (%)", &c.dflat, 0.5f, "+%.2f");
    ImGui::SameLine();
    ch |= edit_pct("Multiplier per miss", &c.dmult, 0.1f, "+%.2f");
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        ImGui::SetTooltip("A miss = an enemy carrying the item beaten without it dropping.\n"
                          "Each item counts its own misses; the count goes back to 0 when it drops.");
    bool multi = c.mode == 1, rot = c.mode == 2;
    if (ImGui::Checkbox("Allow multiple drops", &multi)) {
        c.mode = multi ? 1 : 0;
        ch = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Every drop of an enemy rolls on its own and all that hit drop.\n"
                          "Off: one drop per enemy as in the game, the rarest drop rolling first.");
    ImGui::SameLine();
    if (ImGui::Checkbox("Drop priority rotation", &rot)) {
        c.mode = rot ? 2 : 0;
        ch = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("One drop per enemy; the drop an enemy gave last goes to the back of its list,\n"
                          "so its other drops roll first until they drop in turn.");
    ImGui::EndDisabled();
    if (ch) soa_loot_set(&c);
    soa_loot_get(&c);

    /* what the numbers do to a 1 % and a 10 % drop now / after 10 misses */
    auto at = [&](float base, int miss) {
        double p = base * (c.mult + c.dmult * miss) + c.flat + c.dflat * miss;
        return p > 100 ? 100.0 : p;
    };
    ImGui::TextDisabled("1%% drop: %.1f%% (after 10 misses %.1f%%)   10%% drop: %.1f%% (after 10 misses %.1f%%)", at(1, 0),
                        at(1, 10), at(10, 0), at(10, 10));
    ImGui::Text("Items with misses counted: %d", soa_loot_tracked());
    ImGui::SameLine();
    if (ImGui::Button("Reset the counts")) soa_loot_reset_counters();
    if (soa_loot_pinned()) ImGui::TextDisabled("(set by SOA_LOOT)");
    ImGui::Unindent();
}

extern "C" void soa_loot_note(const char* text) {
    if (!s_note.empty() && SDL_GetTicks() < s_note_until) s_note += "\n";
    else s_note.clear();
    s_note += text;
    s_note_until = SDL_GetTicks() + 8000;
    fprintf(stderr, "soa: loot: %s\n", text);
}

extern "C" void soa_loot_draw(void) {
    if (s_note.empty()) return;
    if (SDL_GetTicks() >= s_note_until) {
        s_note.clear();
        return;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 12.0f, vp->WorkPos.y + vp->WorkSize.y - 12.0f), ImGuiCond_Always,
                            ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.75f);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("soa_loot_note", nullptr, fl)) ImGui::TextUnformatted(s_note.c_str());
    ImGui::End();
}
