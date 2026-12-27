/* The Esc menu's QoL tab: one checkbox per option of port/qol (qol.h). */
#include <aurora/imgui.h>

#include "qol.h"

namespace {

void note(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

} // namespace

extern "C" void soa_qol_tab(void) {
    note("These change how the game plays, at once.  All off = as on the GameCube.");
    if (soa_qol_locked()) note("(set by SOA_QOL)");
    for (int i = 0; i < SOA_QOL_COUNT; i++) {
        soa_qol_id q = (soa_qol_id)i;
        const SoaQolInfo* inf = soa_qol_info(q);
        bool on = soa_qol_on(q) != 0;
        ImGui::PushID(i);
        ImGui::Separator();
        ImGui::BeginDisabled(soa_qol_locked() != 0);
        if (ImGui::Checkbox(inf->title, &on)) soa_qol_set(q, on);
        ImGui::EndDisabled();
        note(inf->desc);
        if (q == SOA_QOL_LOOT && on) soa_loot_tab();
        ImGui::PopID();
    }
}
