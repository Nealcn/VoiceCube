#!/usr/bin/env python3
"""抓取固件导出的场景帧（base64 文本格式）。

固件开启 VC_DISPLAY_PPM_DUMP 后循环输出每个场景：

    PPMB64 <scene_idx> <t_ms> <w> <h>\\n
    <w*h*3 字节 RGB 的 base64，连续一大行>\\n

控制台会把 \\n 转成 \\r\\n，二进制载荷会被改写，所以协议用 base64。
本脚本从串口流里切出这些块，解码后保存成 <outdir>/scene_<idx>.ppm。

    python docs/design/mockups/capture_ppm.py --port COM5 --out /tmp/ppm
"""
import argparse
import base64
import os
import re
import sys
import time

import serial

HDR = re.compile(rb'PPMB64 (\d+) (-?\d+) (\d+) (\d+)\r?\n')


def open_port(port):
    """打开串口；失败时重试几次"""
    for attempt in range(20):
        try:
            return serial.Serial(port, 115200, timeout=0.2)
        except Exception as e:
            if attempt == 0:
                print(f'打开 {port} 失败: {e}，重试中...', flush=True)
            time.sleep(0.5)
    raise RuntimeError(f'无法打开 {port}')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--port', default='COM5')
    ap.add_argument('--out', default='.')
    ap.add_argument('--seconds', type=float, default=60.0)
    ap.add_argument('--count', type=int, default=7, help='期望抓到的场景数')
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    s = open_port(args.port)
    print(f'{args.port} 已打开，等待 PPMB64 ...', flush=True)

    buf = bytearray()
    saved = []
    t0 = time.time()
    while time.time() - t0 < args.seconds and len(saved) < args.count:
        try:
            d = s.read(65536)
        except Exception as e:
            print(f'读取出错({e})，尝试重连...', flush=True)
            try:
                s.close()
            except Exception:
                pass
            time.sleep(0.5)
            try:
                s = open_port(args.port)
                continue
            except Exception:
                break
        if not d:
            continue
        buf += d

        while True:
            m = HDR.search(buf)
            if not m:
                break
            idx = int(m.group(1))
            t_ms = int(m.group(2))
            w, h = int(m.group(3)), int(m.group(4))
            need = w * h * 3
            b64len = (need + 2) // 3 * 4
            start = m.end()
            # 找 base64 行尾
            end = buf.find(b'\n', start)
            if end < 0:
                break  # 行还没结束
            chunk = buf[start:end]
            # 去掉可能的 \r
            chunk = bytes(c for c in chunk if c not in b'\r\n')
            if len(chunk) < b64len:
                break  # 数据不全
            try:
                payload = base64.b64decode(chunk[:b64len])
            except Exception:
                del buf[:end + 1]
                continue
            del buf[:end + 1]
            if len(payload) != need:
                continue
            path = os.path.join(args.out, f'scene_{idx}_{t_ms}.ppm' if t_ms else f'scene_{idx}.ppm')
            with open(path, 'wb') as f:
                f.write(b'P6\n%d %d\n255\n' % (w, h))
                f.write(payload)
            saved.append((idx, t_ms, path))
            print(f'  收到 scene={idx} t={t_ms}ms -> {path}', flush=True)

    try:
        s.close()
    except Exception:
        pass
    print(f'共抓到 {len(saved)} 个场景')
    for idx, t_ms, path in saved:
        print(f'  scene_{idx}  t={t_ms}')
    return 0 if len(saved) >= args.count else 1


if __name__ == '__main__':
    sys.exit(main())
