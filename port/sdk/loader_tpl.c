/* TPL texture-palette files to host order (port/notes/port_loaders.md, `.tpl`).
 *
 * Reached through port/include/hooks/tpl_load.h (identity on the GameCube) at the top of the binder (memdrvTplBind), before its magic
 * check.  Layout (Dolphin SDK TPL, all big-endian on disc):
 *   file  0x00 u32 magic 0x0020AF30, 0x04 u32 count, 0x08 u32 descOff (file-relative)
 *   desc  count x {u32 imgOff; u32 palOff}                     (0 = none)
 *   img   0x00 u16 height, 0x02 u16 width, 0x04..0x1F u32 x7 (format, dataOff, wrapS,
 *         wrapT, minFilter, magFilter, f32 lodBias), 0x20..0x23 bytes (edgeLod, minLod,
 *         maxLod, unpacked -- the binder's "bound" flag)
 *   pal   0x00 u16 numEntries, 0x02 u8 unpacked ("bound"), 0x03 pad, 0x04 u32 format,
 *         0x08 u32 dataOff
 * The pixel and palette data stay big-endian: they are GC texture formats, and the only
 * consumer (memdrvWriteStep) copies them as-is into the memory-card file.
 *
 * The 32-bit offset slots stay 32 bits (the binder turns them into NJPTR handles,
 * port/include/hooks/nj_ptr.h).  A file whose magic is not the big-endian TPL magic is left alone:
 * the binder then panics exactly as on the GameCube.  Not idempotent by itself; the magic
 * check makes a second call a no-op (a converted file reads 0x0020AF30). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TPL_MAGIC 0x0020AF30u

static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
static void sw16(uint8_t* p) { uint16_t v; memcpy(&v, p, 2); v = __builtin_bswap16(v); memcpy(p, &v, 2); }
static void sw32(uint8_t* p) { wr32(p, __builtin_bswap32(rd32(p))); }

/* image/palette headers shared by two descriptors are swapped once */
static int seen(uint32_t* list, uint32_t n, uint32_t off) {
    uint32_t k;
    for (k = 0; k < n; k++)
        if (list[k] == off) return 1;
    return 0;
}

void soa_tpl_to_host(void* tpl) {
    uint8_t* b = (uint8_t*)tpl;
    uint32_t count, desc, i, o;
    uint32_t done[64];
    uint32_t ndone = 0;

    if (b == NULL || rd32(b) != __builtin_bswap32(TPL_MAGIC)) return;
    for (o = 0; o < 0xC; o += 4) sw32(b + o);
    count = rd32(b + 4);
    desc = rd32(b + 8);
    for (i = 0; i < count; i++) {
        uint8_t* d = b + desc + i * 8;
        uint32_t img, pal;
        sw32(d);
        sw32(d + 4);
        img = rd32(d);
        pal = rd32(d + 4);
        if (img != 0 && !seen(done, ndone, img)) {
            sw16(b + img);
            sw16(b + img + 2);
            for (o = 4; o < 0x20; o += 4) sw32(b + img + o);
            if (ndone < 64) done[ndone++] = img;
        }
        if (pal != 0 && !seen(done, ndone, pal)) {
            sw16(b + pal);
            sw32(b + pal + 4);
            sw32(b + pal + 8);
            if (ndone < 64) done[ndone++] = pal;
        }
    }
}
