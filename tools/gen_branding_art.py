"""NF20: draws the Bayview Police artwork and writes art/textures/: one PNG per texture and textures.json (where MW's
Rockport marks are erased; art_override.py). The shield is art/badge/bayview_badge.png (the user's design, sketch
no. 3, 2026-11-30); "BPD" lettering is drawn here.

usage: python tools/gen_branding_art.py
"""
import json
import os

from PIL import Image, ImageDraw, ImageFont

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(REPO, 'art', 'textures')
S = 4   # drawn at 4x, then shrunk
WHITE = (255, 255, 255, 255)
BADGE = os.path.join(REPO, 'art', 'badge', 'bayview_badge.png')


def font(px):
    return ImageFont.truetype(r'C:\Windows\Fonts\arialbd.ttf', px)


def label(string, w, h, colour):
    """The string stretched into w x h pixels (4x), on a transparent layer."""
    f = font(160)
    l, t, r, b = f.getbbox(string)
    layer = Image.new('RGBA', (r - l, b - t), colour[:3] + (0,))
    ImageDraw.Draw(layer).text((-l, -t), string, font=f, fill=colour)
    return layer.resize((max(1, int(w)), max(1, int(h))), Image.LANCZOS)


def put(img, string, box, colour, angle=0):
    """label() centred in box (x0, y0, x1, y1, texture pixels); angle: degrees anticlockwise."""
    x0, y0, x1, y1 = (v * S for v in box)
    layer = label(string, x1 - x0, y1 - y0, colour)
    if angle:
        layer = layer.rotate(angle, Image.BICUBIC, expand=True)
    img.alpha_composite(layer, (int((x0 + x1 - layer.width) / 2), int((y0 + y1 - layer.height) / 2)))


def shield(w, h):
    """The Bayview badge as large as fits w x h texture pixels, proportions kept (returned at 4x)."""
    badge = Image.open(BADGE).convert('RGBA')
    k = min(w * S / badge.width, h * S / badge.height)
    return badge.resize((max(1, round(badge.width * k)), max(1, round(badge.height * k))), Image.LANCZOS)


def canvas(size):
    return Image.new('RGBA', (size * S, size * S), (255, 255, 255, 0))


def place(img, patch, box, angle=0):
    """A 4x patch centred in box (texture pixels), rotated anticlockwise."""
    x0, y0, x1, y1 = (v * S for v in box)
    if angle:
        patch = patch.rotate(angle, Image.BICUBIC, expand=True)
    img.alpha_composite(patch, (int((x0 + x1 - patch.width) / 2), int((y0 + y1 - patch.height) / 2)))


def main():
    os.makedirs(OUT, exist_ok=True)
    spec = {}

    def save(name, img, size, erase):
        img.resize((size[0], size[1]), Image.LANCZOS).save(os.path.join(OUT, name + '.png'))
        spec[name] = {'size': list(size), 'erase': erase}

    def clear(*box):
        return {'box': list(box), 'mode': 'clear'}

    def ellipse(box, from_):
        return {'box': list(box), 'mode': 'ellipse', 'from': list(from_)}

    def smooth(*box):
        return {'box': list(box), 'mode': 'smooth'}

    # Car decals (DXT3): MW's city seal and "RPD"
    for name, bottom in (('COPMIDSIZE_BADGING', 220), ('COPGHOST_BADGING', 220), ('COPMIDSIZEINT_BADGING', 220), ('COPSUV_BADGING', 192),
                         ('COPSUVL_BADGING', 192)):
        img = canvas(256)
        place(img, shield(194, bottom - 4), (60, 4, 254, bottom))
        put(img, 'BPD', (199, 227, 254, 254), WHITE)
        save(name, img, (256, 256), [clear(56, 0, 256, 224 if bottom == 220 else 196), clear(196, 224, 256, 256)])

    # Painted skins (512): the seal three times (a side, the roof / hood, the other side) and "RPD" twice
    skins = {
        'COPGTO_SKIN1': dict(seals=[((251, 27, 297, 77), 180, (240, 50)), ((383, 179, 429, 221), 90, (372, 168)),
                                    ((251, 327, 297, 377), 0, (240, 350))],
                             rpd=[((375, 449, 401, 463), (370, 470)), ((439, 449, 469, 463), (472, 470))], ink=WHITE),
        'COPSPORT_SKIN1': dict(seals=[((231, 20, 277, 72), 180, (225, 50)), ((359, 181, 405, 222), 90, (340, 170)),
                                      ((231, 326, 277, 378), 0, (225, 340))],
                               rpd=[((347, 448, 373, 464), (344, 455)), ((469, 448, 495, 464), (480, 468))], ink=WHITE, lift=2),
        'COPSPORTHENCH_SKIN1': dict(seals=[((231, 21, 277, 72), 180, (220, 50)), ((360, 181, 405, 221), 90, (340, 170)),
                                           ((231, 328, 277, 379), 0, (220, 350))],
                                    rpd=[((347, 448, 373, 464), (330, 455)), ((469, 448, 495, 464), (500, 455))],
                                    ink=(38, 38, 38, 255), lift=2),
    }
    for name, s in skins.items():
        img, erase = canvas(512), []
        for box, angle, from_ in s['seals']:
            w, h = box[2] - box[0], box[3] - box[1]
            if angle == 90:
                w, h = h, w
            place(img, shield(w - 2, h), box, angle)
            erase.append(ellipse(box, from_))
        for box, from_ in s['rpd']:
            erase.append(smooth(*box))
            cx, cy = (box[0] + box[2]) / 2, (box[1] + box[3]) / 2
            up = s.get('lift', 0)   # the Corvettes' panel cuts the bottom row off: B would read as R
            put(img, 'BPD', (cx - 9, cy - 4.5 - up, cx + 9, cy + 4.5 - up), s['ink'])
        save(name, img, (512, 512), erase)

    # Drivers: the shoulder patch (lies on its side in the sheet, top to the right)
    for name in ('DRIVER_COP', 'COPSPORT_DRIVER'):
        img = canvas(256)
        place(img, shield(26, 29), (207, 99, 237, 122), -90)
        save(name, img, (256, 256), [smooth(204, 96, 240, 125)])

    # Arrest-scene officers: the vest's "RPD" and the shoulder patch
    for name in ('GUS_COP_BODY_GEAR_COLOR', 'ROB_COP_BODY_GEAR_COLOR'):
        img = canvas(512)
        put(img, 'BPD', (78, 420, 137, 443), (222, 222, 222, 235))
        place(img, shield(22, 24), (475, 377, 497, 400))
        save(name, img, (512, 512), [smooth(72, 416, 142, 448), smooth(473, 375, 499, 401)])
    img = canvas(256)   # FCOP01_GEAR: the lettering runs down to the right
    put(img, 'BPD', (136, 171, 166, 183), (222, 222, 222, 235), -11)
    place(img, shield(13, 15), (92, 113, 104, 127))
    save('FCOP01_GEAR', img, (256, 256), [smooth(129, 169, 169, 188), smooth(91, 112, 105, 127)])
    img = canvas(512)
    put(img, 'BPD', (273, 343, 333, 366), (222, 222, 222, 235), -11)
    place(img, shield(26, 28), (184, 225, 208, 253))
    save('CORRIN_COP_BODY_GEAR_CO', img, (512, 512), [smooth(258, 339, 338, 375), smooth(182, 223, 210, 253)])

    # MW's infraction ticket: the city crest in its corner, as faded print
    img = Image.new('RGBA', (512 * S, 256 * S), (255, 255, 255, 0))
    crest = shield(96, 104)
    grey = Image.new('RGBA', crest.size, (96, 92, 80, 255))
    lum = crest.convert('L')
    alpha = lum.point(lambda v: 25 + (255 - v) * 150 // 255)   # the badge's dark parts print darkest
    grey.putalpha(Image.composite(alpha, Image.new('L', crest.size, 0), crest.getchannel('A')))
    place(img, grey, (22, 8, 118, 112))
    save('INFRACTION_TICKET', img, (512, 256), [smooth(6, 4, 154, 118)])

    with open(os.path.join(OUT, 'textures.json'), 'w', newline='\n') as f:
        f.write('{\n' + ',\n'.join('  %s: %s' % (json.dumps(k), json.dumps(v)) for k, v in spec.items()) + '\n}\n')
    print('wrote %d textures to %s' % (len(spec), OUT))


if __name__ == '__main__':
    main()
