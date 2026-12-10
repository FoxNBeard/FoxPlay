"""Render an SVG to a transparent PNG with headless Chrome. Usage: python render_svg.py in.svg out.png size"""
import os, subprocess, sys, tempfile, pathlib

CHROME = r'C:\Program Files\Google\Chrome\Application\chrome.exe'

def render(svg_path, png_path, w, h=None):
    h = h or w
    svg = pathlib.Path(svg_path).read_text(encoding='utf-8')
    html = f'''<!doctype html><html><head><style>html,body{{margin:0;padding:0;background:transparent;overflow:hidden}}
svg{{display:block;width:{w}px;height:{h}px}}</style></head><body>{svg}</body></html>'''
    tmp = pathlib.Path(tempfile.gettempdir()) / 'foxplay_svg_render.html'
    tmp.write_text(html, encoding='utf-8')
    out = os.path.abspath(png_path)
    subprocess.run([CHROME, '--headless=new', '--disable-gpu', '--hide-scrollbars', '--force-device-scale-factor=1',
                    '--default-background-color=00000000', f'--window-size={w},{h}', f'--screenshot={out}',
                    tmp.as_uri()], capture_output=True, timeout=60)
    return out

if __name__ == '__main__':
    w = int(sys.argv[3])
    h = int(sys.argv[4]) if len(sys.argv) > 4 else w
    print(render(sys.argv[1], sys.argv[2], w, h))
