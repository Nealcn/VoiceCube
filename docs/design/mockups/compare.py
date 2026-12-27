#!/usr/bin/env python3
"""图像对拍 —— 比对固件导出的帧缓冲与 Python 参考渲染结果。

支持 PPM (P6) 与 PNG 输入，报告：
  · 最大逐通道偏差
  · 超阈值像素占比
  · 偏差最大的像素位置

    python docs/design/mockups/compare.py a.ppm b.png --threshold 8
    python docs/design/mockups/compare.py a.ppm b.png --dump-diff diff.png

退出码：0 = 在阈值内，1 = 超出阈值，2 = 输入有误。
"""
import argparse
import os
import sys


def load(path):
    """读入图片，返回 (w, h, [(r,g,b), ...]) 行优先"""
    with open(path, 'rb') as f:
        data = f.read()
    if data[:2] == b'P6':
        return _load_ppm(data)
    if data[:8] == b'\x89PNG\r\n\x1a\n':
        return _load_png(path)
    raise ValueError(f'不支持的格式: {path}')


def _load_ppm(data):
    # P6: "P6 <w> <h> <maxval> <binary>"
    fields = []
    i = 0
    while len(fields) < 4:
        while i < len(data) and data[i:i+1].isspace():
            i += 1
        if data[i:i+1] == b'#':          # 注释行
            while i < len(data) and data[i:i+1] != b'\n':
                i += 1
            continue
        start = i
        while i < len(data) and not data[i:i+1].isspace():
            i += 1
        fields.append(data[start:i])
    i += 1  # 跳过 maxval 后的单个空白
    w, h, maxv = int(fields[1]), int(fields[2]), int(fields[3])
    px = []
    if maxv > 255:
        raise ValueError('仅支持 8 位 PPM')
    for k in range(w * h):
        px.append((data[i+k*3], data[i+k*3+1], data[i+k*3+2]))
    return w, h, px


def _load_png(path):
    from PIL import Image
    im = Image.open(path).convert('RGB')
    return im.width, im.height, list(im.getdata())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('a')
    ap.add_argument('b')
    ap.add_argument('--threshold', type=int, default=8,
                    help='允许的最大逐通道偏差（默认 8，约等于 5 位色深的 1/4）')
    ap.add_argument('--dump-diff', default=None, help='把偏差可视化写入该 PNG')
    ap.add_argument('--ignore-overlay', action='store_true',
                    help='忽略符号与文字区域（只比较光场背景）')
    args = ap.parse_args()

    try:
        wa, ha, pa = load(args.a)
        wb, hb, pb = load(args.b)
    except Exception as e:
        print(f'[ERROR] {e}', file=sys.stderr)
        return 2

    if (wa, ha) != (wb, hb):
        print(f'[ERROR] 尺寸不一致: {wa}x{ha} vs {wb}x{hb}')
        return 2

    def masked(i):
        """符号与文字所在区域 —— 参考实现只画光场，这些像素应跳过"""
        x, y = i % wa, i // wa
        if (x - 64) ** 2 + (y - 50) ** 2 <= 30 * 30:
            return True
        if 90 <= y <= 116:
            return True
        return False

    max_dev = 0
    over = 0
    worst = (0, 0, 0)
    diffs = []
    considered = 0
    for i, (ca, cb) in enumerate(zip(pa, pb)):
        d = max(abs(ca[0]-cb[0]), abs(ca[1]-cb[1]), abs(ca[2]-cb[2]))
        diffs.append(d)
        if args.ignore_overlay and masked(i):
            continue
        considered += 1
        if d > max_dev:
            max_dev = d
            worst = (i % wa, i // wa, d)
        if d > args.threshold:
            over += 1

    total = considered
    pct = over * 100.0 / total if total else 0.0
    print(f'尺寸      : {wa}x{ha}')
    print(f'参与比较  : {total} 像素')
    print(f'最大偏差  : {max_dev}  (阈值 {args.threshold})')
    print(f'超阈值像素: {over}/{total}  ({pct:.3f}%)')
    print(f'最差位置  : x={worst[0]} y={worst[1]} 偏差={worst[2]}')

    if args.dump_diff:
        try:
            from PIL import Image
            img = Image.new('RGB', (wa, ha))
            px = img.load()
            for i, d in enumerate(diffs):
                v = min(255, d * 12)
                px[i % wa, i // wa] = (v, 0, 0) if d > args.threshold else (0, v, 0)
            img = img.resize((wa*4, ha*4), Image.NEAREST)
            img.save(args.dump_diff)
            print(f'偏差图已写入 {args.dump_diff}')
        except Exception as e:
            print(f'[WARN] 偏差图写入失败: {e}')

    if max_dev > args.threshold or pct > 0.5:
        print('结论      : 不一致 [FAIL]')
        return 1
    print('结论      : 一致 [OK]')
    return 0


if __name__ == '__main__':
    sys.exit(main())
