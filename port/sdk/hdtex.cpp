/* HD texture packs: Esc > Video > HD textures picks a folder; Aurora's texture replacement
 * (aurora/lib/gfx/texture_replacement.cpp) loads it.  Dolphin's naming, so Dolphin packs work as they are:
 *   tex1_{w}x{h}[_m]_{texhash}[_{tluthash}]_{fmt}[_arb].dds|png, every subfolder, mips as <name>_mipN.ext
 * texhash = XXH64 of the base level as the game hands it to GX (the GVR pixels unchanged), tluthash = XXH64 of the
 * palette entries the texture uses.  The files are only registered here; each one is read (a small thumbnail first,
 * then the full size) on Aurora's worker threads when the game first binds that texture.
 * Dumping (every texture the game binds -> one .dds per texture in <Aurora cache dir>/texture_dumps, under the same names) is an
 * AuroraConfig flag, so it takes effect on the next launch (soa_escmenu_config). */
#include <dolphin/gx.h>

#include <aurora/texture.hpp>

#include <cstdio>
#include <string>

namespace {
aurora::texture::ReplacementGroup s_group;
std::string s_dir;
}

extern "C" {
/* unload, then load every replacement under dir (NULL or "" = none); returns how many were registered */
int soa_hdtex_load(const char* dir) {
    aurora::texture::unregister_replacements(s_group);
    s_group.registrations.clear();
    s_dir = dir != nullptr ? dir : "";
    if (s_dir.empty()) {
        fprintf(stderr, "soa: HD textures off\n");
        return 0;
    }
    s_group = aurora::texture::load_replacement_directory(s_dir);
    fprintf(stderr, "soa: HD textures: %zu from %s\n", s_group.registrations.size(), s_dir.c_str());
    return (int)s_group.registrations.size();
}

}
