#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""build_ddraw.py — 编译 MC2DDraw 透传代理（MSVC v141, Win32/x86）-> ddraw.dll

用法：
  python Tools/build/build_ddraw.py
  python Tools/build/build_ddraw.py --deploy --game-dir "I:/LocalGames/Mech_Commander_2"
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

try:
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
except Exception:
    pass

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "MC2DDraw"
DEFAULT_OUT = SRC / "build" / "ddraw.dll"
GAME = Path(r"I:/LocalGames/Mech_Commander_2")

CL_CANDIDATES = [
    Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2017\Professional"
         r"\VC\Tools\MSVC\14.16.27023\bin\Hostx86\x86\cl.exe"),
    Path(r"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools"
         r"\VC\Tools\MSVC\14.16.27023\bin\Hostx86\x86\cl.exe"),
    Path(r"C:\Program Files\Microsoft Visual Studio\18\Community"
         r"\VC\Tools\MSVC\14.16.27023\bin\Hostx86\x86\cl.exe"),
]
SDK = Path(r"C:\Program Files (x86)\Windows Kits\10")
SDK_VER = "10.0.26100.0"
if not (SDK / "Include" / SDK_VER).is_dir():
    vers = sorted([d.name for d in (SDK / "Include").iterdir()
                   if d.is_dir() and d.name[:2] == "10."], reverse=True)
    if vers:
        SDK_VER = vers[0]


def find_cl():
    on_path = shutil.which("cl") or shutil.which("cl.exe")
    if on_path:
        return Path(on_path), None
    for c in CL_CANDIDATES:
        if c.is_file():
            return c, c.parents[3]
    return None, None


def msvc_include_lib(v: Path):
    inc = ";".join([
        str(v / "include"),
        str(SDK / "Include" / SDK_VER / "ucrt"),
        str(SDK / "Include" / SDK_VER / "um"),
        str(SDK / "Include" / SDK_VER / "shared"),
    ])
    lib = ";".join([
        str(v / "lib" / "x86"),
        str(SDK / "Lib" / SDK_VER / "ucrt" / "x86"),
        str(SDK / "Lib" / SDK_VER / "um" / "x86"),
    ])
    return inc, lib


def build(clean: bool, out: Path):
    cl, v = find_cl()
    if cl is None:
        print("!! 未找到 cl.exe；请安装 VS2017 v141 x86 工具集")
        sys.exit(1)
    print(f"[cl]    {cl}")
    print(f"[sdk]   {SDK_VER}")
    out.parent.mkdir(parents=True, exist_ok=True)
    if clean and out.exists():
        out.unlink()

    cmd = [
        str(cl), "/nologo", "/LD", "/EHsc", "/Y-", "/utf-8", "/O2",
        "/std:c++14",
        "/D", "WIN32", "/D", "NDEBUG", "/D", "_WINDOWS", "/D", "_USRDLL",
        f"/Fo{str(out.parent)}\\",
        str(SRC / "ddrawmain.cpp"),
        "/link", f"/OUT:{str(out)}",
        f"/DEF:{str(SRC / 'ddraw.def')}",
        "/SUBSYSTEM:WINDOWS",
        "kernel32.lib", "user32.lib", "gdi32.lib", "advapi32.lib",
    ]
    env = dict(os.environ)
    if v is not None:
        inc, lib = msvc_include_lib(v)
        env["INCLUDE"] = inc
        env["LIB"] = lib

    print("[build] 编译 ddraw.dll 代理 ...")
    rc = subprocess.run(cmd, env=env, cwd=str(ROOT))
    if rc.returncode != 0:
        print(f"!! 编译失败 rc={rc.returncode}")
        sys.exit(1)
    if not out.is_file():
        print(f"!! 编译声称成功但产物缺失：{out}")
        sys.exit(1)
    print(f"[OK]    {out}  ({out.stat().st_size} bytes)")
    return out


def deploy(dll: Path, game: Path):
    if not game.is_dir():
        print(f"!! 部署目录不存在：{game}")
        sys.exit(1)
    shutil.copy2(dll, game / "ddraw.dll")
    shutil.copy2(ROOT / "dist" / "common" / "MC2Fix.ini", game / "MC2Fix.ini")
    dstdir = game / "data"
    dstdir.mkdir(exist_ok=True)
    src_dict = ROOT / "data" / "zh_CN.txt"
    if src_dict.is_file():
        shutil.copy2(src_dict, dstdir / "zh_CN.txt")
    print(f"[deploy] {game / 'ddraw.dll'}")
    print(f"[deploy] {game / 'MC2Fix.ini'}")
    print(f"[deploy] {dstdir / 'zh_CN.txt'}")
    print("[note]  已改用 ddraw.dll 代理，请移除游戏目录的 winmm.dll / MC2Fix.asi")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--clean", action="store_true")
    ap.add_argument("--out", default=None)
    ap.add_argument("--deploy", action="store_true")
    ap.add_argument("--game-dir", default=str(GAME))
    args = ap.parse_args()
    out = Path(args.out) if args.out else DEFAULT_OUT
    dll = build(args.clean, out)
    if args.deploy:
        deploy(dll, Path(args.game_dir))


if __name__ == "__main__":
    main()
