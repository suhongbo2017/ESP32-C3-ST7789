#pragma once
/*
 * market.h —— 行情获取（腾讯批量接口，纯 HTTP，零额外依赖）
 * ---------------------------------------------------------------------------
 * 数据源: http://qt.gtimg.cn/q=usNFLX,usMSFT,...
 *   - 一次请求拿全部持仓，14 个标的约 8KB 文本
 *   - 故意用 HTTP 而不是 HTTPS：省掉 TLS 的 ~40KB 内存和握手延迟
 *   - 只解析 ASCII 数字字段（名称/币种等 GBK 字段一律不碰，避免 GBK 解码表）
 *
 * 下标与 holdings.h 的 kHoldings[] 一一对应。
 */
#include <stdint.h>

struct Quote {
  float last;    // 现价
  float chg;     // 涨跌额
  float pct;     // 涨跌幅（百分数，+0.66 表示 +0.66%）
  float prev;    // 昨收
  char  qtime[20];  // 行情时间 "2026-10-05 16:00:02"
  bool  valid;   // 本条是否有效
};

void        marketBegin();
bool        marketFetch();            // 拉一次全部持仓；true = 至少拿到一条有效数据
void        marketFillMock();         // 用持仓成本生成随机波动数据（演示模式，不联网）

const Quote &marketQuote(uint8_t idx);   // idx 越界返回无效 Quote
const char *marketLastError();           // 最近一次失败原因（中文，可直接上屏）
uint32_t    marketLastOkMs();            // 最近一次成功的 millis()
uint16_t    marketOkCount();             // 最近一次成功的条数
uint32_t    marketFetchCount();          // 累计请求次数
uint8_t     marketFailStreak();          // 连续失败次数（用于退避）