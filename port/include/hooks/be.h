#ifndef HOOKS_BE_H
#define HOOKS_BE_H

/* the PC side of the patches (port/patches/): disc data is big-endian, the host is not. */

static inline float soa_bef32(float v) {
    unsigned int u;
    __builtin_memcpy(&u, &v, 4);
    u = __builtin_bswap32(u);
    __builtin_memcpy(&v, &u, 4);
    return v;
}

#define BE16(v) ((__typeof__(v))__builtin_bswap16((unsigned short)(v)))
#define BE32(v) ((__typeof__(v))__builtin_bswap32((unsigned int)(v)))
#define BEF32(v) soa_bef32(v)

#define LE32(x) (x)
#define LE16(x) (x)
#define BE_FIX16(lv) ((lv) = BE16(lv))
#define BE_FIX32(lv) ((lv) = BE32(lv))
#define ARGB_B(k) (3 - (k))
#define ARGB_FIELDS(a, r, g, b) u8 b, g, r, a

/* CNKCOL32: rotate the halves (the PC plist is a native s16 stream). */
#define CNKCOL32(v) ((__typeof__(v))((((unsigned int)(v)) >> 16) | (((unsigned int)(v)) << 16)))

/* CAPTURE_BIND: bind the screen capture from its own buffer (port/patches/src/game/model/mdl_tex_record.c.patch). */
void soa_capture_bind(unsigned int id);
#define CAPTURE_BIND(id) soa_capture_bind(id)
void soa_capture_scope_begin(unsigned int id);
void soa_capture_scope_end(void);
#define CAPTURE_SCOPE_BEGIN(id) soa_capture_scope_begin(id)
#define CAPTURE_SCOPE_END() soa_capture_scope_end()

/* LBL_ALT: the PC takes the host spelling (each label is its own object with host layout). */
#define LBL_ALT(gc, host) (host)

#endif
