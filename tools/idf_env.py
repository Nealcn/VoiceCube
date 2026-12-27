#!/usr/bin/env python3
"""ESP-IDF 工具链路径解析。

原来的 build_fw.py / flash_fw.py 把路径硬编码成
``C:\\Users\\Administrator\\.espressif\\...``，换个用户名或机器就失效。
这里改成按候选位置自动探测，优先用环境变量，其次用常见的安装布局。

用法：
    from idf_env import make_env, idf_python, idf_py
    env = make_env()
"""
import glob
import os
import sys


def _first_existing(paths):
    for p in paths:
        if p and os.path.isdir(p):
            return p
    return None


def _first_dir_with(patterns):
    """在若干 glob 模式里取第一个非空结果"""
    for pat in patterns:
        hits = sorted(glob.glob(pat))
        if hits:
            return hits[-1]
    return None


def find_idf_path():
    return _first_existing([
        os.environ.get('IDF_PATH'),
        r'D:\esp-idf',
        r'C:\Espressif\frameworks\esp-idf-v5.5',
        os.path.expandvars(r'%USERPROFILE%\esp\esp-idf'),
    ])


def find_tools_path():
    """IDF_TOOLS_PATH —— 装工具（cmake/ninja/toolchain）的地方"""
    tools = _first_existing([
        os.environ.get('IDF_TOOLS_PATH'),
        r'D:\espressif',
        os.path.expandvars(r'%USERPROFILE%\.espressif'),
        r'C:\Espressif',
    ])
    if tools:
        return tools
    # 没有独立的 tools 目录时，从 IDF_PATH 旁边找
    idf = find_idf_path()
    if idf:
        return _first_existing([
            os.path.join(os.path.dirname(idf), 'espressif'),
            os.path.dirname(idf),
        ])
    return None


def find_python_env():
    """IDF 的 python 虚拟环境 Scripts 目录"""
    tools = find_tools_path()
    home = os.path.expandvars(r'%USERPROFILE%')
    patterns = []
    if tools:
        patterns.append(os.path.join(tools, 'python_env', '*', 'Scripts'))
    patterns += [
        os.path.join(home, '.espressif', 'python_env', '*', 'Scripts'),
        os.path.join(home, '.espressif', 'python_env', '*', 'Scripts'),
        r'C:\Users\*\.espressif\python_env\*\Scripts',
        r'D:\espressif\python_env\*\Scripts',
    ]
    return _first_dir_with(patterns)


def _tool_dirs(tools_path):
    """工具链里需要加进 PATH 的可执行目录"""
    dirs = []
    if not tools_path:
        return dirs
    t = os.path.join(tools_path, 'tools')
    # cmake / ninja
    for name in ('cmake', 'ninja'):
        for hit in sorted(glob.glob(os.path.join(t, name, '*'))):
            for sub in (('bin',), ('',)):
                d = os.path.join(hit, *sub)
                if os.path.isdir(d) and os.path.exists(os.path.join(d, name + '.exe')):
                    dirs.append(d)
                    break
            else:
                continue
            break
    # 交叉工具链
    for pat, sub in (
        (os.path.join(t, 'xtensa-esp-elf', '*'), ('xtensa-esp-elf', 'bin')),
        (os.path.join(t, 'riscv32-esp-elf', '*'), ('riscv32-esp-elf', 'bin')),
        (os.path.join(t, 'esp32ulp-elf', '*'), ('esp32ulp-elf', 'bin')),
    ):
        for hit in sorted(glob.glob(pat)):
            d = os.path.join(hit, *sub)
            if os.path.isdir(d):
                dirs.append(d)
                break
    # idf-exe
    for hit in sorted(glob.glob(os.path.join(t, 'idf-exe', '*'))):
        if os.path.isdir(hit):
            dirs.append(hit)
            break
    return dirs


def find_rom_elf_dir():
    """ESP_ROM_ELF_DIR —— 某些 IDF 版本需要它来找到 ROM 符号"""
    tools = find_tools_path()
    cands = []
    if tools:
        cands.append(os.path.join(tools, 'tools', 'esp-rom-elfs', '*'))
        cands.append(os.path.join(tools, 'esp-rom-elfs', '*'))
    cands.append(r'C:\Users\*\.espressif\tools\esp-rom-elfs\*')
    hit = _first_dir_with(cands)
    return hit


def make_env():
    """构造跑 idf.py 用的环境变量字典"""
    env = os.environ.copy()
    # MSYSTEM 会让 ESP-IDF 在 Windows 上误判 shell，这是原脚本的关键 workaround
    env.pop('MSYSTEM', None)
    env.pop('MSYSCON', None)

    idf = find_idf_path()
    tools = find_tools_path()
    pyenv = find_python_env()

    if not idf:
        raise SystemExit('[错误] 找不到 ESP-IDF，请设置 IDF_PATH')
    if not pyenv:
        raise SystemExit('[错误] 找不到 IDF python 环境')

    env['IDF_PATH'] = idf
    if tools:
        env['IDF_TOOLS_PATH'] = tools
    env['IDF_PYTHON_ENV_PATH'] = os.path.dirname(pyenv)

    rom = find_rom_elf_dir()
    if rom:
        env['ESP_ROM_ELF_DIR'] = rom

    path_dirs = [pyenv] + _tool_dirs(tools)
    path_dirs += [os.path.join(idf, 'tools'), os.path.join(idf, 'tools', 'esp_app_trace')]
    env['PATH'] = ';'.join([d for d in path_dirs if os.path.isdir(d)]) + ';' + env.get('PATH', '')
    return env


def idf_python():
    return os.path.join(find_python_env(), 'python.exe')


def idf_py():
    return os.path.join(find_idf_path(), 'tools', 'idf.py')


def describe():
    """打印解析结果，便于排查"""
    print('IDF_PATH        :', find_idf_path())
    print('IDF_TOOLS_PATH  :', find_tools_path())
    print('python env      :', find_python_env())
    print('ESP_ROM_ELF_DIR :', find_rom_elf_dir())


if __name__ == '__main__':
    describe()
