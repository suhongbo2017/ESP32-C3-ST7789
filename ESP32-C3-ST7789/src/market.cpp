/*
 * market.cpp —— 腾讯批量行情，纯 HTTP 流式解析
 * ---------------------------------------------------------------------------
 * 设计要点：
 *   1. 用 HTTP 而非 HTTPS：省掉 TLS 的 ~40KB 内存与握手延迟（C3 只有 400KB SRAM）
 *   2. 逐行流式解析，不缓存整个响应体（峰值内存只有一个行缓冲）
 *   3. 不解析 GBK 字段（名称/币种），只取 ASCII 数字 —— 因此不需要 GBK 解码表
 *   4. 不需要 HTTP header 逻辑：行首不是 "v_us" 的行直接丢弃
 */
#include <Arduino.h>
#include <WiFi.h>

#include "config.h"
#include "holdings.h"
#include "market.h"

static const char    *kHost = "qt.gtimg.cn";   // 也支持 https，但见文件头说明
static const uint16_t kPort = 80;

static Quote    g_q[kHoldingCount];
static char     g_err[64] = "未连接";
static uint32_t g_lastOk  = 0;
static uint16_t g_okCount = 0;
static uint32_t g_fetchCount = 0;

static char g_path[sizeof("") + 8 * kHoldingCount + 4];   // "/q=usXXXX," * N

// ---------------------------------------------------------------------------
static void setErr(const char *msg) {
  strncpy(g_err, msg, sizeof(g_err) - 1);
  g_err[sizeof(g_err) - 1] = '\0';
}

// 在持仓表里按代码找下标；找不到返回 -1
static int findHolding(const char *sym) {
  for (uint8_t i = 0; i < kHoldingCount; ++i) {
    if (strcmp(kHoldings[i].sym, sym) == 0) return (int)i;
  }
  return -1;
}

// 数字字段的宽容解析：空串/非数字返回 NAN
static float parseNum(const char *s) {
  if (!s || !*s) return NAN;
  char *end = nullptr;
  float v = strtof(s, &end);
  if (end == s) return NAN;
  return v;
}

// 判断字段是否形如 "2026-10-05 16:00:02"（用时间戳当锚点，比硬编码下标抗字段变更）
static bool isTimestamp(const char *v) {
  size_t n = strlen(v);
  if (n < 16) return false;
  if (!(isdigit(v[0]) && isdigit(v[1]) && isdigit(v[2]) && isdigit(v[3]))) return false;
  if (v[4] != '-') return false;
  if (!(isdigit(v[5]) && isdigit(v[6]))) return false;
  if (v[7] != '-') return false;
  if (!(isdigit(v[8]) && isdigit(v[9]))) return false;
  if (v[10] != ' ') return false;
  if (!(isdigit(v[11]) && isdigit(v[12]))) return false;
  if (v[13] != ':') return false;
  if (!(isdigit(v[14]) && isdigit(v[15]))) return false;
  return true;
}

// 处理一行，形如：v_usNFLX="200~名称~NFLX.OQ~67.50~67.06~...~USD~...";
// 返回 true 表示这行是一条有效记录
static bool handleRecord(char *line) {
  char *p = line;
  while (*p == ' ' || *p == '\r' || *p == '\n') ++p;
  if (strncmp(p, "v_us", 4) != 0) return false;

  char *quote = strchr(p, '"');
  if (!quote) return false;

  // ---- 取代码：v_us<SYM>=" 之间的部分 ----
  char sym[12];
  size_t n = 0;
  for (char *s = p + 4; s < quote && *s != '=' && n < sizeof(sym) - 1; ++s) {
    sym[n++] = (char)toupper((unsigned char)*s);
  }
  sym[n] = '\0';
  int idx = findHolding(sym);
  if (idx < 0) return false;      // 不是我们的标的

  // ---- 定位 body 并就地切成字段 ----
  char *body = quote + 1;
  char *bodyEnd = strrchr(body, '"');
  if (bodyEnd) *bodyEnd = '\0';

  char *f[80];
  int nf = 0;
  f[nf++] = body;
  for (char *s = body; *s; ++s) {
    if (*s == '~') {
      *s = '\0';
      if (nf < (int)(sizeof(f) / sizeof(f[0]))) f[nf++] = s + 1;
    }
  }
  if (nf < 6) return false;

  // ---- 找时间戳锚点 ----
  int anchor = -1;
  for (int i = 0; i < nf; ++i) {
    if (isTimestamp(f[i])) { anchor = i; break; }
  }

  float last = parseNum(nf > 3 ? f[3] : nullptr);
  float prev = parseNum(nf > 4 ? f[4] : nullptr);
  if (isnan(last) || last <= 0) return false;   // 停牌/无数据

  Quote &q = g_q[idx];
  q.last = last;
  q.prev = prev;
  if (anchor >= 0 && anchor + 2 < nf) {
    q.chg = parseNum(f[anchor + 1]);
    q.pct = parseNum(f[anchor + 2]);
    strncpy(q.qtime, f[anchor], sizeof(q.qtime) - 1);
    q.qtime[sizeof(q.qtime) - 1] = '\0';
  } else {
    // 锚点缺失时退化为用昨收自己算
    q.chg = prev > 0 ? last - prev : NAN;
    q.pct = prev > 0 ? (last - prev) / prev * 100.0f : NAN;
    q.qtime[0] = '\0';
  }
  q.valid = true;
  return true;
}

// ---------------------------------------------------------------------------
void marketBegin() {
  strcpy(g_path, "/q=");
  for (uint8_t i = 0; i < kHoldingCount; ++i) {
    if (i) strcat(g_path, ",");
    strcat(g_path, "us");
    strcat(g_path, kHoldings[i].sym);
  }
  Serial.printf("[MKT] path %s (len %u)\n", g_path, (unsigned)strlen(g_path));

  for (uint8_t i = 0; i < kHoldingCount; ++i) {
    g_q[i].last = g_q[i].chg = g_q[i].pct = g_q[i].prev = NAN;
    g_q[i].qtime[0] = '\0';
    g_q[i].valid = false;
  }
}

// ---- 主机解析缓存 + 多 IP 尝试 ----
// qt.gtimg.cn 实测有两个 A 记录（119.147.12.144 / 119.147.12.145）。
// ESP32 的 hostByName 只返回一个，所以策略是：
//   1. 先试上次解析到的 IP（省掉 DNS）
//   2. 不行就重新解析（有机会拿到另一个 A 记录）并直连该 IP
//   3. 还不行再退回域名连接
static IPAddress g_hostIp;
static bool      g_hostIpValid = false;
static uint8_t   g_failStreak  = 0;

static bool connectQuote(WiFiClient &c, uint32_t &ms) {
  uint32_t t = millis();

  // 1) 先用上次解析到的 IP。失败时**重试一次**再作废 ——
  //    实测这里的失败往往是瞬时抖动，不作废能省掉一次 DNS（DNS 要 1~2 秒）。
  if (g_hostIpValid && (uint32_t)g_hostIp != 0) {
    for (uint8_t k = 0; k < 2; ++k) {
      if (c.connect(g_hostIp, kPort)) { ms = millis() - t; return true; }
      c.stop();
      delay(60);
    }
    g_hostIpValid = false;
  }

  // 2) 重新解析（域名有两个 A 记录，有机会拿到另一个）后直连
  IPAddress ip;
  for (uint8_t attempt = 0; attempt < 2; ++attempt) {
    if (WiFi.hostByName(kHost, ip) && (uint32_t)ip != 0) {
      g_hostIp      = ip;
      g_hostIpValid = true;
      if (c.connect(ip, kPort)) { ms = millis() - t; return true; }
      c.stop();
      g_hostIpValid = false;
    }
    delay(80);
  }

  // 3) 退回域名连接
  if (c.connect(kHost, kPort)) { ms = millis() - t; return true; }
  ms = millis() - t;
  return false;
}

// 单次拉取。输出诊断信息（connect 耗时 / 收到字节数 / 首字节耗时）
static bool marketFetchOnce(uint32_t &connectMs, uint32_t &bytesRx, uint32_t &firstByteMs) {
  connectMs = bytesRx = firstByteMs = 0;

  if (WiFi.status() != WL_CONNECTED) { setErr("WiFi 未连接"); return false; }

  WiFiClient client;
  // 注意：不要设太大。read() 的阻塞上限就是它。
  client.setTimeout(1);

  if (!connectQuote(client, connectMs)) {
    setErr("连不上行情源");
    return false;
  }

  client.printf("GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: esp32-c3-board/1\r\n"
                "Connection: close\r\n\r\n", g_path, kHost);

  char     line[800];
  size_t   len = 0;
  uint16_t ok = 0;
  bool     gotAny = false;
  uint32_t t0 = millis();

  // 批量读，按行切。header 行首不是 "v_us"，会被 handleRecord 直接丢掉。
  uint8_t chunk[256];
  while (true) {
    if (millis() - t0 > HTTP_TIMEOUT_MS) { if (!ok) setErr("行情请求超时"); break; }

    // 关键：用 available() 先判断，有数据才 read。
    // 早期直接 client.read(chunk, 256)，它会阻塞到读满 256 字节或超时，
    // 一次调用就能吃掉整个 8 秒窗口 —— 那就是“0 条有效数据, 用时 8002ms”的成因。
    int avail = client.available();
    if (avail <= 0) {
      if (!client.connected()) break;      // 对端已关闭且无数据 = 正常收完
      delay(2);
      continue;
    }
    int n = client.read(chunk, (avail < (int)sizeof(chunk)) ? avail : (int)sizeof(chunk));
    if (n <= 0) { delay(2); continue; }

    if (bytesRx == 0) firstByteMs = millis() - t0;
    bytesRx += (uint32_t)n;

    for (int i = 0; i < n; ++i) {
      char c = (char)chunk[i];
      if (c == '\n') {
        line[len] = '\0';
        if (handleRecord(line)) { ++ok; gotAny = true; }
        len = 0;
      } else if (len < sizeof(line) - 1) {
        line[len++] = c;
      } else {
        len = 0;   // 超长行（异常）丢弃
      }
    }
  }
  client.stop();

  if (ok > 0) {
    g_okCount = ok;
    g_lastOk  = millis();
    setErr("OK");
  } else {
    setErr("无有效数据");
  }
  return gotAny;
}

bool marketFetch() {
  g_fetchCount++;

  uint32_t conn = 0, bytes = 0, first = 0;
  uint32_t t0 = millis();

  if (marketFetchOnce(conn, bytes, first)) {
    g_failStreak = 0;
    Serial.printf("[MKT] ok %u/%u  connect=%lums rx=%u first=%lums total=%lums\n",
                  (unsigned)g_okCount, (unsigned)kHoldingCount, (unsigned long)conn, bytes,
                  (unsigned long)first, (unsigned long)(millis() - t0));
    return true;
  }

  Serial.printf("[MKT] FAIL %s  connect=%lums rx=%u first=%lums total=%lums -> retry\n",
                g_err, (unsigned long)conn, bytes, (unsigned long)first,
                (unsigned long)(millis() - t0));

  // 只在“快速失败”时才立刻重试：
  // 如果是超时失败（耗时已接近 2.5 秒），再重一次就会让一次刷新卡到 5 秒以上，
  // 不如等下一个周期。
  if (millis() - t0 < 1200) {
    delay(100);
    if (marketFetchOnce(conn, bytes, first)) {
      g_failStreak = 0;
      Serial.printf("[MKT] retry ok %u/%u  connect=%lums rx=%u\n", (unsigned)g_okCount,
                    (unsigned)kHoldingCount, (unsigned long)conn, bytes);
      return true;
    }
  } else {
    Serial.println(F("[MKT] 超时失败，不立即重试（避免卡更久）"));
  }

  if (g_failStreak < 255) ++g_failStreak;
  Serial.printf("[MKT] retry FAIL %s  connect=%lums rx=%u  failStreak=%u\n", g_err,
                (unsigned long)conn, bytes, (unsigned)g_failStreak);
  return false;
}

// 演示模式：不联网，用买入均价当基准做随机游走。
// 用途：没配 WiFi / WiFi 连不上 / 只想看界面效果时，也能验证屏幕、字库、布局。
void marketFillMock() {
  static bool seeded = false;
  if (!seeded) { randomSeed((uint32_t)esp_random()); seeded = true; }

  for (uint8_t i = 0; i < kHoldingCount; ++i) {
    Quote &q = g_q[i];
    float base = (kHoldings[i].cost > 0) ? kHoldings[i].cost : 50.0f;
    if (!q.valid) q.last = base;

    // ±0.2% 随机游走
    float drift = (random(-100, 101) / 100.0f) * (base * 0.002f);
    q.last += drift;
    if (q.last < 0.01f) q.last = 0.01f;

    q.prev = base;                       // 用成本当昨收，涨跌幅即相对成本的盈亏
    q.chg  = q.last - q.prev;
    q.pct  = q.prev > 0 ? q.chg / q.prev * 100.0f : 0.0f;
    strncpy(q.qtime, "MOCK", sizeof(q.qtime) - 1);
    q.qtime[sizeof(q.qtime) - 1] = '\0';
    q.valid = true;
  }

  g_okCount = kHoldingCount;
  g_lastOk  = millis();
  setErr("演示数据");
}

const Quote &marketQuote(uint8_t idx) {
  static const Quote kEmpty = { NAN, NAN, NAN, NAN, "", false };
  return idx < kHoldingCount ? g_q[idx] : kEmpty;
}

const char *marketLastError() { return g_err; }
uint32_t    marketLastOkMs()  { return g_lastOk; }
uint16_t    marketOkCount()   { return g_okCount; }
uint32_t    marketFetchCount(){ return g_fetchCount; }
uint8_t     marketFailStreak(){ return g_failStreak; }