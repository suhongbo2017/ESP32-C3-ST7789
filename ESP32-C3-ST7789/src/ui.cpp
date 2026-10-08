/*
 * ui.cpp —— 看板界面（卡片风 + ST7789 硬件平滑滚动）
 * ---------------------------------------------------------------------------
 * 视觉风格：深色底 + 圆角卡片 + 左侧涨跌色条（不再是整块色块表格）
 *
 *   ┌──────────────────────────────┐
 *   │ 持仓看板              ● 1/3  │  顶栏 24px
 *   ├──────────────────────────────┤
 *   │ ▌ NFLX                 525.18│  卡片：左侧 4px 涨跌色条
 *   │ ▌ 微软            +7.65 +1.48%│        左上代码 / 右上价格
 *   └──────────────────────────────┘        左下中文名 / 右下涨跌
 *
 * 滚动：用 ST7789 自带的硬件垂直滚动（VSCRDEF/VSCRSADD）做**从下向上**的
 *       平滑循环滚动 —— 零 CPU、零 SPI 流量，面板自己移像素。
 *
 *       每滚完一行（ROW_H 像素）就重画一次窗口并归零。关键在时序：
 *       滚完时屏幕显示 L+1..L+5, L，重画后是 L+1..L+6 ——
 *       前 5 行像素完全相同，只有第 6 行变化，所以看不到闪烁。
 */
#include "ui.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

#include "font_ascii.h"

// 字库由 tools/gen_font.py 生成。未生成时用空表占位，保证工程仍可编译
// （此时所有汉字会显示为暗红框，便于发现字库缺失）。
#if __has_include("font_cn.h")
  #include "font_cn.h"
#else
  #warning "缺少 src/font_cn.h —— 运行 python tools/gen_font.py 生成中文点阵字库"
  #define CN_FONT_W 16
  #define CN_FONT_H 16
  typedef struct { uint32_t cp; uint8_t bmp[32]; } CnGlyph;
  static const CnGlyph kCnGlyphs[] = { { 0, { 0 } } };
  static const uint16_t kCnGlyphCount = 0;
#endif

// 本版本 Adafruit 库没有这两个滚动命令，自己补
#ifndef ST77XX_VSCRDEF
  #define ST77XX_VSCRDEF  0x33
#endif
#ifndef ST77XX_VSCRSADD
  #define ST77XX_VSCRSADD 0x37
#endif

// ============================ 屏幕对象 ============================
Adafruit_ST7789 tft = Adafruit_ST7789(TFT_CS, TFT_DC, TFT_MOSI, TFT_SCLK, TFT_RST);

// ============================ 背光 ============================
// core 2.x: ledcSetup(ch,..) + ledcAttachPin(pin,ch) + ledcWrite(ch,..)
// core 3.x: ledcAttach(pin,..) + ledcWrite(pin,..)
#define BLK_CH 0

void uiBacklightInit() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(TFT_BLK, 5000, 8);
#else
  ledcSetup(BLK_CH, 5000, 8);
  ledcAttachPin(TFT_BLK, BLK_CH);
#endif
}

void uiBacklight(uint8_t duty) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(TFT_BLK, duty);
#else
  ledcWrite(BLK_CH, duty);
#endif
}

// ============================ 色彩配置 ============================
// 这块面板必须 INVOFF：Adafruit 库的 ST7789 init 里硬编码发了 INVON（源码注释 "7: hack"），
// 导致白变黑、红变青。实测正确配置 = kCfgs[2] "3 RGB/INVOFF"。详见 README。
#ifndef ST77XX_MADCTL_BGR
  #define ST77XX_MADCTL_BGR 0x08   // 本版本库没定义，自己补
#endif

struct ColorCfg {
  bool bgr;      // MADCTL bit3: 1 = BGR 字节序
  bool invon;    // true = INVON
  const char *name;
};

static const ColorCfg kCfgs[] = {
  { false, true,  "1 RGB/INVON"   },
  { true,  true,  "2 BGR/INVON"   },
  { false, false, "3 RGB/INVOFF"  },   // <-- 本机实测正确
  { true,  false, "4 BGR/INVOFF"  },
};
static const uint8_t kCfgCount = sizeof(kCfgs) / sizeof(kCfgs[0]);

static uint8_t g_cfg = DEFAULT_CFG_INDEX;
static uint8_t g_rot = 0;

void uiSetColorCfg(uint8_t idx) {
  g_cfg = idx % kCfgCount;
  const ColorCfg &c = kCfgs[g_cfg];

  tft.setRotation(g_rot);   // 让库先算对内部宽高

  uint8_t madctl;
  switch (g_rot & 3) {
    case 0:  madctl = ST77XX_MADCTL_MX | ST77XX_MADCTL_MY; break;
    case 1:  madctl = ST77XX_MADCTL_MY | ST77XX_MADCTL_MV; break;
    case 2:  madctl = 0;                                   break;
    default: madctl = ST77XX_MADCTL_MX | ST77XX_MADCTL_MV; break;
  }
  if (c.bgr) madctl |= ST77XX_MADCTL_BGR;

  tft.sendCommand(ST77XX_MADCTL, &madctl, 1);
  tft.invertDisplay(c.invon);

  uiScrollInit();     // setRotation 会动 MADCTL，滚动设置要在它之后重建
  uiInvalidate();
}

uint8_t uiColorCfg() { return g_cfg; }

// ============================ 中文字库 ============================
// 字形：16x16，1-bit，行优先，每行 2 字节，MSB = 最左像素（与 GFX drawBitmap 一致）
static const CnGlyph *findGlyph(uint32_t cp) {
  // 表已按 cp 升序排列，二分查找
  int16_t lo = 0, hi = (int16_t)kCnGlyphCount - 1;
  while (lo <= hi) {
    int16_t mid = (int16_t)((lo + hi) >> 1);
    if (kCnGlyphs[mid].cp == cp) return &kCnGlyphs[mid];
    if (kCnGlyphs[mid].cp < cp) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}

uint32_t uiUtf8Next(const char *s, uint16_t *advance) {
  const uint8_t *p = (const uint8_t *)s;
  uint8_t c = p[0];
  if (c == 0) { *advance = 0; return 0; }
  if (c < 0x80) { *advance = 1; return c; }
  if ((c & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
    *advance = 2;
    return ((uint32_t)(c & 0x1F) << 6) | (p[1] & 0x3F);
  }
  if ((c & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
    *advance = 3;
    return ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
  }
  if ((c & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
      (p[3] & 0xC0) == 0x80) {
    *advance = 4;
    return ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
           ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
  }
  *advance = 1;   // 非法字节，跳过
  return c;
}

// bg 用于 ASCII 部分的背景填充（汉字走 drawBitmap，天然透明叠加）
void uiDrawCnTextBg(int16_t x, int16_t y, const char *utf8, uint16_t fg, uint16_t bg,
                    uint8_t maxChars) {
  uint8_t drawn = 0;
  while (utf8 && *utf8 && drawn < maxChars) {
    uint16_t adv = 0;
    uint32_t cp = uiUtf8Next(utf8, &adv);
    if (adv == 0) break;
    utf8 += adv;

    if (cp < 0x80) {                 // ASCII 也用点阵字体（8x16），与 16px 汉字同高、风格统一
      char tmp[2] = { (char)cp, 0 };
      uiDrawAscii(x, y, tmp, fg, false);
      x += ASCII_S_W;
    } else {
      const CnGlyph *g = findGlyph(cp);
      if (g) {
        tft.drawBitmap(x, y, g->bmp, CN_FONT_W, CN_FONT_H, fg);
      } else {
        // 缺字：画个暗红框，方便发现字库漏字
        tft.drawRect(x, y, CN_FONT_W - 1, CN_FONT_H - 1, tft.color565(90, 0, 0));
      }
      x += CN_FONT_W;
    }
    ++drawn;
  }
}

void uiDrawCnText(int16_t x, int16_t y, const char *utf8, uint16_t fg, uint8_t maxChars) {
  uiDrawCnTextBg(x, y, utf8, fg, COLOR_BG, maxChars);
}

// ============================ ASCII 点阵字体 ============================
// 用 tools/gen_font_ascii.py 生成的 Consolas 点阵（等宽）：
//   小号 8x16  —— 代码、涨跌、顶/底栏
//   大号 12x24 —— 价格（视觉重心）
// 不用 GFX 内置字体：内置 5x7 放大到 size2/3 后锯齿很重，数字也不等宽。
static const uint8_t *findAscii(uint8_t ch, bool large) {
  if (large) {
    for (uint8_t i = 0; i < kAsciiLCount; ++i)
      if ((uint8_t)kAsciiL[i].ch == ch) return kAsciiL[i].bmp;
  } else {
    for (uint8_t i = 0; i < kAsciiSCount; ++i)
      if ((uint8_t)kAsciiS[i].ch == ch) return kAsciiS[i].bmp;
  }
  return nullptr;
}

int16_t uiAsciiWidth(const char *s, bool large) {
  return (int16_t)(strlen(s) * (large ? ASCII_L_W : ASCII_S_W));
}

// 点阵是 1-bit 透明位图，背景由调用者先铺好
void uiDrawAscii(int16_t x, int16_t y, const char *s, uint16_t fg, bool large) {
  const int16_t w = large ? ASCII_L_W : ASCII_S_W;
  const int16_t h = large ? ASCII_L_H : ASCII_S_H;
  for (const char *p = s; *p; ++p) {
    uint8_t ch = (uint8_t)toupper((unsigned char)*p);
    const uint8_t *bmp = findAscii(ch, large);
    if (bmp) tft.drawBitmap(x, y, bmp, w, h, fg);
    x += w;
  }
}

// ============================ 真·上下半翻转（split-flap）============================
// 画点阵字的**指定行区间** [r0, r1)，其余不动。
// 为什么得手写：GFX 的 drawBitmap 不支持按行裁剪，而“半字符翻转”必须能
// 只画上半或下半。这里用 setAddrWindow + pushColor 手动逐像素写。
static void drawGlyphRows(int16_t x, int16_t y, const uint8_t *bmp, int16_t w, int16_t h,
                          int16_t r0, int16_t r1, uint16_t fg, uint16_t bg) {
  if (r0 < 0) r0 = 0;
  if (r1 > h) r1 = h;
  int16_t n = (int16_t)(r1 - r0);
  if (n <= 0) return;

  const int16_t bpr = (int16_t)((w + 7) / 8);
  tft.startWrite();
  tft.setAddrWindow(x, (int16_t)(y + r0), w, n);
  for (int16_t r = r0; r < r1; ++r) {
    const uint8_t *row = &bmp[r * bpr];
    for (int16_t c = 0; c < w; ++c) {
      bool on = (row[c / 8] >> (7 - (c % 8))) & 1;
      tft.pushColor(on ? fg : bg);
    }
  }
  tft.endWrite();
}

// split-flap：字符位绕中轴翻转。
//   阶段 1：旧字符上半从顶部向下“收”到中轴（只保留靠轴的那些行）
//   阶段 2：新字符上半从中轴向上“长”出来
//   下半在中轴处直接换成新字符（真实翻页钟的下半也是静态的）
static void flipGlyphSplit(int16_t x, int16_t y, const uint8_t *oldB, const uint8_t *newB,
                           int16_t w, int16_t h, uint16_t fg, uint16_t bg,
                           uint8_t steps, uint16_t stepMs) {
  if (steps == 0) steps = 1;
  const int16_t half = (int16_t)(h / 2);

  // 阶段 1：旧上半收缩到中轴
  for (int16_t s = 0; s <= steps; ++s) {
    int16_t keep = (int16_t)(half * (steps - s) / steps);   // 满 -> 0
    tft.fillRect(x, y, w, half, bg);
    if (keep > 0) drawGlyphRows(x, y, oldB, w, h, (int16_t)(half - keep), half, fg, bg);
    delay(stepMs);
  }

  // 中轴处把下半换成新字符
  tft.fillRect(x, (int16_t)(y + half), w, (int16_t)(h - half), bg);
  drawGlyphRows(x, y, newB, w, h, half, h, fg, bg);

  // 阶段 2：新上半从中轴展开
  for (int16_t s = 0; s <= steps; ++s) {
    int16_t keep = (int16_t)(half * s / steps);             // 0 -> 满
    tft.fillRect(x, y, w, half, bg);
    if (keep > 0) drawGlyphRows(x, y, newB, w, h, (int16_t)(half - keep), half, fg, bg);
    delay(stepMs);
  }
}

// ============================ 状态 ============================
static bool    g_wifi = false;
static char    g_status[24] = "启动中";
// 底栏左右两块的"上次画了什么"，用来做按需重画。
// 为什么需要：底栏每秒要更新"update Ns ago"，若每次整块清底+重画，
// 清底和写字是两次 SPI 写入，在动画/大量写入时会看到底栏跳动。
static char    g_barLeft[28]  = "\x01";   // 保留（新底栏用 g_barNum/g_barMode）
static char    g_barRight[24] = "\x01";
static char    g_barNum[12]   = "\x01";   // 左下动态秒数区上次画的内容
static uint8_t g_barMode      = 0xFF;      // 0 = no data, 1 = update...ago
static const int16_t midX     = 150;       // 底栏左右分界

struct RowCache {
  char  sym[10];
  float last;
  float chg;
  float pct;
  bool  valid;
};

static RowCache g_rc[ROWS_PER_PAGE];
static bool     g_invalidate = true;

static void drawTopBar();     // 定义在后面，uiSetWifi 里要用
static void drawBottomBar();
static void drawCard(uint8_t slot, uint8_t hidx);
static void drawCardUpward(uint8_t slot, uint8_t hidx);   // uiTicker 里用（定义在后面）
static void drawCardBand(uint8_t slot, uint8_t hidx, int16_t y0, int16_t h);
static void drawCardText(uint8_t slot, uint8_t hidx);
static void rememberRow(uint8_t slot, uint8_t hidx);
static void resetWindow();

static uint16_t colorFor(float v) {
  if (isnan(v)) return COLOR_FLAT;
  if (v > 0) return COLOR_UP;
  if (v < 0) return COLOR_DOWN;
  return COLOR_FLAT;
}

// ============================ 向上滚动（中间容器）============================
// 行区（y=24..300）整体向上滚动，顶栏/底栏固定不动。
// 用 ST7789 硬件垂直滚动（VSCRDEF + VSCRSADD）—— 面板自己移像素，零 CPU/SPI。
//
// 内容推进的关键（第一版卡顿就卡在这里）：
//   • 偏移 o 持续增长 0→276 后才归零；o=276 与 o=0 在屏幕上完全等价，所以归零无跳变
//   • 每跨过一条行边界（46px）只重画 **1 个槽**（约 10ms），而不是重画整屏（约 100ms）
//   • 映射关系：屏幕位置 k 显示的槽 = (k + floor(o/46)) mod 6
//     所以 o 每增加 46，窗口就前进一行，按顺序把下一个持仓填进槽即可
#define SCROLL_ENABLE_DEFAULT 0   // 默认关！（开启后设备会掉 USB，待查；先用串口 n 手动开做对比）

static const int16_t VSA_H = ROWS_PER_PAGE * ROW_H;   // 滚动区高度 = 276

static uint8_t  g_slotHold[ROWS_PER_PAGE];   // 每行承载哪个持仓（0xFF = 空行）
static uint8_t  g_nextHold = 0;              // 下一个要填进底部的持仓
static uint8_t  g_fillSlot = 0;              // 下一个要填的槽
static uint8_t  g_nextBound = 1;             // 下一个行边界（以“第几行”计）
static int16_t  g_vscroll  = 0;              // 当前硬件滚动偏移（0..VSA_H）
static uint32_t g_stepAt   = 0;
static bool     g_scrollOn = SCROLL_ENABLE_DEFAULT;
static bool     g_flipOn   = FLIP_ENABLE_DEFAULT;   // 关滚动时数值变化用逐位翻动
static uint8_t  g_invert   = SCROLL_INVERT;
static bool     g_pendingRefresh = false;

static void resetWindow() {
  for (uint8_t m = 0; m < ROWS_PER_PAGE; ++m) {
    g_slotHold[m] = (m < kHoldingCount) ? m : 0xFF;
  }
  g_fillSlot  = 0;
  g_nextHold  = (uint8_t)(ROWS_PER_PAGE % (kHoldingCount ? kHoldingCount : 1));
  g_nextBound = 1;
  g_vscroll   = 0;
}

static void vscrollWrite(int16_t off) {
  int16_t v = g_invert ? (int16_t)((VSA_H - off) % VSA_H) : off;
  uint8_t p[2] = { (uint8_t)(v >> 8), (uint8_t)(v & 0xFF) };
  tft.sendCommand(ST77XX_VSCRSADD, p, 2);
}

void uiScrollInit() {
  resetWindow();
  if (!g_scrollOn) return;            // 关闭时不碰滚动寄存器（对比实验要干净）
  uint8_t p[6] = {
    (uint8_t)(ROW_TOP >> 8), (uint8_t)(ROW_TOP & 0xFF),   // TFA：顶栏不滚动
    (uint8_t)(VSA_H >> 8),   (uint8_t)(VSA_H & 0xFF),     // VSA：滚动区 = 行区
    (uint8_t)((TFT_H - ROW_TOP - VSA_H) >> 8),            // BFA：底栏不滚动
    (uint8_t)((TFT_H - ROW_TOP - VSA_H) & 0xFF),
  };
  tft.sendCommand(ST77XX_VSCRDEF, p, 6);
  vscrollWrite(0);
}

void uiScrollEnable(bool on) {
  g_scrollOn = on;
  g_flipOn   = on;
  if (on) {
    uiScrollInit();                   // 重新配置滚动区
    g_stepAt = millis();
  } else {
    g_vscroll = 0;
    // 撤销滚动区：全部当成固定区（VSA=0 会非法，所以用 TFA=0/VSA=全屏/BFA=0 的等价写法）
    uint8_t p[6] = { 0, 0, (uint8_t)(TFT_H >> 8), (uint8_t)(TFT_H & 0xFF), 0, 0 };
    tft.sendCommand(ST77XX_VSCRDEF, p, 6);
    vscrollWrite(0);
  }
}

bool uiScrollEnabled() { return g_scrollOn; }

// 切滚动方向（MADCTL 用了 MX|MY，硬件滚动方向可能相反）
bool uiScrollFlipDir() {
  g_invert = g_invert ? 0 : 1;
  vscrollWrite(g_vscroll);
  return g_invert != 0;
}
bool     uiScrollInvert()   { return g_invert != 0; }
uint8_t  uiScrollBase()     { return g_slotHold[0]; }
uint8_t  uiSlotAt(uint8_t s){ return g_slotHold[s % ROWS_PER_PAGE]; }
int16_t  uiScrollOffset()   { return g_vscroll; }
bool     uiScrollPhaseActive() { return g_scrollOn; }

static uint8_t slotHolding(uint8_t slot) { return g_slotHold[slot % ROWS_PER_PAGE]; }

// 手动前进一行（同时暂停自动滚动）
void uiScrollAdvance() {
  g_scrollOn = false;
  g_vscroll  = 0;
  vscrollWrite(0);
  g_slotHold[g_fillSlot] = g_nextHold;
  drawCard(g_fillSlot, g_nextHold);
  rememberRow(g_fillSlot, g_nextHold);
  g_fillSlot = (uint8_t)((g_fillSlot + 1) % ROWS_PER_PAGE);
  g_nextHold = (uint8_t)((g_nextHold + 1) % kHoldingCount);
}

void uiTicker() {
  if (kHoldingCount == 0) return;

  // 持仓不够一屏、或关掉了滚动：只处理挂起的刷新
  if (!g_scrollOn || kHoldingCount <= ROWS_PER_PAGE) {
    if (g_pendingRefresh) { g_pendingRefresh = false; uiDrawRows(); }
    return;
  }

  uint32_t now = millis();
  if (now - g_stepAt < SCROLL_STEP_MS) return;
  g_stepAt = now;

  g_vscroll += SCROLL_STEP_PX;

  // 跨过一条行边界 -> 重画“即将从底部进入”的那 1 个槽（约 10ms）
  if (g_nextBound <= ROWS_PER_PAGE && g_vscroll >= (int16_t)g_nextBound * ROW_H) {
    uint8_t slot = g_fillSlot;
    uint8_t old  = g_slotHold[slot];
    g_slotHold[slot] = g_nextHold;
    if (old != g_nextHold) {         // 内容真的变了才重画（省钱省时）
      drawCardUpward(slot, g_nextHold);   // 从下往上铺，方向与滚动一致
      rememberRow(slot, g_nextHold);
    }
    g_fillSlot = (uint8_t)((g_fillSlot + 1) % ROWS_PER_PAGE);
    g_nextHold = (uint8_t)((g_nextHold + 1) % kHoldingCount);
    g_nextBound++;
    g_pendingRefresh = false;        // 顺手把挂起的数据刷新也消化掉
  }

  // 一个完整周期后归零：o=VSA_H 与 o=0 视觉完全等价，无跳变
  if (g_vscroll >= VSA_H) {
    g_vscroll   = 0;
    g_nextBound = 1;
  }
  vscrollWrite(g_vscroll);
}

// ============================ 页码（兼容旧接口）============================
uint8_t uiPageCount() {
  uint8_t n = (kHoldingCount + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE;
  return n ? n : 1;
}

uint8_t uiPage() {
  uint8_t first = g_slotHold[0];
  if (first == 0xFF) return 1;
  return (uint8_t)(first / ROWS_PER_PAGE + 1);
}

void uiSetPage(uint8_t page) {
  (void)page;
  resetWindow();          // 回到“从第 0 个持仓开始”的窗口
  uiDrawFrame();
  uiDrawRows();
}

void uiInvalidate() {
  g_invalidate = true;
  g_barLeft[0]  = '\x01';   // 强制底栏下次重画
  g_barRight[0] = '\x01';
  g_barNum[0]   = '\x01';
  g_barMode     = 0xFF;
  for (uint8_t i = 0; i < ROWS_PER_PAGE; ++i) g_rc[i].sym[0] = '\0';
}

void uiSetWifi(bool connected) {
  if (g_wifi == connected) return;
  g_wifi = connected;
  drawTopBar();
}

void uiSetStatus(const char *msg) {
  strncpy(g_status, msg, sizeof(g_status) - 1);
  g_status[sizeof(g_status) - 1] = '\0';
}

// ============================ 顶栏 / 底栏 ============================
static void drawTopBar() {
  tft.fillRect(0, 0, TFT_W, TOP_BAR_H, COLOR_TOPBAR);

  uiDrawCnTextBg(8, 4, "持仓看板", COLOR_TOPTXT, COLOR_TOPBAR, 4);

  // 右侧：WiFi 状态点 + 页码
  char buf[10];
  snprintf(buf, sizeof(buf), "%u/%u", (unsigned)uiPage(), (unsigned)uiPageCount());
  int16_t w = uiAsciiWidth(buf, false);

  uiDrawAscii((int16_t)(TFT_W - 8 - w), 4, buf, COLOR_TOPTXT, false);

  tft.fillCircle((int16_t)(TFT_W - 14 - w), 12, 3,
                 g_wifi ? tft.color565(0x7F, 0xD0, 0x86) : tft.color565(0xE8, 0x84, 0x7A));

  // 顶栏下沿一条分隔线
  tft.drawFastHLine(0, TOP_BAR_H - 1, TFT_W, COLOR_ACCENT);
}

static void drawBottomBar() {
  // 起点用「行区结束的位置」，否则 6*46+24 = 300 与 320-18 = 302 之间
  // 会留下 2 像素永远没画的死角（每次都残留上一次的内容）。
  const int16_t barTop = ROW_TOP + ROWS_PER_PAGE * ROW_H;
  const int16_t barH   = TFT_H - barTop;

  uint32_t ok = marketLastOkMs();
  char num[12] = "";
  if (ok) {
    uint32_t sec = (millis() - ok) / 1000;
    if (sec < 60) snprintf(num, sizeof(num), "%lus", (unsigned long)sec);
    else          snprintf(num, sizeof(num), "%lum", (unsigned long)(sec / 60));
  }

  // 布局： "update " + [动态秒数] + " ago"
  // 只有中间那一段会在读秒时重画，前后两段只在首次或模式切换时写一次。
  const int16_t xPre = 8;      // "UPDATE" = 6 字符 * 8 = 48px
  const int16_t xNum = 64;     // 动态区起点
  const int16_t numW  = 44;    // 动态区宽度（"59S" 只需 24px，留足）
  const int16_t xSuf = 112;    // "AGO"

  uint8_t mode = ok ? 1 : 0;   // 1 = 有数据（update ... ago），0 = 无数据

  if (mode != g_barMode) {
    g_barMode = mode;
    g_barNum[0] = '\x01';      // 强制下面重画数字区
    tft.fillRect(0, barTop, midX, barH, COLOR_BG);
    if (mode == 1) {
      uiDrawAscii(xPre, (int16_t)(barTop + 2), "UPDATE", COLOR_DIM, false);
      uiDrawAscii(xSuf, (int16_t)(barTop + 2), "AGO", COLOR_DIM, false);
    } else {
      uiDrawAscii(xPre, (int16_t)(barTop + 2), "NO DATA YET", COLOR_DIM, false);
    }
  }

  // 只有这个动态区会每秒动一下，很短（约 18px 宽），不会影响翻牌动画
  if (mode == 1 && strcmp(num, g_barNum) != 0) {
    strncpy(g_barNum, num, sizeof(g_barNum) - 1);
    g_barNum[sizeof(g_barNum) - 1] = '\0';
    tft.fillRect(xNum, barTop, numW, barH, COLOR_BG);
    uiDrawAscii(xNum, (int16_t)(barTop + 2), num, COLOR_ACCENT, false);
  }

  // ---- 右侧：状态（同样只在变化时重画）----
  if (strcmp(g_status, g_barRight) != 0) {
    strncpy(g_barRight, g_status, sizeof(g_barRight) - 1);
    g_barRight[sizeof(g_barRight) - 1] = '\0';

    tft.fillRect(midX, barTop, TFT_W - midX, barH, COLOR_BG);

    const char *s = g_status;
    bool bad = (strcmp(s, "OK") != 0);
    uint16_t fg = bad ? tft.color565(255, 110, 110) : tft.color565(70, 220, 110);
    uint8_t nch = (uint8_t)strlen(s);
    if (nch > 8) nch = 8;
    int16_t x = TFT_W - 8 - (int16_t)nch * CN_FONT_W;
    uiDrawCnTextBg(x < midX ? midX : x, barTop + 2, s, fg, COLOR_BG, 8);
  }
}

void uiDrawFrame() {
  drawTopBar();
  drawBottomBar();
}

// ============================ 卡片 ============================
// 只画“底色部分”（背景 + 卡片底 + 左侧色条），支持垂直范围 [y0, y0+h)。
// 翻牌动画就是逐条调用这个函数，每步只动一小条。
static void drawCardBand(uint8_t slot, uint8_t hidx, int16_t y0, int16_t h) {
  // 整行宽先铺背景
  tft.fillRect(0, y0, TFT_W, h, COLOR_BG);
  if (hidx == 0xFF || kHoldingCount == 0 || h <= 0) return;

  const int16_t ry  = ROW_TOP + slot * ROW_H;
  const int16_t cx  = CARD_MARGIN_X;
  const int16_t cw  = TFT_W - 2 * CARD_MARGIN_X;
  const int16_t cy  = ry + CARD_MARGIN_Y;
  const int16_t chh = ROW_H - 2 * CARD_MARGIN_Y;

  // 卡片底：只画与本条重叠的部分
  int16_t a = (y0 > cy) ? y0 : cy;
  int16_t b = (int16_t)(y0 + h);
  if (b > cy + chh) b = (int16_t)(cy + chh);
  if (b > a) tft.fillRect(cx, a, cw, (int16_t)(b - a), COLOR_CARD);

  // 左侧涨跌色条
  const Quote &q = marketQuote(hidx);
  uint16_t accent = colorFor((q.valid && !isnan(q.pct)) ? q.pct : NAN);
  int16_t a2 = (y0 > cy + 4) ? y0 : (int16_t)(cy + 4);
  int16_t b2 = (int16_t)(y0 + h);
  if (b2 > cy + chh - 4) b2 = (int16_t)(cy + chh - 4);
  if (b2 > a2) tft.fillRect(cx + 1, a2, 4, (int16_t)(b2 - a2), accent);
}

// 只画“文字部分”（代码 / 价格 / 中文名 / 涨跌）
static void drawCardText(uint8_t slot, uint8_t hidx) {
  if (hidx == 0xFF || kHoldingCount == 0) return;

  const Holding &h = kHoldings[hidx];
  const Quote   &q = marketQuote(hidx);

  const int16_t ry = ROW_TOP + slot * ROW_H;
  const int16_t cx = CARD_MARGIN_X;
  const int16_t cw = TFT_W - 2 * CARD_MARGIN_X;
  const int16_t cy = ry + CARD_MARGIN_Y;

  const int16_t xL = cx + 13;              // 左列起点
  const int16_t xR = cx + cw - 8;          // 右列终点（右对齐基准）

  // ---- 代码（小号 8x16，左上）----
  uiDrawAscii(xL, (int16_t)(cy + 4), h.sym, COLOR_TEXT, false);

  // ---- 价格（大号 12x24，右上；视觉重心）----
  char buf[20];
  if (q.valid && !isnan(q.last)) snprintf(buf, sizeof(buf), "%.2f", q.last);
  else                           snprintf(buf, sizeof(buf), "--.--");
  uiDrawAscii((int16_t)(xR - uiAsciiWidth(buf, true)), (int16_t)(cy + 2), buf,
              q.valid ? COLOR_TEXT : COLOR_DIM, true);

  // ---- 中文名（16x16 点阵，左下）----
  uiDrawCnTextBg(xL, (int16_t)(cy + 24), h.name, COLOR_DIM, COLOR_CARD, CARD_NAME_MAX);
  // ---- 涨跌额 + 涨跌幅（小号，右下）----
  bool hasPct = q.valid && !isnan(q.pct);
  if (hasPct) snprintf(buf, sizeof(buf), "%+.2f %+.2f%%", q.chg, q.pct);
  else        snprintf(buf, sizeof(buf), "--");
  uiDrawAscii((int16_t)(xR - uiAsciiWidth(buf, false)), (int16_t)(cy + 27), buf,
              colorFor(hasPct ? q.pct : NAN), false);
}

// 逐位翻动：**只翻内容不同的字符位**（这就是老式翻牌器/翻页钟的行为）。
// 从右往左逐位比较（个位先变最符合直觉），没变的位一个字节都不写。
// xRight/y：右对齐基准点；charW/charH：单个字符的像素尺寸；textSize：GFX 字号。
// 逐字符翻动：**只翻内容不同的字符位**（老式翻牌器的行为）。
// 动画：字符从中间向上下两头“合拢”消失，再写上新字符 —— 比单向刷更像翻牌片。
// 返回实际翻动的位数（受 maxDigits 限制，超预算的直接覆盖写）。
static uint8_t flipAsciiRight(const char *oldS, const char *newS, int16_t xRight, int16_t y,
                             uint16_t fg, uint16_t bg, bool large, uint8_t maxDigits) {
  const int16_t cw  = large ? ASCII_L_W : ASCII_S_W;
  const int16_t chh = large ? ASCII_L_H : ASCII_S_H;
  uint8_t ol = (uint8_t)strlen(oldS);
  uint8_t nl = (uint8_t)strlen(newS);
  uint8_t maxLen = (ol > nl) ? ol : nl;
  uint8_t flipped = 0;
  char tmp[2] = { 0, 0 };

  const int16_t half  = (int16_t)(chh / 2);
  const int16_t bands = FLIP_CHAR_BANDS;
  const int16_t bandH = (int16_t)((half + bands - 1) / bands);

  for (uint8_t i = 0; i < maxLen; ++i) {
    char oc = (i < ol) ? oldS[ol - 1 - i] : ' ';
    char nc = (i < nl) ? newS[nl - 1 - i] : ' ';
    if (toupper((unsigned char)oc) == toupper((unsigned char)nc)) continue;

    int16_t x = (int16_t)(xRight - (int16_t)(i + 1) * cw);
    tmp[0] = nc;

    if (flipped < maxDigits) {
      ++flipped;
      // 价格（大号）：用真·上下半翻转，最像物理翻牌片
      if (large) {
        const uint8_t *ob = findAscii((uint8_t)toupper((unsigned char)oc), true);
        const uint8_t *nb = findAscii((uint8_t)toupper((unsigned char)nc), true);
        if (ob && nb) {
          flipGlyphSplit(x, y, ob, nb, cw, chh, fg, bg, FLIP_SPLIT_STEPS,
                         (uint16_t)(FLIP_CHAR_MS / 2 + 4));
          continue;                 // 已经画好了
        }
      }
      // 小号（涨跌）：从中间合拢（简单、便宜）
      for (int16_t s = 0; s < bands; ++s) {
        int16_t a = (int16_t)(y + half - (s + 1) * bandH);
        if (a < y) a = y;
        int16_t ha = (int16_t)(y + half - a);
        if (ha > 0) tft.fillRect(x, a, cw, ha, bg);

        int16_t b  = (int16_t)(y + half + s * bandH);
        int16_t hb = bandH;
        if (b + hb > y + chh) hb = (int16_t)(y + chh - b);
        if (hb > 0) tft.fillRect(x, b, cw, hb, bg);

        delay(FLIP_CHAR_MS);
      }
    }
    // 兜底清底 + 写新字符
    tft.fillRect(x, y, cw, chh, bg);
    uiDrawAscii(x, y, tmp, fg, large);
  }
  return flipped;
}

// 数据刷新时的“翻牌式”更新。返回本次用掉的翻动位数（供上层做总预算控制）。
static uint8_t updateCardValues(uint8_t slot, uint8_t hidx, uint8_t budget) {
  if (hidx == 0xFF || kHoldingCount == 0 || budget == 0) return 0;

  const Quote &q = marketQuote(hidx);
  RowCache   &c = g_rc[slot];

  const int16_t cy = ROW_TOP + slot * ROW_H + CARD_MARGIN_Y;
  const int16_t xR = CARD_MARGIN_X + (TFT_W - 2 * CARD_MARGIN_X) - 8;
  uint8_t used = 0;

  // ---- 价格（大号 12x24）----
  char ob[16], nb[16];
  if (c.valid && !isnan(c.last)) snprintf(ob, sizeof(ob), "%.2f", c.last);
  else                           snprintf(ob, sizeof(ob), "--.--");
  if (q.valid && !isnan(q.last)) snprintf(nb, sizeof(nb), "%.2f", q.last);
  else                           snprintf(nb, sizeof(nb), "--.--");
  if (strcmp(ob, nb) != 0) {
    used += flipAsciiRight(ob, nb, xR, (int16_t)(cy + 2),
                           q.valid ? COLOR_TEXT : COLOR_DIM, COLOR_CARD, true,
                           (uint8_t)(budget - used));
  }

  // ---- 涨跌额 + 涨跌幅（小号 8x16）----
  char oc[28], nc[28];
  if (c.valid && !isnan(c.pct) && !isnan(c.chg))
    snprintf(oc, sizeof(oc), "%+.2f %+.2f%%", c.chg, c.pct);
  else
    snprintf(oc, sizeof(oc), "--");
  if (q.valid && !isnan(q.pct) && !isnan(q.chg))
    snprintf(nc, sizeof(nc), "%+.2f %+.2f%%", q.chg, q.pct);
  else
    snprintf(nc, sizeof(nc), "--");
  if (strcmp(oc, nc) != 0 && used < budget) {
    uint16_t fg = colorFor((q.valid && !isnan(q.pct)) ? q.pct : NAN);
    used += flipAsciiRight(oc, nc, xR, (int16_t)(cy + 26), fg, COLOR_CARD, false,
                           (uint8_t)(budget - used));
  }

  // 左侧色条跟随涨跌色（只在颜色真变时重画那一条）
  uint16_t oldAccent = colorFor((c.valid && !isnan(c.pct)) ? c.pct : NAN);
  uint16_t newAccent = colorFor((q.valid && !isnan(q.pct)) ? q.pct : NAN);
  if (oldAccent != newAccent) {
    const int16_t cx  = CARD_MARGIN_X;
    const int16_t chh = ROW_H - 2 * CARD_MARGIN_Y;
    tft.fillRect(cx + 1, (int16_t)(cy + 4), 4, (int16_t)(chh - 8), newAccent);
  }
  return used;
}

// 按滚动方向（从下往上）铺一行：新内容从底部逐条“长出来”。
//
// 为什么需要：滚动换行时那一行的内容全变了，必须重画；而 drawCard 是
// fillRect/drawBitmap 从上往下写的，撑到屏幕上就是“单行的行情从上往下扫一遍”。
// 这里改成从底部条开始往上铺，方向与向上滚动一致，观感就变成
// “内容从屏幕底部长出来”，没有突兀的刷新感。
static void drawCardUpward(uint8_t slot, uint8_t hidx) {
  const int16_t ry   = ROW_TOP + slot * ROW_H;
  const int16_t band = 8;                    // 每条约 8px（46px 分 6 条）
  const int16_t slots = (int16_t)((ROW_H + band - 1) / band);

  for (int16_t s = slots - 1; s >= 0; --s) { // 从最下面那条开始往上
    int16_t y0 = (int16_t)(ry + s * band);
    int16_t h  = band;
    if (y0 + h > ry + ROW_H) h = (int16_t)(ry + ROW_H - y0);
    if (h > 0) drawCardBand(slot, hidx, y0, h);
    delay(2);                                // 很小的间隔，让方向看得出来
  }
  drawCardText(slot, hidx);                  // 文字一次画完（面积小，看不出扫描）
}

static void drawCard(uint8_t slot, uint8_t hidx) {
  const int16_t ry = ROW_TOP + slot * ROW_H;
  drawCardBand(slot, hidx, ry, ROW_H);
  // 浅色主题下白卡片需要一圈淡描边才有层次
  if (hidx != 0xFF && kHoldingCount) {
    tft.drawRoundRect(CARD_MARGIN_X, (int16_t)(ry + CARD_MARGIN_Y),
                      (int16_t)(TFT_W - 2 * CARD_MARGIN_X),
                      (int16_t)(ROW_H - 2 * CARD_MARGIN_Y), 4, COLOR_CARD_LN);
  }
  drawCardText(slot, hidx);
}

static void rememberRow(uint8_t slot, uint8_t hidx) {
  RowCache &c = g_rc[slot];
  if (hidx == 0xFF || kHoldingCount == 0) {
    c.sym[0] = '\0';
    c.last = c.chg = c.pct = NAN;
    c.valid = false;
    return;
  }
  const Quote &q = marketQuote(hidx);
  strncpy(c.sym, kHoldings[hidx].sym, sizeof(c.sym) - 1);
  c.sym[sizeof(c.sym) - 1] = '\0';
  c.last  = q.valid ? q.last : NAN;
  c.chg   = q.valid ? q.chg  : NAN;
  c.pct   = q.valid ? q.pct  : NAN;
  c.valid = q.valid;
}

void uiDrawRows() {
  for (uint8_t slot = 0; slot < ROWS_PER_PAGE; ++slot) {
    if (kHoldingCount == 0) break;
    uint8_t hidx = slotHolding(slot);
    drawCard(slot, hidx);
    rememberRow(slot, hidx);
  }
  g_invalidate = false;
  drawBottomBar();
}

void uiDrawPage() { uiDrawRows(); }

// 只覆盖内容不同的字符位，**无动画、无延时**。
// 相比整行重画（228x44 ≈ 25KB），这里只动 1~3 个字符位（每个 12x24 或 8x16）≈ 1KB，
// 面积小到基本看不出“闪”—— 这是“纯滚动 + 数据实时”的最优解。
static void coverDiffRight(const char *oldS, const char *newS, int16_t xRight, int16_t y,
                           uint16_t fg, uint16_t bg, bool large) {
  const int16_t cw  = large ? ASCII_L_W : ASCII_S_W;
  const int16_t chh = large ? ASCII_L_H : ASCII_S_H;
  uint8_t ol = (uint8_t)strlen(oldS);
  uint8_t nl = (uint8_t)strlen(newS);
  uint8_t maxLen = (ol > nl) ? ol : nl;
  char tmp[2] = { 0, 0 };

  for (uint8_t i = 0; i < maxLen; ++i) {
    char oc = (i < ol) ? oldS[ol - 1 - i] : ' ';
    char nc = (i < nl) ? newS[nl - 1 - i] : ' ';
    if (toupper((unsigned char)oc) == toupper((unsigned char)nc)) continue;

    int16_t x = (int16_t)(xRight - (int16_t)(i + 1) * cw);
    tft.fillRect(x, y, cw, chh, bg);
    tmp[0] = nc;
    uiDrawAscii(x, y, tmp, fg, large);
  }
}

// 数据变化的直接更新（无动画版）
static void updateCardValuesDirect(uint8_t slot, uint8_t hidx) {
  if (hidx == 0xFF || kHoldingCount == 0) return;

  const Quote &q = marketQuote(hidx);
  RowCache   &c = g_rc[slot];

  const int16_t cy = ROW_TOP + slot * ROW_H + CARD_MARGIN_Y;
  const int16_t xR = CARD_MARGIN_X + (TFT_W - 2 * CARD_MARGIN_X) - 8;

  // ---- 价格（大号 12x24）----
  char ob[16], nb[16];
  if (c.valid && !isnan(c.last)) snprintf(ob, sizeof(ob), "%.2f", c.last);
  else                           snprintf(ob, sizeof(ob), "--.--");
  if (q.valid && !isnan(q.last)) snprintf(nb, sizeof(nb), "%.2f", q.last);
  else                           snprintf(nb, sizeof(nb), "--.--");
  if (strcmp(ob, nb) != 0) {
    coverDiffRight(ob, nb, xR, (int16_t)(cy + 2),
                   q.valid ? COLOR_TEXT : COLOR_DIM, COLOR_CARD, true);
  }

  // ---- 涨跌额 + 涨跌幅（小号 8x16）----
  char oc[28], nc[28];
  if (c.valid && !isnan(c.pct) && !isnan(c.chg))
    snprintf(oc, sizeof(oc), "%+.2f %+.2f%%", c.chg, c.pct);
  else
    snprintf(oc, sizeof(oc), "--");
  if (q.valid && !isnan(q.pct) && !isnan(q.chg))
    snprintf(nc, sizeof(nc), "%+.2f %+.2f%%", q.chg, q.pct);
  else
    snprintf(nc, sizeof(nc), "--");
  if (strcmp(oc, nc) != 0) {
    uint16_t fg = colorFor((q.valid && !isnan(q.pct)) ? q.pct : NAN);
    coverDiffRight(oc, nc, xR, (int16_t)(cy + 26), fg, COLOR_CARD, false);
  }

  // ---- 左侧色条（只在涨跌颜色真变时重画那一条）----
  uint16_t oldAccent = colorFor((c.valid && !isnan(c.pct)) ? c.pct : NAN);
  uint16_t newAccent = colorFor((q.valid && !isnan(q.pct)) ? q.pct : NAN);
  if (oldAccent != newAccent) {
    const int16_t cx  = CARD_MARGIN_X;
    const int16_t chh = ROW_H - 2 * CARD_MARGIN_Y;
    tft.fillRect(cx + 1, (int16_t)(cy + 4), 4, (int16_t)(chh - 8), newAccent);
  }
}

void uiRefreshPage() {
  // 注意：**硬件滚动只影响显示、不影响 GRAM 写入地址**，
  // 所以画到槽自身的 GRAM 位置永远是对的（显示位置由滚动决定），
  // 滚动中也能安全地整行重画 —— 不需要暂停或等行边界。
  //
  // 这里刻意用“瞬时整行重画”而不是逐位翻动：
  // 要的是纯滚动效果，数值变化直接刷新，不带任何翻牌动画。
  for (uint8_t slot = 0; slot < ROWS_PER_PAGE; ++slot) {
    if (kHoldingCount == 0) break;
    uint8_t hidx = slotHolding(slot);

    if (hidx == 0xFF) {
      if (g_invalidate || g_rc[slot].sym[0]) {
        drawCard(slot, 0xFF);
        rememberRow(slot, 0xFF);
      }
      continue;
    }

    const Quote &q = marketQuote(hidx);
    RowCache &c = g_rc[slot];

    bool dirty = g_invalidate
              || strcmp(c.sym, kHoldings[hidx].sym) != 0
              || c.valid != q.valid
              || (q.valid && !isnan(q.last) && fabsf(c.last - q.last) > 0.0005f)
              || (q.valid && !isnan(q.chg)  && fabsf(c.chg  - q.chg)  > 0.0005f)
              || (q.valid && !isnan(q.pct)  && fabsf(c.pct  - q.pct)  > 0.0005f);
    if (!dirty) continue;

    // 行内容整体变了（首次绘制 / 换了持仓）-> 整行重画
    // 只是数值变了 -> **只覆盖变化的那几个字符位**（无动画，面积最小）
    if (g_invalidate || strcmp(c.sym, kHoldings[hidx].sym) != 0) {
      drawCard(slot, hidx);
    } else {
      updateCardValuesDirect(slot, hidx);
    }
    rememberRow(slot, hidx);
  }
  g_invalidate = false;
  drawBottomBar();
}

// ============================ 启动 ============================
void uiSplash(const char *title, const char *sub) {
  tft.fillScreen(COLOR_BG);
  uiDrawCnText(8, 100, title, ST77XX_WHITE, 10);
  tft.setTextSize(1);
  tft.setTextColor(COLOR_DIM, COLOR_BG);
  tft.setCursor(8, 130);
  tft.print(sub ? sub : "");
}

void uiBegin() {
  uiBacklightInit();
  // 初始化期间先关背光：
  // ST7789 的 GRAM 不随 ESP32 重启而清零（3.3V 只跌落一下），
  // 背光若先亮，用户会先看到上一次画面的残留 —— 看起来就是“花屏”。
  uiBacklight(0);

  tft.init(TFT_W, TFT_H);
  tft.setSPISpeed(TFT_SPEED);
  tft.setTextWrap(false);

  uiSetColorCfg(g_cfg);   // 内部会调 uiScrollInit()

  // 关键：全屏清一次。tft.init() 不会清屏（库只发复位/配置命令，不发 RAMWR），
  // 不清的话残留的是上一次的 GRAM 内容。
  tft.fillScreen(COLOR_BG);

  uiInvalidate();
  uiDrawFrame();
  uiDrawRows();

  g_stepAt = millis();
  uiBacklight(255);      // 画面就绪后再亮背光
}