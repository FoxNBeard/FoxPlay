"""Build FoxPlay's image assets from the SVG sources in assets/:
  src/res/logo_96.png, logo_256.png   (in-app logo, crisp at ~24-64 px and up to 128 px)
  src/res/controller.png              (DualSense in the home screen circle, from controller-simple.svg)
  src/foxplay.ico                     (exe / taskbar / desktop icon, every Windows size rendered directly)
  docs/logo.png                       (512 px preview)
Run: python tools/make_assets.py"""
import io, os, sys
from PIL import Image
sys.path.insert(0, os.path.dirname(__file__))
from render_svg import render

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
A = lambda *p: os.path.join(ROOT, *p)
os.makedirs(A('src', 'res'), exist_ok=True)
tmp = A('build', 'asset-tmp')
os.makedirs(tmp, exist_ok=True)

render(A('assets', 'logo.svg'), A('src', 'res', 'logo_96.png'), 96)
render(A('assets', 'logo.svg'), A('src', 'res', 'logo_256.png'), 256)
render(A('assets', 'logo.svg'), A('docs', 'logo.png'), 512)
render(A('assets', 'controller-simple.svg'), A('src', 'res', 'controller.png'), 400, 280)

# ICO: render each size straight from the vector (sharper than downscaling one big bitmap)
sizes = [256, 64, 48, 40, 32, 24, 20, 16]
imgs = []
for s in sizes:
    p = os.path.join(tmp, f'ico_{s}.png')
    render(A('assets', 'logo.svg'), p, s)
    imgs.append(Image.open(p).convert('RGBA'))
# Pillow writes one image per requested size from the first image; build the file manually instead
import struct
def ico_bytes(images):
    entries, blobs = [], []
    offset = 6 + 16 * len(images)
    for im in images:
        w, h = im.size
        if w >= 256:
            b = io.BytesIO()
            im.save(b, 'PNG')
            data = b.getvalue()
        else:
            # small sizes as classic 32-bit DIBs: every Windows icon reader handles these
            px = im.tobytes('raw', 'BGRA')
            rows = [px[y * w * 4:(y + 1) * w * 4] for y in range(h)][::-1]
            mask_row = ((w + 31) // 32) * 4
            data = struct.pack('<IiiHHIIiiII', 40, w, h * 2, 1, 32, 0, w * h * 4 + mask_row * h, 0, 0, 0, 0)
            data += b''.join(rows) + bytes(mask_row * h)
        entries.append(struct.pack('<BBBBHHII', w % 256, h % 256, 0, 0, 1, 32, len(data), offset))
        blobs.append(data)
        offset += len(data)
    return struct.pack('<HHH', 0, 1, len(images)) + b''.join(entries) + b''.join(blobs)
with open(A('src', 'foxplay.ico'), 'wb') as f:
    f.write(ico_bytes(imgs))
for p in ['logo_96.png', 'logo_256.png', 'controller.png']:
    print(p, Image.open(A('src', 'res', p)).size)
print('foxplay.ico', sizes)
