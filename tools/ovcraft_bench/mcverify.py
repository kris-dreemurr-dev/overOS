#!/usr/bin/env python3
# Проверка мира, выгруженного для Minecraft 1.12.2 (game/mcexport.cpp):
#   mcverify.py <папка мира> [x y z ожидаемый_id]...
# Разбирает level.dat (gzip + NBT) и все region/*.mca (заголовок, zlib, NBT),
# сверяет координаты чанков и печатает/проверяет блоки в заданных точках.
import gzip, zlib, struct, sys, os

def nbt(b, i, t):
    if t == 1: return struct.unpack('>b', b[i:i+1])[0], i + 1
    if t == 2: return struct.unpack('>h', b[i:i+2])[0], i + 2
    if t == 3: return struct.unpack('>i', b[i:i+4])[0], i + 4
    if t == 4: return struct.unpack('>q', b[i:i+8])[0], i + 8
    if t == 5: return struct.unpack('>f', b[i:i+4])[0], i + 4
    if t == 6: return struct.unpack('>d', b[i:i+8])[0], i + 8
    if t == 7:
        n = struct.unpack('>i', b[i:i+4])[0]; return b[i+4:i+4+n], i + 4 + n
    if t == 8:
        n = struct.unpack('>H', b[i:i+2])[0]; return b[i+2:i+2+n].decode('utf8'), i + 2 + n
    if t == 9:
        et = b[i]; n = struct.unpack('>i', b[i+1:i+5])[0]; i += 5; out = []
        for _ in range(n):
            v, i = nbt(b, i, et); out.append(v)
        return out, i
    if t == 10:
        d = {}
        while True:
            tt = b[i]; i += 1
            if tt == 0: return d, i
            n = struct.unpack('>H', b[i:i+2])[0]; name = b[i+2:i+2+n].decode('utf8'); i += 2 + n
            d[name], i = nbt(b, i, tt)
    if t == 11:
        n = struct.unpack('>i', b[i:i+4])[0]; return list(struct.unpack('>%di' % n, b[i+4:i+4+4*n])), i + 4 + 4 * n
    raise ValueError('tag %d' % t)

def root(b):
    assert b[0] == 10
    n = struct.unpack('>H', b[1:3])[0]
    v, i = nbt(b, 3 + n, 10)
    assert i == len(b), 'хвост после NBT: %d из %d' % (i, len(b))
    return v

w = sys.argv[1]
lvl = root(gzip.decompress(open(os.path.join(w, 'level.dat'), 'rb').read()))
d = lvl['Data']
p = d['Player']
print('level.dat: %s, DataVersion %d, GameType %d, игрок %s, предметов %d' % (
    d['LevelName'], d['DataVersion'], d['GameType'], [round(x, 1) for x in p['Pos']], len(p['Inventory'])))
chunks = {}
for f in sorted(os.listdir(os.path.join(w, 'region'))):
    _, rx, rz, _ = f.split('.')
    rx, rz = int(rx), int(rz)
    b = open(os.path.join(w, 'region', f), 'rb').read()
    assert len(b) % 4096 == 0
    for k in range(1024):
        off = int.from_bytes(b[k*4:k*4+3], 'big'); cnt = b[k*4+3]
        if not off: continue
        ln = struct.unpack('>i', b[off*4096:off*4096+4])[0]
        assert b[off*4096+4] == 2 and ln <= cnt * 4096
        c = root(zlib.decompress(b[off*4096+5:off*4096+4+ln]))
        L = c['Level']
        assert c['DataVersion'] == 1343
        assert L['xPos'] == rx * 32 + k % 32 and L['zPos'] == rz * 32 + k // 32, 'координаты чанка'
        chunks[(L['xPos'], L['zPos'])] = L
tes = [t for L in chunks.values() for t in L['TileEntities']]
print('регионов %d, чанков %d, TileEntities %d %s' % (len(os.listdir(os.path.join(w, 'region'))), len(chunks), len(tes),
      [(t['id'], t['x'], t['y'], t['z'], [(i['id'], i['Count']) for i in t['Items']]) for t in tes][:4]))

def block(x, y, z):
    L = chunks.get((x >> 4, z >> 4))
    if L is None: return None
    for s in L['Sections']:
        if s['Y'] == y >> 4:
            i = ((y & 15) * 16 + (z & 15)) * 16 + (x & 15)
            dv = s['Data'][i >> 1]
            return s['Blocks'][i], (dv >> 4) if i & 1 else (dv & 15)
    return (0, 0)

bad = 0
a = sys.argv[2:]
for k in range(0, len(a) - 3, 4):
    x, y, z, want = int(a[k]), int(a[k+1]), int(a[k+2]), int(a[k+3])
    got = block(x, y, z)
    ok = got is not None and got[0] == want
    bad += not ok
    print('блок %d %d %d: %s, ждали %d — %s' % (x, y, z, got, want, 'верно' if ok else 'НЕ ТО'))
print('mcverify: ' + ('всё верно' if not bad else 'ЕСТЬ ОШИБКИ'))
sys.exit(1 if bad else 0)
