/* Collectible tracker + enemy loot window (PC only): a small ImGui box in the
 * top-left corner.
 * Collectibles: the CURRENT ZONE's chests / Moonfish / Chams, collected vs total -- the whole zone, not just the map
 *   you stand in.
 *   F4 cycles: off -> counts -> counts + what is still missing (the current map's first).  "collected" = the item's
 *   gGameFlags bit (chest 0x800 + n, Cham 0xA00 + n, Moonfish its placement flag).
 * Enemy loot: what the zone's random encounters can drop (bosses / scripted fights are not in the table), the enemy and
 *   its drop %; on the world map the table of the sky region the ship is in (fldSkyRegion, chapter band
 *   gameEventBlock[6], fldEncountSelect).  F5 cycles: off -> all -> rare -> equipment.  Colours: equipment blue,
 *   consumable green, rare gold (a rare consumable / key item is rare); consumables can be hidden.  The left column is
 *   ticked once the item has been owned (inventory or worn, polled while walking / sailing; remembered in
 *   <Aurora user dir>/soa_loot_seen.txt -- one list for every save); a never-owned item is hidden, ???, ??? only when
 *   it is equipment, or named (in its class colour either way); Moonberry is always named.
 * The Esc menu's Tracker tab sets all of it (escmenu.cpp, tracker.h).  Read-only on the game.
 * The tables are generated into the build folder by port/tools/trackgen.py; they are empty without SOAL_TOOLS.
 * Tests: SOA_TRACKER=0/1/2 forces the collectible mode, SOA_LOOT_LIST=0..3 the loot filter, SOA_LOOT_UNOWNED=0..3 the
 * never-owned display.
 * Hidden at boot / title / in battles / ship battles / the ending, and where there is nothing to show. */
#include <aurora/imgui.h>

#include <SDL3/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include "gamestate.h"
#include "tracker.h"
#include "tracker_data.h"

extern "C" {
extern unsigned gGameFlags[];
extern int fldSkyRegion;
extern signed char gameEventBlock[];
int soa_em_item_owned(int id); /* escmenu_game.c */
const char* soa_em_item_name(int id);
int soa_em_can_edit(void);
int soa_em_party_valid(void);
void soa_disc_compass_draw(void); /* discovery.cpp */
}

namespace {

bool flag_set(int n) { return n >= 0 && (gGameFlags[n >> 5] & (1u << (n & 31))) != 0; }

int zone_of(int stage, int letter) {
    for (int i = 0; i < soa_trk_area_n; i++)
        if (soa_trk_area[i].stage == stage && soa_trk_area[i].letter == letter) return soa_trk_area[i].zone;
    return -1;
}

/* only while the player moves: on foot or sailing --
 * not in the X / START menus, shops, the save screen, events, transitions, battles */
bool shown_in(soa_state_t s) { return s == SOA_ST_FIELD_WALK || s == SOA_ST_WORLDMAP_SAIL; }

const char* const k_kind[3] = {"Chests", "Moonfish", "Chams"};
const char* const k_kind1[3] = {"Chest", "Moonfish", "Cham"};
const char* const k_loot_filter[4] = {"", "all", "rare", "equipment"};

/* ---- "looted once" list ---- */
constexpr int k_item_ids = 512;
bool s_seen[k_item_ids];
bool s_seen_loaded;
int s_seen_n;
std::string s_seen_path;

bool persist() {
    const char* off = getenv("SOA_SETTINGS");
    return off == nullptr || off[0] != '0';
}

const char* seen_path() {
    if (s_seen_path.empty()) {
        char* p = SDL_GetPrefPath(nullptr, "Skies of Arcadia Legends");
        if (p != nullptr) {
            s_seen_path = std::string(p) + "soa_loot_seen.txt";
            SDL_free(p);
        }
    }
    return s_seen_path.c_str();
}

void seen_load() {
    if (s_seen_loaded) return;
    s_seen_loaded = true;
    if (!persist()) return;
    FILE* f = fopen(seen_path(), "r");
    if (f == nullptr) return;
    char line[128];
    while (fgets(line, sizeof line, f) != nullptr) {
        int id;
        if (line[0] != '#' && sscanf(line, "%d", &id) == 1 && id >= 0 && id < k_item_ids && !s_seen[id]) {
            s_seen[id] = true;
            s_seen_n++;
        }
    }
    fclose(f);
}

void seen_save() {
    if (!persist()) return;
    FILE* f = fopen(seen_path(), "w");
    if (f == nullptr) {
        fprintf(stderr, "soa: cannot write %s\n", seen_path());
        return;
    }
    fprintf(f, "# Skies of Arcadia Legends PC port: items owned at least once (the loot window); one global item id per line\n");
    for (int id = 0; id < k_item_ids; id++)
        if (s_seen[id]) fprintf(f, "%d\n", id);
    fclose(f);
}

/* every 30 frames while walking / sailing: mark the items that are owned now (all of them, not only the loot table's) */
void seen_poll() {
    static int tick;
    if (++tick < 30) return;
    tick = 0;
    if (!soa_em_party_valid() || !soa_em_can_edit()) return;
    bool added = false;
    for (int id = 0; id < k_item_ids; id++) { /* every item */
        if (s_seen[id] || !soa_em_item_owned(id)) continue;
        s_seen[id] = true;
        s_seen_n++;
        added = true;
        fprintf(stderr, "soa: loot seen: %d %s\n", id, soa_em_item_name(id));
    }
    if (added) seen_save();
}

int env_int(const char* name) {
    const char* e = getenv(name);
    return e ? atoi(e) : -1;
}

bool owned(int item) { return item >= 0 && item < k_item_ids && s_seen[item]; }

/* Moonberry: nearly every enemy drops it -- never hidden, always named */
constexpr int k_moonberry = 258;

/* the name of a never-owned item is shown: mode 3, or mode 2 for a non-equipment item */
bool name_unowned(const SoaTrkLoot& l, int unowned) {
    return l.item == k_moonberry || unowned >= 3 || (unowned == 2 && l.cls != SOA_LOOT_EQUIP);
}

bool loot_match(const SoaTrkLoot& l, int filter, int unowned, bool consumables) {
    if (unowned == 0 && !owned(l.item) && l.item != k_moonberry) return false;
    switch (filter) {
    case 2: return l.cls == SOA_LOOT_RARE;
    case 3: return l.cls == SOA_LOOT_EQUIP;
    default: return consumables || l.cls != SOA_LOOT_ITEM;
    }
}

/* the left column: a tick once owned, an empty box before */
void owned_mark(bool have) {
    float sz = ImGui::GetTextLineHeight();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float b = sz * 0.18f, s = sz - 2 * b;
    if (have) {
        ImVec2 pts[3] = {ImVec2(p.x + b, p.y + b + s * 0.55f), ImVec2(p.x + b + s * 0.38f, p.y + b + s * 0.9f),
                         ImVec2(p.x + b + s, p.y + b + s * 0.1f)};
        dl->AddPolyline(pts, 3, IM_COL32(110, 240, 110, 255), ImDrawFlags_None, sz * 0.14f);
    } else {
        dl->AddRect(ImVec2(p.x + b, p.y + b), ImVec2(p.x + b + s, p.y + b + s), IM_COL32(150, 150, 150, 160), 0.0f, 0,
                    sz * 0.07f);
    }
    ImGui::Dummy(ImVec2(sz, sz));
}

/* the rows of one item (contiguous in the generated order) */
void loot_rows(const SoaTrkLoot* const* rows, int n, int unowned) {
    for (int i = 0; i < n;) {
        int j = i;
        while (j < n && rows[j]->item == rows[i]->item) j++;
        const SoaTrkLoot& l = *rows[i];
        bool have = owned(l.item);
        ImVec4 col = soa_tracker_loot_colour(l.cls);
        char name[48];
        if (!have && !name_unowned(l, unowned)) snprintf(name, sizeof name, "???");
        else if (l.count > 1) snprintf(name, sizeof name, "%s x%d", l.name, l.count);
        else snprintf(name, sizeof name, "%s", l.name);
        int lo = 100, hi = 0;
        for (int k = i; k < j; k++) {
            if (rows[k]->pct < lo) lo = rows[k]->pct;
            if (rows[k]->pct > hi) hi = rows[k]->pct;
        }
        if (j - i > 3) { /* many enemies drop the same item (Moonberry): one line */
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            owned_mark(have);
            ImGui::TableNextColumn();
            ImGui::TextColored(col, "%s", name);
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%d enemies", j - i);
            ImGui::TableNextColumn();
            if (lo == hi) ImGui::Text("%d%%", lo);
            else ImGui::Text("%d-%d%%", lo, hi);
        } else {
            for (int k = i; k < j; k++) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (k == i) owned_mark(have);
                ImGui::TableNextColumn();
                if (k == i) ImGui::TextColored(col, "%s", name);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(rows[k]->enemy);
                ImGui::TableNextColumn();
                ImGui::Text("%d%%", rows[k]->pct);
            }
        }
        i = j;
    }
}

/* ---- discoveries (world map) ---- */
struct DiscView {
    int found = 0, late = 0, avail = 0, total = 0;
    int progress = 0; /* StoryProgress 0..19 */
    int cur = 0;      /* the highest story flag set inside the current milestone's range */
    const SoaTrkDisc* list[96];
    int urg[96];   /* steps left before late: 3 red (1 step), 2 orange (2), 1 yellow (3), 0 white, -1 late (grey) */
    bool gone[96]; /* late and Domingo already has it (flag 0xBAE + idx) */
    bool sell[96]; /* found but not sold yet: listed only when its deadline is close (the Guild takes those too) */
    int n = 0;
};

int story_progress(int* cur) {
    int p = 0;
    for (int i = 19; i >= 0; i--)
        if (flag_set(soa_trk_milestone_flag[i])) {
            p = i;
            break;
        }
    int lo = soa_trk_milestone_flag[p], hi = p < 19 ? soa_trk_milestone_flag[p + 1] : lo + 64;
    *cur = lo;
    for (int f = hi - 1; f > lo; f--)
        if (flag_set(f)) {
            *cur = f;
            break;
        }
    return p;
}

/* how close the deadline is.  The game has two rules on the one `point` (hakkenRecs +0x0C):
 *   - finding it (scptGetHakken): late once StoryProgress > point;
 *   - opening a Guild (bounty_board.c): every discovery not sold yet goes to Domingo once StoryProgress >= point
 *     (sets the same flag 0xBAE + idx).
 * So the real deadline is milestone `point` itself: from then on the next Guild visit gives it away.
 * Late = the progress has reached `point` (or Domingo already has it).  Before that, counted in story steps: the last
 * step before late = red, 2 steps = orange, 3 = yellow, more = white.  The step table (which story
 * flag each step is, which discoveries each one ends) comes from trackgen.py.  20 = no deadline. */
int urgency(const DiscView& v, int idx, int deadline) {
    if (idx < 88 && flag_set(0xBAE + idx)) return -1; /* Domingo already has it */
    if (deadline >= 20) return 0;
    int left = deadline - v.progress;
    return left <= 0 ? -1 : left <= 3 ? 4 - left : 0;
}

void disc_build(DiscView& v) {
    v.progress = story_progress(&v.cur);
    for (int i = 0; i < soa_trk_disc_n; i++) {
        const SoaTrkDisc& d = soa_trk_disc[i];
        v.total++;
        bool got = flag_set(0xB54 + d.idx);
        if (got) {
            v.found++;
            if (d.idx < 88 && flag_set(0xBAE + d.idx)) v.late++; /* the last one (88) is always "late" for the game */
            /* not sold yet (0xC62 + idx): the Guild hands it to Domingo at the deadline even though it is found */
            else if (d.idx < 88 && !flag_set(0xC62 + d.idx) && v.n < 96) {
                int u = urgency(v, d.idx, d.deadline);
                if (u != 0) {
                    v.list[v.n] = &d;
                    v.urg[v.n] = u;
                    v.gone[v.n] = false;
                    v.sell[v.n] = true;
                    v.n++;
                }
            }
            continue;
        }
        int g = d.gate >= 0 && d.gate < 24 ? soa_trk_gate_flag[d.gate] : -1;
        if (g >= 0 && !flag_set(g)) continue;
        v.avail++;
        if (v.n < 96) {
            v.list[v.n] = &d;
            v.urg[v.n] = urgency(v, d.idx, d.deadline);
            v.gone[v.n] = d.idx < 88 && flag_set(0xBAE + d.idx);
            v.sell[v.n] = false;
            v.n++;
        }
    }
    /* log order (soa_trk_disc is sorted by log): the colour says how close, late ones stay in place */
}

void disc_draw(const DiscView& v, int mode, float scale) {
    ImGui::Text("Discoveries %d/%d", v.found, v.total);
    ImGui::SameLine(0.0f, 10.0f * scale);
    ImGui::TextColored(v.avail ? ImVec4(1.0f, 0.85f, 0.4f, 1.0f) : ImVec4(0.45f, 0.95f, 0.45f, 1.0f), "%d to find now", v.avail);
    if (v.late) {
        ImGui::SameLine(0.0f, 10.0f * scale);
        ImGui::TextDisabled("(%d found late)", v.late);
    }
    if (mode < 2) return;
    /* room for 12 lines: when there are more, keep the most urgent (red, orange, yellow, white, then grey; log order
     * among equals) but still list them in log order */
    bool show[96] = {};
    int shown = 0;
    for (int lv = 3; lv >= -1 && shown < 12; lv--)
        for (int i = 0; i < v.n && shown < 12; i++)
            if (v.urg[i] == lv) show[i] = true, shown++;
    for (int i = 0; i < v.n; i++) {
        if (!show[i]) continue;
        const SoaTrkDisc& d = *v.list[i];
        ImVec4 col = v.urg[i] == 3   ? ImVec4(1.0f, 0.35f, 0.3f, 1.0f)
                     : v.urg[i] == 2 ? ImVec4(1.0f, 0.6f, 0.2f, 1.0f)
                     : v.urg[i] == 1 ? ImVec4(1.0f, 0.92f, 0.3f, 1.0f)
                     : v.urg[i] < 0  ? ImVec4(0.55f, 0.55f, 0.55f, 1.0f)
                                     : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
        ImGui::TextColored(col, "  %2d %s", d.log, d.name);
        ImGui::SameLine();
        ImGui::TextDisabled("%s%s%s", d.sky, d.gc ? ", Legends" : "",
                            v.sell[i] ? (v.urg[i] < 0 ? ", found, unsold: Domingo takes it at the next Guild"
                                                      : ", found: sell it soon")
                            : v.urg[i] < 0 ? (v.gone[i] ? ", late (Domingo has it)" : ", late: Domingo's at the next Guild")
                            : v.urg[i] == 3 ? ", last step" : "");
    }
    if (v.n > shown) ImGui::TextDisabled("  ... %d more", v.n - shown);
}

} // namespace

ImVec4 soa_tracker_loot_colour(int cls) {
    switch (cls) {
    case SOA_LOOT_EQUIP: return ImVec4(0.50f, 0.78f, 1.0f, 1.0f);
    case SOA_LOOT_RARE: return ImVec4(1.0f, 0.80f, 0.30f, 1.0f);
    default: return ImVec4(0.55f, 0.95f, 0.55f, 1.0f);
    }
}

/* discovery.cpp: the compass "??" only points at discoveries whose story gate is open (the game spawns them all) */
extern "C" int soa_tracker_disc_open(int idx) {
    for (int i = 0; i < soa_trk_disc_n; i++) {
        const SoaTrkDisc& d = soa_trk_disc[i];
        if (d.idx != idx) continue;
        int g = d.gate >= 0 && d.gate < 24 ? soa_trk_gate_flag[d.gate] : -1;
        return g < 0 || flag_set(g);
    }
    return 0;
}

extern "C" int soa_tracker_seen_n(void) {
    seen_load();
    return s_seen_n;
}

extern "C" void soa_tracker_forget_seen(void) {
    seen_load();
    for (bool& b : s_seen) b = false;
    s_seen_n = 0;
    seen_save();
    fprintf(stderr, "soa: loot seen list cleared\n");
}

extern "C" void soa_tracker_draw(void) {
    static int forced = -2, forced_loot = -2, forced_unowned = -2;
    if (forced == -2) {
        forced = env_int("SOA_TRACKER");
        forced_loot = env_int("SOA_LOOT_LIST");
        forced_unowned = env_int("SOA_LOOT_UNOWNED");
    }
    seen_load();
    seen_poll();
    if (soa_trk_zone_n <= 0) return; /* built without the tables (trackgen.py) */
    soa_disc_compass_draw();
    const SoaTrkOpts* o = soa_escmenu_trk_opts();
    int mode = forced >= 0 ? forced : o->mode;
    int loot = forced_loot >= 0 ? forced_loot : o->loot;
    int unowned = forced_unowned >= 0 ? forced_unowned : o->unowned;
    bool want[3] = {o->chest != 0, o->moonfish != 0, o->cham != 0};
    if (mode <= 0 && loot <= 0 && o->disc <= 0) return;
    const soa_state_info_t* st = soa_state_info();
    if (!shown_in(st->state) || st->area <= 0) return;
    int zone = zone_of(st->area, st->letter);

    /* collectibles of the zone, the enabled kinds */
    int have[3] = {0, 0, 0}, total[3] = {0, 0, 0};
    if (mode > 0 && zone >= 0 && zone < soa_trk_zone_n)
        for (int i = 0; i < soa_trk_item_n; i++) {
            const SoaTrkItem& it = soa_trk_item[i];
            if (it.zone != zone || !want[it.kind]) continue;
            total[it.kind]++;
            if (flag_set(it.flag)) have[it.kind]++;
        }
    bool show_trk = total[0] + total[1] + total[2] > 0;

    /* loot: the zone's, or on the world map the current sky region's table */
    static const SoaTrkLoot* rows[256];
    int nrows = 0, wm = -1;
    if (loot > 0) {
        if (st->area == 99) {
            int band, sky = gameEventBlock[6];
            if (sky >= 0 && sky <= 4) band = sky;
            else if (sky == 5 || sky == 7) band = 5;
            else if (sky == 6) band = 6;
            else if (sky == 0xC) band = 8;
            else band = 7;
            if (fldSkyRegion >= 1 && fldSkyRegion <= 15) wm = band * 15 + fldSkyRegion - 1;
        }
        for (int i = 0; i < soa_trk_loot_n && nrows < 256; i++) {
            const SoaTrkLoot& l = soa_trk_loot[i];
            bool here = st->area == 99 ? (wm >= 0 && l.wm == wm) : (zone >= 0 && l.zone == zone);
            if (here && loot_match(l, loot, unowned, o->consumables != 0)) rows[nrows++] = &l;
        }
    }
    static DiscView dv;
    int dmode = o->disc;
    bool show_disc = dmode > 0 && st->area == 99;
    if (show_disc) {
        dv = DiscView();
        disc_build(dv);
    }
    if (!show_trk && nrows == 0 && !show_disc) return;

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    float scale = vp->Size.y / 600.0f;
    if (scale < 1.0f) scale = 1.0f;
    if (scale > 3.0f) scale = 3.0f;
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 8.0f, vp->WorkPos.y + 8.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("soa_tracker", nullptr, fl)) {
        ImGui::SetWindowFontScale(scale);
        if (st->area == 99) ImGui::Text("World map - sky region %d", fldSkyRegion);
        else if (zone >= 0 && zone < soa_trk_zone_n) ImGui::TextUnformatted(soa_trk_zone_name[zone]);
        if (show_trk) {
            bool first = true;
            for (int k = 0; k < 3; k++) {
                if (total[k] == 0) continue;
                if (!first) ImGui::SameLine(0.0f, 14.0f * scale);
                first = false;
                ImVec4 col = have[k] == total[k] ? ImVec4(0.45f, 0.95f, 0.45f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
                ImGui::TextColored(col, "%s %d/%d", k_kind[k], have[k], total[k]);
            }
        }
        if (show_trk && mode >= 2) {
            char here[8];
            snprintf(here, sizeof here, "a%03d%c", st->area, st->letter);
            /* the current map's missing ones first, then the rest of the zone */
            for (int pass = 0; pass < 2; pass++)
                for (int i = 0; i < soa_trk_item_n; i++) {
                    const SoaTrkItem& it = soa_trk_item[i];
                    if (it.zone != zone || !want[it.kind] || flag_set(it.flag)) continue;
                    bool is_here = it.area[0] == here[0] && std::string_view(it.area) == here;
                    if (is_here != (pass == 0)) continue;
                    char what[64]; /* "Chest: Moonberry x1", "Moonfish" (a label equal to the kind is not repeated) */
                    if (std::string_view(it.label) == k_kind1[it.kind]) snprintf(what, sizeof what, "%s", it.label);
                    else snprintf(what, sizeof what, "%s: %s", k_kind1[it.kind], it.label);
                    if (is_here)
                        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "  %s  (%s, here)", what, it.area);
                    else
                        ImGui::TextDisabled("  %s  (%s)", what, it.area);
                }
        }
        if (show_disc) {
            if (show_trk) ImGui::Separator();
            disc_draw(dv, dmode, scale);
        }
        if (nrows > 0) {
            if (show_trk || show_disc) ImGui::Separator();
            ImGui::TextDisabled("Enemy loot (%s)", k_loot_filter[loot & 3]);
            if (o->legend) {
                ImGui::SameLine();
                ImGui::TextColored(soa_tracker_loot_colour(SOA_LOOT_EQUIP), " equip");
                ImGui::SameLine();
                ImGui::TextColored(soa_tracker_loot_colour(SOA_LOOT_ITEM), "consumable");
                ImGui::SameLine();
                ImGui::TextColored(soa_tracker_loot_colour(SOA_LOOT_RARE), "rare");
            }
            if (ImGui::BeginTable("loot", 4, ImGuiTableFlags_SizingFixedFit)) {
                loot_rows(rows, nrows, unowned);
                ImGui::EndTable();
            }
        }
    }
    ImGui::End();
}
