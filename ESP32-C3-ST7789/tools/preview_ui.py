#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
按 ui.cpp 的布局参数，用真实点阵字库渲染一张 240x320 的 UI 预览图。

为什么需要它：ESP32 那块屏我看不到，改完 UI 只能靠你反馈。这个脚本
直接读取 src/font_ascii.h 和 src/font_cn.h 里的位图数据，按 ui.cpp 里
同样的坐标/颜色画一遍 —— 所以看到的就应该是屏上真实的排布。

用法:
    python tools/preview_ui.py
    python tools/preview_ui.py --scale 3
"""

import argparse
import os
import re
import sys

from PIL import Image, ImageDraw

for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
OUT = os.path.join(HERE, "ui_preview.png")

# ---------- 屏幕与布局常量（与 src/config.h、src/ui.cpp 保持一致）----------
W, H = 240, 320
TOP_BAR_H = 24
ROW_H = 46
ROWS_PER_PAGE = 6
ROW_TOP = TOP_BAR_H
CARD_MARGIN_X = 6
CARD_MARGIN_Y = 1
CARD_NAME_MAX = 6
BOTTOM_TOP = ROW_TOP + ROWS_PER_PAGE * ROW_H      # 300

# ---------- 配色（与 src/config.h 一致：黑色调 + 正红正绿）----------
C_BG      = (0x00, 0x00, 0x00)
C_CARD    = (0x1C, 0x1C, 0x1E)
C_CARD_LN = (0x2C, 0x2C, 0x2E)
C_TOPBAR  = (0x14, 0x14, 0x16)
C_TOPTXT  = (0xF2, 0xF2, 0xF7)
C_TEXT    = (0xEB, 0xEB, 0xF0)
C_DIM     = (0x9A, 0x9A, 0xA0)
C_UP      = (0xFF, 0x3B, 0x30)
C_DOWN    = (0x00, 0xC8, 0x53)
C_FLAT    = (0x8E, 0x8E, 0x93)
C_ACCENT  = (0x5A, 0x8C, 0xFF)


def parse_ascii(path):
    """从 font_ascii.h 提取 {字符: (w,h,bytes)}"""
    src = open(path, encoding="utf-8").read()
    out_s, out_l = {}, {}

    def grab(block, w, h, dst):
        for m in re.finditer(r"\{ '(.?)', \{ ([^}]*)\} \}", block, re.S):
            ch = m.group(1)
            vals = [int(v, 16) for v in re.findall(r"0x([0-9A-F]{2})", m.group(2))]
            dst[ch] = (w, h, vals)

    ms = re.search(r"kAsciiS\[\] = \{(.*?)\n\};", src, re.S)
    ml = re.search(r"kAsciiL\[\] = \{(.*?)\n\};", src, re.S)
    if ms:
        grab(ms.group(1), 8, 16, out_s)
    if ml:
        grab(ml.group(1), 12, 24, out_l)
    return out_s, out_l


def parse_cjk(path):
    """从 font_cn.h 提取 {码点: bytes}"""
    src = open(path, encoding="utf-8").read()
    out = {}
    for m in re.finditer(r"\{ 0x([0-9A-F]{4}), \{ ([^}]*)\} \}", src, re.S):
        cp = int(m.group(1), 16)
        vals = [int(v, 16) for v in re.findall(r"0x([0-9A-F]{2})", m.group(2))]
        out[cp] = vals
    return out


class Canvas:
    def __init__(self, img):
        self.d = ImageDraw.Draw(img)

    def rect(self, x, y, w, h, color):
        self.d.rectangle([x, y, x + w - 1, y + h - 1], fill=color)

    def round_rect(self, x, y, w, h, r, fill, outline=None):
        self.d.rounded_rectangle([x, y, x + w - 1, y + h - 1], radius=r,
                                 fill=fill, outline=outline)

    def bitmap(self, x, y, w, h, data, color):
        """1-bit 行优先，每行 (w+7)//8 字节，MSB 最左"""
        bpr = (w + 7) // 8
        for yy in range(h):
            for xx in range(w):
                if (data[yy * bpr + xx // 8] >> (7 - (xx % 8))) & 1:
                    self.d.point((x + xx, y + yy), fill=color)

    def text_ascii(self, x, y, s, color, table, large):
        cw = 12 if large else 8
        for ch in s.upper():
            g = table.get(ch)
            if g:
                self.bitmap(x, y, g[0], g[1], g[2], color)
            x += cw
        return x

    def text_cjk(self, x, y, s, color, table, max_chars=999, ascii_table=None):
        """混合文本：汉字用 16x16，ASCII 用 8x16 点阵（与固件 uiDrawCnTextBg 一致）"""
        n = 0
        for ch in s:
            if n >= max_chars:
                break
            cp = ord(ch)
            if cp < 0x80:
                if ascii_table:
                    g = ascii_table.get(ch.upper())
                    if g:
                        self.bitmap(x, y, g[0], g[1], g[2], color)
                x += 8          # 与固件 uiDrawCnTextBg 保持一致（ASCII 用 8px 宽点阵）
                n += 1
                continue
            g = table.get(cp)
            if g:
                self.bitmap(x, y, 16, 16, g, color)
            x += 16
            n += 1
        return x


SAMPLES = [
    ("NFLX",  "奈飞",      "67.50",  "+0.44",  "+0.66%"),
    ("SKHY",  "SK海力士",  "195.02", "-0.11",  "-0.06%"),
    ("QCOM",  "高通",      "180.79", "-4.08",  "-2.21%"),
    ("ORCL",  "甲骨文",    "142.48", "+0.18",  "+0.13%"),
    ("SPCX",  "SpaceX",    "171.09", "+12.13", "+7.63%"),
    ("NVDA",  "英伟达",    "238.90", "+4.95",  "+2.12%"),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--scale", type=int, default=2)
    args = ap.parse_args()

    small, large = parse_ascii(os.path.join(ROOT, "src", "font_ascii.h"))
    cjk = parse_cjk(os.path.join(ROOT, "src", "font_cn.h"))
    print(f"[OK] 字库: ASCII 小号 {len(small)} / 大号 {len(large)} / 汉字 {len(cjk)}")

    img = Image.new("RGB", (W, H), C_BG)
    c = Canvas(img)

    # ---------- 顶栏 ----------
    c.rect(0, 0, W, TOP_BAR_H, C_TOPBAR)
    c.text_cjk(8, 4, "持仓看板", C_TOPTXT, cjk, 4)
    page = "1/3"
    pw = len(page) * 8
    c.text_ascii(W - 8 - pw, 4, page, C_TOPTXT, small, False)
    cx_dot = W - 14 - pw
    c.d.ellipse([cx_dot - 3, 12 - 3, cx_dot + 3, 12 + 3], fill=(0x7F, 0xD0, 0x86))
    c.rect(0, TOP_BAR_H - 1, W, 1, C_ACCENT)

    # ---------- 卡片 ----------
    for slot, (sym, name, price, chg, pct) in enumerate(SAMPLES):
        ry = ROW_TOP + slot * ROW_H
        cx = CARD_MARGIN_X
        cw = W - 2 * CARD_MARGIN_X
        cy = ry + CARD_MARGIN_Y
        chh = ROW_H - 2 * CARD_MARGIN_Y

        c.round_rect(cx, cy, cw, chh, 4, C_CARD, C_CARD_LN)

        up = pct.startswith("+")
        accent = C_UP if up else (C_DOWN if pct.startswith("-") else C_FLAT)
        c.rect(cx + 1, cy + 4, 4, chh - 8, accent)

        xL = cx + 13
        xR = cx + cw - 8

        # 代码（小号 8x16）
        c.text_ascii(xL, cy + 4, sym, C_TEXT, small, False)

        # 价格（大号 12x24，右对齐）
        pwid = len(price) * 12
        c.text_ascii(xR - pwid, cy + 2, price, C_TEXT, large, True)

        # 中文名（16x16，左下；混合文本用 ascii_table）
        c.text_cjk(xL, cy + 24, name, C_DIM, cjk, CARD_NAME_MAX, small)

        # 涨跌（小号，右下）
        s = f"{chg} {pct}"
        swid = len(s) * 8
        c.text_ascii(xR - swid, cy + 27, s, accent, small, False)

    # ---------- 底栏 ----------
    c.rect(0, BOTTOM_TOP, W, H - BOTTOM_TOP, C_BG)
    c.text_ascii(8, BOTTOM_TOP + 2, "UPDATE", C_DIM, small, False)
    c.text_ascii(64, BOTTOM_TOP + 2, "3S", C_ACCENT, small, False)
    c.text_ascii(112, BOTTOM_TOP + 2, "AGO", C_DIM, small, False)
    st = "已更新"
    stx = W - 8 - len(st) * 16
    c.text_cjk(stx, BOTTOM_TOP + 2, st, C_DOWN, cjk, 8)

    if args.scale != 1:
        img = img.resize((W * args.scale, H * args.scale), Image.NEAREST)
    img.save(OUT)
    print(f"[OK] 预览图: {OUT} ({img.width}x{img.height}, scale={args.scale})")
    return 0


if __name__ == "__main__":
    sys.exit(main())