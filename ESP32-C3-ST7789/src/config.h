/*
 * config.h —— 引脚 / 分辨率 / 色彩 / 布局 常量
 * ---------------------------------------------------------------------------
 * 所有可调项集中在这里。改接线只需改 platformio.ini 的 build_flags，
 * 不要直接改这个文件里的默认值（build_flags 用 -DTFT_xxx=n 覆盖）。
 */
#pragma once

#include <stdint.h>

// ============================ 屏幕分辨率 ============================
// 三选一（本机实测为 240x320）
#define PANEL_240x320   // 2.0" / 2.4"
// #define PANEL_240x240   // 1.3" 方形
// #define PANEL_135x240   // 1.14" 长条

#if defined(PANEL_240x320)
  #define TFT_W 240
  #define TFT_H 320
#elif defined(PANEL_240x240)
  #define TFT_W 240
  #define TFT_H 240
#elif defined(PANEL_135x240)
  #define TFT_W 135
  #define TFT_H 240
#else
  #error "请选择一个 PANEL_xxx 分辨率宏"
#endif

// ============================ 引脚 ============================
#ifndef TFT_SCLK
  #define TFT_SCLK 4
#endif
#ifndef TFT_MOSI
  #define TFT_MOSI 6
#endif
#ifndef TFT_CS
  #define TFT_CS   7
#endif
#ifndef TFT_DC
  #define TFT_DC   5
#endif
#ifndef TFT_RST
  #define TFT_RST  3
#endif
#ifndef TFT_BLK
  #define TFT_BLK  10
#endif
#ifndef TFT_SPEED
  // 20MHz 起步。C3 的 SPI 走 GPIO 矩阵(非 IO_MUX 默认脚)时频率上限较低,
  // 确认稳定后再逐步提到 40MHz；花屏就退回来。
  #define TFT_SPEED 20000000
#endif

// 板载 BOOT 键（GPIO9，按下拉到 GND）。注意它是 strapping 脚，开机前几秒不能响应。
#define BTN_PIN 9

// ============================ 布局（240x320 竖屏）============================
#define TOP_BAR_H    24    // 顶栏高度
#define BOTTOM_BAR_H 18    // 底栏高度
#define ROW_H        46    // 每行高度
#define ROW_TOP      TOP_BAR_H
#define ROWS_PER_PAGE 6    // 一页几行（6 * 46 = 276，24 + 276 + 18 = 318 <= 320）

// 行内元素坐标不需要了（现由 ui.cpp 的卡片布局内部决定），
// ROW_TOP / ROW_H / ROWS_PER_PAGE 仍用于滚动区计算。

// ============================ 颜色（黑色调 + 正红正绿）============================
// 黑板 + 中性深灰卡片（R≈G≈B，不偏绿也不偏蓝）。
// 涨跌用饱和的正色：正红 #FF3B30 / 正绿 #00C853 —— 深底上颜色“正”才好看。
#define COLOR_UP      tft.color565(0xFF, 0x3B, 0x30)   // #FF3B30 正红（涨）
#define COLOR_DOWN    tft.color565(0x00, 0xC8, 0x53)   // #00C853 正绿（跌）
#define COLOR_FLAT    tft.color565(0x8E, 0x8E, 0x93)   // 中性灰
#define COLOR_BG      tft.color565(0x00, 0x00, 0x00)   // 纯黑底
#define COLOR_CARD    tft.color565(0x1C, 0x1C, 0x1E)   // #1c1c1e 中性深灰卡片
#define COLOR_CARD_LN tft.color565(0x2C, 0x2C, 0x2E)   // 卡片描边
#define COLOR_TOPBAR  tft.color565(0x14, 0x14, 0x16)   // 顶栏（比底略亮）
#define COLOR_TOPTXT  tft.color565(0xF2, 0xF2, 0xF7)   // 顶栏白字
#define COLOR_TEXT    tft.color565(0xEB, 0xEB, 0xF0)   // 主文字（近白）
#define COLOR_DIM     tft.color565(0x9A, 0x9A, 0xA0)   // 次要文字（中灰）
#define COLOR_ACCENT  tft.color565(0x5A, 0x8C, 0xFF)   // 强调色（中性蓝）

// ============================ 卡片尺寸 ============================
#define CARD_MARGIN_X 6     // 卡片左右外边距（240 - 2*6 = 228 宽）
#define CARD_MARGIN_Y 1     // 卡片上下间距（ROW_H - 2*1 = 44 高，要放下 24px 大号价格）
#define CARD_NAME_MAX 6     // 中文名最多几个字（6*16 = 96px，不碰右侧价格）

// ============================ 向上滚动 ============================
// 中间容器（行区）整体向上滚动，顶栏/底栏固定不动。
#define SCROLL_STEP_MS       18  // 每步间隔（越小越快）
#define SCROLL_STEP_PX        2  // 每步移动几像素（2px/18ms ≈ 111px/s，约 2.4 秒滚一行）
// 方向：MADCTL 用了 MX|MY（180° 翻转），硬件滚动方向可能相反。串口发 z 可实时切。
#define SCROLL_INVERT         0

#define FLIP_ENABLE_DEFAULT   1  // 数值变化时的逐位翻动动画
#define FLIP_CHAR_MS         22  // 每一位字符的翻动步间隔
#define FLIP_CHAR_BANDS       3  // 每一字符分几步刷完（小号字符用）
#define FLIP_SPLIT_STEPS      2  // 价格的真·上下半翻转每半分几步（大号字符用）

// 单次刷新最多翻几位（跨行总预算）。超过预算的位直接覆盖写、不播动画。
// 为什么必须限：翻动用 delay() 阻塞实现，位数一多（比如 6 行全变）就会阻塞几秒，
// 把 loop 卡死 —— 表现为“数据不更新、动画也停”。
// 6 位 × 3 步 × 22ms ≈ 400ms，作为最坏情况封顶。
#define FLIP_MAX_DIGITS_PER_CALL 6

// ============================ 行情刷新 ============================
#define REFRESH_MS        5000    // 拉一次行情
// 超时要短！8 秒的后果是：一次失败就把 loop 卡死 8 秒（滚动、按钮全停），
// 而且重试后会变成十几秒。实测正常一次只需 150ms，2.5 秒完全够。
#define HTTP_TIMEOUT_MS   2500
#define PAGE_SWITCH_MS    8000    // 保留字段（旧版自动翻页，现由滚动代替）

// ============================ 色彩配置（踩坑结论）============================
// 本机实测正确配置是 "3 RGB/INVOFF"：Adafruit 库的 ST7789 init 里硬编码发了 INVON，
// 而这块面板需要 INVOFF，否则白变黑、红变青。详见 README。
#define DEFAULT_CFG_INDEX 2   // kCfgs[2] == "3 RGB/INVOFF"