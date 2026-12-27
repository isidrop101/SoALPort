/* Sprite banks to host shape (port/include/hooks/spr_load.h SPR_BANK_LOAD).
 *
 * A bank (HrsBin*.bin: the battle HUD's HrsBinCW / HrsBinPCWin through arqFetch) is
 * big-endian and all 32-bit words:
 *   u32 count; u32 offset[count];               payload = blob + 4 + 4 * count
 *   payload: SpriteUV {u32 page; f32 u0, v0, u1, v1} table (0x14 each), then per
 *   sprite a SpriteCell run {u32 uv; f32 x0, y0, x1, y1; u32 colours...} (0x34 each)
 *   followed by its 0x1C SprList entry {u32 uv; u32 cells (blob-relative); u32 count;
 *   f32 w, h, x, y} at payload + offset[i].
 * sprResLoadArq / sprBankBind then point entry.uv at the payload and relocate
 * entry.cells by the blob address, and every reader takes an entry as a SprList
 * (include/game/gfx/gfx_sprite_list.h), which holds two pointers: 0x28 bytes on the host, so the
 * GC entries cannot be read in place.  The converter returns a NEW blob: the old bytes
 * (uv table, cells and entries swapped to host order) with `count` host-shaped SprLists
 * appended, and offset[i] re-pointed at them.  The game's fix-up loop then works
 * unchanged: it stores the payload pointer at +0 (SprList.uv) and adds the blob address
 * to the u32 at +8 (the low half of SprList.cells, which holds the blob-relative offset;
 * the high half is 0 -- MEM1 is below 4 GB).  The old blob is freed.
 * Extents come from the data itself (entries, their cell runs, the highest uv index),
 * so the blob's allocation size is not needed. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void* memAlloc(int size);
void memFree(void* p);

typedef struct HostSprList {
    void* uv;
    void* cells;
    uint32_t count;
    float w, h, x, y;
} HostSprList;

static uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void sw32n(uint8_t* p, uint32_t nwords) {
    while (nwords--) {
        uint32_t v;
        memcpy(&v, p, 4);
        v = __builtin_bswap32(v);
        memcpy(p, &v, 4);
        p += 4;
    }
}
static float f32of(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }

static void* spr_conv(void* blob, int free_old) {
    uint8_t* b = blob;
    uint32_t n, i, base, end, uvmax = 0, k;
    uint8_t* nb;
    uint32_t hostoff;
    if (b == NULL) return blob;
    n = be32(b);
    if (n == 0 || n > 0x4000) {
        fprintf(stderr, "soa: sprite bank %p: count %u not big-endian? left alone\n", blob, n);
        return blob;
    }
    base = 4 + 4 * n;
    end = base;
    /* extents: entries (0x1C), their cell runs (count x 0x34), the uv table up to the highest index */
    for (i = 0; i < n; i++) {
        uint32_t eo = base + be32(b + 4 + 4 * i);
        uint32_t cells = be32(b + eo + 4), cnt = be32(b + eo + 8);
        if (eo + 0x1C > end) end = eo + 0x1C;
        if (cnt > 0x1000) {
            fprintf(stderr, "soa: sprite bank %p: entry %u count %u -- not a bank? left alone\n", blob, i, cnt);
            return blob;
        }
        if (cells + cnt * 0x34 > end) end = cells + cnt * 0x34;
        for (k = 0; k < cnt; k++) {
            uint32_t uv = be32(b + cells + k * 0x34);
            if (uv > uvmax) uvmax = uv;
        }
    }
    if (base + (uvmax + 1) * 0x14 > end) end = base + (uvmax + 1) * 0x14;
    end = (end + 7) & ~7u;
    nb = memAlloc((int)(end + n * sizeof(HostSprList) + 8));
    if (nb == NULL) {
        fprintf(stderr, "soa: sprite bank %p: no memory for the host copy\n", blob);
        return blob;
    }
    memcpy(nb, b, end);
    /* header + uv table: words */
    sw32n(nb, n + 1);
    sw32n(nb + base, (uvmax + 1) * 0x14 / 4);
    hostoff = end;
    for (i = 0; i < n; i++) {
        uint32_t eo = base + be32(b + 4 + 4 * i);
        uint32_t cells = be32(b + eo + 4), cnt = be32(b + eo + 8);
        HostSprList* h = (HostSprList*)(nb + hostoff + i * sizeof(HostSprList));
        /* the cell run: words (a run shared by two entries is swapped once: compare first) */
        if (be32(nb + cells) == be32(b + cells) || cnt == 0) {
            int same = 1;
            for (k = 0; k < cnt * 0x34 / 4; k++)
                if (memcmp(nb + cells + k * 4, b + cells + k * 4, 4) != 0) { same = 0; break; }
            if (same) sw32n(nb + cells, cnt * 0x34 / 4);
        }
        memset(h, 0, sizeof(*h));
        h->cells = (void*)(uintptr_t)cells; /* blob-relative: the game adds the blob address to the low half */
        h->count = cnt;
        h->w = f32of(be32(b + eo + 0x0C));
        h->h = f32of(be32(b + eo + 0x10));
        h->x = f32of(be32(b + eo + 0x14));
        h->y = f32of(be32(b + eo + 0x18));
        {
            uint32_t no = hostoff + i * (uint32_t)sizeof(HostSprList) - base;
            memcpy(nb + 4 + 4 * i, &no, 4);
        }
    }
    if (getenv("SOA_BTL_LOG"))
        fprintf(stderr, "soa: sprite bank %p: %u sprites, %u uv -> host copy %p\n", blob, n, uvmax + 1, (void*)nb);
    if (free_old) memFree(blob);
    return nb;
}

/* sprResLoadArq: the blob is its own allocation (arqFetch): freed once converted. */
void* soa_spr_bank_to_host(void* blob) { return spr_conv(blob, 1); }

/* sprBankBind: the blob is a slice of a .mll archive (mllEntryData + the archive owner frees
 * the whole): the converted host copy is a new allocation and the archive bytes stay. */
void* soa_spr_bank_to_host_keep(void* blob) { return spr_conv(blob, 0); }
