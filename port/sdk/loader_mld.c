/* PC loader: the MLD container (".mld" and the MLD payloads of .mll / battle packs)
 * from its big-endian disc layout to host order, in place, BEFORE anything reads it.
 * Called by recBindGvrEntry (port/patches/src/game/model/mdl_tex_record.c.patch)
 * when it is asked for bank entry 0, which every MLD load route does first
 * (mldLoadFile, mldLoadFromMem, mldLoadFileRelocated, the incremental loader).
 * Layout: include/game/field/map/fld_map.h (MldImage / MldRec 0x68 / MldIdList / texture bank);
 * design: port/notes/port_loaders.md row 2.  Only the container is converted here:
 * the Ninja chunks the records point at (models / collision / motions) are the
 * chunk relocators' business (rows 5/6), and the GVR blobs of the texture bank keep
 * their pixels big-endian (Aurora decodes GC formats); their headers are read
 * through BE macros where the game parses them.
 *
 * NOT idempotent (swapping twice undoes it): the caller's "bank entry 0" rule keeps
 * it to one call per load.  Offsets stay image-relative here; mldImageRelocate
 * (src/game/model/mld_load.c) rebases them afterwards. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef uint8_t u8;

#define MLD_REC_SIZE 0x68
#define MLD_MAX_OFF (32u * 1024 * 1024) /* sanity bound: no MLD is near this */

static u32* W(u8* b, u32 off) { return (u32*)(b + off); }
static void swap1(u8* b, u32 off) { *W(b, off) = __builtin_bswap32(*W(b, off)); }
static void swapn(u8* b, u32 off, u32 n) {
    for (u32 i = 0; i < n; i++) swap1(b, off + i * 4);
}

/* offsets already converted in this image (lists can be shared between records) */
static u32 s_seen[8192];
static u32 s_nseen;
static int seen(u32 off) {
    for (u32 i = 0; i < s_nseen; i++)
        if (s_seen[i] == off) return 1;
    if (s_nseen < sizeof s_seen / sizeof s_seen[0]) s_seen[s_nseen++] = off;
    return 0;
}

/* a count-prefixed u32 list: MldIdList, and the models / collision / motions lists */
static void swap_list(u8* b, u32 off) {
    if (off == 0 || off >= MLD_MAX_OFF || seen(off)) return;
    swap1(b, off);
    u32 n = *W(b, off);
    if (n > 0x10000) {
        fprintf(stderr, "soa: mld %p: list at +0x%X has %u entries -- not converted\n", (void*)b, off, n);
        return;
    }
    swapn(b, off + 4, n);
}

/* the placement args list (rec +0x10, `FldArgs`: u32 count, 8 header words, then COMMAND records read by
 * fldActRunCmds) is swapped above as plain u32 words, but a command record is `{ s16 n; s16 tag; u32 v[n] }`: on the
 * little-endian host the two halfwords come out exchanged, and a `deformv` actor would never match its
 * radial/planar/uv/keyframe commands and run fldDeformDefault instead.  Rotate each record header by 16 bits; for the
 * `deformv` class the first payload word of commands 4 (uv mode) / 5, 6 (keyframe lists) is also an s16 pair
 * (FldDeformArg.flags/n).
 * Only `deformv` is converted: the `drop` / `scr` classes read the same record shape, but their payloads hold more s16
 * pairs (fldDropCmdSchedule's s16 list, the FsColHdr / FsAlphaHdr headers) that are not handled. */
static u32 s_seen_args[1024];
static u32 s_nseen_args;
static void fix_deform_args(u8* b, u32 r) {
    u32 off = *W(b, r + 0x10);
    if (off == 0 || off >= MLD_MAX_OFF || strncmp((const char*)b + r + 0x24, "deformv", 8) != 0) return;
    for (u32 i = 0; i < s_nseen_args; i++)
        if (s_seen_args[i] == off) return;
    if (s_nseen_args < sizeof s_seen_args / sizeof s_seen_args[0]) s_seen_args[s_nseen_args++] = off;
    u32 n = *W(b, off);
    if (n <= 8 || n > 0x10000) return;
    u32* e = W(b, off + 4);
    for (u32 i = 8; i < n;) {
        u32 w = e[i], cnt = w >> 16, tag = w & 0xFFFF;
        if (tag == 0 || i + 1 + cnt > n) break;
        e[i] = (w << 16) | (w >> 16);
        if ((tag == 4 || tag == 5 || tag == 6) && cnt >= 1) e[i + 1] = (e[i + 1] << 16) | (e[i + 1] >> 16);
        i += cnt + 1;
    }
}

/* rec +0x20: { entries offset; count } over 12-byte { name offset; u32; u32 } entries */
static void swap_texgroup(u8* b, u32 off) {
    if (off == 0 || off >= MLD_MAX_OFF || seen(off)) return;
    swapn(b, off, 2);
    u32 ents = *W(b, off), n = *W(b, off + 4);
    /* n == 0: the entries array is empty, so its offset coincides with whatever structure follows it (the next
     * record's first id list at the same offset); marking it seen would make swap_list skip that list. */
    if (ents == 0 || ents >= MLD_MAX_OFF || n == 0 || n > 0x10000 || seen(ents)) return;
    swapn(b, ents, n * 3);
}

void soa_mld_to_host(void* image) {
    u8* b = image;
    if (image == NULL) { /* a failed open (the dvd shadow has logged the path) -- nothing to convert */
        fprintf(stderr, "soa: mld: NULL image (the file open failed; see the preceding \"path not on the disc\" line)\n");
        return;
    }
    s_nseen = 0;
    s_nseen_args = 0;
    swapn(b, 0, 5); /* count, recs, metaOff, chunkOff, texBankOff (the NMLD magic is bytes) */
    u32 count = *W(b, 0), recs = *W(b, 4), bank = *W(b, 0x10);
    if (count > 0x10000 || recs >= MLD_MAX_OFF || bank >= MLD_MAX_OFF) {
        fprintf(stderr, "soa: mld %p: header count %u recs 0x%X bank 0x%X -- not an MLD?\n", image, count,
                recs, bank);
        return;
    }
    if (recs != 0) {
        for (u32 i = 0; i < count; i++) {
            u32 r = recs + i * MLD_REC_SIZE;
            swapn(b, r, 9);         /* id, objId, 6 list offsets, texGroup */
            swapn(b, r + 0x38, 12); /* work, unk3C, unk40, pos, rot, scale (name[0x14] is bytes) */
            for (u32 f = 0x08; f <= 0x1C; f += 4) swap_list(b, *W(b, r + f));
            swap_texgroup(b, *W(b, r + 0x20));
            fix_deform_args(b, r);
        }
    }
    if (bank != 0 && !seen(bank)) {
        swap1(b, bank);
        u32 n = *W(b, bank);
        if (n > 0x10000) {
            fprintf(stderr, "soa: mld %p: bank count %u -- not converted\n", image, n);
            return;
        }
        for (u32 i = 0; i < n; i++) swapn(b, bank + 4 + i * 0x2C + 0x20, 3); /* boundName, flags, size */
    }
}
