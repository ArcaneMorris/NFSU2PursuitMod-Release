"""Renders an FEng screen's initial layout (640x480 space, origin at the centre) to a PNG with its textures.

usage: python fng_preview.py <bundle> <package> <texture dir> <out.png> [root guid hex ...]
Object guids are drawn next to groups so screen parts can be identified.
"""
import os
import struct
import sys

from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fng  # noqa: E402

TYPES = {1: 'image', 2: 'string', 5: 'group', 12: 'multiimage'}


def load(bundle, package):
    seg = fng.find_package(open(bundle, 'rb').read(), package)
    names = [n.decode() for n in fng.resource_names(seg).split(b'\0')]
    objs = {}
    order = []
    for objd, scr, msg in fng.objects(seg):
        f = dict(fng.fields(objd))
        typ = struct.unpack('<I', f['Ot'])[0]
        guid, h, flags, res = struct.unpack('<4I', f['OP'])
        sa = f.get('SA', b'')
        o = dict(guid=guid, hash=h, flags=flags, type=typ, res=names[res] if res < len(names) else '',
                 parent=struct.unpack('<I', f['PA'])[0] if 'PA' in f else 0, scripts=scr, raw=f)
        if len(sa) >= 68:
            o['color'] = struct.unpack_from('<4I', sa, 0)
            o['pivot'] = struct.unpack_from('<3f', sa, 16)
            o['pos'] = struct.unpack_from('<3f', sa, 28)
            o['rot'] = struct.unpack_from('<4f', sa, 40)
            o['size'] = struct.unpack_from('<3f', sa, 56)
        if len(sa) >= 84:
            o['uv'] = struct.unpack_from('<4f', sa, 68)
        if 'St' in f:
            o['text'] = f['St'].decode('utf-16-le', 'replace').rstrip('\0')
        objs[guid] = o
        order.append(guid)
    return objs, order


def absolute(objs, guid):
    x = y = 0.0
    alpha = 1.0
    g = guid
    while g in objs:
        o = objs[g]
        if 'pos' in o:
            x += o['pos'][0]
            y += o['pos'][1]
        if o['type'] == 5 and 'color' in o:
            alpha *= o['color'][3] / 255.0
        g = o['parent']
    return x, y, alpha


def in_tree(objs, guid, roots):
    g = guid
    while g in objs:
        if g in roots:
            return True
        g = objs[g]['parent']
    return not roots


if __name__ == '__main__':
    bundle, package, texdir, out = sys.argv[1:5]
    roots = {int(a, 16) for a in sys.argv[5:]}
    objs, order = load(bundle, package)
    S = 2
    img = Image.new('RGBA', (640 * S, 480 * S), (30, 34, 40, 255))
    dr = ImageDraw.Draw(img)
    for guid in order:
        o = objs[guid]
        if not in_tree(objs, guid, roots) or 'pos' not in o:
            continue
        x, y, ga = absolute(objs, guid)
        cx, cy = (x + 320) * S, (y + 240) * S
        r, g, b, a = o['color']
        if o['type'] in (1, 12):
            w, h = o['size'][0] * S, o['size'][1] * S
            if abs(w) < 1 or abs(h) < 1:
                continue
            path = os.path.join(texdir, o['res'].rsplit('.', 1)[0] + '.png')
            if os.path.exists(path):
                t = Image.open(path).convert('RGBA')
                if 'uv' in o:
                    u0, v0, u1, v1 = o['uv']
                    tw, th = t.size
                    box = (min(u0, u1) * tw, min(v0, v1) * th, max(u0, u1) * tw, max(v0, v1) * th)
                    if box[2] - box[0] >= 1 and box[3] - box[1] >= 1:
                        t = t.crop(tuple(int(v) for v in box))
                        if u1 < u0:
                            t = t.transpose(Image.FLIP_LEFT_RIGHT)
                        if v1 < v0:
                            t = t.transpose(Image.FLIP_TOP_BOTTOM)
                t = t.resize((max(1, int(abs(w))), max(1, int(abs(h)))))
                if w < 0:
                    t = t.transpose(Image.FLIP_LEFT_RIGHT)
                if h < 0:
                    t = t.transpose(Image.FLIP_TOP_BOTTOM)
                px = t.load()
                tint = Image.new('RGBA', t.size, (r, g, b, int(a * ga)))
                t = Image.composite(tint, Image.new('RGBA', t.size, (0, 0, 0, 0)), t.split()[3].point(lambda v: v * a * ga / 255))
                img.alpha_composite(t, (int(cx - abs(w) / 2), int(cy - abs(h) / 2)))
            else:
                dr.rectangle([cx - abs(w) / 2, cy - abs(h) / 2, cx + abs(w) / 2, cy + abs(h) / 2], outline=(r, g, b, 160))
        elif o['type'] == 2:
            dr.text((cx, cy), o.get('text', '')[:24] or '<str>', fill=(r, g, b, 255))
        elif o['type'] == 5 and roots:
            dr.text((cx, cy), '%x' % guid, fill=(255, 80, 80, 255))
    img.save(out)
