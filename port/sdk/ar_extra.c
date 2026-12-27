/* AI/AR/ARQ gaps the game's own streamer calls (MusyX's are AxioDL's). */
#include <dolphin/ai.h>
#include <dolphin/ar.h>
#include <dolphin/arq.h>

void AIInit(u8* stack) { (void)stack; }
u32 ARGetBaseAddress(void) { return 0x4000; }
u32 ARGetDMAStatus(void) { return 0; /* DMA completes synchronously on PC */ }
static u32 s_arq_chunk = 0x1000;
void ARQSetChunkSize(u32 size) { s_arq_chunk = (size + 31) & ~31u; }
u32 ARQGetChunkSize(void) { return s_arq_chunk; }
