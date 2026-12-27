#!/usr/bin/env python3
"""port/tools/wraproute.py: calls in bodies go to the hook; the definition, prototypes, comments, strings and addresses do not."""
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import wraproute  # noqa: E402

T = '''#include "a.h"
void f(int n);
/* calls f(1) */
void f(int n) {
    g(n);
}

/* a user */
void u(void) {
    f(1); // f(2)
    if (x) { f (3); }
    puts("f(4)");
    p = f;
    ff(5);
}
void v(void) { f(6); }
'''
out, n = wraproute.routed(T, ["f"])
assert n == {"f": 3}, n
assert out.count("__wrap_f(") + out.count("__wrap_f (") == 3 and out.count("__wrap_f;") == 1, out
assert "void f(int n) {" in out and "void f(int n);" in out and "p = f;" in out and "/* calls f(1) */" in out and '"f(4)"' in out, out
assert out.index("extern __typeof__(f) __wrap_f;") < out.index("void u(void)") and out.index("void f(int n) {") < out.index("extern __typeof__(f)"), out
assert wraproute.routed(T, ["nobody"])[1] == {"nobody": 0}
import tempfile  # noqa: E402
with tempfile.TemporaryDirectory() as d:        # every line of the real list still finds its calls
    rows = wraproute.gen(d)
    assert len(rows) == len(wraproute.routes()) and all(all(n.values()) for _, _, n in rows)
print("OK wraproute")
