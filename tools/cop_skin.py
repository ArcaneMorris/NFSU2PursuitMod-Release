"""A MW cop car's skin atlas (<CAR>_SKIN1 in CARS/<CAR>/TEXTURES.BIN), shared by convert_cop.py and
build_cop_textures.py. MW cop skins differ per car: 512x512 or 1024x1024 DXT1, 1024x1024 DXT3 (copsporthench),
32x32 (the unmarked copgtoghost). Size at info +0x44, FourCC at info +0x90 (info = the block's last 0x9C bytes)."""
import os
import struct

import numpy as np

import jdlz
from dxt import decode_dxt1, decode_dxt3, resize
from nfsgeom import bhash
from tpk import find_tpks, read_tpk


def load(mw_car_dir, car):
    """-> (RGBA atlas, the skin Texture, every texture of the car's pack)."""
    d = open(os.path.join(mw_car_dir, 'TEXTURES.BIN'), 'rb').read()
    _, textures = read_tpk(d, *find_tpks(d)[0])
    skin = next(t for t in textures if t.hash == bhash('%s_SKIN1' % car.upper()))
    raw = jdlz.decompress(skin.block) if skin.block[:4] == b'JDLZ' else skin.block
    info = raw[-0x9C:]
    w, h = struct.unpack_from('<HH', info, 0x44)
    fourcc = info[0x90:0x94]
    if fourcc == b'DXT1':
        atlas = decode_dxt1(raw, w, h)
    elif fourcc == b'DXT3':
        atlas = decode_dxt3(raw, w, h)
    else:
        raise SystemExit('%s_SKIN1: unsupported format %r' % (car, fourcc))
    return atlas, skin, textures


def dark_spot(atlas, size=128):
    """UV of the darkest 8x8 area of the atlas as U2's slot texture shows it (size x size), for the template tire's
    tread band (convert_cop.py blacken_tread; U2 draws it with the slot's SKIN1). COPMIDSIZE's was measured by hand:
    (0.7188, 0.0312)."""
    img = resize(atlas, size, size)[:, :, :3].astype(np.float32).mean(axis=2)
    best, uv = None, (0.5, 0.5)
    for y in range(0, size - 8, 2):
        for x in range(0, size - 8, 2):
            v = img[y:y + 8, x:x + 8].max()
            if best is None or v < best:
                best, uv = v, ((x + 4) / size, (y + 4) / size)
    return uv, best
