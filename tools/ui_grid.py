#!/usr/bin/env python3
"""Compose mock/emulator screenshots into one labelled preview grid.
usage: tools/ui_grid.py OUT.png IMG... [--cols N] [--scale S]"""
import sys, os
from PIL import Image, ImageDraw, ImageFont
args = sys.argv[1:]
cols, scale = 6, 1.0
if '--cols' in args: i = args.index('--cols'); cols = int(args[i+1]); del args[i:i+2]
if '--scale' in args: i = args.index('--scale'); scale = float(args[i+1]); del args[i:i+2]
out, paths = args[0], [p for p in args[1:] if os.path.isfile(p)]
if not paths: sys.exit('no images')
W, H, LAB, PAD = int(240*scale), int(432*scale), 30, 14
rows = (len(paths) + cols - 1) // cols
sheet = Image.new('RGB', (PAD + cols*(W+PAD), PAD + rows*(H+LAB+PAD)), (24, 24, 28))
d = ImageDraw.Draw(sheet)
try: f = ImageFont.truetype('/System/Library/Fonts/Supplemental/Arial.ttf', 13)
except Exception: f = ImageFont.load_default()
for k, p in enumerate(paths):
    im = Image.open(p).convert('RGB').resize((W, H), Image.NEAREST)
    x, y = PAD + (k % cols)*(W+PAD), PAD + (k // cols)*(H+LAB+PAD)
    sheet.paste(im, (x, y + LAB))
    name = os.path.splitext(os.path.basename(p))[0]
    d.text((x, y + 8), name[:34], fill=(220, 220, 220), font=f)
sheet.save(out)
print(out, len(paths), 'screens', sheet.size)
