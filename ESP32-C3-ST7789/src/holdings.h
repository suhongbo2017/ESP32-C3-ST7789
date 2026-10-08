// src/holdings.h —— 自动生成，勿手改
// 来源: C:\Users\Subuntu\.pi\agent\skills\futu-daily-report\stocks.txt
// 重新生成: python tools/gen_holdings.py
#pragma once

#include <stdint.h>

typedef struct {
  const char *sym;   // 行情代码 (不含市场前缀)
  const char *name;  // 屏幕显示名
  float       cost;  // 买入均价, -1 = 未填
  float       qty;   // 持有数量, -1 = 未填
} Holding;

static const Holding kHoldings[] = {
  { "NFLX", "奈飞", 77.0600f, 10.0000f },
  { "SKHY", "SK海力士", 152.9330f, 3.0000f },
  { "QCOM", "高通", 168.9700f, 2.0000f },
  { "ORCL", "甲骨文", 137.0280f, 10.0000f },
  { "SPCX", "SpaceX", 117.9500f, 1.0000f },
  { "NOK", "诺基亚", 23.5100f, 54.0000f },
  { "NVTS", "纳微半导体", 21.4450f, 40.0000f },
  { "RKLB", "Rocket Lab", 67.1230f, 30.0000f },
  { "OKLO", "Oklo Inc", 70.1800f, 20.0000f },
  { "KTOS", "克瑞拓斯安全防卫", 63.3260f, 10.0000f },
  { "MSFT", "微软", 367.7080f, 5.0000f },
  { "NVDA", "英伟达", 169.6800f, 20.0000f },
  { "GOOGL", "谷歌-A", 240.7600f, 10.0000f },
  { "ASX", "日月光半导体", 21.8160f, 130.0000f },
};

static const uint8_t kHoldingCount = sizeof(kHoldings) / sizeof(kHoldings[0]);
