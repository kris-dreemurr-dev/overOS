#!/usr/bin/env python3
# cmp.py a.ppm b.ppm [diff.png] — сколько пикселей двух кадров расходится.
# Для сверки GPU-пути движка (GPUREF=1, эталонная модель) с процессорным.
import sys
from PIL import Image, ImageChops

a = Image.open(sys.argv[1]).convert('RGB')
b = Image.open(sys.argv[2]).convert('RGB')
if a.size != b.size:
    sys.exit(f'размеры разные: {a.size} и {b.size}')
d = ImageChops.difference(a, b)
w, h = a.size
px = d.load()
tot = w * h
over8 = over32 = 0
s = 0
for y in range(h):
    for x in range(w):
        m = max(px[x, y])
        s += m
        if m > 8: over8 += 1
        if m > 32: over32 += 1
print(f'{w}x{h}: отличаются больше чем на 8 — {100*over8/tot:.2f}%, больше чем на 32 — {100*over32/tot:.2f}%, '
      f'средняя разница {s/tot:.2f}')
if len(sys.argv) > 3:
    d.point(lambda v: min(255, v * 4)).save(sys.argv[3])
