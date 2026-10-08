#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
生成 ASCII 点阵字库 src/font_ascii.h（用 Consolas 渲染）

为什么要自己做：Adafruit_GFX 内置的 5x7 字体放大到 size 2/3 后锯齿很重，
数字和字母都不好看。这里用等宽字体（Consolas）离屏渲染成点阵，
等宽还有个好处 —— 数字变化时不会左右跳动。

两个尺寸：
    小号 8x16  —— 代码、涨跌额/幅等次要文本
    大号 12x24 —— 价格（视觉重心）

用法:
    python tools/gen_font_ascii.py
    python tools/gen_font_ascii.py --preview-only
"""

import argparse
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
OUT_H = os.path.join(ROOT, "src", "font_ascii.h")
PREVIEW = os.path.join(HERE, "ascii_preview.png")

# 等宽字体：数字对齐整齐
FONT_CANDIDATES = [
    r"C:\Windows\Fonts\consola.ttf",
    r"C:\Windows\Fonts\consolab.ttf",
    r"C:\Windows\Fonts\DejaVuSansMono.ttf",
    r"C:\Windows\Fonts\arial.ttf",
]

# 小号字符集：代码用大写字母 + 数字 + 常用符号
SMALL_CHARS = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ .+-%:,/()"
# 大号字符集：价格和涨跌只需要这些
LARGE_CHARS = "0123456789.+-%"

S_W, S_H = 8, 16
L_W, L_H = 12, 24

THRESHOLD = 100


def pick_font():
    for p in FONT_CANDIDATES:
        if os.path.isfile(p):
            return p
    raise SystemExit("[error] 找不到等宽字体")


def render_glyph(ch, font, w, h):
    """渲染一个字符到 w×h 的 0/1 点阵，居中；返回按行打包的字节列表"""
    img = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(img)

    bbox = d.textbbox((0, 0), ch, font=font)
    cw, chh = bbox[2] - bbox[0], bbox[3] - bbox[1]
    x = (w - cw) // 2 - bbox[0]
    y = (h - chh) // 2 - bbox[1]
    d.text((x, y), ch, font=font, fill=255)

    px = img.load()
    rows = []
    bytes_per_row = (w + 7) // 8
    for yy in range(h):
        bs = []
        for b in range(bytes_per_row):
            v = 0
            for bit in range(8):
                xx = b * 8 + bit
                if xx < w and px[xx, yy] > THRESHOLD:
                    v |= 1 << (7 - bit)
            bs.append(v)
        rows.extend(bs)
    return rows


def dots(rows):
    return sum(bin(b).count("1") for b in rows)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preview-only", action="store_true")
    args = ap.parse_args()

    path = pick_font()
    print(f"[OK] 字体: {path}")

    f_small = ImageFont.truetype(path, 14)
    f_large = ImageFont.truetype(path, 21)

    small = []
    large = []

    for ch in SMALL_CHARS:
        if ch == " ":
            small.append((ord(ch), [0] * ((S_W + 7) // 8) * S_H))
            continue
        rows = render_glyph(ch, f_small, S_W, S_H)
        small.append((ord(ch), rows))
        n = dots(rows)
        if n == 0:
            print(f"  [warn] 小号 '{ch}' 是空白字形")

    for ch in LARGE_CHARS:
        if ch == " ":
            large.append((ord(ch), [0] * ((L_W + 7) // 8) * L_H))
            continue
        rows = render_glyph(ch, f_large, L_W, L_H)
        large.append((ord(ch), rows))
        n = dots(rows)
        if n == 0:
            print(f"  [warn] 大号 '{ch}' 是空白字形")

    print(f"[OK] 小号 {len(small)} 个字符 ({S_W}x{S_H})")
    print(f"[OK] 大号 {len(large)} 个字符 ({L_W}x{L_H})")

    # ---------- 预览图 ----------
    S = 4
    pad = 8
    cols = 18
    cols2 = 14
    rows_n = (len(small) + cols - 1) // cols
    rows_n2 = (len(large) + cols2 - 1) // cols2
    cell_s = S_H * S + pad
    cell_l = L_H * S + pad
    W = max(cols * (S_W * S + pad), cols2 * (L_W * S + pad))
    H = rows_n * cell_s + 20 + rows_n2 * cell_l + pad
    img = Image.new("RGB", (W, H), (238, 242, 231))
    d = ImageDraw.Draw(img)
    for i, (cp, rows) in enumerate(small):
        cx = (i % cols) * (S_W * S + pad) + pad // 2
        cy = (i // cols) * cell_s + pad // 2
        bpr = (S_W + 7) // 8
        for yy in range(S_H):
            for xx in range(S_W):
                on = (rows[yy * bpr + xx // 8] >> (7 - (xx % 8))) & 1
                if on:
                    d.rectangle([cx + xx * S, cy + yy * S, cx + xx * S + S - 1,
                                 cy + yy * S + S - 1], fill=(61, 74, 60))
    # 大号（价格用，红色标出）
    y_off = rows_n * cell_s + 20
    for i, (cp, rows) in enumerate(large):
        cx = (i % cols2) * (L_W * S + pad) + pad // 2
        cy = y_off + (i // cols2) * cell_l + pad // 2
        bpr = (L_W + 7) // 8
        for yy in range(L_H):
            for xx in range(L_W):
                on = (rows[yy * bpr + xx // 8] >> (7 - (xx % 8))) & 1
                if on:
                    d.rectangle([cx + xx * S, cy + yy * S, cx + xx * S + S - 1,
                                 cy + yy * S + S - 1], fill=(192, 57, 43))
    img.save(PREVIEW)
    print(f"[OK] 预览图: {PREVIEW} ({img.width}x{img.height})")

    if args.preview_only:
        return 0

    # ---------- 生成 .h ----------
    L = [
        "// src/font_ascii.h —— 自动生成，勿手改",
        f"// 字体: {os.path.basename(path)}   重新生成: python tools/gen_font_ascii.py",
        "// 点阵格式: 行优先, 每行 1 或 2 字节, MSB = 最左像素（与 GFX drawBitmap 一致）",
        "#pragma once",
        "",
        "#include <stdint.h>",
        "",
        f"#define ASCII_S_W {S_W}",
        f"#define ASCII_S_H {S_H}",
        f"#define ASCII_L_W {L_W}",
        f"#define ASCII_L_H {L_H}",
        "",
        "typedef struct { uint8_t ch; uint8_t bmp[%d]; } AsciiGlyphS;" % (((S_W + 7) // 8) * S_H),
        "typedef struct { uint8_t ch; uint8_t bmp[%d]; } AsciiGlyphL;" % (((L_W + 7) // 8) * L_H),
        "",
        "static const AsciiGlyphS kAsciiS[] = {",
    ]
    for cp, rows in small:
        b = ", ".join(f"0x{v:02X}" for v in rows)
        L.append(f"  {{ '{chr(cp)}', {{ {b} }} }},   // {chr(cp)!r}")
    L += [
        "};",
        f"static const uint8_t kAsciiSCount = sizeof(kAsciiS) / sizeof(kAsciiS[0]);",
        "",
        "static const AsciiGlyphL kAsciiL[] = {",
    ]
    for cp, rows in large:
        b = ", ".join(f"0x{v:02X}" for v in rows)
        L.append(f"  {{ '{chr(cp)}', {{ {b} }} }},   // {chr(cp)!r}")
    L += [
        "};",
        f"static const uint8_t kAsciiLCount = sizeof(kAsciiL) / sizeof(kAsciiL[0]);",
        "",
    ]

    out = "\n".join(L)
    with open(OUT_H, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(out)

    small_b = len(small) * (2 + ((S_W + 7) // 8) * S_H)
    large_b = len(large) * (2 + ((L_W + 7) // 8) * L_H)
    print(f"[OK] 写入 {OUT_H}")
    print(f"     小号 {small_b} 字节 + 大号 {large_b} 字节 ≈ {(small_b + large_b)/1024:.1f} KB flash")
    return 0


if __name__ == "__main__":
    sys.exit(main())