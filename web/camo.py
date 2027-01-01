#!/usr/bin/env python3
"""Draws docs/play/camo.png: dark woodland camouflage for the FM-1's casing."""
import os, sys
import numpy as np
from PIL import Image
M = 130                                   # drawn bigger and trimmed, so the bending never runs out at an edge
W, H = 1600 + 2 * M, 992 + 2 * M
BASE, OLIVE, BROWN, BLACK = (44, 50, 42), (59, 68, 49), (58, 50, 40), (25, 27, 26)
rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 174)
def noise(cell_x, cell_y):
    """Smooth random hills, with features about this many pixels across."""
    g = rng.random((H // cell_y + 3, W // cell_x + 3)).astype(np.float32)
    im = Image.fromarray(g).resize((g.shape[1] * cell_x, g.shape[0] * cell_y), Image.BICUBIC)
    return np.asarray(im)[:H, :W]
yy, xx = np.mgrid[0:H, 0:W]
def blobs(cell_x, cell_y, share):
    n = noise(cell_x, cell_y) + .45 * noise(cell_x // 2, cell_y // 2) + .12 * noise(cell_x // 5, cell_y // 5)
    bend_x, bend_y = (noise(190, 150) - .5) * 190, (noise(190, 150) - .5) * 120        # so nothing is round
    n = n[np.clip(yy + bend_y, 0, H - 1).astype(int), np.clip(xx + bend_x, 0, W - 1).astype(int)]
    edge = np.quantile(n, 1 - share)
    return np.clip((n - edge) * 260 + .5, 0, 1)[..., None]          # a printed edge: sharp, not jagged
im = np.ones((H, W, 3)) * BASE
for color, mask in ((OLIVE, blobs(230, 130, .36)), (BROWN, blobs(210, 120, .27)), (BLACK, blobs(170, 84, .2))): im = im * (1 - mask) + np.array(color) * mask
Image.fromarray(im[M:-M, M:-M].round().astype(np.uint8)).quantize(32, dither=Image.Dither.NONE).save(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../docs/play/camo.png"), optimize=True)
