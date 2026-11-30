#!/usr/bin/env python3
"""Count the imports of a wasm module: a freestanding core has none."""
import sys

def leb(b, i):
    r = s = 0
    while True:
        c = b[i]; i += 1
        r |= (c & 0x7f) << s; s += 7
        if not c & 0x80:
            return r, i

b = open(sys.argv[1], "rb").read()
assert b[:4] == b"\0asm", "not wasm"
i, imports, exports = 8, [], 0
while i < len(b):
    sid = b[i]; i += 1
    size, i = leb(b, i)
    end = i + size
    if sid == 2:
        n, j = leb(b, i)
        for _ in range(n):
            ln, j = leb(b, j); mod = b[j:j+ln].decode(); j += ln
            ln, j = leb(b, j); nm = b[j:j+ln].decode(); j += ln
            kind = b[j]; j += 1
            if kind == 0: _, j = leb(b, j)
            elif kind == 1: j += 1; f = b[j]; j += 1; _, j = leb(b, j); (f & 1) and leb(b, j)
            elif kind == 2:
                f = b[j]; j += 1; _, j = leb(b, j)
                if f & 1: _, j = leb(b, j)
            elif kind == 3: j += 2
            imports.append(f"{mod}.{nm}")
    if sid == 7:
        exports, _ = leb(b, i)
    i = end
print(f"{sys.argv[1]}: {len(imports)} imports, {exports} exports")
for x in imports: print("  import", x)
sys.exit(1 if imports else 0)
