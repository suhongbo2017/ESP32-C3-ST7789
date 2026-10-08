/*
 * ESP32-C3-SuperMini + ST7789 240x320 —— futu 持仓桌面看板
 * ---------------------------------------------------------------------------
 * 做什么：
 *   一屏 6 行持仓，显示 代码 / 中文名 / 现价 / 涨跌额 / 涨跌幅（红涨绿跌），
 *   14 个持仓分 3 页自动轮播，每 5 秒拉一次行情，只重画变化的行。
 *
 * 数据源：腾讯批量行情 http://qt.gtimg.cn/q=usNFLX,usMSFT,...
 *   —— 只取 ASCII 数字字段，中文名来自本地 holdings.h（不需要 GBK 解码表）
 *
 * 配网：不需要改代码。首次上电没有凭据时会自动开热点 FutuBoard-XXXX，
 *   手机浏览器打开 http://192.168.4.1 填 WiFi 即可（凭据存 NVS）。
 *   之后想换 WiFi：BOOT 键长按 3 秒，或串口发 w / W。
 *
 * 接线（与点亮测试相同，未改动）：
 *   SCL→GPIO4  SDA→GPIO6  RES→GPIO3  A0/DC→GPIO5  CS→GPIO7  BLK→GPIO10
 *
 * 串口命令（115200，抓串口用 capture.py，别用 pio device monitor）：
 *   p 下一页   n 自动轮播   r 立即刷新   m 演示模式
 *   d 视觉自检   w 进配网   W 清凭据配网   c 重连  1-4 色彩配置   h 帮助
 * 板载 BOOT 键（GPIO9）：短按翻页 / 长按 700ms 切色彩 / 长按 3 秒重配网
 */
#include <Arduino.h>
#include <WiFi.h>

#include "config.h"
#include "holdings.h"
#include "market.h"
#include "ui.h"
#include "wifi_setup.h"

// ============================ 运行状态 ============================
static uint32_t g_lastFetchMs = 0;
static uint32_t g_lastBarMs   = 0;
static bool     g_mock        = false;   // 演示模式：不联网，用持仓成本造数据
// 开机不立即开滚动：早期初始化阶段（tft.init 后紧跟着整屏绘制）就发
// VSCRDEF/VSCRSADD 容易出问题。等启动完成后再开（实测运行时开启完全稳定）。
static bool     g_scrollAuto    = true;
static uint32_t g_scrollStartAt = 0;

// ============================ 小工具 ============================
static void logf(const char *fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  Serial.print(F("[BOARD] "));
  Serial.println(buf);
  Serial.flush();
}

// 把配网状态机映射到屏幕状态栏
static void updateLinkStatus() {
  if (g_mock) {
    uiSetWifi(false);
    uiSetStatus("演示数据");
    return;
  }
  switch (wfMode()) {
    case WIFI_MODE_CONFIG:
      uiSetWifi(false);
      uiSetStatus("配网模式");
      break;
    case WIFI_MODE_STA_OK:
      uiSetWifi(true);
      uiSetStatus(marketLastError());     // "OK" 或具体失败原因
      break;
    case WIFI_MODE_STA_CONNECTING:
      uiSetWifi(false);
      uiSetStatus("连接中");
      break;
    default:
      uiSetWifi(false);
      uiSetStatus("无网络");
      break;
  }
}

static bool inConfigMode() { return wfMode() == WIFI_MODE_CONFIG; }

// 连续失败时退避，成功立即恢复（避免网络抖动时频繁重试刷屏）
static uint32_t refreshInterval() {
  uint8_t s = marketFailStreak();
  if (s == 0) return REFRESH_MS;
  if (s == 1) return REFRESH_MS * 2;
  if (s == 2) return REFRESH_MS * 4;
  return REFRESH_MS * 8;      // 最多 8 倍（5s -> 40s）
}

// ============================ 行情 ============================
static void fetchAndRedraw() {
  g_lastFetchMs = millis();
  bool ok = marketFetch();
  uiSetStatus(ok ? "OK" : marketLastError());
  uiRefreshPage();

  logf("行情 %s  有效 %u/%u  heap=%u", ok ? "OK" : marketLastError(),
       (unsigned)marketOkCount(), (unsigned)kHoldingCount, (unsigned)ESP.getFreeHeap());
}

// 演示模式：本地造数据，不联网
static void mockTick() {
  g_lastFetchMs = millis();
  marketFillMock();
  uiSetStatus("演示数据");
  uiRefreshPage();

  static uint16_t n = 0;
  if (++n % 10 == 0) logf("演示数据 第 %u 次  heap=%u", n, (unsigned)ESP.getFreeHeap());
}

// ============================ 输入 ============================
// BOOT 键三档：
//   <700ms 松手        -> 翻页
//   700ms~3s 松手      -> 切色彩配置
//   按住 ≥3s（不松手）  -> 清凭据并进配网
// 开机前 3 秒不响应 —— GPIO9 是 strapping 脚，上电瞬间电平未稳。
#define BTN_SETTLE_MS 3000
#define BTN_PAGE_MS   700
#define BTN_CONFIG_MS 3000

static void pollButton() {
  static uint32_t pressStart = 0;
  static bool     configFired = false;

  if (millis() < BTN_SETTLE_MS) return;

  bool down = (digitalRead(BTN_PIN) == LOW);

  if (!down) {
    if (pressStart && !configFired) {
      uint32_t held = millis() - pressStart;
      if (held >= BTN_PAGE_MS) {
        uint8_t next = (uiColorCfg() + 1) % 4;
        uiSetColorCfg(next);
        logf("BOOT 按住 %lums -> 色彩配置 %u", (unsigned long)held, (unsigned)(next + 1));
        uiDrawFrame();
        uiDrawPage();
      } else if (!inConfigMode()) {
        logf("BOOT 短按 -> 手动前进一行（自动滚动暂停）");
        uiScrollAdvance();
      }
    }
    pressStart  = 0;
    configFired = false;
    return;
  }

  if (!pressStart) {
    pressStart  = millis();
    configFired = false;
    return;
  }

  if (!configFired && millis() - pressStart >= BTN_CONFIG_MS) {
    configFired = true;
    logf("BOOT 长按 3 秒 -> 清除 WiFi 凭据并进入配网");
    wfForgetAndConfig();
  }
}

// ============================ 视觉自检 ============================
static void runDiagnostics() {
  logf("进入视觉自检（约 10 秒），结束后自动返回看板");
  uiSetStatus("自检中");
  uiDrawFrame();

  // 1) 8 色彩条 + 16 级灰阶
  const uint16_t bars[8] = { ST77XX_WHITE, ST77XX_YELLOW, ST77XX_CYAN,  ST77XX_GREEN,
                             ST77XX_MAGENTA, ST77XX_RED,  ST77XX_BLUE,  ST77XX_BLACK };
  int16_t top = TOP_BAR_H, area = TFT_H - TOP_BAR_H - BOTTOM_BAR_H;
  int16_t bw = TFT_W / 8;
  for (int i = 0; i < 8; i++) tft.fillRect(i * bw, top, bw, area / 2, bars[i]);
  int16_t gw = TFT_W / 16;
  for (int i = 0; i < 16; i++) {
    uint8_t v = i * 255 / 15;
    tft.fillRect(i * gw, top + area / 2, gw, area / 2, tft.color565(v, v, v));
  }
  delay(2500);

  // 2) 边界与四角（检查分辨率/偏移是否选对）
  tft.fillScreen(ST77XX_BLACK);
  tft.drawRect(0, 0, TFT_W, TFT_H, ST77XX_WHITE);
  const int16_t b = 20;
  tft.fillRect(0, 0, b, b, ST77XX_RED);
  tft.fillRect(TFT_W - b, 0, b, b, ST77XX_GREEN);
  tft.fillRect(0, TFT_H - b, b, b, ST77XX_BLUE);
  tft.fillRect(TFT_W - b, TFT_H - b, b, b, ST77XX_YELLOW);
  tft.drawCircle(TFT_W / 2, TFT_H / 2, 60, ST77XX_ORANGE);
  tft.drawFastHLine(0, TFT_H / 2, TFT_W, ST77XX_WHITE);
  tft.drawFastVLine(TFT_W / 2, 0, TFT_H, ST77XX_WHITE);
  delay(2500);

  // 3) 文字 + 中文字库抽查
  tft.fillScreen(ST77XX_BLACK);
  tft.setTextSize(2);
  tft.setTextColor(ST77XX_WHITE, ST77XX_BLACK);
  tft.setCursor(8, 20);
  tft.print("ST7789 OK");
  tft.setTextSize(1);
  tft.setCursor(8, 44);
  tft.printf("SPI %dMHz  cfg %u", (int)(TFT_SPEED / 1000000), (unsigned)(uiColorCfg() + 1));
  uiDrawCnText(8, 60, "持仓看板涨跌幅无数据", ST77XX_WHITE, 10);
  uiDrawCnText(8, 84, "奈飞海力士高通甲骨文", ST77XX_WHITE, 10);
  uiDrawCnText(8, 108, "微软英伟达日月光半导体", ST77XX_WHITE, 10);
  uiDrawCnText(8, 132, "配网模式热点浏览器", ST77XX_WHITE, 10);
  delay(3000);

  // 4) 背光：硬开关 + PWM
  for (int i = 0; i < 2; i++) {
    uiBacklight(0);   delay(400);
    uiBacklight(255); delay(400);
  }
  for (int d = 255; d >= 0; d -= 15) { uiBacklight(d); delay(10); }
  for (int d = 0; d <= 255; d += 15) { uiBacklight(d); delay(10); }
  uiBacklight(255);

  logf("自检结束");
  uiSetStatus("OK");
}

// ============================ 串口命令 ============================
static void showHelp() {
  Serial.println(F("------------------------------------------"));
  Serial.println(F("串口命令:"));
  Serial.println(F("  p   手动前进一行（同时暂停自动滚动）"));
  Serial.println(F("  n   循环滚动 开/关"));
  Serial.println(F("  z   切换滚动方向（画面向下滚 / 不动时用）"));
  Serial.println(F("  r   立即刷新行情"));
  Serial.println(F("  m   演示模式 开/关（不联网，用持仓成本造数据）"));
  Serial.println(F("  d   视觉自检（彩条/边界/中文/背光）"));
  Serial.println(F("  s   诊断扫描 WiFi（逐条打印 AP/信道/RSSI）"));
  Serial.println(F("  i   打印完整设备状态（WiFi/AP/客户端/扫描/内存）"));
  Serial.println(F("  t   HTTP 自测：请求自己的配网页，验证页面/列表可用"));
  Serial.println(F("  C   串口配网（不用热点/手机，直接输 SSID 和密码）"));
  Serial.println(F("  w   进入配网模式（保留已存凭据）"));
  Serial.println(F("  W   清除 WiFi 凭据并配网"));
  Serial.println(F("  c   重连 WiFi"));
  Serial.println(F("  1-4 锁定色彩配置 (3=RGB/INVOFF 是本机正确值)"));
  Serial.println(F("  h   显示本帮助"));
  Serial.println(F("板载 BOOT: 短按翻页 / 长按 0.7s 切色彩 / 长按 3s 重配网"));
  Serial.println(F("------------------------------------------"));
  Serial.flush();
}

static void handleCmd(int ch) {
  switch (ch) {
    case 'p':
      logf("手动前进一行（自动滚动暂停）");
      uiScrollAdvance();
      break;
    case 'n':
      uiScrollEnable(!uiScrollEnabled());
      logf("循环滚动 %s", uiScrollEnabled() ? "开" : "关");
      break;
    case 'z':
      logf("滚动方向 -> invert=%d（看不到滚动就切一下）", (int)uiScrollFlipDir());
      break;
    case 'r':
      logf("手动刷新行情");
      if (g_mock) mockTick(); else fetchAndRedraw();
      break;
    case 'm':
      g_mock = !g_mock;
      g_lastFetchMs = 0;
      logf("演示模式 %s", g_mock ? "开（不联网）" : "关（联网取真实行情）");
      updateLinkStatus();
      break;
    case 'd':
      runDiagnostics();
      uiDrawFrame();
      uiDrawPage();
      break;
    case 's':
      wfDiagScan();
      break;
    case 'i':
      wfPrintStatus();
      break;
    case 't':
      wfSelfTest();
      break;
    case 'C':
      wfSerialConfigStart();
      break;
    case 'w':
      wfEnterConfigMode();
      break;
    case 'W':
      wfForgetAndConfig();
      break;
    case 'c':
      logf("重新连接 WiFi");
      wfReconnect();
      break;
    case '1': case '2': case '3': case '4':
      uiSetColorCfg((uint8_t)(ch - '1'));
      logf("色彩配置 -> %u", (unsigned)(uiColorCfg() + 1));
      uiDrawFrame();
      uiDrawPage();
      break;
    case 'h':
      showHelp();
      break;
    case '\r': case '\n':
      break;
    default:
      logf("未知命令 '%c'（按 h 看帮助）", ch);
      break;
  }
}

static void pollSerial() {
  while (Serial.available()) {
    int c = Serial.read();
    if (wfSerialConfigActive()) {
      // 串口配网进行中：所有输入都当配网内容（输 ! 退出）
      wfSerialConfigFeed((char)c);
      continue;
    }
    handleCmd(c);
  }
}

// ============================ setup / loop ============================
void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);   // USB CDC：没有主机读串口时不要阻塞
  delay(1200);

  Serial.println();
  Serial.println(F("=========================================="));
  Serial.println(F(" futu 持仓桌面看板  (ESP32-C3 + ST7789)"));
  Serial.println(F("=========================================="));
  Serial.printf("持仓 %u 个, %u 行/页, %u 页\n", (unsigned)kHoldingCount,
                (unsigned)ROWS_PER_PAGE, (unsigned)uiPageCount());

  pinMode(BTN_PIN, INPUT_PULLUP);

  uiBegin();                       // 背光 + tft + 颜色配置 + 全屏清屏 + 画好首页
  marketBegin();                   // 拼好行情 URL
  wfBegin();                       // 读凭据 -> 连 WiFi 或进配网（会画配网画面）
  // 注：uiBegin() 已经画好看板首页（页码 0），这里不再重复画，省一次全屏重绘
  showHelp();
  logf("启动完成, heap=%u", (unsigned)ESP.getFreeHeap());
}

void loop() {
  wfPoll();                        // WiFi 状态机 + 配网时处理 HTTP

  // 配网模式下只维护配网页面，不跑看板刷新（否则会盖掉配网画面）
  if (inConfigMode()) {
    pollButton();                  // 保留长按 3 秒的响应
    pollSerial();
    delay(5);
    return;
  }

  pollButton();
  pollSerial();

  // 1) 定时取数（或造演示数据）
  //    注意：不能在这里判断“是否正在滚动”—— 滚动是常态，那会永远不发请求。
  //    滚动期间的数据刷新由 uiRefreshPage() 内部标记 pending 处理。
  if (millis() - g_lastFetchMs >= refreshInterval()) {
    if (g_mock)                             mockTick();
    else if (wfConnected())                 fetchAndRedraw();
    else                                    updateLinkStatus();
  }

  // 2) 底栏 "update Ns ago" 每秒走字
  if (millis() - g_lastBarMs >= 1000) {
    g_lastBarMs = millis();
    updateLinkStatus();
    uiRefreshPage();
  }

  // 3) 滚动状态机
  //    开启时机很关键：实测“启动早期（4 秒）开滚动”会掉 USB，
  //    “设备稳定运行后再开”完全正常。所以等到 WiFi 连上且拿到第一笔行情再开。
  if (g_scrollAuto && !uiScrollEnabled() && wfConnected() && marketLastOkMs() != 0) {
    g_scrollAuto = false;
    uiScrollEnable(true);
    logf("开启循环滚动（WiFi+数据就绪）");
  }
  uiTicker();

  delay(1);          // 原来是 5ms；调小让动画步进更准时（否则会有 ±5ms 抖动）
}