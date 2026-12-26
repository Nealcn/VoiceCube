#!/usr/bin/env python3
"""桌面端同步工具 —— 把本仓库的桌面端同步到 StopWatch 项目。

背景：
    VoiceCube(yuyin-fixed) 与 StopWatchNew 共用同一套 BLE 协议
    （Service 8f2f0b84-...5100，audio_tx/state_tx/control_rx），
    两边的固件都能被同一个桌面端驱动。

    本仓库 d:\\yuyin-fixed\\desktop\\python 是桌面端的**唯一主副本**。
    另一个项目的 desktop/ 是它的镜像，用本脚本同步，避免两份代码各自漂移。

用法：
    python tools/sync_desktop.py --check     # 只比对差异，不写入（CI 用）
    python tools/sync_desktop.py             # 同步（镜像，覆盖目标）
    python tools/sync_desktop.py --target D:\\other\\desktop

默认目标：D:\\StopWatchNew\\StopWatch\\desktop
"""
import argparse
import filecmp
import os
import shutil
import sys

# 主副本位置（本仓库内）
SRC_ROOT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                        "desktop", "python")

# 默认目标
DEFAULT_TARGET = r"D:\StopWatchNew\StopWatch\desktop"

# 不参与同步的项：运行时产物 / 本仓库私有的记忆文件
# 目录名 → 整棵跳过；文件名 → 只跳过同名文件
IGNORE_DIRS = {"__pycache__", ".memory", ".git"}
IGNORE_FILES = {"crash.log", "t1.log", "notes.md", "CLAUDE.md"}


def _rel_files(root):
    """列出 root 下所有参与同步的相对路径（文件 + 空目录）"""
    out = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d not in IGNORE_DIRS]
        for name in filenames:
            if name in IGNORE_FILES or name.endswith(".pyc"):
                continue
            full = os.path.join(dirpath, name)
            out.append(os.path.relpath(full, root))
    return sorted(out)


def _same(src, dst):
    if not os.path.exists(dst):
        return False
    return filecmp.cmp(src, dst, shallow=False)


def main():
    ap = argparse.ArgumentParser(description="同步桌面端到 StopWatch 项目")
    ap.add_argument("--target", default=DEFAULT_TARGET,
                    help=f"目标 desktop 目录（默认 {DEFAULT_TARGET}）")
    ap.add_argument("--check", action="store_true",
                    help="只检查差异，不写入。发现差异时退出码为 1")
    ap.add_argument("--quiet", action="store_true", help="不打印每个文件")
    args = ap.parse_args()

    src, dst = SRC_ROOT, args.target
    if not os.path.isdir(src):
        print(f"[错误] 主副本不存在: {src}", file=sys.stderr)
        return 2
    if not os.path.isdir(dst):
        print(f"[错误] 目标目录不存在: {dst}", file=sys.stderr)
        return 2

    src_files = _rel_files(src)
    dst_files = _rel_files(dst)

    # 只在源里有、目标里没有或内容不同的 → 需要写入
    changed = [f for f in src_files
               if f not in dst_files or not _same(os.path.join(src, f),
                                                 os.path.join(dst, f))]
    # 只在目标里有、源里没有 → 目标多出来的旧文件（镜像时删除）
    stale = [f for f in dst_files if f not in src_files]

    if args.check:
        for f in changed:
            print(f"  [差异] {f}")
        for f in stale:
            print(f"  [多余] {f}")
        if changed or stale:
            print(f"\n共 {len(changed)} 个文件有差异，{len(stale)} 个多余文件。")
            return 1
        print(f"一致：{len(src_files)} 个文件")
        return 0

    for f in changed:
        s, d = os.path.join(src, f), os.path.join(dst, f)
        os.makedirs(os.path.dirname(d), exist_ok=True)
        shutil.copy2(s, d)
        if not args.quiet:
            print(f"  [更新] {f}")

    for f in stale:
        d = os.path.join(dst, f)
        os.remove(d)
        if not args.quiet:
            print(f"  [删除] {f}")

    print(f"\n同步完成：更新 {len(changed)}，删除 {len(stale)}，"
          f"目标共 {len(src_files)} 个文件。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
