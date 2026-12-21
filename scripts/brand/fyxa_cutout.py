#!/usr/bin/env python3
"""Cut Fyxa out of the background of Script's pictures.

Usage: fyxa_cutout.py WAVING.png LYING.png STANDING.png WRENCH.png OUT_DIR

Writes:
  OUT_DIR/fyxa-waving-waist.png  waving hello, cropped at the waist and
                                 fading out there (Script's pick for the
                                 welcome window)
  OUT_DIR/fyxa-lying.png         lying on her side (Settings > About)
  OUT_DIR/fyxa-standing.png      standing, hands open (README)
  OUT_DIR/fyxa-standing-top.png  the same, her top half only (Settings > Fyxa)
  OUT_DIR/fyxa-wrench.png        holding a wrench, whole figure
  OUT_DIR/fyxa-wrench-waist.png  the same, cropped below her hand on her hip
                                 and fading out there (Settings > Updates,
                                 where she peeks up from the bottom corner)

Fyxa herself is not redrawn or changed: only the background is made
transparent, and the waving picture is cropped. The desktop then draws a
fresh reflection under her with its own glass reflection code
(kernel/x86_64/renderer2d.c), so she seems to hover on the page.

Everything runs on this computer. Needs opencv-python-headless and numpy;
only run it when the source pictures change, since the results are committed.
"""
import sys

import cv2
import numpy as np


def ellipse(size):
    return cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (size, size))


def fill_holes(mask):
    h, w = mask.shape
    outside = mask.copy()
    cv2.floodFill(outside, np.zeros((h + 2, w + 2), np.uint8), (0, 0), 255)
    return mask | (255 - outside)


def finish(image, mask):
    mask = cv2.erode(mask, np.ones((2, 2), np.uint8))
    alpha = cv2.GaussianBlur(mask, (3, 3), 0)
    out = cv2.cvtColor(image, cv2.COLOR_BGR2BGRA)
    out[:, :, 3] = alpha
    ys, xs = np.where(alpha > 8)
    pad = 4
    return out[max(0, ys.min() - pad):ys.max() + pad + 1,
               max(0, xs.min() - pad):xs.max() + pad + 1]


def cut_waving(path):
    """The waving picture sits on a dark navy background with a soft glow.

    Her darker parts (joints, hips, shoulder balls) are the same navy as the
    background, so colour alone can't tell them apart. What always separates
    them is her near-black outline, which is darker than the background next
    to it. So: start from background that is surely outside (far from her
    bright parts) and spread inwards through everything that is not outline,
    stopping at the outline. Whatever the spread never reaches is Fyxa.
    """
    outline_below, thicken, far = 19, 5, 60
    image = cv2.imread(path)
    gray = cv2.cvtColor(image, cv2.COLOR_BGR2GRAY)
    bright = (gray > 140).astype(np.uint8) * 255
    shape = fill_holes(cv2.morphologyEx(bright, cv2.MORPH_CLOSE, ellipse(41)))
    surely_outside = cv2.dilate(shape, ellipse(far)) == 0
    # Thicken the outline a little so the spread can't slip through its
    # soft edge pixels; the cutout is shrunk back by the same amount below.
    outline = cv2.dilate((gray < outline_below).astype(np.uint8),
                         np.ones((thicken, thicken), np.uint8)) > 0
    open_ground = (~outline) | surely_outside
    _, pieces = cv2.connectedComponents(open_ground.astype(np.uint8), connectivity=4)
    reached = np.unique(pieces[surely_outside & open_ground])
    outside = np.isin(pieces, reached[reached > 0])
    fyxa = (~outside).astype(np.uint8) * 255
    count, pieces, _, _ = cv2.connectedComponentsWithStats(fyxa)
    core = cv2.erode(shape, ellipse(15)) > 0
    keep = [i for i in range(1, count) if (core & (pieces == i)).any()]
    fyxa = fill_holes(np.isin(pieces, keep).astype(np.uint8) * 255)
    fyxa = cv2.erode(fyxa, np.ones((thicken, thicken), np.uint8))
    # The little cyan wave marks by her hand have no dark outline of their
    # own, so add every bright piece that is big enough to be part of her.
    count, pieces, stats, _ = cv2.connectedComponentsWithStats(bright)
    for i in range(1, count):
        if stats[i, cv2.CC_STAT_AREA] > 2000:
            fyxa |= cv2.dilate((pieces == i).astype(np.uint8) * 255, ellipse(5))
    return finish(image, fyxa)


def crop_at_waist(picture, waist_row=1070, fade_rows=90):
    # Defaults are for the waving picture; the wrench picture passes its own.
    """Script's pick: cropped at her waist, fading out over the last rows so
    there is no hard edge. (Her picture ends at the knees anyway, and the
    dark leg caps can't be told apart from the dark background there.)"""
    picture = picture[:waist_row].copy()
    ramp = np.linspace(1.0, 0.0, fade_rows)[:, None]
    picture[-fade_rows:, :, 3] = (picture[-fade_rows:, :, 3] * ramp).astype(np.uint8)
    return picture


def cut_on_white(path, pocket_spread=None):
    """A picture on a plain white background: the white that touches the
    picture's edges is background. GrabCut then settles the soft edge pixels,
    and anything the outline fully encloses (like a white highlight on her
    head) stays part of her.

    Where a pose closes a gap off from the edge (a hand on her hip), that
    trapped gap is still background. pocket_spread tells it apart: in a
    picture whose background is pure grey-free white, an enclosed white area
    whose colour spread averages below this is background, while her own
    white plating is faintly tinted and stays."""
    image = cv2.imread(path)
    gray = cv2.cvtColor(image, cv2.COLOR_BGR2GRAY)
    spread = image.max(2).astype(int) - image.min(2)
    whiteish = ((gray > 235) & (spread < 18)).astype(np.uint8)
    count, pieces, stats, _ = cv2.connectedComponentsWithStats(whiteish)
    edge = set(np.unique(np.concatenate(
        [pieces[0], pieces[-1], pieces[:, 0], pieces[:, -1]]))) - {0}
    pockets = np.zeros(gray.shape, bool)
    if pocket_spread is not None:
        for i in range(1, count):
            if i in edge or stats[i, cv2.CC_STAT_AREA] < 1000:
                continue
            if spread[pieces == i].mean() < pocket_spread:
                pockets |= pieces == i
    background = np.isin(pieces, list(edge)) | pockets
    mask = np.full(gray.shape, cv2.GC_PR_FGD, np.uint8)
    mask[background] = cv2.GC_PR_BGD
    mask[cv2.erode(background.astype(np.uint8), np.ones((9, 9), np.uint8)) > 0] = cv2.GC_BGD
    cv2.grabCut(image, mask, None, np.zeros((1, 65)), np.zeros((1, 65)), 4,
                cv2.GC_INIT_WITH_MASK)
    fyxa = np.where((mask == cv2.GC_FGD) | (mask == cv2.GC_PR_FGD), 255, 0).astype(np.uint8)
    fyxa = fill_holes(cv2.morphologyEx(fyxa, cv2.MORPH_CLOSE, ellipse(9)))
    fyxa[pockets] = 0
    return finish(image, fyxa)


def main():
    if len(sys.argv) != 6:
        raise SystemExit(__doc__)
    out = sys.argv[5].rstrip("/")
    # A short fade only: the welcome window shows her peeking up from its
    # bottom edge, so the cut line sits on that edge and needs no long fade.
    cv2.imwrite(out + "/fyxa-waving-waist.png", crop_at_waist(cut_waving(sys.argv[1]), 1070, 8))
    cv2.imwrite(out + "/fyxa-lying.png", cut_on_white(sys.argv[2]))
    standing = cut_on_white(sys.argv[3])
    cv2.imwrite(out + "/fyxa-standing.png", standing)
    # Script's pick for the Fyxa page: only her top half, cut just under
    # her waist band, where she peeks up from the window's bottom edge.
    cv2.imwrite(out + "/fyxa-standing-top.png", crop_at_waist(standing, 800, 8))
    # Her hand on her hip closes off a gap of pure white background.
    wrench = cut_on_white(sys.argv[4], pocket_spread=0.5)
    cv2.imwrite(out + "/fyxa-wrench.png", wrench)
    cv2.imwrite(out + "/fyxa-wrench-waist.png", crop_at_waist(wrench, 640, 70))


if __name__ == "__main__":
    main()
