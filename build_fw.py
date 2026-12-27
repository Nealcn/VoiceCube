#!/usr/bin/env python3
"""Build M5AtomS3 Voice Stick firmware using ESP-IDF directly.

    python build_fw.py              # 全量构建（清 build 目录）
    python build_fw.py --no-clean   # 增量构建（迭代用，快很多）
"""
import os
import sys
import subprocess

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tools'))
import idf_env

NO_CLEAN = '--no-clean' in sys.argv
PPM_DUMP = '--ppm-dump' in sys.argv
PROF = '--prof' in sys.argv

env = idf_env.make_env()
idf_python = idf_env.idf_python()
idf_py = idf_env.idf_py()

firmware_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'firmware')
os.chdir(firmware_dir)

build_dir = os.path.join(firmware_dir, 'build')
if os.path.isdir(build_dir) and not NO_CLEAN:
    print(f"Removing old build directory: {build_dir}")
    subprocess.run(['cmd', '/c', 'rmdir', '/s', '/q', build_dir], capture_output=True)

log_file = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'build_log.txt')


def run_step(step_name, args, timeout=600):
    with open(log_file, 'a', encoding='utf-8') as log:
        log.write(f'\n=== {step_name} ===\n')
        log.flush()
        result = subprocess.run(
            args, cwd=firmware_dir, env=env,
            capture_output=True, text=True, timeout=timeout,
            errors='replace',
        )
        log.write(f'STDOUT:\n{result.stdout}\n')
        log.write(f'STDERR:\n{result.stderr}\n')
        log.write(f'EXIT CODE: {result.returncode}\n')
        log.flush()
        return result


with open(log_file, 'w', encoding='utf-8') as log:
    log.write(f"Starting build (clean={not NO_CLEAN})\nCWD: {firmware_dir}\n\n")
    log.flush()

if not NO_CLEAN:
    result = run_step('set-target esp32s3', [idf_python, idf_py, 'set-target', 'esp32s3'], timeout=120)
    if result.returncode != 0:
        print("SET-TARGET FAILED, see build_log.txt")
        sys.exit(1)

build_args = [idf_python, idf_py, 'build',
              f'-DVC_DISPLAY_PPM_DUMP={1 if PPM_DUMP else 0}',
              f'-DVC_DISPLAY_PROF={1 if PROF else 0}']
if PPM_DUMP:
    print("PPM dump enabled")
result = run_step('build', build_args)

if result.returncode == 0:
    print("BUILD SUCCESS!")
    # 把构建日志里的警告/错误行也打到控制台，便于快速判断
    for line in (result.stdout + result.stderr).split('\n'):
        if 'warning:' in line or 'error:' in line:
            print('  ' + line.strip())
else:
    print("BUILD FAILED, see build_log.txt")
    for line in (result.stdout + result.stderr).split('\n'):
        if 'error:' in line:
            print('  ' + line.strip())
    sys.exit(1)
