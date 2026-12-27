#!/usr/bin/env python3
"""Build and flash M5AtomS3 Voice Stick firmware.

    python flash_fw.py                 # 构建 + 烧录到 COM3
    python flash_fw.py --port COM5     # 指定串口
    python flash_fw.py --no-clean      # 增量构建
"""
import os
import sys
import subprocess

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tools'))
import idf_env

PORT = 'COM3'
for i, a in enumerate(sys.argv):
    if a == '--port' and i + 1 < len(sys.argv):
        PORT = sys.argv[i + 1]
NO_CLEAN = '--no-clean' in sys.argv
PPM_DUMP = '--ppm-dump' in sys.argv
PROF = '--prof' in sys.argv

env = idf_env.make_env()
idf_python = idf_env.idf_python()
idf_py = idf_env.idf_py()

fw_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'firmware')


def run_cmd(cmd, desc="", timeout=600):
    print(f"[{desc}]...", end="", flush=True)
    p = subprocess.run(cmd, cwd=fw_dir, env=env, capture_output=True, text=True,
                       timeout=timeout, errors='replace')
    print(f" exit={p.returncode}")
    if p.returncode != 0:
        for line in (p.stdout + p.stderr).split('\n'):
            if any(k in line for k in ['error', 'Error', 'FAIL', 'fail']):
                print(f"  {line.strip()}")
    return p


build_dir = os.path.join(fw_dir, 'build')
if not NO_CLEAN and os.path.isdir(build_dir):
    print(f"Removing old build directory: {build_dir}")
    subprocess.run(['cmd', '/c', 'rmdir', '/s', '/q', build_dir], capture_output=True)

print("Rebuilding...")
build_args = [idf_python, idf_py, 'build',
              f'-DVC_DISPLAY_PPM_DUMP={1 if PPM_DUMP else 0}',
              f'-DVC_DISPLAY_PROF={1 if PROF else 0}']
r = run_cmd(build_args, "build")
if r.returncode != 0:
    print("Build failed, check errors above")
    sys.exit(1)

r = run_cmd([idf_python, idf_py, '-p', PORT, 'flash'], f"flash {PORT}")
if r.returncode != 0:
    print("Flash failed")
    sys.exit(1)

print("\nOK - Device reset.")
