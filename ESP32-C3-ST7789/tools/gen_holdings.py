#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
从 stocks.txt 持仓清单生成 src/holdings.h

用法:
    python tools/gen_holdings.py                    # 用默认清单
    python tools/gen_holdings.py --stocks <path>    # 指定清单
    python tools/gen_holdings.py --check            # 只校验不写文件

清单格式 (每行): 代码 名称 [买入价 持有数量]
    US.NFLX 奈飞 77.06 10
    '#' 开头为注释, 空行忽略。

输出的 holdings.h 接口（固件端已按此写死，勿改）:
    typedef struct {
      const char *sym;    // "NFLX"       —— 腾讯行情用的代码(不含市场前缀)
      const char *name;   // "奈飞"        —— 屏幕显示名(走中文字库)
      float       cost;   // 77.06        —— 买入均价, 无则 -1
      float       qty;    // 10           —— 持有数量, 无则 -1
    } Holding;
    extern const Holding kHoldings[];
    extern const uint8_t kHoldingCount;
"""

import argparse
import os
import re
import sys

# Windows 终端默认 GBK, 强制 UTF-8 输出避免中文乱码
for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

DEFAULT_STOCKS = os.path.expanduser(
    r"C:\Users\Subuntu\.pi\agent\skills\futu-daily-report\stocks.txt"
)
HERE = os.path.dirname(os.path.abspath(__file__))
OUT_PATH = os.path.join(HERE, "..", "src", "holdings.h")

# 腾讯行情只认纯字母代码; US.BRK.B 这类带点的也要保留
SYM_RE = re.compile(r"^[A-Za-z][A-Za-z0-9.\-]*$")


def parse(path):
    holdings, problems = [], []
    with open(path, encoding="utf-8") as fh:
        for lineno, raw in enumerate(fh, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split()
            if len(parts) < 2:
                problems.append(f"{path}:{lineno} 字段不足: {line!r}")
                continue

            code = parts[0]
            # US.NFLX -> NFLX
            sym = code.split(".")[-1].upper()
            if not SYM_RE.match(sym):
                problems.append(f"{path}:{lineno} 代码非法: {code!r}")
                continue

            # 名称可以含空格 ("Rocket Lab" / "Oklo Inc"), 所以从尾部倒着认数字:
            # 末尾最多 2 个数字 = [成本 数量], 中间剩下的全是名称。
            tail = 0
            while tail < 2 and len(parts) - 1 - tail > 1:
                try:
                    float(parts[-1 - tail])
                except ValueError:
                    break
                tail += 1

            name = " ".join(parts[1:len(parts) - tail]) if tail else " ".join(parts[1:])
            if not name:
                problems.append(f"{path}:{lineno} 名称为空: {line!r}")
                continue

            nums = []
            for tok in parts[len(parts) - tail:]:
                try:
                    nums.append(float(tok))
                except ValueError:
                    nums.append(-1.0)
            cost = nums[0] if len(nums) >= 1 else -1.0
            qty = nums[1] if len(nums) >= 2 else -1.0

            holdings.append({
                "sym": sym,
                "name": name,
                "cost": cost,
                "qty": qty,
            })

    # 重复代码检测
    seen = {}
    for h in holdings:
        seen.setdefault(h["sym"], []).append(h["name"])
    for sym, names in seen.items():
        if len(names) > 1:
            problems.append(f"代码重复: {sym} ({', '.join(names)})")

    return holdings, problems


def c_escape(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')


def render(holdings, src_path):
    lines = [
        "// src/holdings.h —— 自动生成，勿手改",
        f"// 来源: {src_path}",
        "// 重新生成: python tools/gen_holdings.py",
        "#pragma once",
        "",
        "#include <stdint.h>",
        "",
        "typedef struct {",
        "  const char *sym;   // 行情代码 (不含市场前缀)",
        "  const char *name;  // 屏幕显示名",
        "  float       cost;  // 买入均价, -1 = 未填",
        "  float       qty;   // 持有数量, -1 = 未填",
        "} Holding;",
        "",
        "static const Holding kHoldings[] = {",
    ]
    for h in holdings:
        cost = "%.4ff" % h["cost"] if h["cost"] >= 0 else "-1.0f"
        qty = "%.4ff" % h["qty"] if h["qty"] >= 0 else "-1.0f"
        lines.append(
            '  { "%s", "%s", %s, %s },' % (c_escape(h["sym"]), c_escape(h["name"]), cost, qty)
        )
    lines += [
        "};",
        "",
        "static const uint8_t kHoldingCount = sizeof(kHoldings) / sizeof(kHoldings[0]);",
        "",
    ]
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--stocks", default=DEFAULT_STOCKS)
    ap.add_argument("--check", action="store_true", help="只校验, 不写文件")
    args = ap.parse_args()

    if not os.path.isfile(args.stocks):
        print(f"[ERR] 清单不存在: {args.stocks}", file=sys.stderr)
        return 2

    holdings, problems = parse(args.stocks)

    if not holdings:
        print("[ERR] 没解析出任何持仓", file=sys.stderr)
        return 2

    if problems:
        print("[WARN] 解析问题:")
        for p in problems:
            print("  - " + p)

    total_cost = sum(h["cost"] * h["qty"] for h in holdings if h["cost"] > 0 and h["qty"] > 0)
    print(f"[OK] 解析到 {len(holdings)} 个持仓:")
    for h in holdings:
        mark = "" if h["cost"] > 0 else "  (无成本)"
        print("  %-8s %-14s cost=%-9.3f qty=%-8.2f%s"
              % (h["sym"], h["name"], h["cost"], h["qty"], mark))
    print(f"     已知成本合计 = {total_cost:,.2f} USD")

    # 单页 6 行, 给出翻页数
    rows = 6
    print(f"     每页 {rows} 行 -> 共 {(len(holdings) + rows - 1) // rows} 页")

    if args.check:
        print("[OK] --check 模式, 未写文件")
        return 0

    out = render(holdings, args.stocks)
    out_abs = os.path.abspath(OUT_PATH)
    os.makedirs(os.path.dirname(out_abs), exist_ok=True)
    with open(out_abs, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(out)
    print(f"[OK] 写入 {out_abs}  ({len(out)} 字节)")
    return 0


if __name__ == "__main__":
    sys.exit(main())