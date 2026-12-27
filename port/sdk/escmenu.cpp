/* Esc menu (PC only): an ImGui settings / cheat window over the game.
 *   Esc (keyboard) or the pad's Back/View button (unused by the GameCube layout) opens and closes it.
 *   While it is open the game reads an idle pad on every port (pad_input.c) and Space and most F keys are off;
 *   the game itself keeps running (music, the battle clock waiting for input).
 * Tabs:
 *   Sound      Master / Music / Effects / Voice volume (audio_pc.c: soa_audio_set_volumes)
 *   Video      fullscreen (also F11), window size, internal resolution, aspect ratio (4:3 / wide without stretching,
 *              widescreen.c), vsync, frame rate (interp.cpp), HD texture pack folder (hdtex.cpp); MSAA, anisotropic
 *              filtering and texture dumping are fixed when Aurora starts, so those apply on the next launch
 *   Speed      sub-tabs: Game speed = Space's two multipliers, the x1 hold states, the sound while sped up
 *              (audio_pc.c); Gameplay speed = walk / climb / ship multipliers (port/qol/game/movespeed.c)
 *   Tracker    the tracker box (tracker.cpp): collectibles off / counts / + missing (F4) and which kinds, the enemy loot
 *              list off / all / rare / equipment (F5), ??? or names, forget the looted-once list
 *   Party      level up / HP / MP / stats per character, heal, gold (escmenu_game.c, only while walking or sailing)
 *   Inventory  every item of the 8 categories by its in-game name, count 0..99
 *   QoL        no random encounters, battle on B, loot booster (port/qol), all off by default; qol_tab.cpp
 *   Language   European version only
 *   Quit       Resume / Reset to title (the console's reset button: the game's own soft reset, os_extra.c) / Quit game
 * Settings persist in <Aurora user dir>/soa_settings.ini (~/.local/share/Skies of Arcadia Legends/), written when the
 * menu closes.  SOA_SETTINGS=0 ignores the file.  A variable wins over the file: SOA_SCALE, SOA_MSAA, SOA_ANISO, SOA_ASPECT,
 * SOA_FPS_MODE, SOA_HUD_EDGES=0|1, SOA_HD_DIR=<folder>, SOA_TEX_DUMP=0|1.
 * Tests:
 *   SOA_ESCMENU_AT=<pad frame>   opens the menu at that frame
 *   SOA_ESCMENU_TAB=Sound|Video|Speed|Party|Inventory|Tracker|QoL|Language|Quit   picks the tab
 *   SOA_ESCMENU_SUB=Game speed|Gameplay speed   the Speed sub-tab
 *   SOA_ESCMENU_CAT=0..7         the inventory category
 *   SOA_ESCMENU_OPEN=<chara>     expands that character's header
 *   SOA_ESCMENU_TEST="lv:<chara>:<level>,item:<id>:<n>,gold:<n>,heal,hp:<chara>:<n>"   runs those edits when the menu
 *                                opens and logs the values before / after
 *   SOA_RESET_AT=<pad frame>     presses "Reset to title" at that frame */
#include <aurora/aurora.h>
#include <aurora/imgui.h>

#include <SDL3/SDL.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

#include "gamestate.h"
#include "tracker.h"
#include "tracker_data.h"

namespace aurora::window {
void set_fullscreen(bool fullscreen);
bool get_fullscreen();
void set_window_size(uint32_t width, uint32_t height);
void center_window();
void set_frame_buffer_scale(float scale);
void set_frame_buffer_aspect_fit(bool fit);
SDL_Window* get_sdl_window();
} // namespace aurora::window

extern "C" {
/* audio_pc.c */
void soa_audio_set_volumes(int master, int music, int se, int voice);
/* escmenu_game.c */
typedef struct SoaChara {
    int level, exp, hp, hpmax, mp, mpmax;
    int stat[5];
} SoaChara;
int soa_em_can_edit(void);
int soa_em_party_valid(void);
int soa_em_in_party(int i);
void soa_em_chara_get(int i, SoaChara* c);
void soa_em_chara_set(int i, const SoaChara* c);
void soa_em_level_to(int i, int level);
void soa_em_heal_all(void);
void soa_em_magic_get(int i, int lv[6], int exp[6], int next[6]);
void soa_em_magic_add(int i, int e, int amount);
void soa_em_give_exp(int exp, int mexp, char* out, int n);
int soa_em_gold_get(void);
void soa_em_gold_set(int g);
int soa_em_cat_first(int cat);
int soa_em_cat_count(int cat);
const char* soa_em_item_name(int id);
int soa_em_item_count(int cat, int id);
void soa_em_item_set(int cat, int id, int n);
/* gamestate.c */
int soa_state_overlay_text(char* buf, int n);
void soa_audio_shutdown(void);
void soa_os_set_language(int language); /* os_extra.c */
void soa_os_press_reset(void); /* os_extra.c: the console's reset button */
unsigned soa_pad_frame(void); /* pad_input.c */
double soa_vi_speed_now(int* level, int* held); /* vi_frame.c */
void soa_qol_tab(void);      /* port/qol/host/qol_tab.cpp */
/* Esc > Speed sub-tabs: audio_pc.c, port/qol/game/movespeed.c */
void soa_audio_set_speed_mode(int mode); /* 0 speed up (pitch rises), 1 speed up keep pitch, 2 only the BGM */
double soa_audio_ratio_now(void);
void soa_move_set_speeds(int walk_pct, int ship_pct, int climb_pct);
/* widescreen.c, hdtex.cpp */
void soa_wide_set_ratio(float ratio);
void soa_wide_set_fill(int on);
void soa_wide_set_hud_edges(int on);
int soa_hdtex_load(const char* dir);
int soa_escmenu_refresh_hz(void); /* below */
}

namespace {

/* ---- settings file ---- */
struct Settings {
    int vol_master = 100, vol_music = 100, vol_se = 100, vol_voice = 100;
    int fullscreen = 0;
    int window_scale = 0; /* 0 = not chosen in the menu */
    int fb_scale = 0;     /* 0 = the window's pixel size, N = N x 640x480 */
    int aspect = 0;       /* k_aspects: 0 4:3, 1 16:9, 2 16:10, 3 21:9, 4 32:9, 5 the window's shape, 6 stretched 4:3 */
    int hud_edges = 1;    /* wide: side HUD (battle command ring + panels, minimap) at the picture's edges (widescreen.c) */
    int vsync = 1;
    int fps = 30; /* Frame rate: 30 (the game's own) / 60 / 90 / 120 = in-between pictures (interp.cpp, vi_frame.c) */
    int msaa = 0, aniso = 0; /* 0 = Aurora's default (1x, 16x) */
    int ui_scale = 0;        /* menu text size in percent, 0 = from the window height */
    int tracker = 1;         /* collectible tracker (tracker.cpp): 0 off, 1 counts, 2 counts + missing list */
    int trk_chest = 1, trk_moonfish = 1, trk_cham = 1; /* the kinds it counts */
    int loot = 1;       /* enemy loot list: 0 off, 1 all, 2 rare, 3 equipment */
    int loot_unowned_mode = 1; /* items never owned: 0 hidden, 1 ???, 2 ??? for equipment only, 3 named */
    int loot_consumables = 1; /* show the consumables */
    int loot_legend = 1;      /* colour legend in the box */
    int disc = 2;             /* discoveries on the world map: 0 off, 1 counts, 2 + the list */
    int disc_range = 3000;    /* compass "??" range, 0 = off */
    int speed_mid = 300, speed_fast = 800; /* Space's two multipliers, in percent (vi_frame.c) */
    /* Space speed held at x1 in these states (vi_frame.c speed_update): input screens */
    int hold_btl_cmd = 1, hold_btl_results = 1, hold_menu = 1, hold_qmenu = 1, hold_save = 1, hold_shop = 1;
    int hold_sb_cmd = 1, hold_sb_results = 1, hold_title = 1, hold_dialogue = 0, hold_gameover = 0;
    int audio_speed = 1; /* sound while sped up: 0 speed up (pitch rises), 1 speed up keep pitch, 2 only the BGM, 3 music at x1 (audio_pc.c) */
    int walk_speed = 100, ship_speed = 100, climb_speed = 100; /* gameplay speed in percent (port/qol/game/movespeed.c) */
    int language = 0; /* European version only: the console's language, 0 English, 1 German, 2 French, 3 Spanish (os_extra.c) */
    int hd_on = 0;   /* HD texture pack from hd_dir (hdtex.cpp) */
    int hd_dump = 0; /* dump the game's textures (next launch) */
    std::string hd_dir;
};
Settings s_set;
bool s_loaded, s_dirty;
std::string s_path;

const char* settings_path() {
    if (s_path.empty()) {
        char* p = SDL_GetPrefPath(nullptr, "Skies of Arcadia Legends"); /* = Aurora's userPath (aurora.cpp) */
        if (p != nullptr) {
            s_path = std::string(p) + "soa_settings.ini";
            SDL_free(p);
        }
    }
    return s_path.c_str();
}

#define SOA_SETTING_KEYS(X)                                                                                            \
    X(vol_master) X(vol_music) X(vol_se) X(vol_voice) X(fullscreen) X(window_scale) X(fb_scale) X(aspect) X(hud_edges) X(vsync) X(fps) \
        X(msaa) X(aniso) X(ui_scale) X(tracker) X(trk_chest) X(trk_moonfish) X(trk_cham) X(loot) X(loot_unowned_mode) \
        X(loot_consumables) X(loot_legend) X(disc) X(disc_range) X(speed_mid) X(speed_fast) X(hold_btl_cmd)             \
        X(hold_btl_results) X(hold_menu) X(hold_qmenu) X(hold_save) X(hold_shop) X(hold_sb_cmd) X(hold_sb_results)     \
        X(hold_title) X(hold_dialogue) X(hold_gameover) X(audio_speed) X(walk_speed) X(ship_speed) X(climb_speed)     \
            X(hd_on) X(hd_dump) X(language)

void settings_load() {
    if (s_loaded) return;
    s_loaded = true;
    const char* off = getenv("SOA_SETTINGS");
    if (off != nullptr && off[0] == '0') return;
    FILE* f = fopen(settings_path(), "r");
    if (f == nullptr) return;
    char line[256];
    while (fgets(line, sizeof line, f) != nullptr) {
        char key[64];
        int v;
        if (strncmp(line, "hd_dir = ", 9) == 0) { /* the one string setting */
            s_set.hd_dir = line + 9;
            while (!s_set.hd_dir.empty() && (s_set.hd_dir.back() == '\n' || s_set.hd_dir.back() == '\r')) s_set.hd_dir.pop_back();
            continue;
        }
        if (line[0] == '#' || sscanf(line, " %63[a-z_] = %d", key, &v) != 2) continue;
#define X(k)                                                                                                           \
    if (strcmp(key, #k) == 0) s_set.k = v;
        SOA_SETTING_KEYS(X)
#undef X
    }
    fclose(f);
    fprintf(stderr, "soa: settings loaded from %s\n", settings_path());
}

void settings_save() {
    const char* off = getenv("SOA_SETTINGS");
    if (off != nullptr && off[0] == '0') return;
    FILE* f = fopen(settings_path(), "w");
    if (f == nullptr) {
        fprintf(stderr, "soa: cannot write %s\n", settings_path());
        return;
    }
    fprintf(f, "# Skies of Arcadia Legends PC port settings (written by the Esc menu)\n");
#define X(k) fprintf(f, #k " = %d\n", s_set.k);
    SOA_SETTING_KEYS(X)
#undef X
    fprintf(f, "hd_dir = %s\n", s_set.hd_dir.c_str());
    fclose(f);
    s_dirty = false;
    fprintf(stderr, "soa: settings saved to %s\n", settings_path());
}

void apply_volumes() { soa_audio_set_volumes(s_set.vol_master, s_set.vol_music, s_set.vol_se, s_set.vol_voice); }

/* Esc > Speed: sound mode, gameplay multipliers */
void apply_speed() {
    soa_audio_set_speed_mode(s_set.audio_speed < 0 || s_set.audio_speed > 3 ? 1 : s_set.audio_speed);
    soa_move_set_speeds(s_set.walk_speed, s_set.ship_speed, s_set.climb_speed);
}

/* Esc > Video > Aspect ratio (widescreen.c).  A wide ratio keeps the 640x480 picture unstretched in the middle and
 * shows more of the 3D world at the sides; "the window's shape" follows the window; "stretched" fills it with the 4:3 picture. */
const char* const k_aspects[] = {"4:3 (original)", "16:9", "16:10", "21:9 ultrawide (64:27)", "32:9 super ultrawide",
                                 "The window's shape", "4:3 stretched to the window"};
const float k_aspect_ratio[] = {4.0f / 3.0f, 16.0f / 9.0f, 16.0f / 10.0f, 64.0f / 27.0f, 32.0f / 9.0f, 0.0f, 0.0f};
enum { ASPECT_WINDOW = 5, ASPECT_STRETCH = 6, ASPECT_COUNT = 7 };
float s_env_ratio = -1.0f; /* SOA_ASPECT: > 0 a ratio, 0 the window's shape, -2 stretched, -1 not set */

/* SOA_ASPECT=16:9 | 2.37 | window | stretch, for this run over the saved mode */
void parse_env_aspect() {
    const char* a = getenv("SOA_ASPECT");
    float x = 0.0f, y = 0.0f;
    if (a == nullptr) return;
    if (strcmp(a, "window") == 0) s_env_ratio = 0.0f;
    else if (strcmp(a, "stretch") == 0) s_env_ratio = -2.0f;
    else if (sscanf(a, "%f:%f", &x, &y) == 2 && y > 0.0f) s_env_ratio = x / y;
    else if (sscanf(a, "%f", &x) == 1 && x > 0.0f) s_env_ratio = x;
}

int aspect_mode() { return s_set.aspect >= 0 && s_set.aspect < ASPECT_COUNT ? s_set.aspect : 0; }

float window_ratio() {
    SDL_Window* w = aurora::window::get_sdl_window();
    int ww = 0, wh = 0;
    if (w != nullptr) SDL_GetWindowSizeInPixels(w, &ww, &wh);
    return ww > 0 && wh > 0 ? (float)ww / (float)wh : 4.0f / 3.0f;
}

/* every frame: the mode, or the window's shape when that is the mode */
void apply_aspect() {
    static float last = -1.0f;
    static int last_fill = -1;
    bool fill = s_env_ratio == -2.0f || (s_env_ratio == -1.0f && aspect_mode() == ASPECT_STRETCH);
    float r = 0.0f;
    if (!fill) {
        if (s_env_ratio > 0.0f) r = s_env_ratio;
        else if (s_env_ratio == 0.0f || aspect_mode() == ASPECT_WINDOW) r = window_ratio();
        else r = k_aspect_ratio[aspect_mode()];
    }
    static const char* env_hud = getenv("SOA_HUD_EDGES"); /* 0 / 1 for a run, over the setting */
    soa_wide_set_hud_edges(env_hud != nullptr ? atoi(env_hud) : s_set.hud_edges);
    if ((int)fill != last_fill) {
        last_fill = fill;
        aurora::window::set_frame_buffer_aspect_fit(!fill);
        soa_wide_set_fill(fill);
    }
    if (std::fabs(r - last) > 0.002f) {
        last = r;
        soa_wide_set_ratio(r);
    }
}

/* Esc > Video > HD textures: the folder dialog answers on its own thread */
std::mutex s_hd_mutex;
std::string s_hd_picked;
bool s_hd_has_pick;
char s_hd_buf[1024];
int s_hd_count = -1;          /* registered by the last load, -1 = never loaded */
const char* s_hd_env;         /* SOA_HD_DIR: a pack for this run, over the saved folder (never saved) */

void hd_apply() {
    if (s_hd_env != nullptr) s_hd_count = soa_hdtex_load(s_hd_env);
    else s_hd_count = soa_hdtex_load(s_set.hd_on ? s_set.hd_dir.c_str() : nullptr);
}

void hd_folder_picked(void*, const char* const* files, int) {
    if (files == nullptr || files[0] == nullptr) return; /* error or cancelled */
    std::lock_guard<std::mutex> lk(s_hd_mutex);
    s_hd_picked = files[0];
    s_hd_has_pick = true;
}

/* ---- menu state ---- */
bool s_open, s_applied_runtime, s_quit_confirm;
SoaChara s_edit[6];
bool s_edit_dirty[6];
int s_level_target[6];
int s_magic_add[6][6];
int s_give_exp, s_give_mexp;
char s_give_log[1024];
int s_cat;
char s_filter[32];
bool s_owned_only;
bool s_forget_confirm;
int s_gold_edit = -1;
const char* s_force_tab; /* SOA_ESCMENU_TAB: selected once */
const char* s_force_sub; /* SOA_ESCMENU_SUB: a Speed sub-tab, selected once */
int s_force_open = -1;   /* SOA_ESCMENU_OPEN */

void log_chara(const char* when, int i) {
    SoaChara c;
    soa_em_chara_get(i, &c);
    fprintf(stderr, "soa: esc test %s chara %d: lv %d exp %d hp %d/%d mp %d/%d stats %d %d %d %d %d\n", when, i, c.level,
            c.exp, c.hp, c.hpmax, c.mp, c.mpmax, c.stat[0], c.stat[1], c.stat[2], c.stat[3], c.stat[4]);
}

void log_magic(const char* when, int i) {
    SoaChara c;
    int lv[6], exp[6], next[6];
    soa_em_chara_get(i, &c);
    if (c.level == 0) return;
    soa_em_magic_get(i, lv, exp, next);
    fprintf(stderr, "soa: esc test %s chara %d: lv %d exp %d magic", when, i, c.level, c.exp);
    for (int e = 0; e < 6; e++) fprintf(stderr, " %d/%d/%d", lv[e], exp[e], next[e]);
    fprintf(stderr, "\n");
}

int item_cat(int id) {
    for (int c = 7; c >= 0; c--)
        if (id >= soa_em_cat_first(c) && id < soa_em_cat_first(c) + soa_em_cat_count(c)) return c;
    return -1;
}

/* SOA_ESCMENU_TEST: comma-separated edits (also give:<exp>:<magic exp> = the Party tab's "Give to current party",
 * mag:<chara>:<colour 0..5>:<n> = one colour's "+" box) */
void run_test(const char* spec) {
    fprintf(stderr, "soa: esc test can_edit=%d party_valid=%d in_party=%d%d%d%d%d%d gold=%d\n", soa_em_can_edit(),
            soa_em_party_valid(), soa_em_in_party(0), soa_em_in_party(1), soa_em_in_party(2), soa_em_in_party(3),
            soa_em_in_party(4), soa_em_in_party(5), soa_em_gold_get());
    std::string all(spec);
    size_t pos = 0;
    while (pos <= all.size()) {
        size_t e = all.find(',', pos);
        std::string t = all.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        int a = 0, b = 0;
        if (sscanf(t.c_str(), "lv:%d:%d", &a, &b) == 2 && a >= 0 && a < 6) {
            log_chara("before", a);
            soa_em_level_to(a, b);
            log_chara("after lv", a);
        } else if (sscanf(t.c_str(), "hp:%d:%d", &a, &b) == 2 && a >= 0 && a < 6) {
            SoaChara c;
            soa_em_chara_get(a, &c);
            c.hp = b;
            soa_em_chara_set(a, &c);
            log_chara("after hp", a);
        } else if (sscanf(t.c_str(), "item:%d:%d", &a, &b) == 2 && item_cat(a) >= 0) {
            int c = item_cat(a);
            fprintf(stderr, "soa: esc test item %d '%s' cat %d: %d", a, soa_em_item_name(a), c, soa_em_item_count(c, a));
            soa_em_item_set(c, a, b);
            fprintf(stderr, " -> %d\n", soa_em_item_count(c, a));
        } else if (sscanf(t.c_str(), "gold:%d", &a) == 1) {
            soa_em_gold_set(a);
            fprintf(stderr, "soa: esc test gold -> %d\n", soa_em_gold_get());
        } else if (sscanf(t.c_str(), "give:%d:%d", &a, &b) == 2) {
            for (int k = 0; k < 6; k++) log_magic("before", k);
            soa_em_give_exp(a, b, s_give_log, sizeof s_give_log);
            fprintf(stderr, "soa: esc test give %d %d:\n%s\n", a, b, s_give_log);
            for (int k = 0; k < 6; k++) log_magic("after give", k);
        } else if (int m = 0; sscanf(t.c_str(), "mag:%d:%d:%d", &a, &b, &m) == 3 && a >= 0 && a < 6) {
            log_magic("before", a);
            soa_em_magic_add(a, b, m);
            log_magic("after mag", a);
        } else if (t == "heal") {
            soa_em_heal_all();
            log_chara("after heal", 0);
        }
        if (e == std::string::npos) break;
        pos = e + 1;
    }
}

const char* const k_chara_names[6] = {"Vyse", "Aika", "Fina", "Drachma", "Enrique", "Gilder"};
const char* const k_stat_names[5] = {"Power", "Will", "Vigor", "Agile", "Quick"};
const char* const k_cat_names[8] = {"Weapons", "Armor", "Accessories", "Items", "Key items", "Ship cannons", "Ship parts", "Ship items"};

void set_open(bool open) {
    if (open == s_open) return;
    s_open = open;
    s_quit_confirm = false;
    ImGuiIO& io = ImGui::GetIO();
    if (open) {
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        for (bool& d : s_edit_dirty) d = false;
        s_gold_edit = -1;
    } else {
        io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad);
        if (s_dirty) settings_save();
    }
    fprintf(stderr, "soa: esc menu %s\n", open ? "open" : "closed");
}

/* n x 480 high, as wide as the aspect ratio asks */
uint32_t window_width_for(int n) {
    int m = aspect_mode();
    float r = m == ASPECT_WINDOW || m == ASPECT_STRETCH ? 4.0f / 3.0f : k_aspect_ratio[m];
    return (uint32_t)std::lround(480.0f * n * r) & ~1u;
}

void apply_window_scale(int n) {
    if (aurora::window::get_fullscreen()) aurora::window::set_fullscreen(false);
    aurora::window::set_window_size(window_width_for(n), 480u * n);
    aurora::window::center_window();
}

/* ---- tabs ---- */
bool vol_slider(const char* label, int* v) {
    bool ch = ImGui::SliderInt(label, v, 0, 100, "%d%%");
    if (ch) s_dirty = true;
    return ch;
}

void tab_sound() {
    bool ch = false;
    ch |= vol_slider("Master", &s_set.vol_master);
    ImGui::Separator();
    ch |= vol_slider("Music", &s_set.vol_music);
    ch |= vol_slider("Effects", &s_set.vol_se);
    ch |= vol_slider("Voice", &s_set.vol_voice);
    if (ch) apply_volumes();
    ImGui::Spacing();
    if (ImGui::Button("Reset to 100%")) {
        s_set.vol_master = s_set.vol_music = s_set.vol_se = s_set.vol_voice = 100;
        s_dirty = true;
        apply_volumes();
    }
    ImGui::TextDisabled("Music = the background music (sequenced). Effects = every sound effect.\n"
                        "Voice = the streamed character voices (and the intro / menu / ending songs,\n"
                        "which are streamed too).");
}

bool set_check(const char* label, int* v) {
    bool b = *v != 0;
    if (!ImGui::Checkbox(label, &b)) return false;
    *v = b;
    s_dirty = true;
    return true;
}

void tab_video() {
    SDL_Window* w = aurora::window::get_sdl_window();
    int ww = 0, wh = 0;
    if (w != nullptr) SDL_GetWindowSizeInPixels(w, &ww, &wh);
    ImGui::Text("Window: %d x %d pixels", ww, wh);

    bool fs = aurora::window::get_fullscreen();
    if (ImGui::Checkbox("Fullscreen (F11)", &fs)) {
        aurora::window::set_fullscreen(fs);
        s_set.fullscreen = fs;
        s_dirty = true;
    }
    ImGui::TextUnformatted("Window size:");
    for (int n = 1; n <= 4; n++) {
        char b[32];
        snprintf(b, sizeof b, "%dx (%ux%d)", n, window_width_for(n), 480 * n);
        if (n > 1) ImGui::SameLine();
        if (ImGui::Button(b)) {
            apply_window_scale(n);
            s_set.window_scale = n;
            s_set.fullscreen = 0;
            s_dirty = true;
        }
    }

    ImGui::Separator();
    static const char* const k_res[] = {"Window size (sharpest)", "1x native (640x480)", "2x (1280x960)", "3x (1920x1440)",
                                        "4x (2560x1920)"};
    int res = s_set.fb_scale;
    if (res < 0 || res > 4) res = 0;
    if (ImGui::Combo("Internal resolution", &res, k_res, IM_ARRAYSIZE(k_res))) {
        s_set.fb_scale = res;
        aurora::window::set_frame_buffer_scale((float)res);
        s_dirty = true;
    }
    int am = aspect_mode();
    if (ImGui::Combo("Aspect ratio", &am, k_aspects, ASPECT_COUNT)) {
        s_set.aspect = am;
        s_dirty = true;
    }
    if (s_env_ratio != -1.0f) ImGui::TextDisabled("(SOA_ASPECT is set: it wins over this setting)");
    ImGui::TextDisabled("Wide: more 3D world at the sides; menus and text stay 4:3.\n"
                        "Black bars only if the window has another shape.");
    set_check("Wide: battle commands, party panels and minimap at the screen edges", &s_set.hud_edges);
    bool vs = s_set.vsync != 0;
    if (ImGui::Checkbox("VSync (off while fast mode runs)", &vs)) {
        s_set.vsync = vs;
        s_dirty = true;
    }
    static const int k_fps[] = {30, 60, 90, 120};
    static const char* const k_fps_s[] = {"30 (original)", "60", "90", "120"};
    int fi = 0;
    for (int i = 0; i < 4; i++)
        if (k_fps[i] == s_set.fps) fi = i;
    if (ImGui::Combo("Frame rate", &fi, k_fps_s, 4)) {
        s_set.fps = k_fps[fi];
        s_dirty = true;
    }
    const int hz = soa_escmenu_refresh_hz();
    if (getenv("SOA_FPS_MODE") != nullptr) ImGui::TextDisabled("(SOA_FPS_MODE is set: it wins over this setting)");
    ImGui::TextDisabled("Above 30: in-between pictures, smoother, not faster (the game runs at 30).\n"
                        "Off in fast mode.");
    if (hz > 0)
        ImGui::TextDisabled("Display: %d Hz%s", hz, s_set.vsync && s_set.fps > hz + 5 ? " (VSync on: at most that many pictures)" : "");

    ImGui::Separator();
    ImGui::TextUnformatted("Applied on the next launch:");
    static const int k_msaa[] = {1, 2, 4, 8};
    static const char* const k_msaa_s[] = {"Off", "2x", "4x", "8x"};
    int mi = 0;
    for (int i = 0; i < 4; i++)
        if (k_msaa[i] == (s_set.msaa ? s_set.msaa : 1)) mi = i;
    if (ImGui::Combo("Anti-aliasing (MSAA)", &mi, k_msaa_s, 4)) {
        s_set.msaa = k_msaa[mi];
        s_dirty = true;
    }
    static const int k_an[] = {1, 2, 4, 8, 16};
    static const char* const k_an_s[] = {"Off", "2x", "4x", "8x", "16x"};
    int ai = 4;
    for (int i = 0; i < 5; i++)
        if (k_an[i] == (s_set.aniso ? s_set.aniso : 16)) ai = i;
    if (ImGui::Combo("Anisotropic filtering", &ai, k_an_s, 5)) {
        s_set.aniso = k_an[ai];
        s_dirty = true;
    }

    ImGui::SeparatorText("HD textures");
    {
        std::lock_guard<std::mutex> lk(s_hd_mutex);
        if (s_hd_has_pick) {
            s_hd_has_pick = false;
            s_set.hd_dir = s_hd_picked;
            s_set.hd_on = 1;
            s_dirty = true;
            hd_apply();
        }
    }
    if (strcmp(s_hd_buf, s_set.hd_dir.c_str()) != 0 && !ImGui::IsAnyItemActive())
        snprintf(s_hd_buf, sizeof s_hd_buf, "%s", s_set.hd_dir.c_str());
    if (set_check("Use an HD texture pack", &s_set.hd_on)) hd_apply();
    if (ImGui::InputText("Folder", s_hd_buf, sizeof s_hd_buf, ImGuiInputTextFlags_EnterReturnsTrue)) {
        s_set.hd_dir = s_hd_buf;
        s_dirty = true;
        if (s_set.hd_on) hd_apply();
    }
    if (ImGui::Button("Browse...")) {
        SDL_ShowOpenFolderDialog(hd_folder_picked, nullptr, aurora::window::get_sdl_window(),
                                 s_set.hd_dir.empty() ? nullptr : s_set.hd_dir.c_str(), false);
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload")) {
        s_set.hd_dir = s_hd_buf;
        s_dirty = true;
        hd_apply();
    }
    ImGui::SameLine();
    if (s_hd_env != nullptr) ImGui::TextDisabled("SOA_HD_DIR wins: %d textures", s_hd_count);
    else if (!s_set.hd_on) ImGui::TextDisabled("off");
    else if (s_hd_count == 0) ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "no tex1_*.dds / .png files in that folder");
    else if (s_hd_count > 0) ImGui::Text("%d textures", s_hd_count);
    ImGui::TextDisabled("Dolphin packs work as they are: pick the folder holding the tex1_... files\n"
                        "(subfolders included), e.g. .../Load/Textures/GEA.");
    set_check("Dump the game's textures (next launch)", &s_set.hd_dump);
    if (s_set.hd_dump) ImGui::TextDisabled("-> %stexture_dumps", s_path.substr(0, s_path.rfind('/') + 1).c_str());

    ImGui::Separator();
    int ui = s_set.ui_scale;
    if (ImGui::SliderInt("Menu text size", &ui, 0, 300, ui == 0 ? "auto" : "%d%%")) {
        s_set.ui_scale = ui > 0 && ui < 75 ? 75 : ui;
        s_dirty = true;
    }
}

const char* const k_trk_modes[] = {"Off", "Counts", "Counts + what is missing"};
const char* const k_loot_modes[] = {"Off", "All", "Rare (seeds, Moonberry, treasures...)", "Equipment"};

void note(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

/* Esc > Speed: which game states hold the Space speed at x1 (soa_state_t, gamestate.h) */
struct HoldRow {
    const char* label;
    int Settings::*on;
    soa_state_t st[2];
};
const HoldRow k_holds[] = {
    {"Battle: choosing commands", &Settings::hold_btl_cmd, {SOA_ST_BATTLE_COMMAND, SOA_ST_COUNT}},
    {"Battle: end (victory, EXP / level-up screens)", &Settings::hold_btl_results, {SOA_ST_BATTLE_RESULTS, SOA_ST_COUNT}},
    {"Main menu (X)", &Settings::hold_menu, {SOA_ST_MENU_X, SOA_ST_COUNT}},
    {"Quick menu and map screen", &Settings::hold_qmenu, {SOA_ST_MENU_START, SOA_ST_COUNT}},
    {"Save screen", &Settings::hold_save, {SOA_ST_SAVE, SOA_ST_COUNT}},
    {"Shops", &Settings::hold_shop, {SOA_ST_SHOP, SOA_ST_COUNT}},
    {"Ship battle: choosing commands", &Settings::hold_sb_cmd, {SOA_ST_SHIPBATTLE_COMMAND, SOA_ST_COUNT}},
    {"Ship battle: end screens", &Settings::hold_sb_results, {SOA_ST_SHIPBATTLE_RESULTS, SOA_ST_COUNT}},
    {"Title screen and file select", &Settings::hold_title, {SOA_ST_TITLE, SOA_ST_FILE_LOAD}},
    {"Dialogue boxes", &Settings::hold_dialogue, {SOA_ST_EVENT_DIALOGUE, SOA_ST_COUNT}},
    {"Game over", &Settings::hold_gameover, {SOA_ST_GAMEOVER, SOA_ST_COUNT}},
};

bool speed_slider(const char* label, int* pct, float scale, float max = 16.0f, int step = 5) {
    float v = *pct / 100.0f;
    bool changed = false;
    ImGui::SetNextItemWidth(220 * scale);
    if (ImGui::SliderFloat(label, &v, 1.0f, max, "x%.2f")) {
        int p = (int)(v * 100.0f / step + 0.5f) * step; /* steps of x0.05 by default */
        if (p < 100) p = 100;
        if (p > (int)(max * 100.0f)) p = (int)(max * 100.0f);
        if (p != *pct) {
            *pct = p;
            s_dirty = changed = true;
        }
    }
    return changed;
}

const char* const k_audio_speed_modes[] = {"Speed up (pitch rises)", "Speed up, keep the pitch", "Only the BGM (effects and voices muted)",
                                           "Speed up, music at normal speed"};

void tab_game_speed(float scale) {
    int level = 0, held = 0;
    double now = soa_vi_speed_now(&level, &held);
    ImGui::Text("Now: x%g%s", now, held ? "  (held at x1 here)" : level == 0 ? "  (Space: off)" : "");
    ImGui::SeparatorText("Space cycles x1 -> first -> second -> x1");
    speed_slider("First##mid", &s_set.speed_mid, scale);
    speed_slider("Second##fast", &s_set.speed_fast, scale);
    note("Ctrl+click a slider to type a value (x2.5, x10 ...).  A first speed at x1 or above the second is skipped.");
    ImGui::SeparatorText("Sound while sped up");
    int am = s_set.audio_speed < 0 || s_set.audio_speed > 3 ? 1 : s_set.audio_speed;
    ImGui::SetNextItemWidth(320 * scale);
    if (ImGui::Combo("##audiospeed", &am, k_audio_speed_modes, 4)) {
        s_set.audio_speed = am;
        s_dirty = true;
        apply_speed();
    }
    if (now > 1.0)
        ImGui::Text("Sound plays at x%.2f%s", soa_audio_ratio_now(),
                    am == 2 ? "" : soa_audio_ratio_now() + 0.05 < now ? "  (the game's real speed: the PC is not keeping up)" : "");
    note(am == 0   ? "Everything follows the game: in sync, no waits, but higher pitched (x2 = one octave up)."
         : am == 1 ? "Everything follows the game at its normal pitch.  Good up to about x6; faster gets choppy."
         : am == 3 ? "Effects and voices follow the game at their normal pitch; the music keeps its normal tempo and pitch.  "
                     "The music sounds drier and more clipped the faster the game runs (its note envelopes still speed up)."
                   : "The music keeps its normal speed; sound effects and voices are muted while sped up, and battles no "
                     "longer wait for a muted effect to end.");
    ImGui::SeparatorText("Normal speed (x1) while");
    note("Screens where you pick things: a multiplier only makes the cursor race, nothing else goes faster.");
    for (const HoldRow& h : k_holds) {
        bool b = s_set.*h.on != 0;
        if (ImGui::Checkbox(h.label, &b)) {
            s_set.*h.on = b;
            s_dirty = true;
        }
    }
    if (ImGui::Button("All")) {
        for (const HoldRow& h : k_holds) s_set.*h.on = 1;
        s_dirty = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("None")) {
        for (const HoldRow& h : k_holds) s_set.*h.on = 0;
        s_dirty = true;
    }
}

void tab_gameplay_speed(float scale) {
    note("Only the player goes faster: everything else (people, camera, cutscenes) keeps its speed.  Works with or "
         "without Space.  x1 = the game unchanged.");
    bool ch = false;
    ImGui::SeparatorText("On foot");
    ch |= speed_slider("Walking and running##walk", &s_set.walk_speed, scale, 4.0f);
    /* whole steps: a climb step is fixed by the motion data, so a fraction alternates 1 / 2 steps a frame (judders) */
    ch |= speed_slider("Ladders, ropes and bars##climb", &s_set.climb_speed, scale, 4.0f, 100);
    ImGui::SeparatorText("World map");
    ch |= speed_slider("Ship##ship", &s_set.ship_speed, scale, 4.0f);
    note("Random battles are rolled per frame of movement, so moving faster also means fewer battles per distance.");
    if (ImGui::Button("Reset to x1")) {
        s_set.walk_speed = s_set.ship_speed = s_set.climb_speed = 100;
        s_dirty = ch = true;
    }
    if (ch) apply_speed();
}

void tab_speed(float scale) {
    auto sf = [](const char* name) {
        return s_force_sub != nullptr && strcmp(s_force_sub, name) == 0 ? ImGuiTabItemFlags_SetSelected : 0;
    };
    if (ImGui::BeginTabBar("speedtabs")) {
        if (ImGui::BeginTabItem("Game speed", nullptr, sf("Game speed"))) {
            tab_game_speed(scale);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Gameplay speed", nullptr, sf("Gameplay speed"))) {
            tab_gameplay_speed(scale);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
        s_force_sub = nullptr;
    }
}

/* The European version reads its text once, at boot or after a reset: a new choice needs the soft reset. */
void tab_language(bool* open) {
    static const char* const names[4] = {"English", "Deutsch", "Fran\xC3\xA7" "ais", "Espa\xC3\xB1" "ol"};
    static int pick = -1;
    if (pick < 0) pick = s_set.language < 0 || s_set.language > 3 ? 0 : s_set.language;
    for (int i = 0; i < 4; i++) ImGui::RadioButton(names[i], &pick, i);
    if (pick != s_set.language) {
        s_set.language = pick;
        s_dirty = true;
        soa_os_set_language(pick);
    }
    ImGui::Separator();
    note("The game reads its text when it starts: a new language takes effect after a reset to the title or at the next launch.  "
         "Progress since your last in-game save is lost by a reset.");
    if (ImGui::Button("Reset to title now")) {
        fprintf(stderr, "soa: language %d, reset from the esc menu\n", pick);
        soa_os_press_reset();
        *open = false;
    }
}

void tab_tracker() {
    note("The box in the top-left corner: hidden in battles, on the title screen and where there is nothing to show.");
    ImGui::Separator();
    int tm = s_set.tracker < 0 || s_set.tracker > 2 ? 1 : s_set.tracker;
    if (ImGui::Combo("Collectibles (F4)", &tm, k_trk_modes, 3)) {
        s_set.tracker = tm;
        s_dirty = true;
    }
    ImGui::BeginDisabled(s_set.tracker == 0);
    set_check("Chests", &s_set.trk_chest);
    ImGui::SameLine();
    set_check("Moonfish", &s_set.trk_moonfish);
    ImGui::SameLine();
    set_check("Chams", &s_set.trk_cham);
    ImGui::EndDisabled();
    note("Counted over the whole zone (Pirate Isle = the top of the isle + the hideout).");

    ImGui::Separator();
    int lm = s_set.loot < 0 || s_set.loot > 3 ? 1 : s_set.loot;
    if (ImGui::Combo("Enemy loot (F5)", &lm, k_loot_modes, 4)) {
        s_set.loot = lm;
        s_dirty = true;
    }
    ImGui::BeginDisabled(s_set.loot == 0);
    static const char* const k_unowned[] = {"Hidden", "Shown as ?\?\?", "?\?\? for equipment only, others named",
                                            "Shown by name (spoilers)"};
    int un = s_set.loot_unowned_mode < 0 || s_set.loot_unowned_mode > 3 ? 1 : s_set.loot_unowned_mode;
    if (ImGui::Combo("Items never owned", &un, k_unowned, 4)) {
        s_set.loot_unowned_mode = un;
        s_dirty = true;
    }
    set_check("Consumables", &s_set.loot_consumables);
    ImGui::SameLine();
    set_check("Colour legend in the box", &s_set.loot_legend);
    ImGui::TextUnformatted("Colours:");
    ImGui::SameLine();
    ImGui::TextColored(soa_tracker_loot_colour(SOA_LOOT_EQUIP), "Equipment");
    ImGui::SameLine();
    ImGui::TextColored(soa_tracker_loot_colour(SOA_LOOT_ITEM), "Consumable");
    ImGui::SameLine();
    ImGui::TextColored(soa_tracker_loot_colour(SOA_LOOT_RARE), "Rare");
    ImGui::SameLine();
    ImGui::TextDisabled("(a rare consumable is Rare)");
    ImGui::EndDisabled();
    note("What the zone's random battles drop (no bosses), the enemy and its drop %. On the world map: the sky region "
         "the ship is in. The left column is ticked once you have owned the item (in the bag or worn); that list is "
         "shared by every save.");
    ImGui::Text("Items ticked as owned: %d", soa_tracker_seen_n());
    ImGui::SameLine();
    if (s_forget_confirm) {
        if (ImGui::Button("Really forget them?")) {
            soa_tracker_forget_seen();
            s_forget_confirm = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("No")) s_forget_confirm = false;
    } else if (ImGui::Button("Untick all")) {
        s_forget_confirm = true;
    }

    ImGui::Separator();
    static const char* const k_disc[] = {"Off", "Counts", "Counts + the ones available and missing"};
    int dm = s_set.disc < 0 || s_set.disc > 2 ? 2 : s_set.disc;
    if (ImGui::Combo("Discoveries (world map)", &dm, k_disc, 3)) {
        s_set.disc = dm;
        s_dirty = true;
    }
    bool cmp = s_set.disc_range > 0;
    if (ImGui::Checkbox("Compass ?\? towards discoveries", &cmp)) {
        s_set.disc_range = cmp ? 3000 : 0;
        s_dirty = true;
    }
    if (s_set.disc_range > 0) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
        if (ImGui::SliderInt("from", &s_set.disc_range, 500, 8000, "%d units")) s_dirty = true;
    }
    note("Found discoveries are counted from the game's flags. \"Available\" follows the story (where the ship can go): "
         "red = late after the next story step (finding it late pays less, and the Guild gives it to Domingo), "
         "orange = 2 steps, yellow = 3, grey = already late. "
         "The compass ?\? points at the nearest discovery not found yet (a world-map tile is 2400 units); the arrow "
         "means go up / down.");

    ImGui::Separator();
    if (ImGui::Button("Hide everything")) {
        s_set.tracker = 0;
        s_set.loot = 0;
        s_set.disc = 0;
        s_set.disc_range = 0;
        s_dirty = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Show everything")) {
        s_set.tracker = 2;
        s_set.trk_chest = s_set.trk_moonfish = s_set.trk_cham = 1;
        s_set.loot = 1;
        s_set.disc = 2;
        if (s_set.disc_range <= 0) s_set.disc_range = 3000;
        s_dirty = true;
    }
}

bool edit_int(const char* label, int* v, int lo, int hi) {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    bool ch = ImGui::InputInt(label, v, 1, 10);
    if (*v < lo) *v = lo;
    if (*v > hi) *v = hi;
    return ch;
}

void cant_edit_note() {
    char st[128];
    soa_state_overlay_text(st, sizeof st);
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                       "Editing works while walking in the field or sailing the world map.\nNow: %s", st);
}

void tab_party() {
    bool can = soa_em_can_edit() != 0;
    if (!soa_em_party_valid()) {
        ImGui::TextUnformatted("No game loaded yet.");
        return;
    }
    if (!can) cant_edit_note();
    ImGui::BeginDisabled(!can);
    if (ImGui::Button("Heal party (HP + MP)")) soa_em_heal_all();
    ImGui::SameLine();
    int gold = soa_em_gold_get();
    if (s_gold_edit < 0) s_gold_edit = gold;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    ImGui::InputInt("##gold", &s_gold_edit, 1000, 10000);
    if (s_gold_edit < 0) s_gold_edit = 0;
    if (s_gold_edit > 99999999) s_gold_edit = 99999999;
    ImGui::SameLine();
    if (ImGui::Button("Set gold")) {
        soa_em_gold_set(s_gold_edit);
        s_gold_edit = -1;
    }
    ImGui::SameLine();
    ImGui::Text("(now %d)", gold);

    /* EXP like a won battle, for the current party only */
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    ImGui::InputInt("EXP##give", &s_give_exp, 100, 1000);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    ImGui::InputInt("Magic EXP##give", &s_give_mexp, 10, 100);
    if (s_give_exp < 0) s_give_exp = 0;
    if (s_give_exp > 9999999) s_give_exp = 9999999;
    if (s_give_mexp < 0) s_give_mexp = 0;
    if (s_give_mexp > 9999) s_give_mexp = 9999;
    ImGui::SameLine();
    ImGui::BeginDisabled(s_give_exp == 0 && s_give_mexp == 0);
    if (ImGui::Button("Give to current party")) soa_em_give_exp(s_give_exp, s_give_mexp, s_give_log, sizeof s_give_log);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Like a won battle, for the members in the party (not the benched ones): each gets the EXP\n"
                          "(level-ups roll stats as usual); for each member's weapon colour, everyone gets the magic EXP\n"
                          "in that colour and its wielder gets it twice (magic levels and spells as usual).");
    if (s_give_log[0]) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.6f, 1.0f, 0.6f, 1.0f));
        ImGui::TextWrapped("%s", s_give_log);
        ImGui::PopStyleColor();
    }
    ImGui::Separator();

    for (int i = 0; i < 6; i++) {
        SoaChara cur;
        soa_em_chara_get(i, &cur);
        if (cur.level == 0) continue; /* never joined */
        char head[96];
        snprintf(head, sizeof head, "%s   Lv %d   HP %d/%d   MP %d/%d%s###chara%d", k_chara_names[i], cur.level, cur.hp,
                 cur.hpmax, cur.mp, cur.mpmax, soa_em_in_party(i) ? "   (in party)" : "", i);
        if (s_force_open == i) ImGui::SetNextItemOpen(true);
        if (!ImGui::CollapsingHeader(head)) continue;
        ImGui::PushID(i);
        if (!s_edit_dirty[i]) s_edit[i] = cur;
        if (s_level_target[i] <= cur.level) s_level_target[i] = cur.level + 1 > 99 ? 99 : cur.level + 1;
        SoaChara& e = s_edit[i];

        ImGui::Text("EXP %d", cur.exp);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
        ImGui::InputInt("##lv", &s_level_target[i], 1, 10);
        if (s_level_target[i] < 1) s_level_target[i] = 1;
        if (s_level_target[i] > 99) s_level_target[i] = 99;
        ImGui::SameLine();
        if (ImGui::Button("Level up to")) soa_em_level_to(i, s_level_target[i]);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Gives the EXP for that level: the game rolls the stat / HP / MP gains as usual.");

        bool ch = false;
        bool cols = ImGui::BeginTable("##cols", 2, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit);
        if (cols) ImGui::TableNextColumn();
        ch |= edit_int("HP", &e.hp, 0, 9999);
        ImGui::SameLine();
        ch |= edit_int("Max HP", &e.hpmax, 1, 9999);
        ch |= edit_int("MP", &e.mp, 0, 99);
        ImGui::SameLine();
        ch |= edit_int("Max MP", &e.mpmax, 0, 99);
        for (int k = 0; k < 5; k++) {
            if (k & 1) ImGui::SameLine();
            ch |= edit_int(k_stat_names[k], &e.stat[k], 0, 999);
        }
        if (cols) {
            /* right column: the six magic colours, level / EXP to the next level / a box to add magic EXP */
            static const char* const k_colours[6] = {"Green", "Red", "Purple", "Blue", "Yellow", "Silver"};
            static const ImVec4 k_colour_rgb[6] = {{0.45f, 0.9f, 0.45f, 1}, {1.0f, 0.45f, 0.4f, 1}, {0.8f, 0.5f, 1.0f, 1},
                                                   {0.45f, 0.7f, 1.0f, 1},  {1.0f, 0.9f, 0.35f, 1}, {0.85f, 0.85f, 0.9f, 1}};
            int lv[6], mexp[6], next[6];
            soa_em_magic_get(i, lv, mexp, next);
            ImGui::TableNextColumn();
            for (int c = 0; c < 6; c++) {
                ImGui::PushID(100 + c);
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(k_colour_rgb[c], "%-6s", k_colours[c]);
                const float em = ImGui::GetFontSize();
                ImGui::SameLine(em * 5);
                ImGui::Text("Lv %d", lv[c]);
                ImGui::SameLine(em * 8);
                if (next[c] < 0)
                    ImGui::TextUnformatted("MAX");
                else
                    ImGui::Text("Next %d", next[c]);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Magic EXP %d", mexp[c]);
                ImGui::SameLine(em * 14);
                ImGui::BeginDisabled(next[c] < 0);
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4);
                ImGui::InputInt("##madd", &s_magic_add[i][c], 0, 0);
                if (s_magic_add[i][c] < 0) s_magic_add[i][c] = 0;
                if (s_magic_add[i][c] > 9999) s_magic_add[i][c] = 9999;
                ImGui::SameLine();
                if (ImGui::Button("+") && s_magic_add[i][c] > 0) {
                    soa_em_magic_add(i, c, s_magic_add[i][c]);
                    s_magic_add[i][c] = 0;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add that much %s magic EXP (levels and spells as usual)", k_colours[c]);
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (ch) s_edit_dirty[i] = true;
        ImGui::BeginDisabled(!s_edit_dirty[i]);
        if (ImGui::Button("Apply")) {
            soa_em_chara_set(i, &e);
            s_edit_dirty[i] = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Revert")) s_edit_dirty[i] = false;
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::EndDisabled();
}

bool name_matches(const char* name, const char* filter) {
    if (filter[0] == 0) return true;
    for (const char* p = name; *p; p++) {
        size_t k = 0;
        while (filter[k] && p[k] && SDL_tolower((unsigned char)p[k]) == SDL_tolower((unsigned char)filter[k])) k++;
        if (filter[k] == 0) return true;
    }
    return false;
}

void tab_inventory() {
    bool can = soa_em_can_edit() != 0;
    if (!soa_em_party_valid()) {
        ImGui::TextUnformatted("No game loaded yet.");
        return;
    }
    if (!can) cant_edit_note();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    ImGui::Combo("##cat", &s_cat, k_cat_names, 8);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    ImGui::InputTextWithHint("##filter", "search", s_filter, sizeof s_filter);
    ImGui::SameLine();
    ImGui::Checkbox("Owned only", &s_owned_only);
    if (s_cat == 4)
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Key items drive the story: adding or removing one can break an event.");

    ImGui::BeginDisabled(!can);
    if (ImGui::BeginTable("inv", 2, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH,
                          ImVec2(0, 0))) {
        ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Count", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 8);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        int first = soa_em_cat_first(s_cat), n = soa_em_cat_count(s_cat);
        for (int id = first; id < first + n; id++) {
            char name[24];
            snprintf(name, sizeof name, "%s", soa_em_item_name(id));
            if (name[0] == 0 || !name_matches(name, s_filter)) continue;
            int cnt = soa_em_item_count(s_cat, id);
            if (s_owned_only && cnt == 0) continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (cnt == 0) ImGui::TextDisabled("%s", name);
            else ImGui::TextUnformatted(name);
            ImGui::TableNextColumn();
            ImGui::PushID(id);
            int v = cnt;
            ImGui::SetNextItemWidth(-1);
            if (ImGui::InputInt("##n", &v, 1, 10)) {
                if (v < 0) v = 0;
                if (v > 99) v = 99;
                if (v != cnt) soa_em_item_set(s_cat, id, v);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndDisabled();
}

void draw_menu() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::GetBackgroundDrawList()->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                                                  IM_COL32(0, 0, 0, 110));
    float scale = s_set.ui_scale > 0 ? s_set.ui_scale / 100.0f : vp->Size.y / 600.0f;
    if (scale < 1.0f) scale = 1.0f;
    if (scale > 3.0f) scale = 3.0f;
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    float mw = 560 * scale, mh = 480 * scale;
    if (mw > vp->Size.x - 16) mw = vp->Size.x - 16;
    if (mh > vp->Size.y - 16) mh = vp->Size.y - 16;
    ImGui::SetNextWindowSize(ImVec2(mw, mh), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.94f);
    bool open = true;
    if (ImGui::Begin("Skies of Arcadia Legends - Menu (Esc)", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoResize)) {
        ImGui::SetWindowFontScale(scale);
        auto tf = [](const char* name) {
            return s_force_tab != nullptr && strcmp(s_force_tab, name) == 0 ? ImGuiTabItemFlags_SetSelected : 0;
        };
        if (ImGui::BeginTabBar("tabs")) {
            if (ImGui::BeginTabItem("Sound", nullptr, tf("Sound"))) {
                tab_sound();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Video", nullptr, tf("Video"))) {
                tab_video();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Speed", nullptr, tf("Speed"))) {
                tab_speed(scale);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Party", nullptr, tf("Party"))) {
                tab_party();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Inventory", nullptr, tf("Inventory"))) {
                tab_inventory();
                ImGui::EndTabItem();
            }
            if (soa_trk_zone_n > 0 && ImGui::BeginTabItem("Tracker", nullptr, tf("Tracker"))) {
                tab_tracker();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("QoL", nullptr, tf("QoL"))) {
                soa_qol_tab();
                ImGui::EndTabItem();
            }
            if (SOA_VERSION_EU && ImGui::BeginTabItem("Language", nullptr, tf("Language"))) {
                tab_language(&open);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Quit", nullptr, tf("Quit"))) {
                ImGui::TextUnformatted("Progress since your last in-game save is lost.");
                if (ImGui::Button("Resume")) open = false;
                ImGui::SameLine();
                if (ImGui::Button("Reset to title")) { /* the console's reset button: the game's own soft reset */
                    fprintf(stderr, "soa: reset from the esc menu\n");
                    soa_os_press_reset();
                    open = false;
                }
                ImGui::SameLine();
                if (ImGui::Button("Quit game")) s_quit_confirm = true;
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
            s_force_tab = nullptr;
        }
    }
    ImGui::End();
    if (!open) set_open(false);
    if (s_quit_confirm) {
        if (s_dirty) settings_save();
        fprintf(stderr, "soa: quit from the esc menu\n");
        soa_audio_shutdown();
        aurora_shutdown();
        exit(0);
    }
}

} // namespace

extern "C" {

int soa_escmenu_open(void) { return s_open; }

/* vi_frame.c, per key-down / pad-button-down.  Returns 1 when the menu took the event (the hotkeys then skip it). */
int soa_escmenu_event(const SDL_Event* ev) {
    if (ev->type == SDL_EVENT_KEY_DOWN && !ev->key.repeat) {
        if (ev->key.scancode == SDL_SCANCODE_ESCAPE) {
            set_open(!s_open);
            return 1;
        }
        if (ev->key.scancode == SDL_SCANCODE_F4 && soa_trk_zone_n > 0) { /* collectible tracker: off -> counts -> + missing list */
            s_set.tracker = (s_set.tracker + 1) % 3;
            s_dirty = true;
            if (!s_open) settings_save();
            fprintf(stderr, "soa: tracker mode %d\n", s_set.tracker);
            return 1;
        }
        if (ev->key.scancode == SDL_SCANCODE_F5 && soa_trk_zone_n > 0) { /* enemy loot: off -> all -> rare -> equipment */
            s_set.loot = (s_set.loot + 1) % 4;
            s_dirty = true;
            if (!s_open) settings_save();
            fprintf(stderr, "soa: loot filter %d\n", s_set.loot);
            return 1;
        }
        if (ev->key.scancode == SDL_SCANCODE_F11) {
            bool fs = !aurora::window::get_fullscreen();
            aurora::window::set_fullscreen(fs);
            s_set.fullscreen = fs;
            s_dirty = true;
            if (!s_open) settings_save();
            return 1;
        }
    }
    if (ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && ev->gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
        set_open(!s_open);
        return 1;
    }
    return s_open && (ev->type == SDL_EVENT_KEY_DOWN || ev->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
}

const SoaTrkOpts* soa_escmenu_trk_opts(void) {
    static SoaTrkOpts o;
    settings_load();
    o.mode = s_set.tracker;
    o.chest = s_set.trk_chest;
    o.moonfish = s_set.trk_moonfish;
    o.cham = s_set.trk_cham;
    o.loot = s_set.loot;
    o.unowned = s_set.loot_unowned_mode;
    o.consumables = s_set.loot_consumables;
    o.legend = s_set.loot_legend;
    o.disc = s_set.disc;
    o.disc_range = s_set.disc_range;
    return &o;
}

void soa_escmenu_speed(double* mid, double* fast) {
    settings_load();
    *mid = s_set.speed_mid / 100.0;
    *fast = s_set.speed_fast / 100.0;
}

int soa_escmenu_speed_hold(int state) {
    settings_load();
    for (const HoldRow& h : k_holds)
        if ((h.st[0] == state || h.st[1] == state) && s_set.*h.on) return 1;
    return 0;
}

int soa_escmenu_vsync(void) {
    settings_load();
    return s_set.vsync != 0;
}

/* Esc > Video > Frame rate (vi_frame.c interp_pictures): 30 / 60 / 90 / 120 */
int soa_escmenu_fps(void) {
    settings_load();
    return s_set.fps;
}

/* the refresh rate of the display the window is on, 0 = unknown */
int soa_escmenu_refresh_hz(void) {
    SDL_Window* w = aurora::window::get_sdl_window();
    const SDL_DisplayMode* m = w != nullptr ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w)) : nullptr;
    return m != nullptr && m->refresh_rate > 0 ? (int)(m->refresh_rate + 0.5f) : 0;
}

/* main.c, before aurora_initialize: the start-up settings.  An environment variable still wins. */
void soa_escmenu_config(AuroraConfig* cfg) {
    settings_load();
    soa_os_set_language(s_set.language); /* the game asks for it before the first frame */
    parse_env_aspect();
    if (getenv("SOA_SCALE") == nullptr && s_set.window_scale >= 1 && s_set.window_scale <= 8) {
        cfg->windowWidth = window_width_for(s_set.window_scale);
        cfg->windowHeight = 480u * s_set.window_scale;
    }
    if (s_env_ratio > 0.0f) cfg->windowWidth = (uint32_t)std::lround(cfg->windowHeight * s_env_ratio) & ~1u; /* SOA_ASPECT */
    if (getenv("SOA_MSAA") == nullptr && s_set.msaa > 0) cfg->msaa = (uint32_t)s_set.msaa;
    if (getenv("SOA_ANISO") == nullptr && s_set.aniso > 0) cfg->maxTextureAnisotropy = (uint16_t)s_set.aniso;
    if (s_set.fullscreen) cfg->startFullscreen = true;
    const char* dump = getenv("SOA_TEX_DUMP"); /* 1/0 over the saved setting */
    cfg->allowTextureDumps = dump != nullptr ? dump[0] == '1' : s_set.hd_dump != 0;
}

/* vi_frame.c, inside the ImGui frame, every presented frame */
void soa_escmenu_draw(void) {
    if (!s_applied_runtime) { /* first frame: the window and the GPU exist */
        s_applied_runtime = true;
        settings_load();
        apply_volumes();
        apply_speed();
        if (s_set.fb_scale > 0) aurora::window::set_frame_buffer_scale((float)s_set.fb_scale);
        s_hd_env = getenv("SOA_HD_DIR");
        if (s_set.hd_on || s_hd_env != nullptr) hd_apply();
    }
    apply_aspect();
    { /* headless test hook */
        static int at = -2;
        if (at == -2) {
            const char* e = getenv("SOA_ESCMENU_AT");
            at = e ? atoi(e) : -1;
        }
        if (at >= 0 && soa_pad_frame() >= (unsigned)at) {
            at = -1;
            s_force_tab = getenv("SOA_ESCMENU_TAB");
            s_force_sub = getenv("SOA_ESCMENU_SUB");
            if (const char* c = getenv("SOA_ESCMENU_CAT")) s_cat = atoi(c) & 7;
            if (const char* c = getenv("SOA_ESCMENU_OPEN")) s_force_open = atoi(c);
            set_open(true);
            if (const char* t = getenv("SOA_ESCMENU_TEST")) run_test(t);
        }
        static int reset_at = -2; /* SOA_RESET_AT=<pad frame>: the Quit tab's "Reset to title" at that frame */
        if (reset_at == -2) {
            const char* e = getenv("SOA_RESET_AT");
            reset_at = e ? atoi(e) : -1;
        }
        if (reset_at >= 0 && soa_pad_frame() >= (unsigned)reset_at) {
            reset_at = -1;
            fprintf(stderr, "soa: reset from SOA_RESET_AT\n");
            soa_os_press_reset();
        }
    }
    if (s_open) draw_menu();
}
}
