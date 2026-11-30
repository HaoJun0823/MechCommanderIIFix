#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""dump_dict_full.py — 从 Language.dll + mc2res.dll 导出完整文本键清单

与 dump_language_strings.py 的区别：
  1. 同时处理多个 DLL，按 DLL 分配键段（Language=0..，mc2res=27000..）
  2. 严格 UTF-8 输出，遇到无法解码的字符直接报错而不是产生 U+FFFD
  3. 自动剔除配置项与字体文件名，避免污染运行时字体系统

用法：
  python Tools/dump_dict_full.py --out data/zh_CN.txt
"""
import argparse
import re
import sys
from pathlib import Path

import pefile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

# 每类资源的键基址，与游戏内 gos_GetResourceString 的 id 空间对齐
BASE_LANGUAGE = 0
BASE_MC2RES = 27000

# 需要排除的条目：不是界面文本，改写会破坏字体/配置
FONT_FILE_RE = re.compile(r"^.+\.(ttf|d3f|fon|bmp|tga|fst)$", re.I)
HEX_RE = re.compile(r"^0[xX][0-9a-fA-F]+$")
NUM_RE = re.compile(r"^-?\d+(\.\d+)?$")
FONT_NAME_RE = re.compile(r"^(MS Sans Serif|Courier New|Arial|Times New Roman|.*Serif)$", re.I)


def is_config_value(text):
    s = text.strip()
    if not s:
        return True
    if HEX_RE.match(s) or NUM_RE.match(s):
        return True
    if FONT_FILE_RE.match(s) or FONT_NAME_RE.match(s):
        return True
    return False


def string_blocks(pe):
    if not hasattr(pe, "DIRECTORY_ENTRY_RESOURCE"):
        return
    for typ in pe.DIRECTORY_ENTRY_RESOURCE.entries:
        if typ.id != 6:
            continue
        if not hasattr(typ, "directory"):
            continue
        for name in typ.directory.entries:
            if not hasattr(name, "directory"):
                continue
            for lang in name.directory.entries:
                data = lang.data.struct
                raw = pe.get_data(data.OffsetToData, data.Size)
                block_id = name.id if isinstance(name.id, int) else 1
                yield block_id, raw


def parse_block(raw):
    out = []
    pos = 0
    for _ in range(16):
        if pos + 2 > len(raw):
            break
        n = int.from_bytes(raw[pos:pos + 2], "little")
        pos += 2
        if n == 0:
            out.append("")
            continue
        data = raw[pos:pos + n * 2]
        pos += n * 2
        out.append(data.decode("utf-16le", "strict"))
    return out


def harvest(dll_path, base, stats):
    pe = pefile.PE(str(dll_path))
    rows = []
    for block_id, raw in string_blocks(pe):
        try:
            items = parse_block(raw)
        except UnicodeDecodeError as e:
            stats["decode_errors"] += 1
            print(f"  !! {dll_path.name} block {block_id}: {e}")
            continue
        for i, text in enumerate(items):
            if not text:
                continue
            sid = base + (block_id - 1) * 16 + i
            if is_config_value(text):
                stats["skipped_config"] += 1
                continue
            # 单行化，避免破坏 key=value 格式
            one = text.replace("\\", "\\\\").replace("\r", "\\r").replace("\n", "\\n")
            one = one.replace("=", "\\=")
            rows.append((sid, one))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", default=r"I:/LocalGames/Mech_Commander_2")
    ap.add_argument("--out", default=r"data/zh_CN.txt")
    args = ap.parse_args()

    game = Path(args.game)
    targets = [
        (game / "assets" / "Binaries" / "Language.dll", BASE_LANGUAGE, "Language.dll"),
        (game / "mc2res.dll", BASE_MC2RES, "mc2res.dll"),
    ]

    stats = {"decode_errors": 0, "skipped_config": 0}
    all_rows = []
    for path, base, label in targets:
        if not path.is_file():
            print(f"!! 缺失 {path}")
            continue
        rows = harvest(path, base, stats)
        print(f"[{label}] {len(rows)} 条文本")
        all_rows.extend(rows)

    # 去重，保留首次出现
    seen = set()
    uniq = []
    for sid, text in all_rows:
        if sid in seen:
            continue
        seen.add(sid)
        uniq.append((sid, text))
    uniq.sort()

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open("w", encoding="utf-8", newline="\n") as f:
        f.write("# MechCommander 2 文本键词库（UTF-8，由 dump_dict_full.py 生成）\n")
        f.write("# 来源：Language.dll(0..) + mc2res.dll(27000..)\n")
        f.write("# 已剔除数字/十六进制/字体文件名/字体名等配置项。\n")
        f.write("# 右边是原文，改成简体即可；运行时 UTF-8 -> GBK 后交给游戏。\n\n")
        for sid, text in uniq:
            f.write(f"{sid}={text}\n")

    print(f"[OK] {len(uniq)} 条 -> {out}")
    print(f"     跳过配置项 {stats['skipped_config']}，解码失败块 {stats['decode_errors']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
