#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""build_dict_from_log.py — 从 MC2Fix.log 的 [str] 记录补全词库

用法：
  1) MC2Fix.ini 里设 Text/LogKeys=1
  2) 启动游戏，把菜单、任务、单位列表等界面都走一遍
  3) python Tools/build_dict_from_log.py MC2Fix.log data/zh_CN.txt

已有翻译会被保留；只把日志里出现过的、词库中还没有的 id 加进去。
"""
import argparse
import re
import sys
from pathlib import Path

try:
    sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass

LINE = re.compile(r"^\[str\]\s+(\d+)\s*->\s*(.*)$")


def load_dict(path):
    d = {}
    if not path.is_file():
        return d
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        s = line.strip()
        if not s or s[0] in "#;":
            continue
        if "=" not in s:
            continue
        k, v = s.split("=", 1)
        k = k.strip()
        if k.isdigit():
            d[int(k)] = v.strip()
    return d


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("dictionary")
    args = ap.parse_args()

    d = load_dict(Path(args.dictionary))
    added = 0
    for line in Path(args.log).read_text(encoding="utf-8", errors="replace").splitlines():
        m = LINE.match(line)
        if not m:
            continue
        sid = int(m.group(1))
        text = m.group(2)
        if text.startswith("(original) "):
            text = text[len("(original) "):]
        if sid in d or not text:
            continue
        d[sid] = text.replace("=", "\\=")
        added += 1

    out = Path(args.dictionary)
    out.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        "# MechCommander 2 文本键词库（UTF-8）",
        "# 右边是游戏原文；把繁体改成简体即可。",
        "# 运行时按 id 劫持，UTF-8 -> GBK(CP936) 后交给游戏渲染。",
        "# 用 Tools/dump_language_strings.py 导出 Language.dll 自带文本，",
        "# 用 Tools/build_dict_from_log.py 从运行日志补全实际用到的键。",
        "",
    ]
    for sid in sorted(d):
        lines.append(f"{sid}={d[sid]}")
    out.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print(f"[OK] +{added} new keys, total {len(d)} -> {out}")


if __name__ == "__main__":
    main()
