#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
从源码 + 持仓清单自动收集中文，用 PIL 渲染成 16x16 点阵，生成 src/font_cn.h

为什么要自动收集字符：漏一个字屏幕上就是一个空框（看起来像故障）。
这里把 src/*.cpp、src/*.h 里出现的所有汉字（含注释、含内嵌 HTML 里的界面文案）
和 stocks.txt 里的股票中文名全部收进来，保证不漏。

用法:
    python tools/gen_font.py                # 生成
    python tools/gen_font.py --size 14      # 换字号试试
    python tools/gen_font.py --preview-only # 只出预览图，不写 .h
"""

import argparse
import glob
import os
import sys

from PIL import Image, ImageDraw, ImageFont

for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC = os.path.join(ROOT, "src")
OUT_H = os.path.join(SRC, "font_cn.h")
PREVIEW = os.path.join(HERE, "font_preview.png")

FONT_CANDIDATES = [
    r"C:\Windows\Fonts\simhei.ttf",     # 黑体：笔画等粗，小屏点阵最清晰
    r"C:\Windows\Fonts\msyh.ttc",
    r"C:\Windows\Fonts\simsun.ttc",
]
STOCKS = r"C:\Users\Subuntu\.pi\agent\skills\futu-daily-report\stocks.txt"

CELL = 16
DEFAULT_SIZE = 15
DEFAULT_THRESHOLD = 100

# 需要用到的中文标点（源码里 "（无）" 这类）
PUNCT = "，。、：；（）！？《》“”‘’·—…【】"

# 额外保留字：源码里当下没用到、但改文案时很可能用到的界面/状态词。
# 预先收进字库，避免以后改字面上屏变成空框。
EXTRA = (
    "错误失败成功超时重试第页秒分钟时天今日昨"
    "涨跌幅度成本盈亏市值数量名称代码刷新加载"
    "完成连接断开续网络信号强弱暂停止开始"
    "确认取消返回设置删除添加修改显示隐藏"
    "万亿千零点无有是否可不可以"
)


def collect_chars(verbose=True):
    chars = set()
    files = sorted(glob.glob(os.path.join(SRC, "*.cpp")) + glob.glob(os.path.join(SRC, "*.h")))
    per_file = {}
    for path in files:
        if os.path.basename(path) == "font_cn.h":
            continue
        text = open(path, encoding="utf-8").read()
        got = set()
        for ch in text:
            if "\u4e00" <= ch <= "\u9fff" or ch in PUNCT:
                got.add(ch)
        per_file[os.path.basename(path)] = len(got)
        chars |= got

    if os.path.isfile(STOCKS):
        got = set()
        for ch in open(STOCKS, encoding="utf-8").read():
            if "\u4e00" <= ch <= "\u9fff":
                got.add(ch)
        per_file[os.path.basename(STOCKS)] = len(got)
        chars |= got
    else:
        print(f"[warn] 持仓清单不存在: {STOCKS}")

    # ASCII 用 GFX 内置字体，不进字库
    chars = {c for c in chars if ord(c) > 0x7F}

    if verbose:
        for name, n in per_file.items():
            print(f"    {name:<28} +{n}")

    # ASCII 用 GFX 内置字体，不进字库
    chars = {c for c in chars if ord(c) > 0x7F}

    before = len(chars)
    chars |= set(EXTRA)
    if verbose and len(chars) != before:
        print(f"    {'(界面保留字)':<28} +{len(chars) - before}")
    return sorted(chars)


def pick_font():
    for p in FONT_CANDIDATES:
        if os.path.isfile(p):
            return p
    raise SystemExit("[error] 找不到任何中文字体")


def render(ch, font):
    """渲染一个字到 16x16 的 0/1 点阵，居中放置"""
    img = Image.new("L", (CELL, CELL), 0)
    d = ImageDraw.Draw(img)

    bbox = d.textbbox((0, 0), ch, font=font)
    w, h = bbox[2] - bbox[0], bbox[3] - bbox[1]
    x = (CELL - w) // 2 - bbox[0]
    y = (CELL - h) // 2 - bbox[1]
    d.text((x, y), ch, font=font, fill=255)

    px = img.load()
    rows = []
    for yy in range(CELL):
        hi = lo = 0
        for xx in range(CELL):
            if px[xx, yy] > DEFAULT_THRESHOLD:
                if xx < 8:
                    hi |= 1 << (7 - xx)
                else:
                    lo |= 1 << (15 - xx)
        rows.append((hi, lo))
    return rows


def dots(rows):
    return sum(bin(b).count("1") for pair in rows for b in pair)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--size", type=int, default=DEFAULT_SIZE, help="字号 (默认 15)")
    ap.add_argument("--preview-only", action="store_true")
    ap.add_argument("--cols", type=int, default=20, help="预览图每行几个字")
    args = ap.parse_args()

    font_path = pick_font()
    font = ImageFont.truetype(font_path, args.size)

    chars = collect_chars()
    print(f"[OK] 字体: {font_path}  字号 {args.size}")
    print(f"[OK] 收集到 {len(chars)} 个不同汉字/标点")

    glyphs = []
    too_bold, too_thin, blank = [], [], []
    for ch in chars:
        rows = render(ch, font)
        n = dots(rows)
        if n == 0:
            blank.append(ch)
        elif n > 130:
            too_bold.append((ch, n))
        elif n < 14:
            too_thin.append((ch, n))
        glyphs.append((ord(ch), rows))

    total = len(glyphs)
    print(f"[OK] 渲染完成：{total} 个字")
    print(f"     过墨(>130点): {len(too_bold)}  过淡(<14点): {len(too_thin)}  空白: {len(blank)}")
    if blank:
        print(f"     !! 空白字形: {''.join(blank[:40])}")
    if too_bold[:8]:
        print(f"     过墨示例: " + ", ".join(f"{c}({n})" for c, n in too_bold[:8]))
    if too_thin[:8]:
        print(f"     过淡示例: " + ", ".join(f"{c}({n})" for c, n in too_thin[:8]))

    # ---------- 预览图 ----------
    cols = args.cols
    rows_n = (total + cols - 1) // cols
    S = 4                     # 放大倍数
    pad = 6
    cw, chh = CELL * S + pad, CELL * S + pad
    img = Image.new("RGB", (cols * cw, rows_n * chh), (16, 18, 24))
    d = ImageDraw.Draw(img)
    for i, (cp, rows) in enumerate(glyphs):
        cx = (i % cols) * cw + pad // 2
        cy = (i // cols) * chh + pad // 2
        for yy in range(CELL):
            for xx in range(CELL):
                on = (rows[yy][0] >> (7 - xx)) & 1 if xx < 8 else (rows[yy][1] >> (15 - xx)) & 1
                if on:
                    d.rectangle([cx + xx * S, cy + yy * S, cx + xx * S + S - 1,
                                 cy + yy * S + S - 1], fill=(230, 235, 245))
    img.save(PREVIEW)
    print(f"[OK] 预览图: {PREVIEW}  ({img.width}x{img.height}, 每字放大 {S} 倍)")

    if args.preview_only:
        return 0

    # ---------- 生成 .h ----------
    lines = [
        "// src/font_cn.h —— 自动生成，勿手改",
        f"// 来源: {'src/*.cpp, src/*.h 里的全部中文'} + 持仓清单股票名",
        f"// 字体: {os.path.basename(font_path)} {args.size}px   重新生成: python tools/gen_font.py",
        "#pragma once",
        "",
        "#include <stdint.h>",
        "",
        "#define CN_FONT_W 16",
        "#define CN_FONT_H 16",
        "",
        "// 字形: 16x16, 1-bit, 行优先, 每行 2 字节, MSB = 最左像素 (与 GFX drawBitmap 一致)",
        "typedef struct { uint32_t cp; uint8_t bmp[32]; } CnGlyph;",
        "",
        "static const CnGlyph kCnGlyphs[] = {",
    ]
    for cp, rows in glyphs:
        b = ", ".join(f"0x{hi:02X}, 0x{lo:02X}" for hi, lo in rows)
        ch = chr(cp)
        lines.append(f"  {{ 0x{cp:04X}, {{ {b} }} }},  // {ch}")
    lines += [
        "};",
        "",
        "static const uint16_t kCnGlyphCount = sizeof(kCnGlyphs) / sizeof(kCnGlyphs[0]);",
        "",
    ]
    out = "\n".join(lines)
    with open(OUT_H, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(out)

    flash = total * (32 + 4)
    print(f"[OK] 写入 {OUT_H}")
    print(f"     文件 {len(out):,} 字节,  点阵数据 {flash:,} 字节 (约 {flash/1024:.1f} KB flash)")
    return 0


if __name__ == "__main__":
    sys.exit(main())