#!/usr/bin/env python3
"""光场参考渲染器 —— 逐位复刻固件 firmware/main/scene.c 的整数算法。

用途：作为固件渲染结果的「期望值」，供 compare.py 做逐像素对拍。
固件与本文件必须保持算法一致，任何一侧改动算法都要同步改另一侧。

算法要点（与 design.md 一致）：
  · 径向衰减查 256 级整数 LUT，LUT 索引 = (d2 >> FALL_SHIFT)，上限 255
  · 光斑只扫包围盒，行内用增量平方推进 d2，全程整数
  · 三通道以 8 位空间累加（5 位色展开到 8 位），最后统一 clamp 再收成 RGB565
  · 底部 scrim 线性压暗，保证文字区对比度
  · Bayer 4x4 抖动加在量化前，消除色带
  · 光斑位置用 sinf 连续漂移，周期 8 秒，三块相位错开

    python docs/design/mockups/lightfield_ref.py --state idle --out idle.png
"""
import argparse
import math
import os

W = H = 128

# ---- 整数常量（必须与固件一致）----
FALL_SHIFT = 4          # LUT 索引 = d2 >> 4
FALL_MAX_R = 63         # 光斑最大半径；R^2/16 = 248 <= 255
FALL_N = 256            # LUT 长度
SCRIM_TOP = 88          # 底部压暗起始行
SCRIM_MIN = 115         # 压暗到 45% (115/255)
DRIFT_PERIOD_MS = 8000  # 光场循环周期

BAYER = [0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5]

SCENE_LOOP_MS = 8000    # 光场循环


def falloff_lut():
    """256 级整数衰减 LUT：quadratic 衰减到 0"""
    lut = [0] * FALL_N
    for i in range(FALL_N):
        t = i / (FALL_N - 1)
        lut[i] = int(round(255 * (1.0 - t) ** 2))
    return lut


def scrim_lut():
    """底部压暗权重 LUT（每行一个 0..255 系数）"""
    lut = [255] * H
    span = H - SCRIM_TOP
    if span <= 0:
        return lut
    for y in range(SCRIM_TOP, H):
        t = (y - SCRIM_TOP) / (span - 1) if span > 1 else 0.0
        lut[y] = int(round(255 + (SCRIM_MIN - 255) * t))
    return lut


def rgb565(r, g, b):
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def unpack565(c):
    """RGB565 -> 8 位 RGB（按器件实际显示的方式还原）"""
    r5 = (c >> 11) & 0x1F
    g6 = (c >> 5) & 0x3F
    b5 = c & 0x1F
    return (r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2)


def hex_rgb(h):
    """24 位十六进制颜色 -> 8 位 RGB 三元组"""
    return (h >> 16) & 0xFF, (h >> 8) & 0xFF, h & 0xFF


def to8(v5):
    """5/6 位通道展开到 8 位"""
    return (v5 << 3) | (v5 >> 2)


def from8(v8):
    """8 位收成 5 位（绿是 6 位，这里用 >>3 近似，固件同）"""
    return v8 >> 3


# ---- 状态配色与光斑参数 ----
# blob = (bx, by, r, level, phase)
#   level 是 0..255 的整数亮度级（不是 0..1 的比例）—— 固件用同一套整数
#   运算，必须逐位一致才能对拍。
# 漂移幅度统一为 (10, 8)，周期 DRIFT_PERIOD_MS
DRIFT_AMP = (10, 8)

SCENES = {
    'idle': {
        'label': '就绪', 'color': 0x3C6FD8,
        'blobs': [(58, 50, 58, 255, 0.0), (92, 88, 44, 140, 2.1),
                  (30, 92, 40, 102, 4.2)],
    },
    'disconnected': {
        'label': '未连接', 'color': 0x2E3A52,
        'blobs': [(58, 52, 56, 178, 0.0), (88, 90, 42, 89, 2.4)],
    },
    'recording': {
        'label': '录音中', 'color': 0xC8384A,
        'blobs': [(56, 46, 58, 255, 0.0), (94, 86, 46, 153, 2.0),
                  (34, 90, 42, 115, 4.1)],
    },
    'thinking': {
        'label': '识别中', 'color': 0xD8A83C,
        'blobs': [(64, 56, 50, 242, 0.0), (40, 40, 40, 140, 2.2),
                  (88, 76, 42, 127, 4.3)],
    },
    'confirmed': {
        'label': '已复制', 'color': 0x3CB87A,
        'blobs': [(62, 50, 56, 242, 0.0), (36, 84, 42, 140, 2.1),
                  (92, 40, 40, 115, 4.2)],
    },
    'error': {
        'label': '出错', 'color': 0x8E2430,
        'blobs': [(64, 52, 50, 217, 0.0), (90, 88, 40, 115, 2.5)],
    },
    'cancelled': {
        'label': '已取消', 'color': 0x4A4E58,
        'blobs': [(62, 54, 52, 178, 0.0), (88, 86, 40, 89, 2.4)],
    },
}


def blob_positions(scene, t_ms):
    """按时间算出各光斑的漂移后位置（正弦，周期 8 秒）

    对周期取模，保证 t 与 t+8000 严格相同（与固件一致）。
    每个光斑附带 inv_r2 = (255 << 16) / r^2，用于把 d2 精确归一化到 0..255：
        idx = (d2 * inv_r2) >> 16
    乘积上界恒为 2*r^2 * 255*65536/r^2 ≈ 3.34e7，32 位无符号放得下。
    用位移（>>k）做不到精确归一化 —— 2 的幂量化会让衰减在光斑边缘不为零，
    表现为包围盒被硬切的矩形接缝。
    """
    t_ms %= DRIFT_PERIOD_MS
    out = []
    w = 2.0 * math.pi / DRIFT_PERIOD_MS
    for (bx, by, r, inten, phase) in scene['blobs']:
        ax = DRIFT_AMP[0] * math.sin(w * t_ms + phase)
        ay = DRIFT_AMP[1] * math.cos(w * t_ms + phase * 1.3)
        inv_r2 = (255 << 16) // (r * r)
        out.append((int(round(bx + ax)), int(round(by + ay)), r, inten, inv_r2))
    return out


def render_rgb565(scene, t_ms=0):
    """渲染一帧，返回 128*128 的 RGB565 列表"""
    fall = falloff_lut()
    scrim = scrim_lut()
    br8, bg8, bb8 = unpack565(rgb565(*hex_rgb(scene['color'])))

    acc_r = [0] * (W * H)
    acc_g = [0] * (W * H)
    acc_b = [0] * (W * H)

    for (bx, by, r, level, inv_r2) in blob_positions(scene, t_ms):
        x0, x1 = max(0, bx - r), min(W - 1, bx + r)
        y0, y1 = max(0, by - r), min(H - 1, by + r)
        ir = (br8 * level) >> 8
        ig = (bg8 * level) >> 8
        ib = (bb8 * level) >> 8
        for y in range(y0, y1 + 1):
            dy = y - by
            dx = x0 - bx
            d2 = dx * dx + dy * dy
            # (x+1-bx)^2 = (x-bx)^2 + 2*(x-bx) + 1 —— 靠近中心时 d2 必须减小
            step = 1 + 2 * dx
            row = y * W
            for x in range(x0, x1 + 1):
                idx = (d2 * inv_r2) >> 16
                if idx > 255:
                    idx = 255
                a = fall[idx]
                if a:
                    p = row + x
                    acc_r[p] += (ir * a) >> 8
                    acc_g[p] += (ig * a) >> 8
                    acc_b[p] += (ib * a) >> 8
                d2 += step
                step += 2

    fb = [0] * (W * H)
    for y in range(H):
        row = y * W
        sw = scrim[y]
        for x in range(W):
            p = row + x
            d = BAYER[((y & 3) << 2) | (x & 3)] - 8
            r = acc_r[p] + d
            g = acc_g[p] + d
            b = acc_b[p] + d
            if r < 0: r = 0
            if g < 0: g = 0
            if b < 0: b = 0
            r = (r * sw) >> 8
            g = (g * sw) >> 8
            b = (b * sw) >> 8
            if r > 255: r = 255
            if g > 255: g = 255
            if b > 255: b = 255
            fb[p] = rgb565(r, g, b)
    return fb


def render_png(scene, t_ms=0, path=None, scale=4):
    from PIL import Image
    fb = render_rgb565(scene, t_ms)
    img = Image.new('RGB', (W, H))
    px = img.load()
    for i, c in enumerate(fb):
        r, g, b = unpack565(c)
        px[i % W, i // W] = (r, g, b)
    img = img.resize((W * scale, H * scale), Image.NEAREST)
    if path:
        img.save(path)
    return img


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--state', default='idle', choices=sorted(SCENES))
    ap.add_argument('--t', type=int, default=0, help='时间偏移 ms')
    ap.add_argument('--out', default=None)
    ap.add_argument('--all', action='store_true', help='输出所有状态')
    args = ap.parse_args()

    outdir = os.path.dirname(os.path.abspath(__file__))
    if args.all:
        for name, sc in SCENES.items():
            p = os.path.join(outdir, f'ref_{name}.png')
            render_png(sc, args.t, p)
            print('wrote', p)
    else:
        p = args.out or os.path.join(outdir, f'ref_{args.state}.png')
        render_png(SCENES[args.state], args.t, p)
        print('wrote', p)


if __name__ == '__main__':
    main()
