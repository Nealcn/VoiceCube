#!/usr/bin/env python3
"""生成 128×128 屏幕显示重设计的四种风格示意图。

用 PIL 模拟固件渲染管线的能力（径向渐变、alpha 混合、AA 圆形、
发光、模糊），输出与实际 GC9107 同尺寸的 PNG（再按最近邻放大 4 倍，
以便看清像素结构）。仅用于设计评审，不参与固件构建。

    python docs/design/mockups/make_mockups.py
"""
import os
import math
import random

from PIL import Image, ImageDraw, ImageFilter, ImageFont, ImageChops

S = 128          # 逻辑屏幕尺寸（与 GC9107 一致）
SS = 4           # 超采样倍数（模拟固件的抗锯齿）
SCALE = 4        # 输出放大倍数（最近邻）

CN = r"C:\Windows\Fonts\simhei.ttf"
MONO = r"C:\Windows\Fonts\consola.ttf"
OUT = os.path.dirname(os.path.abspath(__file__))

FONTS = {}


def font(path, size):
    key = (path, size)
    if key not in FONTS:
        FONTS[key] = ImageFont.truetype(path, size)
    return FONTS[key]


def new_canvas(bg):
    """返回 SS 倍超采样画布 + ImageDraw"""
    img = Image.new("RGB", (S * SS, S * SS), bg)
    return img, ImageDraw.Draw(img, "RGBA")


def finish(img):
    """超采样降采样到 128，再最近邻放大到 512"""
    small = img.resize((S, S), Image.LANCZOS)
    return small.resize((S * SCALE, S * SCALE), Image.NEAREST)


def radial_gradient(size, cx, cy, inner, outer, power=1.0):
    """径向渐变图层。inner/outer 为 (r,g,b)"""
    w, h = size
    base = Image.new("RGB", (w, h), outer)
    # 用 numpy 之外的办法：用逐行渐变 + 圆形遮罩近似足够快
    grad = Image.new("RGB", (w, h))
    dr = ImageDraw.Draw(grad)
    steps = 64
    for i in range(steps):
        t = i / (steps - 1)
        c = tuple(int(inner[k] + (outer[k] - inner[k]) * t) for k in range(3))
        r = int(max(w, h) * (1.0 - t * 0.92) * power)
        dr.ellipse([cx - r, cy - r, cx + r, cy + r], fill=c)
    grad = grad.filter(ImageFilter.GaussianBlur(w * 0.06))
    return Image.composite(base, grad, Image.new("L", (w, h), 0)) if False else base


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def glow_ring(img, cx, cy, r, color, width, alpha=255, blur=0):
    """发光圆环（先模糊叠加再做辉光）"""
    layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    d.ellipse([cx - r, cy - r, cx + r, cy + r], outline=color + (alpha,), width=width)
    if blur:
        layer = layer.filter(ImageFilter.GaussianBlur(blur))
    return Image.alpha_composite(img, layer)


def paste_glow(base, layer, blur, strength=1.0):
    """把 layer 当作辉光源叠加到 base 上"""
    g = layer.filter(ImageFilter.GaussianBlur(blur))
    if strength != 1.0:
        a = g.split()[3].point(lambda v: int(v * strength))
        g.putalpha(a)
    return Image.alpha_composite(base, g)


def mic_glyph(d, cx, cy, scale, color, width=0):
    """麦克风图形：胶囊 + 支架 + 底座"""
    w = 9 * scale
    h = 20 * scale
    x0, x1 = cx - w / 2, cx + w / 2
    y0, y1 = cy - h / 2 - 3 * scale, cy + h / 2 - 3 * scale
    if width == 0:
        d.rounded_rectangle([x0, y0, x1, y1], radius=w / 2, fill=color)
    else:
        d.rounded_rectangle([x0, y0, x1, y1], radius=w / 2, outline=color, width=width)
    # 支架弧
    d.arc([cx - w * 1.15, y0 + h * 0.15, cx + w * 1.15, y0 + h * 1.45],
          start=15, end=165, fill=color, width=width or int(2 * scale))
    # 立柱与底座
    d.line([cx, y0 + h * 1.32, cx, y0 + h * 1.95], fill=color, width=width or int(2 * scale))
    d.line([cx - w * 0.85, y0 + h * 1.95, cx + w * 0.85, y0 + h * 1.95],
           fill=color, width=width or int(2 * scale))


# ============================================================
# A. 极简扁平 Flat / Swiss
# ============================================================
def style_a_flat():
    out = {}
    # ---- 就绪 ----
    img, d = new_canvas((17, 19, 26))
    accent = (76, 141, 255)
    white = (232, 236, 244)
    cx = cy = S * SS * 0.5
    r = 20 * SS
    d.ellipse([cx - r, cy - r, cx + r, cy + r], outline=accent + (255,), width=2 * SS)
    d.ellipse([cx - 6 * SS, cy - 6 * SS, cx + 6 * SS, cy + 6 * SS], fill=accent + (255,))
    # BLE 指示点
    d.ellipse([S * SS - 15 * SS, 8 * SS, S * SS - 9 * SS, 14 * SS], fill=(64, 255, 130, 255))
    # 标签
    f = font(CN, 12 * SS)
    t = "就绪"
    bb = d.textbbox((0, 0), t, font=f)
    d.text((cx - (bb[2] - bb[0]) / 2, 92 * SS), t, font=f, fill=white + (255,))
    out["idle"] = finish(img)

    # ---- 录音中 ----
    img, d = new_canvas((17, 19, 26))
    accent = (255, 77, 79)
    white = (232, 236, 244)
    cx = cy = S * SS * 0.46
    mic_glyph(d, cx, cy, 1.15 * SS, white + (255,), width=int(2.2 * SS))
    # 一圈极细的涟漪
    for rr, al in ((30, 90), (38, 45)):
        d.ellipse([cx - rr * SS, cy - rr * SS, cx + rr * SS, cy + rr * SS],
                  outline=accent + (al,), width=1 * SS)
    f = font(CN, 12 * SS)
    t = "录音中"
    bb = d.textbbox((0, 0), t, font=f)
    d.text((cx - (bb[2] - bb[0]) / 2, 96 * SS), t, font=f, fill=accent + (255,))
    out["rec"] = finish(img)
    return out


# ============================================================
# B. 柔和立体 Soft depth
# ============================================================
def _soft_bg():
    """多层径向 + 暗角 + 噪点"""
    N = S * SS
    img = Image.new("RGB", (N, N), (5, 7, 15))
    # 主光
    for (cx, cy, rad, col, strength) in [
        (0.42, 0.30, 0.72, (28, 52, 118), 1.0),
        (0.72, 0.78, 0.50, (12, 26, 68), 0.8),
    ]:
        layer = Image.new("RGB", (N, N), (0, 0, 0))
        d = ImageDraw.Draw(layer)
        r = N * rad
        x, y = N * cx, N * cy
        # 逐层叠加做柔和衰减
        for i in range(40):
            t = i / 39
            c = lerp(col, (0, 0, 0), t * 0.95)
            rr = r * (1 - t * 0.92)
            d.ellipse([x - rr, y - rr, x + rr, y + rr], fill=c)
        layer = layer.filter(ImageFilter.GaussianBlur(N * 0.05))
        img = Image.blend(img, ImageChops.add(img, layer), strength)
    # 暗角
    vig = Image.new("L", (N, N), 0)
    dv = ImageDraw.Draw(vig)
    dv.ellipse([-N * 0.25, -N * 0.25, N * 1.25, N * 1.25], fill=255)
    vig = vig.filter(ImageFilter.GaussianBlur(N * 0.18))
    img = Image.composite(img, Image.new("RGB", (N, N), (2, 3, 8)), vig)
    # 噪点（胶片颗粒）
    noise = Image.effect_noise((N, N), 12).convert("L")
    img = Image.blend(img, Image.merge("RGB", (noise, noise, noise)), 0.035)
    return img


def _glass_card(img, box, radius, tint, border, highlight=60):
    """玻璃卡片：投影 + 半透明面 + 上缘渐隐高光 + 1px 描边。

    高光必须用「渐隐 alpha × 圆角遮罩」实现，否则会画成超出卡片的一根
    横条，看起来像个罐子而不是玻璃。
    """
    x0, y0, x1, y1 = box
    # 投影
    shadow = Image.new("RGBA", img.size, (0, 0, 0, 0))
    ImageDraw.Draw(shadow).rounded_rectangle(
        [x0, y0 + 6 * SS, x1, y1 + 6 * SS], radius=radius, fill=(0, 0, 0, 150))
    img = Image.alpha_composite(img, shadow.filter(ImageFilter.GaussianBlur(10 * SS)))

    # 卡片形状遮罩
    mask = Image.new("L", img.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle([x0, y0, x1, y1], radius=radius, fill=255)

    # 上缘高光：上半部的白 → 垂直渐隐，再乘以卡片遮罩
    cw_i, ch_i = max(1, int(x1 - x0)), max(1, int(y1 - y0))
    grad = Image.new("L", (cw_i, ch_i), 0)
    dg = ImageDraw.Draw(grad)
    hh = max(1, int(ch_i * 0.55))
    for i in range(hh):
        dg.line([(0, i), (cw_i, i)], fill=int(highlight * (1 - i / hh)))
    small = Image.new("RGBA", (cw_i, ch_i), (255, 255, 255, 0))
    small.putalpha(grad)
    hl = Image.new("RGBA", img.size, (0, 0, 0, 0))
    hl.paste(small, (int(x0), int(y0)))
    hl.putalpha(ImageChops.multiply(hl.split()[3], mask))
    img = Image.alpha_composite(img, hl)

    # 半透明面 + 描边
    face = Image.new("RGBA", img.size, (0, 0, 0, 0))
    ImageDraw.Draw(face).rounded_rectangle([x0, y0, x1, y1], radius=radius,
                                           fill=tint, outline=border, width=1 * SS)
    return Image.alpha_composite(img, face)


def _orb(img, cx, cy, r_core, core_col, halo_col, halo_steps=9, halo_max=26):
    """发光球体：亮核 + 多层递减 alpha 的柔光晕（固件里用 blend_px 逐层画）"""
    for i in range(halo_steps, 0, -1):
        rr = r_core + (halo_max * i / halo_steps) * SS
        a = int(150 * (1 - i / halo_steps) ** 2)
        layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
        ImageDraw.Draw(layer).ellipse([cx - rr, cy - rr, cx + rr, cy + rr],
                                      fill=halo_col + (a,))
        img = Image.alpha_composite(img, layer.filter(ImageFilter.GaussianBlur(4 * SS)))
    d = ImageDraw.Draw(img, "RGBA")
    d.ellipse([cx - r_core * SS, cy - r_core * SS, cx + r_core * SS, cy + r_core * SS],
              fill=core_col + (255,))
    return img


def style_b_soft():
    out = {}
    N = S * SS
    # ---- 就绪 ----
    img = _soft_bg().convert("RGBA")
    cx = cy = N * 0.46
    img = _orb(img, cx, cy, 9, (235, 244, 255), (150, 195, 255))
    d = ImageDraw.Draw(img, "RGBA")
    # 细亮环
    r = 19 * SS
    d.ellipse([cx - r, cy - r, cx + r, cy + r], outline=(214, 232, 255, 110), width=1 * SS)
    d.ellipse([N - 14 * SS, 9 * SS, N - 9 * SS, 14 * SS], fill=(64, 255, 130, 255))
    f = font(CN, 13 * SS)
    t = "就绪"
    bb = d.textbbox((0, 0), t, font=f)
    d.text((cx - (bb[2] - bb[0]) / 2, 97 * SS), t, font=f, fill=(232, 238, 250, 255))
    out["idle"] = finish(img)

    # ---- 录音中 ----
    img = Image.new("RGB", (N, N), (6, 6, 12)).convert("RGBA")
    for (cx2, cy2, rad, col) in [(0.44, 0.36, 0.66, (168, 40, 42)),
                                 (0.72, 0.76, 0.48, (86, 16, 20))]:
        layer = Image.new("RGB", img.size, (0, 0, 0))
        dl = ImageDraw.Draw(layer)
        r = N * rad
        x, y = N * cx2, N * cy2
        for i in range(40):
            t = i / 39
            c = lerp(col, (0, 0, 0), t * 0.95)
            rr = r * (1 - t * 0.92)
            dl.ellipse([x - rr, y - rr, x + rr, y + rr], fill=c)
        layer = layer.filter(ImageFilter.GaussianBlur(N * 0.05))
        img = Image.alpha_composite(img, layer.convert("RGBA"))
    vig = Image.new("L", img.size, 0)
    dv = ImageDraw.Draw(vig)
    dv.ellipse([-N * 0.25, -N * 0.25, N * 1.25, N * 1.25], fill=255)
    vig = vig.filter(ImageFilter.GaussianBlur(N * 0.18))
    img = Image.composite(img, Image.new("RGBA", img.size, (3, 3, 8, 255)), vig)

    # 麦克风的柔光 + 涟漪（不再叠玻璃卡片，避免和涟漪打架）
    cx = cy = N * 0.42
    glow = Image.new("RGBA", img.size, (0, 0, 0, 0))
    dg = ImageDraw.Draw(glow)
    dg.ellipse([cx - 15 * SS, cy - 15 * SS, cx + 15 * SS, cy + 15 * SS],
               fill=(255, 150, 140, 200))
    img = paste_glow(img, glow, 17 * SS, 1.0)
    d = ImageDraw.Draw(img, "RGBA")
    mic_glyph(d, cx, cy, 1.15 * SS, (255, 249, 249, 255), width=0)
    for rr, al in ((32, 66), (42, 32)):
        d.ellipse([cx - rr * SS, cy - rr * SS, cx + rr * SS, cy + rr * SS],
                  outline=(255, 225, 225, al), width=1 * SS)
    f = font(CN, 13 * SS)
    t = "录音中"
    bb = d.textbbox((0, 0), t, font=f)
    d.text((cx - (bb[2] - bb[0]) / 2, 97 * SS), t, font=f, fill=(255, 242, 242, 255))
    out["rec"] = finish(img)
    return out



# ============================================================
# C. 流体光晕 Aurora / mesh
# ============================================================
# 每种状态用同一色系（而非彩虹），亮度压低，光斑数量少 —— 高饱和多彩会
# 立刻掉到「廉价动态壁纸」，克制的单色系才接近 Nothing / 三星那类质感。
AURORA_IDLE = [(0.34, 0.32, 0.66, (34, 78, 168)),
               (0.74, 0.74, 0.52, (16, 96, 132)),
               (0.60, 0.18, 0.40, (28, 48, 140))]
AURORA_REC = [(0.40, 0.34, 0.66, (168, 40, 48)),
              (0.76, 0.72, 0.50, (120, 26, 84)),
              (0.18, 0.80, 0.40, (150, 62, 30))]


def _aurora(t=0.0, blobs=None):
    N = S * SS
    base = Image.new("RGB", (N, N), (7, 8, 14))
    for i, (bx, by, rad, col) in enumerate(blobs or AURORA_IDLE):
        layer = Image.new("RGB", (N, N), (0, 0, 0))
        dl = ImageDraw.Draw(layer)
        r = N * rad
        x = N * (bx + 0.07 * math.sin(t + i * 1.7))
        y = N * (by + 0.07 * math.cos(t + i * 2.3))
        for j in range(30):
            u = j / 29
            c = lerp(col, (0, 0, 0), u * 0.94)
            rr = r * (1 - u * 0.9)
            dl.ellipse([x - rr, y - rr, x + rr, y + rr], fill=c)
        layer = layer.filter(ImageFilter.GaussianBlur(N * 0.06))
        base = ImageChops.add(base, layer)
    return base


def _scrim(img):
    """底部压暗，保证文字可读"""
    N = S * SS
    grad = Image.new("L", (1, N), 0)
    dg = ImageDraw.Draw(grad)
    for y in range(N):
        t = y / (N - 1)
        v = int(max(0.0, (t - 0.55)) / 0.45 * 210)
        dg.point((0, y), fill=v)
    grad = grad.resize((N, N))
    dark = Image.new("RGB", (N, N), (4, 5, 10))
    return Image.composite(dark, img, grad)


def style_c_aurora():
    out = {}
    N = S * SS
    img = _scrim(_aurora(0.0, AURORA_IDLE)).convert("RGBA")
    d = ImageDraw.Draw(img, "RGBA")
    cx = cy = N * 0.44
    for rr, al in ((15, 120), (21, 55)):
        d.ellipse([cx - rr * SS, cy - rr * SS, cx + rr * SS, cy + rr * SS],
                  outline=(255, 255, 255, al), width=1 * SS)
    d.ellipse([cx - 4 * SS, cy - 4 * SS, cx + 4 * SS, cy + 4 * SS],
              fill=(255, 255, 255, 210))
    f = font(CN, 12 * SS)
    t = "就绪"
    bb = d.textbbox((0, 0), t, font=f)
    d.text((cx - (bb[2] - bb[0]) / 2, 96 * SS), t, font=f, fill=(240, 242, 250, 240))
    out["idle"] = finish(img)

    img = _scrim(_aurora(1.4, AURORA_REC)).convert("RGBA")
    d = ImageDraw.Draw(img, "RGBA")
    cx = cy = N * 0.44
    for rr, al in ((14, 135), (20, 75), (27, 38)):
        d.ellipse([cx - rr * SS, cy - rr * SS, cx + rr * SS, cy + rr * SS],
                  outline=(255, 235, 235, al), width=1 * SS)
    d.ellipse([cx - 5 * SS, cy - 5 * SS, cx + 5 * SS, cy + 5 * SS], fill=(255, 244, 244, 235))
    f = font(CN, 12 * SS)
    t = "录音中"
    bb = d.textbbox((0, 0), t, font=f)
    d.text((cx - (bb[2] - bb[0]) / 2, 96 * SS), t, font=f, fill=(255, 238, 238, 240))
    out["rec"] = finish(img)
    return out



# ============================================================
# D. 复古终端 Retro / CRT
# ============================================================
def style_d_retro():
    out = {}
    PHOS = (60, 255, 120)

    def crt_finish(img):
        N = S * SS
        # 扫描线
        d = ImageDraw.Draw(img, "RGBA")
        for y in range(0, N, 2 * SS):
            d.rectangle([0, y, N, y + SS], fill=(0, 0, 0, 90))
        # 辉光
        glow = img.filter(ImageFilter.GaussianBlur(2 * SS))
        img = ImageChops.add(img, glow)
        return img

    # ---- 就绪 ----
    img, d = new_canvas((4, 10, 6))
    cx = cy = S * SS * 0.46
    r = 20 * SS
    d.ellipse([cx - r, cy - r, cx + r, cy + r], outline=PHOS + (255,), width=2 * SS)
    d.ellipse([cx - 6 * SS, cy - 6 * SS, cx + 6 * SS, cy + 6 * SS], fill=PHOS + (255,))
    d.text((14 * SS, 10 * SS), "VS-E3F6", font=font(MONO, 8 * SS), fill=PHOS + (150,))
    f = font(CN, 12 * SS)
    t = "就绪"
    bb = d.textbbox((0, 0), t, font=f)
    d.text((cx - (bb[2] - bb[0]) / 2, 96 * SS), t, font=f, fill=PHOS + (255,))
    out["idle"] = finish(crt_finish(img))

    # ---- 录音中 ----
    img, d = new_canvas((4, 10, 6))
    cx = cy = S * SS * 0.44
    mic_glyph(d, cx, cy, 1.2 * SS, PHOS + (255,), width=int(2.2 * SS))
    # 像素方块电平条
    random.seed(7)
    for i in range(9):
        h = random.randint(3, 18)
        x = 92 * SS + i * 4 * SS
        d.rectangle([x, 74 * SS - h * SS, x + 3 * SS, 74 * SS], fill=PHOS + (255,))
    d.text((14 * SS, 10 * SS), "> REC", font=font(MONO, 8 * SS), fill=PHOS + (150,))
    f = font(CN, 12 * SS)
    t = "录音中"
    bb = d.textbbox((0, 0), t, font=f)
    d.text((cx - (bb[2] - bb[0]) / 2, 96 * SS), t, font=f, fill=PHOS + (255,))
    out["rec"] = finish(crt_finish(img))
    return out


# ============================================================
# 出图
# ============================================================
STYLES = {
    "A_flat": ("A 极简扁平 Flat/Swiss", style_a_flat),
    "B_soft": ("B 柔和立体 Soft depth", style_b_soft),
    "C_aurora": ("C 流体光晕 Aurora", style_c_aurora),
    "D_retro": ("D 复古终端 Retro/CRT", style_d_retro),
}


def sheet(title, images, path):
    """把两张 128 屏并排拼成对比图"""
    W = S * SCALE * 2 + 30
    H = S * SCALE + 56
    out = Image.new("RGB", (W, H), (24, 24, 28))
    d = ImageDraw.Draw(out)
    d.text((16, 14), title, font=font(r"C:\Windows\Fonts\msyh.ttc", 18), fill=(240, 240, 245))
    for i, (label, im) in enumerate(images):
        x = 16 + i * (S * SCALE + 14)
        out.paste(im, (x, 44))
        d.text((x, 44 + S * SCALE + 6), label, font=font(CN, 13), fill=(170, 172, 180))
    out.save(path)
    return path


def main():
    for key, (title, fn) in STYLES.items():
        imgs = fn()
        p = os.path.join(OUT, f"{key}.png")
        sheet(title, [("就绪 / IDLE", imgs["idle"]), ("录音中 / RECORDING", imgs["rec"])], p)
        print("wrote", p)
    # 单独输出四宫格（只有就绪态，便于并排比较视觉语言）
    tiles = []
    for key, (title, fn) in STYLES.items():
        imgs = fn()
        tiles.append((title, imgs["idle"]))
    W = (S * SCALE + 16) * 4 + 16
    H = S * SCALE + 62
    out = Image.new("RGB", (W, H), (24, 24, 28))
    d = ImageDraw.Draw(out)
    for i, (title, im) in enumerate(tiles):
        x = 16 + i * (S * SCALE + 16)
        out.paste(im, (x, 16))
        d.text((x, 16 + S * SCALE + 8), title, font=font(CN, 14), fill=(200, 202, 210))
    p = os.path.join(OUT, "compare_idle.png")
    out.save(p)
    print("wrote", p)


if __name__ == "__main__":
    main()
