/* port/qol: the switches of the QoL tab; the interface is in qol.h.
 *
 * soa_qol.ini, next to soa_settings.ini, one `key = value` per line: `noenc = 1`.  Written at every change of a checkbox.
 * The environment wins over the file (the tab shows the switches greyed). */
#include "qol.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const SoaQolInfo k_info[SOA_QOL_COUNT] = {
    {"noenc", "No random encounters",
     "Random battles never start (field, dungeons, world map).  Story and scripted battles still happen."},
    {"encbtn", "Battle on B",
     "Press B while walking (field, dungeon, world map) to start a random battle from the area's own encounter table, "
     "where the game would allow one (not in towns, events or no-encounter zones).  Works with No random encounters on: "
     "fight only when you choose."},
    {"loot", "Loot booster",
     "Raises enemy drop chances: a flat bonus (+5 % turns 1 % into 6 %) and a multiplier (x2), both growing with every "
     "enemy beaten without its item dropping, back to the start when it drops.  Optionally every drop rolls on its own "
     "(several items per enemy) or the drops rotate.  Ship battles too.  A never-drop stays never."},
};

static int s_init, s_locked;
static int s_on[SOA_QOL_COUNT];

static int file_off(void) {
    const char* e = getenv("SOA_SETTINGS");
    return e != NULL && e[0] == '0';
}

static FILE* open_file(const char* name, const char* mode) {
    char path[1024];
    char* p = file_off() ? NULL : SDL_GetPrefPath(NULL, "Skies of Arcadia Legends"); /* = Aurora's userPath, as escmenu.cpp */
    if (p == NULL) return NULL;
    snprintf(path, sizeof path, "%s%s", p, name);
    SDL_free(p);
    return fopen(path, mode);
}

static void load_file(void) {
    char line[256], key[64];
    int val;
    FILE* f = open_file("soa_qol.ini", "r");
    if (f == NULL) return;
    while (fgets(line, sizeof line, f) != NULL) {
        if (line[0] == '#' || sscanf(line, " %63[a-z_] = %d", key, &val) != 2) continue;
        for (int i = 0; i < SOA_QOL_COUNT; i++)
            if (strcmp(key, k_info[i].key) == 0) s_on[i] = val != 0;
    }
    fclose(f);
}

static void save_file(void) {
    FILE* f;
    if (file_off()) return;
    if ((f = open_file("soa_qol.ini", "w")) == NULL) {
        fprintf(stderr, "soa: qol: cannot write soa_qol.ini\n");
        return;
    }
    fprintf(f, "# Skies of Arcadia Legends PC port: the switches of the Esc menu's QoL tab\n");
    for (int i = 0; i < SOA_QOL_COUNT; i++) fprintf(f, "%s = %d\n", k_info[i].key, s_on[i]);
    fclose(f);
}

static void load_env(void) {
    const char* e = getenv("SOA_QOL");
    if (e == NULL) return;
    s_locked = 1;
    for (int i = 0; i < SOA_QOL_COUNT; i++) {
        const char* p = strstr(e, k_info[i].key);
        size_t n = strlen(k_info[i].key);
        s_on[i] = p != NULL && (p == e || p[-1] == ',') && (p[n] == 0 || p[n] == ',');
    }
}

void soa_qol_init(void) {
    if (s_init) return;
    s_init = 1;
    load_file();
    load_env();
    fprintf(stderr, "soa: qol:");
    for (int i = 0; i < SOA_QOL_COUNT; i++)
        if (s_on[i]) fprintf(stderr, " %s", k_info[i].key);
    fprintf(stderr, "\n");
}

int soa_qol_on(soa_qol_id q) {
    if (!s_init) soa_qol_init();
    return s_on[q];
}

void soa_qol_set(soa_qol_id q, int on) {
    if (s_locked || s_on[q] == (on != 0)) return;
    s_on[q] = on != 0;
    fprintf(stderr, "soa: qol: %s %s\n", k_info[q].key, on ? "on" : "off");
    save_file();
}

int soa_qol_locked(void) { return s_locked; }

const SoaQolInfo* soa_qol_info(soa_qol_id q) { return &k_info[q]; }
