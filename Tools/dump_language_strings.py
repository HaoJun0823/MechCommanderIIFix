#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""dump_language_strings.py — 从 Language.dll 导出文本键清单

Windows 字符串资源按 16 个一组存放（RT_STRING, id=6）。
本脚本把每个字符串写成 UTF-8 的 `id=文本` 行，可直接作为 MC2Fix 的简中词库底稿：
把等号右边的繁体原文改成简体即可。

用法：
  python Tools/dump_language_strings.py \
      "I:/LocalGames/Mech_Commander_2/assets/Binaries/Language.dll" \
      "data/zh_CN.txt"
"""
import argparse
import sys
from pathlib import Path

try:
    import pefile
except ImportError:
    print("!! 需要 pefile: python -m pip install pefile")
    sys.exit(1)

try:
    sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass


def string_blocks(pe):
    """yield (block_id, raw_bytes) for every RT_STRING resource."""
    if not hasattr(pe, "DIRECTORY_ENTRY_RESOURCE"):
        return
    for typ in pe.DIRECTORY_ENTRY_RESOURCE.entries:
        if typ.id != 6 and getattr(typ, "name", None) != "STRING":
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
    """一个 block 最多 16 条，长度前缀为 UTF-16LE 字符数。"""
    out = []
    pos = 0
    for i in range(16):
        if pos + 2 > len(raw):
            break
        n = int.from_bytes(raw[pos:pos + 2], "little")
        pos += 2
        if n == 0:
            out.append("")
            continue
        data = raw[pos:pos + n * 2]
        pos += n * 2
        out.append(data.decode("utf-16le", "replace"))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dll")
    ap.add_argument("output")
    args = ap.parse_args()

    pe = pefile.PE(args.dll)
    rows = []
    seen = set()
    for block_id, raw in string_blocks(pe):
        for i, text in enumerate(parse_block(raw)):
            sid = (block_id - 1) * 16 + i
            if not text or sid in seen:
                continue
            seen.add(sid)
            # 单行化，避免破坏词库格式
            one = text.replace("\r", "\\r").replace("\n", "\\n")
            one = one.replace("=", "\\=")
            rows.append((sid, one))
    rows.sort()

    out = Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    with out.open("w", encoding="utf-8", newline="\n") as f:
        f.write("# MechCommander 2 文本键词库（UTF-8）\n")
        f.write("# 右边是 Language.dll 原文；把繁体改成简体即可。\n")
        f.write("# 运行时按 id 劫持，UTF-8 -> GBK(CP936) 后交给游戏渲染。\n")
        f.write("# 例：1001=简体文本\n\n")
        for sid, text in rows:
            f.write(f"{sid}={text}\n")
    print(f"[OK] {len(rows)} strings -> {out}")


if __name__ == "__main__":
    main()
