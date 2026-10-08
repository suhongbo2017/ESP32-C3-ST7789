#pragma once
/*
 * ui.h —— 看板界面（布局 + 局部刷新）
 * ---------------------------------------------------------------------------
 * 局部刷新是本项目的性能核心：整屏重画要 61ms（~13fps），
 * 而只重画一行（240x45 = 21.6KB）只要 ~9ms，14 个标的每 5 秒全刷新也毫无压力。
 */
#include <stdint.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>

#include "config.h"
#include "holdings.h"
#include "market.h"

// 唯一的屏幕对象（诊断代码也需要它，所以放头文件里 extern）
extern Adafruit_ST7789 tft;

// ---- 背光 ----
void uiBacklightInit();
void uiBacklight(uint8_t duty);        // 0..255

// ---- 初始化 ----
void    uiBegin();                     // tft init + 颜色配置 + 静态框架
void    uiSetColorCfg(uint8_t idx);    // 切换色彩配置（0..3），返回后屏幕已生效
uint8_t uiColorCfg();

// ---- 画面 ----
void uiSplash(const char *title, const char *sub);  // 全屏提示（启动/连网中）
void uiDrawFrame();                    // 重画顶栏与底栏
void uiDrawRows();                     // 按当前滚动窗口重画 6 行
void uiDrawPage();                     // 同 uiDrawRows（兼容旧调用）
void uiRefreshPage();                  // 只重画内容有变化的行
void uiSetPage(uint8_t page);          // 按页设置窗口（兼容旧调用）
uint8_t uiPage();
uint8_t uiPageCount();
void uiSetWifi(bool connected);
void uiSetStatus(const char *msg);     // 底栏右侧状态文字
void uiInvalidate();                   // 使行缓存失效（下次 uiRefreshPage 全画）

// ---- 循环滚动 ----
void uiScrollInit();                   // 配置硬件滚动区域（uiBegin 内部会调）
void uiTicker();                       // 主循环里每帧调用，驱动滚动状态机
void uiScrollEnable(bool on);
bool uiScrollEnabled();
bool uiScrollFlipDir();                // 切换滚动方向，返回新的 *_INVERT 值
bool uiScrollInvert();
void uiScrollAdvance();                // 手动前进一行（同时暂停自动滚动）
uint8_t uiScrollBase();                // 当前窗口起始持仓（诊断用）
uint8_t uiSlotAt(uint8_t slot);        // 某个槽当前承载的持仓（诊断用）
int16_t uiScrollOffset();              // 当前硬件滚动偏移（诊断用）
bool    uiScrollPhaseActive();         // 是否正在滚动中（诊断用）

// ---- 中文字库 ----
uint32_t uiUtf8Next(const char *s, uint16_t *advance);   // 解一个 UTF-8 码点
void     uiDrawCnText(int16_t x, int16_t y, const char *utf8,
                      uint16_t fg, uint8_t maxChars);    // 16x16 汉字，超长截断
// 带背景色的版本：ASCII 部分需要用卡片色填底（汉字走 drawBitmap，天然透明）
void     uiDrawCnTextBg(int16_t x, int16_t y, const char *utf8,
                        uint16_t fg, uint16_t bg, uint8_t maxChars);

// ---- ASCII 点阵字体（tools/gen_font_ascii.py 生成，Consolas 等宽）----
// large=false -> 8x16（代码/涨跌/底栏）；large=true -> 12x24（价格）
int16_t  uiAsciiWidth(const char *s, bool large);
void     uiDrawAscii(int16_t x, int16_t y, const char *s, uint16_t fg, bool large);