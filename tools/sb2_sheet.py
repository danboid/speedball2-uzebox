#!/usr/bin/env python3
"""Sprite sheets: the scaled frames as indexed PNGs, to touch up by hand and build back in.

    make assets ...                      # writes build/sheets/players.png, bigball.png, entities.png
    (edit copies of them, keeping the palette and the layout)
    make assets ... SHEETS=mysheets      # builds with the edited frames

Layout: 16 frames a row, each in a cell of the frame's size with a 1-pixel magenta gutter (palette
index 16) to the right and below. Palette indices 0-15 are the match palette; index 0 is transparent
(it is marked so in the PNG). Frames are in the set's order (players bank 0-129, big ball 130-134,
entities 0-34 then 55-87). Pixels in any other colour are mapped to the nearest palette colour.
"""
import numpy as np
from pathlib import Path

PER_ROW = 16
GUTTER = 16


def _layout(frames):
    fh = max(f.shape[0] for _, f in frames)
    fw = max(f.shape[1] for _, f in frames)
    rows = (len(frames) + PER_ROW - 1) // PER_ROW
    return fw, fh, rows


def export(path, frames, pal_rgb):
    from PIL import Image
    fw, fh, rows = _layout(frames)
    img = np.full((rows * (fh + 1), PER_ROW * (fw + 1)), GUTTER, np.uint8)
    for k, (_, f) in enumerate(frames):
        y, x = (k // PER_ROW) * (fh + 1), (k % PER_ROW) * (fw + 1)
        img[y:y + f.shape[0], x:x + f.shape[1]] = f
    im = Image.fromarray(img, 'P')
    pal = [c for rgb in pal_rgb for c in rgb] + [255, 0, 255]
    im.putpalette(pal + [0] * (768 - len(pal)))
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    im.save(path, transparency=0)


def apply(path, frames, pal_rgb):
    """frames with those of an edited sheet, if it exists"""
    from PIL import Image
    path = Path(path)
    if not path.exists():
        return frames
    im = Image.open(path)
    fw, fh, rows = _layout(frames)
    if im.mode == 'P' and im.getpalette()[:48] == [c for rgb in pal_rgb for c in rgb]:
        idx = np.array(im)
        if 'transparency' in im.info and isinstance(im.info['transparency'], int):
            idx = np.where(idx == im.info['transparency'], 0, idx)
    else:
        rgba = np.array(im.convert('RGBA')).astype(int)
        pal = np.array(list(pal_rgb) + [(255, 0, 255)])
        d = ((rgba[..., None, :3] - pal[None, None]) ** 2).sum(-1)
        idx = d.argmin(-1)
        idx[rgba[..., 3] < 128] = 0
    out = []
    for k, (i, f) in enumerate(frames):
        y, x = (k // PER_ROW) * (fh + 1), (k % PER_ROW) * (fw + 1)
        g = idx[y:y + f.shape[0], x:x + f.shape[1]].astype(np.uint8)
        g[g > 15] = 0
        out.append((i, g))
    print('sheet %s: %d frames read' % (path, len(out)))
    return out
