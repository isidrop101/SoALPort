/* Force-included by the type scan of data2c.py only (CLANG_FLAGS).  That scan is compiled for a 32-bit target, where
 * NJPTR(T) as `T*` would read as a plain pointer: `ptr`, 8 bytes on the PC.  Here NJPTR(T) is a named 4-byte type
 * that the scan reads as `nptr`. */
#include "../include/hooks/nj_ptr.h"
#include "../include/hooks/be.h"
#undef NJPTR
typedef unsigned int d2c_njptr;
#define NJPTR(T) d2c_njptr
