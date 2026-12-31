# The game's own shaders and fog textures, for the tests here. Nothing of the game is kept in the repository.
# python3 unpack.py <SnowRunner folder> <folder for the tests> [shader numbers to write as pf/m<number>.cso]
import os, pickle, struct, sys, zipfile, zlib
game, to, ids = sys.argv[1], sys.argv[2], [int(x) for x in sys.argv[3:]] or [113, 114, 6078, 6228, 6229, 6230, 6231, 6227, 6576, 6577]
paks = os.path.join(game, 'preload/paks/client/')
os.makedirs(os.path.join(to, 'pf'), exist_ok=True)
z = zipfile.ZipFile(paks + 'shader.pak')
b = z.read([x for x in z.namelist() if 'cache_mr' in x][0]); p = 12
while True:
    p = b.find(b'\x78\x01', p, 200)
    if p < 0: sys.exit('the shader cache is packed another way')
    try: o = zlib.decompressobj().decompress(b[p:]); break
    except zlib.error: p += 1
open(os.path.join(to, 'mr.bin'), 'wb').write(o)
q, L = 0, []
while (q := o.find(b'DXBC', q)) >= 0:
    l = struct.unpack_from('<I', o, q + 24)[0]
    if l < 64 or q + l > len(o): q += 4; continue
    L.append((q, l)); q += l
for i in ids: open(os.path.join(to, 'pf/m%d.cso' % i), 'wb').write(o[L[i][0]:L[i][0] + L[i][1]])
open(os.path.join(to, 'mask.dds'), 'wb').write(zipfile.ZipFile(paks + 'editor.pak').read('[textures]\\dds\\env_fog_mask__s_d.dds'))
f = zipfile.ZipFile(paks + 'level_us_01_01.pak').read('[textures]\\pct\\level_us_01_01_fog_height.pct')
open(os.path.join(to, 'fh.raw'), 'wb').write(f[82:82 + 589 * 589])
print(len(L), 'shaders,', len(ids), 'written')
