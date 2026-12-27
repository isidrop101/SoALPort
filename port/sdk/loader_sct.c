/* PC loader: event/message scripts (".sct") from their big-endian disc layout to
 * host order, in place, BEFORE scptLoad parses them.  Reached through the
 * SCT_LOAD hook (port/include/hooks/sct_load.h)
 * at the top of scptLoad (src/game/script/scpt_flow.c).  Overview: port/notes/port_loaders.md row 7.
 *
 * Layout (decompressed file):
 *   +0x00  u16 year, month, day, ?, then u32 label count at +0x08
 *   +0x0C  count x { u32 offset (from the code start, low 2 bits flags); char name[16] }
 *   code   u32 tokens (opcodes, expression tokens, f32 literals, relative offsets)
 *          with INLINE TEXT BLOCKS: `00000009 <tag> <f32> 0000001D` (an op-9
 *          skip block, which PRINT/PRINTMES skip) followed by one or more
 *          NUL-terminated, 4-byte-padded strings.  The text stays bytes.
 *   pool   NUL-terminated asset names (and a few dialogue strings), byte-aligned,
 *          from the end of the code to EOF.  Operands reach them by byte offset.
 *          Stays bytes.
 *
 * Rule: every aligned word of the code region is swapped, except the strings of
 * the text blocks; the pool is left alone.  No per-opcode grammar is needed
 * because every non-string token is a 32-bit quantity (handlers read nothing
 * narrower from the stream).  The script carries a few little-endian words the
 * GC game itself swaps at run time (scptOpExec / scptGoto, `v > 0x10000` ->
 * stwbrx); those get the same VALUE here as on the GC, and the run-time swap
 * goes through SCPT_STWBRX (value semantics on PC).
 *
 * The rule holds for every .sct of the disc: no text is left outside a
 * block or the pool, and every label lies before the pool.
 *
 * NOT idempotent: one call per load (scptLoad reads the file once).
 * SOA_SCT_LOG=1 logs each file's regions. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef uint32_t u32;
typedef uint8_t u8;

static u32 rdbe(const u8* b, u32 o) {
    return ((u32)b[o] << 24) | ((u32)b[o + 1] << 16) | ((u32)b[o + 2] << 8) | b[o + 3];
}
static void swap1(u8* b, u32 o) {
    u8 t = b[o];
    b[o] = b[o + 3];
    b[o + 3] = t;
    t = b[o + 1];
    b[o + 1] = b[o + 2];
    b[o + 2] = t;
}

/* end (4-aligned, past the NUL padding) of a string at i, or 0.  America and Japan write Shift-JIS, two bytes from 0x81 on;
 * Europe one byte per character (0x85 = "...", 0xAB / 0xBB = the quotes around a name, 0xE9 = e acute), before anything. */
static u32 str_end(const u8* b, u32 i, u32 lim) {
    u32 j = i;
    if (j >= lim || b[j] == 0) return 0;
    while (j < lim && b[j] != 0) {
        u8 c = b[j];
#if SOA_VERSION_EU
        if (c >= 0x80) {
            j++;
            continue;
        }
#endif
        if ((c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC)) {
            if (j + 1 < lim && b[j + 1] >= 0x40 && b[j + 1] <= 0xFC && b[j + 1] != 0x7F) {
                j += 2;
                continue;
            }
            return 0;
        }
        if ((c >= 0x20 && c <= 0x7F) || (c >= 0xA1 && c <= 0xDF) || c == 0x0A || c == 0x0D || c == 0x09) {
            j++;
            continue;
        }
        return 0;
    }
    if (j >= lim) return 0;
    u32 e = (j + 4) & ~3u;
    if (e > lim) return 0;
    for (u32 k = j; k < e; k++)
        if (b[k] != 0) return 0;
    return e;
}

/* start of the trailing name pool: scan back over NUL / text bytes from EOF */
static u32 pool_start(const u8* b, u32 len, u32 cs) {
    u32 i = len;
    while (i > cs && (b[i - 1] == 0 || (b[i - 1] >= 0x20 && b[i - 1] <= 0xFC))) i--;
    return (i + 3) & ~3u;
}

void soa_sct_to_host(void* buf, unsigned len) {
    u8* b = buf;
    if (b == NULL || len < 0xC) return;
    u32 n = rdbe(b, 8);
    u32 cs = 0xC + n * 0x14;
    if (cs > len) {
        fprintf(stderr, "soa: sct: label count %u past EOF (%u), not converted\n", n, len);
        return;
    }
    swap1(b, 8);
    for (u32 i = 0; i < n; i++) swap1(b, 0xC + i * 0x14);
    u32 pool = pool_start(b, len, cs);
    u32 nblk = 0, nwords = 0;
    u32 w = cs;
    while (w + 4 <= pool && w + 4 <= len) {
        if (w + 16 <= pool && rdbe(b, w) == 9 && rdbe(b, w + 12) == 0x1D) {
            u32 s = w + 16, e = s, n2;
            while (e < pool && (n2 = str_end(b, e, pool)) != 0) e = n2;
            if (e > s) {
                swap1(b, w), swap1(b, w + 4), swap1(b, w + 8), swap1(b, w + 12);
                nwords += 4;
                nblk++;
                w = e;
                continue;
            }
        }
        swap1(b, w);
        nwords++;
        w += 4;
    }
    if (getenv("SOA_SCT_LOG"))
        fprintf(stderr, "soa: sct: %u labels, code 0x%x..0x%x (%u words, %u text blocks), pool %u bytes\n",
                n, cs, pool, nwords, nblk, len - pool);
}
