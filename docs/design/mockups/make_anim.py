#!/usr/bin/env python3
"""生成 C 风格（流体光晕）的动效预览 GIF。

左侧「就绪」= 冷蓝色系，右侧「录音中」= 红洋红色系。
24 帧一循环，用来感受光斑流动与符号呼吸的节奏。

    python docs/design/mockups/make_anim.py
"""
import os
import math

from PIL import Image, ImageDraw, ImageFilter, ImageChops, ImageFont

import make_mockups as M

FRAMES = 24
FPS_MS = 45


def frame(blobs, t, symbol):
    N = M.S * M.SS
    img = M._scrim(M._aurora(t, blobs)).convert("RGBA")
    d = ImageDraw.Draw(img, "RGBA")
    cx = cy = N * 0.44
    if symbol == "idle":
        # 呼吸的同心环
        for i, (rr, base) in enumerate(((14, 110), (20, 52))):
            wob = 1.0 + 0.06 * math.sin(t * 2 + i * 1.4)
            r = rr * M.SS * wob
            d.ellipse([cx - r, cy - r, cx + r, cy + r],
                      outline=(255, 255, 255, base), width=1 * M.SS)
        core = 4.2 + 0.5 * math.sin(t * 2)
        d.ellipse([cx - core * M.SS, cy - core * M.SS,
                   cx + core * M.SS, cy + core * M.SS],
                  fill=(255, 255, 255, 215))
        label = "就绪"
    else:
        for i, (rr, base) in enumerate(((13, 130), (19, 72), (26, 34))):
            wob = 1.0 + 0.07 * math.sin(t * 2.4 + i * 1.2)
            r = rr * M.SS * wob
            d.ellipse([cx - r, cy - r, cx + r, cy + r],
                      outline=(255, 235, 235, base), width=1 * M.SS)
        core = 5 + 0.6 * math.sin(t * 2.4)
        d.ellipse([cx - core * M.SS, cy - core * M.SS,
                   cx + core * M.SS, cy + core * M.SS],
                  fill=(255, 246, 246, 235))
        label = "录音中"

    f = M.font(M.CN, 12 * M.SS)
    bb = d.textbbox((0, 0), label, font=f)
    d.text((cx - (bb[2] - bb[0]) / 2, 96 * M.SS), label, font=f, fill=(242, 244, 250, 240))
    return M.finish(img)


def main():
    frames = []
    for i in range(FRAMES):
        t = i / FRAMES * math.pi * 2
        idle = frame(M.AURORA_IDLE, t, "idle")
        rec = frame(M.AURORA_REC, t + 1.2, "rec")
        sheet = Image.new("RGB", (idle.width * 2 + 16, idle.height), (14, 14, 18))
        sheet.paste(idle, (0, 0))
        sheet.paste(rec, (idle.width + 16, 0))
        frames.append(sheet.convert("P", palette=Image.ADAPTIVE, colors=128))

    out = os.path.join(M.OUT, "C_aurora_anim.gif")
    frames[0].save(out, save_all=True, append_images=frames[1:],
                   duration=FPS_MS, loop=0, optimize=True)
    print("wrote", out, f"({FRAMES} frames, {FRAMES * FPS_MS}ms/loop)")


if __name__ == "__main__":
    main()
