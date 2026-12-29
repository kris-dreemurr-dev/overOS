#!/usr/bin/env python3
import subprocess, sys

obj_path = sys.argv[1]
table_name = sys.argv[2]
out_path = sys.argv[3]

out = subprocess.check_output(["nm", "--defined-only", "--extern-only", obj_path], text=True)
syms = []
for line in out.splitlines():
    parts = line.split()
    if len(parts) < 3:
        continue
    typ, name = parts[1], parts[2]
    if typ in ("T", "W") and not name.startswith("_") and not name.startswith("."):
        syms.append(name)

syms = sorted(set(syms))
with open(out_path, "w") as f:
    f.write("typedef struct { const char *name; void *ptr; } hl_sym_t;\n")
    for s in syms:
        f.write(f"extern void {s}(void);\n")
    f.write(f"const hl_sym_t {table_name}[] = {{\n")
    for s in syms:
        f.write(f'    {{ "{s}", (void *){s} }},\n')
    f.write("    { (const char *)0, (void *)0 }\n};\n")
print(f"Generated {len(syms)} exports for {table_name} -> {out_path}")
