/* PC shadow of include/metrowerks/stdarg.h (the mwcc/MSL one): clang's builtin varargs.
 * It is first on the port include path, so system headers reach it too:
 * glibc asks for just __gnuc_va_list with __need___va_list. */
#ifndef __GNUC_VA_LIST
#define __GNUC_VA_LIST
typedef __builtin_va_list __gnuc_va_list;
#endif

#if !defined(__need___va_list)
#ifndef SOA_PORT_STDARG_H
#define SOA_PORT_STDARG_H
#define METROWERKS_STDARG_H
typedef __builtin_va_list va_list;
#define va_start(ap, parm) __builtin_va_start(ap, parm)
#define va_end(ap) __builtin_va_end(ap)
#define va_arg(ap, type) __builtin_va_arg(ap, type)
#define va_copy(d, s) __builtin_va_copy(d, s)
#define __va_copy(d, s) __builtin_va_copy(d, s)
#endif
#endif
#undef __need___va_list
