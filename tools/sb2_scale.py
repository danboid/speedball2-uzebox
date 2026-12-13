"""Downscaling that keeps the 16-colour palette: each output pixel takes one colour from its source box."""
from fractions import Fraction
import numpy as np


def _boxes(img, sx, sy):
    sx, sy = Fraction(sx), Fraction(sy)
    up = np.repeat(np.repeat(img, sy.numerator, 0), sx.numerator, 1)
    bh, bw = sy.denominator, sx.denominator
    H, W = up.shape[0] // bh, up.shape[1] // bw
    up = up[:H * bh, :W * bw].reshape(H, bh, W, bw).transpose(0, 2, 1, 3).reshape(H, W, bh * bw)
    counts = np.stack([(up == c).sum(2) for c in range(16)], 2).astype(np.int32)
    return counts, bh * bw


def scale(img, sx, sy, transparent=None, keep_lines=True, freq=None):
    """the pitch (keep_lines: a colour covering >= 1/3 of a box that is rarer in the whole picture wins,
    so 1-pixel lines survive), or a plain majority with a transparent index"""
    counts, n = _boxes(img, sx, sy)
    if transparent is not None:
        opaque = n - counts[..., transparent]
        counts[..., transparent] = 0
    best = counts.argmax(2)
    if keep_lines:
        if freq is None:
            freq = np.bincount(img.ravel(), minlength=16).astype(float)
        cand = np.where(counts * 3 >= n, freq[None, None, :], np.inf)
        if transparent is not None:
            cand[..., transparent] = np.inf
        rare = cand.argmin(2)
        has = np.isfinite(cand.min(2))
        best = np.where(has, rare, best)
    out = best.astype(np.uint8)
    if transparent is not None:
        out[opaque * 2 < n] = transparent
    return out


def scale_sprite(img, sx, sy, pal_rgb, team=(13, 15), opaque=False):
    """Sprites (colour 0 transparent unless opaque). Majority colour, but:
    - the team colours and the brightest colour (highlights) weigh 3x / 2x, so helmets and visors survive;
    - a box on the silhouette's edge that holds the sprite's darkest colour (the outline) takes it;
    - a box is opaque when opaque pixels cover at least 3/8 of it (sprites keep their mass)."""
    counts, n = _boxes(img, sx, sy)
    lum = np.array([0.3 * r + 0.59 * g + 0.11 * b for r, g, b in pal_rgb])
    wgt = np.ones(16)
    for t in team:
        wgt[t] = 3.0
    wgt[int(np.argmax(lum))] = 2.0
    if opaque:
        return (counts * wgt[None, None, :]).argmax(2).astype(np.uint8)
    trans = counts[..., 0].copy()
    counts[..., 0] = 0
    opq = n - trans
    used = [c for c in range(1, 16) if (img == c).any()]
    dark = min(used, key=lambda c: lum[c]) if used else 1
    score = counts * wgt[None, None, :]
    best = score.argmax(2)
    edge = (trans > 0) & (counts[..., dark] * 4 >= opq)
    best = np.where(edge, dark, best)
    out = best.astype(np.uint8)
    out[opq * 8 < 3 * n] = 0
    return out
