/* Force-included by port/tools/cmdlayout.py ONLY, after the port prelude.
 * The port's NJPTR(T) is a bare `unsigned int`, which hides the pointee T from clang's AST and layout dumps.  This keeps
 * the same 4-byte unsigned layout and writes T into the type text, `typeof ((unsigned int)(0 * sizeof(T *)))`, so the tool
 * can follow the slot (cmdlayout.slot_key reads it back). */
#include "../include/hooks/nj_ptr.h"
#include "../include/hooks/be.h"
#undef NJPTR
#define NJPTR(T) __typeof__((unsigned int)(0 * sizeof(T*)))
