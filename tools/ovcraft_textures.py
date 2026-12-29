#!/usr/bin/env python3
"""Текстуры overCraft (16x16 PNG) в src/files/progs/overCraft/resources.

Рисуются кодом, а не руками: шум на хеше координат, у каждого блока свой узор.
Запуск: python3 tools/ovcraft_textures.py (нужен Pillow). Картинки можно и
перерисовать в любом редакторе — игра читает обычные PNG, размер — степень двойки.
Альфа-канал движок понимает сам: только 0 и 255 — «вырез» (дырки без смешивания),
промежуточные значения — полупрозрачная текстура (вода, стекло).
"""
import os
from PIL import Image

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                   "src/files/progs/overCraft/resources")
N = 16


def h(x, y, s):
    v = (x * 374761393 + y * 668265263 + s * 2246822519) & 0xFFFFFFFF
    v = ((v ^ (v >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((v ^ (v >> 16)) & 0xFFFF) / 65535.0


def shade(c, k):
    return tuple(max(0, min(255, int(ch * k))) for ch in c)


def noise_tex(base, var, seed, spots=None):
    img = Image.new("RGB", (N, N))
    for y in range(N):
        for x in range(N):
            k = 1.0 + (h(x, y, seed) - 0.5) * var
            c = shade(base, k)
            if spots and h(x, y, seed + 7) < spots[0]:
                c = shade(spots[1], 0.9 + h(x, y, seed + 9) * 0.2)
            img.putpixel((x, y), c)
    return img


def grass_side():
    img = noise_tex((134, 96, 67), 0.35, 3, (0.08, (150, 150, 150)))
    for x in range(N):
        depth = 3 + int(h(x, 0, 11) * 3)
        for y in range(depth):
            img.putpixel((x, y), shade((96, 160, 60), 0.85 + h(x, y, 12) * 0.3))
    return img


def log_side():
    img = Image.new("RGB", (N, N))
    for y in range(N):
        for x in range(N):
            stripe = 0.75 if (x + int(h(x // 3, y // 5, 4) * 2)) % 4 == 0 else 1.0
            img.putpixel((x, y), shade((112, 84, 50), stripe * (0.9 + h(x, y, 5) * 0.2)))
    return img


def log_top():
    img = Image.new("RGB", (N, N))
    for y in range(N):
        for x in range(N):
            d = max(abs(x - 7.5), abs(y - 7.5))
            if d > 6.5:
                c = shade((112, 84, 50), 0.8 + h(x, y, 6) * 0.2)
            else:
                ring = 0.85 if int(d) % 2 == 0 else 1.0
                c = shade((176, 142, 92), ring * (0.92 + h(x, y, 7) * 0.12))
            img.putpixel((x, y), c)
    return img


def planks():
    img = Image.new("RGB", (N, N))
    for y in range(N):
        for x in range(N):
            seam = (y % 4 == 3) or (x == (0 if (y // 4) % 2 == 0 else 8))
            k = 0.7 if seam else 0.9 + h(x // 4, y, 8) * 0.2
            img.putpixel((x, y), shade((168, 130, 80), k))
    return img


def cobble():
    img = Image.new("RGB", (N, N))
    for y in range(N):
        for x in range(N):
            cx, cy = (x + (y // 4) % 2 * 2) // 4, y // 4
            edge = (x + (y // 4) % 2 * 2) % 4 == 0 or y % 4 == 0
            k = 0.55 if edge else 0.8 + h(cx, cy, 9) * 0.35
            img.putpixel((x, y), shade((128, 128, 128), k))
    return img


def brick():
    img = Image.new("RGB", (N, N))
    for y in range(N):
        for x in range(N):
            off = 4 if (y // 4) % 2 else 0
            mortar = y % 4 == 3 or (x + off) % 8 == 7
            c = (190, 186, 178) if mortar else shade((150, 62, 46), 0.88 + h(x, y, 10) * 0.24)
            img.putpixel((x, y), c)
    return img


def glass():
    # Альфа: рамка непрозрачна, блик полупрозрачный, середина почти прозрачна
    img = Image.new("RGBA", (N, N))
    for y in range(N):
        for x in range(N):
            if x in (0, N - 1) or y in (0, N - 1):
                c = (210, 232, 240, 255)
            elif x == y + 3 or x == y + 4:
                c = (235, 246, 252, 150)
            else:
                c = (170, 210, 228, 36)
            img.putpixel((x, y), c)
    return img


def water():
    img = noise_tex((52, 92, 200), 0.18, 16).convert("RGBA")
    img.putalpha(168)                    # ~65 %: дно видно, цвет воды остаётся
    return img


def leaves():
    img = Image.new("RGB", (N, N))
    for y in range(N):
        for x in range(N):
            v = h(x, y, 13)
            c = shade((58, 120, 40), 0.55 + v * 0.7) if v > 0.18 else (36, 70, 26)
            img.putpixel((x, y), c)
    return img


TEX = {
    "grass_top": lambda: noise_tex((96, 160, 60), 0.35, 1),
    "grass_side": grass_side,
    "dirt": lambda: noise_tex((134, 96, 67), 0.35, 2, (0.06, (150, 150, 150))),
    "stone": lambda: noise_tex((125, 125, 125), 0.28, 14, (0.05, (100, 100, 100))),
    "cobble": cobble,
    "sand": lambda: noise_tex((219, 207, 160), 0.16, 15),
    "log_side": log_side,
    "log_top": log_top,
    "leaves": leaves,
    "planks": planks,
    "water": water,
    "bedrock": lambda: noise_tex((70, 70, 70), 0.9, 17),
    "snow": lambda: noise_tex((240, 246, 250), 0.06, 18),
    "glass": glass,
    "brick": brick,
}

# --------------------------------------------------------------------------
# Развёртки моделей (entities/). Раскладка коробки — как в Minecraft: коробка
# w x h x d с началом (u, v) занимает полосу 2*(d+w) x (d+h):
#     сверху  [ d ][ верх w ][ низ w ]
#     снизу   [ право d ][ перед w ][ лево d ][ зад w ]
# Так же её читает game/model.cpp, поэтому скин Стива из настоящей игры
# (64x64) тоже ляжет на модель как есть.

def box_faces(u, v, w, h, d):
    return {
        "top": (u + d, v, w, d), "bottom": (u + d + w, v, w, d),
        "right": (u, v + d, d, h), "front": (u + d, v + d, w, h),
        "left": (u + d + w, v + d, d, h), "back": (u + 2 * d + w, v + d, w, h),
    }


def paint(img, rect, color, var=0.12, seed=0):
    x0, y0, w, h = rect
    for y in range(h):
        for x in range(w):
            k = 1.0 + (h_(x0 + x, y0 + y, seed) - 0.5) * var
            img.putpixel((x0 + x, y0 + y), shade(color, k) + (255,))


def h_(x, y, s):
    return h(x, y, s)


def px(img, rect, x, y, color):
    img.putpixel((rect[0] + x, rect[1] + y), tuple(color) + (255,))


def paint_box(img, u, v, w, hh, d, color, seed, var=0.12):
    f = box_faces(u, v, w, hh, d)
    for r in f.values():
        paint(img, r, color, var, seed)
    return f


SKIN, HAIR = (196, 140, 106), (58, 36, 20)
SHIRT, PANTS, SHOES = (0, 160, 160), (54, 60, 150), (96, 96, 96)


def steve():
    img = Image.new("RGBA", (64, 64), (0, 0, 0, 0))
    # Голова (0,0) 8x8x8: волосы сверху, сзади и по краю лба
    f = paint_box(img, 0, 0, 8, 8, 8, SKIN, 21, 0.08)
    paint(img, f["top"], HAIR, 0.2, 22)
    paint(img, f["back"], HAIR, 0.2, 23)
    for side in ("left", "right"):
        r = f[side]
        for y in range(8):
            for x in range(8):
                if y < 2 or (y < 4 and ((side == "right" and x < 5) or (side == "left" and x > 2))):
                    px(img, r, x, y, shade(HAIR, 0.9 + h(x, y, 24) * 0.2))
    fr = f["front"]
    for x in range(8):
        px(img, fr, x, 0, HAIR)
        px(img, fr, x, 1, HAIR if x in (0, 1, 6, 7) or h(x, 1, 25) > 0.5 else shade(HAIR, 1.2))
    for x in (0, 7):
        px(img, fr, x, 2, HAIR)
    for x, c in ((1, (255, 255, 255)), (2, (80, 60, 160)), (5, (80, 60, 160)), (6, (255, 255, 255))):
        px(img, fr, x, 4, c)
    px(img, fr, 3, 5, shade(SKIN, 0.8)); px(img, fr, 4, 5, shade(SKIN, 0.8))
    for x in range(2, 6):
        px(img, fr, x, 6, (110, 60, 40))
    px(img, fr, 1, 6, shade(SKIN, 0.85)); px(img, fr, 6, 6, shade(SKIN, 0.85))
    # Тело (16,16) 8x12x4 — рубашка
    paint_box(img, 16, 16, 8, 12, 4, SHIRT, 26, 0.12)
    # Руки (40,16) и (32,48) 4x12x4: рукав сверху, дальше кожа
    for (u, v) in ((40, 16), (32, 48)):
        f = paint_box(img, u, v, 4, 12, 4, SKIN, 27, 0.08)
        paint(img, f["top"], SHIRT, 0.12, 28)
        for side in ("front", "back", "left", "right"):
            r = f[side]
            for y in range(4):
                for x in range(r[2]):
                    px(img, r, x, y, shade(SHIRT, 0.92 + h(x, y, 29) * 0.16))
    # Ноги (0,16) и (16,48) 4x12x4: штаны, внизу ботинки
    for (u, v) in ((0, 16), (16, 48)):
        f = paint_box(img, u, v, 4, 12, 4, PANTS, 30, 0.12)
        paint(img, f["bottom"], SHOES, 0.1, 31)
        for side in ("front", "back", "left", "right"):
            r = f[side]
            for y in range(9, 12):
                for x in range(r[2]):
                    px(img, r, x, y, shade(SHOES, 0.9 + h(x, y, 32) * 0.2))
    return img


PINK = (236, 152, 150)


def pig():
    img = Image.new("RGBA", (64, 64), (0, 0, 0, 0))
    f = paint_box(img, 0, 0, 8, 8, 8, PINK, 41, 0.1)                 # голова
    fr = f["front"]
    for x, c in ((1, (255, 255, 255)), (2, (20, 20, 20)), (5, (20, 20, 20)), (6, (255, 255, 255))):
        px(img, fr, x, 3, c)
    f = paint_box(img, 32, 0, 4, 3, 1, shade(PINK, 0.85), 42, 0.06)  # пятачок
    px(img, f["front"], 1, 1, (120, 60, 60)); px(img, f["front"], 2, 1, (120, 60, 60))
    f = paint_box(img, 0, 16, 4, 6, 4, PINK, 43, 0.1)                # ноги
    paint(img, f["bottom"], (90, 60, 50), 0.1, 44)
    for side in ("front", "back", "left", "right"):
        r = f[side]
        for x in range(r[2]):
            px(img, r, x, 5, (90, 60, 50))
    paint_box(img, 0, 32, 10, 8, 16, PINK, 45, 0.14)                 # туловище
    return img


def porkchop_shape():
    return [
        "................",
        "......####......",
        "....##rrrr##....",
        "...#rrrrrrrr#...",
        "..#rrrRRrrrrr#..",
        "..#rrRRRRrrrrf#.",
        ".#rrrRRRrrrrrf#.",
        ".#rrrrrrrrrrff#.",
        ".#frrrrrrrrrf#..",
        ".#ffrrrrrrrff#..",
        "..#ffffrrfff#...",
        "...##fffff##....",
        ".....#####......",
        "................",
        "................",
        "................",
    ]


def porkchop():
    # Предмет: силуэт на прозрачном фоне (альфа 0/255 — «вырез» в движке)
    img = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    shape = porkchop_shape()
    col = {"#": (90, 30, 30), "r": (226, 110, 110), "R": (190, 70, 74), "f": (246, 220, 206)}
    for y, row in enumerate(shape):
        for x, ch in enumerate(row):
            if ch in col:
                img.putpixel((x, y), shade(col[ch], 0.92 + h(x, y, 51) * 0.16) + (255,))
    return img


# --------------------------------------------------------------------------
# Верстак и инструменты. Предметы — силуэты 16x16 по строкам (как свинина):
# '#' — тёмный контур, 'h' — палка (рукоять), 'm' — материал головы
# (доски или камень), 'M' — блик на нём

def crafting_top():
    # Доски с решёткой 3x3 посередине (тёмные полосы), края светлее
    img = planks()
    for y in range(N):
        for x in range(N):
            c = img.getpixel((x, y))
            if x in (0, 15) or y in (0, 15):
                c = shade((150, 112, 66), 0.9 + h(x, y, 71) * 0.15)
            elif 3 <= x <= 12 and 3 <= y <= 12 and (x in (3, 6, 9, 12) or y in (3, 6, 9, 12)):
                c = shade((92, 64, 36), 0.9 + h(x, y, 72) * 0.2)
            img.putpixel((x, y), c)
    return img


def crafting_side():
    # Доски, сверху — кромка столешницы, на боку — пила и молоток
    img = planks()
    for x in range(N):
        for y in range(3):
            img.putpixel((x, y), shade((120, 88, 52), 0.85 + h(x, y, 73) * 0.2))
        img.putpixel((x, 3), (70, 50, 28))
    saw = [(3, 6), (4, 6), (5, 6), (6, 6), (7, 6), (3, 7), (4, 7), (5, 7), (6, 7), (7, 7), (3, 8), (5, 8), (7, 8)]
    for (x, y) in saw:
        img.putpixel((x, y), (190, 190, 196) if y < 8 else (140, 140, 146))
    img.putpixel((8, 6), (96, 66, 34)); img.putpixel((9, 6), (96, 66, 34))
    for y in range(6, 13):
        img.putpixel((12, y), (96, 66, 34))                  # ручка молотка
    for x in range(10, 15):
        img.putpixel((x, 6), (110, 110, 116)); img.putpixel((x, 7), (150, 150, 156))
    return img


def item_from(shape, col, seed):
    img = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    for y, row in enumerate(shape):
        for x, ch in enumerate(row):
            if ch in col:
                img.putpixel((x, y), shade(col[ch], 0.92 + h(x, y, seed) * 0.16) + (255,))
    return img


STICK_COL = (124, 88, 46)
WOOD_HEAD = (176, 136, 82)
STONE_HEAD = (132, 132, 132)

SHAPE_STICK = [
    "................", "................", "................", ".............#..",
    "............#h#.", "...........#h#..", "..........#h#...", ".........#h#....",
    "........#h#.....", ".......#h#......", "......#h#.......", ".....#h#........",
    "....#h#.........", "....##..........", "................", "................",
]
SHAPE_PICKAXE = [
    "................", "....#######.....", "...#mmmMMmm#....", "....###mmmmm#...",
    ".......##hmmm#..", "......#hh##mm#..", ".....#hh#..#m#..", "....#hh#....#m#.",
    "...#hh#.....#m#.", "..#hh#.......#..", ".#hh#...........", "#hh#............",
    "#h#.............", ".#..............", "................", "................",
]
def axe_shape():
    # Рукоять — по диагонали снизу-слева вверх-вправо, лезвие — полоса вдоль
    # её верхней части с одной стороны, кромка прямая и параллельна рукояти
    # (так топор не спутать с лопатой). Контур — вокруг всего залитого
    import math
    x0, y0, x1, y1 = 1.5, 14.0, 12.5, 3.0              # между центрами пикселей: рукоять в 2 пикселя
    L = math.hypot(x1 - x0, y1 - y0)
    dx, dy = (x1 - x0) / L, (y1 - y0) / L
    nx, ny = dy, -dx                                     # к верхнему левому углу
    nx, ny = -abs(nx), -abs(ny)
    grid = [["." for _ in range(16)] for _ in range(16)]
    for y in range(16):
        for x in range(16):
            px, py = x + 0.5 - x0, y + 0.5 - y0
            t, u = px * dx + py * dy, px * nx + py * ny
            blade_t = L * 0.50 <= t <= L * 0.97 - max(0.0, u - 1.3) * 0.3
            if -0.7 <= u <= 0.7 and -0.5 <= t <= L + 0.3:
                grid[y][x] = "h"
            elif 0.7 < u <= 1.42 and blade_t:
                grid[y][x] = "#"                             # шов между рукоятью и лезвием
            elif 1.42 < u <= 5.0 and blade_t:
                grid[y][x] = "M" if u > 4.1 else "m"
    out = [row[:] for row in grid]
    for y in range(16):
        for x in range(16):
            if grid[y][x] != ".":
                continue
            for ax, ay in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                if 0 <= x + ax < 16 and 0 <= y + ay < 16 and grid[y + ay][x + ax] != ".":
                    out[y][x] = "#"
    return ["".join(r) for r in out]


SHAPE_AXE = axe_shape()
SHAPE_SHOVEL = [
    "................", "..........###...", ".........#mMm#..", "........#mmMmm#.",
    "........#mmmmm#.", ".........#mmm#..", "........#hh##...", ".......#hh#.....",
    "......#hh#......", ".....#hh#.......", "....#hh#........", "...#hh#.........",
    "..#hh#..........", "..##............", "................", "................",
]
SHAPE_SWORD = [
    "................", "............###.", "...........#mM#.", "..........#mM#..",
    ".........#mM#...", "........#mM#....", ".......#mM#.....", "......#mM#......",
    "..##.#mM#.......", "..#m#mM#........", "...#mm#.........", "...#hh#.........",
    "..#hh##m#.......", ".#hh#..##.......", ".##.............", "................",
]


def tool(shape, head, seed):
    hi = shade(head, 1.25)
    return item_from(shape, {"#": (40, 30, 20), "h": STICK_COL, "m": head, "M": hi}, seed)


NEW_ITEMS = {
    "items/stick": lambda: item_from(SHAPE_STICK, {"#": (52, 36, 18), "h": STICK_COL}, 81),
    "items/wood_pickaxe": lambda: tool(SHAPE_PICKAXE, WOOD_HEAD, 82),
    "items/wood_axe": lambda: tool(SHAPE_AXE, WOOD_HEAD, 83),
    "items/wood_shovel": lambda: tool(SHAPE_SHOVEL, WOOD_HEAD, 84),
    "items/wood_sword": lambda: tool(SHAPE_SWORD, WOOD_HEAD, 85),
    "items/stone_pickaxe": lambda: tool(SHAPE_PICKAXE, STONE_HEAD, 86),
    "items/stone_axe": lambda: tool(SHAPE_AXE, STONE_HEAD, 87),
    "items/stone_shovel": lambda: tool(SHAPE_SHOVEL, STONE_HEAD, 88),
    "items/stone_sword": lambda: tool(SHAPE_SWORD, STONE_HEAD, 89),
}


# --------------------------------------------------------------------------
# Факел, руда, печь, дверь; уголь, свинина, плоть; развёртка зомби

def torch():
    # Палка — столбцы 7..8, строки 6..15; пламя — строки 6..7 (фигура блока
    # берёт ровно эти пиксели), остальное прозрачно: значок и предмет в руке
    img = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    for y in range(6, 16):
        for x in (7, 8):
            c = shade((124, 88, 46), 0.85 + h(x, y, 101) * 0.25) if y >= 8 else ((255, 236, 120) if y == 7 else (255, 196, 60))
            img.putpixel((x, y), c + (255,))
    for (x, y, c) in ((7, 5, (255, 250, 200)), (8, 5, (255, 220, 110)), (6, 6, (240, 140, 40)), (9, 6, (240, 140, 40))):
        img.putpixel((x, y), c + (255,))
    return img


def coal_ore():
    img = noise_tex((125, 125, 125), 0.28, 14, (0.05, (100, 100, 100)))
    for k in range(7):
        cx, cy = int(h(k, 1, 103) * 13) + 1, int(h(k, 2, 103) * 13) + 1
        for (dx, dy) in ((0, 0), (1, 0), (0, 1), (1, 1)):
            if h(k, dx + dy * 2, 104) > 0.25:
                img.putpixel((cx + dx, cy + dy), shade((34, 34, 34), 0.8 + h(cx + dx, cy + dy, 105) * 0.4))
    return img


def furnace_side():
    return noise_tex((118, 118, 118), 0.2, 106, (0.04, (96, 96, 96)))


def furnace_top():
    img = furnace_side()
    for x in range(N):
        for y in (0, 15):
            img.putpixel((x, y), (90, 90, 90))
    return img


def furnace_front(lit):
    img = furnace_side()
    for x in range(N):
        img.putpixel((x, 0), (90, 90, 90)); img.putpixel((x, 15), (90, 90, 90))
    for y in range(8, 14):                                   # топка
        for x in range(3, 13):
            if lit:
                c = (255, 200, 60) if y > 10 or h(x, y, 107) > 0.55 else (220, 90, 20)
            else:
                c = (24, 24, 24)
            img.putpixel((x, y), c)
    for x in range(2, 14):
        img.putpixel((x, 7), (70, 70, 70)); img.putpixel((x, 14), (70, 70, 70))
    for y in range(2, 5):                                    # решётка сверху
        for x in range(4, 12, 2):
            img.putpixel((x, y), (60, 60, 60))
    return img


def door(upper):
    img = Image.new("RGB", (N, N))
    for y in range(N):
        for x in range(N):
            frame = x in (0, 15) or (y == 0 and upper) or (y == 15 and not upper) or y in (7, 8)
            k = 0.72 if frame else 0.9 + h(x // 3, y, 108 + upper) * 0.2
            img.putpixel((x, y), shade((150, 112, 66), k))
    if upper:                                                # окошко
        for y in (2, 3, 4, 5):
            for x in (3, 4, 5, 6, 9, 10, 11, 12):
                img.putpixel((x, y), (40, 30, 22))
    else:
        img.putpixel((12, 2), (70, 70, 70)); img.putpixel((13, 2), (70, 70, 70))   # ручка
    return img


SHAPE_LUMP = [
    "................", "................", "......####......", "....##cccc##....",
    "...#cccCccccc#..", "..#ccCCcccccc#..", "..#cccccccCcc#..", ".#ccccccccccc#..",
    ".#cccccCcccccc#.", ".#ccccccccccc#..", "..#cccccccccc#..", "...##cccccc##...",
    ".....######.....", "................", "................", "................",
]
SHAPE_DOOR_ITEM = [
    "................", ".....######.....", ".....#wwww#.....", ".....#wddw#.....",
    ".....#wddw#.....", ".....#wwww#.....", ".....#wwww#.....", ".....######.....",
    ".....#wwww#.....", ".....#wwww#.....", ".....#wwwk#.....", ".....#wwww#.....",
    ".....#wwww#.....", ".....#wwww#.....", ".....######.....", "................",
]
SHAPE_FLESH = [
    "................", "................", ".....##.........", "....#rr##.......",
    "...#rrGrr##.....", "...#rGGrrrr#....", "....#rrrGrrr#...", ".....#rrrrGr#...",
    "......#rrrrr#...", ".......##rr#....", ".........##.....", "................",
    "................", "................", "................", "................",
]


def zombie():
    # Стив с зелёной кожей и бирюзовой рубашкой; глаза — чёрные провалы
    global SKIN, HAIR, SHIRT, PANTS, SHOES
    saved = (SKIN, HAIR, SHIRT, PANTS, SHOES)
    SKIN, HAIR, SHIRT, PANTS, SHOES = (90, 140, 70), (60, 98, 48), (0, 150, 150), (60, 50, 140), (70, 70, 70)
    img = steve()
    SKIN, HAIR, SHIRT, PANTS, SHOES = saved
    for x in (9, 10, 13, 14):                                # глаза на лице (голова с (8, 8))
        img.putpixel((x, 12), (20, 30, 20, 255))
    return img


NEW_ITEMS.update({
    "torch": torch,
    "coal_ore": coal_ore,
    "furnace_side": furnace_side,
    "furnace_top": furnace_top,
    "furnace_front": lambda: furnace_front(False),
    "furnace_front_lit": lambda: furnace_front(True),
    "door_lower": lambda: door(0),
    "door_upper": lambda: door(1),
    "items/coal": lambda: item_from(SHAPE_LUMP, {"#": (16, 16, 16), "c": (44, 44, 48), "C": (90, 90, 96)}, 110),
    "items/charcoal": lambda: item_from(SHAPE_LUMP, {"#": (20, 14, 10), "c": (58, 46, 36), "C": (104, 88, 70)}, 111),
    "items/door": lambda: item_from(SHAPE_DOOR_ITEM, {"#": (70, 50, 28), "w": (160, 120, 72), "d": (60, 44, 30), "k": (90, 90, 90)}, 112),
    "items/cooked_porkchop": lambda: item_from(porkchop_shape(), {"#": (70, 34, 18), "r": (176, 104, 56), "R": (140, 70, 36), "f": (226, 196, 140)}, 113),
    "items/rotten_flesh": lambda: item_from(SHAPE_FLESH, {"#": (60, 30, 20), "r": (150, 80, 60), "G": (110, 140, 60)}, 114),
    "entities/zombie": zombie,
})


# --------------------------------------------------------------------------
# Железо, броня, глина и кирпич, яйца призыва

IRON_HEAD = (216, 216, 216)
IRON = {"#": (70, 70, 74), "m": (200, 200, 204), "M": (250, 250, 252)}

SHAPE_INGOT = [
    "................", "................", "................", "................",
    "................", ".......#######..", ".....##MMMMMM#..", "...##MMMMMMm##..",
    ".##mmmmmmmm#m#..", ".#mmmmmmmmm#m#..", ".#mmmmmmmmm##...", ".###########....",
    "................", "................", "................", "................",
]
SHAPE_HELMET = [
    "................", "................", "....########....", "...#MMMMMMMm#...",
    "..#MMmmmmmmmm#..", "..#Mmmmmmmmmm#..", "..#mmm####mmm#..", "..#mm#....#mm#..",
    "..#mm#....#mm#..", "..####....####..", "................", "................",
    "................", "................", "................", "................",
]
SHAPE_CHEST = [
    "................", "..###......###..", "..#M##....##m#..", "..#MMm####mmm#..",
    "..#Mmmmmmmmmm#..", "...##mmmmmm##...", "....#Mmmmmmm#...", "....#Mmmmmmm#...",
    "....#Mmmmmmm#...", "....#mmmmmmm#...", "....#########...", "................",
    "................", "................", "................", "................",
]
SHAPE_LEGS = [
    "................", "...#########....", "...#MMMMMMMm#...", "...#Mmmmmmmm#...",
    "...#Mmm##mmm#...", "...#Mm#..#mm#...", "...#Mm#..#mm#...", "...#Mm#..#mm#...",
    "...#Mm#..#mm#...", "...#mm#..#mm#...", "...####..####...", "................",
    "................", "................", "................", "................",
]
SHAPE_BOOTS = [
    "................", "................", "................", "..####....####..",
    "..#MM#....#MM#..", "..#Mm#....#Mm#..", "..#Mm#....#Mm#..", "..#Mm#....#Mm#..",
    ".#MMm#...#MMm#..", "#Mmmm#..#Mmmm#..", "######..######..", "................",
    "................", "................", "................", "................",
]


def iron_ore():
    img = noise_tex((125, 125, 125), 0.28, 14, (0.05, (100, 100, 100)))
    for k in range(6):
        cx, cy = int(h(k, 1, 131) * 13) + 1, int(h(k, 2, 131) * 13) + 1
        for (dx, dy) in ((0, 0), (1, 0), (0, 1), (1, 1)):
            if h(k, dx + dy * 2, 132) > 0.3:
                img.putpixel((cx + dx, cy + dy), shade((216, 175, 147), 0.8 + h(cx + dx, cy + dy, 133) * 0.35))
    return img


def egg(base, spot, seed):
    # Яйцо: эллипс, у верха уже; пятна — шумом, контур темнее
    img = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    def inside(x, y):
        fy = (y + 0.5 - 8.6) / 6.4
        rx = 4.6 * (1.0 - 0.18 * max(0.0, -fy))
        fx = (x + 0.5 - 7.5) / rx
        return fx * fx + fy * fy <= 1.0
    for y in range(16):
        for x in range(16):
            if not inside(x, y):
                continue
            edge = not (inside(x - 1, y) and inside(x + 1, y) and inside(x, y - 1) and inside(x, y + 1))
            if edge:
                c = shade(base, 0.45)
            elif h(x // 2, y // 2, seed) > 0.68:
                c = spot
            else:
                c = shade(base, 0.9 + h(x, y, seed + 1) * 0.2 + (0.15 if x < 6 and y < 7 else 0.0))
            img.putpixel((x, y), c + (255,))
    return img


NEW_ITEMS.update({
    "iron_ore": iron_ore,
    "clay": lambda: noise_tex((160, 166, 180), 0.12, 141),
    "items/iron_ingot": lambda: item_from(SHAPE_INGOT, IRON, 142),
    "items/iron_pickaxe": lambda: tool(SHAPE_PICKAXE, IRON_HEAD, 143),
    "items/iron_axe": lambda: tool(SHAPE_AXE, IRON_HEAD, 144),
    "items/iron_shovel": lambda: tool(SHAPE_SHOVEL, IRON_HEAD, 145),
    "items/iron_sword": lambda: tool(SHAPE_SWORD, IRON_HEAD, 146),
    "items/iron_helmet": lambda: item_from(SHAPE_HELMET, IRON, 147),
    "items/iron_chestplate": lambda: item_from(SHAPE_CHEST, IRON, 148),
    "items/iron_leggings": lambda: item_from(SHAPE_LEGS, IRON, 149),
    "items/iron_boots": lambda: item_from(SHAPE_BOOTS, IRON, 150),
    "items/clay_ball": lambda: item_from(SHAPE_LUMP, {"#": (80, 84, 96), "c": (160, 166, 180), "C": (196, 200, 212)}, 151),
    "items/brick": lambda: item_from(SHAPE_INGOT, {"#": (70, 26, 18), "m": (150, 66, 46), "M": (190, 96, 70)}, 152),
    "items/pig_egg": lambda: egg((240, 160, 156), (200, 90, 96), 153),
    "items/zombie_egg": lambda: egg((0, 160, 160), (60, 120, 50), 154),
})


# --------------------------------------------------------------------------
# Корова (бурая с белыми пятнами), кожа, говядина, кожаная броня

COW = (88, 58, 40)


def cow():
    img = Image.new("RGBA", (64, 64), (0, 0, 0, 0))
    def patches(rect, seed):
        x0, y0, w, hh = rect
        for y in range(hh):
            for x in range(w):
                if h((x0 + x) // 3, (y0 + y) // 3, seed) > 0.62:
                    img.putpixel((x0 + x, y0 + y), shade((236, 232, 226), 0.92 + h(x, y, seed + 1) * 0.12) + (255,))
    f = paint_box(img, 0, 0, 8, 8, 6, COW, 161, 0.1)                   # голова
    fr = f["front"]
    for x in range(1, 7):                                            # морда светлая, ноздри
        for y in range(5, 8):
            px(img, fr, x, y, (196, 160, 140))
    px(img, fr, 2, 6, (60, 40, 30)); px(img, fr, 5, 6, (60, 40, 30))
    for x, c in ((1, (255, 255, 255)), (2, (20, 20, 20)), (5, (20, 20, 20)), (6, (255, 255, 255))):
        px(img, fr, x, 2, c)
    paint_box(img, 28, 0, 1, 3, 1, (210, 206, 196), 162, 0.05)       # рога
    paint_box(img, 36, 0, 4, 2, 6, (226, 150, 150), 163, 0.06)       # вымя
    f = paint_box(img, 0, 16, 4, 12, 4, COW, 164, 0.1)               # ноги
    for side in ("front", "back", "left", "right"):
        r = f[side]
        patches(r, 165)
        for x in range(r[2]):
            for y in (10, 11):
                px(img, r, x, y, (50, 40, 34))                       # копыта
    f = paint_box(img, 0, 32, 12, 10, 18, COW, 166, 0.12)            # туловище
    for side in ("top", "left", "right", "back"):
        patches(f[side], 167)
    return img


SHAPE_LEATHER = [
    "................", "................", "....##.....##...", "...#ll#####ll#..",
    "...#lLLLLLLLl#..", "..#lLlllllllLl#.", "..#llllllllllll#", "..#llllllllllll#",
    "...#lllllllll#..", "...#lllllllll#..", "..#llllllllll#..", "..#lll####lll#..",
    "...###....###...", "................", "................", "................",
]
SHAPE_STEAK = [
    "................", "................", "....######......", "...#rrrrrr##....",
    "..#rrRrrrrrr#...", ".#rrrrrfrrrrr#..", ".#rrrrffrrrRr#..", ".#rRrrrfrrrrr#..",
    "..#rrrrrrrrrr#..", "...##rrrrrrr#...", ".....###rrr#....", "........###.....",
    "................", "................", "................", "................",
]
LEATHER = {"#": (60, 34, 20), "m": (150, 86, 50), "M": (190, 120, 76)}

NEW_ITEMS.update({
    "entities/cow": cow,
    "items/leather": lambda: item_from(SHAPE_LEATHER, {"#": (60, 34, 20), "l": (150, 86, 50), "L": (186, 116, 70)}, 171),
    "items/beef": lambda: item_from(SHAPE_STEAK, {"#": (90, 24, 24), "r": (200, 60, 56), "R": (160, 40, 40), "f": (240, 220, 210)}, 172),
    "items/cooked_beef": lambda: item_from(SHAPE_STEAK, {"#": (52, 28, 16), "r": (120, 70, 40), "R": (92, 50, 28), "f": (200, 160, 110)}, 173),
    "items/leather_helmet": lambda: item_from(SHAPE_HELMET, LEATHER, 174),
    "items/leather_chestplate": lambda: item_from(SHAPE_CHEST, LEATHER, 175),
    "items/leather_leggings": lambda: item_from(SHAPE_LEGS, LEATHER, 176),
    "items/leather_boots": lambda: item_from(SHAPE_BOOTS, LEATHER, 177),
    "items/cow_egg": lambda: egg((68, 50, 36), (220, 220, 220), 178),
})


# Броня на модели (resources/models/armor.mdl): шлем, нагрудник, рукава,
# пояс и штаны, ботинки — по развёртке этой модели. В шлеме — прорезь для
# лица, низ шлема прозрачен (голова внутри)
def armor_skin(base, seed):
    img = Image.new("RGBA", (64, 64), (0, 0, 0, 0))
    hi, lo = shade(base, 1.2), shade(base, 0.7)
    f = paint_box(img, 0, 0, 8, 8, 8, base, seed, 0.08)              # шлем
    fr = f["front"]
    for y in range(2, 8):
        for x in range(1, 7):
            img.putpixel((fr[0] + x, fr[1] + y), (0, 0, 0, 0))
    b = f["bottom"]
    for y in range(b[3]):
        for x in range(b[2]):
            img.putpixel((b[0] + x, b[1] + y), (0, 0, 0, 0))
    for x in range(8):
        px(img, fr, x, 1, lo)
    f = paint_box(img, 16, 16, 8, 12, 4, base, seed + 1, 0.08)       # нагрудник
    for x in range(8):
        px(img, f["front"], x, 0, hi)
        px(img, f["front"], x, 11, lo)
    for y in range(1, 11):
        px(img, f["front"], 3, y, shade(base, 0.85)); px(img, f["front"], 4, y, shade(base, 0.85))
    f = paint_box(img, 40, 16, 4, 12, 4, base, seed + 2, 0.08)       # рукава: только плечо
    for side in ("front", "back", "left", "right"):
        r = f[side]
        for y in range(5, 12):
            for x in range(r[2]):
                img.putpixel((r[0] + x, r[1] + y), (0, 0, 0, 0))
    b = f["bottom"]
    for y in range(b[3]):
        for x in range(b[2]):
            img.putpixel((b[0] + x, b[1] + y), (0, 0, 0, 0))
    f = paint_box(img, 16, 32, 8, 5, 4, shade(base, 0.92), seed + 3, 0.08)   # пояс
    for x in range(8):
        px(img, f["front"], x, 0, lo)
    paint_box(img, 0, 32, 4, 9, 4, shade(base, 0.92), seed + 4, 0.08)        # штаны
    f = paint_box(img, 0, 16, 4, 4, 4, shade(base, 0.85), seed + 5, 0.08)    # ботинки
    for side in ("front", "back", "left", "right"):
        r = f[side]
        for x in range(r[2]):
            px(img, r, x, 3, lo)
    return img


NEW_ITEMS.update({
    "entities/iron_armor": lambda: armor_skin((206, 206, 210), 181),
    "entities/leather_armor": lambda: armor_skin((150, 86, 50), 185),
})


def destroy(stage):
    # Трещины: случайные ломаные, на каждой стадии их больше (как в оригинале)
    img = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    lines = 2 + stage * 2
    for i in range(lines):
        x, y = int(h(i, 1, 61) * 16), int(h(i, 2, 61) * 16)
        for step in range(5 + stage):
            img.putpixel((x % 16, y % 16), (24, 24, 24, 255))
            r = h(i, step, 62)
            if r < 0.35: x += 1
            elif r < 0.7: y += 1
            elif r < 0.85: x -= 1
            else: y -= 1
    return img


TEX["crafting_top"] = crafting_top
TEX["crafting_side"] = crafting_side

# Без аргументов — перерисовать всё; с аргументами — только эти картинки
# (python3 tools/ovcraft_textures.py items/stick crafting_top ...), чтобы не
# затереть то, что перерисовано руками
import sys
only = set(sys.argv[1:])
extra = {"entities/steve": steve, "entities/pig": pig, "items/porkchop": porkchop}
extra.update(NEW_ITEMS)
for k in range(10):
    extra["destroy/destroy_%d" % k] = (lambda k=k: destroy(k))
done = 0
os.makedirs(OUT, exist_ok=True)
for name, fn in list(TEX.items()) + list(extra.items()):
    if only and name not in only:
        continue
    path = os.path.join(OUT, name + ".png")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    fn().save(path, optimize=True)
    done += 1
print("текстур:", done, "->", OUT)
