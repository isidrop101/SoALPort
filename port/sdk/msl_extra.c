/* MSL's rand/srand for the game.  glibc's rand() returns 0..2^31-1;
 * the game scales rand() by 1/32767 (MSL RAND_MAX 0x7FFF) everywhere, so host
 * rand would give values far out of range.  Same LCG as
 * src/metrowerks/MSL_C/rand.c, same seed (1), so sequences match the GameCube.
 * port/include/prelude.h renames the game's rand/srand to these. */
#include <stdlib.h>
static unsigned int s_msl_next = 1;
static int s_host = -1; /* SOA_HOST_RAND set (to anything): glibc rand (A/B debugging only) */

int soa_rand(void) {
    if (s_host < 0) s_host = getenv("SOA_HOST_RAND") != NULL;
    if (s_host) return rand();
    s_msl_next = s_msl_next * 0x41C64E6Du + 0x3039u;
    return (int)((s_msl_next >> 16) & 0x7FFF);
}

void soa_srand(unsigned int seed) { s_msl_next = seed; }

/* Data of src/metrowerks that game code reads by name.  The PC build leaves src/metrowerks out, and data2c skips what a source
 * file owns, so without these they would be gen_stubs' zeros. */
unsigned int __float_nan[1] = {0x7FFFFFFFu};
unsigned char __upper_map[256];
__attribute__((constructor)) static void soa_upper_map_init(void) {
    int i;
    for (i = 0; i < 256; i++) __upper_map[i] = (unsigned char)((i >= 'a' && i <= 'z') ? i - 32 : i);
}
